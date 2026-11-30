#include "camera.h"

#include <stdio.h>
#include <string.h>

#ifdef MP_TEST_PATTERN
#include "test_pattern_jpeg.h"
#endif

static UART_HandleTypeDef console;
static UART_HandleTypeDef bridge_uart;
static uint8_t response_wire[MP_PACKET_SIZE];
static MpUartReader reader;
static const uint8_t *frame_data;
static uint32_t frame_length;
static uint32_t frame_id;
static uint32_t last_capture;
static uint32_t last_error;
static bool sensor_ready;
static bool have_captured;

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

static void console_init(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();
    GPIO_InitTypeDef tx = {
        .Pin = GPIO_PIN_9,
        .Mode = GPIO_MODE_AF_PP,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_HIGH
    };
    HAL_GPIO_Init(GPIOA, &tx);

    console = (UART_HandleTypeDef){0};
    console.Instance = USART1;
    console.Init.BaudRate = 115200;
    console.Init.WordLength = UART_WORDLENGTH_8B;
    console.Init.StopBits = UART_STOPBITS_1;
    console.Init.Parity = UART_PARITY_NONE;
    console.Init.Mode = UART_MODE_TX;
    console.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    console.Init.OverSampling = UART_OVERSAMPLING_16;
    HAL_UART_Init(&console);
}

static HAL_StatusTypeDef bridge_uart_init(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_USART3_CLK_ENABLE();
    GPIO_InitTypeDef pin = {
        .Pin = GPIO_PIN_10,
        .Mode = GPIO_MODE_AF_PP,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_HIGH
    };
    HAL_GPIO_Init(GPIOB, &pin);
    pin.Pin = GPIO_PIN_11;
    pin.Mode = GPIO_MODE_INPUT;
    HAL_GPIO_Init(GPIOB, &pin);

    bridge_uart.Instance = USART3;
    bridge_uart.Init.BaudRate = MP_UART_BAUD;
    bridge_uart.Init.WordLength = UART_WORDLENGTH_8B;
    bridge_uart.Init.StopBits = UART_STOPBITS_1;
    bridge_uart.Init.Parity = UART_PARITY_NONE;
    bridge_uart.Init.Mode = UART_MODE_TX_RX;
    bridge_uart.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    bridge_uart.Init.OverSampling = UART_OVERSAMPLING_16;
    return HAL_UART_Init(&bridge_uart);
}

static void log_line(const char *label, uint32_t detail, uint32_t aux)
{
    char line[112];
    int length = snprintf(line, sizeof(line), "[STM32] %s detail=0x%08lX aux=0x%08lX\r\n",
                          label, (unsigned long)detail, (unsigned long)aux);
    if (length > 0 && (size_t)length < sizeof(line)) {
        HAL_UART_Transmit(&console, (uint8_t *)line, (uint16_t)length, 50);
    }
}

static void response_init(MpPacket *response, const MpPacket *request, MpStatus status)
{
    mp_packet_init(response, (uint8_t)(request->type | 0x80u), request->seq);
    response->frame_id = frame_id;
    response->status = (uint8_t)status;
}

static void response_error(MpPacket *response, const MpPacket *request, MpStatus status,
                           uint32_t detail)
{
    response_init(response, request, status);
    mp_put_u32(response->payload, detail);
    response->count = 4;
}

static MpStatus capture_frame(uint32_t *detail, uint32_t *aux)
{
    if (have_captured && HAL_GetTick() - last_capture < MP_CAPTURE_PERIOD_MS) {
        *detail = MP_CAPTURE_PERIOD_MS - (HAL_GetTick() - last_capture);
        return MP_ERR_CAPTURE_RATE;
    }

#ifdef MP_TEST_PATTERN
    frame_data = test_jpeg;
    frame_length = sizeof(test_jpeg);
    *detail = 0;
    *aux = 0;
    last_capture = HAL_GetTick();
    ++frame_id;
    have_captured = true;
    return MP_OK;
#else
    frame_data = NULL;
    frame_length = 0;
    if (!sensor_ready) {
        CameraResult setup = camera_setup();
        if (setup.status != MP_OK) {
            *detail = setup.detail;
            *aux = setup.aux;
            last_error = setup.status;
            return setup.status;
        }
        sensor_ready = true;
    }
    CameraResult result = camera_capture();
    last_capture = HAL_GetTick();
    *detail = result.detail;
    *aux = result.aux;
    if (result.status != MP_OK) {
        last_error = result.status;
        if (result.status == MP_ERR_CAPTURE_TIMEOUT || result.status == MP_ERR_SCCB) {
            sensor_ready = false;
        }
        return result.status;
    }
    frame_data = result.jpeg;
    frame_length = result.length;
    ++frame_id;
    have_captured = true;
    last_error = MP_OK;
    return MP_OK;
#endif
}

static void handle_request(const MpPacket *request, MpPacket *response)
{
    response_init(response, request, MP_OK);
    if (request->status != 0) {
        response_error(response, request, MP_ERR_BAD_ARGUMENT, request->status);
        return;
    }

    switch (request->type) {
    case MP_CMD_HELLO:
        response->payload[0] = MP_VERSION;
        response->payload[1] = 1;
        response->count = 2;
        break;

    case MP_CMD_CAPTURE_JPEG: {
        uint32_t detail = 0;
        uint32_t aux = 0;
        MpStatus status = capture_frame(&detail, &aux);
        response->status = (uint8_t)status;
        response->frame_id = frame_id;
        if (status != MP_OK) {
            log_line("CAMERA_ERROR", status, detail);
            log_line("CAMERA_ERROR_AUX", aux, 0);
        }
        mp_put_u32(response->payload, detail);
        mp_put_u32(response->payload + 4, aux);
        response->count = 8;
        break;
    }

    case MP_CMD_FRAME_INFO:
        if (!frame_data || !frame_length) {
            response_error(response, request, MP_ERR_NO_FRAME, last_error);
            break;
        }
        mp_put_u16(response->payload, MP_IMAGE_WIDTH);
        mp_put_u16(response->payload + 2, MP_IMAGE_HEIGHT);
        mp_put_u32(response->payload + 4, frame_length);
        response->payload[8] = 1;
        response->count = 9;
        break;

    case MP_CMD_READ_FRAME:
        if (!frame_data || !frame_length) {
            response_error(response, request, MP_ERR_NO_FRAME, last_error);
            break;
        }
        if (request->frame_id != frame_id || request->count == 0 ||
            request->count > MP_MAX_READ_BYTES ||
            request->offset >= frame_length ||
            (uint32_t)request->offset + request->count > frame_length) {
            response_error(response, request, MP_ERR_BAD_ARGUMENT, frame_length);
            break;
        }
        response->frame_id = frame_id;
        response->offset = request->offset;
        response->count = request->count;
        memcpy(response->payload, frame_data + request->offset, request->count);
        break;

    case MP_CMD_RELEASE_FRAME:
        if (request->frame_id != frame_id) {
            response_error(response, request, MP_ERR_BAD_ARGUMENT, frame_id);
            break;
        }
        frame_data = NULL;
        frame_length = 0;
        break;

    case MP_CMD_STATUS:
        response->payload[0] = sensor_ready ? 1 : 0;
        response->payload[1] = (uint8_t)last_error;
        mp_put_u32(response->payload + 2, frame_id);
        mp_put_u32(response->payload + 6, frame_length);
        response->count = 10;
        break;

    default:
        response_error(response, request, MP_ERR_BAD_PACKET, request->type);
        break;
    }
}

int main(void)
{
    HAL_Init();
    const uint32_t clock_error = clock_init();
    console_init();
    if (bridge_uart_init() != HAL_OK) {
        log_line("UART_BRIDGE_INIT_FAILED", clock_error, bridge_uart.ErrorCode);
        return 1;
    }
    log_line("UART_CAMERA_BRIDGE_READY", clock_error, MP_UART_BAUD);

    MpPacket request;
    MpPacket response;
    uint32_t rx_bytes = 0;
    uint32_t replied = 0;
    uint32_t last_trace_at = 0;
    for (;;) {
        uint8_t byte;
        if (HAL_UART_Receive(&bridge_uart, &byte, 1, MP_UART_RX_GAP_MS) != HAL_OK) {
            reader.used = 0;
            if (__HAL_UART_GET_FLAG(&bridge_uart, UART_FLAG_ORE)) {
                __HAL_UART_CLEAR_OREFLAG(&bridge_uart);
            }
            // Log only after USART3 has been idle, so the console cannot delay a reply.
            if (rx_bytes && HAL_GetTick() - last_trace_at >= 1000u) {
                log_line("UART_LINK_RX_BYTES_TX_REPLIES", rx_bytes, replied);
                rx_bytes = 0;
                replied = 0;
                last_trace_at = HAL_GetTick();
            }
            continue;
        }
        ++rx_bytes;
        if (mp_uart_feed(&reader, byte, &request) != MP_UART_VALID) {
            continue;
        }
        handle_request(&request, &response);
        mp_packet_encode(response_wire, &response);
        if (HAL_UART_Transmit(&bridge_uart, response_wire, sizeof(response_wire), 100) != HAL_OK) {
            log_line("UART_RESPONSE_TX_FAILED", response.seq, bridge_uart.ErrorCode);
        } else {
            ++replied;
        }
    }
}
