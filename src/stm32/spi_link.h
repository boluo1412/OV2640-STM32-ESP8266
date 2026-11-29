#ifndef SPI_LINK_H
#define SPI_LINK_H

#include <stdbool.h>
#include <stdint.h>
#include "stm32f1xx_hal.h"
#include "bridge_protocol.h"

#define MP_SPI_TRANSACTION_SIZE MP_PACKET_SIZE

void spi_link_init(void);
bool spi_link_wait_exchange(const uint8_t tx[MP_SPI_TRANSACTION_SIZE],
                            uint8_t rx[MP_SPI_TRANSACTION_SIZE],
                            uint32_t timeout_ms);

#endif
