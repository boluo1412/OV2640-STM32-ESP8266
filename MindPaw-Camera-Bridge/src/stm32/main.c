#include "camera.h"

#include <stdio.h>

#ifdef MP_TEST_PATTERN
#include "test_pattern_jpeg.h"
#endif

static UART_HandleTypeDef bridge;
static UART_HandleTypeDef console;

typedef struct {
    uint32_t stage;
    uint32_t flags;
} UartFailure;

void SysTick_Handler(void)
{
    HAL_IncTick();
}

static uint32_t clock_init(void)
{
    RCC_OscInitTypeDef oscillator = {
        .OscillatorType = RCC_OSCILLATORTYPE_HSE,
        .HSEState = RCC_HSE_ON,
        .HSEPredivValue = RCC_HSE_PREDIV_DIV1,
        .PLL = {
            .PLLState = RCC_PLL_ON,
            .PLLSource = RCC_PLLSOURCE_HSE,
            .PLLMUL = RCC_PLL_MUL9
        }
    };
    if (HAL_RCC_OscConfig(&oscillator) != HAL_OK) {
        return 1;
    }
    RCC_ClkInitTypeDef clocks = {
        .ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                     RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2,
        .SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK,
        .AHBCLKDivider = RCC_SYSCLK_DIV1,
        .APB1CLKDivider = RCC_HCLK_DIV2,
        .APB2CLKDivider = RCC_HCLK_DIV1
    };
    return HAL_RCC_ClockConfig(&clocks, FLASH_LATENCY_2) == HAL_OK ? 0 : 2;
}

static HAL_StatusTypeDef uart_init(UART_HandleTypeDef *uart, USART_TypeDef *instance,
                                   uint32_t baud, uint32_t mode)
{
    uart->Instance = instance;
    uart->Init.BaudRate = baud;
    uart->Init.WordLength = UART_WORDLENGTH_8B;
    uart->Init.StopBits = UART_STOPBITS_1;
    uart->Init.Parity = UART_PARITY_NONE;
    uart->Init.Mode = mode;
    uart->Init.HwFlowCtl = UART_HWCONTROL_NONE;
    uart->Init.OverSampling = UART_OVERSAMPLING_16;
    return HAL_UART_Init(uart);
}

static void uart_pins(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();
    __HAL_RCC_USART3_CLK_ENABLE();

    GPIO_InitTypeDef output = {
        .Pin = GPIO_PIN_9,
        .Mode = GPIO_MODE_AF_PP,
        .Speed = GPIO_SPEED_FREQ_HIGH
    };
    HAL_GPIO_Init(GPIOA, &output);       // USART1 TX: onboard CH340
    output.Pin = GPIO_PIN_10;
    HAL_GPIO_Init(GPIOB, &output);       // USART3 TX

    GPIO_InitTypeDef input = {.Pin = GPIO_PIN_11, .Mode = GPIO_MODE_INPUT};
    HAL_GPIO_Init(GPIOB, &input);        // USART3 RX
}

static void log_event(const char *label, uint32_t detail, uint32_t aux)
{
    if (console.gState != HAL_UART_STATE_READY) {
        return;
    }
    char line[112];
    int length = snprintf(line, sizeof(line), "[STM32] %s detail=0x%08lX aux=0x%08lX\r\n",
                          label, (unsigned long)detail, (unsigned long)aux);
    if (length > 0 && (size_t)length < sizeof(line)) {
        HAL_UART_Transmit(&console, (const uint8_t *)line, (uint16_t)length, 25);
    }
}

static const char *camera_error_name(MpStatus status)
{
    switch (status) {
    case MP_ERR_BOARD: return "CLOCK_SETUP_FAILED";
    case MP_ERR_SCCB: return "OV2640_SCCB_FAILED";
    case MP_ERR_SENSOR_ID: return "OV2640_ID_MISMATCH";
    case MP_ERR_SENSOR_CONFIG: return "OV2640_REGISTER_WRITE_FAILED";
    case MP_ERR_CAPTURE_TIMEOUT: return "PCLK_OR_VSYNC_TIMEOUT";
    case MP_ERR_NO_HREF: return "NO_HREF_BYTES";
    case MP_ERR_DMA: return "DMA_ERROR_OR_OVERRUN";
    case MP_ERR_FRAME_TOO_LARGE: return "FRAME_TOO_LARGE";
    case MP_ERR_JPEG_MARKERS: return "JPEG_SOI_EOI_MISSING";
    case MP_ERR_CAPTURE_RATE: return "CAPTURE_PERIOD_GUARD";
    case MP_ERR_PREVIOUS_TX: return "PREVIOUS_UART_TX_FAILED";
    default: return "UNKNOWN_CAMERA_ERROR";
    }
}

static void send_reply(uint32_t seq, const CameraResult *result, UartFailure *failure)
{
    const MpHeader header = {
        .type = result->status == MP_OK ? MP_JPEG_FRAME : MP_ERROR_REPLY,
        .status = (uint16_t)result->status,
        .seq = seq,
        .length = result->length,
        .detail = result->detail,
        .aux = result->aux,
        .payload_crc = mp_crc32(result->jpeg, result->length)
    };
    uint8_t bytes[MP_HEADER_SIZE];
    mp_encode(bytes, &header);
    HAL_StatusTypeDef status = HAL_UART_Transmit(&bridge, bytes, sizeof(bytes), 30);
    uint32_t stage = 1;
    if (status == HAL_OK && result->length) {
        stage = 2;
        status = HAL_UART_Transmit(&bridge, result->jpeg, (uint16_t)result->length,
                                  mp_wire_ms(result->length) + 70u);
    }
    if (status != HAL_OK) {
        failure->stage = stage;
        failure->flags = ((uint32_t)status << 16) | bridge.ErrorCode;
        log_event("UART_TX_FAILED", failure->stage, failure->flags);
    }

}

static bool request_is_valid(const MpHeader *header)
{
    return header->type == MP_CAPTURE_REQUEST && header->seq && !header->status &&
           !header->length && !header->detail && !header->aux && !header->payload_crc;
}

int main(void)
{
    HAL_Init();
    const uint32_t clock_error = clock_init();
    uart_pins();
    uart_init(&console, USART1, 115200, UART_MODE_TX);
    if (uart_init(&bridge, USART3, MP_UART_BAUD, UART_MODE_TX_RX) != HAL_OK) {
        log_event("USART3_INIT_FAILED", MP_UART_BAUD, bridge.ErrorCode);
        while (true) {
            HAL_Delay(1000);
        }
    }

#ifdef MP_TEST_PATTERN
    log_event("UART_TEST_PATTERN_READY", SystemCoreClock, MP_UART_BAUD);
#else
    log_event("CAMERA_BRIDGE_READY", SystemCoreClock, MP_UART_BAUD);
#endif

    MpHeaderReader request = {0};
    UartFailure failure = {0};
    bool tried_capture = false;
#ifndef MP_TEST_PATTERN
    bool sensor_ready = false;
#endif
    uint32_t last_capture = 0;
    uint32_t last_byte = 0;
    for (;;) {
        if (request.used && HAL_GetTick() - last_byte >= MP_UART_INTERBYTE_MS) {
            request.used = 0;
        }
        uint8_t value;
        HAL_StatusTypeDef rx = HAL_UART_Receive(&bridge, &value, 1u, 20);
        if (rx == HAL_TIMEOUT) {
            continue;
        }
        if (rx != HAL_OK) {
            log_event("USART3_RX_FAILED", rx, bridge.ErrorCode);
            __HAL_UART_CLEAR_OREFLAG(&bridge);
            request.used = 0;
            continue;
        }
        last_byte = HAL_GetTick();
        MpHeader header;
        MpReadResult read = mp_feed_header(&request, value, &header);
        if (read == MP_READER_PENDING) {
            continue;
        }
        if (read != MP_READER_VALID || !request_is_valid(&header)) {
            log_event("INVALID_UART_REQUEST", read, request.used);
            continue;
        }

        const uint32_t age = HAL_GetTick() - last_capture;
        CameraResult result = {.status = MP_OK};
        if (clock_error) {
            result = (CameraResult){.status = MP_ERR_BOARD,
                                    .detail = clock_error, .aux = SystemCoreClock};
        } else if (failure.stage) {
            result = (CameraResult){.status = MP_ERR_PREVIOUS_TX,
                                    .detail = failure.stage, .aux = failure.flags};
            failure.stage = 0;
        } else if (tried_capture && age < MP_CAPTURE_PERIOD_MS) {
            result = (CameraResult){.status = MP_ERR_CAPTURE_RATE,
                                    .detail = MP_CAPTURE_PERIOD_MS - age};
        } else {
#ifndef MP_TEST_PATTERN
            if (!sensor_ready) {
                result = camera_setup();
                sensor_ready = result.status == MP_OK;
            }
#endif
            if (result.status == MP_OK) {
                last_capture = HAL_GetTick();
                tried_capture = true;
#ifdef MP_TEST_PATTERN
                result = (CameraResult){.jpeg = test_jpeg, .status = MP_OK,
                                        .length = sizeof(test_jpeg)};
#else
                result = camera_capture();
                if (result.status == MP_ERR_CAPTURE_TIMEOUT) {
                    sensor_ready = false;
                }
#endif
            }
        }

        send_reply(header.seq, &result, &failure);
        if (result.status != MP_OK) {
            log_event(camera_error_name(result.status), result.detail, result.aux);
        }
    }
}

