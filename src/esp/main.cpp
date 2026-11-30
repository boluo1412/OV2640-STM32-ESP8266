#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>

#include "bridge_config.h"
#include "bridge_protocol.h"
#include "preview_page.h"

static constexpr uint32_t UART_REPLY_MS = 250;
static constexpr uint32_t UART_CAPTURE_REPLY_MS = 1500;
static bool uart_ready;
static const char *const AP_NAME = "MindPaw-Camera";
static const char *const AP_PASSWORD = "mindpawcam";

static ESP8266WebServer server(80);
static WiFiClient stream_client;
static uint32_t next_stream_capture;
static constexpr uint32_t STREAM_RETRY_MS = 500;
static uint8_t jpeg[MP_MAX_JPEG_BYTES];
static uint32_t jpeg_length;
static uint32_t frame_id;
static uint32_t sequence;
static uint32_t capture_ms;
static uint32_t uart_hello_rtt_us;
static uint32_t uart_capture_rtt_us;
static uint32_t uart_frame_info_us;
static uint32_t uart_frame_read_us;
static uint32_t uart_release_us;
static uint32_t jpeg_check_us;
static uint32_t frame_acquire_us;
static uint32_t stream_write_us;
static uint32_t pclk_hz;
static uint32_t errors;
static uint32_t fault_detail;
static uint32_t fault_aux;
static String fault_code = "WAITING_FOR_FIRST_FRAME";
static String fault_reason = "等待 STM32 摄像头响应";

static uint32_t next_sequence()
{
    ++sequence;
    if (!sequence) {
        ++sequence;
    }
    return sequence;
}

static bool request_packet(uint8_t type, uint32_t request_frame, uint16_t offset,
                           uint16_t count, MpPacket *response)
{
    if (!uart_ready) {
        fault_code = "UART_INIT_FAILED";
        fault_reason = "ESP8266 图传串口未初始化";
        ++errors;
        return false;
    }

    MpPacket request;
    mp_packet_init(&request, type, next_sequence());
    request.frame_id = request_frame;
    request.offset = offset;
    request.count = count;
    uint8_t tx[MP_PACKET_SIZE];
    mp_packet_encode(tx, &request);

    // Discard bytes left by an earlier timed-out request.
    for (int pending = Serial.available(); pending > 0; --pending) {
        Serial.read();
    }
    if (Serial.write(tx, sizeof(tx)) != sizeof(tx)) {
        fault_code = "UART_TX_FAILED";
        fault_reason = "ESP8266 没有完整写出 UART 请求";
        ++errors;
        return false;
    }

    const uint32_t start = millis();
    const uint32_t timeout = type == MP_CMD_CAPTURE_JPEG ? UART_CAPTURE_REPLY_MS : UART_REPLY_MS;
    uint32_t last_byte_at = start;
    MpUartReader reader = {};
    bool bad_packet = false;
    bool wrong_sequence = false;
    while (millis() - start < timeout) {
        if (millis() - last_byte_at >= MP_UART_RX_GAP_MS) {
            reader.used = 0;
        }
        const int available = Serial.available();
        for (int i = 0; i < available; ++i) {
            const int byte = Serial.read();
            if (byte < 0) {
                break;
            }
            last_byte_at = millis();
            const MpUartReadResult result = mp_uart_feed(&reader, (uint8_t)byte, response);
            if (result == MP_UART_VALID) {
                if (response->seq == request.seq && response->type == (uint8_t)(type | 0x80u)) {
                    return true;
                }
                wrong_sequence = true;
            } else if (result == MP_UART_BAD_PACKET) {
                bad_packet = true;
            }
        }
        yield();
    }

    if (wrong_sequence) {
        fault_code = "UART_SEQUENCE_ERROR";
        fault_reason = "UART 响应序号或命令类型不匹配";
    } else if (bad_packet) {
        fault_code = "UART_BAD_RESPONSE";
        fault_reason = "UART 响应包格式或 CRC 校验失败";
    } else {
        fault_code = "UART_RESPONSE_TIMEOUT";
        fault_reason = "未收到完整 UART 应答，检查交叉接线、共地和波特率";
    }
    fault_detail = reader.used;
    fault_aux = type;
    ++errors;
    return false;
}

static void camera_fault(const MpPacket &response)
{
    fault_detail = response.count >= 4 ? mp_get_u32(response.payload) : 0;
    fault_aux = response.count >= 8 ? mp_get_u32(response.payload + 4) : 0;
    switch (response.status) {
    case MP_ERR_SCCB:
        fault_code = "OV2640_SCCB_FAILED";
        fault_reason = "检查 PB6/PB7、SCCB 上拉、供电、RST、PWDN 和摄像头时钟";
        break;
    case MP_ERR_SENSOR_ID:
        fault_code = "OV2640_ID_MISMATCH";
        fault_reason = "摄像头 PID 或版本号异常";
        break;
    case MP_ERR_SENSOR_CONFIG:
        fault_code = "OV2640_REGISTER_WRITE_FAILED";
        fault_reason = "写入摄像头配置失败";
        break;
    case MP_ERR_CAPTURE_TIMEOUT:
        fault_code = "PCLK_OR_VSYNC_TIMEOUT";
        fault_reason = fault_aux < 512 ? "DMA 样本不足，检查 PA6 的 PCLK 和摄像头时钟"
                                     : "有 DMA 样本，检查 PC9 的 VSYNC 和同步极性";
        break;
    case MP_ERR_NO_HREF:
        fault_code = "NO_HREF_BYTES";
        fault_reason = "帧内无有效数据，检查 PC8 的 HREF";
        break;
    case MP_ERR_DMA:
        fault_code = "DMA_ERROR_OR_OVERRUN";
        fault_reason = "DMA 传输错误或采样来不及处理, 检查 PCLK";
        break;
    case MP_ERR_FRAME_TOO_LARGE:
        fault_code = "FRAME_TOO_LARGE";
        fault_reason = "摄像头数据超过 16 KiB";
        break;
    case MP_ERR_JPEG_MARKERS:
        fault_code = "JPEG_SOI_EOI_MISSING";
        fault_reason = "检查 D0～D7 位序和 PCLK 采样边沿";
        break;
    case MP_ERR_CAPTURE_RATE:
        fault_code = "CAPTURE_TOO_SOON";
        fault_reason = "抓拍间隔过短";
        break;
    default:
        fault_code = "STM32_CAPTURE_ERROR";
        fault_reason = "STM32 返回错误 " + String(response.status);
        break;
    }
    ++errors;
}

static bool capture_frame()
{
    fault_detail = fault_aux = 0;
    const uint32_t acquire_started = micros();
    MpPacket response;
    if (!request_packet(MP_CMD_HELLO, 0, 0, 0, &response) || response.status != MP_OK) {
        return false;
    }
    const uint32_t capture_started = micros();
    if (!request_packet(MP_CMD_CAPTURE_JPEG, 0, 0, 0, &response)) {
        return false;
    }
    if (response.status != MP_OK) {
        camera_fault(response);
        return false;
    }
    const uint32_t capture_done = micros();
    const uint32_t sampled_capture_ms = response.count >= 4 ? mp_get_u16(response.payload) : 0;
    const uint32_t sampled_pclk_hz = response.count >= 8 ? mp_get_u32(response.payload + 4) : 0;

    const uint32_t info_started = micros();
    if (!request_packet(MP_CMD_FRAME_INFO, 0, 0, 0, &response)) {
        return false;
    }
    if (response.status != MP_OK || response.count < 9) {
        fault_code = "FRAME_INFO_ERROR";
        fault_reason = "STM32 没有返回有效帧信息";
        ++errors;
        return false;
    }
    const uint32_t new_frame_id = response.frame_id;
    const uint32_t length = mp_get_u32(response.payload + 4);
    if (!length || length > sizeof(jpeg)) {
        fault_code = "FRAME_LENGTH_ERROR";
        fault_reason = "JPEG 长度超出缓冲区";
        ++errors;
        return false;
    }

    jpeg_length = 0;
    uint32_t received = 0;
    const uint32_t read_started = micros();
    while (received < length) {
        const uint16_t count = (uint16_t)min<uint32_t>(MP_MAX_READ_BYTES, length - received);
        if (!request_packet(MP_CMD_READ_FRAME, new_frame_id, (uint16_t)received,
                            count, &response)) {
            return false;
        }
        if (response.status != MP_OK || response.frame_id != new_frame_id ||
            response.offset != received ||
            response.count != count) {
            fault_code = "FRAME_READ_ERROR";
            fault_reason = "JPEG 分块读取失败";
            ++errors;
            return false;
        }
        memcpy(jpeg + received, response.payload, count);
        received += count;
        yield();
    }

    const uint32_t release_started = micros();
    request_packet(MP_CMD_RELEASE_FRAME, new_frame_id, 0, 0, &response);
    const uint32_t check_started = micros();
    if (!mp_jpeg_markers_ok(jpeg, received)) {
        fault_code = "BAD_JPEG";
        fault_reason = "JPEG 起止标志无效";
        ++errors;
        return false;
    }
    const uint32_t frame_checked = micros();
    jpeg_length = received;
    frame_id = new_frame_id;
    capture_ms = sampled_capture_ms;
    pclk_hz = sampled_pclk_hz;
    uart_hello_rtt_us = capture_started - acquire_started;
    uart_capture_rtt_us = capture_done - capture_started;
    uart_frame_info_us = read_started - info_started;
    uart_frame_read_us = release_started - read_started;
    uart_release_us = check_started - release_started;
    jpeg_check_us = frame_checked - check_started;
    frame_acquire_us = frame_checked - acquire_started;
    stream_write_us = 0;
    fault_code = "OK";
    fault_reason = "已接收完整 JPEG";
    return true;
}

static void send_status()
{
    char json[640];
    snprintf(json, sizeof(json),
             "{\"streaming\":%s,\"ok\":%s,\"code\":\"%s\",\"reason\":\"%s\",\"frame_id\":%lu,\"frame_bytes\":%lu,\"capture_ms\":%lu,\"pclk_hz\":%lu,\"errors\":%lu,\"detail\":%lu,\"aux\":%lu,"
             "\"uart_hello_rtt_us\":%lu,\"uart_capture_rtt_us\":%lu,\"uart_frame_info_us\":%lu,"
             "\"uart_frame_read_us\":%lu,\"uart_release_us\":%lu,\"jpeg_check_us\":%lu,"
             "\"frame_acquire_us\":%lu,\"stream_write_us\":%lu}",
             stream_client.connected() ? "true" : "false",
             jpeg_length && fault_code == "OK" ? "true" : "false", fault_code.c_str(), fault_reason.c_str(),
             (unsigned long)frame_id, (unsigned long)jpeg_length,
             (unsigned long)capture_ms, (unsigned long)pclk_hz, (unsigned long)errors,
             (unsigned long)fault_detail, (unsigned long)fault_aux,
             (unsigned long)uart_hello_rtt_us, (unsigned long)uart_capture_rtt_us,
             (unsigned long)uart_frame_info_us, (unsigned long)uart_frame_read_us,
             (unsigned long)uart_release_us, (unsigned long)jpeg_check_us,
             (unsigned long)frame_acquire_us, (unsigned long)stream_write_us);
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json; charset=utf-8", json);
}

static void send_jpeg()
{
    if (!jpeg_length) {
        server.send(503, "text/plain; charset=utf-8", "暂无可用图像");
        return;
    }
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("X-Frame-Id", String(frame_id));
    server.setContentLength(jpeg_length);
    server.send(200, "image/jpeg", "");
    WiFiClient client = server.client();
    if (client.write(jpeg, jpeg_length) != jpeg_length) {
        ++errors;
    }
}

static ESP8266WebServer::ClientFuture open_stream(
    const String &method, const String &uri, WiFiClient *client,
    ESP8266WebServer::ContentTypeFunction)
{
    if (method != "GET" || uri != "/stream") {
        return ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE;
    }
    client->setTimeout(500);
    if (stream_client.connected()) {
        client->print(F("HTTP/1.1 503 Service Unavailable\r\n"
                        "Content-Length: 0\r\nConnection: close\r\n\r\n"));
        return ESP8266WebServer::CLIENT_MUST_STOP;
    }

    static const char headers[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=mindpaw-frame\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n\r\n";
    if (client->write(reinterpret_cast<const uint8_t *>(headers), sizeof(headers) - 1) !=
        sizeof(headers) - 1) {
        return ESP8266WebServer::CLIENT_MUST_STOP;
    }

    stream_client = *client;
    next_stream_capture = millis();
    return ESP8266WebServer::CLIENT_IS_GIVEN;
}

static void service_stream()
{
    if (!stream_client.connected()) {
        stream_client = WiFiClient();
        return;
    }
    // The HTTP hook takes ownership after the request line, before header parsing.
    if (stream_client.available()) {
        uint8_t ignored[128];
        stream_client.read(ignored, sizeof(ignored));
    }
    if (static_cast<int32_t>(millis() - next_stream_capture) < 0) {
        return;
    }

    if (!capture_frame()) {
        next_stream_capture = millis() + STREAM_RETRY_MS;
        return;
    }
    // A successful capture cannot be followed immediately by another one.
    next_stream_capture = millis() + MP_CAPTURE_PERIOD_MS;
    char header[128];
    const int length = snprintf(header, sizeof(header),
                                "--mindpaw-frame\r\nContent-Type: image/jpeg\r\n"
                                "Content-Length: %lu\r\nX-Frame-Id: %lu\r\n\r\n",
                                (unsigned long)jpeg_length, (unsigned long)frame_id);
    if (!stream_client.connected()) {
        return;
    }
    const uint32_t write_started = micros();
    if (length < 0 || static_cast<size_t>(length) >= sizeof(header) ||
        stream_client.write(reinterpret_cast<const uint8_t *>(header), length) !=
            static_cast<size_t>(length) ||
        stream_client.write(jpeg, jpeg_length) != jpeg_length ||
        stream_client.write(reinterpret_cast<const uint8_t *>("\r\n"), 2) != 2) {
        ++errors;
        stream_client.abort();
        return;
    }
    stream_write_us = micros() - write_started;
}

static void capture_request()
{
    if (stream_client.connected()) {
        server.send(409, "application/json; charset=utf-8", "{\"ok\":false,\"code\":\"STREAM_ACTIVE\"}");
        return;
    }
    const bool ok = capture_frame();
    if (!ok) {
        Serial1.printf("[ESP] %s detail=%lu aux=%lu\n", fault_code.c_str(),
                      (unsigned long)fault_detail, (unsigned long)fault_aux);
    }
    server.send(ok ? 200 : 503, "application/json; charset=utf-8",
                ok ? "{\"ok\":true}" : "{\"ok\":false}");
}

void setup()
{
    Serial1.begin(115200);
    Serial.setRxBufferSize(1024);
    Serial.begin(MP_UART_BAUD, SERIAL_8N1);
    Serial.setDebugOutput(false);
    uart_ready = Serial.swap(); // UART0 RX/TX move to GPIO13/GPIO15 after boot.
    if (!uart_ready) {
        fault_code = "UART_INIT_FAILED";
        fault_reason = "ESP8266 图传串口未初始化";
    }

    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_NAME, AP_PASSWORD);

    server.addHook(open_stream);
    server.on("/", HTTP_GET, [] { server.send_P(200, "text/html; charset=utf-8", PREVIEW_PAGE); });
    server.on("/capture", HTTP_POST, capture_request);
    server.on("/jpg", HTTP_GET, send_jpeg);
    server.on("/status", HTTP_GET, send_status);
    server.begin();
    Serial1.println("[ESP] UART camera bridge ready at 192.168.4.1");
}

void loop()
{
    server.handleClient();
    service_stream();
    yield();
}
