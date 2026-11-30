#include "camera.h"
#include "i2c_link.h"

#include <stdio.h>
#include <string.h>

#ifdef MP_TEST_PATTERN
#include "test_pattern_jpeg.h"
#endif

static UART_HandleTypeDef console;
static uint8_t response_wire[MP_PACKET_SIZE];
static uint8_t exchange_rx[MP_PACKET_SIZE];
static const uint8_t *frame_data;
static uint32_t frame_length;
static uint32_t frame_id;
static uint32_t last_capture_start;
static uint32_t last_error;
static bool sensor_ready;
static bool capture_attempted;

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
    const uint32_t now = HAL_GetTick();
    const uint32_t elapsed = now - last_capture_start;
    if (capture_attempted && elapsed < MP_CAPTURE_PERIOD_MS) {
        *detail = MP_CAPTURE_PERIOD_MS - elapsed;
        return MP_ERR_CAPTURE_RATE;
    }
    last_capture_start = now;
    capture_attempted = true;

#ifdef MP_TEST_PATTERN
    frame_data = test_jpeg;
    frame_length = sizeof(test_jpeg);
    *detail = 0;
    *aux = 0;
    ++frame_id;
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
#ifdef MP_TEST_PATTERN
        mp_put_u16(response->payload, MP_TEST_JPEG_WIDTH);
        mp_put_u16(response->payload + 2, MP_TEST_JPEG_HEIGHT);
#else
        mp_put_u16(response->payload, MP_IMAGE_WIDTH);
        mp_put_u16(response->payload + 2, MP_IMAGE_HEIGHT);
#endif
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
    if (!i2c_link_init()) {
        log_line("I2C_BRIDGE_INIT_FAILED", clock_error, SystemCoreClock);
        return 1;
    }
    log_line("I2C_CAMERA_BRIDGE_READY", clock_error, MP_I2C_HZ);

    MpPacket request;
    MpPacket response;
    const uint8_t *pending = NULL;
    for (;;) {
        const I2cLinkEvent event = i2c_link_wait(exchange_rx, pending,
                                               pending ? MP_I2C_RESPONSE_HOLD_MS : 0);
        if (event != I2C_LINK_REQUEST) {
            pending = NULL;
            continue;
        }
        if (!mp_packet_decode(&request, exchange_rx)) {
            log_line("I2C_BAD_PACKET", 0, 0);
            response_init(&response, &(MpPacket){.type = MP_CMD_STATUS, .seq = 0}, MP_ERR_BAD_PACKET);
        } else {
            handle_request(&request, &response);
        }
        mp_packet_encode(response_wire, &response);
        pending = response_wire;
    }
}
