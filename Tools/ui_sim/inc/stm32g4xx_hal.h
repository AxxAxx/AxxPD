/* Host-simulation stub of the STM32 HAL — just enough for ui.c, buttons.c,
 * settings.c and menu_settings.c to compile on a PC. */
#ifndef SIM_HAL_H
#define SIM_HAL_H
#include <stdint.h>
#include <stddef.h>

#define __IO volatile
typedef enum { HAL_OK = 0, HAL_ERROR = 1 } HAL_StatusTypeDef;
typedef enum { GPIO_PIN_RESET = 0, GPIO_PIN_SET = 1 } GPIO_PinState;
typedef struct { int id; } GPIO_TypeDef;
typedef struct { int dummy; } I2C_HandleTypeDef;
typedef struct { int dummy; } TIM_HandleTypeDef;
extern GPIO_TypeDef sim_gpiob, sim_gpioc;
#define GPIOB (&sim_gpiob)
#define GPIOC (&sim_gpioc)
#define GPIO_PIN_6  0x0040
#define GPIO_PIN_12 0x1000
#define GPIO_PIN_13 0x2000
#define GPIO_PIN_14 0x4000
#define GPIO_PIN_15 0x8000

uint32_t HAL_GetTick(void);
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin);
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState st);
void NVIC_SystemReset(void);

/* flash + CRC stubs for settings.c (a save always "fails" harmlessly) */
typedef struct { uint32_t TypeErase, Banks, Page, NbPages; } FLASH_EraseInitTypeDef;
#define FLASH_TYPEERASE_PAGES 0
#define FLASH_BANK_1 1
#define FLASH_TYPEPROGRAM_DOUBLEWORD 0
HAL_StatusTypeDef HAL_FLASH_Unlock(void);
HAL_StatusTypeDef HAL_FLASH_Lock(void);
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *e, uint32_t *err);
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uint32_t addr, uint64_t data);
typedef struct { volatile uint32_t AHB1ENR; } SIM_RCC_t;
typedef struct { volatile uint32_t CR, DR; } SIM_CRC_t;
extern SIM_RCC_t sim_rcc; extern SIM_CRC_t sim_crc;
#define RCC (&sim_rcc)
#define CRC (&sim_crc)
#define RCC_AHB1ENR_CRCEN 1
#define CRC_CR_RESET 1
#define __DSB() ((void)0)
#define __get_PRIMASK() 0U
#define __disable_irq() ((void)0)
#define __enable_irq() ((void)0)
#endif
