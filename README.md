# MindPaw OV2640 SPI Camera Bridge

本工程当前实现第一阶段链路：OV2640 无 FIFO → 正点原子精英 V2 STM32F103ZET6 → SPI → NodeMCU ESP8266 → 手机网页 MJPEG 连续预览。舵机、音频、OLED、AI 和其他外设暂未接入。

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

## STM32 与 ESP8266 SPI 接线

SPI1 使用完全重映射，避开摄像头使用的 PA5、PA6、PA7。STM32 保留 SWD，关闭 JTAG 以释放 PB3、PB4、PB5。

| 信号 | ESP8266 | STM32 |
|---|---|---|
| SCK | D5/GPIO14 | PB3 |
| MISO | D6/GPIO12 | PB4 |
| MOSI | D7/GPIO13 | PB5 |
| CS | D8/GPIO15 | PA15 |
| READY | D0/GPIO16 | PD2 |
| GND | GND | GND |

SPI 使用 Mode 0、MSB first、1 MHz。D8/GPIO15 保留启动下拉，ESP8266 运行后将 CS 拉高。READY 使用 10 kΩ 下拉。ESP8266 拉低 CS 后等待 READY 拉低，再发送时钟。STM32 通过 DMA1 通道 2/3 收发 SPI。更新握手后请配套烧录两端固件。

从 UART 切换时，断电拆下 PB10、PB11 的两根图传线，再按表连接 SPI 和 READY。两端 USB 串口日志均为 115200 baud。

## 网页使用

1. 烧录 STM32 测试图固件和 ESP8266 固件。
2. 两块板共地并连接 SPI。
3. 手机连接 Wi-Fi `MindPaw-Camera`，密码 `mindpawcam`。
4. 打开 `http://192.168.4.1/`。
5. 网页打开后自动预览。ESP8266 逐帧向 STM32 请求 JPEG，经 SPI 分块读齐，再通过 `GET /stream` 的 MJPEG 长连接发给浏览器。页面可暂停或继续预览。
6. `http://192.168.4.1/status` 提供视频连接状态和逐帧计时。主页以毫秒显示，JSON 中后缀为 `_us` 的字段使用微秒。页面的发送帧率按 ESP8266 最近两次成功写入视频帧的间隔计算。

   - `spi_hello_rtt_us` 从 ESP8266 发起 HELLO 到收到并校验回复，包含 READY 握手、SPI 收发和包校验。
   - `spi_capture_rtt_us` 统计采集命令往返，包含 STM32 等待并采集一帧的 `capture_ms`。首次采集命令还可能包括初始化。
   - `spi_frame_info_us` 统计帧信息的请求和校验。
   - `spi_frame_read_us` 统计全部 JPEG 分块请求、接收和组装。
   - `spi_release_us` 统计帧释放请求往返。`jpeg_check_us` 统计 ESP8266 检查 JPEG 起止标记的耗时。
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

视频流一次支持一个浏览器。两次取帧启动至少间隔 150 ms，处理超过 150 ms 时会在完成后立即进入下一轮。实际帧率随采集、SPI 和 Wi-Fi 耗时变化。两块板均需烧录本工程的 SPI 固件。

预览失败时，记录网页或 `/status` 中的 `code`、`detail` 和 `aux`。测试图也失败时，先查两块板是否烧录了同一套 SPI 固件，再查 CS、READY、SPI 信号和共地。若测试图正常、实拍失败，根据相机报错核查 SCCB、PCLK、VSYNC、HREF 或 D0～D7。
