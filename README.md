# LanreAdagba-AudioEditor

**LanreAdagba-AudioEditor (v1.0.0)** is a native C++20 desktop audio editing, restoration, and broadcast loudness compliance platform for Windows—shipping with both a standalone GUI/CLI application and a native **VST3** plug-in target.

![Main Interface](docs/main_interface.png)

---

## ✨ Key Features

- **Non-Destructive Audio Editing & Offline Rendering:** High-resolution audio support up to 32-bit Float WAV/RF64 and lossless **FLAC** (via statically linked Xiph `libFLAC 1.4.3`).
- **Phase-Coherent Spectral Repair (`src/SpectralRepair.cpp`):** STFT-based spectral analysis and repair powered by KissFFT.
- **Multi-Stage Audio Restoration (`src/DSPProcessor.cpp`):**
  - Goertzel-based **Auto Hum Notch Filter** (50 Hz / 60 Hz detection)
  - **Wiener Spectral Denoiser**
  - **De-clicker** and **De-esser** (3–9 kHz)
  - NaN/denormal safety protection
- **Real-Time Dynamics & Broadcast Loudness:** Noise gate, vocal compressor, look-ahead brickwall limiter, and **ITU-R BS.1770-4 / EBU R128** loudness normalization.
- **Hardware-Accelerated Desktop UI:** Built with Dear ImGui (DirectX 9 backend) and `miniaudio` WASAPI audio I/O.
- **Batch CLI Mode & Built-In Verification Suite:** Process single files or entire directories from the command line, plus an integrated `--run-tests` DSP verification runner.
- **Native VST3 Plug-in (`LanreAdagba-AudioEditor.vst3`):** Drop the DSP engine directly into REAPER, Audacity, Cubase, Studio One, or other VST3 hosts.

---

## 🔨 Building from Source

### Prerequisites
- Windows 10 / 11 (64-bit, AVX2-capable CPU)
- Visual Studio 2022+ (MSVC with C++20)
- CMake 3.20+ (automatically fetches `libFLAC 1.4.3` and Steinberg `vst3_pluginterfaces` via `FetchContent`)

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

This builds both:
1. `LanreAdagba-AudioEditor.exe` (Standalone GUI + CLI)
2. `LanreAdagba-AudioEditor.vst3` (VST3 Plug-in)

---

## 💻 CLI Usage & Verification

```powershell
# Run built-in DSP verification test suite
.\LanreAdagba-AudioEditor.exe --run-tests

# Restore and normalize a WAV file to -16 LUFS
.\LanreAdagba-AudioEditor.exe --input input.wav --output clean.wav --hum 0.8 --declick 0.5 --deesser 6000 --limiter -1.0 --lufs -16.0

# Batch process an entire directory
.\LanreAdagba-AudioEditor.exe --batch --input ./raw_audio --output ./mastered_audio --lufs -16.0 --verbose
```

Run `LanreAdagba-AudioEditor.exe --help` for the complete list of flags.

---

## 📖 Documentation

Full documentation is available in [`docs/UserManual.md`](docs/UserManual.md) (also provided as PDF, HTML, and DOCX in `docs/`).

---

## 📫 Author & Contact

- **Author:** Lanre Adagba (SYNCROBYTE AI)
- **GitHub:** [@syncrobyte-AI](https://github.com/syncrobyte-AI)
- **Email:** [syncrobyte@outlook.com](mailto:syncrobyte@outlook.com)
