#include <Arduino.h>
#include <Wire.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>

#include "bridge_config.h"
#include "bridge_protocol.h"
#include "preview_page.h"

static constexpr uint8_t PIN_SDA = D7;
static constexpr uint8_t PIN_SCL = D5;
static constexpr uint32_t I2C_REPLY_MS = 250u;
static constexpr uint32_t I2C_CAPTURE_REPLY_MS = 1500u;

static_assert(I2C_BUFFER_LENGTH >= MP_PACKET_SIZE, "Wire must hold one complete bridge packet");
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
static uint32_t i2c_hello_rtt_us;
static uint32_t i2c_capture_rtt_us;
static uint32_t i2c_frame_info_us;
static uint32_t i2c_frame_read_us;
static uint32_t i2c_release_us;
static uint32_t jpeg_check_us;
static uint32_t frame_acquire_us;
static uint32_t stream_write_us;
static uint32_t last_stream_frame_at;
static uint32_t stream_frame_interval_us;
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
    MpPacket request;
    mp_packet_init(&request, type, next_sequence());
    request.frame_id = request_frame;
    request.offset = offset;
    request.count = count;
    uint8_t wire[MP_PACKET_SIZE];
    mp_packet_encode(wire, &request);

    Wire.beginTransmission((uint8_t)MP_I2C_ADDRESS);
    const size_t queued = Wire.write(wire, sizeof(wire));
    const uint8_t tx_error = Wire.endTransmission();
    if (queued != sizeof(wire) || tx_error) {
        fault_code = "I2C_REQUEST_FAILED";
        fault_reason = "写入 STM32 失败，检查地址、SDA/SCL 和上拉";
        fault_detail = tx_error;
        fault_aux = type;
        ++errors;
        return false;
    }

    const uint32_t start = millis();
    const uint32_t timeout = type == MP_CMD_CAPTURE_JPEG ? I2C_CAPTURE_REPLY_MS : I2C_REPLY_MS;
    size_t received = 0;
    do {
        // The slave NACKs its address while preparing the response.
        received = Wire.requestFrom((uint8_t)MP_I2C_ADDRESS, sizeof(wire), true);
        if (received == sizeof(wire)) {
            break;
        }
        delay(2);
    } while (millis() - start < timeout);

    for (size_t i = 0; i < received; ++i) {
        wire[i] = (uint8_t)Wire.read();
    }

    if (received != sizeof(wire)) {
        fault_code = "I2C_RESPONSE_TIMEOUT";
        fault_reason = "未收到完整 I²C 应答";
        fault_detail = received;
    } else if (!mp_packet_decode(response, wire)) {
        fault_code = "I2C_BAD_RESPONSE";
        fault_reason = "I²C 响应包格式或 CRC 校验失败";
        fault_detail = received;
    } else if (response->seq != request.seq || response->type != (uint8_t)(type | 0x80u)) {
        fault_code = "I2C_SEQUENCE_ERROR";
        fault_reason = "I²C 应答序号或命令类型不匹配";
        fault_detail = response->seq;
    } else {
        return true;
    }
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

static bool capture_frame(uint32_t *retry_ms = nullptr)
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
    if (retry_ms && response.status == MP_ERR_CAPTURE_RATE && response.count >= 4) {
        // The two boards may start their timers a few milliseconds apart.
        *retry_ms = min(mp_get_u32(response.payload), (uint32_t)STREAM_RETRY_MS) + 2u;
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
    i2c_hello_rtt_us = capture_started - acquire_started;
    i2c_capture_rtt_us = capture_done - capture_started;
    i2c_frame_info_us = read_started - info_started;
    i2c_frame_read_us = release_started - read_started;
    i2c_release_us = check_started - release_started;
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
    const bool streaming = stream_client.connected();
    const uint32_t interval = streaming && micros() - last_stream_frame_at <= 1000000u
                                  ? stream_frame_interval_us : 0;
    snprintf(json, sizeof(json),
             "{\"streaming\":%s,\"ok\":%s,\"code\":\"%s\",\"reason\":\"%s\",\"frame_id\":%lu,\"frame_bytes\":%lu,\"capture_ms\":%lu,\"pclk_hz\":%lu,\"errors\":%lu,\"detail\":%lu,\"aux\":%lu,"
             "\"i2c_hello_rtt_us\":%lu,\"i2c_capture_rtt_us\":%lu,\"i2c_frame_info_us\":%lu,"
             "\"i2c_frame_read_us\":%lu,\"i2c_release_us\":%lu,\"jpeg_check_us\":%lu,"
             "\"frame_acquire_us\":%lu,\"stream_write_us\":%lu,\"stream_frame_interval_us\":%lu}",
             streaming ? "true" : "false",
             jpeg_length && fault_code == "OK" ? "true" : "false", fault_code.c_str(), fault_reason.c_str(),
             (unsigned long)frame_id, (unsigned long)jpeg_length,
             (unsigned long)capture_ms, (unsigned long)pclk_hz, (unsigned long)errors,
             (unsigned long)fault_detail, (unsigned long)fault_aux,
             (unsigned long)i2c_hello_rtt_us, (unsigned long)i2c_capture_rtt_us,
             (unsigned long)i2c_frame_info_us, (unsigned long)i2c_frame_read_us,
             (unsigned long)i2c_release_us, (unsigned long)jpeg_check_us,
             (unsigned long)frame_acquire_us, (unsigned long)stream_write_us,
             (unsigned long)interval);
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
    last_stream_frame_at = 0;
    stream_frame_interval_us = 0;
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

    const uint32_t started = millis();
    uint32_t retry_ms = STREAM_RETRY_MS;
    if (!capture_frame(&retry_ms)) {
        next_stream_capture = millis() + retry_ms;
        return;
    }
    // Acquisition and transfer count toward the minimum start-to-start interval.
    next_stream_capture = started + MP_CAPTURE_PERIOD_MS;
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
    const uint32_t write_done = micros();
    stream_write_us = write_done - write_started;
    stream_frame_interval_us = last_stream_frame_at ? write_done - last_stream_frame_at : 0;
    last_stream_frame_at = write_done;
}

static void capture_request()
{
    if (stream_client.connected()) {
        server.send(409, "application/json; charset=utf-8", "{\"ok\":false,\"code\":\"STREAM_ACTIVE\"}");
        return;
    }
    const bool ok = capture_frame();
    if (!ok) {
        Serial.printf("[ESP] %s detail=%lu aux=%lu\n", fault_code.c_str(),
                      (unsigned long)fault_detail, (unsigned long)fault_aux);
    }
    server.send(ok ? 200 : 503, "application/json; charset=utf-8",
                ok ? "{\"ok\":true}" : "{\"ok\":false}");
}

void setup()
{
    Serial.begin(115200);
    Wire.begin(PIN_SDA, PIN_SCL);
    Wire.setClock(MP_I2C_HZ);
    Wire.setClockStretchLimit(2000);

    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_NAME, AP_PASSWORD);

    server.addHook(open_stream);
    server.on("/", HTTP_GET, [] { server.send_P(200, "text/html; charset=utf-8", PREVIEW_PAGE); });
    server.on("/capture", HTTP_POST, capture_request);
    server.on("/jpg", HTTP_GET, send_jpeg);
    server.on("/status", HTTP_GET, send_status);
    server.begin();
    Serial.println("[ESP] I2C camera bridge ready at 192.168.4.1");
}

void loop()
{
    server.handleClient();
    service_stream();
    yield();
}
