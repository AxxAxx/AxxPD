/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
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

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32g4xx_hal.h"

#include "stm32g4xx_ll_ucpd.h"
#include "stm32g4xx_ll_bus.h"
#include "stm32g4xx_ll_cortex.h"
#include "stm32g4xx_ll_rcc.h"
#include "stm32g4xx_ll_system.h"
#include "stm32g4xx_ll_utils.h"
#include "stm32g4xx_ll_pwr.h"
#include "stm32g4xx_ll_gpio.h"
#include "stm32g4xx_ll_dma.h"

#include "stm32g4xx_ll_exti.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* Fault event log */
typedef struct {
    uint32_t tick;
    uint8_t  source;
    uint16_t voltage_mv;
    uint16_t current_ma;
} FaultLog_t;

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

void HAL_TIM_MspPostInit(TIM_HandleTypeDef *htim);

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */
void Output_Enable(void);
uint8_t Output_Enable_Guarded(void);  /* 0=OK (or already on), 1=toggle cooldown, 2=thermal, 3=fault latched */
void Output_Disable(void);
void OVP_CompConfirmTick(void);  /* COMP1 OVP confirm-before-latch (called by Fault_ConfirmTick) */
void Fault_ConfirmTick(void);
void Fault_SuppressFor(uint32_t ms);   /* extend (never shorten) the fault-suppression window */
void Fault_SuppressExact(uint32_t ms); /* set the window to exactly now+ms (enable / retry re-arm) */
void Fault_Clear(void);                /* acknowledge/clear a latched fault (CLI clear, UI ack) */
void Output_Disable_ISR(void);  /* ISR-safe: GPIO+bleed only, defers flash save */

/* [FIX 2026-11-15] Charger-side VBUS in mV from V_SENSE (PB1, ADC3 continuous
 * conversion). Non-blocking, ISR/SysTick-safe (reads the latest ADC data
 * register). Returns 0xFFFFFFFF if the ADC is not running yet. */
uint32_t Vbus_InputMv(void);
/* [FIX 2026-11-15] One-line diagnostics breadcrumb (reset cause, boot counter,
 * last boot stage of the previous boot, last CPU fault PC/LR/CFSR, NMI mailbox
 * arms). Returns the number of chars written (snprintf semantics, clamped). */
int Diag_Format(char *buf, int len);
/* Boot-stage breadcrumb values (TAMP backup register, survive reset). */
#define DIAG_STAGE_PRE_PD      1U   /* main() entered, before PD negotiation */
#define DIAG_STAGE_PD_DONE     2U   /* 16 MHz PD negotiation phase finished   */
#define DIAG_STAGE_CLOCK       3U   /* switched to 128 MHz, peripherals up    */
#define DIAG_STAGE_SELECTOR    4U   /* boot selector entered                  */
#define DIAG_STAGE_SEL_DONE    5U   /* boot selector / settle finished        */
#define DIAG_STAGE_MAIN_LOOP   6U   /* main loop reached                      */
void Diag_SetStage(uint8_t stage);
/* [FIX 2026-11-15] End the boot-PDO verify/retry (call on any user voltage pick). */
void Boot_PdoRequestCancel(void);
void OVP_SetThreshold(uint32_t vbus_max_mv);
uint8_t get_hw_version(void);
const char* FW_Version(void);  /* firmware version string (defined in cli.cpp) */

/* Energy-screen session stats (peaks + runtime since accumulator reset) */
void Energy_SessionReset(void);
extern volatile uint32_t g_session_t0;
extern volatile float g_peak_current_a;
extern volatile float g_peak_power_w;

/* Fault source codes (sequential — use == not &) */
#define FAULT_NONE            0
#define FAULT_INA228_OCP      1
#define FAULT_COMP_OVP        2
#define FAULT_LTC4368         3
#define FAULT_TPD4S480        4
#define FAULT_LM5166_PGOOD    5
#define FAULT_OPP             6
#define FAULT_TIMER           7
#define FAULT_AH_LIMIT        8
#define FAULT_WH_LIMIT        9
#define FAULT_CHARGE_COMPLETE 10
#define FAULT_THERMAL         11
/* 12 = FAULT_INA_SENSOR (defined in main.c) */
#define FAULT_INA310          13   /* INA310 fast-trip overcurrent (hardware rev 1.4) */
#define FAULT_VOUT_LOST       14   /* output collapsed while ON — a tier cut it but its alert was missed (defense-in-depth) */
#define FAULT_SW_OVP          15   /* contract-relative software OVP (INA228, 1 s sustained) — split from FAULT_COMP_OVP */
#define FAULT_PD_VCHANGE      16   /* [FIX 2026-11-27] P1: fault-LOG-only code — output turned off because the source changed the contract voltage unrequested (never latched in g_fault_source) */

#define FAULT_LOG_SIZE  8

void       FaultLog_Push(uint8_t source, uint16_t mv, uint16_t ma);
FaultLog_t* FaultLog_Get(uint8_t index);
uint8_t    FaultLog_Count(void);

/* Timer auto-shutoff */
uint16_t   Timer_GetRemaining(void);
void       Timer_Start(void);
void       Timer_Stop(void);

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
/* --- CubeMX-generated pin definitions (G4 board) --- */
#define V_BIT_1_Pin GPIO_PIN_13
#define V_BIT_1_GPIO_Port GPIOC
#define V_BIT_2_Pin GPIO_PIN_14
#define V_BIT_2_GPIO_Port GPIOC
#define V_BIT_3_Pin GPIO_PIN_15
#define V_BIT_3_GPIO_Port GPIOC
#define TPD4S480_FLT_Pin GPIO_PIN_1
#define TPD4S480_FLT_GPIO_Port GPIOF
#define LTC4368_SHDN_Pin GPIO_PIN_1
#define LTC4368_SHDN_GPIO_Port GPIOA
#define LTC4368_FLT_Pin GPIO_PIN_3
#define LTC4368_FLT_GPIO_Port GPIOA
#define TFT_CS_Pin GPIO_PIN_4
#define TFT_CS_GPIO_Port GPIOA
#define TFT_DC_Pin GPIO_PIN_4
#define TFT_DC_GPIO_Port GPIOC
#define TFT_RESET_Pin GPIO_PIN_0
#define TFT_RESET_GPIO_Port GPIOB
#define V_SENSE_Pin GPIO_PIN_1
#define V_SENSE_GPIO_Port GPIOB
#define NTC_Pin GPIO_PIN_2
#define NTC_GPIO_Port GPIOB
#define INA228_ALERT_Pin GPIO_PIN_11
#define INA228_ALERT_GPIO_Port GPIOB
#define SW_1_Pin GPIO_PIN_12
#define SW_1_GPIO_Port GPIOB
#define SW_2_Pin GPIO_PIN_13
#define SW_2_GPIO_Port GPIOB
#define SW_3_Pin GPIO_PIN_14
#define SW_3_GPIO_Port GPIOB
#define SW_4_Pin GPIO_PIN_15
#define SW_4_GPIO_Port GPIOB
#define BLEED_CTRL_Pin GPIO_PIN_6
#define BLEED_CTRL_GPIO_Port GPIOC
#define BUZZER_Pin GPIO_PIN_15
#define BUZZER_GPIO_Port GPIOA
#define LM5166_FGOOD_Pin GPIO_PIN_9
#define LM5166_FGOOD_GPIO_Port GPIOB

/* --- Hardware rev 1.4: INA310 fast-trip overcurrent tier (LATCH mode) --- */
/* INA310 CMPOUT: idles LOW, goes HIGH on a >13.2 A trip (3.4 mΩ shunt, R36/R37
 * swapped per ECO 2026-10-10) and STAYS high — latch mode. The hardware gate
 * clamp cuts the FETs in ~1 us and holds them off until firmware pulses RST.
 * Rising-edge EXTI notifies the MCU; because the level persists, the main loop
 * also polls it (post-suppression poll + unconditional safety net). */
#define INA310_ALERT_Pin GPIO_PIN_0
#define INA310_ALERT_GPIO_Port GPIOA
/* INA310 RESET: HIGH = latch mode (normal operation since 2026-10-10 — the
 * INA310 is the PRIMARY breaker; see main.c fast-trip comment block for the
 * ordering rationale vs the LTC4368's 50 mV threshold). Firmware pulses it
 * LOW (ina310_clear_latch) before each retry re-arm / Output_Enable.
 * Pre-1.4 boards (AXXPD_HW_REV14=0): both pins parked input pull-down. */
#define INA310_RST_Pin GPIO_PIN_2
#define INA310_RST_GPIO_Port GPIOA

/* USER CODE BEGIN Private defines */

/* --- Application aliases for G0→G4 compat --- */
#define VERSION_BIT_1_Pin       V_BIT_1_Pin
#define VERSION_BIT_1_GPIO_Port V_BIT_1_GPIO_Port
#define VERSION_BIT_2_Pin       V_BIT_2_Pin
#define VERSION_BIT_2_GPIO_Port V_BIT_2_GPIO_Port
#define VERSION_BIT_3_Pin       V_BIT_3_Pin
#define VERSION_BIT_3_GPIO_Port V_BIT_3_GPIO_Port

/* Button aliases: SW_1..4 → logical names used by buttons.c / ui.c
 * Physical PCB wiring: SW3(PB14)=left, SW2(PB13)=mid, SW1(PB12)=right-mid, SW4(PB15)=right
 * Logical layout (left to right): DEC | INC | SEL | PWR */
#define BUTTON_DECREASE_Pin       SW_3_Pin
#define BUTTON_DECREASE_GPIO_Port SW_3_GPIO_Port
#define BUTTON_INCREASE_Pin       SW_2_Pin
#define BUTTON_INCREASE_GPIO_Port SW_2_GPIO_Port
#define BUTTON_SELECT_Pin         SW_1_Pin
#define BUTTON_SELECT_GPIO_Port   SW_1_GPIO_Port
#define BUTTON_POWER_Pin          SW_4_Pin
#define BUTTON_POWER_GPIO_Port    SW_4_GPIO_Port

/* LM5166 pin alias (G0 used PGOOD, G4 CubeMX uses FGOOD) */
#define LM5166_PGOOD_Pin          LM5166_FGOOD_Pin
#define LM5166_PGOOD_GPIO_Port    LM5166_FGOOD_GPIO_Port

/* OVP voltage divider ratio (V_SENSE resistor network on G4 board) */
#define OVP_DIVIDER_RATIO (2.2f / (100.0f + 2.2f))

/* [FIX 2026-11-15] Diagnostics breadcrumb — TAMP backup registers (survive
 * every system reset; cleared only when VDD drains). BKP4R is the output-on
 * breadcrumb (main.c). The bootloader uses no backup registers (its mailbox is
 * the last 16 bytes of SRAM). Shared by main.c and the fault handlers in
 * stm32g4xx_it.c. */
#define DIAG_BKP_MAGIC_REG   (TAMP->BKP5R)   /* validity marker               */
#define DIAG_BKP_BOOTS_REG   (TAMP->BKP6R)   /* app boot counter              */
#define DIAG_BKP_STAGE_REG   (TAMP->BKP7R)   /* [7:0] stage, bit8 crash-reset */
#define DIAG_BKP_PC_REG      (TAMP->BKP8R)   /* last CPU fault: stacked PC    */
#define DIAG_BKP_LR_REG      (TAMP->BKP9R)   /* last CPU fault: stacked LR    */
#define DIAG_BKP_CFSR_REG    (TAMP->BKP10R)  /* last CPU fault: SCB->CFSR     */
#define DIAG_BKP_HFSR_REG    (TAMP->BKP11R)  /* last CPU fault: SCB->HFSR     */
#define DIAG_BKP_FAULT_REG   (TAMP->BKP12R)  /* [31:24] type, [23:0] count    */
#define DIAG_BKP_NMI_REG     (TAMP->BKP13R)  /* [15:0] BL mailbox arms, [31:16] settings ECC erases */
#define DIAG_BKP_MAGIC       0xD1A60001u
#define DIAG_STAGE_CRASH_BIT 0x100u          /* set by fault/error handlers before reset */

/* [FIX 2026-11-21] fwup-from-EPR one-shot: cli.cpp do_fwup() sets it and
 * resets; the next boot consumes it, negotiates a plain 5 V SPR contract (no
 * EPR/selector/USB) and enters the bootloader via cli_enter_bootloader(). */
#define FWUP_BKP_REG         (TAMP->BKP14R)
#define FWUP_BKP_MAGIC       0xF0B0E7A1u
void cli_enter_bootloader(void);             /* arm BL mailbox + reset (cli.cpp) */
#define DIAG_FAULT_HARD      1U
#define DIAG_FAULT_MEM       2U
#define DIAG_FAULT_BUS       3U
#define DIAG_FAULT_USAGE     4U
#define DIAG_FAULT_ERROR     5U              /* Error_Handler() */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
