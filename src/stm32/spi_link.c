#include "spi_link.h"

#define READY_PORT GPIOD
#define READY_PIN GPIO_PIN_2
#define CS_PORT GPIOA
#define CS_PIN GPIO_PIN_15

static void spi_link_set_ready(bool ready)
{
    HAL_GPIO_WritePin(READY_PORT, READY_PIN, ready ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

void spi_link_init(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_AFIO_CLK_ENABLE();
    __HAL_RCC_SPI1_CLK_ENABLE();
    __HAL_RCC_DMA1_CLK_ENABLE();

    /* SPI1 remap frees PA5/PA6/PA7 for the camera. Keep SWD, disable JTAG. */
    __HAL_AFIO_REMAP_SPI1_ENABLE();
    __HAL_AFIO_REMAP_SWJ_NOJTAG();

    GPIO_InitTypeDef output = {
        .Pin = GPIO_PIN_4,
        .Mode = GPIO_MODE_AF_PP,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_HIGH
    };
    HAL_GPIO_Init(GPIOB, &output);

    GPIO_InitTypeDef input = {
        .Pin = GPIO_PIN_3 | GPIO_PIN_5,
        .Mode = GPIO_MODE_INPUT,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_HIGH
    };
    HAL_GPIO_Init(GPIOB, &input);

    input.Pin = CS_PIN;
    HAL_GPIO_Init(CS_PORT, &input);

    output.Pin = READY_PIN;
    output.Mode = GPIO_MODE_OUTPUT_PP;
    output.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(READY_PORT, &output);
    spi_link_set_ready(false);
}

bool spi_link_wait_exchange(const uint8_t tx[MP_SPI_TRANSACTION_SIZE],
                            uint8_t rx[MP_SPI_TRANSACTION_SIZE],
                            uint32_t timeout_ms)
{
    // GPIO15 is low during ESP8266 boot. Only accept a new falling edge.
    uint32_t start = HAL_GetTick();
    while (HAL_GPIO_ReadPin(CS_PORT, CS_PIN) == GPIO_PIN_RESET) {
        if (HAL_GetTick() - start >= MP_SPI_TIMEOUT_MS) {
            return false;
        }
    }
    spi_link_set_ready(true);
    start = HAL_GetTick();
    while (HAL_GPIO_ReadPin(CS_PORT, CS_PIN) == GPIO_PIN_SET) {
        if (timeout_ms && HAL_GetTick() - start >= timeout_ms) {
            spi_link_set_ready(false);
            return false;
        }
    }

    // SPI1 RX/TX are DMA1 channels 2/3. Camera DMA uses channel 6.
    SPI1->CR1 = 0;
    SPI1->CR2 = 0;
    (void)SPI1->DR;
    (void)SPI1->SR;
    DMA1->IFCR = DMA_IFCR_CGIF2 | DMA_IFCR_CGIF3;
    DMA1_Channel2->CPAR = (uint32_t)&SPI1->DR;
    DMA1_Channel2->CMAR = (uint32_t)rx;
    DMA1_Channel2->CNDTR = MP_SPI_TRANSACTION_SIZE;
    DMA1_Channel2->CCR = DMA_CCR_MINC | DMA_CCR_PL_1 | DMA_CCR_EN;
    DMA1_Channel3->CPAR = (uint32_t)&SPI1->DR;
    DMA1_Channel3->CMAR = (uint32_t)tx;
    DMA1_Channel3->CNDTR = MP_SPI_TRANSACTION_SIZE;
    DMA1_Channel3->CCR = DMA_CCR_MINC | DMA_CCR_DIR | DMA_CCR_EN;
    SPI1->CR2 = SPI_CR2_RXDMAEN | SPI_CR2_TXDMAEN;
    SPI1->CR1 = SPI_CR1_SPE;
    start = HAL_GetTick();
    while (DMA1_Channel3->CNDTR == MP_SPI_TRANSACTION_SIZE &&
           HAL_GPIO_ReadPin(CS_PORT, CS_PIN) == GPIO_PIN_RESET &&
           HAL_GetTick() - start < 1u) {}
    const bool started = DMA1_Channel3->CNDTR < MP_SPI_TRANSACTION_SIZE;
    if (started) {
        spi_link_set_ready(false);
        while (HAL_GPIO_ReadPin(CS_PORT, CS_PIN) == GPIO_PIN_RESET &&
               HAL_GetTick() - start < 100u) {}
    }

    SPI1->CR2 = 0;
    const bool complete = started && HAL_GPIO_ReadPin(CS_PORT, CS_PIN) == GPIO_PIN_SET &&
                          !DMA1_Channel2->CNDTR && !DMA1_Channel3->CNDTR &&
                          !(DMA1->ISR & (DMA_ISR_TEIF2 | DMA_ISR_TEIF3)) &&
                          !(SPI1->SR & (SPI_SR_RXNE | SPI_SR_OVR));
    SPI1->CR1 = 0;
    DMA1_Channel2->CCR = 0;
    DMA1_Channel3->CCR = 0;
    // A short transaction can leave one byte queued in DR. Reset the peripheral.
    __HAL_RCC_SPI1_FORCE_RESET();
    __HAL_RCC_SPI1_RELEASE_RESET();
    spi_link_set_ready(false);
    return complete;
}
