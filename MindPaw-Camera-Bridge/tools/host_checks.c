#include <assert.h>
#include <stdio.h>

#include "bridge_protocol.h"
#include "dvp_frame.h"
#include "test_pattern_jpeg.h"

static void check_uart(void)
{
    const MpHeader expected = {
        .type = MP_JPEG_FRAME, .status = MP_OK, .seq = 0x12345678u,
        .length = sizeof(test_jpeg), .detail = mp_frame_timing(72, 55),
        .aux = 1000000u, .payload_crc = mp_crc32(test_jpeg, sizeof(test_jpeg))
    };
    assert(mp_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);
    assert(mp_crc32(NULL, 0) == 0);
    assert(mp_wire_ms(MP_UART_BAUD / 10u) == 1000u);
    assert(mp_jpeg_markers_ok(test_jpeg, sizeof(test_jpeg)));

    uint8_t packet[MP_HEADER_SIZE];
    mp_encode(packet, &expected);
    assert(packet[8] == 0x78 && packet[11] == 0x12);

    MpHeader got;
    MpHeaderReader reader = {0};
    assert(mp_feed_header(&reader, 0xAB, &got) == MP_READER_PENDING);
    for (size_t i = 0; i < MP_HEADER_SIZE; ++i) {
        MpReadResult result = mp_feed_header(&reader, packet[i], &got);
        assert(result == (i + 1 == MP_HEADER_SIZE ? MP_READER_VALID : MP_READER_PENDING));
    }
    assert(got.type == expected.type && got.status == expected.status);
    assert(got.seq == expected.seq && got.length == expected.length);
    assert(got.detail == expected.detail && got.aux == expected.aux);
    assert(got.payload_crc == expected.payload_crc);

    // A truncated frame header followed immediately by a full header.
    for (size_t i = 0; i < MP_HEADER_SIZE - 2; ++i) {
        assert(mp_feed_header(&reader, packet[i], &got) == MP_READER_PENDING);
    }
    assert(mp_feed_header(&reader, packet[0], &got) == MP_READER_PENDING);
    assert(mp_feed_header(&reader, packet[1], &got) == MP_READER_CRC_ERROR);
    for (size_t i = 2; i < MP_HEADER_SIZE; ++i) {
        MpReadResult result = mp_feed_header(&reader, packet[i], &got);
        assert(result == (i + 1 == MP_HEADER_SIZE ? MP_READER_VALID : MP_READER_PENDING));
    }
    assert(got.seq == expected.seq);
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
    assert(frame.phase == DVP_WAIT_BLANK_END && frame.count == 0);
    dvp_consume(&frame, out, second, sizeof(second) / sizeof(second[0]));
    assert(frame.phase == DVP_IN_FRAME && frame.count == 4);
    dvp_consume(&frame, out, third, sizeof(third) / sizeof(third[0]));
    assert(frame.phase == DVP_COMPLETE && frame.count == 7 && frame.frame_clocks == 10);
    size_t offset = 0;
    size_t size = 0;
    assert(dvp_jpeg_bounds(out, frame.count, &offset, &size));
    assert(offset == 1 && size == 5 && mp_jpeg_markers_ok(out + offset, size));
    assert(!dvp_jpeg_bounds(out, 5, &offset, &size));

    frame = (DvpFrame){.phase = DVP_IN_FRAME, .count = MP_MAX_JPEG_BYTES};
    const uint32_t too_large[] = {video | DVP_HREF | 0xFF};
    dvp_consume(&frame, out, too_large, 1);
    assert(frame.phase == DVP_TOO_LONG && frame.count == MP_MAX_JPEG_BYTES);
}

int main(void)
{
    check_uart();
    check_dvp();
    puts("PASS: UART header, CRC32, timing, resynchronization, DVP framing and JPEG bounds");
    return 0;
}

