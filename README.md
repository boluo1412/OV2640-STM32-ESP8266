# MindPaw OV2640 I²C Camera Bridge

本工程当前实现第一阶段链路：OV2640 无 FIFO → 正点原子精英 V2 STM32F103ZET6 → I²C → NodeMCU ESP8266 → 手机网页 MJPEG 连续预览。舵机、音频、OLED、AI 和其他外设暂未接入。

## 工程环境

- STM32 使用 PlatformIO + STM32Cube HAL，默认通过 ST-Link 下载。按摄像头时钟类型选择实拍固件。
- STM32 测试图使用 `stm32_test_pattern`
- ESP8266 使用 `esp12f_bridge`，PlatformIO Arduino，NodeMCU v1.0
- 实拍使用 320×240 JPEG，测试图为 160×120 JPEG，两端帧缓冲上限为 16 KiB

## 摄像头接线

请逐根跳线，不能把普通 OV2640 18 针排线直接插入精英 V2 的 P6 座。先确认摄像头 Pin 1 方向。

| OV2640 | STM32 精英 V2 |
|---|---|
| D0～D7 | PC0～PC7 |
| HREF | PC8 |
| VSYNC | PC9 |
| PCLK/DCLK | PA6/TIM3_CH1 |
| SCL/SIOC | PB6 |
| SDA/SIOD | PB7 |
| RESET | PA5 |
| PWDN | PA7 |
| VCC | 3.3 V |
| GND | GND |

模块有板载时钟且只引出了 DCLK 时，用 `stm32_atk_ov2640`，PA8 悬空。模块有 XCLK 输入且需要 STM32 提供时钟时，用 `stm32_camera`，PA8 接 XCLK。DCLK 是 OV2640 的 PCLK 输出，两种配置均接 PA6。

PC8、PC9 与精英板的 TF 接口存在复用关系，采集时取出 TF 卡。

## STM32 与 ESP8266 I²C 接线

板间使用独立的 STM32 I²C2。ESP8266 为主机，STM32 为从机，默认总线速率 400 kHz，7 位从地址为 `0x42`。摄像头的 SCCB 仍接 STM32 I²C1。

| 信号 | ESP8266 | STM32 精英 V2 |
|---|---|---|
| SCL | D5（GPIO14） | PB10（I2C2_SCL） |
| SDA | D7（GPIO13） | PB11（I2C2_SDA） |
| 公共地 | GND | GND |

断电后拆掉旧 SPI 和 READY 信号线。SCL、SDA 各使用一只上拉电阻接 3.3 V，短线台架可先用 2.2 kΩ。有现成上拉时需考虑并联后的阻值。两板各自供电并共地，上拉接其中一块板的 3.3 V。GPIO15 保留板载启动下拉。若排线上接有占用 PB10 或 PB11 的 ATK-MODULE 外设，先拔下。

ESP8266 写入一个 256 字节请求，再读取一个 256 字节响应。STM32 处理请求期间暂不应答自身地址，ESP8266 轮询到应答后读取整包。两端继续检查序号和 CRC16。ESP8266 的 Wire 缓冲由构建参数设为 256 字节。

## 网页使用

1. 烧录 STM32 测试图固件和 ESP8266 固件。
2. 两块板共地并连接 I²C。
3. 手机连接 Wi-Fi `MindPaw-Camera`，密码 `mindpawcam`。
4. 打开 `http://192.168.4.1/`。
5. 网页打开后自动预览。ESP8266 逐帧向 STM32 请求 JPEG，经 I²C 分块读齐，再通过 `GET /stream` 的 MJPEG 长连接发给浏览器。页面可暂停或继续预览。
6. `http://192.168.4.1/status` 提供视频连接状态和逐帧计时。主页以毫秒显示，JSON 中后缀为 `_us` 的字段使用微秒。页面的发送帧率按 ESP8266 最近两次成功写入视频帧的间隔计算。

   - `i2c_hello_rtt_us` 从 ESP8266 发起 HELLO 到收到并校验回复，包含 I²C 写入、应答等待和包校验。
   - `i2c_capture_rtt_us` 统计采集命令往返，包含 STM32 等待并采集一帧的 `capture_ms`。首次采集命令还可能包括初始化。
   - `i2c_frame_info_us` 统计帧信息的请求和校验。
   - `i2c_frame_read_us` 统计全部 JPEG 分块请求、接收和组装。
   - `i2c_release_us` 统计帧释放请求往返。`jpeg_check_us` 统计 ESP8266 检查 JPEG 起止标记的耗时。
   - `frame_acquire_us` 从 HELLO 到整帧通过校验，已包含上述阶段。
   - `stream_write_us` 是 ESP8266 把该帧写入 TCP 连接的耗时。零表示该帧没有成功写入视频流。手机接收和显示耗时需另测。

配置速率由 `include/bridge_config.h` 中的 `MP_I2C_HZ` 指定。若需要以 100 kHz 联调，两端应使用同一配置。

## 构建与烧录

```powershell
pio run -e stm32_test_pattern
pio run -e stm32_test_pattern -t upload
pio run -e esp12f_bridge
pio run -e esp12f_bridge -t upload --upload-port COMx
```

先用 `stm32_test_pattern` 确认网页能显示测试图，再改烧实拍固件。摄像头有板载时钟时运行 `pio run -e stm32_atk_ov2640 -t upload`，需要 PA8 输出 XCLK 时运行 `pio run -e stm32_camera -t upload`。

视频流一次支持一个浏览器。两次取帧启动至少间隔 150 ms，处理超过 150 ms 时会在完成后立即进入下一轮。实际帧率随采集、I²C 和 Wi-Fi 耗时变化。两块板均需烧录本工程的 I²C 固件。

预览失败时，记录网页或 `/status` 中的 `code`、`detail` 和 `aux`。测试图也失败时，先查两块板是否烧录了同一套 I²C 固件，再查 SCL、SDA、上拉和共地。若测试图正常、实拍失败，根据相机报错核查 SCCB、PCLK、VSYNC、HREF 或 D0～D7。
