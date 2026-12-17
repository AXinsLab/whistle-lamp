#pragma once

// ============================================================
// 口哨控制台灯 — 中央配置文件（嵌入式侧）
// 所有可配置参数集中于此，绝不在代码中散落魔数（AGENTS.md 工程约束）
// 算法侧参数见：config/dsp_params.json
// ============================================================

// ---- 启动模式（spec §10.1，调试期默认录音）----
typedef enum {
    MODE_RECORDING = 0,  // 开机直录（P1/P2 调试默认）
    MODE_NORMAL    = 1,  // 正常运行：口哨+遥控+Web（P4+ 默认）
    MODE_CONFIG    = 2,  // 历史兼容值；生产入口不使用、不启动 SoftAP
} app_boot_mode_t;

#define DEFAULT_BOOT_MODE        MODE_NORMAL

// ---- 调试开关（无控制器时独立调试驱动板，spec §10.1）----
// 固定 WiFi 凭据：真实值放 wifi_credentials.h（已 gitignore，绝不入库）。
// 仓库内只保留占位符。本地从 wifi_credentials.h.example 复制并填真实值即可。
#if defined(__has_include)
#  if __has_include("wifi_credentials.h")
#    include "wifi_credentials.h"
#  endif
#endif
#ifndef APP_WIFI_SSID
#  ifdef DEBUG_WIFI_SSID
#    define APP_WIFI_SSID        DEBUG_WIFI_SSID     // 兼容已有本地凭据文件
#  else
#    define APP_WIFI_SSID        "YOUR_WIFI_SSID"   // 占位符；勿在此填真实值
#  endif
#endif
#ifndef APP_WIFI_PASS
#  ifdef DEBUG_WIFI_PASS
#    define APP_WIFI_PASS        DEBUG_WIFI_PASS     // 兼容已有本地凭据文件
#  else
#    define APP_WIFI_PASS        "YOUR_WIFI_PASS"   // 占位符；勿在此填真实值
#  endif
#endif
#define DEBUG_FEATURE_LOG        1            // 1=串口打印实时帧级特征（调试期开，产品化默认关）
#define DEBUG_BYPASS_CLASSIFIER  0            // 1=只输出特征不分类（P2 调 DSP 用）
#define DEBUG_SKIP_PAIRING       1            // 1=跳过 ESP-NOW 配对（无控制器时）

// ---- ZTS6672 I2S 音频采集（最终硬件，PRD 2026-08-16）----
// ZTS6672 的 BCLK 规格下限为 2.048MHz。I2S 采用 32-bit 双槽，因此先以
// 32kHz 采集（32k * 2 * 32 = 2.048MHz），再在采集任务中 2:1 降采样到
// DSP/训练模型固定的 16kHz。不要把 APP_I2S_SAMPLE_RATE_HZ 改回 16kHz。
#define APP_SAMPLE_RATE_HZ       16000        // 下游 PCM/DSP 采样率
#define APP_I2S_SAMPLE_RATE_HZ   32000        // 麦克风物理采样率
#define APP_I2S_DOWNSAMPLE       (APP_I2S_SAMPLE_RATE_HZ / APP_SAMPLE_RATE_HZ)
#define APP_ZTS6672_BCLK_MIN_HZ  2048000      // 数据手册保证的最低工作 BCLK
#define APP_I2S_SLOT_COUNT        2            // 保留双槽，只在唤醒窗口结束时锁定一次有效 DMA 索引
#define APP_I2S_SLOT_BITS         32
#define APP_I2S_DMA_FRAMES        240
#define APP_ZTS6672_WAKE_MS       50           // 数据手册：sleep→active 最长 50ms
#define APP_I2S_STARTUP_DISCARD_MS 100        // ZTS6672 sleep→active 最长 50ms，留 2x 裕量
#define APP_I2S_FALLBACK_DMA_SLOT 0            // 唤醒窗口双槽完全相等时的保守回退；正常硬件不应触发

// ESP32-S3 以 32-bit slot 接收 ZTS6672 的 24-bit I2S 数据。麦克风在
// 24 个有效位后释放 DATA，低 8 位不可作为音频；只保留 DMA 字高 16 位。
#define APP_I2S_DMA_MSB_SHIFT    16
// 高 16 位转 PCM 后使用 16 倍固定数字增益。
#define APP_I2S_PCM_GAIN_BITS    4

// I2S 直流阻断滤波器参数
// IIR 一阶高通使用 Q(shift) 累加器，避免小直流偏置产生整数死区。
// shift=8 → 时间常数 256 样本 = 16ms @ 16kHz，截止 ~10 Hz，完全不影响音频
#define APP_I2S_HPF_SHIFT        8

// 最终 PCB：CONFIG 悬空=I2S；SELECT 接 GND=RIGHT channel。
#define APP_GPIO_I2S_BCLK        35           // ZTS6672 BCLK
#define APP_GPIO_I2S_WS          36           // ZTS6672 LRC
#define APP_GPIO_I2S_DIN         37           // ZTS6672 DATA
#define APP_RINGBUF_BYTES        (64 * 1024)  // 采集↔发送缓冲（存 PSRAM，H5）

// ---- WebSocket 录音服务（spec §8.2）----
#define APP_WS_URI               "/audio"
#define APP_HTTP_PORT            80
#define APP_RECORDER_LEASE_TIMEOUT_MS 10000  // 暂停/半开连接无活动时归还共享 PCM
#define APP_RECORDER_IDLE_POLL_MS 20          // 发送任务空闲/暂停轮询周期
#define APP_RECORDER_RINGBUF_WAIT_MS 100      // 单块 PCM 等待上限

// ---- 历史 wifi_prov 测试参数（生产 net_wifi 不引用，待 CLEAN-001 清理）----
#define APP_WIFI_AP_SSID_PREFIX  "WhistleLamp-"  // SoftAP SSID 前缀（+MAC 后 3 字节）
#define APP_WIFI_AP_PASS         ""              // 配网 AP 密码（空=开放，便于手机连接）
#define APP_WIFI_AP_CHANNEL      1               // SoftAP 信道
#define APP_WIFI_AP_MAX_CONN     4               // SoftAP 最大连接数
#define APP_WIFI_AP_IP           "192.168.4.1"   // SoftAP 网关/portal IP
#define APP_WIFI_STA_TIMEOUT_MS  15000           // 固定 STA 连接超时（ms）
#define APP_WIFI_STA_RETRY_MAX   5               // STA 连接重试次数
#define APP_WIFI_NVS_NAMESPACE   "wifi_cfg"      // NVS 命名空间
#define APP_WIFI_NVS_VERSION     1               // S10: NVS 凭据结构版本，升级兼容

// ---- OTA 升级（P5.5，spec §13）A/B 分区已在 P0 预留(H6: ota_0/ota_1)----
#define APP_OTA_HTTP_TIMEOUT_MS  20000           // OTA 下载 HTTP 超时（ms）
#define APP_OTA_SELFTEST_MS      8000            // 启动自检窗口（连网/灯控就绪）→ 标记有效

// ---- 任务/核分配（spec §3.2，执行手册 H7）----
// Core 0: 实时音频（I2S/FFT/特征/分类）
// Core 1: 网络与控制（WiFi/Web/ESP-NOW/灯控）
#define APP_CORE_AUDIO           0
#define APP_CORE_NET             1
#define APP_TASK_PRIO_CAPTURE    23   // 采集任务高优先级，保实时性
#define APP_TASK_PRIO_WS_SEND    10   // 发送任务中优先级

// ---- DSP 特征（P2 起用；占位，与 dsp_params.json 同步）----
#define APP_BANDPASS_LOW_HZ      500          // 带通下截止
#define APP_BANDPASS_HIGH_HZ     5000         // 带通上截止（保留谐波）
#define APP_F0_SEARCH_LOW_HZ     600          // F0 搜索下限
#define APP_F0_SEARCH_HIGH_HZ    2400         // F0 搜索上限
#define APP_PREEMPHASIS_ALPHA    0.97f        // 预加重系数
#define APP_FRAME_LEN            512          // FFT 帧长（点数）
#define APP_HOP_LEN              256          // 帧步长（点数，50% 重叠）
#define APP_TIME_NORM_POINTS     32           // 轨迹时间归一化点数
#define APP_BANDPASS_Q           0.7071f      // biquad Q（2阶 Butterworth/RBJ）
#define APP_FEATURE_EPS          1e-9f        // 特征计算防零除小量（与 dsp.py 一致）

// ---- VAD / 防抖 / 置信度（P2 起用 VAD；防抖/置信度 P4 用）----
#define APP_VAD_ON_THRESHOLD     0.5f         // VAD 开启能量门限（归一化能量，相对值）
#define APP_VAD_OFF_THRESHOLD    0.3f         // VAD 关闭能量门限（滞回）
#define APP_VAD_NOISE_FLOOR_DB   -60.0f       // VAD 能量归一化的噪声底（dBFS，与 dsp.py 一致）
#define APP_VAD_DYNAMIC_RANGE_DB 40.0f        // VAD 能量归一化的动态范围（dB）
#define APP_CONFIDENCE_THRESHOLD 0.85f        // 分类置信度门限
#define APP_DEBOUNCE_MS          1000         // 同命令防抖窗口（ms）

// 已启用命令位掩码（bit i 置位 = cmd_id i 可驱动灯）。
// on/off/bright/dim/warm/cool = bit0..5 = 0x3F。扩展槽 ext_135/up_down/down_up
// (cmd_id 6/7/8) 暂无训练数据，默认禁用，防未训练输出神经元误动作（审查 A3）。
// 补齐 ext 样本重训后，把对应 bit 并入即可启用（如启用 ext_135: 0x3F | (1<<6)）。
#define APP_ENABLED_CMD_MASK     0x3F

// ---- 灯光控制（P3 起用）----
#define APP_GPIO_LED_WARM        2            // PWM_1，2700K / Hi6000B EN-DIM
#define APP_GPIO_LED_COOL        1            // PWM_2，5000K / Hi6000B EN-DIM
#define APP_LEDC_FREQ_HZ         4000         // Hi6000B 支持 >1kHz；4kHz 有规格曲线
#define APP_LEDC_DUTY_BITS       13           // 4kHz 下保留细腻调光分辨率
#define APP_LAMP_QUEUE_LENGTH    16           // 多来源命令统一投递到 Core 1
#define APP_TASK_PRIO_LAMP       8
#define APP_BRIGHTNESS_STEP      10           // 亮度调节步进（%）
#define APP_RAMP_MS              50           // 亮度/色温平滑过渡时长（ms）
#define APP_COLOR_TEMP_WARM_K    2700         // 暖白色温（K）
#define APP_COLOR_TEMP_COOL_K    5000         // 冷白色温（K）
#define APP_COLOR_TEMP_DEFAULT_K 4000         // 上电默认色温
#define APP_COLOR_TEMP_STEP_K    300          // 单次色温命令步进（K）
#define APP_COLOR_TEMP_CONT_K    50           // 持续音每次色温步进（K）
#define APP_COLOR_TEMP_STEP_MS   100          // 实时路色温调节步进间隔（ms）

// ---- MOS 温度只读监测（REQ-NTC-001 / NTC-001）----
#define APP_GPIO_NTC_COOL        8            // NTC_ADC_1，5000K 通道 MOS
#define APP_GPIO_NTC_WARM        9            // NTC_ADC_2，2700K 通道 MOS
#define APP_NTC_SUPPLY_MV        3300         // 分压桥标称电源；真机需对照标定
#define APP_NTC_PULLUP_OHM       2200         // 3.3V 到 ADC 连接点的上拉
#define APP_NTC_SAMPLE_COUNT     64           // 每秒每通道 ADC 平均次数
#define APP_NTC_SAMPLE_PERIOD_MS 1000         // Web 曲线 1Hz 更新
#define APP_NTC_SHORT_MV         20           // 接近 GND：NTC/走线短路
#define APP_NTC_OPEN_MV          3280         // 接近 3.3V：NTC/走线开路
#define APP_NTC_TASK_STACK_BYTES 4096
#define APP_TASK_PRIO_NTC        6            // Core 1，低于灯控/WS

// ---- 易失性 Web 调试（REQ-WEB-003 / WEB-002）----
#define APP_WEB_LOG_LINES        64           // 固定 FIFO，不写 Flash
#define APP_WEB_LOG_LINE_BYTES   192          // 单行含结尾 NUL
#define APP_WEB_LOG_API_LINES    24           // 单次响应上限，控制 httpd 堆峰值

// ---- 灯状态持久化（P5.7，spec §5.2）NVS 存亮度/色温/开关，上电恢复 ----
#define APP_LAMP_NVS_NAMESPACE   "lamp"       // NVS 命名空间
#define APP_LAMP_NVS_VERSION     1            // 结构版本（升级兼容）
#define APP_LAMP_NVS_FLUSH_MS    3000         // 写合并去抖：状态稳定 N ms 后才落盘（防擦写过频）

// ---- 控制器参数（P3 起用）----
#define APP_IDLE_TIMEOUT_MS      5000         // 控制器清醒→深睡超时（ms）
#define APP_BATTERY_LOW_MV       3200         // 电池低压警告（mV）
#define APP_BATTERY_CRIT_MV      3000         // 电池临界拒发（mV）
#define APP_PAIRING_TIMEOUT_MS   3000         // ESP-NOW 配对超时（ms）

// ---- ESP-NOW（P3 起用，spec §7）----
// Magic: "WL"（0x57='W', 0x4C='L'）用于过滤同频段其他设备
#define APP_ESPNOW_MAGIC_BYTE0   0x57
#define APP_ESPNOW_MAGIC_BYTE1   0x4C

// ---- 持续音检测参数（P4 起用）----
#define APP_SUSTAIN_STABLE_PCT   5            // F0 稳定阈值（±%，实时路）
#define APP_SUSTAIN_MIN_MS       300          // 最小持续时长（ms）
#define APP_REF_PITCH_DEFAULT_HZ 1200         // 冷启动参考音（Hz，兜底）
#define APP_REF_PITCH_HYSTERESIS 1            // 参考音滞回（半音数）
