#include "dyno.h"

enum { STATUS=0, MODE=1, CONFIG=2, DATA=3, ID=4, FILTER=54 };
static void select_adc(bool active)
{
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_4, active ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

void AD7190_Reset(void)
{
    uint8_t reset[] = {255,255,255,255,255};
    select_adc(true);
    HAL_SPI_Transmit(&hspi1, reset, sizeof reset, 2000);
    select_adc(false);
    HAL_Delay(1000);
}

static bool read_reg(unsigned reg, unsigned length, uint32_t *value)
{
    uint8_t cmd = 0x40 | (reg << 3);
    uint8_t bytes[3] = {0};
    select_adc(true);
    bool ok = HAL_SPI_Transmit(&hspi1, &cmd, 1, 2000) == HAL_OK &&
              HAL_SPI_Receive(&hspi1, bytes, length, 2000) == HAL_OK;
    select_adc(false);
    if (!ok) return false;
    uint32_t result=0;
    for (unsigned i=0; i<length; ++i) result=(result<<8)|bytes[i];
    *value=result;
    return true;
}

static bool write_reg(unsigned reg, uint32_t value)
{
    uint8_t bytes[] = {reg << 3, value >> 16, value >> 8, value};
    select_adc(true);
    bool ok = HAL_SPI_Transmit(&hspi1, bytes, sizeof bytes, 2000) == HAL_OK;
    select_adc(false);
    return ok;
}

static bool update_reg(unsigned reg, uint32_t mask, uint32_t bits)
{
    uint32_t value;
    return read_reg(reg, 3, &value) && write_reg(reg, (value & ~mask) | bits);
}

static bool ready(void)
{
    uint32_t start=HAL_GetTick(), status;
    do {
        if (!read_reg(STATUS, 1, &status)) return false;
        if (!(status & 0x80)) return true;
    } while (HAL_GetTick()-start < 2000);
    return false;
}

bool AD7190_Init(void)
{
    /* 初始化常量来自 Flash 的 .data 初值：ID=4，双极性，增益 128，
       滤波系数 54，内部时钟选择 2，输入缓冲使能。 */
    select_adc(false);
    AD7190_Reset();
    uint32_t id;
    return read_reg(ID, 1, &id) && (id & 15) == 4 &&
           update_reg(CONFIG, 15, 7) && update_reg(MODE, 1023, FILTER) &&
           update_reg(CONFIG, 16, 16) && update_reg(MODE, 3u<<18, 2u<<18);
}

bool AD7190_SelectChannel(void) { return update_reg(CONFIG, 0x3ff00, 0x100); }

bool AD7190_Calibrate(unsigned mode)
{
    return AD7190_SelectChannel() && update_reg(MODE, 7u<<21, mode<<21) && ready();
}

bool AD7190_Average(unsigned count, uint32_t *raw)
{
    /* 上电和去皮平均八点；每帧遥测只读一个转换结果。 */
    if (!count || !write_reg(MODE, (2u<<18) | FILTER)) return false;
    uint32_t total=0;
    for (unsigned i=0; i<count; ++i) {
        uint32_t sample;
        if (!ready() || !read_reg(DATA, 3, &sample)) return false;
        total += sample;
    }
    *raw = total / count;
    return true;
}

float AD7190_Millivolts(uint32_t raw)
{
    return ((float)raw / 8388608.0f - 1.0f) * (2.5f / 128.0f) * 1000.0f;
}

