# Freqmode

Freqmode is a two-operator FM synth you can learn by playing. One sine wave (the **modulator**) changes the phase of another (the **carrier**). The carrier is what you hear. This is phase-modulation-style FM, as used by many digital FM synths.

## Try it

1. Open the standalone app or load Freqmode as an instrument. Click a key or play a MIDI note. Start with one note around A3 or A4.
2. Leave **Hold index steady** on. Set **Modulation index** to `0` and listen for a pure sine. Turn it up and watch new peaks appear. Aqua is the measured FFT. Gold is the prediction for the last note at full velocity.
3. Change **Ratio**, which means modulator frequency divided by carrier frequency. At `3:2`, try **Set index to 2.405** and replay the note. The original carrier peak drops almost to zero even as nearby sidebands remain.
4. Turn Hold off and give **Attack** and **Decay** different lengths. Those shape the modulation index (brightness), not volume. The gold markers now show the prediction after the envelope has settled to 35% of the peak index.

The predictions come from `fc + n × fm` with amplitude coefficients `Jₙ(index)`, for carrier frequency `fc`, modulator frequency `fm`, and integer order `n`. Negative frequencies fold and overlapping components add with their signs before plotting. FFT peaks can differ during attacks, while you move a control, at lower key velocity, or while several notes play. Replay the note after changing ratio for a phase-aligned comparison. This first version does not suppress aliasing from sidebands above Nyquist; try a lower note or a lower ratio if extra peaks appear.

## Builds

| Platform | Downloads | Plugin install location |
| --- | --- | --- |
| macOS, Apple silicon | VST3, Audio Unit (AU), standalone | `~/Library/Audio/Plug-Ins/VST3` or `~/Library/Audio/Plug-Ins/Components` |
| Linux, x86-64 | VST3, standalone | `~/.vst3` |
| Windows, x86-64 | VST3, standalone | `C:\Program Files\Common Files\VST3` |

Once a preview is published in GitHub Releases, extract the archive and copy the entire `.vst3` or `.component` bundle as one item. Rescan plugins in your DAW; Logic uses the Audio Unit. The standalone app doesn't require a plugin scan. Preview builds are not vendor-signed or notarized. macOS may refuse a downloaded build; local source builds are an alternative. No Intel Mac or Linux ARM binaries are provided. Linux builds use Ubuntu 24.04 and need a desktop session and system audio libraries.

On macOS, browser-downloaded, unsigned and unnotarized plugins may trigger Gatekeeper's "is damaged and can't be opened" warning. After installing, run this in Terminal (adjust paths if needed), then rescan plugins in your host:

```sh
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/Freqmode.component ~/Library/Audio/Plug-Ins/VST3/Freqmode.vst3
```

## Build from source

Use CMake 3.22+, a C++17 compiler, and the platform's native toolchain (Xcode on macOS, GCC or Clang on Linux, Visual Studio 2022 with Desktop development with C++ on Windows). CMake fetches the pinned JUCE source unless it is already under `vendor/JUCE`, as it is in the corresponding-source release archive.

On Ubuntu:

```sh
sudo apt install build-essential cmake libasound2-dev libfreetype-dev libfontconfig1-dev \
  libx11-dev libxcomposite-dev libxcursor-dev libxext-dev libxinerama-dev \
  libxrandr-dev libxrender-dev libgl1-mesa-dev
```

On Arch/Omarchy, use the native equivalents (`base-devel`, `cmake`, `alsa-lib`, `freetype2`, `fontconfig`, `libx11`, `libxcomposite`, `libxcursor`, `libxext`, `libxinerama`, `libxrandr`, `libxrender`, `mesa`).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

For Windows x64 add `-A x64` to the configure command with Visual Studio as the generator. For Apple silicon add `-DCMAKE_OSX_ARCHITECTURES=arm64`. Find the builds in `build/Freqmode_artefacts/Release/`. To run the Fourier/oscillator tests without JUCE, add `-DFREQMODE_BUILD_PLUGIN=OFF` when configuring a separate build folder.

GitHub Actions compiles and packages all three platforms, runs numeric tests, validates the VST3 with pluginval, and checks the macOS AU with `auval`. For a release rehearsal, run **Build and validate** manually and download its artifacts. A `vX.Y.Z` tag matching the CMake version on `main` publishes a preview only after all three jobs pass. The release includes checksums and corresponding source with JUCE. CI validates plugin loading and processing; it does not replace listening or testing in a particular DAW, OS distribution or audio setup.

## License

AGPL-3.0-only, see [LICENSE](LICENSE). Freqmode uses JUCE so the three plugin/app formats can share the same synth and editor, and uses [JUCE's AGPLv3 option](https://juce.com/get-juce/). This choice is for JUCE, not a requirement of the VST3 format.
