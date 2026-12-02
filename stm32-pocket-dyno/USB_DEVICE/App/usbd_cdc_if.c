/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : usbd_cdc_if.c
  * @version        : v1.0_Cube
  * @brief          : Usb device for Virtual Com Port.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "usbd_cdc_if.h"

/* USER CODE BEGIN INCLUDE */
#include "dyno.h"
#include "usb_device.h"
/* USER CODE END INCLUDE */

/* Private typedef -----------------------------------------------------------*/
/* Private define ------------------------------------------------------------*/
/* Private macro -------------------------------------------------------------*/

/* USER CODE BEGIN PV */
/* Private variables ---------------------------------------------------------*/

/* USER CODE END PV */

/** @addtogroup STM32_USB_OTG_DEVICE_LIBRARY
  * @brief Usb device library.
  * @{
  */

/** @addtogroup USBD_CDC_IF
  * @{
  */

/** @defgroup USBD_CDC_IF_Private_TypesDefinitions USBD_CDC_IF_Private_TypesDefinitions
  * @brief Private types.
  * @{
  */

/* USER CODE BEGIN PRIVATE_TYPES */

/* USER CODE END PRIVATE_TYPES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Private_Defines USBD_CDC_IF_Private_Defines
  * @brief Private defines.
  * @{
  */

/* USER CODE BEGIN PRIVATE_DEFINES */
/* USER CODE END PRIVATE_DEFINES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Private_Macros USBD_CDC_IF_Private_Macros
  * @brief Private macros.
  * @{
  */

/* USER CODE BEGIN PRIVATE_MACRO */

/* USER CODE END PRIVATE_MACRO */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Private_Variables USBD_CDC_IF_Private_Variables
  * @brief Private variables.
  * @{
  */
/* Create buffer for reception and transmission           */
/* It's up to user to redefine and/or remove those define */
/** Received data over USB are stored in this buffer      */
uint8_t UserRxBufferFS[APP_RX_DATA_SIZE];

/** Data to send over USB CDC are stored in this buffer   */
uint8_t UserTxBufferFS[APP_TX_DATA_SIZE];

/* USER CODE BEGIN PRIVATE_VARIABLES */
static unsigned rx_pos, rx_length;

/* 每个槽保存一次 Dyno_Print 的完整输出，直到 CDC 的 IN 完成回调。
   上位机暂停读取时只丢弃放不下的新消息，不阻塞采集和 UART。 */
enum { TX_SLOTS = 16 };
static uint8_t tx[TX_SLOTS][DYNO_PRINT_SIZE] __attribute__((aligned(4)));
static uint16_t tx_length[TX_SLOTS];
static unsigned head, tail;
static bool transmitting;
static const uint8_t default_coding[7] = {0x00, 0xc2, 0x01, 0x00, 0, 0, 8};
static uint8_t line_coding[7];
/* USER CODE END PRIVATE_VARIABLES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Exported_Variables USBD_CDC_IF_Exported_Variables
  * @brief Public variables.
  * @{
  */

extern USBD_HandleTypeDef hUsbDeviceFS;

/* USER CODE BEGIN EXPORTED_VARIABLES */

/* USER CODE END EXPORTED_VARIABLES */

/**
  * @}
  */

/** @defgroup USBD_CDC_IF_Private_FunctionPrototypes USBD_CDC_IF_Private_FunctionPrototypes
  * @brief Private functions declaration.
  * @{
  */

static int8_t CDC_Init_FS(void);
static int8_t CDC_DeInit_FS(void);
static int8_t CDC_Control_FS(uint8_t cmd, uint8_t* pbuf, uint16_t length);
static int8_t CDC_Receive_FS(uint8_t* pbuf, uint32_t *Len);
static int8_t CDC_TransmitCplt_FS(uint8_t *pbuf, uint32_t *Len, uint8_t epnum);

/* USER CODE BEGIN PRIVATE_FUNCTIONS_DECLARATION */
static void reset_queues(void);
static void start_tx(void);
/* USER CODE END PRIVATE_FUNCTIONS_DECLARATION */

/**
  * @}
  */

USBD_CDC_ItfTypeDef USBD_Interface_fops_FS =
{
  CDC_Init_FS,
  CDC_DeInit_FS,
  CDC_Control_FS,
  CDC_Receive_FS,
  CDC_TransmitCplt_FS
};

/* Private functions ---------------------------------------------------------*/
/**
  * @brief  Initializes the CDC media low layer over the FS USB IP
  * @retval USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_Init_FS(void)
{
  /* USER CODE BEGIN 3 */
    reset_queues();
    memcpy(line_coding, default_coding, sizeof line_coding);
    USBD_CDC_SetTxBuffer(&hUsbDeviceFS,tx[0],0);
    USBD_CDC_SetRxBuffer(&hUsbDeviceFS,UserRxBufferFS);
    return USBD_OK;
  /* USER CODE END 3 */
}

/**
  * @brief  DeInitializes the CDC media low layer
  * @retval USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_DeInit_FS(void)
{
  /* USER CODE BEGIN 4 */
    reset_queues();
    return USBD_OK;
  /* USER CODE END 4 */
}

/**
  * @brief  Manage the CDC class requests
  * @param  cmd: Command code
  * @param  pbuf: Buffer containing command data (request parameters)
  * @param  length: Number of data to be sent (in bytes)
  * @retval Result of the operation: USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_Control_FS(uint8_t cmd, uint8_t* pbuf, uint16_t length)
{
  /* USER CODE BEGIN 5 */
    /* 虚拟串口保存主机请求的 7 字节线路参数，物理 USART1 独立运行。 */
    if (cmd == CDC_SET_LINE_CODING || cmd == CDC_GET_LINE_CODING) {
        if (length != sizeof line_coding) return USBD_FAIL;
        if (cmd == CDC_SET_LINE_CODING) memcpy(line_coding, pbuf, length);
        else memcpy(pbuf, line_coding, length);
    }
    return USBD_OK;
  /* USER CODE END 5 */
}

/**
  * @brief  Data received over USB OUT endpoint are sent over CDC interface
  *         through this function.
  *
  *         @note
  *         This function will issue a NAK packet on any OUT packet received on
  *         USB endpoint until exiting this function. If you exit this function
  *         before transfer is complete on CDC interface (ie. using DMA controller)
  *         it will result in receiving more data while previous ones are still
  *         not sent.
  *
  * @param  Buf: Buffer of data to be received
  * @param  Len: Number of data received (in bytes)
  * @retval Result of the operation: USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_Receive_FS(uint8_t* Buf, uint32_t *Len)
{
  /* USER CODE BEGIN 6 */
    if (Buf != UserRxBufferFS || *Len > CDC_DATA_FS_MAX_PACKET_SIZE) return USBD_FAIL;
    rx_pos = 0;
    rx_length = *Len;
    /* 主循环消费整个 OUT 包后再重装端点，忙时主机会重试下一包。 */
    return rx_length ? USBD_OK : USBD_CDC_ReceivePacket(&hUsbDeviceFS);
  /* USER CODE END 6 */
}

/**
  * @brief  CDC_Transmit_FS
  *         Data to send over USB IN endpoint are sent over CDC interface
  *         through this function.
  *         @note
  *
  *
  * @param  Buf: Buffer of data to be sent
  * @param  Len: Number of data to be sent (in bytes)
  * @retval USBD_OK if all operations are OK else USBD_FAIL or USBD_BUSY
  */
uint8_t CDC_Transmit_FS(uint8_t* Buf, uint16_t Len)
{
  uint8_t result = USBD_OK;
  /* USER CODE BEGIN 7 */
  USBD_CDC_HandleTypeDef *hcdc = (USBD_CDC_HandleTypeDef*)hUsbDeviceFS.pClassData;
  if (hcdc->TxState != 0){
    return USBD_BUSY;
  }
  USBD_CDC_SetTxBuffer(&hUsbDeviceFS, Buf, Len);
  result = USBD_CDC_TransmitPacket(&hUsbDeviceFS);
  /* USER CODE END 7 */
  return result;
}

/**
  * @brief  CDC_TransmitCplt_FS
  *         Data transmitted callback
  *
  *         @note
  *         This function is IN transfer complete callback used to inform user that
  *         the submitted Data is successfully sent over USB.
  *
  * @param  Buf: Buffer of data to be received
  * @param  Len: Number of data received (in bytes)
  * @retval Result of the operation: USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_TransmitCplt_FS(uint8_t *Buf, uint32_t *Len, uint8_t epnum)
{
  uint8_t result = USBD_OK;
  /* USER CODE BEGIN 13 */
    (void)Len;
    if ((epnum & 0x7f) == (CDC_IN_EP & 0x7f) && transmitting && Buf == tx[tail]) {
        tail = (tail + 1u) % TX_SLOTS;
        transmitting = false;
        start_tx();
    }
  /* USER CODE END 13 */
  return result;
}

/* USER CODE BEGIN PRIVATE_FUNCTIONS_IMPLEMENTATION */
/* 从 USB 中断或屏蔽中断的主循环调用。USB 复位时舍弃上一连接的队列。 */
static void reset_queues(void)
{
    head = tail = 0;
    rx_pos = rx_length = 0;
    transmitting = false;
}

static void start_tx(void)
{
    if (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED || transmitting || head == tail) return;
    if (USBD_CDC_SetTxBuffer(&hUsbDeviceFS, tx[tail], tx_length[tail]) == USBD_OK &&
        USBD_CDC_TransmitPacket(&hUsbDeviceFS) == USBD_OK) transmitting = true;
}

void Dyno_USBWrite(const char *data, unsigned length)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    unsigned next = (head + 1u) % TX_SLOTS;
    if (hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED && next != tail &&
        length > 0 && length <= sizeof tx[0]) {
        memcpy(tx[head], data, length);
        tx_length[head] = (uint16_t)length;
        head = next;
    }
    start_tx();
    __set_PRIMASK(mask);
}

int Dyno_USBGetChar(void)
{
    int ch = -1;
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if (hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED && rx_pos < rx_length) {
        ch = UserRxBufferFS[rx_pos++];
        if (rx_pos == rx_length) USBD_CDC_ReceivePacket(&hUsbDeviceFS);
    }
    /* 主机恢复轮询时也能重新启动待发数据。 */
    start_tx();
    __set_PRIMASK(mask);
    return ch;
}

void Dyno_USBFlush(void)
{
    uint32_t start = HAL_GetTick();
    bool pending;
    do {
        uint32_t mask = __get_PRIMASK();
        __disable_irq();
        start_tx();
        pending = hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED && head != tail;
        __set_PRIMASK(mask);
    } while (pending && HAL_GetTick() - start < 100u);
}
/* USER CODE END PRIVATE_FUNCTIONS_IMPLEMENTATION */

/**
  * @}
  */

/**
  * @}
  */
