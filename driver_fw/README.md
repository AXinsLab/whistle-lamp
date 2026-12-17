# 驱动板固件 (ESP32-S3-MINI-1U-N4R2)

- **ESP-IDF: v5.5.x**（全项目锁定，勿擅自升级大版本）
- 目标芯片: esp32s3
- PSRAM: 2MB Quad-SPI（**CONFIG_SPIRAM_MODE_QUAD**，非 Octal）
- Flash: 4MB，分区表含双 OTA + nvs

## 构建

```bash
# 首次或切换 target 时
idf.py set-target esp32s3
idf.py build
```

## 烧录与监视

```bash
idf.py -p <COMx> flash monitor
```

> Windows：先确认设备管理器中 USB-Serial-JTAG / CDC 的 COM 号。

## 单元测试

```bash
cd test_app
idf.py set-target esp32s3
idf.py build
idf.py qemu
# 当前期望："23 Tests 0 Failures 0 Ignored" / OK
```

QEMU 只证明纯逻辑，不初始化真实 I2S、LEDC、WiFi、OTA 或 NTC ADC。NTC 的分压/R-T 查表参与 QEMU，ADC1 oneshot 与 eFuse 校准只在主固件编译和真机验收。

## 配网与设备 Web

首次上电无 Wi-Fi 凭据（或连接失败）时，设备会自动开启开放热点 `WhistleLamp-XXXXXX`，连接后访问 `http://192.168.4.1/` 即可填写 2.4G Wi-Fi 并保存到 NVS。连网成功后访问 `http://<设备IP>/`，同一内嵌页面提供控灯、浏览器端 WAV 录音、双路 60 秒温度曲线和只读易失日志；不依赖 CDN 或本地 `web_recorder` 文件。

## 配置说明

- 所有可配置参数：`components/app_config/include/app_config.h`
- 算法侧参数：`../config/dsp_params.json`
- Kconfig 选项：`sdkconfig.defaults`
