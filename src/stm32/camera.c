#include "camera.h"

#ifndef MP_TEST_PATTERN

#include "dvp_frame.h"

// The Espressif register tables are kept verbatim. Only the memory attribute
// is empty on STM32. See vendor/README.md for their source and license.
#include "vendor/ov2640_settings.h"

#define SCCB_ADDR (0x30u << 1)
#define SCCB_TIMEOUT_MS 25u
#define DMA_HALF_SAMPLES 512u
#define XCLK_HZ 12000000u
#define RESET_PIN GPIO_PIN_5
#define PWDN_PIN GPIO_PIN_7

_Static_assert(MP_OV_DVP_DIV > 0 && MP_OV_DVP_DIV <= 63, "Use a manual DVP divider from 1 to 63");
_Static_assert(MP_IMAGE_WIDTH > 0 && MP_IMAGE_WIDTH <= 800 &&
               MP_IMAGE_HEIGHT > 0 && MP_IMAGE_HEIGHT <= 600 &&
               MP_IMAGE_WIDTH % 4 == 0 && MP_IMAGE_HEIGHT % 4 == 0, "Invalid output window");
_Static_assert(MP_JPEG_QS <= 63u, "JPEG QS must be between 0 and 63");

static I2C_HandleTypeDef sccb;
static volatile uint32_t samples[2u * DMA_HALF_SAMPLES];
static uint8_t jpeg[MP_MAX_JPEG_BYTES];

static void pin(GPIO_TypeDef *port, uint32_t mask, uint32_t mode)
{
    GPIO_InitTypeDef gpio = {
        .Pin = mask, .Mode = mode, .Pull = GPIO_NOPULL, .Speed = GPIO_SPEED_FREQ_HIGH
    };
    HAL_GPIO_Init(port, &gpio);
}

static void camera_io_init(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_AFIO_CLK_ENABLE();
    __HAL_RCC_TIM3_CLK_ENABLE();
    __HAL_RCC_DMA1_CLK_ENABLE();

    pin(GPIOC, 0x03FFu, GPIO_MODE_INPUT);    // PC0-7 data, PC8 HREF, PC9 VSYNC
    pin(GPIOA, GPIO_PIN_6, GPIO_MODE_INPUT); // TIM3_CH1: PCLK
    GPIOA->BSRR = (uint32_t)(RESET_PIN | PWDN_PIN) << 16;
    pin(GPIOA, RESET_PIN | PWDN_PIN, GPIO_MODE_OUTPUT_PP);
    pin(GPIOB, GPIO_PIN_6 | GPIO_PIN_7, GPIO_MODE_AF_OD);
    __HAL_RCC_I2C1_CLK_ENABLE();

#if !MP_OV_EXTERNAL_XCLK
    __HAL_RCC_TIM1_CLK_ENABLE();
    pin(GPIOA, GPIO_PIN_8, GPIO_MODE_AF_PP);
    TIM1->PSC = 0;
    TIM1->ARR = SystemCoreClock / XCLK_HZ - 1u;
    TIM1->CCR1 = (TIM1->ARR + 1u) / 2u;
    TIM1->CCMR1 = TIM_CCMR1_OC1M_1 | TIM_CCMR1_OC1M_2;
    TIM1->CCER = TIM_CCER_CC1E;
    TIM1->BDTR = TIM_BDTR_MOE;
    TIM1->EGR = TIM_EGR_UG;
    TIM1->CR1 = TIM_CR1_CEN;
#endif

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static bool set_register(uint8_t reg, uint8_t value)
{
    uint8_t packet[] = {reg, value};
    return HAL_I2C_Master_Transmit(&sccb, SCCB_ADDR, packet, sizeof(packet),
                                   SCCB_TIMEOUT_MS) == HAL_OK;
}

static bool get_register(uint8_t reg, uint8_t *value)
{
    // SCCB register reads use a write and a separate read, with a STOP between.
    return HAL_I2C_Master_Transmit(&sccb, SCCB_ADDR, &reg, 1, SCCB_TIMEOUT_MS) == HAL_OK &&
           HAL_I2C_Master_Receive(&sccb, SCCB_ADDR, value, 1, SCCB_TIMEOUT_MS) == HAL_OK;
}

static bool write_table(const uint8_t rows[][2], uint32_t *failed)
{
    for (size_t i = 0; rows[i][0] || rows[i][1]; ++i) {
        if (!set_register(rows[i][0], rows[i][1])) {
            *failed = ((uint32_t)rows[i][0] << 8) | rows[i][1];
            return false;
        }
    }
    return true;
}

CameraResult camera_setup(void)
{
    static bool io_initialized;
    if (!io_initialized) {
        camera_io_init();
        HAL_Delay(30);
        io_initialized = true;
    }

    HAL_GPIO_WritePin(GPIOA, RESET_PIN | PWDN_PIN, GPIO_PIN_RESET);
    HAL_Delay(3);
    HAL_GPIO_WritePin(GPIOA, RESET_PIN, GPIO_PIN_SET);
    HAL_Delay(20);

    __HAL_RCC_I2C1_FORCE_RESET();
    __HAL_RCC_I2C1_RELEASE_RESET();
    sccb = (I2C_HandleTypeDef){0};
    sccb.Instance = I2C1;
    sccb.Init.ClockSpeed = 100000;
    sccb.Init.DutyCycle = I2C_DUTYCYCLE_2;
    sccb.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
    if (HAL_I2C_Init(&sccb) != HAL_OK) {
        return (CameraResult){.status = MP_ERR_SCCB, .detail = 1, .aux = sccb.ErrorCode};
    }

    uint8_t pid = 0;
    uint8_t ver = 0;
    if (!set_register(BANK_SEL, BANK_SENSOR) ||
        !get_register(0x0A, &pid) || !get_register(0x0B, &ver)) {
        return (CameraResult){.status = MP_ERR_SCCB, .detail = 2, .aux = sccb.ErrorCode};
    }
    if (pid != 0x26 || (ver != 0x41 && ver != 0x42)) {
        return (CameraResult){.status = MP_ERR_SENSOR_ID, .detail = pid, .aux = ver};
    }
    if (!set_register(COM7, COM7_SRST)) {
        return (CameraResult){.status = MP_ERR_SCCB, .detail = 3, .aux = sccb.ErrorCode};
    }
    HAL_Delay(20);

    // Scale the SVGA sensor window to the configured JPEG output size.
    // The capture profile selects the blanking level of the DSP's VSYNC output.
    static const uint8_t bypass[][2] = {
        {BANK_SEL, BANK_DSP}, {R_BYPASS, R_BYPASS_DSP_BYPAS}, {0, 0}
    };
    static const uint8_t output[][2] = {
        {BANK_SEL, BANK_DSP},
        {ZMOW, MP_IMAGE_WIDTH / 4u}, {ZMOH, MP_IMAGE_HEIGHT / 4u}, {ZMHH, 0},
        {BANK_SEL, BANK_SENSOR}, {CLKRC, 0x00}, {COM10, 0x00},
        {BANK_SEL, BANK_DSP}, {R_DVP_SP, MP_OV_DVP_DIV},
        {R_BYPASS, R_BYPASS_DSP_EN}, {0, 0}
    };
    static const uint8_t quality[][2] = {
        {BANK_SEL, BANK_DSP}, {QS, MP_JPEG_QS}, {0, 0}
    };
    const uint8_t (*const setup[])[2] = {
        ov2640_settings_cif, bypass, ov2640_settings_to_svga, output,
        ov2640_settings_jpeg3, quality
    };
    for (uint32_t stage = 0; stage < sizeof(setup) / sizeof(setup[0]); ++stage) {
        uint32_t reg_value = 0;
        if (!write_table(setup[stage], &reg_value)) {
            return (CameraResult){.status = MP_ERR_SENSOR_CONFIG,
                                  .detail = ((stage + 1u) << 16) | reg_value,
                                  .aux = sccb.ErrorCode};
        }
    }
    HAL_Delay(90);
    return (CameraResult){.status = MP_OK};
}

static void sample_start(void)
{
    TIM3->CR1 = 0;
    TIM3->DIER = 0;
    TIM3->CCER = 0;
    TIM3->SR = 0;
    TIM3->CCMR1 = TIM_CCMR1_CC1S_0;  // TI1 passed through to TI1FP1
#if MP_PCLK_FALLING_EDGE
    TIM3->CCER = TIM_CCER_CC1P;
#endif
    // Slave reset mode raises a trigger DMA request per TI1FP1 edge.
    // This keeps input capture disabled and never needs to read CCR1.
    TIM3->SMCR = TIM_SMCR_TS_2 | TIM_SMCR_TS_0 | TIM_SMCR_SMS_2;

    DMA1_Channel6->CCR = 0;
    DMA1->IFCR = DMA_IFCR_CGIF6;
    DMA1_Channel6->CPAR = (uint32_t)&GPIOC->IDR;
    DMA1_Channel6->CMAR = (uint32_t)samples;
    DMA1_Channel6->CNDTR = 2u * DMA_HALF_SAMPLES;
    // The STM32F1 GPIO IDR requires a 32-bit peripheral access.
    DMA1_Channel6->CCR = DMA_CCR_PL | DMA_CCR_MSIZE_1 | DMA_CCR_PSIZE_1 |
                         DMA_CCR_MINC | DMA_CCR_CIRC | DMA_CCR_EN;
    TIM3->DIER = TIM_DIER_TDE;
    TIM3->CR1 = TIM_CR1_CEN;
}

static void sample_stop(void)
{
    TIM3->DIER = 0;
    TIM3->CR1 = 0;
    DMA1_Channel6->CCR = 0;
    DMA1->IFCR = DMA_IFCR_CGIF6;
}

CameraResult camera_capture(void)
{
    DvpFrame frame = {0};
    uint32_t blocks = 0;
    const uint32_t start = HAL_GetTick();
    const uint32_t start_cycles = DWT->CYCCNT;
    CameraResult result = {.status = MP_ERR_CAPTURE_TIMEOUT};

    const uint32_t channel_flags = DMA_ISR_GIF6 | DMA_ISR_TCIF6 | DMA_ISR_HTIF6 | DMA_ISR_TEIF6;
    sample_start();
    while (HAL_GetTick() - start < MP_CAMERA_TIMEOUT_MS) {
        const uint32_t wanted = (blocks & 1u) ? DMA_ISR_TCIF6 : DMA_ISR_HTIF6;
        const uint32_t other = (blocks & 1u) ? DMA_ISR_HTIF6 : DMA_ISR_TCIF6;
        uint32_t flags = DMA1->ISR;
        if (flags & (DMA_ISR_TEIF6 | other)) {
            result.status = MP_ERR_DMA;
            result.detail = flags & channel_flags;
            result.aux = blocks;
            break;
        }
        if (!(flags & wanted)) {
            continue;
        }
        DMA1->IFCR = (blocks & 1u) ? DMA_IFCR_CTCIF6 : DMA_IFCR_CHTIF6;
        __DMB();
        dvp_consume(&frame, jpeg, samples + (blocks & 1u) * DMA_HALF_SAMPLES,
                    DMA_HALF_SAMPLES);
        flags = DMA1->ISR;
        ++blocks;
        if (flags & (DMA_ISR_TEIF6 | other)) {
            result.status = MP_ERR_DMA;
            result.detail = flags & channel_flags;
            result.aux = blocks;
            break;
        }
        if (frame.phase == DVP_COMPLETE) {
            result.status = MP_OK;
            break;
        }
        if (frame.phase == DVP_TOO_LONG) {
            result.status = MP_ERR_FRAME_TOO_LARGE;
            result.detail = frame.count;
            break;
        }
    }
    const uint32_t elapsed_cycles = DWT->CYCCNT - start_cycles;
    const uint32_t elapsed_ms = HAL_GetTick() - start;
    const uint32_t remaining = DMA1_Channel6->CNDTR;
    sample_stop();

    if (result.status == MP_ERR_CAPTURE_TIMEOUT) {
        // A changing CNDTR with zero complete blocks means PCLK is very slow.
        result.detail = (uint32_t)frame.phase;
        result.aux = blocks * DMA_HALF_SAMPLES;
        if (blocks == 0) {
            result.aux = 2u * DMA_HALF_SAMPLES - remaining;
        }
    }
    if (result.status != MP_OK) {
        return result;
    }

    size_t offset = 0;
    size_t length = 0;
    if (!dvp_jpeg_bounds(jpeg, frame.count, &offset, &length)) {
        uint32_t leading = frame.count >= 2u ? ((uint32_t)jpeg[0] << 8) | jpeg[1] : 0;
        return (CameraResult){.status = frame.count ? MP_ERR_JPEG_MARKERS : MP_ERR_NO_HREF,
                              .detail = frame.count, .aux = leading};
    }

    const uint32_t pclk = elapsed_cycles ?
        (uint32_t)((uint64_t)blocks * DMA_HALF_SAMPLES * SystemCoreClock / elapsed_cycles) : 0;
    const uint32_t vsync_ms = pclk ? (uint32_t)(((uint64_t)frame.frame_clocks * 1000u +
                                                 pclk / 2u) / pclk) : 0;
    return (CameraResult){.jpeg = jpeg + offset, .status = MP_OK, .length = length,
                          .detail = mp_frame_timing(elapsed_ms, vsync_ms), .aux = pclk};
}

#endif

