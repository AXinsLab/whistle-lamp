# Whistle Lamp — 本地 AI 口哨控制智能台灯

中文 | [English](README.md)

基于 **ESP32-S3** 开发的本地端侧口哨控制双色温护眼台灯——无需云端、无需语音服务器，完全在芯片端完成实时 DSP 信号处理与 INT8 量化神经网络推理。硬件集成 ZTS6672 I2S MEMS 麦克风、双路 Hi6000B 恒流升压 LED 驱动（2700K 暖光 + 5000K 冷光）、双路 MOS 管 NTC 温度监测，软件内置单页 Web 控制台（控灯、浏览器端 WAV 录音、实时特征遥测与日志）以及支持自动回滚的 A/B 双分区 OTA 升级。

版权说明：本项目允许用户查看、使用、修改源代码。禁止将项目或其衍生作品用于商业目的（例如：销售、作为商业服务的一部分盈利）。用户在使用或分发（包括修改版）时，必须保留原始版权和许可声明（注明出处）。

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
  <h3 align="center">AXin实验室</h3>
  <p align="center">
    生命不息，折腾不止，Axin致力于DIY想要又买不起的产品~
    <br />
    <a href="https://github.com/AXinsLab/whistle-lamp"><strong>探索本项目的文档 »</strong></a>
    <br />
    <br />
    <a href="https://github.com/AXinsLab/whistle-lamp">查看Demo</a>
    ·
    <a href="https://github.com/AXinsLab/whistle-lamp/issues">报告Bug</a>
    ·
    <a href="https://github.com/AXinsLab/whistle-lamp/issues">提出新特性</a>
  </p>
</p>

## 目录

- [重点提示](#重点提示)
- [口哨交互操作](#口哨交互操作)
- [硬件架构与关键器件](#硬件架构与关键器件)
- [文件目录说明](#文件目录说明)
- [固件下载、编译与烧录教程](#固件下载编译与烧录教程)
  1. [方式一：直接烧录预编译完整固件（免编译）](#方式一直接烧录预编译完整固件免编译)
  2. [方式二：从源码编译烧录（ESP-IDF v5.5.x）](#方式二从源码编译烧录esp-idf-v55x)
- [口哨数据集采集、切片、训练与一键导出全流程](#口哨数据集采集切片训练与一键导出全流程)
  1. [一键配置 Python 虚拟环境（uv）](#1-一键配置-python-虚拟环境uv)
  2. [通过台灯内嵌 Web 页面录制原声](#2-通过台灯内嵌-web-页面录制原声)
  3. [使用 Qt 口哨切片工具切分数据集](#3-使用-qt-口哨切片工具切分数据集)
  4. [口哨训练数据集目录大纲](#4-口哨训练数据集目录大纲)
  5. [运行一键训练、INT8 量化与 ESP32 导出 Notebook](#5-运行一键训练int8-量化与-esp32-导出-notebook)
  6. [重新编译烧录或 Web OTA 部署](#6-重新编译烧录或-web-ota-部署)
- [使用的框架与依赖](#使用的框架与依赖)
- [作者](#作者)
- [版权说明](#版权说明)

---

### 重点提示

**当前开源范围与开发进度：**
1. **驱动板固件（`driver_fw`）**：已完整开源基于 ESP32-S3-MINI-1U-N4R2 的驱动板源码，包含 ZTS6672 I2S 音频采集、DSP 特征提取、INT8 MLP 口哨识别、双路 Hi6000B PWM 调光、NVS 断电记忆、内嵌控灯/录音/调试单页 Web、双路 NTC 温度监测及 A/B OTA 回滚。
2. **参考口哨样本与个性化训练**：固件自带一份可直接编译的基线 `model_data.h`，同时 `recorder/data/clips/` 下已附带 **670 条 6 类核心口哨参考切片**（`on`、`off`、`bright`、`dim`、`warm`、`cool`），方便你试听手势风格或直接跑通训练流程。**作者的口哨样本仅作为参考**——由于每个人的口哨音色、音高习惯与桌面声学环境差异较大，强烈建议**在现有基础上追加录制你自己的口哨样本（或新增手势指令），甚至完全重新录制整套数据集**，以获得最佳实机识别率。
3. **隐私说明与必需的负样本采集**：出于隐私保护，仓库中不包含真实 Wi-Fi 凭据（`wifi_credentials.h`）以及**所有负面/环境噪声样本（`neg_*`）**（此类录音可能包含人声或个人环境隐私）。在将重新训练的模型部署到真机前，**请务必自行录制你所在环境的负样本**（如说话声、空调/风扇底噪、咳嗽拍手、纯吹气声等）并放入 `recorder/data/clips/neg_*`，否则 `reject` 拒绝类缺少训练数据，容易导致环境误触发。
4. **后续规划功能**：
   - 外置无线旋钮控制器（ESP32-C3 + ESP-NOW）—— *暂未开发*
   - NTC 过温自动降额/关断保护 —— *当前版本为只读温度监测与曲线显示*

---

### 口哨交互操作

识别链路独占 **Core 0** 运行，采用“手势分类路 + 实时持续音路”双路架构，结合纯音门控、拒绝类（`reject`）、置信度门限（`0.85`）和防抖窗口（`1000 ms`）有效抑制环境误触发：

| 控制功能 | 口哨手势 | 识别路径 | 数据集目录 |
|---|---|---|---|
| **开灯** | 平滑上滑音 | 手势分类路（`39→64→32→10` MLP） | `on/` |
| **关灯** | 平滑下滑音 | 手势分类路（`39→64→32→10` MLP） | `off/` |
| **调亮** | 上行小步阶梯（如 1-2-3） | 手势分类路（`39→64→32→10` MLP） | `bright/` |
| **调暗** | 下行小步阶梯（如 3-2-1） | 手势分类路（`39→64→32→10` MLP） | `dim/` |
| **调暖（降色温）** | 相对参考音的持续高音 | 实时持续音路 | `warm/` |
| **调冷（升色温）** | 相对参考音的持续低音 | 实时持续音路 | `cool/` |

---

### 硬件架构与关键器件

| 模块 | 核心器件 | 规格与引脚定义 |
|---|---|---|
| **主控 MCU** | `ESP32-S3-MINI-1U-N4R2` | 4 MB Quad Flash + 2 MB Quad PSRAM（`CONFIG_SPIRAM_MODE_QUAD=y`） |
| **MEMS 麦克风** | `ZTS6672` | 标准 I2S（`SELECT=GND`、`CONFIG` 悬空）；`GPIO35` BCLK、`GPIO36` LRC、`GPIO37` DATA；32 kHz / 32-bit 采集后经 FIR 2:1 降采样至 16 kHz 单声道 |
| **双路 LED 驱动** | 2× `Hi6000B` + 2× `CSD19538Q2` | 4 kHz / 13-bit PWM 调光；`GPIO2` = 2700K 暖光、`GPIO1` = 5000K 冷光 |
| **MOS 温度监测** | 2× `HNTC0603-103F3450FA` | 10 kΩ NTC（`2.2 kΩ` 上拉分压）；`GPIO8` = 5000K MOS、`GPIO9` = 2700K MOS（1 Hz ADC1 采样） |
| **供电部分** | `CH221K` + `LGS5145` | USB-C PD 诱骗受电 + DC-DC 降压 3.3 V 逻辑供电 |

**双核隔离设计：**
- **Core 0（实时音频）**：`audio_capture`（I2S + FIR 降采样）→ `dsp_pipeline`（带通 + 预加重 + 16 字节对齐 ESP-DSP FFT + 8 维帧特征）→ `whistle_detect` / `whistle_model`（INT8 MLP）。
- **Core 1（控制与网络）**：`lamp_control`（FreeRTOS 串行队列 + LEDC 渐变 + NVS 持久化）、`net_wifi`、`http_server` / `ctrl_web` / `recorder_ws` / `web_debug`、`ntc_monitor`、`ota_update`。

---

### 文件目录说明

```text
whistle-lamp
├── README.md                              # 英文说明文档
├── README_CN.md                           # 中文说明文档
├── LICENSE                                # MIT 开源协议
├── .gitignore
├── Images/                                # 项目 Logo 与展示图片
│   └── Logo.png
├── 3DModels/                              # 3D 打印结构件模型
│   ├── 1.stp
│   └── 2.stp
├── BOM/                                   # 物料清单（驱动板 V4.0 / PCB7）
│   └── BOM_Driver Board V4.0_PCB7_2026-08-12.xlsx
├── PCB/                                   # 打板用 Gerber 文件
│   └── Gerber_PCB7_2026-08-13.zip
├── schematic/                             # 驱动板原理图 PDF
│   └── driver_board.pdf
├── datasheet/                             # 关键器件数据手册（ZTS6672、Hi6000B、CSD19538Q2、NTC）
├── config/                                # Python/C 双端共用 DSP 算法参数
│   └── dsp_params.json
├── driver_fw/                             # ESP32-S3 驱动板固件（ESP-IDF v5.5.x）
│   ├── firmware/                          # 预编译合并固件（直接烧录至 0x0）
│   │   └── whistle_lamp_driver_full.bin   # 包含 bootloader + 分区表 + ota_data + 主程序
│   ├── CMakeLists.txt
│   ├── partitions.csv                     # 4 MB Flash 双 OTA 分区表（ota_0 / ota_1）
│   ├── sdkconfig.defaults
│   ├── main/                              # 启动入口（app_main.c）
│   ├── components/                        # 模块化固件组件
│   │   ├── app_config/                    # 集中配置与 wifi_credentials.h.example
│   │   ├── audio_capture/                 # ZTS6672 I2S 采集与 FIR 降采样
│   │   ├── dsp_pipeline/                  # 对齐优化 FFT 与 8 维帧特征提取
│   │   ├── whistle_detect/                # 纯音门控与双路口哨状态机
│   │   ├── whistle_model/                 # INT8 MLP 推理与导出权重 model_data.h
│   │   ├── lamp_control/                  # Core 1 灯控队列、色温混合、LEDC 渐变与 NVS
│   │   ├── ctrl_web/                      # 内嵌单页 Web（控灯/录音/温度/调试）
│   │   ├── recorder_ws/                   # /audio WebSocket 实时推流与会话仲裁
│   │   ├── ntc_monitor/                   # 双路 NTC 查表插值与 1 Hz 监测
│   │   ├── web_debug/                     # 易失性 RAM 日志 FIFO 与识别遥测 API
│   │   ├── net_wifi/                      # Wi-Fi STA 连接（无凭据或失败自动回退 SoftAP 配网）
│   │   ├── wifi_prov/                     # SoftAP 热点配网（WhistleLamp-XXXXXX → 192.168.4.1）与 NVS 凭据存储
│   │   ├── http_server/                   # 共享 HTTP/WebSocket 服务器
│   │   └── ota_update/                    # HTTP(S) A/B OTA 与自检回滚
│   └── test_app/                          # QEMU Unity 单元测试
└── recorder/                              # PC 端切片、训练、量化与导出工具链
    ├── pyproject.toml                     # uv 虚拟环境与依赖配置
    ├── uv.lock                            # 锁定依赖版本，确保开箱即用
    ├── verify_wav.py                      # WAV 格式自检工具
    ├── tools/
    │   ├── clip_dataset_qt.py             # PySide6 + pyqtgraph 高性能口哨切片软件
    │   └── clip_core.py                   # 切片候选检测与纯逻辑核心
    ├── src/
    │   ├── dsp.py                         # 与 C 端一致的 Python DSP 管线
    │   ├── gesture_features.py            # 39 维手势特征提取与 span 增广
    │   ├── dataset.py                     # 数据集加载与分层切分
    │   ├── train.py                       # 纯 NumPy MLP 训练脚本（CLI）
    │   ├── export_to_c.py                 # INT8 对称量化与 C 头文件导出（CLI）
    │   ├── replay.py                      # 全链路离线状态机回放评估
    │   └── verify_dataset.py              # 数据集健康与削顶排查脚本
    ├── notebooks/
    │   └── whistle_train_and_export.ipynb # 开箱即用的一站式训练→量化→导出 Notebook
    ├── data/
    │   └── clips/                         # 670 条 6 类口哨参考切片 + 空 neg_* 负样本目录 + 数据规范说明
    └── tests/                             # pytest 单元测试
```

---

### 固件下载、编译与烧录教程

#### 方式一：直接烧录预编译完整固件（免编译）

如果不想搭建 ESP-IDF 编译环境，可以直接下载仓库中已打包好的合并固件：
- **[driver_fw/firmware/whistle_lamp_driver_full.bin](driver_fw/firmware/whistle_lamp_driver_full.bin)**（基于 ESP-IDF v5.5.4 干净编译）

该合并固件已完整包含 **bootloader（`0x0`）、4 MB 双 OTA 分区表（`0x8000`）、`ota_data_initial`（`0xf000`）、主程序（`0x20000`）、SoftAP 网页配网功能以及内置基线 INT8 口哨模型**，只需写入单个文件，无需单独烧录分区表。

1. 将 ESP32-S3 驱动板连接至电脑并进入下载模式（通常按住 `BOOT` 键后短按 `EN/RST` 复位键再松开 `BOOT`；部分板卡通过原生 USB-Serial-JTAG 可自动进入）。
2. 使用 [Espressif 官方 `esptool`](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/installation.html) 烧录至地址 **`0x0`**（将 `<COMx>` 替换为实际串口号，例如 Windows 下的 `COM3` 或 Linux 下的 `/dev/ttyACM0`）：

```bash
esptool.py --chip esp32s3 --port <COMx> --baud 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_freq 80m --flash_size 4MB 0x0 driver_fw/firmware/whistle_lamp_driver_full.bin
```

3. 若使用乐鑫官方图形化烧录工具 **Flash Download Tool**：
   - 芯片选择：**`ESP32-S3`**
   - 添加 `whistle_lamp_driver_full.bin`，烧录地址填写 **`0x0`** 并勾选左侧复选框
   - Flash 参数设置为：**`DIO` / `80 MHz` / `4 MB`**（32 Mbit）
4. 烧录完成后点击复位或重新上电即可运行。

##### 首次上电配网教程（SoftAP 热点配网）

1. 首次上电时（NVS 中尚未保存 Wi-Fi 凭据，或原路由器不可达导致连网失败后），台灯会自动开启一个开放 Wi-Fi 热点：**`WhistleLamp-XXXXXX`**（后缀为设备 MAC 后 3 字节）。
2. 用手机或电脑连接 **`WhistleLamp-XXXXXX`**，系统通常会自动弹出配网页面；若未自动弹出，请手动在浏览器访问 **`http://192.168.4.1/`**。
3. 在页面中填写你家 **2.4 GHz Wi-Fi 名称与密码**，点击 **保存并连接**。
4. 凭据会持久化保存到 NVS，设备随后自动重启并连接路由器。通过路由器后台或串口日志查看设备 IP 后，浏览器访问 **`http://<设备IP>/`** 即可完整使用 Web 控灯、在线 WAV 录音、双路温度曲线、实时调试日志和 A/B OTA 升级。
5. 即使尚未完成配网，**本地口哨识别与双路调光也会在上电后立即离线运行**。

---

#### 方式二：从源码编译烧录（ESP-IDF v5.5.x）

#### 环境要求
- 安装 **ESP-IDF v5.5.x**（本项目锁定 5.5 系列，已在 v5.5.4 验证通过）。

#### 1. 配置本地 Wi-Fi 凭据（可选）
开源版固件默认支持 **SoftAP 热点网页配网**（凭据存 NVS），不配置此文件也可直接编译使用。若开发调试阶段希望免配网直连固定路由器，可复制模板文件并填入 2.4 GHz Wi-Fi 信息（`wifi_credentials.h` 已被 `.gitignore` 忽略，不会被意外提交）：

```bash
cd driver_fw/components/app_config/include
cp wifi_credentials.h.example wifi_credentials.h
```

编辑 `wifi_credentials.h`：
```c
#define APP_WIFI_SSID  "你的WiFi名称"
#define APP_WIFI_PASS  "你的WiFi密码"
```

> 即使在断网环境下，本地口哨识别与控灯功能依然可以正常运行。

#### 2. 编译与烧录
```bash
cd driver_fw
idf.py set-target esp32s3
idf.py build
idf.py -p <COMx> flash monitor
```
*（将 `<COMx>` 替换为实际串口号，例如 Windows 下的 `COM3` 或 Linux 下的 `/dev/ttyACM0`。）*

#### 3. 使用内嵌 Web 控制台与 OTA
连网成功后，串口日志会打印设备 IP 地址：
- 在浏览器打开 `http://<设备IP>/`，即可在一个页面内完成**亮度/色温调节、口哨开关、双路 MOS 温度曲线查看、实时识别遥测/日志排查、浏览器端 16 kHz WAV 录音下载**，以及 **A/B 分区 OTA 固件升级**。

#### 4. 运行嵌入式单元测试（可选，QEMU）
```bash
cd driver_fw/test_app
idf.py set-target esp32s3
idf.py build
idf.py qemu
```

---

### 口哨数据集采集、切片、训练与一键导出全流程

仓库已附带 6 类核心口哨的 **670 条参考切片**（`on`、`off`、`bright`、`dim`、`warm`、`cool`），但出于隐私保护，**所有负样本目录（`neg_*`）均为空目录**。为确保你实际使用时的准确率与抗误触发能力：
- **必须补充**：请务必自行录制你所在房间的**负面/环境噪声样本**（`neg_ac`、`neg_speech`、`neg_cough`、`neg_blow` 等），让 `reject` 拒绝类有效过滤非口哨干扰。
- **强烈建议**：作者的口哨音频**仅作手势参考与快速跑通流程用**，建议你在现有基础上**追加录制自己的口哨样本或新增指令，甚至清空参考文件后完全重新录制**一套属于自己的数据集。

#### 1. 一键配置 Python 虚拟环境（`uv`）
先安装 [uv](https://docs.astral.sh/uv/getting-started/installation/)，然后进入 `recorder` 目录一键同步环境：

```bash
cd recorder
uv sync
```

该命令会自动依据 `pyproject.toml` 和 `uv.lock` 创建隔离虚拟环境并安装全部依赖（`numpy`、`scipy`、`matplotlib`、`soundfile`、`pandas`、`PySide6`、`pyqtgraph`、`jupyterlab`、`ipykernel`、`pytest`）。

运行测试确认环境正常：
```bash
uv run pytest
```

#### 2. 通过台灯内嵌 Web 页面录制原声
1. 台灯上电联网后，在电脑或手机浏览器打开 `http://<设备IP>/`。
2. 打开页面中的**录音**区域，分段录制连续长音频：
   - **负样本录制（必须）**：采集你桌面环境的常见干扰声——日常说话/电视音乐（`neg_speech`）、空调/风扇底噪（`neg_ac`）、咳嗽/拍手等突发声（`neg_cough`）以及纯吹气声（`neg_blow`）。
   - **专属口哨录制（强烈建议）**：可先试听 `recorder/data/clips/` 中附带的参考口哨了解音高走向，再亲自录制你自己的 `on`、`off`、`bright`、`dim`、`warm`、`cool`（建议每类连续吹 30～50 次，每次间隔半秒），用于追加训练或完全替换参考样本。
3. 点击**停止并下载**，即可获得标准的 `16 kHz / 单声道 / 16-bit PCM` WAV 文件，建议放到 `recorder/data/` 下。

#### 3. 使用 Qt 口哨切片工具切分数据集
一键启动高性能口哨切片软件（支持 10 分钟以上长录音实时缩放与语谱图浏览）：

```bash
cd recorder
uv run python tools/clip_dataset_qt.py
```

常用功能与快捷键：
- 打开长录音后，在右侧选择当前指令标签（如 `on`）与用户标识（如 `user01`）。
- 支持 **4 种切片模式**：自动检测口哨事件、反选背景间隙、定长网格（适合环境底噪）、定长归一。
- 波形上直接点击候选段即可选中；`空格` 试听、`←/→` 切换候选、`Enter` 保存、`Ctrl+Z` 撤销，也可点击**自动保存全部候选**（默认自动跳过削顶失真片段）。
- 切片会自动按 `<cmd>_<user>_<seq>.wav` 格式保存到 `recorder/data/clips/<cmd>/`。

#### 4. 口哨训练数据集目录大纲
仓库在 `recorder/data/clips/` 下已附带 6 类口哨的 **670 条参考切片**，并预置了所有负样本空目录（详细规范见 [recorder/data/clips/README.md](recorder/data/clips/README.md)）：

```text
recorder/data/clips/
├── on/           # [已含 127 条参考切片] 开灯：平滑上滑音
├── off/          # [已含 156 条参考切片] 关灯：平滑下滑音
├── bright/       # [已含 127 条参考切片] 调亮：上行小步阶梯（如 1-2-3）
├── dim/          # [已含 117 条参考切片] 调暗：下行小步阶梯（如 3-2-1）
├── warm/         # [已含  64 条参考切片] 偏暖：持续高音
├── cool/         # [已含  79 条参考切片] 偏冷：持续低音
├── neg_ac/       # [空目录 · 请自行录制] 负样本：空调/风扇/底噪  → 自动归入 reject
├── neg_speech/   # [空目录 · 请自行录制] 负样本：说话/电视/音乐  → 自动归入 reject
├── neg_cough/    # [空目录 · 请自行录制] 负样本：咳嗽/拍手/突发声 → 自动归入 reject
├── neg_blow/     # [空目录 · 请自行录制] 负样本：纯吹气声       → 自动归入 reject
└── neg_misc/     # [空目录 · 可选]      切片反选的静音间隙（训练时默认排除）
```

> **提示**：附带的参考切片文件名使用 `user01`（例如 `on_user01_001.wav`）。如果你希望在参考数据基础上追加自己的录音，请在切片工具中把用户标识改为 `user02` 等不同名称；更推荐熟悉手势后清空参考音频、完全使用自己的口哨数据重新训练。

训练前可选运行数据集体检脚本，排查格式异常或削顶样本：
```bash
cd recorder
uv run python -m src.verify_dataset data/clips
```

#### 5. 运行一键训练、INT8 量化与 ESP32 导出 Notebook
启动开箱即用的 Jupyter Notebook：

```bash
cd recorder
uv run jupyter lab notebooks/whistle_train_and_export.ipynb
```

点击 **Run All Cells（运行全部单元）**，即可在保持现有架构不变的前提下自动完成整套动作：
1. 读取 `config/dsp_params.json` 与 `recorder/data/clips/`，绘制原始波形、带通+预加重波形及 96-Band 梅尔频谱图。
2. 批量提取与 ESP32 端严格一致的 39 维手势特征，对 `on`/`off` 执行跨度增广，按类别分层划分训练/验证集。
3. 使用纯 NumPy 训练 **`39 → 64 → 32 → 10` 轻量 MLP**（Adam + 逆频率类权重 + Dropout + L2 正则化），恢复验证集最佳权重并保存 `recorder/data/model_fp32.npz`。
4. 绘制验证集混淆矩阵并输出逐类召回率。
5. 校准激活范围、执行 **INT8 对称量化**、完成 FP32 vs INT8 精度一致性对拍，并**自动覆盖导出**至 ESP32 固件头文件：
   `driver_fw/components/whistle_model/include/model_data.h`

*（若更习惯命令行，也可直接运行等价的 CLI 流程：`uv run python -m src.train` 与 `uv run python -m src.export_to_c`。）*

#### 6. 重新编译烧录或 Web OTA 部署
导出新的 `model_data.h` 后，回到 `driver_fw/` 重新编译并烧录（或直接将生成的 `driver_fw/build/whistle_lamp_driver.bin` 通过 Web 页面 OTA 升级到台灯）：

```bash
cd driver_fw
idf.py build
idf.py -p <COMx> flash monitor
```

---

### 使用的框架与依赖

- **嵌入式固件**：[ESP-IDF v5.5.x](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/)、`espressif/esp-dsp`、FreeRTOS、lwIP、ESP-HTTP-Server
- **PC 训练与切片工具链**：Python 3.10+、[`uv`](https://docs.astral.sh/uv/) 包管理、纯 `numpy` + `scipy`（无需安装 PyTorch/TensorFlow）、`matplotlib`、`soundfile`、`pandas`、`PySide6`、`pyqtgraph`、`jupyterlab`

---

### 作者

AXin实验室

Bilibili: @AXin实验室 · 小红书: @AXin实验室 · 闲鱼: @AXin实验室

---

### 版权说明

本项目采用 **MIT License** 开源（完整条款见 [LICENSE](LICENSE)）。在分发、二次开发硬件设计或项目资料时，请保留原始署名并遵守页首非商业使用声明。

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
