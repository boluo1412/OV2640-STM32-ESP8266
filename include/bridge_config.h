#ifndef BRIDGE_CONFIG_H
#define BRIDGE_CONFIG_H

#define MP_MAX_JPEG_BYTES 16384u
#define MP_CAPTURE_PERIOD_MS 150u
#define MP_CAMERA_TIMEOUT_MS 600u
#define MP_I2C_ADDRESS 0x42u
#ifndef MP_I2C_HZ
#define MP_I2C_HZ 400000u
#endif
#define MP_I2C_RESPONSE_HOLD_MS 1500u

#ifndef MP_IMAGE_WIDTH
#define MP_IMAGE_WIDTH 320u
#endif
#ifndef MP_IMAGE_HEIGHT
#define MP_IMAGE_HEIGHT 240u
#endif
#ifndef MP_JPEG_QS
#define MP_JPEG_QS 24u
#endif
#ifndef MP_OV_DVP_DIV
// Leave enough time to process each DMA half before it is reused.
#define MP_OV_DVP_DIV 32u
#endif
#ifndef MP_OV_EXTERNAL_XCLK
#define MP_OV_EXTERNAL_XCLK 0
#endif
#ifndef MP_PCLK_FALLING_EDGE
#define MP_PCLK_FALLING_EDGE 0
#endif
#ifndef MP_OV_VSYNC_BLANK_LOW
// This module asserts HREF while VSYNC is high.
#define MP_OV_VSYNC_BLANK_LOW 1
#endif

#endif
