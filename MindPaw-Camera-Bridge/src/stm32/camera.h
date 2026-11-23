#ifndef CAMERA_H
#define CAMERA_H

#include "bridge_protocol.h"
#include "stm32f1xx_hal.h"

typedef struct {
    const uint8_t *jpeg;
    MpStatus status;
    uint32_t length;
    uint32_t detail;
    uint32_t aux;
} CameraResult;

#if !defined(MP_TEST_PATTERN)
CameraResult camera_setup(void);
CameraResult camera_capture(void);
#endif

#endif

