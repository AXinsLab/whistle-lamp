# Whistle Lamp — On-Device AI Whistle-Controlled Desk Lamp

[中文](README_CN.md) | English

An open-source dual-color-temperature eye-care desk lamp controlled locally by **whistle gestures** on an **ESP32-S3** microcontroller — no cloud service, no wake-word server, and low-latency on-device DSP + INT8 MLP inference. It integrates a ZTS6672 I2S MEMS microphone, dual-channel Hi6000B constant-current LED boost drivers (2700K Warm + 5000K Cool), dual-channel MOSFET NTC temperature monitoring, an embedded single-page Web UI (lamp control, browser WAV recorder, live telemetry & logs), and A/B OTA updates with automatic rollback.

Copyright Notice: This project allows users to view, use, and modify the source code. Commercial use of the project or its derivatives (e.g., selling, profiting as part of commercial services) is prohibited. When using or distributing (including modified versions), the original copyright and license statement must be retained (attribution required).

<!-- PROJECT SHIELDS -->

[![MCU][mcu-shield]][mcu-url]
[![ESP-IDF][idf-shield]][idf-url]
[![License][license-shield]][license-url]
[![BiliBili][bilibili-shield]][bilibili-url]
[![Contributors][contributors-shield]][contributors-url]
[![Forks][forks-shield]][forks-url]
[![Stargazers][stars-shield]][stars-url]
[![Issues][issues-shield]][issues-url]

<!-- PROJECT HEADER -->
<br />

<p align="center">
  <a href="https://github.com/AXinsLab/whistle-lamp">
    <img src="Images/Logo.png" alt="Logo" width="80" height="80">
  </a>
  <h3 align="center">AXin Lab</h3>
  <p align="center">
    Never stop tinkering. AXin is dedicated to DIYing products we want but can't afford~
    <br />
    <a href="https://github.com/AXinsLab/whistle-lamp"><strong>Explore the documentation »</strong></a>
    <br />
    <br />
    <a href="https://github.com/AXinsLab/whistle-lamp">View Demo</a>
    ·
    <a href="https://github.com/AXinsLab/whistle-lamp/issues">Report Bug</a>
    ·
    <a href="https://github.com/AXinsLab/whistle-lamp/issues">Request Feature</a>
  </p>
</p>

## Table of Contents

- [Important Notes](#important-notes)
- [Whistle Interaction Guide](#whistle-interaction-guide)
- [Hardware Architecture](#hardware-architecture)
- [File Directory Description](#file-directory-description)
- [Firmware Download, Build & Flashing](#firmware-download-build--flashing)
  1. [Option A: Flash Prebuilt Merged Firmware (No Compilation)](#option-a-flash-prebuilt-merged-firmware-no-compilation)
  2. [Option B: Build & Flash from Source (ESP-IDF v5.5.x)](#option-b-build--flash-from-source-esp-idf-v55x)
- [Custom Whistle Training & Export Pipeline](#custom-whistle-training--export-pipeline)
  1. [One-Command Environment Setup (`uv`)](#1-one-command-environment-setup-uv)
  2. [Record Audio via Built-in Web UI](#2-record-audio-via-built-in-web-ui)
  3. [Slice Audio with the Qt Slicing Tool](#3-slice-audio-with-the-qt-slicing-tool)
  4. [Dataset Directory Outline](#4-dataset-directory-outline)
  5. [Turnkey Training, INT8 Quantization & Export Notebook](#5-turnkey-training-int8-quantization--export-notebook)
  6. [Rebuild & Deploy to ESP32-S3](#6-rebuild--deploy-to-esp32-s3)
- [Frameworks & Dependencies](#frameworks--dependencies)
- [Author](#author)
- [License](#license)

---

### Important Notes

**Current Open-Source Scope & Roadmap:**
1. **Driver Board (`driver_fw`)**: Complete ESP32-S3-MINI-1U-N4R2 firmware with ZTS6672 I2S audio pipeline, DSP + INT8 MLP whistle recognition, dual-channel Hi6000B PWM dimming, NVS state persistence, embedded Web UI / WAV recorder / live debug telemetry, dual NTC temperature monitor, and A/B OTA with rollback.
2. **Reference Whistle Clips & Custom Training**: The firmware ships with a baseline `model_data.h`, and `recorder/data/clips/` includes **670 reference whistle clips** across the 6 core commands (`on`, `off`, `bright`, `dim`, `warm`, `cool`) so you can inspect the audio style or run the training notebook right away. **Treat the author's whistle clips as reference only** — because whistle timbre, pitch habits, and room acoustics vary widely, we strongly recommend **adding your own whistle recordings on top of them, or re-recording the entire dataset from scratch** for reliable real-world accuracy.
3. **Privacy Notice & Required Negative Samples**: Personal Wi-Fi credentials (`wifi_credentials.h`) and **negative/ambient recordings (`neg_*`) are intentionally excluded** for privacy (ambient clips may contain voice or personal background audio). Before deploying a newly trained model to your lamp, **you must record your own negative samples** (speech, fan/AC hum, coughing, clapping, blowing air, etc.) into `recorder/data/clips/neg_*` so the `reject` class can suppress false triggers.
4. **Planned / Deferred Features**:
   - External wireless rotary controller (ESP32-C3 + ESP-NOW) — *not yet implemented*
   - Active NTC over-temperature derating / shutdown — *currently read-only temperature monitoring*

---

### Whistle Interaction Guide

The recognition engine runs entirely on **Core 0** using a dual-path design (gesture classifier + real-time sustained pitch tracker) with pure-tone gating, rejection class, confidence threshold (`0.85`), and debounce (`1000 ms`) to minimize false triggers:

| Function | Whistle Gesture | Recognition Path | Class Directory |
|---|---|---|---|
| **Turn ON** | Smooth upward glide | Gesture MLP (`39→64→32→10`) | `on/` |
| **Turn OFF** | Smooth downward glide | Gesture MLP (`39→64→32→10`) | `off/` |
| **Brightness Up** | Ascending small-step melody (e.g., 1-2-3) | Gesture MLP (`39→64→32→10`) | `bright/` |
| **Brightness Down** | Descending small-step melody (e.g., 3-2-1) | Gesture MLP (`39→64→32→10`) | `dim/` |
| **Warmer (Lower CCT)** | Sustained high whistle (above reference pitch) | Real-time sustain path | `warm/` |
| **Cooler (Higher CCT)** | Sustained low whistle (below reference pitch) | Real-time sustain path | `cool/` |

---

### Hardware Architecture

| Subsystem | Key Component | Specification / Pinout |
|---|---|---|
| **MCU** | `ESP32-S3-MINI-1U-N4R2` | 4 MB Quad Flash + 2 MB Quad PSRAM (`CONFIG_SPIRAM_MODE_QUAD=y`) |
| **MEMS Microphone** | `ZTS6672` | Standard I2S (`SELECT=GND`, `CONFIG=NC`); `GPIO35` BCLK, `GPIO36` LRC, `GPIO37` DATA; 32 kHz / 32-bit slot → 2:1 FIR downsampled to 16 kHz mono |
| **LED Boost Drivers** | 2× `Hi6000B` + 2× `CSD19538Q2` | 4 kHz / 13-bit PWM dimming; `GPIO2` = 2700K Warm, `GPIO1` = 5000K Cool |
| **MOSFET Temp Sensing** | 2× `HNTC0603-103F3450FA` | 10 kΩ NTC divider (`2.2 kΩ` pull-up); `GPIO8` = 5000K MOS, `GPIO9` = 2700K MOS (1 Hz ADC1 oneshot) |
| **Power Supply** | `CH221K` + `LGS5145` | USB-C PD sink trigger + buck converter for 3.3 V logic rail |

**Core Isolation Design:**
- **Core 0 (Real-time Audio)**: `audio_capture` (I2S + FIR) → `dsp_pipeline` (bandpass + pre-emphasis + aligned FFT + 8-dim frame features) → `whistle_detect` / `whistle_model` (INT8 MLP).
- **Core 1 (Control & Network)**: `lamp_control` (serialized FreeRTOS queue + LEDC ramp + NVS), `net_wifi` (STA), `http_server` / `ctrl_web` / `recorder_ws` / `web_debug`, `ntc_monitor`, `ota_update`.

---

### File Directory Description

```text
whistle-lamp
├── README.md                              # English documentation
├── README_CN.md                           # Chinese documentation
├── LICENSE                                # MIT License
├── .gitignore
├── Images/                                # Project logo and visual assets
│   └── Logo.png
├── 3DModels/                              # 3D printable enclosure parts
│   ├── 1.stp
│   └── 2.stp
├── BOM/                                   # Bill of Materials (Driver Board V4.0 / PCB7)
│   └── BOM_Driver Board V4.0_PCB7_2026-08-12.xlsx
├── PCB/                                   # Manufacturing Gerber files
│   └── Gerber_PCB7_2026-08-13.zip
├── schematic/                             # Driver board schematic PDF
│   └── driver_board.pdf
├── datasheet/                             # Component datasheets (ZTS6672, Hi6000B, CSD19538Q2, NTC)
├── config/                                # Shared DSP algorithm parameters (Python & C)
│   └── dsp_params.json
├── driver_fw/                             # ESP32-S3 firmware (ESP-IDF v5.5.x)
│   ├── firmware/                          # Prebuilt merged firmware ready to flash at 0x0
│   │   └── whistle_lamp_driver_full.bin   # Bootloader + partition table + ota_data + app
│   ├── CMakeLists.txt
│   ├── partitions.csv                     # 4 MB Flash with dual A/B OTA (ota_0 / ota_1)
│   ├── sdkconfig.defaults
│   ├── main/                              # Entry point (app_main.c)
│   ├── components/                        # Modular firmware components
│   │   ├── app_config/                    # Central config & wifi_credentials.h.example
│   │   ├── audio_capture/                 # ZTS6672 I2S capture + FIR downsampler
│   │   ├── dsp_pipeline/                  # Aligned ESP-DSP FFT + 8-dim frame features
│   │   ├── whistle_detect/                # Pure-tone gating + dual-path state machine
│   │   ├── whistle_model/                 # INT8 MLP inference + exported model_data.h
│   │   ├── lamp_control/                  # Core 1 command queue, CCT mixing, LEDC ramp, NVS
│   │   ├── ctrl_web/                      # Embedded single-page Web UI (control/record/debug)
│   │   ├── recorder_ws/                   # /audio WebSocket PCM streaming + lease arbitration
│   │   ├── ntc_monitor/                   # Dual-channel NTC R-T lookup & 1 Hz monitor
│   │   ├── web_debug/                     # Volatile RAM log FIFO + live telemetry API
│   │   ├── net_wifi/                      # Wi-Fi STA connection with SoftAP fallback
│   │   ├── wifi_prov/                     # SoftAP captive portal (WhistleLamp-XXXXXX -> 192.168.4.1) & NVS creds
│   │   ├── http_server/                   # Shared HTTP/WS server
│   │   └── ota_update/                    # HTTP(S) A/B OTA + rollback verification
│   └── test_app/                          # QEMU Unity unit tests
└── recorder/                              # PC dataset slicing, training, quantization & export toolchain
    ├── pyproject.toml                     # uv project & dependencies
    ├── uv.lock                            # Locked reproducible dependency tree
    ├── verify_wav.py                      # WAV format verification utility
    ├── tools/
    │   ├── clip_dataset_qt.py             # High-performance PySide6 + pyqtgraph slicing GUI
    │   └── clip_core.py                   # Pure DSP candidate detection & slicing logic
    ├── src/
    │   ├── dsp.py                         # Python mirror of C DSP pipeline
    │   ├── gesture_features.py            # 39-dim gesture feature extractor + span augmentation
    │   ├── dataset.py                     # Dataset loader & stratified train/val split
    │   ├── train.py                       # Pure-NumPy MLP trainer (CLI)
    │   ├── export_to_c.py                 # Symmetric INT8 quantizer & C header exporter (CLI)
    │   ├── replay.py                      # Full-pipeline offline state-machine replay
    │   └── verify_dataset.py              # Dataset health & clipping audit
    ├── notebooks/
    │   └── whistle_train_and_export.ipynb # Turnkey end-to-end training -> INT8 -> model_data.h notebook
    ├── data/
    │   └── clips/                         # 670 reference whistle clips (6 commands) + empty neg_* folders + outline README
    └── tests/                             # pytest unit tests
```

---

### Firmware Download, Build & Flashing

#### Option A: Flash Prebuilt Merged Firmware (No Compilation)

If you want to get started immediately without installing ESP-IDF, download the prebuilt merged firmware image:
- **[driver_fw/firmware/whistle_lamp_driver_full.bin](driver_fw/firmware/whistle_lamp_driver_full.bin)** (built cleanly with ESP-IDF v5.5.4)

This merged `.bin` already includes the **bootloader (`0x0`), 4 MB A/B OTA partition table (`0x8000`), `ota_data_initial` (`0xf000`), application (`0x20000`), SoftAP Wi-Fi provisioning portal, and baseline INT8 whistle model**. Do **not** flash a separate partition table.

1. Connect the ESP32-S3 driver board to your PC and enter download mode (hold `BOOT`, press `EN/RST`, then release `BOOT`; on native USB-Serial-JTAG this may enter automatically).
2. Flash to offset **`0x0`** with [Espressif `esptool`](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/installation.html) (replace `<PORT>` with your actual serial port, e.g., `COM3` or `/dev/ttyACM0`):

```bash
esptool.py --chip esp32s3 --port <PORT> --baud 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_freq 80m --flash_size 4MB 0x0 driver_fw/firmware/whistle_lamp_driver_full.bin
```

3. Or flash with the **Espressif Flash Download Tool (Windows GUI)**:
   - Select ChipType: **`ESP32-S3`**
   - Add `whistle_lamp_driver_full.bin` at address **`0x0`** and check the box
   - Flash settings: **`DIO` / `80 MHz` / `4 MB`** (32 Mbit)
4. Reset / power-cycle the board after flashing completes.

##### First-Time Wi-Fi Setup (SoftAP Captive Portal)

1. On first boot (no Wi-Fi credentials stored in NVS, or if the previously saved Wi-Fi is unreachable after retries), the lamp automatically broadcasts an open Wi-Fi hotspot named **`WhistleLamp-XXXXXX`** (last 3 bytes of the MAC address).
2. Connect your phone or computer to **`WhistleLamp-XXXXXX`**. A captive portal page will pop up automatically; if not, manually open **`http://192.168.4.1/`** in your browser.
3. Enter your **2.4 GHz Wi-Fi SSID and password** and click **保存并连接 (Save & Connect)**.
4. The lamp saves your credentials into NVS and automatically reboots to join your Wi-Fi router. Check the assigned IP address in your router or serial monitor, then open **`http://<device-ip>/`** to use the embedded Web UI (lamp control, browser WAV recorder, dual NTC temperature monitor, live telemetry, and Web OTA).
5. Even before Wi-Fi is configured, **local whistle recognition and dual-channel dimming work offline immediately**.

---

#### Option B: Build & Flash from Source (ESP-IDF v5.5.x)

#### Prerequisites
- Install **ESP-IDF v5.5.x** (locked major/minor version; tested on v5.5.4).

#### 1. Configure Local Wi-Fi Credentials (Optional)
The firmware supports **SoftAP captive-portal provisioning** out of the box (credentials saved to NVS). If you prefer hardcoding fixed Wi-Fi credentials for development, copy the template header and fill in your 2.4 GHz Wi-Fi details (`wifi_credentials.h` is listed in `.gitignore` and will never be committed):

```bash
cd driver_fw/components/app_config/include
cp wifi_credentials.h.example wifi_credentials.h
```

Edit `wifi_credentials.h`:
```c
#define APP_WIFI_SSID  "YOUR_WIFI_SSID"
#define APP_WIFI_PASS  "YOUR_WIFI_PASS"
```

> Even if Wi-Fi is unavailable, local whistle recognition and lamp control continue to work offline.

#### 2. Build & Flash
```bash
cd driver_fw
idf.py set-target esp32s3
idf.py build
idf.py -p <PORT> flash monitor
```
*(Replace `<PORT>` with your actual serial port, e.g., `COM3` on Windows or `/dev/ttyACM0` on Linux.)*

#### 3. Access the Embedded Web UI & OTA
Once connected to Wi-Fi, the serial monitor prints the device IP address:
- Open `http://<device-ip>/` in your browser to control brightness/CCT, toggle whistle control, monitor dual-channel MOS temperatures, inspect live recognition telemetry/logs, **record 16 kHz WAV audio directly from the lamp's microphone**, or trigger **A/B OTA firmware updates**.

#### 4. Run Embedded Unit Tests (Optional, QEMU)
```bash
cd driver_fw/test_app
idf.py set-target esp32s3
idf.py build
idf.py qemu
```

---

### Custom Whistle Training & Export Pipeline

This repository includes **670 reference whistle clips** for the 6 core commands (`on`, `off`, `bright`, `dim`, `warm`, `cool`), while **negative sample folders (`neg_*`) are kept empty for privacy**. Because every person's whistle timbre and room acoustics differ:
- **Required**: Record your own **negative/background samples** (`neg_ac`, `neg_speech`, `neg_cough`, `neg_blow`, etc.) so the `reject` class prevents false triggers.
- **Strongly Recommended**: Treat the author's whistle recordings as a **reference only** — either **append your own whistle recordings (or new gestures)** on top of the reference clips, or **replace them and re-record your own complete dataset** for optimal recognition accuracy.

#### 1. One-Command Environment Setup (`uv`)
Install [uv](https://docs.astral.sh/uv/getting-started/installation/) if you don't have it yet, then run:

```bash
cd recorder
uv sync
```

This creates an isolated virtual environment with exact locked dependencies (`numpy`, `scipy`, `matplotlib`, `soundfile`, `pandas`, `PySide6`, `pyqtgraph`, `jupyterlab`, `ipykernel`, `pytest`).

Verify the installation:
```bash
uv run pytest
```

#### 2. Record Audio via Built-in Web UI
1. Power on the lamp and open `http://<device-ip>/` in a desktop or mobile browser.
2. Open the **Recorder** panel and record continuous long audio sessions:
   - **Negative samples (Required)**: Record real background noise in your room — talking/TV (`neg_speech`), AC/fan hum (`neg_ac`), coughing/clapping (`neg_cough`), and pure air blowing (`neg_blow`).
   - **Your own whistle commands (Strongly Recommended)**: Listen to the reference clips in `recorder/data/clips/` to match the gesture contours, then record your own `on`, `off`, `bright`, `dim`, `warm`, `cool` (30–50 whistles per class) to supplement or completely replace the reference clips.
3. Click **Stop & Download** to save standard `16 kHz / Mono / 16-bit PCM` WAV files to `recorder/data/`.

#### 3. Slice Audio with the Qt Slicing Tool
Launch the high-performance PySide6 + pyqtgraph slicing GUI:

```bash
cd recorder
uv run python tools/clip_dataset_qt.py
```

Key features & shortcuts:
- **Open WAV** (`recorder/data/*.wav`), select the target command label (e.g. `on`) and user ID (e.g. `user01`).
- **4 Slicing Modes**: Auto-detect whistle events, Invert background gaps, Fixed-length grid (great for ambient noise), and Fixed-length normalized.
- **Fast Review**: Click any candidate region to select, `Space` to preview playback, `←` / `→` to step through candidates, `Enter` to save, `Ctrl+Z` to undo, or click **Auto-Save All** (automatically skips clipped segments by default).
- Saved clips are automatically organized into `recorder/data/clips/<cmd>/<cmd>_<user>_<seq>.wav`.

#### 4. Dataset Directory Outline
The 6 core whistle folders already contain **670 reference clips** (for reference/quick testing), while all `neg_*` folders are intentionally empty and require your own recordings (see [recorder/data/clips/README.md](recorder/data/clips/README.md) for full details):

```text
recorder/data/clips/
├── on/           # [Included: 127 reference clips] Smooth upward glide (Turn ON)
├── off/          # [Included: 156 reference clips] Smooth downward glide (Turn OFF)
├── bright/       # [Included: 127 reference clips] Ascending small-step melody (Brightness Up)
├── dim/          # [Included: 117 reference clips] Descending small-step melody (Brightness Down)
├── warm/         # [Included:  64 reference clips] Sustained high whistle (Warmer CCT)
├── cool/         # [Included:  79 reference clips] Sustained low whistle (Cooler CCT)
├── neg_ac/       # [Empty — Please record] Fan / AC / background hum  -> mapped to reject
├── neg_speech/   # [Empty — Please record] Speech / TV / music        -> mapped to reject
├── neg_cough/    # [Empty — Please record] Cough / clap / impulse     -> mapped to reject
├── neg_blow/     # [Empty — Please record] Air blowing without tone   -> mapped to reject
└── neg_misc/     # [Empty — Optional]      Silence gaps (excluded from default training)
```

> **Note**: Author clips use `user01` in filenames (e.g., `on_user01_001.wav`). When supplementing with your own recordings, set a different User ID (e.g., `user02`) in `clip_dataset_qt.py`, or clear the reference clips and re-record everything with your own voice/whistle.

Optional dataset health check before training:
```bash
cd recorder
uv run python -m src.verify_dataset data/clips
```

#### 5. Turnkey Training, INT8 Quantization & Export Notebook
Launch the ready-to-run Jupyter Notebook:

```bash
cd recorder
uv run jupyter lab notebooks/whistle_train_and_export.ipynb
```

Click **Run All Cells** to execute the full end-to-end pipeline without changing any model architecture:
1. Loads `recorder/data/clips/` using `config/dsp_params.json` and visualizes waveform, bandpass+pre-emphasis, and 96-band mel spectrogram.
2. Extracts 39-dim gesture features (identical to ESP32 C DSP), applies `on`/`off` span augmentation, and performs stratified train/val split.
3. Trains the lightweight **`39 → 64 → 32 → 10` MLP** (pure NumPy, Adam + inverse-frequency class weights + Dropout + L2), restores the best validation checkpoint, and saves `recorder/data/model_fp32.npz`.
4. Plots the validation confusion matrix and per-class recall.
5. Calibrates activation scales, performs **symmetric INT8 quantization**, verifies FP32 vs. INT8 prediction agreement, and **directly exports** the C header to:
   `driver_fw/components/whistle_model/include/model_data.h`

*(Prefer CLI over Notebook? You can run the exact same pipeline with `uv run python -m src.train` followed by `uv run python -m src.export_to_c`.)*

#### 6. Rebuild & Deploy to ESP32-S3
After `model_data.h` is updated, rebuild and flash (or upload `driver_fw/build/whistle_lamp_driver.bin` via Web OTA):

```bash
cd driver_fw
idf.py build
idf.py -p <PORT> flash monitor
```

---

### Frameworks & Dependencies

- **Firmware**: [ESP-IDF v5.5.x](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/), `espressif/esp-dsp`, FreeRTOS, lwIP, ESP-HTTP-Server
- **ML & Audio Toolchain**: Python 3.10+, managed by [`uv`](https://docs.astral.sh/uv/), pure `numpy` + `scipy` (no PyTorch/TensorFlow required), `matplotlib`, `soundfile`, `pandas`, `PySide6`, `pyqtgraph`, `jupyterlab`

---

### Author

AXin Lab

Bilibili: @AXin实验室 · XiaoHongShu: @AXin实验室 · Xianyu: @AXin实验室

---

### License

This project is open-sourced under the **MIT License** (see [LICENSE](LICENSE) for full text). Please retain attribution and respect the non-commercial copyright notice above when redistributing or adapting hardware designs and project materials.

<!-- links -->
[contributors-shield]: https://img.shields.io/github/contributors/AXinsLab/whistle-lamp.svg?style=flat-square
[contributors-url]: https://github.com/AXinsLab/whistle-lamp/graphs/contributors
[forks-shield]: https://img.shields.io/github/forks/AXinsLab/whistle-lamp.svg?style=flat-square
[forks-url]: https://github.com/AXinsLab/whistle-lamp/network/members
[stars-shield]: https://img.shields.io/github/stars/AXinsLab/whistle-lamp.svg?style=flat-square
[stars-url]: https://github.com/AXinsLab/whistle-lamp/stargazers
[issues-shield]: https://img.shields.io/github/issues/AXinsLab/whistle-lamp.svg?style=flat-square
[issues-url]: https://github.com/AXinsLab/whistle-lamp/issues
[mcu-shield]: https://img.shields.io/badge/MCU-ESP32--S3-E7352C.svg?style=flat-square&logo=espressif&logoColor=white
[mcu-url]: https://www.espressif.com/en/products/socs/esp32-s3
[idf-shield]: https://img.shields.io/badge/ESP--IDF-v5.5.x-007EC6.svg?style=flat-square
[idf-url]: https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/
[license-shield]: https://img.shields.io/badge/License-MIT-blue.svg?style=flat-square
[license-url]: https://github.com/AXinsLab/whistle-lamp/blob/main/LICENSE
[bilibili-shield]: https://img.shields.io/badge/关注我-FB7299?logo=bilibili&logoColor=white
[bilibili-url]: https://space.bilibili.com/22865810
