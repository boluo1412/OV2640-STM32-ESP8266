# MindPaw OV2640 UART Camera Bridge

本工程当前实现第一阶段链路：OV2640 无 FIFO → 正点原子精英 V2 STM32F103ZET6 → UART → NodeMCU ESP8266 → 手机网页 MJPEG 连续预览。舵机、音频、OLED、AI 和其他外设暂未接入。

## 工程环境

- STM32 使用 PlatformIO + STM32Cube HAL，默认通过 ST-Link 下载。按摄像头时钟类型选择实拍固件。
- STM32 测试图使用 `stm32_test_pattern`
- ESP8266 使用 `esp12f_bridge`，PlatformIO Arduino，NodeMCU v1.0
- 图像规格为 160×120 JPEG，STM32 JPEG 缓冲上限为 16 KiB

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

## STM32 与 ESP8266 UART 接线

图传使用 STM32 的 USART3 和 ESP8266 的 UART0，默认 1,000,000 baud、8N1、无硬件流控。按下表交叉连接，使用 3.3 V TTL 电平。

| 方向 | STM32 精英 V2 | ESP8266 |
|---|---|---|
| STM32 → ESP8266 | PB10（USART3_TX） | D7（GPIO13，UART0_RX） |
| ESP8266 → STM32 | PB11（USART3_RX） | D8（GPIO15，UART0_TX） |
| 公共地 | GND | GND |

断电拆下旧的 SCK、MISO、MOSI、CS 和 READY 信号线，再按表接线。ESP8266 上电时由板载电阻将 GPIO15 下拉，应用启动后才把 UART0 切到 GPIO13 和 GPIO15。STM32 PB11 使用无上下拉输入。请从 MCU 排针取信号，拔下 ATK-MODULE 上占用 PB10、PB11 的外接模块。

ESP8266 仍通过板载 USB 烧录。程序运行后的日志从 D4（GPIO2，UART1 TX）输出，可用独立 3.3 V USB 转串口适配器的 RX 和 GND 读取。STM32 日志仍通过板载 USB 串口输出，两端日志速率均为 115200 baud。

## 网页使用

1. 烧录 STM32 测试图固件和 ESP8266 固件。
2. 两块板共地并交叉连接 UART。
3. 手机连接 Wi-Fi `MindPaw-Camera`，密码 `mindpawcam`。
4. 打开 `http://192.168.4.1/`。
5. 网页打开后自动预览。ESP8266 逐帧向 STM32 请求 JPEG，经 UART 分块读齐，再通过 `GET /stream` 的 MJPEG 长连接发给浏览器。页面可暂停或继续预览。
6. `http://192.168.4.1/status` 提供视频连接状态和逐帧计时。主页以毫秒显示，JSON 中后缀为 `_us` 的字段使用微秒。

   - `uart_hello_rtt_us` 从 ESP8266 发起 HELLO 到收到并校验回复，包含 UART 收发、等待应答和包校验。
   - `uart_capture_rtt_us` 统计采集命令往返，包含 STM32 等待并采集一帧的 `capture_ms`。首次采集命令还可能包括初始化。
   - `uart_frame_info_us` 统计帧信息的请求和校验。
   - `uart_frame_read_us` 统计全部 JPEG 分块请求、接收和组装。
   - `uart_release_us` 统计帧释放请求往返。`jpeg_check_us` 统计 ESP8266 检查 JPEG 起止标记的耗时。
   - `frame_acquire_us` 从 HELLO 到整帧通过校验，已包含上述阶段。
   - `stream_write_us` 是 ESP8266 把该帧写入 TCP 连接的耗时。零表示该帧没有成功写入视频流。手机接收和显示耗时需另测。

## 构建与烧录

```powershell
pio run -e stm32_test_pattern
pio run -e stm32_test_pattern -t upload
pio run -e esp12f_bridge
pio run -e esp12f_bridge -t upload --upload-port COMx
```

先用 `stm32_test_pattern` 确认网页能显示测试图，再改烧实拍固件。摄像头有板载时钟时运行 `pio run -e stm32_atk_ov2640 -t upload`，需要 PA8 输出 XCLK 时运行 `pio run -e stm32_camera -t upload`。

视频流一次支持一个浏览器。帧率随采集、UART 和 Wi-Fi 耗时变化。由 SPI 升级到 UART 时，两端均需烧录本工程的 UART 固件。

预览失败时，记录网页或 `/status` 中的 `code`、`detail` 和 `aux`。测试图也失败时，先查两块板是否烧录了同一套 UART 固件，再查 TX/RX 交叉接线、共地和波特率。若测试图正常、实拍失败，根据相机报错核查 SCCB、PCLK、VSYNC、HREF 或 D0～D7。
