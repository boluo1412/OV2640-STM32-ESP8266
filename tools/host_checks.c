#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "bridge_protocol.h"
#include "dvp_frame.h"
#include "test_pattern_jpeg.h"

static void check_packet(void)
{
    MpPacket expected;
    mp_packet_init(&expected, MP_CMD_READ_FRAME, 0x12345678u);
    expected.frame_id = 7;
    expected.offset = 200;
    expected.count = 8;
    memcpy(expected.payload, test_jpeg, sizeof(test_jpeg) < MP_PACKET_PAYLOAD_SIZE ? sizeof(test_jpeg) : MP_PACKET_PAYLOAD_SIZE);

    assert(mp_crc16((const uint8_t *)"123456789", 9) == 0x29B1u);
    uint8_t wire[MP_PACKET_SIZE];
    mp_packet_encode(wire, &expected);
    MpPacket got;
    assert(mp_packet_decode(&got, wire));
    assert(got.type == expected.type && got.seq == expected.seq);
    assert(got.frame_id == expected.frame_id && got.offset == expected.offset);
    assert(got.count == expected.count);
    wire[10] ^= 1u;
    assert(!mp_packet_decode(&got, wire));
    assert(mp_jpeg_markers_ok(test_jpeg, sizeof(test_jpeg)));
}

static void check_uart_framing(void)
{
    MpUartReader reader = {0};
    MpPacket packet;
    uint8_t wire[MP_PACKET_SIZE];
    mp_packet_init(&packet, MP_CMD_HELLO, 42);
    mp_packet_encode(wire, &packet);

    assert(mp_uart_feed(&reader, 0xAA, &packet) == MP_UART_PENDING);
    assert(mp_uart_feed(&reader, MP_MAGIC0, &packet) == MP_UART_PENDING);
    for (size_t i = 0; i < sizeof(wire); ++i) {
        assert(mp_uart_feed(&reader, wire[i], &packet) ==
               (i + 1 == sizeof(wire) ? MP_UART_VALID : MP_UART_PENDING));
    }
    assert(packet.seq == 42 && packet.type == MP_CMD_HELLO);

    // A packet missing its last byte is rejected and the next magic is retained.
    for (size_t i = 0; i < sizeof(wire) - 1; ++i) {
        assert(mp_uart_feed(&reader, wire[i], &packet) == MP_UART_PENDING);
    }
    assert(mp_uart_feed(&reader, wire[0], &packet) == MP_UART_BAD_PACKET);
    for (size_t i = 1; i < sizeof(wire); ++i) {
        assert(mp_uart_feed(&reader, wire[i], &packet) ==
               (i + 1 == sizeof(wire) ? MP_UART_VALID : MP_UART_PENDING));
    }
    assert(packet.seq == 42 && reader.used == 0);
}

static void check_dvp(void)
{
    static uint8_t out[MP_MAX_JPEG_BYTES];
    const uint32_t blank = DVP_VSYNC_BLANK_LEVEL;
    const uint32_t video = DVP_VSYNC ^ blank;
    const uint32_t first[] = {blank, video, video | DVP_HREF | 0xA5, blank, blank};
    const uint32_t second[] = {
        video | DVP_HREF | 0x11, video | DVP_HREF | 0xFF,
        video | DVP_HREF | 0xD8, video | 0xF1, video | DVP_HREF | 0xFE
    };
    const uint32_t third[] = {
        video | DVP_HREF | 0xFF, video | DVP_HREF | 0xD9,
        video | DVP_HREF, blank, video | DVP_HREF | 0xAA
    };
    DvpFrame frame = {0};
    dvp_consume(&frame, out, first, sizeof(first) / sizeof(first[0]));
    dvp_consume(&frame, out, second, sizeof(second) / sizeof(second[0]));
    dvp_consume(&frame, out, third, sizeof(third) / sizeof(third[0]));
    size_t offset = 0;
    size_t size = 0;
    assert(frame.phase == DVP_COMPLETE && frame.count == 7);
    assert(dvp_jpeg_bounds(out, frame.count, &offset, &size));
    assert(offset == 1 && size == 5 && mp_jpeg_markers_ok(out + offset, size));
}

int main(void)
{
    check_packet();
    check_uart_framing();
    check_dvp();
    puts("PASS: UART packet CRC and resynchronization, DVP framing and JPEG bounds");
    return 0;
}
