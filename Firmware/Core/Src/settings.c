// Copyright 2026 Axel Johansson
// SPDX-License-Identifier: GPL-3.0-only
//
// This file is part of AxxPD. See LICENSE for details.

/**
 * @file    settings.c
 * @brief   Flash-backed settings storage for AxxPD
 *
 * Stores settings in the last flash page of STM32G491CCT6 (256KB single-bank):
 *   Bank 1, page 127, address 0x0803F800
 *
 * Why the last page?  Firmware occupies bank 1 (and grows into bank 2 from
 * the low end), so the very last page is the least likely to be overwritten
 * by a future firmware update.  Using a fixed, well-known address also
 * avoids the need for a wear-levelling scheme.
 *
 * Write safety with USB PD EPR:
 *   Flash erase stalls the CPU for ~50-100 ms with interrupts blocked.
 *   Under EPR (>20 V), the PD stack must send KeepAlive every 500 ms or
 *   the source issues a Hard Reset (drops VBUS).  To avoid that, saves
 *   are deferred while EPR is active and only committed when the PD bus
 *   is idle — or after a 10 s forced timeout as a last resort.
 *
 * Uses hardware CRC-32 peripheral (direct register access, no HAL CRC module).
 */

#include "settings.h"
#include "stm32g4xx_hal.h"
#include <string.h>
#include <stddef.h>

/* ---------- Flash geometry ---------- */
/* STM32G491 single-bank: bank 1 = 0x0800_0000..0x0803_FFFF (256 KB, pages 0-127)
 * Each page = 2 KB.  We use the absolute last page so firmware growth from
 * the start of flash never collides with settings storage.                   */
#define SETTINGS_FLASH_ADDR   0x0803F800U   /* bank 1, page 127 start addr   */
#define SETTINGS_FLASH_PAGE   127U          /* page index within bank 1      */
#define SETTINGS_FLASH_BANK   FLASH_BANK_1

/* CRC is stored at the next 8-byte-aligned offset after Settings_t.
 * Alignment to 8 bytes is required because STM32G4 flash programming
 * operates in doubleword (64-bit) units — partial writes are not allowed. */
#define CRC_OFFSET  (((sizeof(Settings_t)) + 7U) & ~7U)

/* Total bytes to program: settings data + 4-byte CRC, rounded up to the
 * next doubleword boundary so the final HAL_FLASH_Program() is complete. */
#define TOTAL_WRITE_SIZE  (CRC_OFFSET + 8U)

/* ---------- RAM mirror ---------- */
static Settings_t settings;                   /* working copy; flash is only read at boot */
static volatile uint8_t settings_save_pending = 0;  /* 1 = save was deferred due to EPR */
static volatile uint32_t settings_save_deferred_tick = 0;  /* tick when deferral started */

/* Force-save timeout: if EPR stays active continuously for this long, we
 * save anyway.  The resulting ~100 ms CPU stall will miss one KeepAlive,
 * causing a Hard Reset + re-negotiation, but that is preferable to losing
 * settings if the device runs on EPR for hours and then loses power.      */
#define SETTINGS_DEFERRED_TIMEOUT_MS  10000U

/* Coalescing for rapid UI adjustments (INC/DEC with 12.5 Hz auto-repeat):
 * each step only marks the RAM mirror dirty; the flash write happens once
 * the user has stopped adjusting for SETTINGS_ADJUST_IDLE_MS, or after
 * SETTINGS_ADJUST_FORCE_MS of continuous adjusting as a last resort.
 * This avoids a full page erase+program (flash wear + multi-ms stall)
 * on every single button event.                                          */
static volatile uint8_t settings_adjust_dirty = 0;   /* 1 = coalesced save pending */
static volatile uint32_t settings_adjust_last_tick  = 0;  /* tick of most recent adjustment */
static volatile uint32_t settings_adjust_first_tick = 0;  /* tick when dirty period started */
#define SETTINGS_ADJUST_IDLE_MS    2000U
#define SETTINGS_ADJUST_FORCE_MS  10000U

/* Backing buffer for flash writes (settings + CRC, doubleword-aligned).
 * Must be 8-byte aligned for HAL_FLASH_Program(DOUBLEWORD, ...).         */
static uint8_t write_buf[TOTAL_WRITE_SIZE] __attribute__((aligned(8)));

/* ------------------------------------------------------------------ */
/*  Hardware CRC-32 helpers (no HAL, direct register access)          */
/* ------------------------------------------------------------------ */
static void CRC_Init(void)
{
    /* Enable CRC peripheral clock */
    RCC->AHB1ENR |= RCC_AHB1ENR_CRCEN;
    /* Small delay for clock to stabilize */
    __DSB();
}

/**
 * Compute CRC-32 over an arbitrary byte buffer using the hardware CRC unit.
 *
 * Interrupts are disabled for the entire feed sequence because the CRC
 * peripheral holds sequential state in a single data register.  If an ISR
 * (especially SysTick, which ticks the PD stack every 2 ms) were to use
 * the peripheral concurrently, it would silently corrupt the running CRC.
 * The critical section is very short (microseconds for our ~100-byte struct).
 */
static uint32_t CRC_Calculate(const void *data, uint32_t len_bytes)
{
    const uint32_t *p32 = (const uint32_t *)data;
    uint32_t words = len_bytes / 4U;
    uint32_t tail  = len_bytes % 4U;

    /* Save and disable interrupts to protect the shared CRC peripheral */
    uint32_t primask = __get_PRIMASK();
    __disable_irq();

    /* Reset CRC unit — uses default poly 0x04C11DB7, init 0xFFFFFFFF */
    CRC->CR = CRC_CR_RESET;

    /* Feed full 32-bit words via the 32-bit data register */
    for (uint32_t i = 0; i < words; i++) {
        CRC->DR = p32[i];
    }

    /* Feed remaining 1-3 bytes via 8-bit aliased access to CRC->DR.
     * The cast chain (__IO uint8_t *) lets the hardware accept byte-wide writes. */
    if (tail) {
        const uint8_t *p8 = (const uint8_t *)&p32[words];
        for (uint32_t i = 0; i < tail; i++) {
            *(__IO uint8_t *)(__IO void *)&CRC->DR = p8[i];
        }
    }

    uint32_t result = CRC->DR;
    if (!primask) __enable_irq();   /* restore only if IRQs were enabled before */

    return result;
}

/* ------------------------------------------------------------------ */
void Settings_LoadDefaults(void)
{
    memset(&settings, 0, sizeof(settings));

    settings.magic = SETTINGS_MAGIC;
    settings.layout_ver = SETTINGS_LAYOUT_VER;

    /* Mode defaults */
    settings.remember_boot    = 0;  /* NO */
    settings.power_on_boot    = 0;  /* NO — do not auto-arm output at boot */
    settings.start_locked     = 0;  /* NO — boot unlocked */
    settings.boot_selector    = 1;  /* YES */
    settings.serial_terminal  = 1;  /* YES */
    settings.splash_screen    = 1;  /* YES */

    /* Sound defaults */
    settings.buzzer_enabled   = 1;  /* YES */
    settings.startup_beep     = 1;  /* YES */

    /* Display defaults */
    settings.temp_fahrenheit  = 0;  /* Celsius */

    /* Runtime defaults */
    settings.last_voltage_mv  = 5000;
    settings.last_current_ma  = 3000;
    settings.last_used_pdo    = 1;
    settings.preset_count     = 1;

    /* Protection threshold defaults */
    settings.ocp_ma       = 5500;   /* 5.5 A */
    settings.ovp_mv       = 55000;  /* 55 V  */
    settings.opp_100mw    = 0;      /* disabled — charger enforces power limits via PD contract */
    settings.timer_seconds = 0;     /* disabled */
    settings.ah_limit_mah  = 0;     /* disabled */
    settings.wh_limit_mwh  = 0;     /* disabled */
    settings.charge_complete_ma  = 0;   /* disabled by default */
    settings.charge_complete_sec = 30;  /* 30 seconds hold time */
    settings.ocp_retry     = 2;     /* retry 3x (handles hot-plug inrush) */

    /* Calibration offsets — zero by default (no adjustment) */
    settings.cal_v_offset_uv = 0;
    settings.cal_i_offset_ua = 0;

    /* Display — graph */
    settings.graph_window = 1;  /* 10s (default) */
    settings.autoscale_current = 0;  /* NO — I-axis follows the charger max */

    /* Default preset: 5V / 3A */
    settings.presets[0].voltage_mv = 5000;
    settings.presets[0].current_ma = 3000;
    memcpy(settings.presets[0].name, "5V/3A\0\0", 8);
}

/* [FIX 2026-11-15] Per-field range check after a valid CRC. A CRC proves the
 * page is what some firmware wrote, not that every field is in range for
 * THIS firmware (older image, reuse of pad bytes, or a bug). Any field
 * outside its menu range is replaced by its default; the rest is kept. */
static void settings_sanitize(void)
{
    /* Default reference: run LoadDefaults on the mirror, keep a copy, put
     * the loaded values back. */
    Settings_t loaded = settings;
    Settings_LoadDefaults();
    Settings_t d = settings;
    settings = loaded;
#define FIX_BOOL(f)          do { if (settings.f > 1U) settings.f = d.f; } while (0)
#define FIX_MAX(f, hi)       do { if (settings.f > (hi)) settings.f = d.f; } while (0)
#define FIX_RANGE(f, lo, hi) do { if (settings.f < (lo) || settings.f > (hi)) settings.f = d.f; } while (0)
    FIX_BOOL(remember_boot);   FIX_BOOL(boot_selector);  FIX_BOOL(serial_terminal);
    FIX_BOOL(splash_screen);   FIX_BOOL(buzzer_enabled); FIX_BOOL(startup_beep);
    FIX_BOOL(temp_fahrenheit); FIX_BOOL(power_on_boot);  FIX_BOOL(start_locked);
    FIX_BOOL(autoscale_current);
    FIX_RANGE(ocp_ma, 100U, 6000U);
    FIX_RANGE(ovp_mv, 5000U, 55000U);
    FIX_MAX(opp_100mw, 2400U);
    FIX_MAX(ocp_retry, 2U);
    FIX_MAX(timer_seconds, 3600U);
    FIX_MAX(ah_limit_mah, 100000U);
    FIX_MAX(wh_limit_mwh, 500000U);
    FIX_MAX(charge_complete_ma, 5000U);
    FIX_RANGE(charge_complete_sec, 5U, 300U);
    FIX_RANGE(cal_v_offset_uv, -10000, 10000);
    FIX_RANGE(cal_i_offset_ua, -10000, 10000);
    FIX_MAX(graph_window, 3U);
    FIX_RANGE(last_voltage_mv, 3300U, 50000U);
    FIX_MAX(last_current_ma, 10000U);
#undef FIX_BOOL
#undef FIX_MAX
#undef FIX_RANGE
    /* Fields that index fixed-size arrays (unchanged policy: drop presets) */
    if (settings.preset_count > PRESET_SLOTS) settings.preset_count = 0;
    for (uint8_t i = 0; i < PRESET_SLOTS; i++) settings.presets[i].name[7] = '\0';
}

/* ------------------------------------------------------------------ */

/* Set when saved settings were found CORRUPT at boot (CRC/magic mismatch on
 * a page that was not blank) and defaults were loaded.  The UI shows a
 * one-time warning so the user knows their protection thresholds, presets
 * and calibration were reset — previously this happened silently.  A blank
 * page (first boot / mass erase, all 0xFF) loads defaults without warning. */
volatile uint8_t g_settings_reset_warning = 0;

void Settings_Init(void)
{
    CRC_Init();

    /* Copy settings from flash into the RAM mirror */
    const uint8_t *flash = (const uint8_t *)SETTINGS_FLASH_ADDR;
    memcpy(&settings, flash, sizeof(Settings_t));

    /* Distinguish a never-written page (all 0xFF) from real corruption */
    uint8_t page_blank = 1;
    for (size_t i = 0; i < sizeof(Settings_t); i++) {
        if (flash[i] != 0xFFU) { page_blank = 0; break; }
    }

    /* Read the CRC that was written alongside the settings */
    uint32_t stored_crc;
    memcpy(&stored_crc, flash + CRC_OFFSET, sizeof(uint32_t));

    /* Recompute and compare — catches both data corruption and the
     * first-boot case where flash is erased (all 0xFF). */
    uint32_t calc_crc = CRC_Calculate(&settings, sizeof(Settings_t));

    uint8_t invalid = (calc_crc != stored_crc) ? 1U : 0U;

    /* Validate magic byte — catches flash that passes CRC by coincidence
     * (e.g. a struct layout change between firmware versions). */
    if (settings.magic != SETTINGS_MAGIC) {
        invalid = 1;
    }
    /* [FIX 2026-11-15] Layout version: 0 (legacy pad byte) and the current
     * version share this layout; a newer one (firmware downgrade) does not. */
    if (settings.layout_ver > SETTINGS_LAYOUT_VER) {
        invalid = 1;
    }

    if (invalid) {
        Settings_LoadDefaults();
        if (!page_blank) {
            g_settings_reset_warning = 1;
        }
    }

    settings_sanitize();
}

/* ------------------------------------------------------------------ */
#include "axxpd_main.h"

/* Lifetime count of settings saves that failed even after the retry
 * (diagnostics). The RAM copy stays authoritative; the next boot sees
 * either the old page or a CRC-invalid page (-> defaults + warning). */
volatile uint32_t g_settings_write_errors = 0;

/* One erase + program + read-back verify pass over write_buf.
 * [FIX 2026-11-15] every HAL return is checked (incl. Unlock and the CRC
 * doubleword) and the page is compared against write_buf afterwards. */
static uint8_t settings_program_once(void)
{
    FLASH_EraseInitTypeDef erase;
    uint32_t page_error = 0;
    uint8_t ok = 1;

    if (HAL_FLASH_Unlock() != HAL_OK) return 0;

    /* Erase the settings page.  The STM32G4 flash controller can
     * return transient errors when DMA (PD PHY) or SPI (display)
     * contend on the bus, so we retry once before giving up.      */
    erase.TypeErase = FLASH_TYPEERASE_PAGES;
    erase.Banks     = SETTINGS_FLASH_BANK;
    erase.Page      = SETTINGS_FLASH_PAGE;
    erase.NbPages   = 1;
    if (HAL_FLASHEx_Erase(&erase, &page_error) != HAL_OK) {
        page_error = 0;
        if (HAL_FLASHEx_Erase(&erase, &page_error) != HAL_OK) ok = 0;
    }

    /* Program the settings data, then the CRC doubleword LAST: a partial
     * write (failure or power loss) leaves no valid CRC, so the next boot
     * loads safe defaults instead of a half-written struct. */
    if (ok) {
        const uint64_t *src = (const uint64_t *)write_buf;
        uint32_t data_dwords = CRC_OFFSET / 8U;      /* data only, no CRC */
        for (uint32_t i = 0; i < data_dwords; i++) {
            if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,
                                  SETTINGS_FLASH_ADDR + i * 8U, src[i]) != HAL_OK) {
                ok = 0;
                break;
            }
        }
        if (ok && HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,
                                    SETTINGS_FLASH_ADDR + CRC_OFFSET,
                                    src[CRC_OFFSET / 8U]) != HAL_OK) {
            ok = 0;
        }
    }

    (void)HAL_FLASH_Lock();

    /* Read-back verify. HAL_FLASHEx_Erase flushed the flash caches, so this
     * reads the array, not a stale cache line. */
    if (ok && memcmp((const void *)SETTINGS_FLASH_ADDR, write_buf, TOTAL_WRITE_SIZE) != 0) {
        ok = 0;
    }
    return ok;
}

/**
 * Perform the actual flash erase + program cycle.
 *
 * This stalls the CPU for ~50-100 ms (erase time) during which no
 * interrupts are serviced by the flash controller.  Callers must
 * ensure that the PD bus can tolerate the stall (see Settings_Save).
 * [FIX 2026-11-15] verified, with ONE full erase+program retry on failure.
 */
static void settings_do_flash_write(void)
{
    settings.layout_ver = SETTINGS_LAYOUT_VER;

    /* Build the write image in RAM: settings struct + CRC.
     * Pre-fill with 0xFF so unused padding matches erased flash. */
    memset(write_buf, 0xFF, sizeof(write_buf));
    memcpy(write_buf, &settings, sizeof(Settings_t));

    uint32_t crc = CRC_Calculate(&settings, sizeof(Settings_t));
    memcpy(write_buf + CRC_OFFSET, &crc, sizeof(uint32_t));

    if (!settings_program_once() && !settings_program_once()) {
        g_settings_write_errors++;
    }

    /* Cleared either way: a failing flash must not turn every main-loop pass
     * into another ~50 ms erase stall. */
    settings_save_pending = 0;
    settings_adjust_dirty = 0;   /* full struct just persisted — coalesced save no longer needed */
}

/**
 * Erase the settings page and nothing else.  Called from the NMI handler
 * (stm32g4xx_it.c) when a flash double-bit ECC error lands inside the
 * settings page: a torn doubleword there (power loss mid-save) faults on
 * the READ itself, so Settings_Init's CRC check never gets to run and
 * every boot would NMI-loop.  Erasing the page lets the next boot see a
 * blank page and load clean defaults instead.
 *
 * NMI-context notes: SysTick cannot preempt an NMI, so HAL timeouts make
 * no progress — this relies only on the hardware completing the page
 * erase (~25 ms, BSY always clears).  Best effort: the caller resets the
 * MCU immediately afterwards regardless of outcome, and a failed erase
 * just means the next boot lands here again and retries.
 */
void Settings_EraseSelf(void)
{
    FLASH_EraseInitTypeDef erase;
    uint32_t page_error = 0;

    erase.TypeErase = FLASH_TYPEERASE_PAGES;
    erase.Banks     = SETTINGS_FLASH_BANK;
    erase.Page      = SETTINGS_FLASH_PAGE;
    erase.NbPages   = 1;

    HAL_FLASH_Unlock();
    /* Same retry-once pattern as settings_do_flash_write: the first
     * attempt can fail on stale error flags, which the failed wait clears. */
    if (HAL_FLASHEx_Erase(&erase, &page_error) != HAL_OK) {
        page_error = 0;
        (void)HAL_FLASHEx_Erase(&erase, &page_error);
    }
    HAL_FLASH_Lock();
}

/**
 * Request a settings save.  If EPR is active the write is deferred to
 * avoid a ~100 ms CPU stall that would miss the 500 ms KeepAlive
 * deadline and trigger a Hard Reset (VBUS drop + re-negotiation).
 *
 * Deferred saves are committed later by Settings_ProcessDeferred().
 */
void Settings_Save(void)
{
    if (axxpd_is_epr_active()) {
        if (!settings_save_pending) {
            settings_save_pending = 1;
            settings_save_deferred_tick = HAL_GetTick();
        }
        return;   /* will be picked up by Settings_ProcessDeferred() */
    }
    settings_do_flash_write();
}

/**
 * Force an immediate flash write, bypassing the EPR deferral. The ~50-100 ms
 * erase stall will miss an EPR KeepAlive — only call this when that is
 * acceptable, e.g. right before a reboot (MI_SAVE_REBOOT), where deferring
 * would lose the change because the reset fires before the deferred write.
 */
void Settings_SaveImmediate(void)
{
    settings_do_flash_write();
}

/**
 * Mark the RAM mirror dirty without writing flash.  Used by rapid UI
 * adjustments (INC/DEC steps, bool toggles) so consecutive changes are
 * coalesced into a single erase+program cycle.  The actual write is
 * committed by Settings_ProcessDeferred() once the user has been idle
 * for SETTINGS_ADJUST_IDLE_MS (or after SETTINGS_ADJUST_FORCE_MS at most).
 * Note: only flash persistence is deferred — callers that must apply a
 * value to hardware immediately (OCP/OVP thresholds) do so themselves.
 */
void Settings_SaveDeferred(void)
{
    uint32_t now = HAL_GetTick();
    if (!settings_adjust_dirty) {
        settings_adjust_dirty = 1;
        settings_adjust_first_tick = now;
    }
    settings_adjust_last_tick = now;
}

/**
 * Called from the main super-loop.  Commits any deferred save when it is
 * safe to do so (EPR no longer active).  While still in EPR the write is
 * forced after 10 s to bound what an unexpected power loss can lose — but
 * only with the output OFF (see below).
 */
void Settings_ProcessDeferred(void)
{
    /* Coalesced UI adjustments: commit once the user has stopped adjusting,
     * or force the commit if they have been adjusting continuously for too
     * long.  Goes through Settings_Save() so the EPR deferral still applies. */
    if (settings_adjust_dirty) {
        uint32_t now = HAL_GetTick();
        if ((now - settings_adjust_last_tick)  >= SETTINGS_ADJUST_IDLE_MS ||
            (now - settings_adjust_first_tick) >= SETTINGS_ADJUST_FORCE_MS) {
            settings_adjust_dirty = 0;
            Settings_Save();
        }
    }

    if (!settings_save_pending) return;

    /* Best case: EPR dropped since the save was requested — write now */
    if (!axxpd_is_epr_active()) {
        settings_do_flash_write();
        return;
    }

    /* Still in EPR.  The page erase stalls the CPU for ~20-40 ms; if that
     * lands on an EPR KeepAlive exchange the source hard-resets and VBUS
     * drops to 0 V before the 5 V re-negotiation.
     * [FIX 2026-11-27] P2: never take that risk while the output is ON (or
     * in an OCP retry gap) — a live 28-48 V load would lose power because a
     * setting was saved.  The save stays pending until the output is turned
     * off or EPR exits; the RAM mirror is already current, so only a power
     * loss in that span loses the change (settings fall back to the last
     * stored page).  With the output OFF the 10 s force is kept: a hard
     * reset then costs nothing but a re-negotiation. */
    extern volatile uint8_t g_output_enabled;
    extern uint8_t Ocp_RetryPending(void);
    if (g_output_enabled || Ocp_RetryPending()) return;
    if ((HAL_GetTick() - settings_save_deferred_tick) >= SETTINGS_DEFERRED_TIMEOUT_MS) {
        settings_do_flash_write();
    }
}

/* ------------------------------------------------------------------ */
/*  Bool settings accessors                                           */
/* ------------------------------------------------------------------ */
uint8_t Settings_GetRememberBoot(void)    { return settings.remember_boot;   }
uint8_t Settings_GetPowerOnBoot(void)     { return settings.power_on_boot;   }
uint8_t Settings_GetStartLocked(void)     { return settings.start_locked;    }
uint8_t Settings_GetBootSelector(void)    { return settings.boot_selector;   }
uint8_t Settings_GetSerialTerminal(void)  { return settings.serial_terminal; }
uint8_t Settings_GetSplashScreen(void)    { return settings.splash_screen;   }
uint8_t Settings_GetBuzzerEnabled(void)   { return settings.buzzer_enabled;  }
uint8_t Settings_GetStartupBeep(void)     { return settings.startup_beep;    }
uint8_t Settings_GetTempFahrenheit(void)  { return settings.temp_fahrenheit; }
uint8_t Settings_GetGraphWindow(void)    { return settings.graph_window; }
uint8_t Settings_GetAutoscaleCurrent(void) { return settings.autoscale_current; }

/** Whitelist of byte offsets that are genuine 1-byte boolean fields.
 *  Restricting Get/SetBool to these prevents a stray fi (e.g. an offset into a
 *  multi-byte numeric field like ovp_mv or ah_limit_mah) from reading or
 *  clobbering a packed value via the generic boolean path. */
static int settings_is_bool_offset(uint8_t fi)
{
    switch (fi) {
    case offsetof(Settings_t, remember_boot):
    case offsetof(Settings_t, power_on_boot):
    case offsetof(Settings_t, start_locked):
    case offsetof(Settings_t, boot_selector):
    case offsetof(Settings_t, serial_terminal):
    case offsetof(Settings_t, splash_screen):
    case offsetof(Settings_t, temp_fahrenheit):
    case offsetof(Settings_t, autoscale_current):
    case offsetof(Settings_t, buzzer_enabled):
    case offsetof(Settings_t, startup_beep):
        return 1;
    default:
        return 0;
    }
}

/** Set a boolean field by its byte offset (fi) within Settings_t.
 *  Used by the menu system to toggle settings generically without
 *  needing a separate setter for each field. */
void Settings_SetBool(uint8_t fi, uint8_t val)
{
    if (!settings_is_bool_offset(fi)) return;
    uint8_t *base = (uint8_t *)&settings;
    base[fi] = val ? 1U : 0U;
}

/** Read a boolean field by its byte offset (fi) within Settings_t. */
uint8_t Settings_GetBool(uint8_t fi)
{
    if (!settings_is_bool_offset(fi)) return 0;
    const uint8_t *base = (const uint8_t *)&settings;
    return base[fi];
}

/* ------------------------------------------------------------------ */
/*  Runtime state                                                     */
/* ------------------------------------------------------------------ */
uint32_t Settings_GetLastVoltage(void)    { return settings.last_voltage_mv; }
uint32_t Settings_GetLastCurrent(void)    { return settings.last_current_ma; }

/** Persist last-used voltage/current so "remember boot" can restore them.
 *  Skips the flash write if values are unchanged (avoids unnecessary wear). */
void Settings_SaveLastSettings(uint32_t mv, uint32_t ma)
{
    if (settings.last_voltage_mv == mv && settings.last_current_ma == ma) return;
    settings.last_voltage_mv = mv;
    settings.last_current_ma = ma;
    Settings_Save();
}

/** Same, but through the coalesced deferred path: no flash write in the
 *  caller's context (a page erase stalls the PD tick for 20-40 ms). The write
 *  happens ~2 s after the last change via Settings_ProcessDeferred(), which
 *  keeps the EPR / output-on deferral rules. Used for live front-panel steps. */
void Settings_SetLastDeferred(uint32_t mv, uint32_t ma)
{
    if (settings.last_voltage_mv == mv && settings.last_current_ma == ma) return;
    settings.last_voltage_mv = mv;
    settings.last_current_ma = ma;
    Settings_SaveDeferred();
}


/* ------------------------------------------------------------------ */
/*  Preset accessors                                                  */
/* ------------------------------------------------------------------ */
Preset_t* Settings_GetPreset(uint8_t index)
{
    if (index >= settings.preset_count) return &settings.presets[0];
    return &settings.presets[index];
}

uint8_t Settings_PresetIsEmpty(uint8_t index)
{
    if (index >= PRESET_SLOTS) return 1;
    if (index >= settings.preset_count) return 1;
    return (settings.presets[index].voltage_mv == 0U) ? 1U : 0U;
}

void Settings_PresetSet(uint8_t index, uint32_t mv, uint32_t ma, const char *name)
{
    if (index >= PRESET_SLOTS) return;
    settings.presets[index].voltage_mv = mv;
    settings.presets[index].current_ma = ma;
    strncpy(settings.presets[index].name, name, 7);
    settings.presets[index].name[7] = '\0';
    if (index >= settings.preset_count) {
        settings.preset_count = index + 1;
    }
    Settings_Save();
}

void Settings_PresetDelete(uint8_t index)
{
    if (index >= settings.preset_count || index >= PRESET_SLOTS) return;
    /* Shift remaining presets down */
    for (uint8_t i = index; i + 1 < settings.preset_count; i++) {
        settings.presets[i] = settings.presets[i + 1];
    }
    settings.preset_count--;
    memset(&settings.presets[settings.preset_count], 0, sizeof(Preset_t));
    Settings_Save();
}

/** Erase all preset slots (Settings > System > Clear presets). */
void Settings_PresetsClear(void)
{
    memset(settings.presets, 0, sizeof(settings.presets));
    settings.preset_count = 0;
    Settings_Save();
}

/* ------------------------------------------------------------------ */
/*  Numeric protection threshold accessors                            */
/* ------------------------------------------------------------------ */
uint16_t Settings_GetOcpMa(void)       { return settings.ocp_ma;        }
uint16_t Settings_GetOvpMv(void)       { return settings.ovp_mv;        }
uint16_t Settings_GetOpp100mw(void)    { return settings.opp_100mw;     }
uint16_t Settings_GetTimerSeconds(void){ return settings.timer_seconds;  }
uint32_t Settings_GetAhLimitMah(void)  { return settings.ah_limit_mah;  }
uint32_t Settings_GetWhLimitMwh(void)  { return settings.wh_limit_mwh;  }
uint16_t Settings_GetChargeCompleteMa(void)  { return settings.charge_complete_ma; }
uint16_t Settings_GetChargeCompleteSec(void) { return settings.charge_complete_sec; }
uint8_t  Settings_GetOcpRetry(void)    { return settings.ocp_retry;     }
int16_t  Settings_GetCalVOffsetUv(void){ return settings.cal_v_offset_uv; }
int16_t  Settings_GetCalIOffsetUa(void){ return settings.cal_i_offset_ua; }

/**
 * Get the current value of a numeric menu item as a uint32.
 * Returns 0 for unknown items.
 */
uint32_t Settings_GetNumericValue(uint16_t mi)
{
    switch (mi) {
        case MI_OCP_LIMIT: return settings.ocp_ma;
        case MI_OVP_LIMIT: return settings.ovp_mv;
        case MI_OPP_LIMIT: return settings.opp_100mw;
        case MI_TIMER:     return settings.timer_seconds;
        case MI_AH_LIMIT:  return settings.ah_limit_mah;
        case MI_WH_LIMIT:  return settings.wh_limit_mwh;
        case MI_CHARGE_COMPLETE_MA: return settings.charge_complete_ma;
        case MI_CHARGE_COMPLETE_SEC: return settings.charge_complete_sec;
        case MI_OCP_RETRY:        return settings.ocp_retry;
        case MI_CAL_V:  return (uint32_t)(int32_t)settings.cal_v_offset_uv;
        case MI_CAL_I:  return (uint32_t)(int32_t)settings.cal_i_offset_ua;
        case MI_GRAPH_WINDOW:     return settings.graph_window;
        default:                  return 0;
    }
}

/**
 * Step a numeric menu value: returns v moved by delta steps, clamped (or
 * wrapped, for the enumerated items) to the item's range. Pure - nothing is
 * stored, so the settings menu can edit a working copy and commit on accept.
 *   OCP 100 mA 100..6000 | OVP 1 V 5..55 V | OPP 1 W 0..240 W (0=off)
 *   Timer 30 s 0..3600 | Ah 100 mAh 0..100 Ah | Wh 1 Wh 0..500 Wh
 *   CC thresh 50 mA 0..5 A | CC hold 5 s 5..300 | cal +-10 mV/mA in 0.1 steps
 *   OCP retry 0..2 and graph window 0..3 wrap around.
 */
int32_t Settings_NumericStep(uint16_t mi, int32_t v, int32_t delta)
{
    int32_t step = 1, lo = 0, hi;
    uint8_t wrap = 0;
    switch (mi) {
        case MI_OCP_LIMIT:           step = 100;  lo = 100;  hi = 6000;   break;
        case MI_OVP_LIMIT:           step = 1000; lo = 5000; hi = 55000;  break;
        case MI_OPP_LIMIT:           step = 10;   hi = 2400;              break;
        case MI_TIMER:               step = 30;   hi = 3600;              break;
        case MI_AH_LIMIT:            step = 100;  hi = 100000;            break;
        case MI_WH_LIMIT:            step = 1000; hi = 500000;            break;
        case MI_CHARGE_COMPLETE_MA:  step = 50;   hi = 5000;              break;
        case MI_CHARGE_COMPLETE_SEC: step = 5;    lo = 5;    hi = 300;    break;
        case MI_OCP_RETRY:           hi = 2; wrap = 1;                    break;
        case MI_GRAPH_WINDOW:        hi = 3; wrap = 1;                    break;
        case MI_CAL_V:
        case MI_CAL_I:               step = 100;  lo = -10000; hi = 10000; break;
        default:                     return v;
    }
    v += delta * step;
    if (v < lo) v = wrap ? hi : lo;
    if (v > hi) v = wrap ? lo : hi;
    return v;
}

/** Store a numeric menu value (already range-checked by Settings_NumericStep)
 *  and schedule the coalesced flash write. */
void Settings_SetNumericValue(uint16_t mi, int32_t v)
{
    switch (mi) {
        case MI_OCP_LIMIT:           settings.ocp_ma = (uint16_t)v;              break;
        case MI_OVP_LIMIT:           settings.ovp_mv = (uint16_t)v;              break;
        case MI_OPP_LIMIT:           settings.opp_100mw = (uint16_t)v;           break;
        case MI_TIMER:               settings.timer_seconds = (uint16_t)v;       break;
        case MI_AH_LIMIT:            settings.ah_limit_mah = (uint32_t)v;        break;
        case MI_WH_LIMIT:            settings.wh_limit_mwh = (uint32_t)v;        break;
        case MI_CHARGE_COMPLETE_MA:  settings.charge_complete_ma = (uint16_t)v;  break;
        case MI_CHARGE_COMPLETE_SEC: settings.charge_complete_sec = (uint16_t)v; break;
        case MI_OCP_RETRY:           settings.ocp_retry = (uint8_t)v;            break;
        case MI_GRAPH_WINDOW:        settings.graph_window = (uint8_t)v;         break;
        case MI_CAL_V:               settings.cal_v_offset_uv = (int16_t)v;      break;
        case MI_CAL_I:               settings.cal_i_offset_ua = (int16_t)v;      break;
        default:                     return;
    }
    Settings_SaveDeferred();  /* coalesce rapid changes into one flash write */
}

/** Adjust a numeric setting by delta steps (CLI and remote callers). */
void Settings_SetNumeric(uint16_t mi, int32_t delta)
{
    Settings_SetNumericValue(mi,
        Settings_NumericStep(mi, (int32_t)Settings_GetNumericValue(mi), delta));
}
