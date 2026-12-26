// SPDX-License-Identifier: AGPL-3.0-only
#include "FM.h"
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include <atomic>

namespace {
using namespace juce;
using State = AudioProcessorValueTreeState;
constexpr auto ratioId = "ratio";
constexpr auto indexId = "index";
constexpr auto holdId = "hold";
constexpr auto attackId = "attack";
constexpr auto decayId = "decay";

State::ParameterLayout makeLayout() {
    State::ParameterLayout params;
    StringArray options;
    for (const auto& entry : fm::ratios) options.add(entry.label);
    params.add(std::make_unique<AudioParameterChoice>(ParameterID { ratioId, 1 }, "Modulator Ratio", options, fm::defaultRatio),
               std::make_unique<AudioParameterFloat>(ParameterID { indexId, 1 }, "Modulation Index",
                   NormalisableRange<float> { 0.f, fm::maxIndex, 0.001f }, 1.2f),
               std::make_unique<AudioParameterBool>(ParameterID { holdId, 1 }, "Hold Modulation", true),
               std::make_unique<AudioParameterFloat>(ParameterID { attackId, 1 }, "Modulator Attack",
                   NormalisableRange<float> { 1.f, 1300.f, 1.f, 0.4f }, 12.f),
               std::make_unique<AudioParameterFloat>(ParameterID { decayId, 1 }, "Modulator Decay",
                   NormalisableRange<float> { 10.f, 2300.f, 1.f, 0.4f }, 350.f));
    return params;
}

struct Sound final : SynthesiserSound {
    bool appliesToNote(int) override { return true; }
    bool appliesToChannel(int) override { return true; }
};

class Voice final : public SynthesiserVoice {
public:
    explicit Voice(std::atomic<int>& referenceNote) : reference(referenceNote) {}
    void set(fm::Settings s) { settings = s; oscillator.set(s); }
    bool canPlaySound(SynthesiserSound* sound) override { return dynamic_cast<Sound*>(sound) != nullptr; }
    void startNote(int note, float velocity, SynthesiserSound*, int) override {
        reference.store(note, std::memory_order_relaxed);
        oscillator.start(fm::midiHz(note), velocity, getSampleRate(), settings);
    }
    void stopNote(float, bool allowTail) override {
        if (allowTail) oscillator.release();
        else clearCurrentNote();
    }
    void pitchWheelMoved(int) override {}
    void controllerMoved(int, int) override {}
    void renderNextBlock(AudioBuffer<float>& out, int start, int count) override {
        for (int i = 0; i < count; ++i) {
            if (! oscillator.isActive()) { clearCurrentNote(); break; }
            const auto sample = oscillator.next();
            for (int ch = 0; ch < out.getNumChannels(); ++ch) out.addSample(ch, start + i, sample);
        }
    }
private:
    std::atomic<int>& reference;
    fm::Settings settings;
    fm::Oscillator oscillator;
};

constexpr int fftOrder = 13;
constexpr int fftSize = 1 << fftOrder;
using Frame = std::array<float, fftSize>;

// Audio thread produces full frames. The editor consumes the newest frame that is
// available. A full queue drops the new frame rather than stalling the callback.
class ScopeQueue {
public:
    void push(const float* samples, int count) {
        while (count > 0) {
            const auto n = std::min(count, fftSize - cursor);
            std::copy_n(samples, n, pending.begin() + cursor);
            cursor += n;
            samples += n;
            count -= n;
            if (cursor == fftSize) {
                const auto write = fifo.write(1);
                if (write.blockSize1 > 0) blocks[static_cast<std::size_t>(write.startIndex1)] = pending;
                cursor = 0;
            }
        }
    }
    bool newest(Frame& frame) {
        const auto read = fifo.read(fifo.getNumReady());
        if (read.blockSize1 + read.blockSize2 == 0) return false;
        const auto last = read.blockSize2 > 0 ? read.startIndex2 + read.blockSize2 - 1
                                             : read.startIndex1 + read.blockSize1 - 1;
        frame = blocks[static_cast<std::size_t>(last)];
        return true;
    }
private:
    AbstractFifo fifo { 4 };
    std::array<Frame, 4> blocks {};
    Frame pending {};
    int cursor = 0;
};

class Processor final : public AudioProcessor {
public:
    Processor() : AudioProcessor(BusesProperties().withOutput("Output", AudioChannelSet::stereo(), true)),
                  state(*this, nullptr, "FreqmodeParameters", makeLayout()),
                  ratio(state.getRawParameterValue(ratioId)), depth(state.getRawParameterValue(indexId)),
                  hold(state.getRawParameterValue(holdId)), attack(state.getRawParameterValue(attackId)),
                  decay(state.getRawParameterValue(decayId)) {
        for (auto& voice : voices) { voice = new Voice(reference); synth.addVoice(voice); }
        synth.addSound(new Sound());
    }
    const String getName() const override { return "Freqmode"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.1; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    void prepareToPlay(double rate, int) override {
        synth.setCurrentPlaybackSampleRate(rate);
        plotRate.store(rate, std::memory_order_relaxed);
    }
    void releaseResources() override { synth.allNotesOff(0, false); }
    bool isBusesLayoutSupported(const BusesLayout& layout) const override {
        const auto out = layout.getMainOutputChannelSet();
        return out == AudioChannelSet::mono() || out == AudioChannelSet::stereo();
    }
    void processBlock(AudioBuffer<float>& buffer, MidiBuffer& midi) override {
        ScopedNoDenormals noDenormals;
        const auto n = buffer.getNumSamples();
        if (n == 0) return;
        buffer.clear();
        keyboard.processNextMidiBuffer(midi, 0, n, true);
        const auto s = settings();
        for (auto* voice : voices) voice->set(s);
        synth.renderNextBlock(buffer, midi, 0, n);
        if (buffer.getNumChannels() != 0 && viewing.load(std::memory_order_relaxed)) scope.push(buffer.getReadPointer(0), n);
    }
    void getStateInformation(MemoryBlock& target) override {
        if (const auto xml = state.copyState().createXml()) copyXmlToBinary(*xml, target);
    }
    void setStateInformation(const void* data, int size) override {
        if (const auto xml = getXmlFromBinary(data, size))
            if (xml->hasTagName(state.state.getType())) state.replaceState(ValueTree::fromXml(*xml));
    }
    bool hasEditor() const override { return true; }
    AudioProcessorEditor* createEditor() override;
    fm::Settings settings() const {
        const auto i = jlimit(0, static_cast<int>(fm::ratios.size()) - 1, roundToInt(ratio->load()));
        return { fm::ratios[static_cast<std::size_t>(i)].value, depth->load(), attack->load(), decay->load(), hold->load() >= 0.5f };
    }
    State state;
    MidiKeyboardState keyboard;
    std::atomic<int> reference { 69 };
    std::atomic<double> plotRate { 48000.0 };
    std::atomic<bool> viewing { false };
    ScopeQueue scope;
private:
    std::atomic<float>* const ratio;
    std::atomic<float>* const depth;
    std::atomic<float>* const hold;
    std::atomic<float>* const attack;
    std::atomic<float>* const decay;
    Synthesiser synth;
    std::array<Voice*, 4> voices {};
};

const Colour surface(0xff0c121c), panel(0xff151e2b), line(0xff304159),
    ink(0xffeef4fb), muted(0xffa9b9ce), mint(0xff67ecd2), amber(0xffffc470);
Font face(float size, bool bold = false) { return Font(FontOptions(size, bold ? Font::bold : Font::plain)); }
void text(Graphics& g, const String& value, Rectangle<int> box, float size, Colour colour = ink,
          bool bold = false, Justification align = Justification::centredLeft) {
    g.setFont(face(size, bold));
    g.setColour(colour);
    g.drawFittedText(value, box, align, 1, 0.85f);
}
void card(Graphics& g, Rectangle<int> box) {
    g.setColour(panel); g.fillRoundedRectangle(box.toFloat(), 13.0f);
    g.setColour(line); g.drawRoundedRectangle(box.toFloat().reduced(0.5f), 13.0f, 1.0f);
}

class Plots final : public Component, private Timer {
public:
    explicit Plots(Processor& p) : processor(p), fft(fftOrder),
        window(fftSize, dsp::WindowingFunction<float>::hann, false) { startTimerHz(24); }
    void paint(Graphics& g) override {
        auto r = getLocalBounds();
        auto waveBox = r.removeFromRight(230);
        r.removeFromRight(10);
        spectrum(g, r);
        waveform(g, waveBox);
    }
private:
    void timerCallback() override {
        if (processor.scope.newest(samples)) {
            std::copy(samples.begin(), samples.end(), analysis.begin());
            std::fill(analysis.begin() + fftSize, analysis.end(), 0.0f);
            window.multiplyWithWindowingTable(analysis.data(), fftSize);
            fft.performFrequencyOnlyForwardTransform(analysis.data(), true);
        }
        repaint();
    }
    void spectrum(Graphics& g, Rectangle<int> area) {
        card(g, area);
        auto frame = area.reduced(14, 10);
        auto title = frame.removeFromTop(24);
        text(g, "Spectrum", title.removeFromLeft(100), 17.f, ink, true);
        auto legend = title.removeFromRight(233);
        text(g, "LIVE FFT", legend.removeFromLeft(82), 12.f, mint, true);
        text(g, "BESSEL PREDICTION", legend, 12.f, amber, true);
        const auto s = processor.settings();
        const auto midi = processor.reference.load(std::memory_order_relaxed);
        const auto hz = fm::midiHz(midi);
        const auto idx = s.index * (s.hold ? 1.0f : fm::sustain);
        const auto note = MidiMessage::getMidiNoteName(midi, true, true, 4);
        const auto info = "Reference: " + note + "  /  " + String(hz, 1) + " Hz  /  index " + String(idx, 3)
            + (s.hold ? " (hold)" : " (sustain)");
        text(g, info, frame.removeFromTop(21), 12.f, muted);
        text(g, "Frequency (Hz)    |    Live level / ideal single-note peaks (dBFS)", frame.removeFromBottom(18), 11.f, muted);
        auto graph = frame.reduced(0, 5);
        graph.removeFromLeft(35); graph.removeFromRight(10); graph.removeFromBottom(17);
        const auto plot = graph.toFloat();
        const auto sampleRate = processor.plotRate.load(std::memory_order_relaxed);
        const auto highHz = std::min(20000.0, sampleRate / 2.0);
        if (highHz <= 20.0) return;
        const auto toX = [&](double f) { return plot.getX() + plot.getWidth() * static_cast<float>(std::log(f / 20.0) / std::log(highHz / 20.0)); };
        const auto toY = [&](float db) { return jmap(jlimit(-84.f, 0.f, db), -84.f, 0.f, plot.getBottom(), plot.getY()); };
        for (const auto db : { 0, -20, -40, -60, -80 }) {
            const auto y = toY(static_cast<float>(db));
            g.setColour(line); g.drawHorizontalLine(roundToInt(y), plot.getX(), plot.getRight());
            text(g, String(db), { graph.getX() - 35, roundToInt(y) - 7, 31, 14 }, 10.f, muted, false, Justification::centredRight);
        }
        for (const auto f : { 20, 100, 500, 1000, 5000, 10000, 20000 }) {
            if (f > highHz) continue;
            const auto x = toX(f);
            g.setColour(line); g.drawVerticalLine(roundToInt(x), plot.getY(), plot.getBottom());
            const auto label = f >= 1000 ? String(f / 1000) + "k" : String(f);
            text(g, label, { roundToInt(x) - 16, graph.getBottom() + 2, 32, 15 }, 10.f, muted, false, Justification::centred);
        }
        Graphics::ScopedSaveState saved(g);
        g.reduceClipRegion(graph.expanded(1));
        Path live;
        for (int x = 0; x < graph.getWidth(); ++x) {
            const auto f = 20.0 * std::pow(highHz / 20.0, static_cast<double>(x) / std::max(1, graph.getWidth() - 1));
            const auto bin = f * fftSize / sampleRate;
            const auto low = jlimit(0, fftSize / 2 - 1, static_cast<int>(bin));
            const auto level = jmap(static_cast<float>(bin - low), analysis[static_cast<std::size_t>(low)], analysis[static_cast<std::size_t>(low + 1)]);
            const auto y = toY(Decibels::gainToDecibels(level * (4.f / (fftSize - 1)), -84.f));
            if (x == 0) live.startNewSubPath(plot.getX(), y);
            else live.lineTo(plot.getX() + static_cast<float>(x), y);
        }
        const auto prediction = fm::sidebands(hz, s.ratio, idx);
        for (std::size_t i = 0; i < prediction.count; ++i) {
            const auto& partial = prediction.lines[i];
            const auto db = Decibels::gainToDecibels(static_cast<float>(std::abs(partial.coefficient) * fm::gain), -84.f);
            if (partial.hz < 20.0 || partial.hz > highHz || db <= -78.f) continue;
            const auto x = toX(partial.hz), y = toY(db);
            g.setColour(amber.withAlpha(0.62f)); g.drawLine(x, plot.getBottom(), x, y, 1.0f);
            g.setColour(amber); g.fillEllipse(x - 2.4f, y - 2.4f, 4.8f, 4.8f);
        }
        g.setColour(mint); g.strokePath(live, PathStrokeType(1.45f));
    }
    void waveform(Graphics& g, Rectangle<int> area) {
        card(g, area);
        auto r = area.reduced(14, 10);
        text(g, "Waveform", r.removeFromTop(24), 17.f, ink, true);
        const auto sampleRate = processor.plotRate.load(std::memory_order_relaxed);
        if (sampleRate < 40.0) return;
        const auto n = jlimit(2, fftSize, roundToInt(sampleRate * 0.022));
        text(g, "Last " + String(1000.0 * n / sampleRate, 1) + " ms  /  mono output", r.removeFromTop(21), 12.f, muted);
        auto label = r.removeFromBottom(18);
        text(g, "Fixed amplitude scale", label, 11.f, muted);
        const auto graph = r.reduced(0, 7).toFloat();
        for (const auto f : { 0.25f, 0.5f, 0.75f }) {
            g.setColour(line); g.drawHorizontalLine(roundToInt(graph.getY() + graph.getHeight() * f), graph.getX(), graph.getRight());
        }
        Path signal;
        for (int i = 0; i < n; ++i) {
            const auto x = graph.getX() + graph.getWidth() * static_cast<float>(i) / static_cast<float>(n - 1);
            const auto v = jlimit(-1.f, 1.f, samples[static_cast<std::size_t>(fftSize - n + i)] / (fm::gain * 1.25f));
            const auto y = graph.getCentreY() - 0.5f * graph.getHeight() * v;
            if (i == 0) signal.startNewSubPath(x, y); else signal.lineTo(x, y);
        }
        g.setColour(mint); g.strokePath(signal, PathStrokeType(1.4f));
    }
    Processor& processor;
    dsp::FFT fft;
    dsp::WindowingFunction<float> window;
    Frame samples {};
    std::array<float, 2 * fftSize> analysis {};
};

class Editor final : public AudioProcessorEditor {
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), processor(p), plots(p),
        keyboard(p.keyboard, MidiKeyboardComponent::horizontalKeyboard) {
        setLookAndFeel(&look);
        look.setColour(ComboBox::backgroundColourId, surface);
        look.setColour(ComboBox::outlineColourId, line);
        look.setColour(ComboBox::textColourId, ink);
        look.setColour(PopupMenu::backgroundColourId, panel);
        look.setColour(PopupMenu::textColourId, ink);
        look.setColour(Slider::backgroundColourId, line);
        look.setColour(Slider::trackColourId, mint);
        look.setColour(Slider::thumbColourId, mint);
        look.setColour(Slider::textBoxTextColourId, ink);
        look.setColour(Slider::textBoxOutlineColourId, line);
        look.setColour(Slider::textBoxBackgroundColourId, surface);
        look.setColour(ToggleButton::textColourId, ink);
        look.setColour(ToggleButton::tickColourId, mint);
        look.setColour(ToggleButton::tickDisabledColourId, muted);
        for (std::size_t i = 0; i < fm::ratios.size(); ++i) ratio.addItem(fm::ratios[i].label, static_cast<int>(i + 1));
        ratio.setTitle("Modulator to carrier ratio");
        ratio.setTooltip("Sets the modulator's frequency relative to the carrier.");
        hold.setButtonText("Hold index steady");
        hold.setTooltip("Turn Hold off to hear the attack and decay change brightness over time.");
        configure(index, "Modulation index", "", "Controls how many sidebands are audible.");
        configure(attack, "Modulator attack", " ms", "Time for the modulation index to reach its peak.");
        configure(decay, "Modulator decay", " ms", "Time for the modulation index to settle at 35% of its peak.");
        index.setNumDecimalPlacesToDisplay(3);
        roller.setButtonText("Set index to 2.405");
        roller.setTitle("Set the first Bessel carrier null");
        roller.setTooltip("Try this with Hold on and ratio at 3:2. Play a low note and watch the carrier dip.");
        roller.onClick = [this] { index.setValue(2.405, sendNotificationSync); };
        hold.onClick = [this] { updateEnvelopeControls(); };
        ratioBinding = std::make_unique<State::ComboBoxAttachment>(p.state, ratioId, ratio);
        indexBinding = std::make_unique<State::SliderAttachment>(p.state, indexId, index);
        attackBinding = std::make_unique<State::SliderAttachment>(p.state, attackId, attack);
        decayBinding = std::make_unique<State::SliderAttachment>(p.state, decayId, decay);
        holdBinding = std::make_unique<State::ButtonAttachment>(p.state, holdId, hold);
        keyboard.setAvailableRange(48, 84);
        keyboard.setLowestVisibleKey(48);
        keyboard.setOctaveForMiddleC(4);
        keyboard.setScrollButtonsVisible(false);
        keyboard.setColour(MidiKeyboardComponent::keyDownOverlayColourId, mint.withAlpha(0.8f));
        keyboard.setColour(MidiKeyboardComponent::mouseOverKeyOverlayColourId, mint.withAlpha(0.42f));
        keyboard.setTitle("Play a note with the on-screen keyboard");
        for (auto* child : std::array<Component*, 8> { &plots, &keyboard, &ratio, &index, &hold, &attack, &decay, &roller })
            addAndMakeVisible(*child);
        updateEnvelopeControls();
        setResizable(true, true);
        setResizeLimits(820, 620, 1400, 1000);
        setSize(920, 650);
        p.viewing.store(true, std::memory_order_relaxed);
    }
    ~Editor() override {
        processor.viewing.store(false, std::memory_order_relaxed);
        setLookAndFeel(nullptr);
    }
    void resized() override {
        auto inner = getLocalBounds().reduced(23, 17);
        header = inner.removeFromTop(78);
        inner.removeFromTop(7);
        auto keys = inner.removeFromBottom(83);
        keyboardLabel = keys.removeFromTop(20);
        keyboard.setBounds(keys);
        keyboard.setKeyWidth(static_cast<float>(keys.getWidth()) / 22.0f);
        inner.removeFromBottom(10);
        controls = inner.removeFromBottom(146);
        inner.removeFromBottom(10);
        plots.setBounds(inner);
        auto row = controls.reduced(14, 11);
        ratioCard = row.removeFromLeft(row.getWidth() * 21 / 100);
        row.removeFromLeft(13);
        indexCard = row.removeFromLeft(row.getWidth() * 37 / 100);
        row.removeFromLeft(14);
        envelopeCard = row;
        auto ratioRow = ratioCard.withTrimmedTop(54);
        ratio.setBounds(ratioRow.removeFromTop(34).withTrimmedRight(12));
        auto indexRow = indexCard.withTrimmedTop(51);
        index.setBounds(indexRow.removeFromTop(32));
        indexRow.removeFromTop(4);
        roller.setBounds(indexRow.removeFromTop(30).removeFromLeft(146));
        auto envelopeRow = envelopeCard.withTrimmedTop(23);
        hold.setBounds(envelopeRow.removeFromTop(28));
        envelopeRow.removeFromTop(18);
        auto atk = envelopeRow.removeFromLeft(envelopeRow.getWidth() / 2).withTrimmedRight(6);
        attack.setBounds(atk.removeFromTop(30));
        decay.setBounds(envelopeRow.removeFromTop(30).withTrimmedLeft(5));
    }
    void paint(Graphics& g) override {
        g.fillAll(surface);
        auto head = header;
        text(g, "FREQUENCY LAB  /  01", head.removeFromTop(16), 11.f, mint, true);
        auto top = head.removeFromTop(39);
        text(g, "Freqmode", top.removeFromLeft(240), 34.f, ink, true);
        text(g, "MODULATOR  >  CARRIER  >  OUTPUT", top, 12.f, amber, true, Justification::centredRight);
        text(g, "Play one note. Change the ratio or index, then watch the spectrum.", head, 14.f, muted);
        card(g, controls);
        auto ratioR = ratioCard;
        text(g, "01  Ratio", ratioR.removeFromTop(22), 17.f, ink, true);
        text(g, "Modulator : carrier", ratioR.removeFromTop(22), 12.f, muted);
        auto indexR = indexCard;
        text(g, "02  Modulation index", indexR.removeFromTop(22), 17.f, ink, true);
        text(g, "From pure tone to sidebands", indexR.removeFromTop(22), 12.f, muted);
        auto envR = envelopeCard;
        text(g, "03  Modulator envelope", envR.removeFromTop(22), 17.f, ink, true);
        envR.removeFromTop(27);
        auto labels = envR.removeFromTop(19);
        text(g, "Attack", labels.removeFromLeft(labels.getWidth() / 2), 11.f, muted);
        text(g, "Decay", labels.withTrimmedLeft(5), 11.f, muted);
        text(g, "Shapes the index, not the volume", envelopeCard.withTrimmedTop(100).removeFromTop(23), 11.f, muted);
        text(g, "PLAY  /  Click the keys or use a MIDI controller", keyboardLabel, 11.f, muted, true);
    }
private:
    static void configure(Slider& control, const String& title, const String& suffix, const String& help) {
        control.setTitle(title);
        control.setTooltip(help);
        control.setSliderStyle(Slider::LinearHorizontal);
        control.setTextBoxStyle(Slider::TextBoxRight, false, suffix.isEmpty() ? 54 : 62, 24);
        control.setTextValueSuffix(suffix);
    }
    void updateEnvelopeControls() {
        const auto active = ! hold.getToggleState();
        attack.setEnabled(active); decay.setEnabled(active);
    }
    Processor& processor;
    LookAndFeel_V4 look;
    TooltipWindow tooltips { this, 550 };
    Plots plots;
    MidiKeyboardComponent keyboard;
    ComboBox ratio;
    Slider index, attack, decay;
    ToggleButton hold;
    TextButton roller;
    std::unique_ptr<State::ComboBoxAttachment> ratioBinding;
    std::unique_ptr<State::SliderAttachment> indexBinding, attackBinding, decayBinding;
    std::unique_ptr<State::ButtonAttachment> holdBinding;
    Rectangle<int> header, controls, keyboardLabel, ratioCard, indexCard, envelopeCard;
};

AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
} // namespace

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
