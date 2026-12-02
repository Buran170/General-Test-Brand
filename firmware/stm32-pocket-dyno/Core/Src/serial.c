#include "dyno.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* 单生产者、单消费者。DMA 使用静态缓冲，传输完成前不会复用该段。 */
enum { UART_TX_TIMEOUT_MS = 250 };
static uint8_t tx[2048], rx[128], incoming;
static volatile uint16_t tx_head, tx_tail, active;
static volatile uint8_t rx_head, rx_tail;

static void start_tx(void)
{
    if (active || tx_head == tx_tail) return;
    active = tx_head > tx_tail ? tx_head - tx_tail : sizeof tx - tx_tail;
    if (HAL_UART_Transmit_DMA(&huart1, tx + tx_tail, active) != HAL_OK) active = 0;
}

void HAL_UART_TxCpltCallback(UART_HandleTypeDef *uart)
{
    if (uart != &huart1) return;
    tx_tail = (tx_tail + active) % sizeof tx;
    active = 0;
    start_tx();
}

static void send_bytes(const char *s, unsigned length)
{
    uint32_t start = HAL_GetTick();
    do {
        uint32_t mask = __get_PRIMASK();
        __disable_irq();
        unsigned free = (tx_tail + sizeof tx - tx_head - 1) % sizeof tx;
        if (length <= free) {
            unsigned first = sizeof tx - tx_head;
            if (first > length) first = length;
            memcpy(tx + tx_head, s, first);
            if (first < length) memcpy(tx, s + first, length - first);
            tx_head = (tx_head + length) % sizeof tx;
            start_tx();
            __set_PRIMASK(mask);
            return;
        }
        start_tx();
        __set_PRIMASK(mask);
    } while (HAL_GetTick() - start < UART_TX_TIMEOUT_MS);
    /* UART 堵塞时跳过本条 UART 消息，USB 和采集继续运行。 */
}

void Dyno_Print(const char *format, ...)
{
    char line[DYNO_PRINT_SIZE];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (n > 0) {
        unsigned length = (unsigned)n < sizeof line ? (unsigned)n : sizeof line-1;
        Dyno_USBWrite(line, length);
        send_bytes(line, length);
    }
}

void Dyno_Flush(void)
{
    uint32_t start = HAL_GetTick();
    while (tx_head != tx_tail && HAL_GetTick() - start < UART_TX_TIMEOUT_MS) {}
    Dyno_USBFlush();
}

void Dyno_SerialInit(void)
{
    if (HAL_UART_Receive_IT(&huart1, &incoming, 1) != HAL_OK) Error_Handler();
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *uart)
{
    if (uart != &huart1) return;
    unsigned next = (rx_head + 1u) % sizeof rx;
    if (next != rx_tail) {
        rx[rx_head] = incoming;
        rx_head = next;
    }
    HAL_UART_Receive_IT(uart, &incoming, 1);
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *uart)
{
    if (uart == &huart1 && uart->RxState == HAL_UART_STATE_READY)
        HAL_UART_Receive_IT(uart, &incoming, 1);
}

int Dyno_GetChar(void)
{
    /* 两个接口控制同一次采集，各自保持字节顺序。 */
    static bool prefer_usb;
    if (prefer_usb || rx_tail == rx_head) {
        int ch = Dyno_USBGetChar();
        if (ch >= 0) {
            prefer_usb = false;
            return ch;
        }
    }
    if (rx_tail == rx_head) return -1;
    int ch=rx[rx_tail];
    rx_tail=(rx_tail+1u)%sizeof rx;
    prefer_usb = true;
    return ch;
}

