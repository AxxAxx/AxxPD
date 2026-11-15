/**
 * @file    bl_it.c
 * @brief   Bootloader interrupt handlers. Faults reset instead of hanging —
 *          the boot decision in main() then lands back in bootloader mode
 *          when the app is invalid, so a fault can never lock the device.
 */

#include "stm32g4xx_hal.h"
#include "bl_layout.h"

extern PCD_HandleTypeDef hpcd_USB_FS;

extern int bl_meta_erase(void);   /* bl_main.c — erases the meta page (page 11) */
extern volatile uint8_t bl_ecc_probe;   /* bl_main.c — set around INFO's app-flash reads */
extern volatile uint8_t bl_ecc_fault;

/* Flash ECC double-error NMI: a torn write/erase (power loss mid-update) leaves
 * a doubleword whose READ raises NMI. A plain reset would re-read it while
 * validating the app and loop forever — the one true brick vector. Recover by
 * WHERE the fault is (ADDR_ECC[18:0] = doubleword-aligned byte offset from
 * FLASH_BASE, same decode the app NMI uses):
 *   - INFO PROBE ACTIVE [FIX 2026-11-15]: bl_main.c is reading app flash for
 *     the INFO command with USB already up — record the fault and RETURN (the
 *     load completed with garbage the caller discards, reporting valid=0), so
 *     a torn image cannot kill the USB session.
 *   - META PAGE (BL_META_ADDR, the upload dirty-marker): torn mid-erase. The
 *     mailbox path never heals it, so bl_meta_dirty()'s read would re-NMI on
 *     every cold boot and strand a FULLY VALID app in bootloader mode forever.
 *     Erase the page in place (self-heal); next boot reads a clean marker and
 *     jumps to the good app. [FIX 2026-10-31, audit crit-3]
 *   - APP REGION (or anything else): arm the request mailbox so the next boot
 *     goes STRAIGHT to bootloader mode without touching app flash. */
void NMI_Handler(void)
{
    uint32_t eccr = FLASH->ECCR;
    if (eccr & FLASH_ECCR_ECCD) {
        uint32_t fail = FLASH_BASE + (eccr & FLASH_ECCR_ADDR_ECC);
        FLASH->ECCR = FLASH_ECCR_ECCD | FLASH_ECCR_ECCC;   /* rc_w1: clear latch */
        if (bl_ecc_probe) {
            bl_ecc_fault = 1U;
            return;
        }
        if ((eccr & FLASH_ECCR_SYSF_ECC) == 0U &&
            fail >= BL_META_ADDR && fail < (BL_META_ADDR + FLASH_PAGE_BYTES)) {
            (void)bl_meta_erase();        /* heal the marker; app is intact */
        } else {
            volatile uint32_t *req = (volatile uint32_t *)BL_REQ_ADDR;
            req[0] = BL_REQ_MAGIC;
            req[1] = ~BL_REQ_MAGIC;
            __DSB();
        }
    }
    NVIC_SystemReset();
}
void HardFault_Handler(void)  { NVIC_SystemReset(); }

void MemManage_Handler(void)  { NVIC_SystemReset(); }
void BusFault_Handler(void)   { NVIC_SystemReset(); }
void UsageFault_Handler(void) { NVIC_SystemReset(); }

void SVC_Handler(void)      {}
void DebugMon_Handler(void) {}
void PendSV_Handler(void)   {}

void SysTick_Handler(void)
{
    HAL_IncTick();
}

void USB_LP_IRQHandler(void)
{
    HAL_PCD_IRQHandler(&hpcd_USB_FS);
}
