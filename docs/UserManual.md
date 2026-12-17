# AUDIO EDITOR USER MANUAL

**Product Name:** LanreAdagba-AudioEditor
**Version:** 1.0.0
**Release Date:** June 23, 2026
**Document Revision:** Rev 3

---

# Table of Contents

1. Introduction
2. System Requirements
3. Installation
4. First Launch
    * 4.1. Quick Start Guide
5. User Interface Overview
6. Creating and Managing Projects
7. Importing Audio
8. Recording Audio
9. Editing Audio
10. Effects Processing
11. Audio Restoration
12. Loudness & Broadcast Compliance
13. Exporting Audio
14. Keyboard Shortcuts
15. Preferences & Settings
16. Performance Optimization
17. Troubleshooting
18. Frequently Asked Questions
19. Technical Specifications
20. Support Information

---

# 1. Introduction

## Purpose

LanreAdagba-AudioEditor is a professional audio editing and restoration platform designed for:

* Broadcast engineers
* Podcast producers
* Radio stations
* Live sound operators
* Music producers
* Content creators

## Key Features

* Non-destructive time-frequency editing and offline rendering
* Phase-coherent Short-Time Fourier Transform (STFT) spectral repair
* Multi-stage audio restoration (auto notch, Wiener denoiser, de-clicker, de-esser)
* Precision broadcast loudness compliance (ITU-R BS.1770-4 / EBU R128)
* Real-time effects processing (vocal compressor, look-ahead brickwall limiter)
* High-resolution audio support (up to 32-bit Float WAV/RF64 and FLAC)
* Native C++20 VST3 Plug-in wrapper for DAW integration

---

# 2. System Requirements

## Minimum Requirements

Operating System:

* Windows 10 64-bit

Processor:

* Intel Core i5 or AMD equivalent with AVX2 instruction set support

Memory:

* 8 GB RAM

Storage:

* 2 GB available space for installation

Audio:

* WASAPI-compatible Windows sound card or onboard audio

## Recommended Requirements

Operating System:

* Windows 11 64-bit

Processor:

* Intel Core i7 / AMD Ryzen 7 with AVX2 support

Memory:

* 16 GB RAM or higher

Storage:

* SSD (Solid State Drive)

Audio:

* Professional WASAPI/ASIO audio interface recommended

---

# 3. Installation

## Installing the Software

1. Run the Inno Setup installer package (`setup_installer.exe`).
2. Accept the end-user license agreement.
3. Choose the destination installation location (default is `C:\Program Files\LanreAdagba\AudioEditor`).
4. Select optional components (e.g., Desktop Shortcut, Command-Line Utilities).
5. Click **Install** to extract application binaries, documentation, and presets.
6. Restart the computer if prompted.

### VST3 Plug-in Manual Installation
To install the VST3 plug-in wrapper target:
1. Locate the file `LanreAdagba-AudioEditor.vst3` in the plug-in folder.
2. Copy it to your system's VST3 directory (typically `C:\Program Files\Common Files\VST3\`).
3. Scan for plug-ins inside your DAW (e.g. REAPER, Audacity, Cubase) to register it.

## Verifying Installation

Launch the standalone application and confirm:

* The charcoal-themed main interface appears.
* Playback devices are enumerated and detected in WASAPI shared mode.
* No startup DLL load errors or audio initialization errors are displayed.

---

# 4. First Launch

## Initial Setup Wizard

On first launch:

1. Select language (English default).
2. Configure active audio output device via the device dropdown menu.
3. Set the default system sample rate (44.1 kHz or 48 kHz).
4. Choose the default export and temporary file storage directory.
5. Complete the setup and initialize the GUI viewport.

## Recommended Defaults

Sample Rate:

* 48 kHz (Standard for Broadcast/Video)

Bit Depth:

* 24-bit PCM (Maximum dynamic range for integer targets)

Buffer Size:

* 512 samples (Balanced latency and CPU utilization)

---

## 4.1. Quick Start Guide

For first-time users, follow these three simple steps to immediately restore an audio file:

1. **Load your Audio**: Click `File -> Open Audio File` (or press `Ctrl+O`) and choose your WAV or FLAC file.
2. **Apply Auto-Restoration**:
   - Check the **Hum Notch Filter** box and click **Auto-Calibrate** to instantly remove electrical background hum.
   - Check the **Wiener Spectral Denoiser** box and adjust the slider to `0.7` to sweep away background hiss.
   - Check the **Limiter** box and leave the ceiling slider at `-1.0 dB` for peak protection.
3. **Export the Clean Master**: Click the **Export** button in the timeline control panel, select your target bit depth (e.g. 24-bit WAV), toggle **TPDF Dither**, and click **Export**.

---

# 5. User Interface Overview

## Main Window Components

### Menu Bar

Provides access to:

* **File**: Open Audio File, Export Audio, Exit
* **Presets**: Load Preset, Save Preset, Load Factory Defaults
* **Help**: View User Manual, Check for Updates (TLS updates allowlist)

### Toolbar

Contains quick-access commands:

* **Open File**: Import new WAV or FLAC file
* **A/B Toggle**: Quick comparison between original dry input and processed DSP output
* **Play / Pause**: Start or pause playback
* **Stop**: Stop playback and reset playhead to beginning
* **Loop Toggle**: Enable/disable cyclic timeline looping

### Timeline

Displays:

* Original source waveform (Blue Peak-Envelope)
* Real-time processed waveform (Green Peak-Envelope)
* Red playhead line indicating playback position
* Time markers and selections

### Meters

Provides:

* True Peak metering (4x oversampled, complying with ITU BS.1770-4)
* RMS level metering (dynamic levels in dBFS)
* Loudness normalization gain indicators

### Status Bar

Displays:

* Real-time CPU rendering usage (%)
* Memory consumption (MB)
* Current audio sample rate & channel count
* Project/Export status logs

### User Interface Screenshot

![Main Interface Screenshot](./main_interface.png)

---

# 6. Creating and Managing Projects

## New Project

File → Open Audio File

LanreAdagba-AudioEditor operates as a single-file waveform restoration tool. To begin:
1. Open a source file to instantiate a session.
2. The session automatically inherits the file's sample rate, bit depth, and channel count.

## Saving Projects

File → Export Audio (to render changes to a target file).

Edits made in the spectral repair brush are non-destructive and can be undone within the active session.

## Auto-Save

Although the editor acts non-destructively, crash recovery backups of the spectral history layers are stored automatically:

* Temp Folder: `C:\Users\<User>\.gemini\antigravity\scratch\`
* Recovery Interval: Backups are stored after every major spectral repair action.

---

# 7. Importing Audio

## Supported Formats

* WAV (PCM 16/24-bit, IEEE Float 32-bit)
* BWF (Broadcast Wave Format containing `bext` metadata)
* RF64 (Large file WAV extension with automated upgrade support)
* FLAC (Free Lossless Audio Codec, parsing APPLICATION blocks and Vorbis comments)

## Import Procedure

1. File → Open Audio File.
2. Select your WAV or FLAC file using the browser.
3. Click Open.
4. The timeline will render the waveform within 150ms.

### Import Workflow Screenshot

![Import Workflow Screenshot](./import_workflow.png)

## Batch Import

Use the CLI interface for headless bulk processing:
```powershell
LanreAdagba-AudioEditor.exe --input C:\RawFolder --output C:\CleanFolder --batch
```

---

# 8. Recording Audio

## Preparing for Recording

*Note: LanreAdagba-AudioEditor standalone is primarily designed as a post-production audio restoration and rendering tool. Recording inputs should be captured using a DAW, then imported into the editor for surgical restoration.*

## Recording Procedure

For recording operations, utilize the VST3 plug-in wrapper inside a DAW host:
1. Insert `LanreAdagba-AudioEditor` VST3 on the target track.
2. Arm the DAW track for recording.
3. Enable real-time processing to hear the restoration stages.
4. Press Record in the DAW.

## Best Practices

Target Peaks:
-12 dBFS to -6 dBFS

Avoid:

* Analog pre-amp clipping
* Digital gain saturation

---

# 9. Editing Audio

## Selection Tools

### Time Selection

Click and drag horizontally on the waveform display to highlight a time range.

### Range Selection (Spectral Selection)

Click and drag inside the Spectrogram window to draw a bounding box defining a Time range (horizontal) and a Frequency band (vertical).

## Basic Editing

### Cut / Copy / Paste

Editing in LanreAdagba-AudioEditor is non-destructive:
* To apply gain changes or attenuation, use the DSP pipeline sliders or the Spectral Repair tools.
* Shortcuts for undo/redo are standard.

---

# 10. Effects Processing

## Applying Effects

1. Enable the desired effect panel by checking the checkbox next to its header.
2. Adjust the sliders to configure the parameters.
3. Observe real-time changes on the Green processed waveform.
4. Listen to the processed output using real-time playback or export.

## Included Effects

### Equalizer (De-esser Crossover)
*   **Purpose**: Bandpass crossover filtering using Linkwitz-Riley structures targeting vocal sibilance.

### Compressor
*   **Purpose**: Dynamic leveling of speech signals using a soft-knee compressor with adjustable ratio, threshold, and envelope times.

### Limiter
*   **Purpose**: Safety peak protection using a look-ahead brickwall limiter (1.5ms look-ahead window, capping peaks at a safe ceiling).

---

# 11. Audio Restoration

## Noise Reduction (Wiener Filter)

Use to remove background hiss, HVAC noise, and air conditioning rumble:
* Uses a 2048-sample FFT window.
* Continuously calculates the noise profile during silent gaps using voice activity detection (VAD).
* Applies decision-directed spectral subtraction.

## Click Removal (De-clicker)

Use to remove digital clicks, pop noises, and vinyl scratches:
* Scans the time-domain envelope for transient excursions.
* Interpolates clicks using a cubic-spline algorithm based on surrounding samples.

## Hum Removal (Notch Filter)

Auto-detects electrical hum:
* Calibrates using Goertzel detectors at 50 Hz and 60 Hz.
* Attenuates the hum fundamental and up to three harmonics using narrow biquad notch filters.

## Spectral Repair

Ideal for surgical time-frequency repair (coughing, squeaky chairs, background sirens):
* **Surgical Attenuation**: Lowers the gain of the selected time-frequency bounding box (down to -100 dB).
* **Coherent Phase Interpolation**: Reconstructs missing/corrupted spectral areas by propagating phase vectors from boundaries using linear unwrapping, avoiding phase cancellations.

### Restoration Controls Screenshot

![Restoration Controls Panel Screenshot](./restoration_tools.png)

---

# 12. Loudness & Broadcast Compliance

## Broadcast Standards

The editor fully supports:

* ITU-R BS.1770-4
* EBU R128

## Loudness Targets

Broadcast:
-23 LUFS / -24 LUFS

Podcast:
-16 LUFS Stereo / -18 LUFS Mono

Streaming:
-14 LUFS

## Loudness Report

Real-time measuring values are displayed on the GUI panel under the meter displays, showing current integrated loudness in LUFS.

---

# 13. Exporting Audio

## Export Formats

* WAV (PCM 16-bit, 24-bit, 32-bit Float)
* FLAC (lossless compressed formats preserving metadata)

## Export Procedure

1. File → Export Audio (or click the **Export** button).
2. Select output format (WAV/FLAC) and resolution (16/24/32-bit).
3. Set optional sample rate conversion (e.g. convert 96 kHz to 48 kHz).
4. Configure Loudness normalization (LUFS target).
5. Enable TPDF dither if exporting to integer PCM formats.
6. Click **Export** to render on a background thread.

### Export Settings Window Screenshot

![Export Settings Window Screenshot](./export_window.png)

## Recommended Settings

Broadcast WAV:
48 kHz / 24-bit

Podcast:
44.1 kHz / 16-bit or 24-bit WAV

Archive:
FLAC (24-bit) preserving iXML metadata

---

# 14. Keyboard Shortcuts

| Action | Shortcut |
| :--- | :--- |
| Open File | `Ctrl + O` |
| Save / Export | `Ctrl + S` |
| Play / Pause Toggle | `Spacebar` |
| Stop Playback | `Esc` |
| Undo Spectral Edit | `Ctrl + Z` |
| Redo Spectral Edit | `Ctrl + Y` |
| Attenuate Selection | `Delete` or `Backspace` |
| Zoom In Waveform | `Ctrl + Mouse Wheel Up` |
| Zoom Out Waveform | `Ctrl + Mouse Wheel Down` |

---

# 15. Preferences & Settings

## Audio Settings

Configure:

* WASAPI output device selection
* Buffer size (128 to 1024 samples)
* Default playback sample rate

## User Interface

Customize:

* Spectrogram color mapping (Magma heat map)
* Linear vs. Logarithmic frequency display scale
* Waveform peak-envelope drawing resolution

## Project Defaults

Configure:

* Default export directory
* Preset storage folders
* Update allowlist domains (`github.com`, `raw.githubusercontent.com`)

---

# 16. Performance Optimization

## Improving Playback Performance

* Store and process files directly on SSDs.
* Set playback buffer size to 512 samples in the Preferences panel.
* Avoid running heavy background processes.

## Large Project Recommendations

* Limit the spectrogram visual range when processing long recordings.
* The editor uses adaptive hop-sizing (STFT window hops) to automatically limit columns under 2048, maintaining UI frame rates above 60 FPS on files up to 10 minutes long.

---

# 17. Troubleshooting

## No Audio Output

Check:

* Correct WASAPI device is selected in preferences.
* Windows sound manager default device is active.
* Playback engine is not paused.

## Recording / Processing Failure

Verify:

* File permissions on the export directory.
* Sample rate matches one of the standard hardware resampler outputs (44.1k, 48k, 96k).

## High CPU Usage

Actions:

* Increase buffer size to 1024 samples.
* Disable unnecessary real-time preview stages (e.g., deactivate Wiener denoiser during quick editing).

---

# 18. Frequently Asked Questions

### Does the software edit destructively?

No. The standalone editor uses non-destructive memory-backed buffers for spectral edits (with full undo/redo history). Changes are only applied permanently when you write/export the final file.

### Can I recover deleted audio?

Yes. Use the undo history (`Ctrl + Z`) to restore spectral selections. In the event of a system crash, recovery data can be found in the scratch directory.

### Does it support VST plugins?

LanreAdagba-AudioEditor acts as a VST3 plugin itself, allowing you to run the entire restoration pipeline inside any VST3-compatible DAW host.

---

# 19. Technical Specifications

Maximum Tracks:
1 (Stereo/Mono Single Waveform Editor)

Maximum Sample Rate:
192 kHz

Maximum Bit Depth:
32-bit Float

Supported Plugin Formats:

* VST3 (compiled plug-in wrapper target)

Supported Loudness Standards:

* EBU R128
* ITU-R BS.1770-4
* ATSC A/85

---

# 20. Support Information

Documentation:
https://www.lanreadagba.com/docs

Knowledge Base:
https://www.lanreadagba.com/support/kb

Support Email:
[support@lanreadagba.com](mailto:support@lanreadagba.com)

Version:
1.0.0

Build:
2026.06.23

Copyright:
© 2026 LanreAdagba. All Rights Reserved.
