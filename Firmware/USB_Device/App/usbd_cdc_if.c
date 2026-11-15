/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : usbd_cdc_if.c
  * @version        : v3.0_Cube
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
#include "stm32g4xx_hal.h"
#include <string.h>   /* memcpy (CDC_Transmit_Blocking static-buffer copy) */

/* CDC RX ring buffer for byte-by-byte consumption by CLI */
#define CDC_RX_RING_SIZE  1024
static volatile uint8_t  cdc_rx_ring[CDC_RX_RING_SIZE];
static volatile uint16_t cdc_rx_head = 0;  /* ISR writes here */
static volatile uint16_t cdc_rx_tail = 0;  /* main loop reads here */
static volatile uint8_t  cdc_rx_overflow = 0;  /* [FIX 2026-11-15] set by ISR when a byte was dropped */
static volatile uint8_t  cdc_tx_lock = 0;      /* [FIX 2026-11-15] UserTxBufferFS owner (main ctx) */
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

/* Host terminal attached (DTR asserted via SET_CONTROL_LINE_STATE).
 * Gates CDC_Transmit_Blocking: without a host reading the IN endpoint
 * every transmit spins for its full timeout, which stalls the main loop
 * (and with it the PD stack) for ~1 s per print — long enough to miss
 * PD transition deadlines and provoke a Hard Reset mid-selftest. */
static volatile uint8_t s_cdc_host_dtr = 0;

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
  /* Set Application Buffers */
  USBD_CDC_SetTxBuffer(&hUsbDeviceFS, UserTxBufferFS, 0);
  USBD_CDC_SetRxBuffer(&hUsbDeviceFS, UserRxBufferFS);
  return (USBD_OK);
  /* USER CODE END 3 */
}

/**
  * @brief  DeInitializes the CDC media low layer
  * @retval USBD_OK if all operations are OK else USBD_FAIL
  */
static int8_t CDC_DeInit_FS(void)
{
  /* USER CODE BEGIN 4 */
  s_cdc_host_dtr = 0;  /* host gone — stop emitting until a port reopens */
  return (USBD_OK);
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
  switch(cmd)
  {
    case CDC_SEND_ENCAPSULATED_COMMAND:

    break;

    case CDC_GET_ENCAPSULATED_RESPONSE:

    break;

    case CDC_SET_COMM_FEATURE:

    break;

    case CDC_GET_COMM_FEATURE:

    break;

    case CDC_CLEAR_COMM_FEATURE:

    break;

  /*******************************************************************************/
  /* Line Coding Structure                                                       */
  /*-----------------------------------------------------------------------------*/
  /* Offset | Field       | Size | Value  | Description                          */
  /* 0      | dwDTERate   |   4  | Number |Data terminal rate, in bits per second*/
  /* 4      | bCharFormat |   1  | Number | Stop bits                            */
  /*                                        0 - 1 Stop bit                       */
  /*                                        1 - 1.5 Stop bits                    */
  /*                                        2 - 2 Stop bits                      */
  /* 5      | bParityType |  1   | Number | Parity                               */
  /*                                        0 - None                             */
  /*                                        1 - Odd                              */
  /*                                        2 - Even                             */
  /*                                        3 - Mark                             */
  /*                                        4 - Space                            */
  /* 6      | bDataBits  |   1   | Number Data bits (5, 6, 7, 8 or 16).          */
  /*******************************************************************************/
    case CDC_SET_LINE_CODING:

    break;

    case CDC_GET_LINE_CODING:

    break;

    case CDC_SET_CONTROL_LINE_STATE:
      /* Zero-length class request: pbuf is the raw setup packet
       * (usbd_cdc.c passes (uint8_t*)req), so wValue LSB is pbuf[2].
       * Bit 0 = DTR — set when a terminal/dashboard opens the port. */
      s_cdc_host_dtr = (pbuf[2] & 0x01U) ? 1U : 0U;
    break;

    case CDC_SEND_BREAK:

    break;

  default:
    break;
  }

  return (USBD_OK);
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
  /* Push received bytes into ring buffer for CLI consumption */
  for (uint32_t i = 0; i < *Len; i++) {
    uint16_t next = (cdc_rx_head + 1) % CDC_RX_RING_SIZE;
    if (next != cdc_rx_tail) {
      cdc_rx_ring[cdc_rx_head] = Buf[i];
      cdc_rx_head = next;
    } else {
      /* [FIX 2026-11-15] drop on overflow, but record it so the CLI can
       * discard the damaged line instead of executing a spliced command. */
      cdc_rx_overflow = 1U;
    }
  }
  USBD_CDC_SetRxBuffer(&hUsbDeviceFS, &Buf[0]);
  USBD_CDC_ReceivePacket(&hUsbDeviceFS);
  return (USBD_OK);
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
  if (hcdc == NULL) {
    return USBD_FAIL;
  }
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
  UNUSED(Buf);
  UNUSED(Len);
  UNUSED(epnum);
  /* USER CODE END 13 */
  return result;
}

/* USER CODE BEGIN PRIVATE_FUNCTIONS_IMPLEMENTATION */

/**
  * @brief  Get one byte from CDC RX ring buffer.
  * @retval byte value (0-255) on success, -1 if empty
  */
int16_t CDC_RxGetByte(void)
{
  if (cdc_rx_tail == cdc_rx_head) return -1;
  uint8_t b = cdc_rx_ring[cdc_rx_tail];
  cdc_rx_tail = (cdc_rx_tail + 1) % CDC_RX_RING_SIZE;
  return (int16_t)b;
}

/**
  * @brief  Read-and-clear the RX overflow flag.
  * @retval 1 if at least one received byte was dropped since the last call
  */
uint8_t CDC_RxTakeOverflow(void)
{
  uint8_t o = cdc_rx_overflow;
  if (o) cdc_rx_overflow = 0U;
  return o;
}

/**
  * @brief  CDC transmit with timeout (waits only for the PREVIOUS transfer).
  *
  * [FIX 2026-11-15] Reworked:
  *  - The data is copied into the static UserTxBufferFS before it is handed
  *    to the endpoint, so a transfer that is still in flight (e.g. after a
  *    timeout with a host that stopped reading) can never reference a
  *    caller's stack buffer that has gone out of scope. Because of the copy
  *    we no longer wait for our own transfer to finish — the next call waits
  *    for it instead, which also shortens main-loop stalls.
  *  - From exception context (__get_IPSR() != 0) the function makes ONE
  *    non-blocking attempt and returns. HAL_GetTick() does not advance inside
  *    SysTick (where the PD tick runs), so the old wait loop could spin
  *    forever there with a host attached but not reading (-> IWDG reset).
  *    The ISR attempt is also skipped when it preempted the USB IRQ itself or
  *    a main-context call that owns the TX buffer (cdc_tx_lock).
  *  - Messages longer than the TX buffer are sent in chunks (main context).
  * @param  Buf: Buffer of data to send
  * @param  Len: Number of bytes
  * @param  timeout_ms: Max wait for the previous transfer, in milliseconds
  * @retval USBD_OK when queued, USBD_BUSY on timeout / endpoint busy,
  *         USBD_FAIL when no host is attached
  */
uint8_t CDC_Transmit_Blocking(const uint8_t* Buf, uint16_t Len, uint32_t timeout_ms)
{
  USBD_CDC_HandleTypeDef *hcdc = (USBD_CDC_HandleTypeDef*)hUsbDeviceFS.pClassData;
  if (hcdc == NULL) return USBD_FAIL;

  /* No host reading the port (not configured, or DTR de-asserted) — drop
   * the output instead of spinning until timeout. The IN endpoint is only
   * polled while a terminal holds the port open, so blocking here would
   * stall the main loop (and the PD stack) for timeout_ms per call. */
  if (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED || !s_cdc_host_dtr) {
    return USBD_FAIL;
  }
  if (Len == 0U) return USBD_OK;

  if (__get_IPSR() != 0U) {
    /* Exception context: single non-blocking attempt, truncated to one buffer. */
    if (cdc_tx_lock || NVIC_GetActive(USB_LP_IRQn) || hcdc->TxState != 0U) {
      return USBD_BUSY;
    }
    uint16_t n = (Len > APP_TX_DATA_SIZE) ? (uint16_t)APP_TX_DATA_SIZE : Len;
    memcpy(UserTxBufferFS, Buf, n);
    USBD_CDC_SetTxBuffer(&hUsbDeviceFS, UserTxBufferFS, n);
    return USBD_CDC_TransmitPacket(&hUsbDeviceFS);
  }

  uint32_t start = HAL_GetTick();
  while (Len > 0U) {
    /* Take the buffer lock BEFORE checking TxState, so an ISR attempt can't
     * slip in between the check and our copy. */
    for (;;) {
      cdc_tx_lock = 1U;
      if (hcdc->TxState == 0U) break;          /* keep the lock */
      cdc_tx_lock = 0U;
      if ((HAL_GetTick() - start) >= timeout_ms) return USBD_BUSY;
    }
    uint16_t n = (Len > APP_TX_DATA_SIZE) ? (uint16_t)APP_TX_DATA_SIZE : Len;
    memcpy(UserTxBufferFS, Buf, n);
    USBD_CDC_SetTxBuffer(&hUsbDeviceFS, UserTxBufferFS, n);
    uint8_t result = USBD_CDC_TransmitPacket(&hUsbDeviceFS);
    cdc_tx_lock = 0U;
    if (result != USBD_OK) return result;
    Buf += n;
    Len = (uint16_t)(Len - n);
  }
  return USBD_OK;
}

/**
  * @brief  Host terminal attached? (DTR asserted and device configured.)
  *         Same condition CDC_Transmit_Blocking gates on; lets callers
  *         (e.g. the CLI pdtrace drain) react to the host going away.
  * @retval 1 if a host holds the port open, 0 otherwise
  */
uint8_t CDC_HostDtr(void)
{
  return (hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED && s_cdc_host_dtr)
             ? 1U : 0U;
}

/* USER CODE END PRIVATE_FUNCTIONS_IMPLEMENTATION */

/**
  * @}
  */

/**
  * @}
  */
