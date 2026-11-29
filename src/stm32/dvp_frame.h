#ifndef DVP_FRAME_H
#define DVP_FRAME_H

#include "bridge_protocol.h"

#define DVP_HREF (1u << 8)
#define DVP_VSYNC (1u << 9)
#define DVP_VSYNC_BLANK_LEVEL (MP_OV_VSYNC_BLANK_LOW ? 0u : DVP_VSYNC)

typedef enum {
    DVP_WAIT_VIDEO,
    DVP_WAIT_BLANK_START,
    DVP_WAIT_BLANK_END,
    DVP_IN_FRAME,
    DVP_COMPLETE,
    DVP_TOO_LONG
} DvpPhase;

typedef struct {
    DvpPhase phase;
    uint32_t count;
    uint32_t scanned;
    uint32_t first_vsync;
    uint32_t frame_clocks;
} DvpFrame;

static inline void dvp_consume(DvpFrame *frame, uint8_t *bytes,
                               const volatile uint32_t *samples, size_t size)
{
    DvpPhase phase = frame->phase;
    uint32_t count = frame->count;

    for (size_t i = 0; i < size; ++i) {
        uint32_t sample = samples[i];
        bool blanking = (sample & DVP_VSYNC) == DVP_VSYNC_BLANK_LEVEL;
        if (phase == DVP_IN_FRAME) {
            if (blanking) {
                frame->frame_clocks = frame->scanned + (uint32_t)i - frame->first_vsync;
                phase = DVP_COMPLETE;
                break;
            }
            if (sample & DVP_HREF) {
                if (count == MP_MAX_JPEG_BYTES) {
                    phase = DVP_TOO_LONG;
                    break;
                }
                bytes[count++] = (uint8_t)sample;
            }
        } else if (phase == DVP_WAIT_VIDEO && !blanking) {
            phase = DVP_WAIT_BLANK_START;
        } else if (phase == DVP_WAIT_BLANK_START && blanking) {
            frame->first_vsync = frame->scanned + (uint32_t)i;
            phase = DVP_WAIT_BLANK_END;
        } else if (phase == DVP_WAIT_BLANK_END && !blanking) {
            phase = DVP_IN_FRAME;
            if (sample & DVP_HREF) {
                bytes[count++] = (uint8_t)sample;
            }
        }
    }

    frame->phase = phase;
    frame->count = count;
    frame->scanned += (uint32_t)size;
}

static inline bool dvp_jpeg_bounds(const uint8_t *bytes, size_t used,
                                   size_t *start, size_t *size)
{
    size_t offset = 0;
    while (offset + 1u < used && offset < 64u) {
        if (bytes[offset] == 0xFF && bytes[offset + 1] == 0xD8) {
            for (size_t end = used; end >= offset + 4u; --end) {
                if (bytes[end - 2] == 0xFF && bytes[end - 1] == 0xD9) {
                    *start = offset;
                    *size = end - offset;
                    return true;
                }
            }
            return false;
        }
        ++offset;
    }
    return false;
}

#endif

