#ifndef BRIDGE_PROTOCOL_H
#define BRIDGE_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "bridge_config.h"

#define MP_PACKET_SIZE 256u
#define MP_PACKET_CRC_OFFSET 254u
#define MP_PACKET_PAYLOAD_OFFSET 20u
#define MP_PACKET_PAYLOAD_SIZE 234u
#define MP_MAX_READ_BYTES 200u
#define MP_MAGIC0 0x4Du
#define MP_MAGIC1 0x50u
#define MP_VERSION 1u

typedef enum {
    MP_CMD_HELLO = 1,
    MP_CMD_CAPTURE_JPEG = 2,
    MP_CMD_FRAME_INFO = 3,
    MP_CMD_READ_FRAME = 4,
    MP_CMD_RELEASE_FRAME = 5,
    MP_CMD_STATUS = 6
} MpCommand;

typedef enum {
    MP_OK = 0,
    MP_ERR_BOARD = 1,
    MP_ERR_SCCB = 2,
    MP_ERR_SENSOR_ID = 3,
    MP_ERR_SENSOR_CONFIG = 4,
    MP_ERR_CAPTURE_TIMEOUT = 5,
    MP_ERR_NO_HREF = 6,
    MP_ERR_DMA = 7,
    MP_ERR_FRAME_TOO_LARGE = 8,
    MP_ERR_JPEG_MARKERS = 9,
    MP_ERR_CAPTURE_RATE = 10,
    MP_ERR_BAD_PACKET = 11,
    MP_ERR_BAD_ARGUMENT = 12,
    MP_ERR_NOT_READY = 13,
    MP_ERR_BUSY = 14,
    MP_ERR_NO_FRAME = 15
} MpStatus;

typedef struct {
    uint8_t type;
    uint32_t seq;
    uint32_t frame_id;
    uint16_t offset;
    uint16_t count;
    uint8_t status;
    uint8_t payload[MP_PACKET_PAYLOAD_SIZE];
} MpPacket;

static inline uint16_t mp_crc16(const uint8_t *data, size_t size)
{
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (unsigned bit = 0; bit < 8u; ++bit) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static inline uint16_t mp_get_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t mp_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void mp_put_u16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static inline void mp_put_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static inline void mp_packet_init(MpPacket *packet, uint8_t type, uint32_t seq)
{
    *packet = (MpPacket){0};
    packet->type = type;
    packet->seq = seq;
}

static inline void mp_packet_encode(uint8_t out[MP_PACKET_SIZE], const MpPacket *packet)
{
    for (size_t i = 0; i < MP_PACKET_SIZE; ++i) {
        out[i] = 0;
    }
    out[0] = MP_MAGIC0;
    out[1] = MP_MAGIC1;
    out[2] = MP_VERSION;
    out[3] = packet->type;
    mp_put_u32(out + 4, packet->seq);
    mp_put_u32(out + 8, packet->frame_id);
    mp_put_u16(out + 12, packet->offset);
    mp_put_u16(out + 14, packet->count);
    out[16] = packet->status;
    for (size_t i = 0; i < MP_PACKET_PAYLOAD_SIZE; ++i) {
        out[MP_PACKET_PAYLOAD_OFFSET + i] = packet->payload[i];
    }
    mp_put_u16(out + MP_PACKET_CRC_OFFSET, mp_crc16(out, MP_PACKET_CRC_OFFSET));
}

static inline bool mp_packet_decode(MpPacket *packet, const uint8_t in[MP_PACKET_SIZE])
{
    if (in[0] != MP_MAGIC0 || in[1] != MP_MAGIC1 || in[2] != MP_VERSION ||
        in[17] != 0 || in[18] != 0 || in[19] != 0 ||
        mp_get_u16(in + MP_PACKET_CRC_OFFSET) != mp_crc16(in, MP_PACKET_CRC_OFFSET)) {
        return false;
    }
    *packet = (MpPacket){0};
    packet->type = in[3];
    packet->seq = mp_get_u32(in + 4);
    packet->frame_id = mp_get_u32(in + 8);
    packet->offset = mp_get_u16(in + 12);
    packet->count = mp_get_u16(in + 14);
    packet->status = in[16];
    for (size_t i = 0; i < MP_PACKET_PAYLOAD_SIZE; ++i) {
        packet->payload[i] = in[MP_PACKET_PAYLOAD_OFFSET + i];
    }
    return true;
}

typedef struct {
    uint8_t bytes[MP_PACKET_SIZE];
    size_t used;
} MpUartReader;

typedef enum {
    MP_UART_PENDING,
    MP_UART_VALID,
    MP_UART_BAD_PACKET
} MpUartReadResult;

static inline MpUartReadResult mp_uart_feed(MpUartReader *reader, uint8_t byte,
                                           MpPacket *packet)
{
    if ((reader->used == 0 && byte != MP_MAGIC0) ||
        (reader->used == 1 && byte != MP_MAGIC1)) {
        reader->used = byte == MP_MAGIC0 ? 1u : 0u;
        if (reader->used) {
            reader->bytes[0] = byte;
        }
        return MP_UART_PENDING;
    }

    reader->bytes[reader->used++] = byte;
    if (reader->used < MP_PACKET_SIZE) {
        return MP_UART_PENDING;
    }
    reader->used = 0;
    if (mp_packet_decode(packet, reader->bytes)) {
        return MP_UART_VALID;
    }

    // A dropped byte may place the next packet's magic inside this candidate.
    for (size_t i = 1; i < MP_PACKET_SIZE; ++i) {
        if (reader->bytes[i] == MP_MAGIC0 &&
            (i + 1 == MP_PACKET_SIZE || reader->bytes[i + 1] == MP_MAGIC1)) {
            reader->used = MP_PACKET_SIZE - i;
            memmove(reader->bytes, reader->bytes + i, reader->used);
            break;
        }
    }
    return MP_UART_BAD_PACKET;
}

static inline bool mp_jpeg_markers_ok(const uint8_t *data, size_t size)
{
    return size >= 4u && data[0] == 0xFF && data[1] == 0xD8 &&
           data[size - 2] == 0xFF && data[size - 1] == 0xD9;
}

static inline uint32_t mp_frame_timing(uint32_t capture_ms, uint32_t vsync_ms)
{
    return (capture_ms & 0xFFFFu) | (vsync_ms << 16);
}

#endif


