#include <Arduino.h>

#if defined(ARDUINO_ARCH_ESP8266)
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
using BridgeWebServer = ESP8266WebServer;
static HardwareSerial &bridge = Serial;
static HardwareSerial &console = Serial1;
#else
#include <WiFi.h>
#include <WebServer.h>
using BridgeWebServer = WebServer;
static HardwareSerial bridge(1);
static HardwareSerial &console = Serial;
#endif

#include "bridge_protocol.h"
#include "preview_page.h"

static const char *const AP_NAME = "MindPaw-Camera";
static const char *const AP_PASSWORD = "mindpawcam";
static constexpr size_t RX_BUFFER_SIZE = 4096;
static constexpr uint32_t RATE_WINDOW_MS = 5000;

enum class ReceiveState { Idle, Header, Payload };

enum LinkFault : uint16_t {
    WAITING_FOR_FIRST_FRAME = 100,
    UART_START_FAILED,
    UART_REQUEST_FAILED,
    UART_NO_REPLY,
    UART_HEADER_CRC,
    UART_HEADER_VERSION,
    UART_REPLY_FIELDS,
    UART_REPLY_SEQUENCE,
    UART_PAYLOAD_TIMEOUT,
    UART_PAYLOAD_CRC,
    UART_BAD_JPEG
};

struct Fault {
    uint16_t code;
    uint32_t detail;
    uint32_t aux;
};

static BridgeWebServer server(80);
static ReceiveState receive_state = ReceiveState::Idle;
static MpHeaderReader reader = {};
static MpHeader response = {};
static Fault fault = {WAITING_FOR_FIRST_FRAME, 0, 0};
static uint8_t jpeg[MP_MAX_JPEG_BYTES];
static uint32_t jpeg_length;
static uint32_t sequence;
static uint32_t last_frame_id;
static uint32_t last_frame_ms;
static uint32_t next_capture_at;
static uint32_t request_at;
static uint32_t payload_at;
static uint32_t last_rx_at;
static uint32_t received;
static uint32_t header_bytes;
static uint32_t capture_ms;
static uint32_t sensor_vsync_ms;
static uint32_t pclk_hz;
static uint32_t uart_rx_ms;
static uint32_t error_count;
static uint32_t frames_total;
static uint32_t http_failures;
static uint32_t window_at;
static uint32_t window_frames;
static uint32_t window_bytes;
static uint32_t link_millifps;
static uint32_t jpeg_bytes_per_sec;
static bool uart_ready;

static const char *error_code(uint16_t code)
{
    switch (code) {
    case MP_OK: return "OK";
    case MP_ERR_BOARD: return "CLOCK_SETUP_FAILED";
    case MP_ERR_SCCB: return "OV2640_SCCB_FAILED";
    case MP_ERR_SENSOR_ID: return "OV2640_ID_MISMATCH";
    case MP_ERR_SENSOR_CONFIG: return "OV2640_REGISTER_WRITE_FAILED";
    case MP_ERR_CAPTURE_TIMEOUT: return "PCLK_OR_VSYNC_TIMEOUT";
    case MP_ERR_NO_HREF: return "NO_HREF_BYTES";
    case MP_ERR_DMA: return "DMA_ERROR_OR_OVERRUN";
    case MP_ERR_FRAME_TOO_LARGE: return "FRAME_TOO_LARGE";
    case MP_ERR_JPEG_MARKERS: return "JPEG_SOI_EOI_MISSING";
    case MP_ERR_CAPTURE_RATE: return "CAPTURE_PERIOD_GUARD";
    case MP_ERR_PREVIOUS_TX: return "STM32_UART_TX_FAILED";
    case WAITING_FOR_FIRST_FRAME: return "WAITING_FOR_FIRST_FRAME";
    case UART_START_FAILED: return "UART_START_FAILED";
    case UART_REQUEST_FAILED: return "UART_REQUEST_FAILED";
    case UART_NO_REPLY: return "UART_NO_REPLY";
    case UART_HEADER_CRC: return "UART_HEADER_CRC";
    case UART_HEADER_VERSION: return "UART_HEADER_VERSION";
    case UART_REPLY_FIELDS: return "UART_REPLY_FIELDS";
    case UART_REPLY_SEQUENCE: return "UART_REPLY_SEQUENCE";
    case UART_PAYLOAD_TIMEOUT: return "UART_PAYLOAD_TIMEOUT";
    case UART_PAYLOAD_CRC: return "UART_PAYLOAD_CRC";
    case UART_BAD_JPEG: return "UART_BAD_JPEG";
    default: return "UNKNOWN_CODE";
    }
}

static const char *error_reason(const Fault &failure)
{
    switch (failure.code) {
    case MP_OK: return "已收到通过 CRC 的 JPEG";
    case MP_ERR_BOARD: return "STM32 外部晶振或 PLL 启动失败，检查 8 MHz HSE 和供电";
    case MP_ERR_SCCB:
        return "OV2640 SCCB 读写失败，检查 PB6/PB7、上拉、供电、RESET/PWDN 和 XCLK";
    case MP_ERR_SENSOR_ID: return "OV2640 寄存器有响应，但读出的芯片 ID 不匹配";
    case MP_ERR_SENSOR_CONFIG: return "写入 OV2640 配置时失败，查看 detail 中的阶段、寄存器和值";
    case MP_ERR_CAPTURE_TIMEOUT:
        return failure.aux < 512 ?
            "采样 DMA 未收满一块，检查 PA6 的 PCLK、相机时钟与模块类型" :
            "采样 DMA 收到 PCLK，但未等到完整 VSYNC 周期，检查 PC9 的 VSYNC 和极性";
    case MP_ERR_NO_HREF: return "收到完整 VSYNC 周期但没有有效字节，检查 PC8 的 HREF";
    case MP_ERR_DMA: return "DMA 总线错误或采样环形缓冲区被追上，检查 PCLK 和接线，可增大 PCLK 分频";
    case MP_ERR_FRAME_TOO_LARGE: return "有效 DVP 数据超过帧缓冲区，检查同步或增大 JPEG 压缩";
    case MP_ERR_JPEG_MARKERS: return "DVP 数据缺少 JPEG 帧首或帧尾，检查数据位顺序、PCLK 边沿和同步线";
    case MP_ERR_CAPTURE_RATE: return "两次 STM32 采集请求的间隔小于配置值";
    case MP_ERR_PREVIOUS_TX: return "STM32 上次发送帧头或 JPEG 数据时失败，查看阶段及 HAL 状态";
    case WAITING_FOR_FIRST_FRAME: return "正在等待 STM32 返回第一帧";
    case UART_START_FAILED: return "ESP 图传 UART 初始化失败，检查固件目标、收发引脚及 RX 缓冲分配";
    case UART_REQUEST_FAILED: return "ESP 未完整写出请求头，检查 ESP 串口配置";
    case UART_NO_REPLY:
        return failure.detail == 0 ?
            "未收到 STM32 字节，检查两板供电、共地、TX/RX 交叉和固件烧录" :
            "收到了串口字节但没有完整回复帧头，检查两端波特率和串口接线";
    case UART_HEADER_CRC: return "帧头 CRC 不匹配，检查波特率、共地、线长和干扰";
    case UART_HEADER_VERSION: return "协议版本不同，请使用同一工程重新烧录两端";
    case UART_REPLY_FIELDS: return "STM32 回复类型、状态或长度不合法";
    case UART_REPLY_SEQUENCE: return "STM32 回复序号与当前请求不同，可能有上一次请求的残留数据";
    case UART_PAYLOAD_TIMEOUT: return "规定时间内未收到完整 JPEG，检查串口丢字节或 STM32 发送失败";
    case UART_PAYLOAD_CRC: return "JPEG 数据 CRC 不匹配，通常是串口丢字节或受到干扰";
    case UART_BAD_JPEG: return "CRC 正常，但 JPEG 缺少合法起止标记";
    default: return "未知错误代码，请确认双板烧录的是同一版本";
    }
}

static void receive_failed(uint16_t code, uint32_t detail, uint32_t aux)
{
    fault = {code, detail, aux};
    ++error_count;
    receive_state = ReceiveState::Idle;
    next_capture_at = millis() + (code == MP_ERR_CAPTURE_RATE ? detail + 5u : MP_MIN_RETRY_MS);
    console.printf("[bridge] %s detail=0x%08lx aux=0x%08lx\n", error_code(code),
                   (unsigned long)detail, (unsigned long)aux);
}

static bool start_uart()
{
#if defined(ARDUINO_ARCH_ESP8266)
    // UART0 moves away from the USB/programming UART pins after boot.
    const bool buffer_ready = bridge.setRxBufferSize(RX_BUFFER_SIZE) >= RX_BUFFER_SIZE;
    bridge.begin(MP_UART_BAUD, SERIAL_8N1);
    bridge.setDebugOutput(false);
    return bridge.swap() && buffer_ready;
#else
    const bool buffer_ready = bridge.setRxBufferSize(RX_BUFFER_SIZE) >= RX_BUFFER_SIZE;
    bridge.begin(MP_UART_BAUD, SERIAL_8N1, 18, 17);
    return buffer_ready;
#endif
}

static void begin_request()
{
    while (bridge.available() > 0) {
        bridge.read();
    }
    if (++sequence == 0) {
        ++sequence;
    }
    MpHeader request = {};
    request.type = MP_CAPTURE_REQUEST;
    request.seq = sequence;
    uint8_t wire[MP_HEADER_SIZE];
    mp_encode(wire, &request);

    reader = {};
    header_bytes = 0;
    received = 0;
    request_at = millis();
    next_capture_at = request_at + MP_CAPTURE_PERIOD_MS + 5u;
    receive_state = ReceiveState::Header;
    const size_t sent = bridge.write(wire, sizeof(wire));
    if (sent != sizeof(wire)) {
        receive_failed(UART_REQUEST_FAILED, sent, sizeof(wire));
    }
}

static void receive_header()
{
    while (bridge.available() > 0) {
        const int value = bridge.read();
        if (value < 0) {
            break;
        }
        ++header_bytes;
        MpReadResult parsed = mp_feed_header(&reader, (uint8_t)value, &response);
        if (parsed == MP_READER_PENDING) {
            continue;
        }
        if (parsed != MP_READER_VALID) {
            receive_failed(parsed == MP_READER_CRC_ERROR ? UART_HEADER_CRC : UART_HEADER_VERSION,
                           header_bytes, 0);
            return;
        }
        if (response.seq != sequence) {
            receive_failed(UART_REPLY_SEQUENCE, response.seq, sequence);
            return;
        }

        if (response.type == MP_ERROR_REPLY && response.status > MP_OK &&
            response.length == 0 && response.payload_crc == 0) {
            receive_failed(response.status, response.detail, response.aux);
            return;
        }
        if (response.type != MP_JPEG_FRAME || response.status != MP_OK ||
            response.length < 4 || response.length > sizeof(jpeg)) {
            receive_failed(UART_REPLY_FIELDS, response.length,
                           ((uint32_t)response.type << 16) | response.status);
            return;
        }

        // The single receive buffer has no valid image while it is overwritten.
        // The HTTP server is serviced only when no UART transaction is pending.
        jpeg_length = 0;
        payload_at = last_rx_at = millis();
        receive_state = ReceiveState::Payload;
        return;
    }
    if (millis() - request_at >= MP_HEADER_TIMEOUT_MS) {
        receive_failed(UART_NO_REPLY, header_bytes, reader.used);
    }
}

static void receive_payload()
{
    int available = bridge.available();
    if (available > 0) {
        const size_t room = response.length - received;
        const size_t chunk = (size_t)available < room ? (size_t)available : room;
        const int count = bridge.read(jpeg + received, chunk);
        if (count > 0) {
            received += (uint32_t)count;
            last_rx_at = millis();
        }
    }
    if (received == response.length) {
        const uint32_t crc = mp_crc32(jpeg, received);
        if (crc != response.payload_crc) {
            receive_failed(UART_PAYLOAD_CRC, response.payload_crc, crc);
            return;
        }
        if (!mp_jpeg_markers_ok(jpeg, received)) {
            receive_failed(UART_BAD_JPEG, received, 0);
            return;
        }

        last_frame_ms = millis();
        last_frame_id = response.seq;
        jpeg_length = received;
        capture_ms = response.detail & 0xFFFFu;
        sensor_vsync_ms = response.detail >> 16;
        pclk_hz = response.aux;
        uart_rx_ms = last_rx_at - payload_at;
        fault = {MP_OK, 0, 0};
        ++frames_total;
        ++window_frames;
        window_bytes += received;
        receive_state = ReceiveState::Idle;
        return;
    }

    const uint32_t now = millis();
    if (now - last_rx_at >= MP_UART_INTERBYTE_MS ||
        now - payload_at >= mp_wire_ms(response.length) + 180u) {
        receive_failed(UART_PAYLOAD_TIMEOUT, received, response.length);
    }
}

static void send_status()
{
    const uint32_t frame_age = last_frame_id ? millis() - last_frame_ms : 0;
    char json[1024];
    snprintf(json, sizeof(json),
             "{\"ok\":%s,\"code\":\"%s\",\"reason\":\"%s\",\"detail\":%lu,\"aux\":%lu,"
             "\"uart_baud\":%lu,\"frame_id\":%lu,\"frame_bytes\":%lu,\"frame_age_ms\":%lu,"
             "\"capture_ms\":%lu,\"sensor_vsync_ms\":%lu,\"pclk_hz\":%lu,\"uart_rx_ms\":%lu,\"frames_total\":%lu,"
             "\"link_millifps\":%lu,\"jpeg_bytes_per_sec\":%lu,\"errors\":%lu,"
             "\"http_tx_failures\":%lu,\"preview_period_ms\":%lu}",
             fault.code == MP_OK && jpeg_length && frame_age <= MP_FRAME_STALE_MS ? "true" : "false",
             error_code(fault.code), error_reason(fault), (unsigned long)fault.detail,
             (unsigned long)fault.aux, (unsigned long)MP_UART_BAUD, (unsigned long)last_frame_id,
             (unsigned long)jpeg_length, (unsigned long)frame_age, (unsigned long)capture_ms,
             (unsigned long)sensor_vsync_ms, (unsigned long)pclk_hz, (unsigned long)uart_rx_ms, (unsigned long)frames_total,
             (unsigned long)link_millifps, (unsigned long)jpeg_bytes_per_sec,
             (unsigned long)error_count, (unsigned long)http_failures,
             (unsigned long)MP_PREVIEW_PERIOD_MS);

    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json; charset=utf-8", json);
}

static void send_jpeg()
{
    server.sendHeader("Cache-Control", "no-store");
    if (!jpeg_length || millis() - last_frame_ms > MP_FRAME_STALE_MS) {
        server.send(503, "text/plain; charset=utf-8", "帧暂不可用，请查看 /status");
        return;
    }

    const String frame_id(last_frame_id);
    if (server.hasArg("since") && server.arg("since") == frame_id) {
        server.send(204, "text/plain", "");
        return;
    }

    server.sendHeader("X-Frame-Id", frame_id);
    server.setContentLength(jpeg_length);
    server.send(200, "image/jpeg", "");
    WiFiClient client = server.client();
    if (client.write(jpeg, jpeg_length) != jpeg_length) {
        ++http_failures;
        console.println("[bridge] HTTP_JPEG_SHORT_WRITE: WiFi client disconnected or stalled");
        client.stop();
    }
}

void setup()
{
    console.begin(115200);
    uart_ready = start_uart();
    if (!uart_ready) {
        receive_failed(UART_START_FAILED, RX_BUFFER_SIZE, 0);
    }

    WiFi.mode(WIFI_AP);
    if (!WiFi.softAP(AP_NAME, AP_PASSWORD)) {
        console.println("[bridge] WIFI_AP_START_FAILED: softAP returned false");
    }
    console.print("[bridge] HTTP address: ");
    console.println(WiFi.softAPIP());

    server.on("/", HTTP_GET, [] { server.send_P(200, "text/html; charset=utf-8", PREVIEW_PAGE); });
    server.on("/jpg", HTTP_GET, send_jpeg);
    server.on("/status", HTTP_GET, send_status);
    server.begin();

    window_at = millis();
    next_capture_at = window_at;
}

void loop()
{
    if (receive_state == ReceiveState::Header) {
        receive_header();
    }
    if (receive_state == ReceiveState::Payload) {
        receive_payload();
    }
    if (receive_state == ReceiveState::Idle) {
        server.handleClient();
        if (uart_ready && (int32_t)(millis() - next_capture_at) >= 0) {
            begin_request();
        }
    }

    const uint32_t now = millis();
    const uint32_t span = now - window_at;
    if (span >= RATE_WINDOW_MS) {
        link_millifps = (uint32_t)((uint64_t)window_frames * 1000000u / span);
        jpeg_bytes_per_sec = (uint32_t)((uint64_t)window_bytes * 1000u / span);
        window_frames = 0;
        window_bytes = 0;
        window_at = now;
    }
    delay(1);
}

