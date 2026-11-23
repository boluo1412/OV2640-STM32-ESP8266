#ifndef BRIDGE_PROTOCOL_H
#define BRIDGE_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "bridge_config.h"

#define MP_HEADER_SIZE 32u
#define MP_MAGIC_SIZE 4u
#define MP_VERSION 1u

static const uint8_t mp_magic[MP_MAGIC_SIZE] = {0x4D, 0x50, 0x43, 0xA7};

typedef enum {
    MP_CAPTURE_REQUEST = 1,
    MP_JPEG_FRAME = 2,
    MP_ERROR_REPLY = 3
} MpMessage;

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
    MP_ERR_PREVIOUS_TX = 11
} MpStatus;

typedef struct {
    uint8_t type;
    uint16_t status;
    uint32_t seq;
    uint32_t length;
    uint32_t detail;
    uint32_t aux;
    uint32_t payload_crc;
} MpHeader;

typedef struct {
    uint8_t bytes[MP_HEADER_SIZE];
    size_t used;
} MpHeaderReader;

static inline uint32_t mp_crc32(const uint8_t *data, size_t size)
{
    static const uint32_t lut[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
    };
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        crc = (crc >> 4) ^ lut[crc & 15u];
        crc = (crc >> 4) ^ lut[crc & 15u];
    }
    return crc ^ 0xFFFFFFFFu;
}

static inline void mp_put_u32(uint8_t *out, uint32_t value)
{
    for (unsigned i = 0; i < 4u; ++i) {
        out[i] = (uint8_t)(value >> (8u * i));
    }
}

static inline uint32_t mp_get_u32(const uint8_t *in)
{
    return (uint32_t)in[0] | ((uint32_t)in[1] << 8) |
           ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
}

static inline void mp_encode(uint8_t out[MP_HEADER_SIZE], const MpHeader *header)
{
    memcpy(out, mp_magic, MP_MAGIC_SIZE);
    out[4] = MP_VERSION;
    out[5] = header->type;
    out[6] = (uint8_t)header->status;
    out[7] = (uint8_t)(header->status >> 8);
    mp_put_u32(out + 8, header->seq);
    mp_put_u32(out + 12, header->length);
    mp_put_u32(out + 16, header->detail);
    mp_put_u32(out + 20, header->aux);
    mp_put_u32(out + 24, header->payload_crc);
    mp_put_u32(out + 28, mp_crc32(out, 28u));
}

typedef enum {
    MP_READER_PENDING,
    MP_READER_VALID,
    MP_READER_CRC_ERROR,
    MP_READER_VERSION_ERROR
} MpReadResult;

// The first magic byte appears only once in the marker.
static inline MpReadResult mp_feed_header(MpHeaderReader *reader, uint8_t value, MpHeader *out)
{
    if (reader->used < MP_MAGIC_SIZE && value != mp_magic[reader->used]) {
        reader->used = 0;
        if (value != mp_magic[0]) {
            return MP_READER_PENDING;
        }
    }
    reader->bytes[reader->used++] = value;
    if (reader->used != MP_HEADER_SIZE) {
        return MP_READER_PENDING;
    }

    const uint8_t *bytes = reader->bytes;
    reader->used = 0;
    if (mp_crc32(bytes, 28u) != mp_get_u32(bytes + 28)) {
        // A new packet may have started inside a truncated header.
        for (size_t start = 1; start < MP_HEADER_SIZE; ++start) {
            size_t left = MP_HEADER_SIZE - start;
            size_t compare = left < MP_MAGIC_SIZE ? left : MP_MAGIC_SIZE;
            if (memcmp(bytes + start, mp_magic, compare) == 0) {
                memmove(reader->bytes, bytes + start, left);
                reader->used = left;
                break;
            }
        }
        return MP_READER_CRC_ERROR;
    }
    if (bytes[4] != MP_VERSION) {
        return MP_READER_VERSION_ERROR;
    }

    out->type = bytes[5];
    out->status = (uint16_t)(bytes[6] | ((uint16_t)bytes[7] << 8));
    out->seq = mp_get_u32(bytes + 8);
    out->length = mp_get_u32(bytes + 12);
    out->detail = mp_get_u32(bytes + 16);
    out->aux = mp_get_u32(bytes + 20);
    out->payload_crc = mp_get_u32(bytes + 24);
    return MP_READER_VALID;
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

static inline uint32_t mp_wire_ms(uint32_t bytes)
{
    return (uint32_t)(((uint64_t)bytes * 10000u + MP_UART_BAUD - 1u) / MP_UART_BAUD);
}

#endif

