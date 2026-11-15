/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    stm32g4xx_it.c
  * @brief   Interrupt Service Routines.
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
#include "main.h"
#include "stm32g4xx_it.h"
/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "buttons.h"
#include "bl_layout.h"   /* flash map + BL_REQ mailbox — ECC-NMI recovery */
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN TD */

/* USER CODE END TD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
/* USER CODE BEGIN PV */

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
/* USER CODE BEGIN PFP */
extern void axxpd_tick_pd(void);
extern void axxpd_ucpd_irq(void);
extern void Settings_EraseSelf(void);   /* settings.c — ECC-NMI recovery */
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/* [FIX 2026-08-01] Fault-safe shutdown: on any CPU fault, force the output
 * OFF before anything else so a crash can never leave up to 48V/5A live on
 * the terminals. Direct register writes only — HAL must not be trusted from
 * a fault context. BSRR/BRR writes are atomic and always safe.
 * SHDN (PA1) LOW  = LTC4368 output disabled.
 * BLEED_CTRL (PC6) HIGH = discharge the output capacitance. */
static inline void fault_kill_output(void)
{
  LTC4368_SHDN_GPIO_Port->BRR  = LTC4368_SHDN_Pin;   /* SHDN low: output OFF */
  BLEED_CTRL_GPIO_Port->BSRR   = BLEED_CTRL_Pin;     /* bleed on: discharge  */
}

/* [FIX 2026-11-15] Diagnostics breadcrumb for CPU faults. Entered from the
 * naked fault-handler stubs below with r0 = the exception stack frame (MSP or
 * PSP per EXC_RETURN bit 2) and r1 = fault type. Kills the output FIRST, then
 * records the stacked PC/LR + CFSR/HFSR in TAMP backup registers (direct
 * register writes, no HAL) and takes a clean reset. The frame pointer is
 * range-checked before it is dereferenced so a fault caused by a corrupt
 * stack pointer cannot escalate into lockup here. */
void diag_fault_entry(const uint32_t *frame, uint32_t type) __attribute__((used, noreturn));
void diag_fault_entry(const uint32_t *frame, uint32_t type)
{
  fault_kill_output();
  uint32_t pc = 0U, lr = 0U;
  uint32_t f = (uint32_t)frame;
  if ((f & 3U) == 0U && f >= SRAM1_BASE && f <= (0x2001C000UL - 32U)) {
    lr = frame[5];
    pc = frame[6];
  }
  if (DIAG_BKP_MAGIC_REG == DIAG_BKP_MAGIC) {   /* backup domain valid + writable */
    DIAG_BKP_PC_REG   = pc;
    DIAG_BKP_LR_REG   = lr;
    DIAG_BKP_CFSR_REG = SCB->CFSR;
    DIAG_BKP_HFSR_REG = SCB->HFSR;
    DIAG_BKP_FAULT_REG = (type << 24) | ((DIAG_BKP_FAULT_REG + 1U) & 0x00FFFFFFU);
    DIAG_BKP_STAGE_REG |= DIAG_STAGE_CRASH_BIT;
  }
  __DSB();
  NVIC_SystemReset();
}

/* Naked stubs (basic asm only, as GCC requires in naked functions): pick the
 * active stack pointer and tail-call the C handler. n = literal DIAG_FAULT_*. */
/* [FIX 2026-11-15 review] dedicated fault stack used by DIAG_FAULT_STUB. */
__attribute__((aligned(8), used)) uint32_t g_fault_stack[128];
#define DIAG_FAULT_STUB(n)             \
  __asm volatile(                      \
    "tst lr, #4         \n"            \
    "ite eq             \n"            \
    "mrseq r0, msp      \n"            \
    "mrsne r0, psp      \n"            \
    "movs r1, #" #n "   \n"            \
    /* [FIX 2026-11-15 review] switch to a dedicated 512 B fault stack     \
     * before any C code: a stack-overflow fault must not re-fault on the  \
     * first push (lockup = output ON until IWDG), and a separate area can \
     * never overwrite the crash frame (r0) diag_fault_entry still reads. */ \
    "movw r2, #:lower16:g_fault_stack \n" \
    "movt r2, #:upper16:g_fault_stack \n" \
    "add r2, r2, #512   \n"            \
    "msr msp, r2        \n"            \
    "b diag_fault_entry \n")

/* USER CODE END 0 */

/* External variables --------------------------------------------------------*/
extern PCD_HandleTypeDef hpcd_USB_FS;
/* USER CODE BEGIN EV */

/* USER CODE END EV */

/******************************************************************************/
/*           Cortex-M4 Processor Interruption and Exception Handlers          */
/******************************************************************************/
/**
  * @brief This function handles Non maskable interrupt.
  */
void NMI_Handler(void)
{
  /* USER CODE BEGIN NonMaskableInt_IRQn 0 */
  /* [FIX 2026-08-01] Output off first — never leave the terminals live. */
  fault_kill_output();

  /* [FIX 2026-08-01] Flash double-bit ECC error raises NMI. Clear the ECC
   * flags (rc_w1) so the NMI does not immediately re-fire, then take a clean
   * reset instead of hanging until the IWDG bites and the fault loops. */
  uint32_t eccr = FLASH->ECCR;
  if (eccr & (FLASH_ECCR_ECCD | FLASH_ECCR_ECCC))
  {
    /* [FIX 2026-08-02] A double error (ECCD) is PERSISTENT: the same read
     * faults again on every boot, so a plain reset loops forever — the one
     * field-brick vector left (a torn doubleword in the settings page NMIs
     * inside Settings_Init before its CRC check can even run, and the
     * bootloader never validates that page).  Recover based on WHERE the
     * fault is: ADDR_ECC[18:0] holds the fail address as a doubleword-
     * aligned byte offset from FLASH_BASE (RM0440 FLASH_ECCR; SYSF_ECC set
     * means system flash — not ours, nothing to do). */
    uint32_t fail = FLASH_BASE + (eccr & FLASH_ECCR_ADDR_ECC);

    FLASH->ECCR = FLASH_ECCR_ECCD | FLASH_ECCR_ECCC;

    if ((eccr & FLASH_ECCR_ECCD) != 0U && (eccr & FLASH_ECCR_SYSF_ECC) == 0U)
    {
      if (fail >= APP_END && fail < (APP_END + FLASH_PAGE_BYTES))
      {
        /* Torn settings page (power loss mid-save): erase it so the next
         * boot sees a blank page and loads defaults. Flash erase in NMI
         * context is bounded (~25 ms, hardware always clears BSY) and is
         * the last thing before the reset below anyway. */
        Settings_EraseSelf();
        /* [FIX 2026-11-15] diag: count settings-page ECC recoveries */
        if (DIAG_BKP_MAGIC_REG == DIAG_BKP_MAGIC)
          DIAG_BKP_NMI_REG += 0x10000U;
      }
      else if (fail >= APP_BASE && fail < APP_END)
      {
        /* Torn app image: arm the bootloader-request mailbox (same
         * contract as fwup / bl_it.c) so the next boot goes straight to
         * bootloader mode without reading app flash at all. */
        volatile uint32_t *req = (volatile uint32_t *)BL_REQ_ADDR;
        req[0] = BL_REQ_MAGIC;
        req[1] = ~BL_REQ_MAGIC;
        /* [FIX 2026-11-15] diag: count bootloader-mailbox arms (low 16 bits) */
        if (DIAG_BKP_MAGIC_REG == DIAG_BKP_MAGIC)
          DIAG_BKP_NMI_REG = (DIAG_BKP_NMI_REG & 0xFFFF0000U) |
                             ((DIAG_BKP_NMI_REG + 1U) & 0xFFFFU);
        __DSB();
      }
    }
  }

  NVIC_SystemReset();
  /* USER CODE END NonMaskableInt_IRQn 0 */
  /* USER CODE BEGIN NonMaskableInt_IRQn 1 */
   while (1)
  {
  }
  /* USER CODE END NonMaskableInt_IRQn 1 */
}

/**
  * @brief This function handles Hard fault interrupt.
  */
void HardFault_Handler(void) __attribute__((naked));
void HardFault_Handler(void)
{
  /* USER CODE BEGIN HardFault_IRQn 0 */
  /* [FIX 2026-11-15] output off + breadcrumb (stacked PC/LR, CFSR) +
   * clean reset — all inside diag_fault_entry(). */
  DIAG_FAULT_STUB(1);   /* DIAG_FAULT_HARD */
  /* USER CODE END HardFault_IRQn 0 */
}

/**
  * @brief This function handles Memory management fault.
  */
void MemManage_Handler(void) __attribute__((naked));
void MemManage_Handler(void)
{
  /* USER CODE BEGIN MemoryManagement_IRQn 0 */
  /* [FIX 2026-11-15] output off + breadcrumb (stacked PC/LR, CFSR) +
   * clean reset — all inside diag_fault_entry(). */
  DIAG_FAULT_STUB(2);   /* DIAG_FAULT_MEM */
  /* USER CODE END MemoryManagement_IRQn 0 */
}

/**
  * @brief This function handles Prefetch fault, memory access fault.
  */
void BusFault_Handler(void) __attribute__((naked));
void BusFault_Handler(void)
{
  /* USER CODE BEGIN BusFault_IRQn 0 */
  /* [FIX 2026-11-15] output off + breadcrumb (stacked PC/LR, CFSR) +
   * clean reset — all inside diag_fault_entry(). */
  DIAG_FAULT_STUB(3);   /* DIAG_FAULT_BUS */
  /* USER CODE END BusFault_IRQn 0 */
}

/**
  * @brief This function handles Undefined instruction or illegal state.
  */
void UsageFault_Handler(void) __attribute__((naked));
void UsageFault_Handler(void)
{
  /* USER CODE BEGIN UsageFault_IRQn 0 */
  /* [FIX 2026-11-15] output off + breadcrumb (stacked PC/LR, CFSR) +
   * clean reset — all inside diag_fault_entry(). */
  DIAG_FAULT_STUB(4);   /* DIAG_FAULT_USAGE */
  /* USER CODE END UsageFault_IRQn 0 */
}

/**
  * @brief This function handles System service call via SWI instruction.
  */
void SVC_Handler(void)
{
  /* USER CODE BEGIN SVCall_IRQn 0 */

  /* USER CODE END SVCall_IRQn 0 */
  /* USER CODE BEGIN SVCall_IRQn 1 */

  /* USER CODE END SVCall_IRQn 1 */
}

/**
  * @brief This function handles Debug monitor.
  */
void DebugMon_Handler(void)
{
  /* USER CODE BEGIN DebugMonitor_IRQn 0 */

  /* USER CODE END DebugMonitor_IRQn 0 */
  /* USER CODE BEGIN DebugMonitor_IRQn 1 */

  /* USER CODE END DebugMonitor_IRQn 1 */
}

/**
  * @brief This function handles Pendable request for system service.
  */
void PendSV_Handler(void)
{
  /* USER CODE BEGIN PendSV_IRQn 0 */

  /* USER CODE END PendSV_IRQn 0 */
  /* USER CODE BEGIN PendSV_IRQn 1 */

  /* USER CODE END PendSV_IRQn 1 */
}

/**
  * @brief This function handles System tick timer.
  */
void SysTick_Handler(void)
{
  /* USER CODE BEGIN SysTick_IRQn 0 */
  /* [FIX 2026-11-15] Tick + fault confirms FIRST: a long axxpd_tick_pd() used
   * to run before HAL_IncTick(), delaying (and with a nested-pending SysTick,
   * dropping) ticks and stretching the 1 ms confirm-before-latch timing. */
  /* USER CODE END SysTick_IRQn 0 */
  HAL_IncTick();
  /* USER CODE BEGIN SysTick_IRQn 1 */
  Fault_ConfirmTick();     /* [FIX 2026-11-14/15] COMP1 OVP + TPD4S480 FLT confirm-before-latch */

  static uint8_t pd_div = 0;
  static uint8_t btn_div = 0;

  /* PD stack safety-net tick every 2ms */
  if (++pd_div >= 2) {
      pd_div = 0;
      axxpd_tick_pd();
  }

  /* Button debounce tick every 5ms */
  if (++btn_div >= 5) {
      btn_div = 0;
      Buttons_Tick();
  }
  /* USER CODE END SysTick_IRQn 1 */
}

/******************************************************************************/
/* STM32G4xx Peripheral Interrupt Handlers                                    */
/* Add here the Interrupt Handlers for the used peripherals.                  */
/* For the available peripheral interrupt handler names,                      */
/* please refer to the startup file (startup_stm32g4xx.s).                    */
/******************************************************************************/

/**
  * @brief This function handles DMA1 channel1 global interrupt.
  */
void DMA1_Channel1_IRQHandler(void)
{
  /* USER CODE BEGIN DMA1_Channel1_IRQn 0 */
  /* UCPD RX DMA — completion handled by UCPD RXMSGEND flag */
  /* USER CODE END DMA1_Channel1_IRQn 0 */
  /* USER CODE BEGIN DMA1_Channel1_IRQn 1 */

  /* USER CODE END DMA1_Channel1_IRQn 1 */
}

/**
  * @brief This function handles DMA1 channel2 global interrupt.
  */
void DMA1_Channel2_IRQHandler(void)
{
  /* USER CODE BEGIN DMA1_Channel2_IRQn 0 */
  /* UCPD TX DMA — completion handled by UCPD TXMSGSENT flag */
  /* USER CODE END DMA1_Channel2_IRQn 0 */
  /* USER CODE BEGIN DMA1_Channel2_IRQn 1 */

  /* USER CODE END DMA1_Channel2_IRQn 1 */
}

/**
  * @brief This function handles DMA1 channel3 global interrupt (SPI1 TX for LCD).
  */
void DMA1_Channel3_IRQHandler(void)
{
  extern DMA_HandleTypeDef hdma_spi1_tx;
  HAL_DMA_IRQHandler(&hdma_spi1_tx);
}

/**
  * @brief This function handles USART2 global interrupt.
  */
void USART2_IRQHandler(void)
{
  extern UART_HandleTypeDef huart2;
  HAL_UART_IRQHandler(&huart2);
}

/**
  * @brief This function handles COMP1/2/3 interrupt via EXTI21/22/29.
  */
void COMP1_2_3_IRQHandler(void)
{
  extern COMP_HandleTypeDef hcomp1;
  HAL_COMP_IRQHandler(&hcomp1);
}

/**
  * @brief This function handles USB low priority interrupt remap.
  */
void USB_LP_IRQHandler(void)
{
  /* USER CODE BEGIN USB_LP_IRQn 0 */

  /* USER CODE END USB_LP_IRQn 0 */
  HAL_PCD_IRQHandler(&hpcd_USB_FS);
  /* USER CODE BEGIN USB_LP_IRQn 1 */

  /* USER CODE END USB_LP_IRQn 1 */
}

/**
  * @brief This function handles UCPD1 interrupt.
  */
void UCPD1_IRQHandler(void)
{
  /* USER CODE BEGIN UCPD1_IRQn 0 */
  axxpd_ucpd_irq();
  return;  /* pdsink handles everything — skip CubeMX USBPD handler */
  /* USER CODE END UCPD1_IRQn 0 */

  /* USER CODE BEGIN UCPD1_IRQn 1 */

  /* USER CODE END UCPD1_IRQn 1 */
}

/* USER CODE BEGIN 1 */

/**
  * @brief EXTI line 0 — INA310 fast overcurrent alert (PA0, rising edge, rev 1.4)
  */
void EXTI0_IRQHandler(void)
{
  HAL_GPIO_EXTI_IRQHandler(INA310_ALERT_Pin);
}

/**
  * @brief EXTI line 1 — TPD4S480 ESD fault (PF1)
  */
void EXTI1_IRQHandler(void)
{
  HAL_GPIO_EXTI_IRQHandler(TPD4S480_FLT_Pin);
}

/**
  * @brief EXTI line 3 — LTC4368 fault (PA3)
  */
void EXTI3_IRQHandler(void)
{
  HAL_GPIO_EXTI_IRQHandler(LTC4368_FLT_Pin);
}

/**
  * @brief EXTI lines 5-9 — LM5166 power-good (PB9)
  */
void EXTI9_5_IRQHandler(void)
{
  HAL_GPIO_EXTI_IRQHandler(LM5166_FGOOD_Pin);
}

/**
  * @brief EXTI lines 10-15 — INA228 alert (PB11)
  */
void EXTI15_10_IRQHandler(void)
{
  /* Buttons (PB12-15) are plain polled inputs (no EXTI) — only the INA228
   * ALERT line is an interrupt source on this vector. [FIX 2026-11-15]
   * removed the dead SW_x branches. */
  HAL_GPIO_EXTI_IRQHandler(INA228_ALERT_Pin);
}

/* USER CODE END 1 */
