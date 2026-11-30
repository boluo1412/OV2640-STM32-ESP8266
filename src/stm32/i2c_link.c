#include "i2c_link.h"
#include "stm32f1xx_hal.h"

#define I2C_LINK_TRANSFER_MS 100u
#define I2C_LINK_BUS_ERRORS (I2C_SR1_BERR | I2C_SR1_ARLO | I2C_SR1_OVR)

static I2C_HandleTypeDef link;

bool i2c_link_init(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_I2C2_CLK_ENABLE();
    GPIO_InitTypeDef pins = {
        .Pin = GPIO_PIN_10 | GPIO_PIN_11,
        .Mode = GPIO_MODE_AF_OD,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_HIGH
    };
    HAL_GPIO_Init(GPIOB, &pins);

    link.Instance = I2C2;
    link.Init.ClockSpeed = MP_I2C_HZ;
    link.Init.DutyCycle = I2C_DUTYCYCLE_2;
    link.Init.OwnAddress1 = MP_I2C_ADDRESS << 1;
    link.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
    link.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
    link.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
    link.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
    return HAL_I2C_Init(&link) == HAL_OK;
}

static void reset_link(void)
{
    __HAL_RCC_I2C2_FORCE_RESET();
    __HAL_RCC_I2C2_RELEASE_RESET();
    HAL_I2C_Init(&link);
}

static I2cLinkEvent receive_request(uint8_t request[MP_PACKET_SIZE], uint32_t start)
{
    size_t count = 0;
    for (;;) {
        const uint32_t status = I2C2->SR1;
        if (status & I2C_LINK_BUS_ERRORS || HAL_GetTick() - start >= I2C_LINK_TRANSFER_MS) {
            return I2C_LINK_ERROR;
        }
        if (status & I2C_SR1_RXNE) {
            const uint8_t byte = (uint8_t)I2C2->DR;
            if (count < MP_PACKET_SIZE) {
                request[count] = byte;
            }
            ++count;
        } else if (status & I2C_SR1_STOPF) {
            // Reading SR1 followed by writing CR1 clears STOPF and disables ACK.
            I2C2->CR1 = I2C_CR1_PE;
            return count == MP_PACKET_SIZE ? I2C_LINK_REQUEST : I2C_LINK_ERROR;
        }
    }
}

static I2cLinkEvent send_response(const uint8_t *response, uint32_t start)
{
    size_t count = 0;
    for (;;) {
        const uint32_t status = I2C2->SR1;
        if (status & I2C_LINK_BUS_ERRORS || HAL_GetTick() - start >= I2C_LINK_TRANSFER_MS) {
            return I2C_LINK_ERROR;
        }
        if (status & I2C_SR1_AF) {
            // The master terminates the read with a NACK on the last byte.
            __HAL_I2C_CLEAR_FLAG(&link, I2C_FLAG_AF);
            CLEAR_BIT(I2C2->CR1, I2C_CR1_ACK);
            return response && count == MP_PACKET_SIZE ? I2C_LINK_RESPONSE_SENT : I2C_LINK_IDLE;
        }
        if (status & I2C_SR1_TXE) {
            I2C2->DR = response && count < MP_PACKET_SIZE ? response[count] : 0;
            if (count < MP_PACKET_SIZE) {
                ++count;
            }
        }
    }
}

I2cLinkEvent i2c_link_wait(uint8_t request[MP_PACKET_SIZE], const uint8_t *response,
                          uint32_t timeout_ms)
{
    const uint32_t start = HAL_GetTick();
    SET_BIT(I2C2->CR1, I2C_CR1_ACK);
    for (;;) {
        const uint32_t status = I2C2->SR1;
        if (status & I2C_LINK_BUS_ERRORS) {
            reset_link();
            return I2C_LINK_ERROR;
        }
        if (status & I2C_SR1_ADDR) {
            const bool master_reads = (I2C2->SR2 & I2C_SR2_TRA) != 0;
            const uint32_t addressed_at = HAL_GetTick();
            const I2cLinkEvent event = master_reads ? send_response(response, addressed_at)
                                                    : receive_request(request, addressed_at);
            if (event == I2C_LINK_ERROR) {
                reset_link();
            }
            return event;
        }
        if (status & I2C_SR1_STOPF) {
            I2C2->CR1 = I2C_CR1_PE | I2C_CR1_ACK;
        }
        if (timeout_ms && HAL_GetTick() - start >= timeout_ms) {
            CLEAR_BIT(I2C2->CR1, I2C_CR1_ACK);
            return I2C_LINK_IDLE;
        }
    }
}
