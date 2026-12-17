# Whistle Dataset Directory Outline / 口哨训练数据集目录说明

This directory stores sliced audio clips for training the on-device ESP32-S3 INT8 MLP classifier.

- **Included (Reference Only)**: **670 positive whistle clips** across the 6 core commands (`on/`, `off/`, `bright/`, `dim/`, `warm/`, `cool/`) are included so you can preview each gesture contour and test the training pipeline immediately. **Please treat the author's whistle recordings as reference only** — because whistle tone, pitch span, and room acoustics differ by person, we strongly recommend **adding your own whistle recordings (or custom commands) on top of them, or replacing them and re-recording the full dataset from scratch**.
- **Excluded for Privacy (You Must Record)**: All **negative/background sample folders (`neg_*`) are intentionally empty** because ambient recordings may contain personal speech or household audio. **Please record your own negative samples** using the lamp's Web Recorder (`http://<device-ip>/`) and slice them with `recorder/tools/clip_dataset_qt.py` before deploying to real hardware so the `reject` class can suppress false triggers.

本目录用于存放切片后的训练音频：

- **已附带（仅作参考）**：包含 6 类核心口哨指令（`on/`、`off/`、`bright/`、`dim/`、`warm/`、`cool/`）共 **670 条作者口哨参考切片**，可用于试听手势风格或快速跑通训练流程。**作者的口哨音仅能作为参考**——不同人的吹奏习惯、音色和桌面声学环境差异较大，强烈建议**在现有基础上追加录制自己的口哨样本（或扩展新指令），甚至清空参考样本后完全重新录制**，以获得更稳定的实机识别体验。
- **未包含（需自行录制）**：出于个人隐私保护，**所有 `neg_*` 负面/环境样本目录均为空**（这类音频可能包含人声或环境隐私）。请务必通过台灯内嵌 Web 录音页面（`http://<设备IP>/`）录制你所在环境的负样本，并使用 `recorder/tools/clip_dataset_qt.py` 切片后放入对应目录，再训练并部署模型。

---

## Audio Format & Naming Convention / 音频格式与命名规范

- **WAV Format / 格式要求**：`16000 Hz` / `Mono (单声道)` / `16-bit Signed PCM`
- **Filename Pattern / 文件命名**：`<cmd>_<user>_<seq>.wav`
  - Example / 示例：`on/on_user01_001.wav`, `bright/bright_user02_015.wav`, `neg_speech/neg_speech_user02_003.wav`
  - The included reference clips use `user01`. When appending your own clips, set a different User ID (e.g., `user02`) in `clip_dataset_qt.py` so `stratified_split` balances per user properly.

---

## Class Directory Outline / 分类目录大纲

### 1. Core Whistle Commands (6 Classes — Reference Clips Included) / 核心控制口哨（6 类 · 已含参考样本）

| Directory / 目录 | Included Clips / 已含参考条数 | Class ID | Whistle Gesture / 口哨手势 | Lamp Action / 灯光动作 | Runtime Path / 识别路径 |
|---|---:|---:|---|---|---|
| `on/` | `127` | `0` | Smooth upward glide (平滑上滑音) | Turn ON (开灯) | Gesture MLP (手势路) |
| `off/` | `156` | `1` | Smooth downward glide (平滑下滑音) | Turn OFF (关灯) | Gesture MLP (手势路) |
| `bright/` | `127` | `2` | Ascending small-step melody (上行小步阶梯，如 1-2-3) | Brightness Up (调亮) | Gesture MLP (手势路) |
| `dim/` | `117` | `3` | Descending small-step melody (下行小步阶梯，如 3-2-1) | Brightness Down (调暗) | Gesture MLP (手势路) |
| `warm/` | `64` | `4` | Sustained high-pitched whistle (持续高音，高于参考音) | Warmer / Lower CCT (调暖/降色温) | Real-time Sustain (实时路) |
| `cool/` | `79` | `5` | Sustained low-pitched whistle (持续低音，低于参考音) | Cooler / Higher CCT (调冷/升色温) | Real-time Sustain (实时路) |

> **Tip / 提示**：`on` / `off` are automatically span-augmented during training (`0.40x ~ 0.85x`) so the classifier learns **smooth vs. stepped contour texture** rather than pitch span shortcuts.
>
> 训练时会自动对 `on` / `off` 做跨度缩放增广（`0.40x ~ 0.85x`），促使模型学习平滑滑音与阶梯音的轮廓差异，避免依赖音高跨度捷径。

### 2. Negative / Rejection Samples (`neg_*` → `reject`, Class ID `9` — Please Record Your Own) / 负样本（空目录 · 请自行录制）

All `neg_*` subdirectories (except `neg_misc`) are automatically mapped to the `reject` class (`ID = 9`) during training to suppress false triggers from ambient noise. **None are included in this repo for privacy — please record 50–150+ clips in your real environment before deploying.**

除 `neg_misc` 外，所有 `neg_*` 子目录在训练时会自动合并为 `reject` 拒绝类（`ID = 9`），用于抑制环境误触发。**出于隐私未附带任何负样本，请务必自行录制 50～150 条以上环境干扰音频后再用于实机部署。**

| Directory / 目录 | Status / 状态 | Content / 内容说明 | Included in Default Training / 默认参与训练 |
|---|---|---|---|
| `neg_ac/` | Empty (请自行录制) | Air conditioner, fan, computer hum (空调/风扇/底噪) | Yes (`reject`) |
| `neg_speech/` | Empty (请自行录制) | Human speech, TV/music background (人声/说话/音乐) | Yes (`reject`) |
| `neg_cough/` | Empty (请自行录制) | Coughing, throat clearing, clapping (咳嗽/拍手/突发声) | Yes (`reject`) |
| `neg_blow/` | Empty (请自行录制) | Blowing air without whistle tone (纯吹气声) | Yes (`reject`) |
| `neg_misc/` | Empty (可选) | Inverted silence/gap clips from slicer (切片工具反选的背景静音段) | Excluded by default (`load_dataset`) to prevent reject class over-dominance |

### 3. Extended Command Slots (Optional / Reserved) / 扩展命令槽位（预留）

The model output layer reserves Class IDs `6` (`ext_135`), `7` (`ext_up_down`), and `8` (`ext_down_up`), which are disabled by default in firmware via `APP_ENABLED_CMD_MASK = 0x3F` (`driver_fw/components/app_config/include/app_config.h`). You can create matching subdirectories here if you wish to collect new whistle commands and enable their bits in `APP_ENABLED_CMD_MASK`.

---

## Quick Verification / 数据集自检

After adding your negative samples and custom whistle recordings, run:

```bash
cd recorder
uv run python -m src.verify_dataset data/clips
```
