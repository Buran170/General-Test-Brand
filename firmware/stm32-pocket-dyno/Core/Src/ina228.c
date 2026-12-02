#include "dyno.h"

/* HAL 使用左移一位的 I²C 地址。器件回传的数据按高字节在前排列。 */
enum { ADDRESS = 0x40u << 1, CONFIG=0, ADC_CONFIG=1, SHUNT_CAL=2,
       VBUS=5, CURRENT=7, POWER=8, DEVICE_ID=0x3f };
static float current_lsb;

static bool read_reg(unsigned reg, unsigned length, unsigned timeout, uint32_t *value)
{
    uint8_t bytes[3];
    if (HAL_I2C_Mem_Read(&hi2c1, ADDRESS, reg, I2C_MEMADD_SIZE_8BIT,
                         bytes, length, timeout) != HAL_OK) return false;
    uint32_t result = 0;
    for (unsigned i=0; i<length; ++i) result = (result << 8) | bytes[i];
    *value = result;
    return true;
}

static bool write_reg(unsigned reg, uint16_t value)
{
    uint8_t bytes[] = {(uint8_t)(value >> 8), (uint8_t)value};
    return HAL_I2C_Mem_Write(&hi2c1, ADDRESS, reg, I2C_MEMADD_SIZE_8BIT,
                             bytes, sizeof bytes, 100) == HAL_OK;
}

bool INA228_Init(float shunt_ohm, float max_current)
{
    uint32_t id;
    if (!read_reg(DEVICE_ID, 2, 100, &id) || (id & 0xfff0) != 0x2280) return false;
    if (!write_reg(CONFIG, 0x8000)) return false;
    HAL_Delay(5);
    /* 分流满量程小于 40.96 mV 时使用窄量程，相应标定值需乘四。 */
    bool narrow = max_current * shunt_ohm * 1000.0f < 40.96f;
    current_lsb = max_current / 524288.0f;
    float cal = current_lsb * 13107200000.0f * shunt_ohm;
    if (narrow) cal *= 4.0f;
    return write_reg(CONFIG, narrow ? 0x10 : 0) &&
           write_reg(SHUNT_CAL, (uint16_t)(uint32_t)cal) && write_reg(ADC_CONFIG, 0xfb68);
}

void INA228_Read(ElectricalSample *sample)
{
    uint32_t raw;
    /* 各寄存器独立更新。总线超时的通道保留上次有效测量值。 */
    if (read_reg(VBUS, 3, 50, &raw)) sample->voltage = (raw >> 4) * 0.0001953125f;
    if (read_reg(CURRENT, 3, 50, &raw)) {
        int32_t counts = (int32_t)(raw >> 4);
        if (counts & 0x80000) counts -= 0x100000;
        sample->current = counts * current_lsb;
    }
    if (read_reg(POWER, 3, 50, &raw)) sample->power = raw * 3.2f * current_lsb;
}

