#ifndef DYNO_H
#define DYNO_H
#include "main.h"
#include <stdbool.h>

extern I2C_HandleTypeDef hi2c1;
extern SPI_HandleTypeDef hspi1;
extern UART_HandleTypeDef huart1;
extern TIM_HandleTypeDef htim1;

void Dyno_BoardInit(void);
void Dyno_Run(void);
enum { DYNO_PRINT_SIZE = 256 };
void Dyno_USBWrite(const char *data, unsigned length);
int Dyno_USBGetChar(void);
void Dyno_USBFlush(void);
uint32_t Dyno_PulseUs(void);
void Dyno_SerialInit(void);
int Dyno_GetChar(void);
void Dyno_Print(const char *format, ...) __attribute__((format(printf,1,2)));
void Dyno_Flush(void);

typedef struct {
    float voltage, current, power;
} ElectricalSample;
bool INA228_Init(float shunt_ohm, float max_current);
void INA228_Read(ElectricalSample *sample);
bool AD7190_Init(void);
bool AD7190_SelectChannel(void);
bool AD7190_Calibrate(unsigned mode);
bool AD7190_Average(unsigned count, uint32_t *raw);
float AD7190_Millivolts(uint32_t raw);
void AD7190_Reset(void);
#endif

