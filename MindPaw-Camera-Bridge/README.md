# MindPaw 摄像头中转工程

OV2640 DVP → 正点原子精英板 STM32F103ZET6 → 3.3 V UART → ESP-12F 或 ESP32-S3 → Wi-Fi 网页。工程包含 STM32 板端、ESP 接收端、测试图固件和主机端协议检查。用 VS Code 的 PlatformIO IDE 打开包含 `platformio.ini` 的目录，分别为两块板编译、烧录。

MindPaw 的 `main` 分支用 ESP8266，构建目标为 `nodemcuv2`，对应 ESP-12F／NodeMCU。这个工程的默认接收目标是 `esp12f_bridge`。如果你的板子印的是 `ESP32-S3`，使用 `esp32s3_bridge` 和对应接线。 [MindPaw 固件配置](https://github.com/ace-trump-tech/MindPaw/blob/main/MindPaw_main/platformio.ini)

## 先认摄像头排针

本工程的实拍驱动适用于 8 位 DVP 的 OV2640，需能取得 D0～D7、PCLK、HREF、VSYNC、SCL、SDA。看到 `RCLK / RRST / WEN / WRST` 说明可能是 FIFO 版本，须按模块原理图确认，当前采集驱动使用裸 DVP 信号。F103 没有 DCMI。本工程通过 TIM3 和 DMA 从 GPIO 采样。精英板的 OLED/CAMERA 插座按 FIFO 信号布线，**请按 MCU 信号逐线接，勿把 OV2640 的 18 针排针直接整排插到该插座**。使用板子的 P1/P2 主 IO 排针查找对应 MCU 引脚。PC8、PC9 同时连到 TF 卡接口，联调前请取出 TF 卡。 [精英板资料](https://www.openedv.com/docs/build/html/boards/stm32/zdyz_stm32f103_jingyingV2.html) · [ST RM0008](https://www.st.com/resource/en/reference_manual/rm0008-stm32f103xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf)

### 摄像头到 STM32

| OV2640 模块信号 | 精英板 MCU 引脚 | 说明 |
| --- | --- | --- |
| GND | GND | 共地 |
| VCC | 依模块手册供电 | ATK-OV2640 供电为 3.3 V |
| D0 / D1 / D2 / D3 | PC0 / PC1 / PC2 / PC3 | 顺序对应，D0 是最低位 |
| D4 / D5 / D6 / D7 | PC4 / PC5 / PC6 / PC7 | 顺序对应 |
| HREF | PC8 | 高电平时采样字节 |
| VSYNC | PC9 | 用作帧边界。`stm32_atk_ov2640` 将低电平作为帧消隐 |
| PCLK | PA6 | TIM3_CH1 输入，默认取上升沿 |
| SIOC / SCL | PB6 | I²C1 约 100 kHz，SCCB 控制 |
| SIOD / SDA | PB7 | 7 位地址 0x30 |
| RESET / RST | PA5 | 低有效，若模块引出请接上 |
| PWDN | PA7 | 高有效，固件保持低，若模块引出请接上 |
| XCLK / MCLK | PA8 | 仅当模块要求外部时钟时连接，TIM1 输出 12 MHz |

摄像头与 STM32 的信号电平要按模块说明匹配。SCL、SDA 使用开漏，需有上拉。精英板 PB6/PB7 同时接板载 EEPROM，地址不同。上电静态检查 SCL/SDA 应为高电平。若模块是带稳压器的 ATK-OV2640，手册给出 3.3 V 供电及兼容 3.3 V 的信号，模块自带 12 MHz 晶振，使用 `stm32_atk_ov2640` 且 PA8 悬空。普通模块按排针丝印映射，若标成 `Y2…Y9`，核对模块手册确认它们是否依次对应 8 位输出的低位到高位。 [正点原子 OV2640 资料](https://www.openedv.com/docs/build/html/modules/camera/ov2640.html) · [ATK-OV2640 用户手册镜像](https://www.scribd.com/document/513439089/ATK-OV2640-p-u-T-%C2%BA-%C3%9F-V1-0)

如已核对模块确为手册所示的 **ATK-OV2640 2×9**，摄像头侧的引脚顺序如下。按模块的 Pin 1 标记确认排针方向。

| 摄像头引脚号 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 | 16 | 17 | 18 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 信号 | GND | 3.3 V | SCL | VSYNC | SDA | HREF | D0 | RESET | D1 | D2 | D3 | D4 | D5 | D6 | PCLK | D7 | PWDN | NC |

### STM32 到 ESP

| 精英板 | ESP-12F / NodeMCU | ESP32-S3（可选） |
| --- | --- | --- |
| PB10 · USART3 TX | GPIO13 · RX（NodeMCU D7） | GPIO18 · RX |
| PB11 · USART3 RX | GPIO15 · TX（NodeMCU D8） | GPIO17 · TX |
| GND | GND | GND |

两块板各自按开发板规格供电，接好共地，UART 用 3.3 V TTL。PB10/PB11 在精英 V2 的 ATK-MODULE 接口也可取，接口标成 `GBC_RX/GBC_TX` 是从外接模块的方向命名。联调时优先用短线，避免把信号接到 RS-485 端子。ESP-12F 裸模块要具备正常启动用的电源、EN 和启动脚电平。ESP8266 的 GPIO15 在上电启动时需要下拉，应用启动后 UART0 才切换到 GPIO13/15。烧录仍用 GPIO1/3。 [Espressif ESP8266 硬件设计指南](https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp8266/index.html)

## 编译、烧录和查看

1. 在 VS Code 装好 PlatformIO IDE，打开本目录。首次构建会下载开发平台、框架和编译器。
2. 先只连双板 UART。STM32 烧录 `stm32_test_pattern`。ESP-12F 烧录 `esp12f_bridge`，ESP32-S3 则烧录 `esp32s3_bridge`。通过 PlatformIO 侧栏 **Project Tasks → 对应环境 → Upload** 操作。ESP 的上传端口若识别失败，在 PlatformIO 设备列表确认 COM 号后用 `--upload-port COMx` 指定。
3. 手机或电脑连接 Wi-Fi **MindPaw-Camera**，密码 **mindpawcam**。打开 [图像预览](http://192.168.4.1/) 或 [诊断 JSON](http://192.168.4.1/status)。看到色条和 `OK`，说明测试图已通过两板 UART 和网页链路。
4. 断电再接摄像头。普通外部 XCLK 模块烧录 `stm32_camera`。自带时钟的 ATK-OV2640 烧录 `stm32_atk_ov2640`。ESP 保持原固件。开机后重开预览页查看实拍和诊断。

精英板默认通过 ST-Link 的 SWD 烧录，接 SWDIO、SWCLK、GND 和调试器所需的目标电压参考。只有板载 CH340 时，可将对应 STM32 环境的 `upload_protocol` 改成 `serial`，保留板载 CH340 与 USART1 的跳线，通过 BOOT0=1、BOOT1=0 后复位进入 ROM 串口下载，下载完成将 BOOT0 恢复为 0 再复位。

在 PlatformIO 终端也可执行以下命令。选一个接收环境及对应的 STM32 环境。

```powershell
pio run -e stm32_test_pattern
pio run -e stm32_test_pattern -t upload
pio run -e esp12f_bridge -t upload --upload-port COMx
pio run -e stm32_camera -t upload
# 板载有源晶振版本
pio run -e stm32_atk_ov2640 -t upload
# ESP32-S3 版本
pio run -e esp32s3_bridge -t upload --upload-port COMx
```

精英板 CH340（USART1 TX/PA9）输出 115200 baud 错误日志。ESP12F 应用日志走 UART1 TX/GPIO2，可用 3.3 V USB-UART 的 RX 读取，应用错误也同时显示在网页。ESP32-S3 按所选板卡 USB/UART 配置读 115200 的 `Serial` 日志。双板的图传口跑二进制协议，独立于这些日志。

## 速度和缓存

| 环节 | 默认配置 | 状态里的实测量 |
| --- | --- | --- |
| 摄像头输入时钟 | STM32 生成 12 MHz，或使用模块时钟 | XCLK 建议用示波器核对 |
| 摄像头输出 PCLK | 通用配置使用 `MP_OV_DVP_DIV=12`，ATK 实拍配置使用 `32` | `pclk_hz` 由 DMA 样本数和 STM32 周期计数估算 |
| 传感器输出帧 | 通用配置 160×120 JPEG（QS=24），ATK 配置 320×240 JPEG（QS=16） | `sensor_vsync_ms` 为一个 VSYNC 周期的估算时间 |
| STM32 采集 | ESP 发一个请求，STM32 拿一个完整帧。STM32 采集启动间隔至少 250 ms | `capture_ms` 含等待帧边界，`link_millifps` 为 ESP 最近完整 5 秒窗口收到的有效帧率乘 1000 |
| 双板传输 | 1,000,000 baud、8N1，原始字节率约 100 kB/s，每次只有一个请求在途 | `uart_rx_ms` 为 ESP 读取载荷的时间，`jpeg_bytes_per_sec` 为有效 JPEG 吞吐 |
| 浏览器刷新 | 至少间隔 334 ms，重复帧返回 HTTP 204 | 页面统计最近 5 秒解码的新帧数 |

一帧最多 16 KiB。1 Mbaud 下，6 KiB JPEG 连同请求和回复帧头在线上约 62 ms，16 KiB 则约 165 ms。实际帧率还取决于等待下一个完整帧的时间、JPEG 大小、ESP 的 Wi-Fi 服务时间和浏览器解码。默认 STM32 采集上限 4 fps，ESP 两次请求相隔至少 255 ms，网页上限约 3 fps。相机持续输出 VSYNC，但每次请求只取其中一帧。ESP 每次等到上一帧完成或报错再发下一次请求，网页只拿最新的有效帧。

在 `include/bridge_config.h` 调整共享配置。UART 误码多时可把 `MP_UART_BAUD` 降为 `500000u`，重新烧录两端，此时上表线速时间约翻倍。若出现 DMA 积压，可增大正在使用的 STM32 环境的 `MP_OV_DVP_DIV`，再看 PCLK、帧超时和 JPEG 错误。ATK 环境的默认分频写在 `platformio.ini` 的 `build_flags`。分频修改后只需重烧 STM32。对 PCLK 采样相位有疑问时，先检查数据线、PCLK 和地线，再通过 `MP_PCLK_FALLING_EDGE` 对照测试。实际 XCLK、PCLK 和数据波形需要上板测量。

## 报错定位

`/status` 返回 `code`、中文 `reason`、`detail` 和 `aux`。日志以十六进制显示同样的诊断数值。无有效帧时 `/jpg` 返回 HTTP 503，错误恢复后会自动显示新帧。

| 错误 | 诊断值 | 优先核对 |
| --- | --- | --- |
| `CLOCK_SETUP_FAILED` | detail 1 表示 HSE/PLL 配置失败，2 表示系统时钟切换失败；aux 为当前系统时钟 | 精英板外部 8 MHz 晶振 |
| `OV2640_SCCB_FAILED` | detail 1 初始化、2 读 PID/版本、3 软件复位；aux 为 HAL I²C 标志 | PB6/PB7、0x30 地址、上拉、供电、晶振、RESET 和 PWDN |
| `OV2640_ID_MISMATCH` | detail=PID，aux=版本，预期 0x26 与 0x41/0x42 | 模块或读寄存器 |
| `OV2640_REGISTER_WRITE_FAILED` | detail 高 16 位为表序号，下 16 位依次为寄存器、写值；aux 为 HAL I²C 标志 | 阶段 1 基础、2 DSP 旁路、3 SVGA、4 输出窗口、5 JPEG、6 压缩质量 |
| `PCLK_OR_VSYNC_TIMEOUT` | detail 为采集阶段 0 等有效区间、1 等消隐开始、2 等消隐结束、3 等帧结束。aux 为 DMA 已处理样本数或首块样本数 | aux=0 先看 PA6 PCLK。有样本时先看 PC9 VSYNC 和极性配置 |
| `NO_HREF_BYTES` | 已检测到完整帧边界，数据字节数为零 | PC8 HREF 与引脚极性 |
| `DMA_ERROR_OR_OVERRUN` | detail 为 DMA1 ISR，aux 为已处理半缓冲数 | TEIF6 为传输错误；HTIF6/TCIF6 乱序表示采样追上处理速度 |
| `FRAME_TOO_LARGE` | detail 为已填满的 16384 字节 | 增大 QS 或降低分辨率，核对 HREF/VSYNC 是否接反 |
| `JPEG_SOI_EOI_MISSING` | detail 为 HREF 内字节数，aux 为最前两字节 | D0～D7 位序、PCLK 边沿、HREF、VSYNC |
| `UART_NO_REPLY` | detail 为收过的字节数，aux 为剩余未解析的帧头长度 | 先烧录测试图验证供电、共地、交叉接线，逐一核对两端波特率 |
| `UART_HEADER_CRC` / `UART_PAYLOAD_CRC` | 载荷错误时 detail 为协议 CRC，aux 为 ESP 算出的 CRC | 缩短信号线，检查波特率和串扰，必要时降速 |
| `UART_PAYLOAD_TIMEOUT` | detail 为已收字节数，aux 为应收字节数 | 排查 STM32 TX 错误、连接中断或 ESP 接收丢字节 |
| `STM32_UART_TX_FAILED` | detail 1 帧头、2 载荷；aux 高 16 位为 HAL 返回状态 | 精英板 USART3 串口配置与 STM32 USB 串口日志 |
| `HTTP_JPEG_SHORT_WRITE` | ESP 串口日志，网页 JSON 中 `http_tx_failures` 累计 | Wi-Fi 客户端连接断开或停滞 |

HAL I²C 标志可按位识别，常见的 0x04 表示未收到应答，0x20 表示超时。

## 帧格式与代码入口

串口为请求–应答。固定 32 字节帧头的魔数为 `4D 50 43 A7`，多字节字段用小端。帧头偏移 4–7 为协议版本、类型和错误代码，8–27 为序号、载荷长度、detail、aux 和载荷 CRC32，偏移 28–31 为前 28 字节的 CRC32。请求无载荷。成功回复跟原始 JPEG，`detail` 低 16 位是采集耗时，高 16 位是 VSYNC 周期，`aux` 是 PCLK Hz。失败回复带诊断字段。ESP 只接受匹配序号、长度正确且 CRC 与 JPEG 起止标记通过的帧，超时后按节奏重新请求。

- `src/stm32/main.c` 实现时钟、USART3 请求回复和日志。
- `src/stm32/camera.c` 实现 OV2640 SCCB、TIM3 触发 DMA1 Channel 6 对 GPIOC 采样。
- `src/esp/main.cpp` 实现 UART 接收、Wi-Fi AP 和 HTTP。
- `include/bridge_protocol.h` 定义两板共享的字节协议。
- `tools/host_checks.c` 检查 CRC、帧头损坏恢复、DVP 同步和 JPEG 边界。

