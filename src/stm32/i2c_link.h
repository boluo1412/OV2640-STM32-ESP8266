#ifndef I2C_LINK_H
#define I2C_LINK_H

#include "bridge_protocol.h"

typedef enum {
    I2C_LINK_IDLE,
    I2C_LINK_REQUEST,
    I2C_LINK_RESPONSE_SENT,
    I2C_LINK_ERROR
} I2cLinkEvent;

bool i2c_link_init(void);
I2cLinkEvent i2c_link_wait(uint8_t request[MP_PACKET_SIZE], const uint8_t *response,
                          uint32_t timeout_ms);

#endif
