/* Host-simulation stub of main.h */
#ifndef SIM_MAIN_H
#define SIM_MAIN_H
#include "stm32g4xx_hal.h"

void Output_Enable(void);
uint8_t Output_Enable_Guarded(void);
void Output_Disable(void);
void Fault_Clear(void);
void Boot_PdoRequestCancel(void);
uint32_t Vbus_InputMv(void);
void OVP_SetThreshold(uint32_t vbus_max_mv);
uint8_t get_hw_version(void);
const char* FW_Version(void);
void Energy_SessionReset(void);
extern volatile uint32_t g_session_t0;
extern volatile float g_peak_current_a;
extern volatile float g_peak_power_w;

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
#define FAULT_INA310          13
#define FAULT_VOUT_LOST       14
#define FAULT_SW_OVP          15
#define FAULT_PD_VCHANGE      16

#define BLEED_CTRL_Pin GPIO_PIN_6
#define BLEED_CTRL_GPIO_Port GPIOC
#define BUTTON_DECREASE_Pin       GPIO_PIN_14
#define BUTTON_DECREASE_GPIO_Port GPIOB
#define BUTTON_INCREASE_Pin       GPIO_PIN_13
#define BUTTON_INCREASE_GPIO_Port GPIOB
#define BUTTON_SELECT_Pin         GPIO_PIN_12
#define BUTTON_SELECT_GPIO_Port   GPIOB
#define BUTTON_POWER_Pin          GPIO_PIN_15
#define BUTTON_POWER_GPIO_Port    GPIOB
#endif
