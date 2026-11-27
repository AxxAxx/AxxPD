/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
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
#include "stm32g4xx_ll_adc.h"   /* [FIX 2026-11-15] LL_ADC_REG_StartConversion */
#include "usb_device.h"
#include "board_config.h"   /* per-board hardware config: shunt value, INA310 fitted */

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "axxpd_main.h"
#include "ui.h"
#include "settings.h"
#include "ina228.h"
#include "buttons.h"
#include "buzzer.h"
#include "ntc.h"
#include "graph.h"
#include "boot_selector.h"
#include "uart.h"
#include "lcd.h"
#include "splash_logo.h"
#include "stm32g4xx_ll_ucpd.h"
#include "usbd_cdc_if.h"
#include <stdio.h>
#include <string.h>
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
ADC_HandleTypeDef hadc2;
ADC_HandleTypeDef hadc3;

COMP_HandleTypeDef hcomp1;

DAC_HandleTypeDef hdac1;

I2C_HandleTypeDef hi2c3;

SPI_HandleTypeDef hspi1;

TIM_HandleTypeDef htim8;
TIM_HandleTypeDef htim15;

UART_HandleTypeDef huart2;

/* USER CODE BEGIN PV */

/* --- Fault & output state --- */
volatile uint8_t  g_output_enabled = 0;
volatile uint8_t  g_hw_fault = 0;
volatile uint8_t  g_fault_source = FAULT_NONE;
/* Monotonic counter bumped on every new fault instance (in FaultLog_Push,
 * which every fault site calls). The UI uses it instead of a g_hw_fault
 * rising edge to decide when to (re)show the fault overlay, so a fault that
 * re-asserts within one UI frame — e.g. dismissing a fault whose cause is
 * still physically present — correctly re-displays instead of reverting to
 * the normal screen. */
volatile uint32_t g_fault_seq = 0;
volatile uint8_t  g_fault_pending_beep = 0;
volatile uint32_t g_fault_suppress_until = 0;
volatile uint8_t  g_usb_initialized = 0;

/* --- OCP retry state machine --- */
static volatile uint8_t  ocp_retry_count   = 0;    /* retries attempted so far */
static volatile uint32_t ocp_retry_tick    = 0;    /* tick when last OCP trip occurred */
static volatile uint8_t  ocp_retry_pending = 0;    /* 1 = waiting to re-enable output */
uint8_t Ocp_RetryPending(void) { return ocp_retry_pending; }   /* [FIX 2026-11-15] for the CLI self-test */
/* Retuned 2026-10-09 (was DELAY 200 / SUPPRESS 500, enable window 1000): a
 * hardware-latched LTC4368 FLT inside a suppression window is only DISCOVERED
 * when the window closes, so long windows delayed each retry until the load
 * had drained the output caps — the dead-short check then read the decayed
 * voltage and mis-latched capacitive/converter loads as shorts, eating the
 * retry budget. Short, EQUAL windows (enable == retry suppress, see
 * Output_Enable) give evenly spaced attempts, resume from the held cap
 * voltage, and keep the dead-short check reading a live value. On a true
 * short the attempts land ~150ms apart; die cooling between 250us trip
 * events is complete well within that. */
#define OCP_RETRY_DELAY_MS    30U    /* settle time after a trip before re-enable */
#define OCP_RETRY_SUPPRESS_MS 100U   /* fault-suppression window after re-enable */
/* A retry only counts as "recovered" (and resets the counter) if the output
 * survived well past one full retry cycle (delay + suppression) without
 * re-tripping.  This MUST exceed OCP_RETRY_DELAY_MS + OCP_RETRY_SUPPRESS_MS:
 * on a sustained short the next trip lands ~150ms after the previous one (right
 * when suppression lifts), so a shorter window would reset the counter every
 * cycle and retry into the short forever instead of latching off. */
#define OCP_RETRY_RESET_MS    1500U

/* --- INA310 fast-trip tier (hardware rev 1.4, LATCH mode since 2026-10-10) ----
 * The INA310 comparator + BJT gate clamp cut the pass FETs in ~1 us on a >13.2 A
 * overcurrent, autonomously. It runs in LATCH mode (INA310_RST = PA2 driven
 * HIGH): CMPOUT stays asserted and the gate stays clamped until firmware pulses
 * RST low. This makes the 1 us tier the PRIMARY breaker.
 *
 * Why latch and not transparent (design review 2026-10-10): with the 3.4 mΩ
 * shunt the LTC4368 breaker threshold (50 mV = 14.7 A) sits ABOVE the INA310
 * trip (44.9 mV = 13.2 A). A transparent clamp below a latching breaker would
 * bang-bang into a dead short forever — the LTC4368 never sees 50 mV for its
 * ~250 us filter, nothing in hardware latches, and the FETs sit in repeated
 * linear-mode pulses at full VBUS. Latch mode turns every trip into ONE bounded
 * ~1 us cut, held off until the normal OCP retry policy (with dV-progress)
 * decides to re-arm — identical recovery semantics to an LTC4368 FLT latch.
 * The transparent-mode verify-before-latch / glitch-counter logic is gone with
 * it; the cost is that an ESD-class transient now causes one ~150 ms output
 * blink (auto-recovered by the retry) instead of an invisible ride-through. */
volatile uint32_t        g_ina310_trip_count   = 0;  /* lifetime fast-trip events (diag, CLI-visible) */

/* --- dV-progress adaptive OCP retry (hardware rev 1.4) ------------------------
 * Replaces the pure "VOUT<1V => dead-short latch" heuristic with progress
 * tracking so a large capacitive load can charge across several retries (its
 * held VOUT climbs each attempt) while a genuine dead short (VOUT stuck) still
 * latches promptly. Progress is measured from a FRESH INA228 read in the
 * main-loop retry re-arm block (not the ISR). Safety invariant preserved: with
 * no measured progress the original VOUT<1V dead-short latch still fires. */
/* All four cross the ISR/main-loop boundary (written in the main-loop retry
 * monitor, read/written in ocp_handle_trip which also runs in EXTI ISR context)
 * — mark volatile to match the file convention and stay safe under inlining/LTO. */
static volatile float    g_ocp_retry_vout_prev = -1.0f;  /* VOUT before previous retry (<0 = none yet) */
static volatile uint8_t  g_ocp_noprogress      = 0;      /* consecutive retries with no VOUT gain */
static volatile uint8_t  g_ocp_allow_extra     = 0;      /* 1 = cap charging, extend retry budget */
static volatile uint16_t g_ocp_total_retries   = 0;      /* retries this output session (lifetime cap) */
#define OCP_PROGRESS_MIN_V  0.3f   /* min VOUT gain between retries to count as progress */
#define OCP_RETRY_CAP_MAX   25U    /* hard cap on retries while progressing (bounded) */
#define OCP_RETRY_LIFETIME_MAX 40U /* absolute retry ceiling per session — latch beyond this
                                    * regardless of the reset window, so a pathologically slow
                                    * retry cycle (e.g. a wedged I2C bus stretching a cycle past
                                    * OCP_RETRY_RESET_MS) can never retry into a short forever. */

/* --- Output toggle cooldown (MOSFET thermal protection) --- */
static uint32_t g_output_enable_tick = 0; /* tick of last Output_Enable() call */
#define OUTPUT_TOGGLE_COOLDOWN_MS 1500U   /* min interval between enable events */
static uint8_t    g_boot_pdo = 0;

/* "Power on at boot" — one-shot. Latched from settings at init; the main loop
 * arms the output once the PD contract (incl. EPR) has settled, then clears it.
 * Independent of "remember boot" (which only restores last V/I, no enable). */
static uint8_t    g_boot_power_on = 0;

/* "Restore last V/I" — one-shot. When set, the main loop requests the saved
 * voltage/current once the PD contract (incl. EPR negotiation) has settled, so
 * a saved EPR voltage (e.g. 48V) is applied only after EPR is up. */
static uint8_t    g_boot_restore_vi = 0;

/* Deferred EPR entry — non-blocking, runs in the main loop.
 * Phase 0: waiting for 1.5 s from boot before attempting.
 * Phase 1: EPR requested, waiting for completion (up to 2 s).
 * Phase 2: done (success or gave up). */
static uint8_t    g_epr_boot_phase   = 0;

/* Autostart (power_on_boot) abort countdown */
static volatile uint8_t g_boot_autostart_aborted = 0;  /* SELECT pressed during the window */
static uint32_t         g_boot_t0 = 0;                  /* HAL_GetTick at boot; countdown reference */

/* Fault event log (ring buffer) */
volatile FaultLog_t g_fault_log[FAULT_LOG_SIZE];
volatile uint8_t g_fault_log_head = 0;
volatile uint8_t g_fault_log_count = 0;

/* INA228 device handle + last reading */
INA228_t g_ina;
INA228_Reading_t g_ina_reading = {0};

/* Energy-screen session stats: tick of last accumulator reset + peaks
 * since then. Reset together with the INA228 charge/energy accumulators
 * via Energy_SessionReset(). */
volatile uint32_t g_session_t0 = 0;
volatile float g_peak_current_a = 0.0f;
volatile float g_peak_power_w   = 0.0f;

void Energy_SessionReset(void)
{
    g_session_t0     = HAL_GetTick();
    g_peak_current_a = 0.0f;
    g_peak_power_w   = 0.0f;
}

/* NTC temperature (updated at 2 Hz) */
volatile float g_ntc_temp = 25.0f;

/* Timer auto-shutoff state */
static volatile uint32_t timer_end_tick = 0;
static volatile uint8_t  timer_running = 0;

/* Data streaming (default 20 Hz, triggered by CLI 'stream on') */
extern volatile uint8_t  g_stream_enabled;      /* defined in ucpd_driver.cpp */
extern volatile uint32_t g_stream_interval_ms;   /* defined in ucpd_driver.cpp */
static uint32_t last_stream_ms = 0;

/* Charge-complete current-below-threshold tracker (file scope so Output_Enable can reset it) */
static uint32_t cc_low_since = 0;

/* Deferred settings save flag — set by Output_Disable_ISR(), consumed by main loop */
static volatile uint8_t g_save_on_disable = 0;

/* Timing cadence trackers */
static uint32_t last_ina_ms = 0;
static uint32_t last_ui_ms = 0;
static uint32_t last_ntc_ms = 0;
static uint32_t last_graph_sample_ms = 0;

/* INA228 sampling period */
#define INA228_SAMPLE_PERIOD_MS   10
/* UI refresh period (~30 Hz) */
#define UI_REFRESH_PERIOD_MS      33
/* NTC temperature poll period */
#define NTC_POLL_PERIOD_MS        500

/* Autostart (power_on_boot): visible abort-countdown window before arming.
 * Output arms at max(negotiation_ready, this window) — overlaps the PD/EPR
 * settle wait so it adds no time beyond the intentional abort window. */
#define AUTOSTART_COUNTDOWN_S     5U

/* Thermal protection thresholds (Celsius) */
#define THERMAL_WARN_C            60
#define THERMAL_SHUTDOWN_C        85
#define THERMAL_COOLDOWN_C        75

/* INA228 / I2C3 health + bus-recovery state.
 * The I2C bus to the INA228 can wedge — a slave holding SDA low, or the
 * peripheral latching its BUSY flag — after which every read fails and the
 * last reading would otherwise stay frozen on screen forever. (Confirmed via
 * SWD: SCL+SDA stuck low, I2C3 ISR.BUSY set, voltage frozen at last value.)
 * We detect repeated read failures, mark the reading untrusted, and recover
 * the bus (bit-bang SCL to free a stuck slave + peripheral reset). */
#define INA_FAIL_RECOVER_N        3U      /* consecutive read failures before recovery */
/* [FIX 2026-08-01] volatile: g_ina_valid is now also read from ISR context
 * (ocp_handle_trip dead-short check). Single-byte reads are atomic. */
static volatile uint8_t  g_ina_valid = 0;          /* last reading fresh & trusted */
static uint16_t          g_ina_fail  = 0;          /* consecutive read failures     */
static volatile uint32_t g_ina_recover_count = 0;  /* total bus recoveries (diag)   */

/* [FIX 2026-08-01] Dead-sensor latch: if the INA228 keeps failing even after
 * repeated bus recoveries WHILE the output is enabled, every software
 * protection layer (OPP/Ah/Wh/charge-complete + the INA ALERT OCP) is
 * silently blind. After INA_FAIL_LATCH_N consecutive recovery cycles without
 * a single good read in between, latch a sensor fault and disable the output
 * instead of running measurement-blind. One successful read resets the count.
 * The existing bus-recovery attempts are preserved — this only adds a limit. */
#define INA_FAIL_LATCH_N          5U
static uint8_t g_ina_recover_fail_cycles = 0;  /* recoveries with no good read between */

/* [FIX 2026-11-15] I5 — INA228 configuration health. g_ina_cfg_ok = 0 while
 * the chip config (SHUNT_CAL, ADC_CONFIG, SOVL) is not known-good:
 * boot init failed, or the ~1 s read-back found a mismatch (chip reset by a
 * VBUS/ESD event — the bus recovery only resets the MCU side). Each mismatch
 * re-writes the full config incl. the currently armed OCP limit (the driver
 * remembers the last INA228_SetAlertOverCurrent value — user OCP or the CLI
 * PPS CC limit) without a soft reset, so the accumulators survive. */
volatile uint8_t  g_ina_cfg_ok = 0U;
volatile uint32_t g_ina_cfg_restores = 0U;   /* diag: config re-writes after a mismatch */
#define INA_CFG_CHECK_MS   1000U
/* [FIX 2026-11-15] INA228 read split: V+I every INA228_SAMPLE_PERIOD_MS,
 * energy/charge/die-temp every INA228_SLOW_PERIOD_MS. */
#define INA228_SLOW_PERIOD_MS  100U
static uint32_t last_ina_slow_ms = 0U;

/* [FIX 2026-11-15] M4 — software-OVP / VOUT_LOST dwell trackers at file scope
 * so Output_Enable() starts every output session from a clean state (as
 * function statics they persisted across sessions). */
static uint32_t swovp_since = 0U;
static uint32_t vlost_since = 0U;
/* [FIX 2026-11-27] P5: held software-OVP reference (V), was a function static
 * that survived across output sessions (a stale high reference from the last
 * session could hold the threshold up). Reset in Output_Enable(). */
static float    swovp_ref   = 0.0f;
/* [FIX 2026-11-27] P6: OPP confirm counter (consecutive raw samples). */
static uint8_t  opp_over_n  = 0U;
#define OPP_CONFIRM_SAMPLES      8U       /* x INA228_SAMPLE_PERIOD_MS = 80 ms (matches the old 8-sample average) */
/* [FIX 2026-11-27] P1: set around an Output_Disable() that must not store the
 * present contract as the "last V/I" boot-restore value. */
static uint8_t  s_skip_last_save = 0U;
static float    s_vlost_nv_prev = 0.0f;   /* last seen contract voltage */
static uint32_t s_vlost_nv_tick = 0U;     /* tick it last changed */
#define VOUT_CONTRACT_SETTLE_MS  1000U    /* > tSrcTransition + PPS/AVS/fixed ramp */

/* [FIX 2026-08-01] Fault code for a dead INA228 sensor. Continues the FAULT_*
 * list in main.h (12 = next free value); defined locally because this fix pass
 * only touches main.c. Safe for the decoders: both ui.c and cli.cpp use
 * if/else chains that fall through to "Unknown" for codes they don't know. */
#ifndef FAULT_INA_SENSOR
#define FAULT_INA_SENSOR          12
#endif

/* [FIX 2026-08-01] Contract-relative software OVP sustain time. The overshoot
 * must persist continuously this long before latching. Long enough to never
 * fire on a legitimate PD/EPR transition; short enough to catch a real
 * sustained charger overshoot.
 * [FIX 2026-08-02] NOTE: the sustain time alone does NOT cover a user voltage
 * DOWN-step with no load — the bleed is OFF while the output is enabled and
 * the LTC4368 blocks reverse current, so the output caps self-discharge
 * through ~1 MΩ (tau ~50 s), parking above the new contract far longer than
 * 1 s. That case is handled by the down-step reference hold in the OVP check
 * itself (see swovp_ref below). */
#define OVP_SW_SUSTAIN_MS         1000U

/* [FIX 2026-10-30] "Output collapsed while ON" watchdog sustain times. With the
 * output enabled, no OCP retry in progress, on a FIXED contract, and current pinned
 * near the contract max, a sustained collapse of measured VOUT below the contract
 * latches FAULT_VOUT_LOST. Two roles: (a) defense-in-depth backstop for a hardware
 * trip (e.g. the LTC4368 breaker latch) whose brief FLT pulse the edge-triggered
 * EXTI missed, and (b) overload annunciation when the charger is in CC-fold (the
 * load exceeds its rating -> VBUS sags). Depth-graded dwell (advisor-reviewed
 * 2026-10-30, reconciled with review): the dwell is selected by the fault's
 * ambiguity, not depth alone. An UNAMBIGUOUS dead-open (VOUT <25% AND ~no current —
 * nothing to confuse it with) latches FAST; anything still carrying current (a
 * surgey/overload transient that may yet recover) waits the longer dwell. INA228 is
 * polled ~every 10 ms, so FAST=30 ms is ~3 samples. Every voltage step opens a 2 s
 * suppression window, so these dwells don't fight inrush/step transients. NOTE: a
 * full VBUS->0 hard reset browns out the MCU before any sample is taken — that case
 * is NOT catchable in firmware (needs an LM5166-VIN hold-up cap, board spin). */
#define VOUT_COLLAPSE_MS          200U   /* collapse still carrying current (overload/surge) */
#define VOUT_COLLAPSE_FAST_MS      30U   /* unambiguous dead-open (<25% & ~no current) */
#define VOUT_OPEN_A               0.10f  /* below this the output path is effectively open */

/* [FIX 2026-08-01] Reset-cause capture + abnormal-reboot autostart safety.
 * g_reset_cause holds the RCC->CSR reset flags (RCC_CSR_xxxRSTF bits) captured
 * at the very top of main() before they are cleared via RMVF. Non-static so
 * cli.cpp can `extern uint32_t g_reset_cause;` for a diagnostics query. */
uint32_t g_reset_cause = 0U;
/* [FIX 2026-11-15] CPU-fault handlers and Error_Handler now reset via
 * NVIC_SystemReset (SFTRSTF), not the IWDG, so a bare BOR|IWDG mask missed
 * every crash reset. A software reset counts as abnormal only when the crash
 * breadcrumb (DIAG_STAGE_CRASH_BIT) says it came from a fault/error handler —
 * deliberate reboots (menu Save&Reboot, CLI reboot, fwup) stay normal. */
#define RESET_CAUSE_ABNORMAL  (RCC_CSR_BORRSTF | RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF)
static uint8_t  g_diag_prev_stage = 0U;   /* last stage reached by the previous boot */
static uint8_t  g_diag_prev_crash = 0U;   /* previous boot ended in a fault/error handler */
/* "Output was enabled" breadcrumb that must survive a system reset: TAMP
 * backup register BKP4R. Backup-domain registers are untouched by the startup
 * code and by every system reset source (IWDG/BOR/SFT/PIN); they only clear
 * when VDD fully drains — in which case the suppression simply doesn't
 * trigger, which is the safe direction. BKP4R rather than BKP0R to stay clear
 * of any (current or future) bootloader use of the low registers. Requires
 * backup-domain write access (DBP), enabled once at boot and left on.
 * Set in Output_Enable(), cleared in Output_Disable()/Output_Disable_ISR(). */
#define BKP_OUTPUT_ON_REG     (TAMP->BKP4R)
#define BKP_OUTPUT_ON_MAGIC   0xB002C0DEu
static uint8_t g_autostart_suppressed = 0;  /* 1 = power_on_boot skipped this boot */

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_DMA_Init(void);
static void MX_UCPD1_Init(void);
static void MX_ADC2_Init(void);
static void MX_ADC3_Init(void);
static void MX_I2C3_Init(void);
static void MX_SPI1_Init(void);
static void MX_TIM15_Init(void);
static void MX_USART2_UART_Init(void);
static void MX_COMP1_Init(void);
static void MX_TIM8_Init(void);
static void MX_DAC1_Init(void);
/* USER CODE BEGIN PFP */
static void I2C3_BusRecover(void);
static void ocp_handle_trip(uint8_t fault_source);  /* rev 1.4: called from EXTI + main loop */
static void comp_ovp_arm(void);                     /* COMP1 OVP confirm-before-latch */
static void tpd_flt_arm(void);                      /* TPD4S480 FLT confirm-before-latch */
static void ina_alert_arm(void);                    /* INA228 ALERT confirm-before-trip */
static volatile uint32_t g_comp_ovp_pending_tick;   /* tentative defs — see confirm-before-latch */
static volatile uint32_t g_tpd_flt_pending_tick;
static volatile uint32_t g_ina_alert_pending_tick;
static void OVP_RefreshHw(void);                   /* COMP1/DAC1 ESD self-heal */
void OVP_SaveCompConfig(void);

/* (rev 1.4 latch mode) Release the INA310's latched CMPOUT / gate clamp by
 * pulsing RST low, then return to latch mode. Call ONLY while the output is
 * held off by SHDN (retry re-arm, Output_Enable) — releasing the clamp is what
 * re-permits conduction. No-op on pre-1.4 boards. */
static inline void ina310_clear_latch(void) {
#if AXXPD_HW_REV14
    HAL_GPIO_WritePin(INA310_RST_GPIO_Port, INA310_RST_Pin, GPIO_PIN_RESET);
    for (volatile uint32_t i = 0; i < 1000U; i++) { __NOP(); }  /* ~>10 us at 128 MHz */
    HAL_GPIO_WritePin(INA310_RST_GPIO_Port, INA310_RST_Pin, GPIO_PIN_SET);
#endif
}
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/* ~5 us busy-wait for the I2C bus-recovery bit-bang. Exact timing is not
 * critical; anything in the 1-10 us range frees a stuck slave. */
static void i2c_recover_delay(void)
{
    for (volatile uint32_t c = 0U; c < (SystemCoreClock / 200000U); c++) { __NOP(); }
}

/* Recover a wedged I2C3 bus (INA228 @ PA8=SCL / PC11=SDA). Bit-bangs up to 9
 * SCL pulses to flush a slave holding SDA low, issues a STOP, then hard-resets
 * and re-inits the peripheral to clear a latched BUSY flag. Does NOT touch the
 * INA228 config, so the energy/charge accumulators are preserved. */
static void I2C3_BusRecover(void)
{
    GPIO_InitTypeDef gp = {0};

    __HAL_I2C_DISABLE(&hi2c3);

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    gp.Mode  = GPIO_MODE_OUTPUT_OD;
    gp.Pull  = GPIO_PULLUP;
    gp.Speed = GPIO_SPEED_FREQ_LOW;
    gp.Pin   = GPIO_PIN_8;   HAL_GPIO_Init(GPIOA, &gp);   /* SCL = PA8  */
    gp.Pin   = GPIO_PIN_11;  HAL_GPIO_Init(GPIOC, &gp);   /* SDA = PC11 */
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_8,  GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_11, GPIO_PIN_SET);
    i2c_recover_delay();

    /* Clock SCL until the slave releases SDA (max 9 pulses = one byte + ACK). */
    for (uint8_t i = 0U; i < 9U; i++) {
        if (HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_11) == GPIO_PIN_SET) break;
        HAL_GPIO_WritePin(GPIOA, GPIO_PIN_8, GPIO_PIN_RESET);
        i2c_recover_delay();
        HAL_GPIO_WritePin(GPIOA, GPIO_PIN_8, GPIO_PIN_SET);
        i2c_recover_delay();
    }

    /* STOP condition: SDA low while SCL high, then SDA released high. */
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_11, GPIO_PIN_RESET);
    i2c_recover_delay();
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_8,  GPIO_PIN_SET);
    i2c_recover_delay();
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_11, GPIO_PIN_SET);
    i2c_recover_delay();

    /* Clear the latched BUSY flag and restore normal AF operation. */
    __HAL_RCC_I2C3_FORCE_RESET();
    __HAL_RCC_I2C3_RELEASE_RESET();
    /* [FIX 2026-08-02] HAL_I2C_Init() only runs HAL_I2C_MspInit() (which puts
     * PA8/PC11 back into their I2C3 AF) when the handle state is
     * HAL_I2C_STATE_RESET — after the boot-time init it is READY, so a bare
     * MX_I2C3_Init() here left the pins parked as the bit-bang GPIOs
     * configured above. DeInit first so MspInit genuinely re-runs. */
    HAL_I2C_DeInit(&hi2c3);
    MX_I2C3_Init();                 /* state is RESET now -> MspInit restores the AF pins */
}

/* --- Autostart countdown (power_on_boot) accessors, used by the UI --- */

/* 1 while the boot auto power-on is still pending (counting down / waiting for
 * the contract), 0 once it has armed, been aborted, or was never enabled. */
uint8_t Boot_AutostartPending(void)
{
    return (g_boot_power_on && !g_output_enabled && !g_boot_autostart_aborted) ? 1U : 0U;
}

/* Whole seconds left in the countdown (ceil). 0 means the count is done and we
 * are in the post-countdown "waiting for the PD/EPR contract" state. */
int Boot_AutostartSecsRemaining(void)
{
    uint32_t total   = AUTOSTART_COUNTDOWN_S * 1000U;
    uint32_t elapsed = (uint32_t)(HAL_GetTick() - g_boot_t0);
    if (elapsed >= total) return 0;
    return (int)((total - elapsed + 999U) / 1000U);
}

/* Cancel autostart for this boot only (output never arms; setting unchanged). */
void Boot_AutostartAbort(void)
{
    g_boot_autostart_aborted = 1;
    g_boot_power_on = 0;
}

/* Returns 1 if the charger currently OFFERS the saved voltage — a matching
 * Fixed PDO (±250 mV) or a voltage within a PPS/AVS range — scanning both the
 * SPR and EPR source-cap lists. EPR fixed PDOs (e.g. 48V) only appear here once
 * EPR mode is active and the source has re-advertised its caps, so this is
 * polled until it becomes true (or we time out). */
static uint8_t boot_restore_supported(void)
{
    uint32_t lv = Settings_GetLastVoltage();
    uint32_t pdos[14];
    for (int pass = 0; pass < 2; pass++) {
        uint8_t n = (pass == 0) ? axxpd_get_src_pdos(pdos, 14)
                                : axxpd_get_epr_src_pdos(pdos, 14);
        for (uint8_t i = 0U; i < n; i++) {
            uint32_t pdo = pdos[i];
            if (pdo == 0U) continue;
            uint32_t type = (pdo >> 30) & 0x3U;
            uint32_t sub  = (pdo >> 28) & 0x3U;
            if (type == 0U) {                                   /* Fixed */
                uint32_t mv = ((pdo >> 10) & 0x3FFU) * 50U;
                if (lv + 250U >= mv && lv <= mv + 250U) return 1U;
            } else if (type == 3U && sub == 0U) {               /* PPS APDO */
                uint32_t lo = ((pdo >> 8) & 0xFFU) * 100U;
                uint32_t hi = ((pdo >> 17) & 0xFFU) * 100U;
                if (lv >= lo && lv <= hi) return 1U;
            } else if (type == 3U && sub == 1U) {               /* AVS APDO */
                uint32_t lo = ((pdo >> 8) & 0xFFU) * 100U;
                uint32_t hi = ((pdo >> 17) & 0x1FFU) * 100U;
                if (lo < 15000U) lo = 15000U;
                if (lv >= lo && lv <= hi) return 1U;
            }
        }
    }
    return 0U;
}

/* Request the LOWEST fixed PDO (per USB-PD always at least 5V vSafe5V). Used as
 * the fallback when the charger doesn't offer the saved voltage. */
static void boot_restore_lowest(void)
{
    uint32_t pdos[14];
    uint8_t  n = axxpd_get_src_pdos(pdos, 14);
    uint32_t lowest_mv = 0U, lowest_ma = 0U;
    for (uint8_t i = 0U; i < n; i++) {
        uint32_t pdo = pdos[i];
        if (pdo == 0U) continue;
        if (((pdo >> 30) & 0x3U) == 0U) {                       /* Fixed */
            uint32_t mv = ((pdo >> 10) & 0x3FFU) * 50U;
            uint32_t ma = ((pdo >>  0) & 0x3FFU) * 10U;
            if (lowest_mv == 0U || mv < lowest_mv) { lowest_mv = mv; lowest_ma = ma; }
        }
    }
    if (lowest_mv >= 3300U) axxpd_request_voltage(lowest_mv, lowest_ma);
}

/* ---------------------------------------------------------------------------
 * [FIX 2026-11-15] IWDG start (5.0 s). Called right after HAL_Init().
 * ---------------------------------------------------------------------------*/
static void iwdg_start(void)
{
    /* [FIX 2026-11-15 review] RM0440 order: start (also starts LSI), unlock,
     * program, wait for the LSI-domain update (bounded), then reload so the
     * very first period is the programmed 5 s (the bootloader may have left
     * the IWDG running with its own 32 s config). */
    IWDG->KR  = 0xCCCCU;   /* start */
    IWDG->KR  = 0x5555U;   /* unlock */
    IWDG->PR  = 4U;        /* /64 prescaler */
    IWDG->RLR = 2500U;     /* 2500 * (64/32000) = 5.0 s */
    for (uint32_t i = 0U; i < 200000U && IWDG->SR != 0U; i++) { __NOP(); }
    IWDG->KR  = 0xAAAAU;   /* reload with the new RLR */
}

/* ---------------------------------------------------------------------------
 * [FIX 2026-11-15] Diagnostics breadcrumb (TAMP backup registers, main.h).
 * ---------------------------------------------------------------------------*/
void Diag_SetStage(uint8_t stage)
{
    if (DIAG_BKP_MAGIC_REG != DIAG_BKP_MAGIC) return;
    DIAG_BKP_STAGE_REG = (DIAG_BKP_STAGE_REG & ~0xFFU) | stage;
}

int Diag_Format(char *buf, int len)
{
    if (buf == NULL || len <= 0) return 0;
    static const struct { uint32_t bit; const char *name; } k_rst[] = {
        { RCC_CSR_BORRSTF,  "BOR"  }, { RCC_CSR_IWDGRSTF, "IWDG" },
        { RCC_CSR_WWDGRSTF, "WWDG" }, { RCC_CSR_SFTRSTF,  "SFT"  },
        { RCC_CSR_PINRSTF,  "PIN"  }, { RCC_CSR_LPWRRSTF, "LPWR" },
        { RCC_CSR_OBLRSTF,  "OBL"  },
    };
    char rst[40];
    int rn = 0;
    rst[0] = '\0';
    for (unsigned i = 0U; i < sizeof(k_rst) / sizeof(k_rst[0]); i++) {
        if ((g_reset_cause & k_rst[i].bit) != 0U && rn < (int)sizeof(rst) - 6) {
            rn += snprintf(&rst[rn], sizeof(rst) - (size_t)rn, "%s%s",
                           rn ? "+" : "", k_rst[i].name);
        }
    }
    if (rn == 0) snprintf(rst, sizeof(rst), "none");
    uint8_t  valid  = (DIAG_BKP_MAGIC_REG == DIAG_BKP_MAGIC) ? 1U : 0U;
    uint32_t freg   = valid ? DIAG_BKP_FAULT_REG : 0U;
    uint32_t nmireg = valid ? DIAG_BKP_NMI_REG : 0U;
    int n = snprintf(buf, (size_t)len,
                     "rst=%s%s boots=%lu stage=%u fault=%lu nfault=%lu "
                     "fault_pc=0x%08lX lr=0x%08lX cfsr=0x%08lX hfsr=0x%08lX "
                     "bl_mbox=%lu ecc_set=%lu vin=%ld",
                     rst, g_diag_prev_crash ? "(crash)" : "",
                     (unsigned long)(valid ? DIAG_BKP_BOOTS_REG : 0U),
                     (unsigned)g_diag_prev_stage,
                     (unsigned long)(freg >> 24), (unsigned long)(freg & 0x00FFFFFFU),
                     (unsigned long)(valid ? DIAG_BKP_PC_REG : 0U),
                     (unsigned long)(valid ? DIAG_BKP_LR_REG : 0U),
                     (unsigned long)(valid ? DIAG_BKP_CFSR_REG : 0U),
                     (unsigned long)(valid ? DIAG_BKP_HFSR_REG : 0U),
                     (unsigned long)(nmireg & 0xFFFFU), (unsigned long)(nmireg >> 16),
                     (long)(int32_t)Vbus_InputMv());   /* -1 = ADC not running */
    if (n < 0) return 0;
    return (n >= len) ? (len - 1) : n;
}

/* ---------------------------------------------------------------------------
 * [FIX 2026-11-15] Charger-side VBUS from V_SENSE (PB1) via ADC3, which runs
 * in continuous conversion from init (MX_ADC3_Init USER CODE 2). PB1 also
 * feeds COMP1_INP: on the G4 an analog-mode pad can be connected to several
 * analog inputs at once (RM0440 GPIO "analog configuration" — the ADC channel
 * switch and the COMP input are independent); the same channel converted
 * back-to-back leaves the S/H cap at the pin voltage, so sampling causes no
 * meaningful kickback on the comparator node. Reading DR is non-blocking and
 * side-effect free for this purpose (overrun mode = overwrite), so this is
 * safe from SysTick/ISR context.
 * ---------------------------------------------------------------------------*/
static volatile uint8_t s_vbus_adc_running = 0U;

uint32_t Vbus_InputMv(void)
{
    if (!s_vbus_adc_running) return 0xFFFFFFFFU;
    uint32_t raw = ADC3->DR & 0xFFFU;
    /* mV = raw/4095 * 3300 mV / (2.2/102.2) — VDDA = 3.3 V (same reference
     * assumption as OVP_SetThreshold). */
    return (uint32_t)(((uint64_t)raw * 3300U * 1022U) / (4095U * 22U));
}

/* ---------------------------------------------------------------------------
 * [FIX 2026-11-15] Fault latch helpers — the single owner of the
 * "g_hw_fault=1; g_fault_source=X; Output_Disable[_ISR](); beep; log" pattern.
 *   fault_latch()     — main-loop context (full Output_Disable incl. the
 *                       deferred last-V/I save).
 *   fault_latch_isr() — ISR/SysTick context (Output_Disable_ISR: GPIO only).
 * ---------------------------------------------------------------------------*/
static uint16_t meas_mv(void)
{
    float v = g_ina_reading.voltage_v * 1000.0f;
    return (v > 0.0f) ? (uint16_t)((v < 65535.0f) ? v : 65535.0f) : 0U;
}

static uint16_t meas_ma(void)
{
    float a = g_ina_reading.current_a * 1000.0f;
    return (a > 0.0f) ? (uint16_t)((a < 65535.0f) ? a : 65535.0f) : 0U;
}

static void fault_latch(uint8_t source, uint16_t mv, uint16_t ma)
{
    /* First cause wins: several software checks run in one pass and used to
     * overwrite each other's source and log the same event twice. */
    uint32_t primask = __get_PRIMASK();
    __disable_irq();                       /* atomic test-and-set vs fault ISRs */
    uint8_t already = g_hw_fault;
    if (!already) { g_hw_fault = 1; g_fault_source = source; }
    __set_PRIMASK(primask);
    if (already) { if (g_output_enabled) Output_Disable(); return; }
    Output_Disable();
    g_fault_pending_beep = 1;
    FaultLog_Push(source, mv, ma);
}

static void fault_latch_isr(uint8_t source, uint16_t mv, uint16_t ma)
{
    if (g_hw_fault) { Output_Disable_ISR(); return; }   /* first cause wins (callers run masked / at fault-ISR priority) */
    g_hw_fault = 1;
    g_fault_source = source;
    Output_Disable_ISR();
    g_fault_pending_beep = 1;
    FaultLog_Push(source, mv, ma);
}

/* ---------------------------------------------------------------------------
 * [FIX 2026-11-15] F4 — boot-selector PDO request, verified and retried.
 * ---------------------------------------------------------------------------*/
#define BOOTREQ_TRIES      3U      /* total attempts */
#define BOOTREQ_RETRY_MS   700U    /* per attempt -> ~2.1 s window */
static uint8_t  s_bootreq_state = 0U;   /* 0 = none, 1 = verifying, 2 = finished */
static uint8_t  s_bootreq_tries = 0U;
static uint8_t  s_bootreq_epr   = 0U;   /* pick needs EPR mode (>20 V fixed / EPR AVS) */
static uint32_t s_bootreq_mv = 0U, s_bootreq_ma = 0U, s_bootreq_t = 0U;

static uint8_t boot_request_pending(void) { return (s_bootreq_state == 1U) ? 1U : 0U; }

/* Any user-initiated voltage change ends the boot verification so the retry
 * can never override the user's newer choice. */
static uint8_t  s_bootreq_user_cancel = 0U;
static uint32_t s_bootreq_holdoff = 0U;
void Boot_PdoRequestCancel(void) { s_bootreq_user_cancel = 1U; if (s_bootreq_state == 1U) s_bootreq_state = 2U; }

/* Re-check the boot pick after auto-EPR (unless the user changed voltage since). */
static void boot_request_reverify(uint32_t now) {
    if (s_bootreq_state == 2U && !s_bootreq_user_cancel && s_bootreq_mv >= 3300U) {
        s_bootreq_state = 1U;
        s_bootreq_tries = 1U;     /* verify first; re-issue only if it drifted */
        s_bootreq_t     = now;
        s_bootreq_holdoff = now + 2500U;   /* let the EPR entry (and any soft reset) finish */
    }
}

static void boot_request_issue(void)
{
    if (s_bootreq_epr && !axxpd_is_epr_active()) axxpd_enable_epr();
    axxpd_request_voltage(s_bootreq_mv, s_bootreq_ma);
}

static void boot_request_service(uint32_t now)
{
    if (g_boot_pdo > 0U) {                       /* first pass after the selector */
        g_boot_pdo = 0U;
        uint32_t pdo  = BootSelector_GetSelectedPdo();
        uint32_t type = (pdo >> 30U) & 0x3U;
        uint32_t sub  = (pdo >> 28U) & 0x3U;
        s_bootreq_mv = 0U; s_bootreq_ma = 0U; s_bootreq_epr = 0U;
        if (pdo == 0U) return;
        if (type == 0U) {                                    /* Fixed */
            s_bootreq_mv = ((pdo >> 10U) & 0x3FFU) * 50U;
            s_bootreq_ma = ((pdo >>  0U) & 0x3FFU) * 10U;
            s_bootreq_epr = (s_bootreq_mv > 20000U) ? 1U : 0U;
        } else if (type == 3U && sub == 0U) {                /* PPS: max V/I */
            s_bootreq_mv = ((pdo >> 17U) & 0xFFU) * 100U;
            s_bootreq_ma = ((pdo >>  0U) & 0x7FU) * 50U;
        } else if (type == 3U && sub == 1U) {                /* EPR AVS: max V */
            s_bootreq_mv = ((pdo >> 17U) & 0x1FFU) * 100U;
            s_bootreq_epr = 1U;
        }
        if (s_bootreq_mv < 3300U) return;
        s_bootreq_state = 1U;
        s_bootreq_tries = 1U;
        s_bootreq_t     = now;
        s_bootreq_holdoff = now;
        boot_request_issue();
        return;
    }
    if (s_bootreq_state != 1U) return;
    if ((int32_t)(now - s_bootreq_holdoff) < 0) return;   /* reverify hold-off */

    if (axxpd_get_active_pdo_index() > 0U) {
        uint32_t nv  = (uint32_t)(axxpd_get_negotiated_v() * 1000.0f + 0.5f);
        uint32_t tol = s_bootreq_mv / 20U;
        if (tol < 300U) tol = 300U;
        if (nv + tol >= s_bootreq_mv && nv <= s_bootreq_mv + tol) {
            s_bootreq_state = 2U;                 /* contract reached the pick */
            return;
        }
    }
    if ((uint32_t)(now - s_bootreq_t) < BOOTREQ_RETRY_MS) return;
    if (s_bootreq_tries < BOOTREQ_TRIES) {
        s_bootreq_tries++;
        s_bootreq_t = now;
        boot_request_issue();
        return;
    }
    s_bootreq_state = 2U;
    {
        static char msg[32];
        uint32_t nv = (uint32_t)(axxpd_get_negotiated_v() * 1000.0f + 0.5f);
        snprintf(msg, sizeof(msg), "Request failed - %lu.%luV",
                 (unsigned long)(nv / 1000U), (unsigned long)((nv % 1000U) / 100U));
        UI_FlashMessage(msg, 6000U);
    }
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* [FIX 2026-08-01] Reset-cause capture — must run before anything can
   * clear the flags. Decode-and-clear: g_reset_cause keeps the raw
   * RCC_CSR_xxxRSTF bits (BOR/IWDG/SFT/PIN/WWDG/LPWR/OBL) for later CLI
   * diagnostics; RMVF clears them so the next boot sees only its own cause. */
  g_reset_cause = RCC->CSR & (RCC_CSR_LPWRRSTF | RCC_CSR_WWDGRSTF |
                              RCC_CSR_IWDGRSTF | RCC_CSR_SFTRSTF  |
                              RCC_CSR_BORRSTF  | RCC_CSR_PINRSTF  |
                              RCC_CSR_OBLRSTF);
  SET_BIT(RCC->CSR, RCC_CSR_RMVF);

  /* [FIX 2026-08-01] Backup-domain access for the output-on breadcrumb
   * (BKP_OUTPUT_ON_REG). Enabled once here and intentionally left on so
   * Output_Enable/Disable can write the register at runtime. If the last
   * reset was abnormal (brownout / watchdog) AND the output was enabled when
   * it happened, suppress the power_on_boot autostart exactly once this boot
   * so a persistent output short can't loop reboot→autostart→short→reboot. */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_RCC_RTCAPB_CLK_ENABLE();
  HAL_PWR_EnableBkUpAccess();
  /* [FIX 2026-11-15] Diagnostics breadcrumb (see main.h DIAG_BKP_*): validate
   * the backup block, latch the previous boot's last stage + crash flag, bump
   * the boot counter. Register writes only — no GPIO sampling, ~µs. */
  if (DIAG_BKP_MAGIC_REG != DIAG_BKP_MAGIC) {
      DIAG_BKP_BOOTS_REG = 0U; DIAG_BKP_STAGE_REG = 0U;
      DIAG_BKP_PC_REG = 0U; DIAG_BKP_LR_REG = 0U;
      DIAG_BKP_CFSR_REG = 0U; DIAG_BKP_HFSR_REG = 0U;
      DIAG_BKP_FAULT_REG = 0U; DIAG_BKP_NMI_REG = 0U;
      DIAG_BKP_MAGIC_REG = DIAG_BKP_MAGIC;
  }
  {
      uint32_t st = DIAG_BKP_STAGE_REG;
      g_diag_prev_stage = (uint8_t)(st & 0xFFU);
      g_diag_prev_crash = ((st & DIAG_STAGE_CRASH_BIT) != 0U) ? 1U : 0U;
      DIAG_BKP_BOOTS_REG = DIAG_BKP_BOOTS_REG + 1U;
      DIAG_BKP_STAGE_REG = DIAG_STAGE_PRE_PD;   /* also clears the crash bit */
  }
  {
      uint8_t abnormal = ((g_reset_cause & RESET_CAUSE_ABNORMAL) != 0U) ||
                         ((g_reset_cause & RCC_CSR_SFTRSTF) != 0U && g_diag_prev_crash);
      if (abnormal && BKP_OUTPUT_ON_REG == BKP_OUTPUT_ON_MAGIC) {
          g_autostart_suppressed = 1;
      }
  }
  BKP_OUTPUT_ON_REG = 0U;   /* consume the breadcrumb (one-shot) */

  /* USER CODE END 1 */

  HAL_Init();

  /* USER CODE BEGIN Init */
  /* [FIX 2026-11-15] Start the IWDG at the very top (was: only after the boot
   * selector + settle loop, leaving the whole boot unguarded). Every
   * pre-main-loop wait is bounded far below the 5 s timeout: phase-1 PD loop
   * 1 s, INA228/I2C 50 ms timeouts, LCD init ~0.2 s, boot-selector caps wait
   * 15 s but refreshes the IWDG every pass (~5 ms), settle loop 500 ms with
   * refresh. Four register writes — no boot-time cost. */
  iwdg_start();
  /* USER CODE END Init */

  /* USER CODE BEGIN SysInit */
  /* USER CODE END SysInit */

  /* === PHASE 1: Boot at 16MHz HSI — negotiate PD contract ===
   * LM5166 soft-start inrush (~825mA peak) can trip charger pre-contract
   * current limit. Boot at 16MHz to minimize MCU load during this window. */
  MX_GPIO_Init();
  MX_DMA_Init();
  MX_UCPD1_Init();

  axxpd_init();
  {
      uint32_t t0 = HAL_GetTick();
      while ((HAL_GetTick() - t0) < 1000) {
          axxpd_run();
          if (axxpd_get_active_pdo_index() > 0 && (HAL_GetTick() - t0) >= 150)
              break;
      }
  }
  Diag_SetStage(DIAG_STAGE_PD_DONE);
  IWDG->KR = 0xAAAAU;

  /* [FIX 2026-11-21] fwup requested while in EPR mode (cli.cpp do_fwup):
   * still at 16 MHz with no USB/LCD/selector, so the host sees no app port.
   * The source hard-resets the lost EPR session (PC data port keeps the board
   * powered via D5); wait for a plain 5 V SPR contract that holds for 1 s, then
   * enter the bootloader. EPR auto-entry stays disabled (axxpd_init). If that
   * never happens within 15 s, fall through to a normal boot. */
  if (FWUP_BKP_REG == FWUP_BKP_MAGIC) {
      FWUP_BKP_REG = 0U;   /* one-shot */
      uint32_t t0 = HAL_GetTick(), ok_since = 0U;
      while ((HAL_GetTick() - t0) < 15000U) {
          IWDG->KR = 0xAAAAU;
          axxpd_run();
          uint32_t now = HAL_GetTick();
          if (axxpd_get_active_pdo_index() == 0U || axxpd_is_epr_active() ||
              axxpd_get_negotiated_v() > 5.5f) {
              ok_since = 0U;
          } else if (ok_since == 0U) {
              ok_since = now ? now : 1U;
          } else if ((now - ok_since) >= 1000U) {
              cli_enter_bootloader();   /* does not return */
          }
      }
  }

  /* === PHASE 2: Switch to 128MHz (APB1=16MHz keeps UCPD timing correct) === */
  SystemClock_Config();
  HAL_PWREx_DisableUCPDDeadBattery();

  MX_ADC2_Init();
  MX_ADC3_Init();
  MX_I2C3_Init();
  MX_SPI1_Init();
  MX_TIM15_Init();
  MX_USART2_UART_Init();
  MX_USB_Device_Init();
  MX_COMP1_Init();
  MX_TIM8_Init();
  MX_DAC1_Init();
  /* USER CODE BEGIN 2 */
  Diag_SetStage(DIAG_STAGE_CLOCK);

  /* [FIX 2026-11-15] PA1 (LTC4368 SHDN) back to a plain push-pull GPIO.
   * MX_TIM15_Init()'s MspPostInit left it in TIM15_CH1N alternate function
   * (PA1 history: was PWM-driven) — TIM15 is never started, so the pin was
   * undriven (external pull-down only) and BSRR/BRR writes (fault handlers,
   * OCP retry, Output_Disable_ISR) had no effect until the first
   * Output_Enable/Disable re-init. ODR is still LOW from MX_GPIO_Init, so the
   * pin comes back driving SHDN low = output off. Output_Enable/Disable now
   * only write the pin. */
  {
      GPIO_InitTypeDef gpio = {0};
      HAL_GPIO_WritePin(LTC4368_SHDN_GPIO_Port, LTC4368_SHDN_Pin, GPIO_PIN_RESET);
      gpio.Pin   = LTC4368_SHDN_Pin;
      gpio.Mode  = GPIO_MODE_OUTPUT_PP;
      gpio.Pull  = GPIO_NOPULL;
      gpio.Speed = GPIO_SPEED_FREQ_LOW;
      HAL_GPIO_Init(LTC4368_SHDN_GPIO_Port, &gpio);
  }

  /* --- Settings (load before OVP/OCP so values are available) --- */
  /* [shunt-3m4 branch] Second 6.8 mΩ paralleled on R5 => 3.4 mΩ: raises the
   * LTC4368 breaker from 7.35 A to 14.7 A so converter-input loads whose
   * start-up surge peaks ~8 A (EX-6007PoE at 20 V) can start. INA228 cal must
   * match the physical shunt — do NOT flash this on a stock 6.8 mΩ board
   * (currents would read 2x). Imax raised to 16 A (board_config.h) so the CURRENT
   * register doesn't overflow in the 10-13 A INA310 region (audit 2026-10-31).
   * Value comes from board_config.h — the single source of truth (also used by
   * the cli.cpp diag re-init). */
  /* [FIX 2026-11-15] Init return checked: one bus recovery + retry, then flag
   * the failure (g_ina_cfg_ok=0). The ~1 s config check in the main loop keeps
   * retrying a full init; the dead-sensor latch still guards an enabled
   * output. */
  if (INA228_Init(&g_ina, &hi2c3, AXXPD_SHUNT_OHMS, AXXPD_IMAX_A) != HAL_OK) {
      I2C3_BusRecover();
      g_ina_cfg_ok = (INA228_Init(&g_ina, &hi2c3, AXXPD_SHUNT_OHMS, AXXPD_IMAX_A) == HAL_OK) ? 1U : 0U;
  } else {
      g_ina_cfg_ok = 1U;
  }
  Settings_Init();

  g_usb_initialized = 1;

  /* --- OVP hardware setup (use saved threshold, default 55V) --- */
  HAL_DAC_Start(&hdac1, DAC_CHANNEL_1);
  {
      uint16_t ovp_mv = Settings_GetOvpMv();
      OVP_SetThreshold(ovp_mv > 0 ? ovp_mv : 55000);
  }
  HAL_COMP_Start(&hcomp1);
  OVP_SaveCompConfig();   /* [FIX 2026-11-15] golden COMP1 CSR for ESD self-heal */

  /* --- OCP hardware setup (apply saved INA228 alert threshold) --- */
  /* Arm the ALERT-pin backup OCP layer: INA228_Init's soft reset left the
   * SOVL register at the chip default, so program the saved threshold now.
   * Same call pattern as the settings menu and CLI 'protect ocp'. */
  {
      uint16_t ocp_ma = Settings_GetOcpMa();
      if (INA228_SetAlertOverCurrent(&g_ina, (float)(ocp_ma > 0 ? ocp_ma : 5500) / 1000.0f) != HAL_OK)
          g_ina_cfg_ok = 0U;   /* re-armed by the periodic config check */
  }

  /* --- Display splash (gated by Splash Screen setting) --- */
  LCD_init();
  LCD_Fill(0, 0, 319, 479, 0x0000);
  if (Settings_GetSplashScreen()) {
      /* y=13 vertically centers the logo + "Connecting..." block:
       * 120px logo + 8px gap + 18px text = 146px in a 172px screen.
       * boot_selector.c's draw_connecting() derives its y from this. */
      LCD_DrawImage(97, 13, (UG_BMP*)&splash_logo);
  }

  /* PD stack already initialized in Phase 1+2 above */
  axxpd_enable_tick();
  /* [FIX 2026-08-02] The idle hook fires from INSIDE an in-flight INA228 I2C
   * burst. axxpd_run() is the full tick — it also services the CLI/CDC via
   * cli_poll(), which can re-enter INA228_ReadAll() and other non-reentrant
   * drivers from that context. Per axxpd_main.cpp the only ISR/idle-safe
   * entry point is axxpd_tick_pd() (PD state machine only, reentrancy-
   * guarded; no CLI, no CDC, no UART). */
  INA228_SetIdleCallback(axxpd_tick_pd);

  /* --- Peripheral init --- */
  Buttons_Init();
  Buzzer_Init(&htim8);
  NTC_Init(&hadc2);
  UART_Init(&huart2);

  /* --- Startup beep (gated by setting) --- */
  if (Settings_GetStartupBeep() && Settings_GetBuzzerEnabled()) {
      Buzzer_Confirm();
  }

  /* Enable cable_emu early so it's ready for SOP' discovery before
   * boot selector triggers EPR entry at the 1-second mark. */
  axxpd_enable_cable_emu();

  /* --- Boot selector + UI --- */
  /* "Restore last V/I" takes precedence: skip the PDO selector screen entirely
   * and go straight to the last used V/I (restored in the main loop once the
   * contract incl. EPR settles). Otherwise run the normal boot PDO selector. */
  if (!Settings_GetRememberBoot()) {
      Diag_SetStage(DIAG_STAGE_SELECTOR);
      int sel = BootSelector_Run();
      if (sel > 0) g_boot_pdo = (uint8_t)sel;
  }

  /* Don't clear screen here — boot selector already shows "Requesting X.XV..."
   * message. UI_Init() will draw the dashboard when ready. */

  /* Stabilization: let PD stack settle, then repair the contract flag.
   * HAS_EXPLICIT_CONTRACT can be cleared by hard resets during boot;
   * without it, EPR entry and PDO switching are silently blocked. */
  {
      uint32_t t0 = HAL_GetTick();
      while ((HAL_GetTick() - t0) < 500) {
          IWDG->KR = 0xAAAAU;
          axxpd_run();
          if (axxpd_get_active_pdo_index() > 0) break;
      }
      axxpd_ensure_contract_flag();
  }

  Diag_SetStage(DIAG_STAGE_SEL_DONE);

  /* EPR entry is handled as a non-blocking phase in the main loop
   * (see g_epr_boot_phase below).  No blocking wait here. */
  if (!axxpd_is_epr_active()) {
      axxpd_disable_epr_intent();
  }

  /* [FIX 2026-11-15] F2b — boot auto-EPR vs. the user's boot-selector pick.
   * Why auto-EPR exists: EPR PDOs (28/36/48 V, EPR AVS) are only advertised
   * after EPR mode entry, so the boot selector enters EPR while the user is
   * browsing (1 s / 3 s) to LIST them, and the main loop re-tries at boot+3 s
   * so the PDO screen can offer them when the selector was skipped. Once the
   * user has PICKED a PDO (button press), though, an EPR_Mode(Enter) re-negotiates the
   * contract (EPR Source_Capabilities -> new EPR_Request) and can replace
   * the chosen SPR contract — and a Soft Reset on a failed first entry drops
   * it to 5 V. So when the selector returned a pick, the main-loop auto-EPR
   * is skipped: if EPR is already up, nothing changes; if the pick itself
   * needs EPR (index >= 8 — only listable once EPR was up) the boot request
   * below drives EPR entry for that PDO. EPR caps can still be reached later
   * by selecting an EPR voltage manually. */
  /* [FIX 2026-11-15 review] Skip auto-EPR only when EPR is ALREADY up at
   * selector exit. Otherwise a quick SPR pick would hide 28/36/48 V for the
   * whole session; auto-EPR still runs at boot+3 s and the boot-request
   * verifier is re-armed then (Boot_PdoReverify) so the pick is restored if
   * the EPR entry disturbed the contract. */
  if (g_boot_pdo > 0U && BootSelector_UserPicked() && axxpd_is_epr_active()) {
      g_epr_boot_phase = 2;   /* an unattended 10 s auto-select (always the
                               * first PDO, 5 V) keeps the pre-existing auto-EPR
                               * so EPR PDOs still get listed */
  }

  /* "Restore last V/I" is applied in the main loop (g_boot_restore_vi) AFTER the
   * contract incl. EPR has settled — so a saved EPR voltage is requested only
   * once EPR is up. It does NOT enable the output (that's "Power on boot"). */
  g_boot_restore_vi = (Settings_GetRememberBoot() && g_boot_pdo == 0) ? 1U : 0U;

  /* Latch the "Power on at boot" one-shot.  The main loop arms the output
   * once the PD contract (incl. EPR) has settled — see g_boot_power_on below. */
  g_boot_power_on = Settings_GetPowerOnBoot();

  /* [FIX 2026-08-01] Abnormal-reboot safety: the previous reset was a
   * brownout or watchdog reset while the output was enabled (see the
   * breadcrumb check at the top of main()). Skip the autostart exactly once —
   * the setting itself is untouched, and manual enable still works normally. */
  if (g_autostart_suppressed && g_boot_power_on) {
      g_boot_power_on = 0;
  }

  UI_Init();

  /* "Start locked": boot into locked mode — all buttons rejected except
   * - and + held together for 1 s, which unlocks. */
  if (Settings_GetStartLocked()) {
      UI_SetLocked(1);
  }

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */

  /* IWDG already running since the top of main() (iwdg_start). */
  IWDG->KR = 0xAAAAU;
  Diag_SetStage(DIAG_STAGE_MAIN_LOOP);

  uint32_t boot_tick = HAL_GetTick(); /* overflow-safe reference for EPR boot */
  g_boot_t0 = boot_tick;              /* shared reference for the autostart countdown */

  while (1)
  {
      uint32_t now = HAL_GetTick();

      IWDG->KR = 0xAAAAU;  /* refresh watchdog */

      /* Boot selector PDO request — [FIX 2026-11-15] F4: verified + retried.
       * It used to be a one-shot: a Reject / soft reset (e.g. an EPR entry
       * still in flight from the selector) silently left the unit at 5 V. Now
       * the request is re-issued up to BOOTREQ_TRIES times, BOOTREQ_RETRY_MS
       * apart, until the negotiated contract matches the pick; if it never
       * does, a flash message says so. Non-blocking (one check per pass). */
      boot_request_service(now);

      /* PD stack tick (every iteration, ~1-2 ms) */
      axxpd_run();
      axxpd_ensure_contract_flag();  /* repair after hard resets */

      /* Charger disconnect detection — if output is enabled but PD
       * contract is lost (charger unplugged), disable output. */
      if (g_output_enabled && !g_hw_fault && axxpd_get_active_pdo_index() == 0) {
          Output_Disable();
          g_output_enabled = 0;
      }

      /* [FIX 2026-11-27] P1 safety net — the negotiated voltage changed while
       * the output is on (or in an OCP retry gap) and no UI/CLI/seq request
       * explains it (see axxpd_unexpected_contract_change): the source moved
       * VBUS on its own, e.g. after re-sending Source_Capabilities. Turn the
       * output off rather than hand the load a voltage nobody asked for.
       * Not a latched fault (nothing is broken; PWR re-arms at the voltage now
       * shown) — recorded in the fault log + a flash message + #EVT. The
       * unrequested voltage is NOT saved as "last V" for the boot restore.
       * Polled every pass so the tracker stays current while the output is off. */
      {
          uint32_t chg_mv = axxpd_unexpected_contract_change();
          /* Whatever the output state: the stored trigger still names the
           * voltage that was lost, and a later Source_Capabilities would
           * request it again by itself — e.g. output off at 20 V, the charger
           * drops to 5 V, the user presses ON, the charger offers 20 V again
           * and the load gets 20 V. Pin it to the contract that is there now. */
          if (chg_mv != 0U) axxpd_repin_trigger();
          if (chg_mv != 0U && !g_output_enabled && !ocp_retry_pending && !g_hw_fault) {
              char cbuf[32];
              snprintf(cbuf, sizeof(cbuf), "Charger changed to %lu.%luV",
                       (unsigned long)(chg_mv / 1000U), (unsigned long)((chg_mv % 1000U) / 100U));
              UI_FlashMessage(cbuf, 4000U);
          }
          if (chg_mv != 0U && (g_output_enabled || ocp_retry_pending) && !g_hw_fault) {
              s_skip_last_save = 1U;
              Output_Disable();
              s_skip_last_save = 0U;
              FaultLog_Push(FAULT_PD_VCHANGE, (uint16_t)chg_mv, meas_ma());
              UI_FlashMessage("PD voltage changed-OFF", 6000U);
              Buzzer_Disable();
              if (g_stream_enabled) {
                  char ebuf[40];
                  int en = snprintf(ebuf, sizeof(ebuf), "#EVT PD_VCHANGE_OFF %lu\r\n",
                                    (unsigned long)chg_mv);
                  if (en > 0) CDC_Transmit_Blocking((const uint8_t *)ebuf, (uint16_t)en, 50);
              }
          }
      }

      /* [FIX 2026-08-02] Fail-safe invariant: a latched hardware fault must
       * imply the output is OFF. Every internal fault site pairs g_hw_fault=1
       * with Output_Disable(), but external callers can break the pairing —
       * e.g. cli.cpp's `on`/:OUTP ON handlers treat the fault-latched refusal
       * from Output_Enable_Guarded() (code 3) as success and force-set
       * g_output_enabled. SHDN was never raised in that case; this re-syncs
       * the flag, keeps the bleed engaged and the fault latched. */
      if (g_hw_fault) {
          /* [FIX 2026-10-31, Critical] a latched fault aborts any pending OCP
           * retry re-arm. Covers the case where a fault latches while the output
           * is already OFF mid-retry-gap (so Output_Disable isn't called): clears
           * pending here so a later fault-clear can't spontaneously re-energize. */
          ocp_retry_pending = 0;
          if (g_output_enabled) Output_Disable();
      }

      /* Tool state machine (selftest) — needs fast ticking */
      UI_ToolTick(&g_ina_reading);

      /* --- Deferred EPR entry (non-blocking) ---
       * If not in EPR and source supports it, attempt EPR entry from the
       * main loop.  Waits ≥1.5 s from boot (chargers like Anker A2697 need
       * settling time after initial SPR contract before accepting EPR).
       * Up to 3 attempts, 2 s apart.  UI stays responsive throughout. */
      /* EPR entry: boot_selector fires at 1s. If it fails (Soft Reset
       * sets EPR_AUTO_ENTER_DISABLED), retry once at 3s. Give up at 5s. */
      if (g_epr_boot_phase < 2) {
          if (axxpd_is_epr_active()) {
              g_epr_boot_phase = 2;
          } else if (g_epr_boot_phase == 0 && (now - boot_tick) >= 3000U
                     && axxpd_is_src_epr_capable()) {
              /* Single retry at 3s if boot_selector's 1s attempt failed */
              axxpd_enable_epr();
              g_epr_boot_phase = 1;
              boot_request_reverify(now);   /* [FIX 2026-11-15 review] */
          } else if ((now - boot_tick) >= 5000U) {
              g_epr_boot_phase = 2;
              /* Don't give up on EPR while a "Restore last V/I" is still waiting
               * for an EPR voltage to appear — it drives EPR entry itself. */
              if (!g_boot_restore_vi) {
                  axxpd_disable_epr_intent();
                  axxpd_ensure_contract_flag();
              }
          }
      }

      /* "Restore last V/I" one-shot: once the PD negotiation (incl. EPR) has
       * settled (phase >= 2) and a contract is up, request the saved V/I.
       * Waiting for phase >= 2 means a saved EPR voltage (e.g. 48V) is applied
       * only after EPR has shown up. Does not enable the output. */
      if (g_boot_restore_vi && g_epr_boot_phase >= 2
          && axxpd_get_active_pdo_index() > 0) {
          /* Restore the saved V/I, retrying until it takes.  Two things are
           * required for an EPR voltage (e.g. 48V) and BOTH must happen:
           *   1. Assert EPR intent — axxpd_enable_epr() sets cli_set_epr_intent
           *      + EPR_MODE_ENTRY.  Without it, cli_poll() re-disables EPR
           *      auto-enter (EPR_AUTO_ENTER_DISABLED) and entry is blocked.
           *      (axxpd_request_voltage()'s trigger_any path does NOT set intent
           *      — only its AVS branch does — which is why a bare request stays
           *      at 5V at boot.)
           *   2. Request the PDO — trigger_any performs the actual EPR entry +
           *      PDO selection once intent is asserted.
           * Verified on hardware: this is exactly the state the interactive
           * :SOUR:VOLT 48V relies on.  Some chargers Soft-Reset the first EPR
           * attempt and need a few seconds to settle after the SPR contract, so
           * retry every 2.5s for up to 15s.  If the saved voltage still isn't
           * reached the charger can't supply it → fall back to lowest (vSafe5V).
           * Does not enable the output. */
          static uint32_t s_restore_first = 0;   /* first attempt tick (0=none) */
          static uint32_t s_restore_retry = 0;   /* last attempt tick           */
          uint32_t sv = Settings_GetLastVoltage();
          /* [LOOP-BREAKER] NEVER auto-restore an EPR (>20V) voltage at boot. The
           * EPR up-transition can collapse VBUS on a marginal/degraded charger;
           * because the board is VBUS-powered that browns out the MCU -> reboot ->
           * restore -> collapse again = a self-reinforcing bootloop. SPR voltages
           * are safe to restore. EPR is (re)selected manually after boot (a
           * one-shot, not a boot loop) and succeeds from a clean charger state. */
          if (sv > 20000U) {
              g_boot_restore_vi = 0;   /* leave at the safe negotiated SPR contract */
          } else {
              uint32_t nv = (uint32_t)(axxpd_get_negotiated_v() * 1000.0f);
              if (boot_restore_supported() && (nv + 1500U >= sv)) {
                  g_boot_restore_vi = 0;         /* reached saved voltage — done */
              } else if (s_restore_first != 0U
                         && (uint32_t)(now - s_restore_first) >= 15000U) {
                  g_boot_restore_vi = 0;         /* charger can't supply → lowest */
                  boot_restore_lowest();
              } else if (s_restore_first == 0U
                         || (uint32_t)(now - s_restore_retry) >= 2500U) {
                  if (s_restore_first == 0U) s_restore_first = now;
                  s_restore_retry = now;
                  axxpd_request_voltage(sv, Settings_GetLastCurrent());  /* SPR only */
                  UI_NoteRequest();   /* a restored PPS current limit gets armed like a front-panel one */
              }
          }
      }

      /* "Power on at boot" one-shot: arm the output once the PD negotiation
       * (incl. EPR) has settled (phase >= 2) and a valid contract is up with
       * no active fault.  Waits for any pending V/I restore first so it arms at
       * the restored voltage. No voltage cap — gated only by contract + no fault. */
      if (g_boot_power_on && !g_boot_restore_vi && !g_output_enabled && !g_hw_fault
          && g_epr_boot_phase >= 2 && !boot_request_pending()
          && axxpd_get_active_pdo_index() > 0
          && !UI_Busy()             /* not into a pending / unsent / negotiating change */
          && (uint32_t)(now - g_boot_t0) >= (AUTOSTART_COUNTDOWN_S * 1000U)) {
          g_boot_power_on = 0;            /* fire once */
          /* [FIX 2026-11-15] guarded enable (thermal/fault/cooldown checks);
           * Output_Enable() itself sets g_output_enabled and starts the timer.
           * Also waits for the verified boot-PDO request (F4) above. */
          (void)Output_Enable_Guarded();
      }

      /* INA228 power monitoring (10 ms / 100 Hz).
       * [FIX 2026-11-15] Read split: V + I every pass (all protection that
       * needs speed uses these), energy/charge/die temp at ~10 Hz — cuts the
       * I2C burst per pass from 5 transactions to 2. */
      if ((now - last_ina_ms) >= INA228_SAMPLE_PERIOD_MS) {
          last_ina_ms = now;
          HAL_StatusTypeDef ina_st = INA228_ReadFast(&g_ina, &g_ina_reading);
          if (ina_st == HAL_OK && (now - last_ina_slow_ms) >= INA228_SLOW_PERIOD_MS) {
              last_ina_slow_ms = now;
              /* A failed slow read only leaves energy/charge/temp one period
               * stale; V/I validity (and the bus-recovery / dead-sensor
               * accounting) is decided by the fast read alone. */
              (void)INA228_ReadSlow(&g_ina, &g_ina_reading);
          }
          /* Contract-change tracker for the VOUT_LOST watchdog below: remote
           * (CLI/SCPI/dashboard) PPS/AVS/fixed steps open no fault-suppression
           * window, and the RDO flips on Accept BEFORE the source ramps. */
          {
              float nv_now = axxpd_get_negotiated_v();
              if (nv_now != s_vlost_nv_prev) { s_vlost_nv_prev = nv_now; s_vlost_nv_tick = now; }
          }
          if (ina_st == HAL_OK) {
              g_ina_valid = 1;
              g_ina_fail  = 0;
              g_ina_recover_fail_cycles = 0;  /* [FIX 2026-08-01] sensor alive again */
              /* Session peak tracking for the Energy screen */
              if (g_ina_reading.current_a > g_peak_current_a)
                  g_peak_current_a = g_ina_reading.current_a;
              if (g_ina_reading.power_w > g_peak_power_w)
                  g_peak_power_w = g_ina_reading.power_w;
          } else {
              /* Read failed — the I2C bus may be wedged. Don't trust the stale
               * value (so the screen/protection never act on a frozen reading),
               * and after a few consecutive failures recover the bus so the
               * reading can't stay frozen forever. */
              g_ina_valid = 0;
              if (g_ina_fail < 0xFFFFU) g_ina_fail++;
              if (g_ina_fail >= INA_FAIL_RECOVER_N) {
                  I2C3_BusRecover();
                  g_ina_fail = 0;
                  g_ina_recover_count++;
                  if (g_stream_enabled) {
                      char ebuf[32];
                      int en = snprintf(ebuf, sizeof(ebuf), "#EVT I2C_RECOVER %lu\r\n",
                                        (unsigned long)g_ina_recover_count);
                      if (en > 0) CDC_Transmit_Blocking((const uint8_t *)ebuf, (uint16_t)en, 50);
                  }
                  /* [FIX 2026-08-01] Dead-sensor latch: the recovery above is
                   * still attempted every INA_FAIL_RECOVER_N failures, but if
                   * INA_FAIL_LATCH_N recovery cycles pass without a single
                   * good read while the output is ON, the sensor (and every
                   * measurement-based protection) is effectively dead — latch
                   * a sensor fault and disable the output rather than keep
                   * running blind. Cleared by the good-read path above. */
                  if (g_ina_recover_fail_cycles < 0xFFU) g_ina_recover_fail_cycles++;
                  if (g_output_enabled && !g_hw_fault &&
                      g_ina_recover_fail_cycles >= INA_FAIL_LATCH_N) {
                      fault_latch(FAULT_INA_SENSOR, 0, 0);
                  }
              }
          }

          /* Software protection checks (only on a fresh, valid reading) */
          if (g_output_enabled && !g_hw_fault && g_ina_valid &&
              (int32_t)(g_fault_suppress_until - now) <= 0) {
              /* [FIX 2026-11-27] P6: these checks use the latest RAW sample
               * (voltage_raw_v / current_raw_a), not the 8-sample display
               * average, which added ~80 ms of lag on top of every dwell (the
               * "30 ms" dead-open dwell was ~110 ms). A raw sample is still a
               * 16x hardware average inside the INA228, and every check keeps
               * a dwell that any single contrary sample restarts, so sample
               * noise cannot trip them. */
              float raw_v = g_ina_reading.voltage_raw_v;
              float raw_a = g_ina_reading.current_raw_a;
              /* OPP: check power vs settings limit. The moving average used to
               * be the only spike filter here; on raw samples the limit must
               * be exceeded on OPP_CONFIRM_SAMPLES consecutive samples. */
              {
                  uint16_t opp = Settings_GetOpp100mw();
                  if (opp > 0U && raw_v * raw_a * 10.0f > (float)opp) {
                      if (++opp_over_n >= OPP_CONFIRM_SAMPLES) {
                          opp_over_n = 0U;
                          fault_latch(FAULT_OPP, meas_mv(), meas_ma());
                      }
                  } else {
                      opp_over_n = 0U;
                  }
              }
              /* [FIX 2026-08-01] Contract-relative software OVP. The hardware
               * COMP1 backup OVP is fixed (~55V) and only catches a gross
               * runaway; a charger that overshoots its *negotiated* contract
               * (e.g. 40V on a 20V contract, still <55V) would go uncaught.
               * Trip when measured VBUS sustains above the OVP reference + a
               * generous margin. SAFETY (must not break PD/EPR negotiation):
               * software only — never touches the COMP1/DAC threshold; already
               * gated by the fault-suppression window above; 20%+2V margin
               * covers PPS/EPR/fixed tolerance; and requires the overshoot to
               * persist OVP_SW_SUSTAIN_MS continuously.
               * [FIX 2026-08-02] Down-step reference hold. On a user voltage
               * DOWN-step (e.g. 20V->5V) with the output ON and no/light load,
               * the LTC4368 blocks reverse current and the bleed is off, so
               * the output caps park near the OLD voltage (~1 MΩ discharge,
               * tau ~50 s) while negotiated_v drops instantly — the previous
               * claim that the 1 s sustain "cannot trip" on a step-down was
               * WRONG for that case and false-latched OVP. Fix: reference the
               * check to swovp_ref, which tracks the contract upward
               * immediately but after a down-step HOLDS at the old (higher)
               * contract until measured VBUS has genuinely fallen below the
               * NEW contract's threshold, then relaxes to the new contract.
               * Steady-state protection is preserved: the reference is never
               * above max(old, new) contract, so during the hold a real
               * charger overshoot beyond the OLD contract still trips; and
               * from the first sample below the new threshold the reference
               * equals the live contract again, so any later rise above
               * new*1.2+2V latches exactly as before. Fail-safe: the
               * reference can never drop below the live contract. */
              {
                  /* swovp_ref (held OVP reference, V) is file scope — P5 */
                  float nv = axxpd_get_negotiated_v();  /* contract V, 0 if none */
                  if (nv <= 1.0f) {
                      swovp_ref = 0.0f;                 /* no contract — check idle */
                  } else if (nv >= swovp_ref) {
                      swovp_ref = nv;                   /* steady state / up-step */
                  } else if (raw_v < (nv * 1.20f + 2.0f)) {
                      swovp_ref = nv;                   /* caps below new threshold — relax */
                  }                                     /* else: hold old reference */
                  if (swovp_ref > 1.0f &&
                      raw_v > (swovp_ref * 1.20f + 2.0f)) {
                      if (swovp_since == 0U) swovp_since = now ? now : 1U;
                      else if ((now - swovp_since) >= OVP_SW_SUSTAIN_MS) {
                          swovp_since = 0U;
                          fault_latch(FAULT_SW_OVP, meas_mv(), meas_ma());
                      }
                  } else {
                      swovp_since = 0U;
                  }
              }
              /* [FIX 2026-10-30] Defense-in-depth: output commanded ON but the
               * measured output has collapsed. A protection tier can cut the
               * output in HARDWARE while its alert never reaches firmware: the
               * LTC4368 FLT pin only pulses briefly at fault onset and de-asserts
               * once the FETs are off, so the edge-triggered EXTI's noise-reject
               * re-read (see HAL_GPIO_EXTI_Callback) can discard a real trip; the
               * INA310 fast-trip can likewise be masked once another fault latches
               * first. Symptom (seen on bench, rev 1.4 bring-up): a dead short
               * cuts the output in hardware but the UI keeps showing "ON" over a
               * dead rail with no fault/beep/recovery. Catch it by the symptom.
               * Gating avoids false trips: ocp_retry_count==0 &&
               * !ocp_retry_pending leaves the OCP retry state machine (incl. the
               * large-capacitor dV-progress ride-through, which cycles the output
               * over many retries) fully in charge — the watchdog only arms when no
               * retry sequence is running. The enclosing block already requires a
               * fresh valid reading and excludes the suppression window (every
               * voltage request opens a >=1 s window, output enable 100 ms). A
               * voltage DOWN-step parks VOUT ABOVE the new contract (never low).
               * NOTE: 3.3 V PPS (nv<=4) is intentionally not covered — the INA310
               * fast-trip is the primary catcher at every contract.
               *
               * Two arming fingerprints:
               *  (a) dead-open: VOUT < 25 % of contract AND I < 0.1 A — the rail
               *      is gone and nothing flows. Unambiguous on ANY contract type.
               *      [FIX 2026-11-15] I4: now also armed on PPS/AVS (was FIXED
               *      only, so a missed hardware trip at PPS/AVS left a silent dead
               *      "ON"). A PPS/AVS source in current limit still delivers
               *      current (PD sources cannot limit below ~1 A), so a CC knee
               *      never reads I < 0.1 A; legit low PPS voltages are >= 25 % of
               *      their own contract by definition.
               *  (b) collapse: VOUT < 40 % of contract — also catches a charger
               *      CC-fold overload. FIXED contracts only: on PPS/AVS a CC-mode
               *      droop under load is normal operation.
               * Dwell: dead-open latches fast (30 ms), a collapse still carrying
               * current waits 200 ms (surge/overload that may recover). */
              {
                  float nv = axxpd_get_negotiated_v();  /* contract V, 0 if none */
                  uint8_t variable = (axxpd_is_pps_active() || axxpd_is_avs_active()) ? 1U : 0U;
                  uint8_t dead_open = (raw_v < (nv * 0.25f)) &&
                                      (raw_a < VOUT_OPEN_A);
                  uint8_t collapsed = (raw_v < (nv * 0.40f));
                  /* [FIX 2026-11-15] arm only on a contract that has been stable
                   * >= VOUT_CONTRACT_SETTLE_MS: a remote step (no suppression
                   * window) reads "new contract, old VOUT" until the source has
                   * ramped — that is not a dead rail. */
                  uint8_t settled = ((uint32_t)(now - s_vlost_nv_tick) >= VOUT_CONTRACT_SETTLE_MS);
                  if (ocp_retry_count == 0U && !ocp_retry_pending && nv > 4.0f && settled &&
                      (variable ? dead_open : collapsed)) {
                      uint32_t dwell = dead_open ? VOUT_COLLAPSE_FAST_MS : VOUT_COLLAPSE_MS;
                      if (vlost_since == 0U) vlost_since = now ? now : 1U;
                      else if ((now - vlost_since) >= dwell) {
                          vlost_since = 0U;
                          fault_latch(FAULT_VOUT_LOST, meas_mv(), meas_ma());
                      }
                  } else {
                      vlost_since = 0U;
                  }
              }
              /* Ah limit: accumulated charge exceeds target */
              {
                  uint32_t ah_lim = Settings_GetAhLimitMah();
                  if (ah_lim > 0U &&
                      g_ina_reading.charge_ah * 1000.0f >= (float)ah_lim) {
                      fault_latch(FAULT_AH_LIMIT, meas_mv(), meas_ma());
                  }
              }
              /* Wh limit: accumulated energy exceeds target */
              {
                  uint32_t wh_lim = Settings_GetWhLimitMwh();
                  if (wh_lim > 0U &&
                      g_ina_reading.energy_wh * 1000.0f >= (float)wh_lim) {
                      fault_latch(FAULT_WH_LIMIT, meas_mv(), meas_ma());
                  }
              }
              /* Charge-complete: current below threshold for N seconds */
              {
                  uint16_t cc_ma = Settings_GetChargeCompleteMa();
                  uint16_t cc_sec = Settings_GetChargeCompleteSec();
                  if (cc_ma > 0U && g_ina_reading.current_a * 1000.0f < (float)cc_ma) {
                      if (cc_low_since == 0U) cc_low_since = now;
                      if ((now - cc_low_since) >= (uint32_t)cc_sec * 1000U) {
                          fault_latch(FAULT_CHARGE_COMPLETE, meas_mv(), meas_ma());
                          cc_low_since = 0;
                      }
                  } else {
                      cc_low_since = 0;
                  }
              }
          }
      }

      /* [FIX 2026-11-15] I5 — INA228 config read-back (~1 s). A chip reset
       * (VBUS dip / ESD) silently restores SHUNT_CAL/SOVL defaults: current
       * then reads wrong and the ALERT OCP sits at the default limit. On any
       * mismatch (or after a failed init) re-write the config + the armed OCP
       * limit. An I2C failure here is left to the read-failure path above. */
      {
          static uint32_t s_ina_cfg_t = 0U;
          if ((now - s_ina_cfg_t) >= INA_CFG_CHECK_MS) {
              s_ina_cfg_t = now;
              HAL_StatusTypeDef cs = g_ina_cfg_ok ? INA228_CheckConfig(&g_ina) : HAL_ERROR;
              if (cs == HAL_ERROR) {
                  if (g_ina_cfg_ok) g_ina_cfg_restores++;
                  g_ina_cfg_ok = (INA228_RestoreConfig(&g_ina) == HAL_OK &&
                                  INA228_CheckConfig(&g_ina) == HAL_OK) ? 1U : 0U;
              }
          }
      }

      /* Data streaming — prefixed with #S for dashboard parsing */
      if (g_stream_enabled && (now - last_stream_ms) >= g_stream_interval_ms) {
          last_stream_ms = now;
          char sbuf[96];
          /* [FIX 2026-11-27] C8: the stream is always in Celsius. The
           * Fahrenheit setting is a display preference for the LCD/CLI text;
           * it used to convert the stream too, while the dashboard and the
           * command reference label these two fields as degrees C. */
          float stream_tdie = g_ina_reading.die_temp_c;
          float stream_tntc = g_ntc_temp;
          snprintf(sbuf, sizeof(sbuf),
                   "#S %.3f,%.3f,%.3f,%.4f,%.4f,%.1f,%.1f,%u\r\n",
                   (double)g_ina_reading.voltage_v,
                   (double)g_ina_reading.current_a,
                   (double)g_ina_reading.power_w,
                   (double)g_ina_reading.energy_wh,
                   (double)g_ina_reading.charge_ah,
                   (double)stream_tdie,
                   (double)stream_tntc,
                   (unsigned)g_output_enabled);
          CDC_Transmit_Blocking((const uint8_t *)sbuf, (uint16_t)strlen(sbuf), 50);
      }

      /* LTC4368 fault detection via EXTI only (no polling).
       * Polling caused false triggers from SPI DMA noise coupling. */

      /* Autoscale current (Display > Autoscale I): 1 s after the output is
       * turned on, sample the load current and pin the graph I-axis ceiling
       * to 2x that value, so a 0.5 A load fills half the plot instead of
       * hugging the bottom of a charger-max (e.g. 5 A) axis. Runs every loop
       * iteration — NOT gated on the GRAPH screen — so the capture happens
       * even when the user turns the output on from another screen and
       * switches to the graph later. Output-off reverts to the charger max. */
      {
          #define AUTOSCALE_SAMPLE_DELAY_MS 1000U
          #define AUTOSCALE_MIN_MA          100U   /* floor for no/tiny load */
          static uint8_t  as_prev_out = 0;
          static uint8_t  as_pending  = 0;
          static uint32_t as_on_tick  = 0;
          uint8_t as_out = g_output_enabled ? 1U : 0U;
          if (!Settings_GetAutoscaleCurrent() || !as_out) {
              as_pending = 0;
              Graph_SetAutoscaleIMax(0);
          } else {
              if (!as_prev_out) {            /* output just turned on — arm */
                  as_pending = 1;
                  as_on_tick = now;
              }
              if (as_pending && (now - as_on_tick) >= AUTOSCALE_SAMPLE_DELAY_MS) {
                  as_pending = 0;
                  float a = g_ina_reading.current_a;
                  if (!(a > 0.0f)) a = 0.0f;         /* negatives and NaN -> 0 */
                  uint32_t max_ma = (uint32_t)(a * 2000.0f + 0.5f);  /* 2x load */
                  if (max_ma < AUTOSCALE_MIN_MA) max_ma = AUTOSCALE_MIN_MA;
                  float as_neg_a = axxpd_get_negotiated_a();
                  if (as_neg_a > 0.1f) {             /* never zoom OUT past the charger max */
                      uint32_t neg_ma = (uint32_t)(as_neg_a * 1000.0f + 0.5f);
                      if (max_ma > neg_ma) max_ma = neg_ma;
                  }
                  if (max_ma > 65535U) max_ma = 65535U;
                  Graph_SetAutoscaleIMax((uint16_t)max_ma);
              }
          }
          as_prev_out = as_out;
      }

      /* Feed graph samples — checked EVERY loop iteration (not gated by the
       * 33 ms UI refresh) so the window interval is precise: 50/100/200 ms gives
       * exactly a 5/10/20 s window, and the scroll speed tracks the setting.
       * (Nesting this in the 33 ms gate quantized the interval to ~33 ms steps,
       * so the real window was ~6.6/13.2/23 s and didn't match the label.) */
      {
          static uint8_t was_on_graph = 0;
          uint8_t on_graph = (UI_GetScreen() == UI_SCREEN_GRAPH) ? 1 : 0;
          if (on_graph && !was_on_graph) {
              Graph_Init();
              last_graph_sample_ms = now;
          }
          if (on_graph) {
              /* window = 240 intervals (241 px columns); 5/10/30/60 s ->
               * 21/42/125/250 ms. One pixel per sample. */
              uint32_t interval_ms;
              switch (Settings_GetGraphWindow()) {
                  case 1:  interval_ms = 42;  break;  /* 10s */
                  case 2:  interval_ms = 125; break;  /* 30s */
                  case 3:  interval_ms = 250; break;  /* 60s */
                  default: interval_ms = 21;  break;  /* 5s */
              }
              if ((now - last_graph_sample_ms) >= interval_ms) {
                  /* Advance by the interval (not to `now`) so loop lateness
                   * doesn't stretch the window; resync if we fell >1 interval
                   * behind (e.g. after a long redraw). */
                  last_graph_sample_ms += interval_ms;
                  if ((now - last_graph_sample_ms) >= interval_ms) {
                      last_graph_sample_ms = now;
                  }
                  Graph_AddSample(g_ina_reading.voltage_v, g_ina_reading.current_a);
                  /* Blit NOW, in sample cadence — routing this through the 33 ms
                   * UI tick beat against the sample interval (frame gaps
                   * alternated 33/66 ms) and scrolled visibly jerky.
                   * NOT while the fault overlay owns the screen: this blit
                   * bypasses UI_Update's overlay gating and would repaint the
                   * plot (and, on a rescale, wipe the label gutters) right over
                   * the red screen. Sampling above continues so the history —
                   * including the fault transient — is intact on dismissal;
                   * the dismiss path forces a full redraw via the screen-
                   * transition logic (prev_screen reset -> Graph_InvalidateGrid). */
                  if (!UI_FaultActive()) {
                      Graph_Draw();
                  }
              }
          }
          was_on_graph = on_graph;
      }

      /* UI refresh (33 ms / ~30 Hz) */
      if ((now - last_ui_ms) >= UI_REFRESH_PERIOD_MS) {
          last_ui_ms = now;
          UI_Update(&g_ina_reading, g_ntc_temp, g_output_enabled);
      }

      /* NTC temperature (500 ms / 2 Hz) */
      if ((now - last_ntc_ms) >= NTC_POLL_PERIOD_MS) {
          last_ntc_ms = now;
          g_ntc_temp = NTC_ReadTemperature();

          /* NTC sensor failure — sentinel value means sensor is broken */
          if (g_ntc_temp < -200.0f && g_output_enabled && !g_hw_fault) {
              fault_latch(FAULT_THERMAL, meas_mv(), meas_ma());
          }

          /* Thermal warning at 60C — audible chirp, clears with 5C hysteresis */
          {
              static uint8_t thermal_warn_active = 0;
              if (g_ntc_temp >= THERMAL_WARN_C && g_output_enabled && !thermal_warn_active) {
                  thermal_warn_active = 1;
                  Buzzer_Warn();
              }
              if (g_ntc_temp < (THERMAL_WARN_C - 5) && thermal_warn_active) {
                  thermal_warn_active = 0;
              }
          }

          /* Thermal protection — shutdown at 85C */
          if (g_ntc_temp >= THERMAL_SHUTDOWN_C && g_output_enabled && !g_hw_fault) {
              fault_latch(FAULT_THERMAL, meas_mv(), meas_ma());
          }
      }

      /* OCP retry: after a trip, wait OCP_RETRY_DELAY_MS then re-enable.
       * A re-trip inside the next suppression window re-enters the policy via
       * the post-suppression poll; retries exhaust per ocp_handle_trip.
       * We re-enable manually here instead of calling Output_Enable()
       * because Output_Enable() resets ocp_retry_count and the fault
       * suppression window — that would defeat the retry counter. */
      if (ocp_retry_pending && !g_hw_fault &&
          (int32_t)(now - ocp_retry_tick) >= (int32_t)OCP_RETRY_DELAY_MS) {
          /* Slow I2C latch-clear and bleed-disable happen first, outside the
           * critical section (they must not run with IRQs masked). */
          INA228_ClearAlertLatch(&g_ina);
          /* (rev 1.4 latch mode) Release the INA310 gate clamp before re-arming.
           * Safe here: SHDN is still low, so the output stays off until the
           * atomic re-arm below regardless of the clamp state. */
          ina310_clear_latch();
          /* dV-progress (rev 1.4): the output is currently OFF but the caps hold
           * their charge (bleed still off), so this is a CLEAN VOUT read. If the
           * held voltage has climbed >= OCP_PROGRESS_MIN_V since the previous
           * retry, a capacitive load is charging — set g_ocp_allow_extra so
           * ocp_handle_trip extends the retry budget. After two stagnant reads,
           * clear it so a genuine short falls back to the dead-short latch. */
          {
              float vout_now = 0.0f;
              if (INA228_ReadVoltage(&g_ina, &vout_now) == HAL_OK) {
                  if (g_ocp_retry_vout_prev >= 0.0f) {
                      if (vout_now >= g_ocp_retry_vout_prev + OCP_PROGRESS_MIN_V) {
                          g_ocp_allow_extra = 1;   /* VOUT climbing => a cap is charging */
                          g_ocp_noprogress = 0;
                      } else {
                          if (g_ocp_noprogress < 255) g_ocp_noprogress++;
                          /* Drop the cap-charging assumption AT ONCE if the output
                           * is collapsed (a short reads near 0 V), or after two
                           * stagnant reads otherwise. Clearing immediately on a
                           * collapsed read is the safety fix: it stops a dead short
                           * that appears right after a capacitive-progress event
                           * from inheriting a stale g_ocp_allow_extra and skipping
                           * its latch. A genuinely-charging cap reads well above
                           * 1 V, so its ride-through is unaffected. */
                          if (vout_now < 1.0f || g_ocp_noprogress >= 2)
                              g_ocp_allow_extra = 0;
                      }
                  }
                  g_ocp_retry_vout_prev = vout_now;
              }
          }
          cc_low_since = 0;
          HAL_GPIO_WritePin(BLEED_CTRL_GPIO_Port, BLEED_CTRL_Pin, GPIO_PIN_RESET);
          /* Re-arm atomically w.r.t. the OCP EXTI/COMP ISR: open the suppression
           * window BEFORE driving SHDN, and update the retry bookkeeping and
           * g_output_enabled as one indivisible step. Splitting these let an ISR
           * observe an inconsistent mix (output driven but g_output_enabled
           * still 0), dropping a fresh trip instead of deferring it to the
           * post-suppression poll. */
          __disable_irq();
          /* [FIX 2026-10-31] Re-validate under IRQ mask before energizing. The slow
           * I2C latch-clear / VOUT read above can burn ~100 ms, during which a user
           * OFF (Output_Disable clears ocp_retry_pending) or a fault latch
           * (g_hw_fault) may have occurred — don't re-enable into either. Also use a
           * FRESH tick for the suppression window (the loop-top `now` may be stale
           * enough to expire it before SHDN rises, letting the inrush trip). */
          if (ocp_retry_pending && !g_hw_fault) {
              Fault_SuppressExact(OCP_RETRY_SUPPRESS_MS);   /* exact, see Output_Enable */
              ocp_retry_pending = 0;
              ocp_retry_count++;
              HAL_GPIO_WritePin(LTC4368_SHDN_GPIO_Port, LTC4368_SHDN_Pin, GPIO_PIN_SET);
              g_output_enabled = 1;
          }
          __enable_irq();
          /* [FIX 2026-11-27] P7: no Timer_Start() here — the auto-off timer
           * runs from Output_Enable() for the whole session (an OCP trip does
           * not stop it), so a retry must not hand the load a fresh full
           * timer period. */
      }

      /* [FIX 2026-10-31] Decay the OCP retry counter after the output survives
       * OCP_RETRY_RESET_MS past the last trip. Without this, ocp_retry_count only
       * resets inside ocp_handle_trip (on the NEXT trip), so a single inrush retry
       * leaves count>0 for the whole session and the FAULT_VOUT_LOST watchdog
       * (gated on ocp_retry_count==0) stays disarmed exactly when it's wanted. */
      if (g_output_enabled && !g_hw_fault && !ocp_retry_pending &&
          ocp_retry_count > 0 &&
          (int32_t)(now - ocp_retry_tick) > (int32_t)OCP_RETRY_RESET_MS) {
          ocp_retry_count = 0;
          g_ocp_allow_extra = 0;
          g_ocp_retry_vout_prev = -1.0f;
          g_ocp_noprogress = 0;
      }

      /* Post-suppression fault pin poll — EXTI is edge-triggered, so if
       * LTC4368_FLT, INA228_ALERT or COMP1 OVP was already asserted when
       * the suppression window expired, no new interrupt fires.  Poll in
       * a 200ms window after the suppression closes to catch faults from
       * e.g. turning on into a dead short or a sustained OVP.
       *
       * The INA228 ALERT pin is LATCHED (ALATCH): a transient that tripped
       * during the suppressed PDO-transition inrush holds the pin low long
       * after the overcurrent is gone (no-load selftest popped a false
       * "OCP (INA228)" this way).  So on the first pass after the window
       * closes, clear the latch and re-check on later passes — a real
       * overcurrent re-asserts ALERT within one conversion (~1 ms).
       * Persistent FLT/ALERT goes through HAL_GPIO_EXTI_Callback so it
       * gets the same OCP retry policy as a live edge (soft-start retry
       * recovers an LTC4368 that latched off on transition inrush) instead
       * of instantly latching a fault screen. */
      {
          static uint8_t post_suppress_rechecked = 0;
          if ((int32_t)(g_fault_suppress_until - now) > 0) {
              post_suppress_rechecked = 0;  /* new suppression window opened */
          } else if (g_output_enabled && !g_hw_fault &&
                     (int32_t)(now - g_fault_suppress_until) < 200) {
              if (!post_suppress_rechecked) {
                  post_suppress_rechecked = 1;
                  INA228_ClearAlertLatch(&g_ina);  /* drop stale latched ALERT */
              } else if (HAL_GPIO_ReadPin(LTC4368_FLT_GPIO_Port, LTC4368_FLT_Pin) == GPIO_PIN_RESET) {
                  /* Thread-context trip dispatch races the fault EXTIs — run it
                   * masked for the same atomicity a live edge gets. The handler
                   * is GPIO/RAM only (no I2C), so masking here is safe. */
                  __disable_irq();
                  HAL_GPIO_EXTI_Callback(LTC4368_FLT_Pin);
                  __enable_irq();
#if AXXPD_HW_REV14
              } else if (HAL_GPIO_ReadPin(INA310_ALERT_GPIO_Port, INA310_ALERT_Pin) == GPIO_PIN_SET) {
                  /* (latch mode) A trip inside the window means the output is
                   * ALREADY hardware-off while g_output_enabled still reads 1 —
                   * route it into the same retry policy as a live edge. No
                   * clear-and-recheck here: the latched level IS the event. */
                  __disable_irq();
                  HAL_GPIO_EXTI_Callback(INA310_ALERT_Pin);
                  __enable_irq();
#endif
              } else if (HAL_GPIO_ReadPin(INA228_ALERT_GPIO_Port, INA228_ALERT_Pin) == GPIO_PIN_RESET) {
                  __disable_irq();
                  HAL_GPIO_EXTI_Callback(INA228_ALERT_Pin);
                  __enable_irq();
              }
          }
      }
#if AXXPD_HW_REV14
      /* Latch-mode safety net (review 2026-10-10 finding): the INA310 latch is a
       * PERSISTENT LEVEL, not an edge. If a trip lands inside a suppression
       * window and the main loop then stalls past the 200ms poll window above
       * (I2C bus recovery, flash erase, LCD timeout), the edge is consumed, no
       * new edge ever comes, and the output would sit hardware-dead while
       * g_output_enabled reads 1 with no fault shown. Poll the level
       * unconditionally outside suppression; the callback's own re-read and
       * guards make this idempotent. */
      if (g_output_enabled && !g_hw_fault &&
          (int32_t)(g_fault_suppress_until - now) <= 0 &&
          HAL_GPIO_ReadPin(INA310_ALERT_GPIO_Port, INA310_ALERT_Pin) == GPIO_PIN_SET) {
          __disable_irq();
          HAL_GPIO_EXTI_Callback(INA310_ALERT_Pin);
          __enable_irq();
      }
#endif
      if (g_output_enabled && !g_hw_fault &&
          (int32_t)(g_fault_suppress_until - now) <= 0 &&
          (int32_t)(now - g_fault_suppress_until) < 200) {
          if (HAL_COMP_GetOutputLevel(&hcomp1) == COMP_OUTPUT_LEVEL_HIGH) {
              /* [FIX 2026-11-14] single sample — route through the same
               * confirm-before-latch as the IRQ (ESD false-trip fix). */
              __disable_irq();
              comp_ovp_arm();
              __enable_irq();
          }
      }

      /* [FIX 2026-11-15] I6 — INA228 ALERT level safety net (like the INA310
       * one above). ALERT is LATCHED (ALATCH) and EXTI is edge-triggered, so a
       * trip whose edge was consumed inside a suppression window — with the
       * 200 ms post-suppression poll missed (main loop stalled on I2C
       * recovery / flash erase / LCD) — left ALERT low forever: no fault, and
       * every later overcurrent invisible (no new edge). Outside suppression
       * and past the post-suppression window: clear the latch (only when the
       * I2C clear succeeded), then if ALERT is still/again low >= 5 ms later
       * (one conversion is ~2.4 ms) it is a live overcurrent — dispatch it
       * through the normal EXTI path = the same OCP retry policy as a live
       * edge (a re-assert after the clear normally arrives as a fresh EXTI
       * edge anyway). A stale latch therefore costs one I2C read, never a
       * nuisance trip. */
      {
          static uint32_t s_alert_clr_t  = 0U;   /* 0 = no clear pending */
          static uint32_t s_alert_hold_t = 0U;   /* back-off after a failed clear */
          /* [FIX 2026-11-21 review] Hands off while the EXTI confirm is
           * pending: clearing the latch mid-confirm made it read "high" and
           * drop the trip; a steady overload re-latched every ~2.4 ms and
           * the INA228 OCP never fired. The confirm owns that case. */
          if (g_output_enabled && !g_hw_fault &&
              g_ina_alert_pending_tick == 0U &&
              (int32_t)(g_fault_suppress_until - now) <= 0 &&
              (int32_t)(now - g_fault_suppress_until) >= 200 &&
              HAL_GPIO_ReadPin(INA228_ALERT_GPIO_Port, INA228_ALERT_Pin) == GPIO_PIN_RESET) {
              if (s_alert_clr_t == 0U) {
                  if ((uint32_t)(now - s_alert_hold_t) >= 100U) {
                      if (INA228_ClearAlertLatch(&g_ina) == HAL_OK) {
                          s_alert_clr_t = now ? now : 1U;
                      } else {
                          s_alert_hold_t = now;
                      }
                  }
              } else if ((uint32_t)(now - s_alert_clr_t) >= 5U) {
                  s_alert_clr_t = 0U;
                  __disable_irq();
                  HAL_GPIO_EXTI_Callback(INA228_ALERT_Pin);
                  __enable_irq();
              }
          } else {
              s_alert_clr_t = 0U;
          }
      }

      /* [FIX 2026-11-15] OVP comparator-chain ESD self-heal, every ~100 ms. */
      {
          static uint32_t s_ovp_refresh_t = 0U;
          if ((now - s_ovp_refresh_t) >= 100U) { s_ovp_refresh_t = now; OVP_RefreshHw(); }
      }

      /* (rev 1.4 latch mode) The transparent-mode verify-before-latch block that
       * lived here is gone: an INA310 trip now latches in hardware and is handled
       * like an LTC4368 FLT — live edges via HAL_GPIO_EXTI_Callback, edges lost
       * inside a suppression window via the post-suppression poll above. */

      /* Button event processing.  Drain ALL queued events each pass —
       * consuming one per loop iteration delivered queued presses a full
       * (sometimes slow) iteration late, which felt like missed input and
       * then like double-presses when the backlog drained. */
      for (ButtonEvent_t ev = Buttons_GetEvent(); ev != BTN_NONE;
           ev = Buttons_GetEvent()) {
          /* Click on a press/tap/hold event. Not on repeats, and not on the
           * extra main-UI events (SELECT going down, the - and + chord): the
           * SELECT tap or hold that follows clicks, the lock toggle beeps. */
          if (ev != BTN_PWR_LONG
              && ev != BTN_INC_REPEAT && ev != BTN_DEC_REPEAT
              && ev != BTN_SEL_DOWN && ev != BTN_CHORD_BEGIN && ev != BTN_CHORD_LOCK) {
              Buzzer_Click();
          }
          /* [FIX 2026-11-15] I15: the UI lock never blocks turning the output
           * OFF (PWR long = always off; PWR short while on = off). Only arming
           * the output stays locked. */
          uint8_t pwr_off_req = (ev == BTN_PWR_LONG) ||
                                (ev == BTN_PWR_SHORT && UI_IsLocked() &&
                                 (g_output_enabled || ocp_retry_pending));
          if ((ev == BTN_PWR_LONG || ev == BTN_PWR_SHORT) && g_hw_fault) {
              /* Fault active — only SELECT can clear it. Use the audible
               * turn-off tone for the rejected ON/OFF press. */
              Buzzer_Disable();
          } else if (pwr_off_req) {
              g_output_enabled = 0;
              Output_Disable();
              Buzzer_Disable();
          } else if (ev == BTN_PWR_SHORT && !UI_IsLocked()) {
              if (!g_output_enabled && ocp_retry_pending) {
                  /* [FIX 2026-11-27] P3: in an OCP retry gap the output is
                   * logically ON (SHDN low for ~30 ms, re-arm pending). The
                   * press means OFF and aborts the retry — it used to be read
                   * as an ON request (cooldown no-op, or a toggle-ON that
                   * reset the retry counters). */
                  Output_Disable();
                  Buzzer_Disable();
                  INA228_ClearAlertLatch(&g_ina);
              } else {
                  if (!g_output_enabled && g_ntc_temp >= THERMAL_COOLDOWN_C) {
                      /* Still too hot — don't allow re-enable until the board
                       * has cooled below the cooldown threshold. Checked on
                       * temperature alone (not fault bookkeeping): clearing a
                       * thermal fault also resets g_fault_source, and an
                       * unplugged NTC reads -273 so it never blocks here. */
                      Buzzer_Fault();
                  } else if (!g_output_enabled && UI_BlocksOutputOn()) {
                      /* The UI refuses ON while a voltage change is pending
                       * ("Apply or cancel first") or being negotiated — give the
                       * normal, audible turn-off tone (the short fault chirp here
                       * was too quiet to notice). The settings menu no longer
                       * blocks the output key. */
                      Buzzer_Disable();
                  } else if (!g_output_enabled &&
                             (uint32_t)(HAL_GetTick() - g_output_enable_tick) < OUTPUT_TOGGLE_COOLDOWN_MS) {
                      /* Too soon after last enable — protect MOSFETs from
                       * thermal stress caused by repeated gate ramp cycles.
                       * Use the audible turn-off tone (the short fault chirp
                       * was too quiet to notice).
                       * [FIX 2026-11-15] I3: unsigned elapsed-time compare. */
                      Buzzer_Disable();
                  } else {
                      __disable_irq();
                      g_output_enabled = !g_output_enabled;
                      uint8_t en = g_output_enabled;
                      __enable_irq();
                      if (en) { Output_Enable(); Buzzer_Enable(); }
                      else    { Output_Disable(); Buzzer_Disable();
                                /* [FIX 2026-11-15] M1: no longer clears
                                 * g_hw_fault/g_fault_source here — this branch
                                 * only runs with no fault latched, so the clear
                                 * could only ever discard a REAL fault that an
                                 * ISR latched in between. Output_Disable opens
                                 * a 500 ms window that covers the discharge
                                 * transient. Drop a stale latched ALERT. */
                                INA228_ClearAlertLatch(&g_ina); }
                  }
              }
          } else if (ev != BTN_NONE) {
              UI_HandleButton(ev);
          }
      }

      /* Deferred settings save from ISR-context Output_Disable_ISR() */
      if (g_save_on_disable) {
          g_save_on_disable = 0;
          uint32_t lv = (uint32_t)(axxpd_get_negotiated_v() * 1000.0f);
          uint32_t la = (uint32_t)(axxpd_get_negotiated_a() * 1000.0f);
          if (lv >= 3300) Settings_SaveLastSettings(lv, la);
      }

      /* Deferred flash writes (EPR-safe: skips when PD is in EPR KeepAlive).
       * Held while the front panel has a PD request in flight or a key down:
       * the page erase stalls the PD tick and must not land inside an
       * exchange the user just started. */
      if (!UI_Busy()) Settings_ProcessDeferred();

      /* Deferred fault beep */
      if (g_fault_pending_beep) {
          g_fault_pending_beep = 0;
          Buzzer_Fault();  /* 2kHz fault tone — bypasses the buzzer setting (safety critical) */
      }

      /* Timer auto-shutoff */
      if (timer_running && (int32_t)(now - timer_end_tick) >= 0) {
          timer_running = 0;
          fault_latch(FAULT_TIMER, 0, 0);
      }

    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  HAL_PWREx_ControlVoltageScaling(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI|RCC_OSCILLATORTYPE_HSI48;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.HSI48State = RCC_HSI48_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
  RCC_OscInitStruct.PLL.PLLM = RCC_PLLM_DIV4;
  RCC_OscInitStruct.PLL.PLLN = 64;  /* 16/4*64/2 = 128MHz */
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = RCC_PLLQ_DIV2;
  RCC_OscInitStruct.PLL.PLLR = RCC_PLLR_DIV2;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV8;  /* PCLK1=16MHz for UCPD */
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;  /* PCLK2=128MHz for SPI */

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_4) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief ADC2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_ADC2_Init(void)
{

  /* USER CODE BEGIN ADC2_Init 0 */

  /* USER CODE END ADC2_Init 0 */

  ADC_ChannelConfTypeDef sConfig = {0};

  /* USER CODE BEGIN ADC2_Init 1 */

  /* USER CODE END ADC2_Init 1 */

  /** Common config
  */
  hadc2.Instance = ADC2;
  hadc2.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV4;
  hadc2.Init.Resolution = ADC_RESOLUTION_12B;
  hadc2.Init.DataAlign = ADC_DATAALIGN_RIGHT;
  hadc2.Init.GainCompensation = 0;
  hadc2.Init.ScanConvMode = ADC_SCAN_DISABLE;
  hadc2.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
  hadc2.Init.LowPowerAutoWait = DISABLE;
  hadc2.Init.ContinuousConvMode = DISABLE;
  hadc2.Init.NbrOfConversion = 1;
  hadc2.Init.DiscontinuousConvMode = DISABLE;
  hadc2.Init.ExternalTrigConv = ADC_SOFTWARE_START;
  hadc2.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
  hadc2.Init.DMAContinuousRequests = DISABLE;
  hadc2.Init.Overrun = ADC_OVR_DATA_PRESERVED;
  hadc2.Init.OversamplingMode = DISABLE;
  if (HAL_ADC_Init(&hadc2) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Regular Channel
  */
  sConfig.Channel = ADC_CHANNEL_12;
  sConfig.Rank = ADC_REGULAR_RANK_1;
  sConfig.SamplingTime = ADC_SAMPLETIME_247CYCLES_5;
  sConfig.SingleDiff = ADC_SINGLE_ENDED;
  sConfig.OffsetNumber = ADC_OFFSET_NONE;
  sConfig.Offset = 0;
  if (HAL_ADC_ConfigChannel(&hadc2, &sConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN ADC2_Init 2 */

  /* USER CODE END ADC2_Init 2 */

}

/**
  * @brief ADC3 Initialization Function
  * @param None
  * @retval None
  */
static void MX_ADC3_Init(void)
{

  /* USER CODE BEGIN ADC3_Init 0 */

  /* USER CODE END ADC3_Init 0 */

  ADC_ChannelConfTypeDef sConfig = {0};

  /* USER CODE BEGIN ADC3_Init 1 */

  /* USER CODE END ADC3_Init 1 */

  /** Common config
  */
  hadc3.Instance = ADC3;
  hadc3.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV4;
  hadc3.Init.Resolution = ADC_RESOLUTION_12B;
  hadc3.Init.DataAlign = ADC_DATAALIGN_RIGHT;
  hadc3.Init.GainCompensation = 0;
  hadc3.Init.ScanConvMode = ADC_SCAN_DISABLE;
  hadc3.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
  hadc3.Init.LowPowerAutoWait = DISABLE;
  hadc3.Init.ContinuousConvMode = DISABLE;  /* [FIX 2026-11-15 review] one conversion per ms, started from SysTick (Fault_ConfirmTick) — not free-running on the COMP1 pin */
  hadc3.Init.NbrOfConversion = 1;
  hadc3.Init.DiscontinuousConvMode = DISABLE;
  hadc3.Init.ExternalTrigConv = ADC_SOFTWARE_START;
  hadc3.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
  hadc3.Init.DMAContinuousRequests = DISABLE;
  hadc3.Init.Overrun = ADC_OVR_DATA_OVERWRITTEN;  /* DR always holds the latest sample */
  hadc3.Init.OversamplingMode = DISABLE;
  if (HAL_ADC_Init(&hadc3) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Regular Channel
  */
  sConfig.Channel = ADC_CHANNEL_1;
  sConfig.Rank = ADC_REGULAR_RANK_1;
  sConfig.SamplingTime = ADC_SAMPLETIME_247CYCLES_5;
  sConfig.SingleDiff = ADC_SINGLE_ENDED;
  sConfig.OffsetNumber = ADC_OFFSET_NONE;
  sConfig.Offset = 0;
  if (HAL_ADC_ConfigChannel(&hadc3, &sConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN ADC3_Init 2 */
  /* [FIX 2026-11-15] ADC3 samples PB1 (V_SENSE) for Vbus_InputMv(): one
   * calibration, then one conversion per 1 ms SysTick (~8 us/sample, 247.5-cycle
   * sampling for the ~2.2 kOhm divider source). Measurement ONLY — it never
   * cuts the output: the VBUS-sag analog watchdog removed 2026-10-31 stays
   * removed (the LTC4368 breaker catches that overload first and the AWD cut
   * mid-PD-transition caused a 20 V-select brownout; brownout = hold-up
   * hardware, rev-1.5 ECO). On any HAL failure the ADC stays stopped and
   * Vbus_InputMv() reports 0xFFFFFFFF. */
  if (HAL_ADCEx_Calibration_Start(&hadc3, ADC_SINGLE_ENDED) == HAL_OK &&
      HAL_ADC_Start(&hadc3) == HAL_OK) {
      s_vbus_adc_running = 1U;
  }
  /* USER CODE END ADC3_Init 2 */

}

/**
  * @brief COMP1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_COMP1_Init(void)
{

  /* USER CODE BEGIN COMP1_Init 0 */

  /* USER CODE END COMP1_Init 0 */

  /* USER CODE BEGIN COMP1_Init 1 */

  /* USER CODE END COMP1_Init 1 */
  hcomp1.Instance = COMP1;
  hcomp1.Init.InputPlus = COMP_INPUT_PLUS_IO2;
  hcomp1.Init.InputMinus = COMP_INPUT_MINUS_DAC1_CH1;
  hcomp1.Init.OutputPol = COMP_OUTPUTPOL_NONINVERTED;
  hcomp1.Init.Hysteresis = COMP_HYSTERESIS_MEDIUM;
  hcomp1.Init.BlankingSrce = COMP_BLANKINGSRC_NONE;
  hcomp1.Init.TriggerMode = COMP_TRIGGERMODE_IT_RISING;
  if (HAL_COMP_Init(&hcomp1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN COMP1_Init 2 */

  /* USER CODE END COMP1_Init 2 */

}

/**
  * @brief DAC1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_DAC1_Init(void)
{

  /* USER CODE BEGIN DAC1_Init 0 */

  /* USER CODE END DAC1_Init 0 */

  DAC_ChannelConfTypeDef sConfig = {0};

  /* USER CODE BEGIN DAC1_Init 1 */

  /* USER CODE END DAC1_Init 1 */

  /** DAC Initialization
  */
  hdac1.Instance = DAC1;
  if (HAL_DAC_Init(&hdac1) != HAL_OK)
  {
    Error_Handler();
  }

  /** DAC channel OUT1 config
  */
  sConfig.DAC_HighFrequency = DAC_HIGH_FREQUENCY_INTERFACE_MODE_AUTOMATIC;
  sConfig.DAC_DMADoubleDataMode = DISABLE;
  sConfig.DAC_SignedFormat = DISABLE;
  sConfig.DAC_SampleAndHold = DAC_SAMPLEANDHOLD_DISABLE;
  sConfig.DAC_Trigger = DAC_TRIGGER_NONE;
  sConfig.DAC_Trigger2 = DAC_TRIGGER_NONE;
  sConfig.DAC_OutputBuffer = DAC_OUTPUTBUFFER_DISABLE;
  sConfig.DAC_ConnectOnChipPeripheral = DAC_CHIPCONNECT_INTERNAL;
  sConfig.DAC_UserTrimming = DAC_TRIMMING_FACTORY;
  if (HAL_DAC_ConfigChannel(&hdac1, &sConfig, DAC_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN DAC1_Init 2 */

  /* USER CODE END DAC1_Init 2 */

}

/**
  * @brief I2C3 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2C3_Init(void)
{

  /* USER CODE BEGIN I2C3_Init 0 */

  /* USER CODE END I2C3_Init 0 */

  /* USER CODE BEGIN I2C3_Init 1 */

  /* USER CODE END I2C3_Init 1 */
  hi2c3.Instance = I2C3;
  hi2c3.Init.Timing = 0x40B285C2;
  hi2c3.Init.OwnAddress1 = 0;
  hi2c3.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c3.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c3.Init.OwnAddress2 = 0;
  hi2c3.Init.OwnAddress2Masks = I2C_OA2_NOMASK;
  hi2c3.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c3.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c3) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Analogue filter
  */
  if (HAL_I2CEx_ConfigAnalogFilter(&hi2c3, I2C_ANALOGFILTER_ENABLE) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Digital filter
  */
  if (HAL_I2CEx_ConfigDigitalFilter(&hi2c3, 0) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2C3_Init 2 */

  /* USER CODE END I2C3_Init 2 */

}

/**
  * @brief SPI1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_SPI1_Init(void)
{

  /* USER CODE BEGIN SPI1_Init 0 */

  /* USER CODE END SPI1_Init 0 */

  /* USER CODE BEGIN SPI1_Init 1 */

  /* USER CODE END SPI1_Init 1 */
  /* SPI1 parameter configuration*/
  hspi1.Instance = SPI1;
  hspi1.Init.Mode = SPI_MODE_MASTER;
  hspi1.Init.Direction = SPI_DIRECTION_1LINE;
  hspi1.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi1.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi1.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi1.Init.NSS = SPI_NSS_SOFT;
  hspi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_4;  /* 128MHz/4 = 32MHz */
  hspi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi1.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi1.Init.CRCPolynomial = 7;
  hspi1.Init.CRCLength = SPI_CRC_LENGTH_DATASIZE;
  hspi1.Init.NSSPMode = SPI_NSS_PULSE_ENABLE;
  if (HAL_SPI_Init(&hspi1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN SPI1_Init 2 */

  /* USER CODE END SPI1_Init 2 */

}

/**
  * @brief TIM8 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM8_Init(void)
{

  /* USER CODE BEGIN TIM8_Init 0 */

  /* USER CODE END TIM8_Init 0 */

  TIM_MasterConfigTypeDef sMasterConfig = {0};
  TIM_OC_InitTypeDef sConfigOC = {0};
  TIM_BreakDeadTimeConfigTypeDef sBreakDeadTimeConfig = {0};

  /* USER CODE BEGIN TIM8_Init 1 */

  /* USER CODE END TIM8_Init 1 */
  htim8.Instance = TIM8;
  htim8.Init.Prescaler = 127;  /* 128MHz/128 = 1MHz buzzer timer clock */
  htim8.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim8.Init.Period = 65535;
  htim8.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim8.Init.RepetitionCounter = 0;
  htim8.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_PWM_Init(&htim8) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterOutputTrigger2 = TIM_TRGO2_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim8, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 0;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
  sConfigOC.OCNPolarity = TIM_OCNPOLARITY_HIGH;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  sConfigOC.OCIdleState = TIM_OCIDLESTATE_RESET;
  sConfigOC.OCNIdleState = TIM_OCNIDLESTATE_RESET;
  if (HAL_TIM_PWM_ConfigChannel(&htim8, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  sBreakDeadTimeConfig.OffStateRunMode = TIM_OSSR_DISABLE;
  sBreakDeadTimeConfig.OffStateIDLEMode = TIM_OSSI_DISABLE;
  sBreakDeadTimeConfig.LockLevel = TIM_LOCKLEVEL_OFF;
  sBreakDeadTimeConfig.DeadTime = 0;
  sBreakDeadTimeConfig.BreakState = TIM_BREAK_DISABLE;
  sBreakDeadTimeConfig.BreakPolarity = TIM_BREAKPOLARITY_HIGH;
  sBreakDeadTimeConfig.BreakFilter = 0;
  sBreakDeadTimeConfig.BreakAFMode = TIM_BREAK_AFMODE_INPUT;
  sBreakDeadTimeConfig.Break2State = TIM_BREAK2_DISABLE;
  sBreakDeadTimeConfig.Break2Polarity = TIM_BREAK2POLARITY_HIGH;
  sBreakDeadTimeConfig.Break2Filter = 0;
  sBreakDeadTimeConfig.Break2AFMode = TIM_BREAK_AFMODE_INPUT;
  sBreakDeadTimeConfig.AutomaticOutput = TIM_AUTOMATICOUTPUT_DISABLE;
  if (HAL_TIMEx_ConfigBreakDeadTime(&htim8, &sBreakDeadTimeConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM8_Init 2 */

  /* USER CODE END TIM8_Init 2 */
  HAL_TIM_MspPostInit(&htim8);

}

/**
  * @brief TIM15 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM15_Init(void)
{

  /* USER CODE BEGIN TIM15_Init 0 */

  /* USER CODE END TIM15_Init 0 */

  TIM_MasterConfigTypeDef sMasterConfig = {0};
  TIM_OC_InitTypeDef sConfigOC = {0};
  TIM_BreakDeadTimeConfigTypeDef sBreakDeadTimeConfig = {0};

  /* USER CODE BEGIN TIM15_Init 1 */

  /* USER CODE END TIM15_Init 1 */
  htim15.Instance = TIM15;
  htim15.Init.Prescaler = 0;
  htim15.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim15.Init.Period = 65535;
  htim15.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim15.Init.RepetitionCounter = 0;
  htim15.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_PWM_Init(&htim15) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim15, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 0;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
  sConfigOC.OCNPolarity = TIM_OCNPOLARITY_LOW;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  sConfigOC.OCIdleState = TIM_OCIDLESTATE_RESET;
  sConfigOC.OCNIdleState = TIM_OCNIDLESTATE_RESET;
  if (HAL_TIM_PWM_ConfigChannel(&htim15, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  sBreakDeadTimeConfig.OffStateRunMode = TIM_OSSR_DISABLE;
  sBreakDeadTimeConfig.OffStateIDLEMode = TIM_OSSI_DISABLE;
  sBreakDeadTimeConfig.LockLevel = TIM_LOCKLEVEL_OFF;
  sBreakDeadTimeConfig.DeadTime = 0;
  sBreakDeadTimeConfig.BreakState = TIM_BREAK_DISABLE;
  sBreakDeadTimeConfig.BreakPolarity = TIM_BREAKPOLARITY_HIGH;
  sBreakDeadTimeConfig.BreakFilter = 0;
  sBreakDeadTimeConfig.AutomaticOutput = TIM_AUTOMATICOUTPUT_DISABLE;
  if (HAL_TIMEx_ConfigBreakDeadTime(&htim15, &sBreakDeadTimeConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM15_Init 2 */

  /* USER CODE END TIM15_Init 2 */
  HAL_TIM_MspPostInit(&htim15);

}

/**
  * @brief UCPD1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_UCPD1_Init(void)
{

  /* USER CODE BEGIN UCPD1_Init 0 */

  /* USER CODE END UCPD1_Init 0 */

  LL_GPIO_InitTypeDef GPIO_InitStruct = {0};

  /* Peripheral clock enable */
  LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_UCPD1);

  LL_AHB2_GRP1_EnableClock(LL_AHB2_GRP1_PERIPH_GPIOB);
  /**UCPD1 GPIO Configuration
  PB4   ------> UCPD1_CC2
  PB6   ------> UCPD1_CC1
  */
  GPIO_InitStruct.Pin = LL_GPIO_PIN_4;
  GPIO_InitStruct.Mode = LL_GPIO_MODE_ANALOG;
  GPIO_InitStruct.Pull = LL_GPIO_PULL_NO;
  LL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  GPIO_InitStruct.Pin = LL_GPIO_PIN_6;
  GPIO_InitStruct.Mode = LL_GPIO_MODE_ANALOG;
  GPIO_InitStruct.Pull = LL_GPIO_PULL_NO;
  LL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  /* UCPD1 DMA Init */

  /* UCPD1_RX Init */
  LL_DMA_SetPeriphRequest(DMA1, LL_DMA_CHANNEL_1, LL_DMAMUX_REQ_UCPD1_RX);

  LL_DMA_SetDataTransferDirection(DMA1, LL_DMA_CHANNEL_1, LL_DMA_DIRECTION_PERIPH_TO_MEMORY);

  LL_DMA_SetChannelPriorityLevel(DMA1, LL_DMA_CHANNEL_1, LL_DMA_PRIORITY_LOW);

  LL_DMA_SetMode(DMA1, LL_DMA_CHANNEL_1, LL_DMA_MODE_NORMAL);

  LL_DMA_SetPeriphIncMode(DMA1, LL_DMA_CHANNEL_1, LL_DMA_PERIPH_NOINCREMENT);

  LL_DMA_SetMemoryIncMode(DMA1, LL_DMA_CHANNEL_1, LL_DMA_MEMORY_INCREMENT);

  LL_DMA_SetPeriphSize(DMA1, LL_DMA_CHANNEL_1, LL_DMA_PDATAALIGN_BYTE);

  LL_DMA_SetMemorySize(DMA1, LL_DMA_CHANNEL_1, LL_DMA_MDATAALIGN_BYTE);

  /* UCPD1_TX Init */
  LL_DMA_SetPeriphRequest(DMA1, LL_DMA_CHANNEL_2, LL_DMAMUX_REQ_UCPD1_TX);

  LL_DMA_SetDataTransferDirection(DMA1, LL_DMA_CHANNEL_2, LL_DMA_DIRECTION_MEMORY_TO_PERIPH);

  LL_DMA_SetChannelPriorityLevel(DMA1, LL_DMA_CHANNEL_2, LL_DMA_PRIORITY_LOW);

  LL_DMA_SetMode(DMA1, LL_DMA_CHANNEL_2, LL_DMA_MODE_NORMAL);

  LL_DMA_SetPeriphIncMode(DMA1, LL_DMA_CHANNEL_2, LL_DMA_PERIPH_NOINCREMENT);

  LL_DMA_SetMemoryIncMode(DMA1, LL_DMA_CHANNEL_2, LL_DMA_MEMORY_INCREMENT);

  LL_DMA_SetPeriphSize(DMA1, LL_DMA_CHANNEL_2, LL_DMA_PDATAALIGN_BYTE);

  LL_DMA_SetMemorySize(DMA1, LL_DMA_CHANNEL_2, LL_DMA_MDATAALIGN_BYTE);

  /* UCPD1 interrupt Init */
  NVIC_SetPriority(UCPD1_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(),0, 0));
  NVIC_EnableIRQ(UCPD1_IRQn);

  /* USER CODE BEGIN UCPD1_Init 1 */

  /* USER CODE END UCPD1_Init 1 */
  /* USER CODE BEGIN UCPD1_Init 2 */

  /* USER CODE END UCPD1_Init 2 */

}

/**
  * @brief USART2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART2_UART_Init(void)
{

  /* USER CODE BEGIN USART2_Init 0 */

  /* USER CODE END USART2_Init 0 */

  /* USER CODE BEGIN USART2_Init 1 */

  /* USER CODE END USART2_Init 1 */
  huart2.Instance = USART2;
  huart2.Init.BaudRate = 115200;
  huart2.Init.WordLength = UART_WORDLENGTH_8B;
  huart2.Init.StopBits = UART_STOPBITS_1;
  huart2.Init.Parity = UART_PARITY_NONE;
  huart2.Init.Mode = UART_MODE_TX_RX;
  huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart2.Init.OverSampling = UART_OVERSAMPLING_16;
  huart2.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
  huart2.Init.ClockPrescaler = UART_PRESCALER_DIV1;
  huart2.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
  if (HAL_HalfDuplex_Init(&huart2) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_UARTEx_SetTxFifoThreshold(&huart2, UART_TXFIFO_THRESHOLD_1_8) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_UARTEx_SetRxFifoThreshold(&huart2, UART_RXFIFO_THRESHOLD_1_8) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_UARTEx_DisableFifoMode(&huart2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART2_Init 2 */

  /* USER CODE END USART2_Init 2 */

}

/**
  * Enable DMA controller clock
  */
static void MX_DMA_Init(void)
{

  /* DMA controller clock enable */
  __HAL_RCC_DMAMUX1_CLK_ENABLE();
  __HAL_RCC_DMA1_CLK_ENABLE();

  /* DMA interrupt init */
  /* DMA1_Channel1_IRQn interrupt configuration */
  NVIC_SetPriority(DMA1_Channel1_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(),0, 0));
  NVIC_EnableIRQ(DMA1_Channel1_IRQn);
  /* DMA1_Channel2_IRQn interrupt configuration */
  NVIC_SetPriority(DMA1_Channel2_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(),0, 0));
  NVIC_EnableIRQ(DMA1_Channel2_IRQn);
  /* DMA1_Channel3_IRQn interrupt configuration — SPI1 TX for LCD */
  NVIC_SetPriority(DMA1_Channel3_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(),1, 0));
  NVIC_EnableIRQ(DMA1_Channel3_IRQn);

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOF_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(TFT_CS_GPIO_Port, TFT_CS_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOC, TFT_DC_Pin, GPIO_PIN_RESET);
  /* BLEED_CTRL HIGH at boot — actively discharge output caps while output
   * is off.  Output_Enable() will clear it when the output is turned on. */
  HAL_GPIO_WritePin(BLEED_CTRL_GPIO_Port, BLEED_CTRL_Pin, GPIO_PIN_SET);

  /*Configure GPIO pin Output Level — LTC4368 SHDN low = output disabled at boot */
  HAL_GPIO_WritePin(LTC4368_SHDN_GPIO_Port, LTC4368_SHDN_Pin, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(TFT_RESET_GPIO_Port, TFT_RESET_Pin, GPIO_PIN_RESET);
#if AXXPD_HW_REV14
  /* INA310 RESET (rev 1.4): HIGH = LATCH mode (2026-10-10 architecture — the
   * INA310 is the primary breaker; see the fast-trip comment block up top).
   * Boot LOW first (transparent) for one moment so any comparator state from
   * the power ramp is cleared, then latch mode is selected right after
   * HAL_GPIO_Init below. The IC's internal 2M pulldown holds transparent
   * until we drive the pin, so the power-up default is fail-safe. */
  HAL_GPIO_WritePin(INA310_RST_GPIO_Port, INA310_RST_Pin, GPIO_PIN_RESET);
#endif

  /*Configure GPIO pin : LTC4368_SHDN_Pin (PA1) — push-pull output for output switch */
  GPIO_InitStruct.Pin = LTC4368_SHDN_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LTC4368_SHDN_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : V_BIT_1_Pin V_BIT_2_Pin V_BIT_3_Pin */
  GPIO_InitStruct.Pin = V_BIT_1_Pin|V_BIT_2_Pin|V_BIT_3_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);

  /*Configure GPIO pin : TPD4S480_FLT_Pin — active-low, detect fault onset */
  GPIO_InitStruct.Pin = TPD4S480_FLT_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(TPD4S480_FLT_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : LTC4368_FLT_Pin — active-low open-drain, detect fault onset */
  GPIO_InitStruct.Pin = LTC4368_FLT_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(LTC4368_FLT_GPIO_Port, &GPIO_InitStruct);

#if AXXPD_HW_REV14
  /*Configure GPIO pin : INA310_RST_Pin (PA2) — push-pull output (rev 1.4) */
  GPIO_InitStruct.Pin = INA310_RST_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(INA310_RST_GPIO_Port, &GPIO_InitStruct);
  /* Select LATCH mode (and stay there; cleared only by ina310_clear_latch()). */
  HAL_GPIO_WritePin(INA310_RST_GPIO_Port, INA310_RST_Pin, GPIO_PIN_SET);

  /*Configure GPIO pin : INA310_ALERT_Pin (PA0) — rising edge = fast overcurrent trip.
   * Idles LOW (external pull), latches HIGH on trip (latch mode). No internal pull
   * (external 10k pull-up + open-drain define the idle state). */
  GPIO_InitStruct.Pin = INA310_ALERT_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_RISING;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(INA310_ALERT_GPIO_Port, &GPIO_InitStruct);
#else
  /* Pre-1.4 board: PA0/PA2 are unconnected. PA0 must NOT be an EXTI source — a
   * floating pin would fake overcurrent trips. Park both as inputs pulled low. */
  GPIO_InitStruct.Pin = INA310_ALERT_Pin | INA310_RST_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_PULLDOWN;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);
#endif

  /* Enable EXTI NVIC for all fault pins */
#if AXXPD_HW_REV14
  HAL_NVIC_SetPriority(EXTI0_IRQn, 1, 0);       /* INA310_ALERT (PA0) fast OCP */
  HAL_NVIC_EnableIRQ(EXTI0_IRQn);
#endif
  HAL_NVIC_SetPriority(EXTI1_IRQn, 1, 0);       /* TPD4S480_FLT (PF1) */
  HAL_NVIC_EnableIRQ(EXTI1_IRQn);
  HAL_NVIC_SetPriority(EXTI3_IRQn, 1, 0);       /* LTC4368_FLT (PA3) */
  HAL_NVIC_EnableIRQ(EXTI3_IRQn);
  HAL_NVIC_SetPriority(EXTI9_5_IRQn, 1, 0);     /* LM5166_FGOOD (PB9) */
  HAL_NVIC_EnableIRQ(EXTI9_5_IRQn);
  HAL_NVIC_SetPriority(EXTI15_10_IRQn, 1, 0);   /* INA228_ALERT (PB11) */
  HAL_NVIC_EnableIRQ(EXTI15_10_IRQn);

  /*Configure GPIO pin : TFT_CS_Pin */
  GPIO_InitStruct.Pin = TFT_CS_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(TFT_CS_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : TFT_DC_Pin BLEED_CTRL_Pin */
  GPIO_InitStruct.Pin = TFT_DC_Pin|BLEED_CTRL_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);

  /*Configure GPIO pin : TFT_RESET_Pin */
  GPIO_InitStruct.Pin = TFT_RESET_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(TFT_RESET_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : INA228_ALERT_Pin LM5166_FGOOD_Pin — fault EXTI */
  /* Both are open-drain outputs on their respective ICs — pull-up required */
  GPIO_InitStruct.Pin = INA228_ALERT_Pin|LM5166_FGOOD_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  /*Configure GPIO pins : SW_1_Pin SW_2_Pin SW_3_Pin SW_4_Pin — polled buttons */
  GPIO_InitStruct.Pin = SW_1_Pin|SW_2_Pin|SW_3_Pin|SW_4_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */

/* ---------------------------------------------------------------------------
 * Fault-suppression window + fault clear (single owners, 2026-11-15).
 * PDO/transition/disable writers use Fault_SuppressFor(): it only EXTENDS the
 * window. Output_Enable and the OCP retry re-arm use Fault_SuppressExact()
 * (exact 100 ms, may truncate a PDO window — see Output_Enable). Wrap safety: Fault_ConfirmTick() re-anchors a deadline that
 * expired more than ~12 days ago, so the signed (until - now) > 0 tests used
 * everywhere can never read a long-expired deadline as "suppressed" again.
 * ---------------------------------------------------------------------------*/
void Fault_SuppressFor(uint32_t ms) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint32_t now = HAL_GetTick();
    uint32_t until = now + ms;
    if ((int32_t)(g_fault_suppress_until - now) <= 0 ||      /* not active */
        (int32_t)(until - g_fault_suppress_until) > 0)       /* or later   */
        g_fault_suppress_until = until;
    __set_PRIMASK(primask);
}

/* Set the window to exactly now+ms (Output_Enable / OCP retry re-arm only). */
void Fault_SuppressExact(uint32_t ms) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    g_fault_suppress_until = HAL_GetTick() + ms;
    __set_PRIMASK(primask);
}

void Fault_Clear(void) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    g_hw_fault = 0;
    g_fault_source = FAULT_NONE;
    g_fault_pending_beep = 0;
    g_comp_ovp_pending_tick = 0U;
    g_tpd_flt_pending_tick = 0U;
    g_ina_alert_pending_tick = 0U;
    __set_PRIMASK(primask);
    INA228_ClearAlertLatch(&g_ina);  /* I2C — outside the critical section */
}

/* ---------------------------------------------------------------------------
 * Output Enable / Disable — controls LTC4368 via PA1 (LTC4368_SHDN).
 * High = enabled (SHDN de-asserted), Low = disabled (SHDN asserted).
 * Switched from TIM15 CH1N PWM to plain GPIO for reliable bringup.
 * ---------------------------------------------------------------------------*/
void Output_Enable(void) {
    /* Inrush window — kept EQUAL to OCP_RETRY_SUPPRESS_MS so the first retry
     * gap matches the later ones (retuned 2026-10-09, was 1000U; a latched FLT
     * is only discovered when this closes, see OCP retry comments). PDO
     * transitions keep their own longer windows (axxpd_main/cli). */
    /* [FIX 2026-11-15 review] EXACT window (may truncate a running PDO window,
     * as the pre-audit code did): a longer window would leave SW OCP blind and
     * discover a latched FLT late (see 2026-10-09 retune). */
    Fault_SuppressExact(OCP_RETRY_SUPPRESS_MS);
    g_hw_fault = 0;
    g_fault_source = FAULT_NONE;
    ocp_retry_count = 0;
    ocp_retry_pending = 0;
    cc_low_since = 0;
    /* Fresh output-enable — clear rev 1.4 fast-trip / dV-progress state so a new
     * session starts from a known baseline (no stale "cap charging" flag), and
     * release a possibly-latched INA310 clamp (SHDN is low until below). */
    ina310_clear_latch();
    g_ocp_allow_extra = 0;
    g_ocp_retry_vout_prev = -1.0f;
    g_ocp_noprogress = 0;
    g_ocp_total_retries = 0;
    swovp_since = 0U;   /* [FIX 2026-11-15] M4: fresh dwell trackers per session */
    vlost_since = 0U;
    swovp_ref   = 0.0f; /* [FIX 2026-11-27] P5: no OVP reference held over from the last session */
    opp_over_n  = 0U;
    HAL_GPIO_WritePin(BLEED_CTRL_GPIO_Port, BLEED_CTRL_Pin, GPIO_PIN_RESET);
    /* Drive SHDN high. [FIX 2026-11-15] PA1 is a plain GPIO output from init
     * (restored after MX_TIM15_Init) — no per-call HAL_GPIO_Init needed. */
    HAL_GPIO_WritePin(LTC4368_SHDN_GPIO_Port, LTC4368_SHDN_Pin, GPIO_PIN_SET);
    g_output_enabled = 1;
    /* [FIX 2026-08-01] Reset-surviving breadcrumb: output is now live. If an
     * abnormal reset (BOR/IWDG) hits before Output_Disable clears this, the
     * next boot suppresses the power_on_boot autostart once. Deliberately NOT
     * cleared by the OCP-retry SHDN cut (which bypasses Output_Disable) — the
     * output is still logically "on" during a retry cycle. */
    BKP_OUTPUT_ON_REG = BKP_OUTPUT_ON_MAGIC;
    g_output_enable_tick = HAL_GetTick();
    if (Settings_GetTimerSeconds() > 0) Timer_Start();
}

/* Guarded enable for remote (CLI/SCPI) callers — enforces the same
 * re-enable protections as the POWER button path, which were previously
 * bypassed when controlling the output over serial:
 *   0 = enabled OK (or already enabled — no-op)
 *   1 = blocked by the MOSFET toggle cooldown (1.5 s between enables,
 *       prevents gate-ramp thermal stress from rapid on/off cycling)
 *   2 = blocked by thermal cooldown (board still above 75 C)
 *   3 = blocked by a latched hardware fault (issue 'clear' first) */
uint8_t Output_Enable_Guarded(void) {
    /* [FIX 2026-08-02] Refuse a remote enable while a hardware fault is
     * latched. Output_Enable() unconditionally clears g_hw_fault and opens a
     * 1 s protection-suppression window, so a bare remote `on`/:OUTP ON used
     * to silently discard the latched fault and re-energize straight into
     * whatever tripped it. The front panel already refuses PWR presses while
     * faulted (button handler in the main loop — only SELECT clears); this
     * brings the remote path in line: the fault stays latched and the output
     * stays OFF until an explicit `clear`. NOTE: today's cli.cpp callers only
     * know codes 1/2 and report anything else as success — the output still
     * remains safely off (Output_Enable is never called) and the fault/output
     * invariant in the main loop re-syncs g_output_enabled, but cli.cpp
     * should be taught code 3 for a truthful "blocked" message. */
    if (g_hw_fault)
        return 3;
    /* [FIX 2026-11-15] I3: already on -> success WITHOUT re-running
     * Output_Enable() (a CLI `on` while on used to re-open the suppression
     * window, zero the OCP retry/dV-progress state and pulse the INA310 RST
     * with the output live). */
    if (g_output_enabled)
        return 0;
    if (g_ntc_temp >= THERMAL_COOLDOWN_C)
        return 2;
    if ((uint32_t)(HAL_GetTick() - g_output_enable_tick) < OUTPUT_TOGGLE_COOLDOWN_MS)
        return 1;   /* [FIX 2026-11-15] I3: unsigned elapsed-time compare */
    Output_Enable();
    return 0;
}

/* ISR-safe output disable — GPIO + bleed only, no flash writes.
 * Safe to call from COMP1/EXTI ISR context. Sets g_save_on_disable
 * so the main loop can do the deferred settings save. */
void Output_Disable_ISR(void) {
    Fault_SuppressFor(500U);
    /* Drive SHDN low via PA1 GPIO */
    HAL_GPIO_WritePin(LTC4368_SHDN_GPIO_Port, LTC4368_SHDN_Pin, GPIO_PIN_RESET);
    /* Enable bleed resistor to discharge output caps */
    HAL_GPIO_WritePin(BLEED_CTRL_GPIO_Port, BLEED_CTRL_Pin, GPIO_PIN_SET);
    g_output_enabled = 0;
    /* [FIX 2026-10-31, Critical] abort any in-flight OCP retry so a disable
     * landing in the ~30 ms retry gap can't leave ocp_retry_pending set and
     * silently re-energize the output on the next main-loop re-arm pass. */
    ocp_retry_pending = 0;
    ocp_retry_count   = 0;
    g_ocp_allow_extra = 0;
    g_ocp_retry_vout_prev = -1.0f;
    g_ocp_noprogress  = 0;
    BKP_OUTPUT_ON_REG = 0U;  /* [FIX 2026-08-01] clear output-on breadcrumb */
    Timer_Stop();
    g_save_on_disable = 1;
}

void Output_Disable(void) {
    /* Suppress fault ISRs during discharge transient — the LM5166 PGOOD
     * and COMP1 OVP can glitch as the output caps discharge. */
    Fault_SuppressFor(500U);
    /* Drive SHDN low via PA1 GPIO (plain output since init) */
    HAL_GPIO_WritePin(LTC4368_SHDN_GPIO_Port, LTC4368_SHDN_Pin, GPIO_PIN_RESET);
    /* Enable bleed resistor to discharge output caps */
    HAL_GPIO_WritePin(BLEED_CTRL_GPIO_Port, BLEED_CTRL_Pin, GPIO_PIN_SET);
    g_output_enabled = 0;
    /* [FIX 2026-10-31, Critical] abort any in-flight OCP retry (see Output_Disable_ISR). */
    ocp_retry_pending = 0;
    ocp_retry_count   = 0;
    g_ocp_allow_extra = 0;
    g_ocp_retry_vout_prev = -1.0f;
    g_ocp_noprogress  = 0;
    BKP_OUTPUT_ON_REG = 0U;  /* [FIX 2026-08-01] clear output-on breadcrumb */
    Timer_Stop();
    /* Save last voltage/current for remember-boot feature */
    {
        uint32_t lv = (uint32_t)(axxpd_get_negotiated_v() * 1000.0f);
        uint32_t la = (uint32_t)(axxpd_get_negotiated_a() * 1000.0f);
        if (lv >= 3300 && !s_skip_last_save) Settings_SaveLastSettings(lv, la);
    }
}

/* ---------------------------------------------------------------------------
 * OVP — software-adjustable threshold via DAC1_CH1 → COMP1_INM
 * V_SENSE (PB1) feeds COMP1_INP through a resistor divider.
 * DAC sets the reference voltage that COMP1 compares against.
 * ---------------------------------------------------------------------------*/
static volatile uint32_t s_ovp_dac_code = 4095U;   /* last commanded threshold code */

void OVP_SetThreshold(uint32_t vbus_max_mv) {
    /* DAC output voltage = vbus_max_mv * divider_ratio
     * DAC code = (dac_voltage / VREF) * 4095
     * VREF = 3.3V on G4 */
    float dac_v = (float)vbus_max_mv / 1000.0f * OVP_DIVIDER_RATIO;
    uint32_t code = (uint32_t)(dac_v / 3.3f * 4095.0f + 0.5f);
    if (code > 4095) code = 4095;
    s_ovp_dac_code = code;
    HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, code);
}

/* [FIX 2026-11-15] ESD self-heal for the OVP comparator chain (main loop,
 * ~100 ms). A close-range piezo spark held COMP1 high for >1 ms at a 5 V
 * output with a 55 V limit — physically impossible as a real OVP, so the
 * spark upset the COMP1/DAC1 chain. Re-assert the DAC threshold and the
 * DAC/COMP enables periodically so a corrupted register heals instead of
 * staying wrong. Idempotent writes; no output glitch. */
static uint32_t s_comp1_csr_cfg = 0U;   /* golden COMP1 CSR (VALUE bit masked) */

void OVP_SaveCompConfig(void) {
    s_comp1_csr_cfg = COMP1->CSR & ~COMP_CSR_VALUE;
}

/* Returns 1 if the COMP1/DAC1 OVP chain matches its commanded config, else
 * rewrites it and returns 0. Raw register access only (HAL_COMP_Start is a
 * no-op once the handle is BUSY). Safe from SysTick with IRQs masked and
 * from the main loop: hdac1/hcomp1 are never written from another ISR. */
static int ovp_chain_check_heal(void) {
    int ok = 1;
    uint32_t code = s_ovp_dac_code;
    if ((DAC1->DHR12R1 & 0xFFFU) != code || (DAC1->DOR1 & DAC_DOR1_DACC1DOR) != code) {
        DAC1->DHR12R1 = code;              /* TEN=0: also reloads DOR */
        ok = 0;
    }
    if ((DAC1->CR & DAC_CR_EN1) == 0U) { DAC1->CR |= DAC_CR_EN1; ok = 0; }
    if (s_comp1_csr_cfg != 0U && (COMP1->CSR & COMP_CSR_LOCK) == 0U &&
        (COMP1->CSR & ~COMP_CSR_VALUE) != s_comp1_csr_cfg) {
        COMP1->CSR = s_comp1_csr_cfg;
        ok = 0;
    }
    return ok;
}

static void OVP_RefreshHw(void) {
    (void)ovp_chain_check_heal();
}

/* [FIX 2026-11-14] COMP1 OVP confirm-before-latch (ESD false trip).
 * Touching the metal enclosure after walking on carpet latched "OVP (COMP1)"
 * on the bench: the discharge bounces the board ground for ~100s of ns and
 * the unfiltered rising-edge IRQ latched on that single spike (at low OVP
 * settings the PB1 trip point is only ~0.3 V; ~1.2 V at the 55 V default).
 * Two stages:
 *  1. IRQ: arm a pending trip only (see HAL_COMP_TriggerCallback for why the
 *     original ~16 us instant-latch stage was removed).
 *  2. SysTick (1 ms): LEVEL-based, not edge-based — COMP1 HIGH while the
 *     output is on/unsuppressed arms a pending trip even if its edge was lost
 *     (e.g. inside a PDO-transition window); still HIGH on the next 1 ms
 *     samples (>=1-2 ms persistence) -> latch. A LOW sample discards it and
 *     counts a glitch; a burst of COMP_OVP_BURST_N glitches within
 *     COMP_OVP_BURST_MS also latches (OVP chattering at the threshold). */
#define COMP_OVP_CONFIRM_MS   2U
#define COMP_OVP_BURST_N      5U
#define COMP_OVP_BURST_MS     100U
static volatile uint32_t g_comp_ovp_pending_tick = 0U;  /* 0 = none armed */
volatile uint32_t g_comp_ovp_glitches = 0U;             /* rejected transients (lifetime) */
volatile uint8_t  g_comp_ovp_latch_why = 0U;            /* last latch: 1=sustained high, 2=glitch burst */
static uint32_t s_comp_ovp_burst_n = 0U, s_comp_ovp_burst_t0 = 0U;

/* Caller must have IRQs masked. */
static void comp_ovp_latch(uint8_t why) {
    g_comp_ovp_latch_why = why;
    g_comp_ovp_pending_tick = 0U;
    s_comp_ovp_burst_n = 0U;
    fault_latch_isr(FAULT_COMP_OVP, meas_mv(), meas_ma());
}

static void comp_ovp_arm(void) {
    if (g_comp_ovp_pending_tick == 0U) {
        uint32_t now = HAL_GetTick();
        g_comp_ovp_pending_tick = now ? now : 1U;
    }
}

static inline int comp_ovp_active(uint32_t now) {
    return g_output_enabled && !g_hw_fault &&
           (int32_t)(g_fault_suppress_until - now) <= 0;
}

/* Called from SysTick_Handler (lowest priority) every 1 ms. */
void OVP_CompConfirmTick(void) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint32_t now = HAL_GetTick();
    if (!comp_ovp_active(now)) {
        g_comp_ovp_pending_tick = 0U;   /* output off / faulted / transition */
        __set_PRIMASK(primask);
        return;
    }
    uint8_t high = (HAL_COMP_GetOutputLevel(&hcomp1) == COMP_OUTPUT_LEVEL_HIGH);
    uint32_t armed = g_comp_ovp_pending_tick;
    if (armed == 0U) {
        if (high) comp_ovp_arm();       /* level-based arm: no edge needed */
    } else if (!high) {
        g_comp_ovp_pending_tick = 0U;   /* gone again — transient, not OVP */
        g_comp_ovp_glitches++;
        if (s_comp_ovp_burst_n == 0U || (now - s_comp_ovp_burst_t0) > COMP_OVP_BURST_MS) {
            s_comp_ovp_burst_n = 1U;
            s_comp_ovp_burst_t0 = now;
        } else if (++s_comp_ovp_burst_n >= COMP_OVP_BURST_N) {
            comp_ovp_latch(2U);         /* chattering at the threshold = real */
        }
    } else if ((now - armed) >= COMP_OVP_CONFIRM_MS) {
        if (ovp_chain_check_heal()) {
            comp_ovp_latch(1U);         /* sustained, chain intact — genuine OVP */
        } else {
            /* A spark corrupted the DAC/COMP config (held COMP1 high >1 ms at
             * 5 V out / 55 V limit on the bench). Healed — count, re-arm. */
            g_comp_ovp_pending_tick = 0U;
            g_comp_ovp_glitches++;
        }
    }
    __set_PRIMASK(primask);
}

/* [FIX 2026-11-15] TPD4S480 FLT confirm-before-latch — same ESD scheme as
 * COMP1 above. FLT (PF1, active-low, internal pull-up only): the falling-edge
 * EXTI arms a pending trip (edge-only, as before); SysTick re-checks the level
 * every 1 ms; still low after TPD_FLT_CONFIRM_MS -> latch; high
 * again first -> transient, counted in g_tpd_flt_glitches. A burst of
 * TPD_FLT_BURST_N glitches within TPD_FLT_BURST_MS also latches. */
#define TPD_FLT_CONFIRM_MS   5U
#define TPD_FLT_BURST_N      5U
#define TPD_FLT_BURST_MS     100U
static volatile uint32_t g_tpd_flt_pending_tick = 0U;
volatile uint32_t g_tpd_flt_glitches = 0U;
static uint32_t s_tpd_burst_n = 0U, s_tpd_burst_t0 = 0U;

static void tpd_flt_arm(void) {
    if (g_tpd_flt_pending_tick == 0U) {
        uint32_t now = HAL_GetTick();
        g_tpd_flt_pending_tick = now ? now : 1U;
    }
}

static void tpd_flt_latch(void) {   /* IRQs masked by caller */
    g_tpd_flt_pending_tick = 0U;
    s_tpd_burst_n = 0U;
    fault_latch_isr(FAULT_TPD4S480, 0, 0);
}

static void tpd_flt_confirm_tick(uint32_t now) {   /* IRQs masked by caller */
    if (!g_output_enabled || g_hw_fault) { g_tpd_flt_pending_tick = 0U; return; }
    /* Suppression window (PDO/EPR transition, retry, enable): HOLD a pending
     * trip and re-check once the window closes — FLT is edge-armed, so
     * clearing it here would lose a fault that stays low (review 2026-11-15). */
    if ((int32_t)(g_fault_suppress_until - now) > 0) return;
    uint8_t low = (HAL_GPIO_ReadPin(TPD4S480_FLT_GPIO_Port, TPD4S480_FLT_Pin) == GPIO_PIN_RESET);
    uint32_t armed = g_tpd_flt_pending_tick;
    if (armed == 0U) {
        return;   /* EDGE-armed only (EXTI): a FLT that idles low in some normal
                   * state was never acted on by the old edge-only code — level
                   * arming could turn that into a new nuisance latch. */
    } else if (!low) {
        g_tpd_flt_pending_tick = 0U;
        g_tpd_flt_glitches++;
        if (s_tpd_burst_n == 0U || (now - s_tpd_burst_t0) > TPD_FLT_BURST_MS) {
            s_tpd_burst_n = 1U;
            s_tpd_burst_t0 = now;
        } else if (++s_tpd_burst_n >= TPD_FLT_BURST_N) {
            tpd_flt_latch();
        }
    } else if ((now - armed) >= TPD_FLT_CONFIRM_MS) {
        tpd_flt_latch();
    }
}

/* [FIX 2026-11-21] INA228 ALERT confirm — same ESD scheme. ALERT (PB11) is
 * LATCHED in the INA228 (ALATCH), so a real over-limit holds the pin low until
 * firmware clears it; a spark on the trace only pulses it. The falling-edge
 * EXTI arms; SysTick dispatches the normal OCP retry policy if the pin is
 * still low INA_ALERT_CONFIRM_MS later, else counts a glitch. A pending trip is
 * DROPPED inside a suppression window: a latch left low across it is caught
 * by the main-loop ALERT level poll (clear latch, re-check) — no nuisance trip,
 * and the LTC4368 breaker covers hard faults in hardware meanwhile. */
#define INA_ALERT_CONFIRM_MS 2U
static volatile uint32_t g_ina_alert_pending_tick = 0U;
volatile uint32_t g_ina_alert_glitches = 0U;

static void ina_alert_arm(void) {
    if (g_ina_alert_pending_tick == 0U) {
        uint32_t now = HAL_GetTick();
        g_ina_alert_pending_tick = now ? now : 1U;
    }
}

static void ina_alert_confirm_tick(uint32_t now) {   /* IRQs masked by caller */
    uint32_t armed = g_ina_alert_pending_tick;
    if (armed == 0U) return;
    if (!g_output_enabled || g_hw_fault ||
        (int32_t)(g_fault_suppress_until - now) > 0) {
        g_ina_alert_pending_tick = 0U;
        return;
    }
    if (HAL_GPIO_ReadPin(INA228_ALERT_GPIO_Port, INA228_ALERT_Pin) != GPIO_PIN_RESET) {
        g_ina_alert_pending_tick = 0U;
        g_ina_alert_glitches++;
    } else if ((now - armed) >= INA_ALERT_CONFIRM_MS) {
        g_ina_alert_pending_tick = 0U;
        ocp_handle_trip(FAULT_INA228_OCP);
    }
}

/* SysTick (1 ms) entry for the confirm-before-latch paths. */
void Fault_ConfirmTick(void) {
    /* [FIX 2026-11-15 review] Vbus_InputMv sampling: start one ADC3 conversion
     * per 1 ms tick (LL masks the rs-type CR bits). */
    if (s_vbus_adc_running && (ADC3->CR & ADC_CR_ADSTART) == 0U)
        LL_ADC_REG_StartConversion(ADC3);
    {   /* suppression-deadline wrap guard (see Fault_SuppressFor) */
        uint32_t primask = __get_PRIMASK();
        __disable_irq();
        uint32_t now = HAL_GetTick();
        if ((int32_t)(now - g_fault_suppress_until) > 0x40000000)
            g_fault_suppress_until = now;
        __set_PRIMASK(primask);
    }
    OVP_CompConfirmTick();
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    tpd_flt_confirm_tick(HAL_GetTick());
    ina_alert_confirm_tick(HAL_GetTick());
    __set_PRIMASK(primask);
}

/* COMP1 trigger callback (NVIC prio 0) — V_SENSE crossed the DAC threshold.
 * [FIX 2026-11-15] ARM ONLY. The first version also latched at once if COMP1
 * stayed high across a ~16 us re-sample; a piezo-spark bench test showed an
 * ESD hit can hold COMP1 high longer than that (3 sparks rejected, the 4th
 * latched). All latching is now in OVP_CompConfirmTick (>= 1-2 ms high).
 * Accepted trade-off (Axel, 2026-11-15): OVP response us -> 1-2 ms. At the
 * 55 V default the LTC4368 hardware OVP trips at the same level in us; a PD
 * source's own slew limit makes a fast jump to a low user limit take ~ms
 * anyway. Proper fix = RC filter on PB1 (next board spin). */
void HAL_COMP_TriggerCallback(COMP_HandleTypeDef *hcomp) {
    if (hcomp->Instance == COMP1) {
        if (comp_ovp_active(HAL_GetTick())) comp_ovp_arm();
    }
}

/* Common OCP-trip handling for the LTC4368 and INA228 alert paths: soft-start
 * retry up to the configured limit, otherwise latch a fault. Caller must have
 * already confirmed g_output_enabled && !g_hw_fault. */
static void ocp_handle_trip(uint8_t fault_source) {
    uint8_t max_retries = Settings_GetOcpRetry();  /* 0=latch, 1=1x, 2=3x */
    uint8_t allowed = (max_retries == 0) ? 0
                    : (max_retries == 1) ? 1 : 3;
    uint32_t now = HAL_GetTick();

    /* Reset the counter only if the output survived a full retry cycle plus
     * margin since the last trip — i.e. the previous trip was genuinely just
     * inrush, not a sustained short re-tripping each cycle.  See
     * OCP_RETRY_RESET_MS for why this must exceed the retry+suppression cycle. */
    if (ocp_retry_count > 0 && (now - ocp_retry_tick) > OCP_RETRY_RESET_MS) {
        ocp_retry_count = 0;
        /* Fresh fault cycle — clear dV-progress state so a later dead short
         * can't inherit a stale "capacitive load charging" flag and skip its
         * dead-short latch below. */
        g_ocp_allow_extra = 0;
        g_ocp_retry_vout_prev = -1.0f;
        g_ocp_noprogress = 0;
    }

    /* [FIX 2026-08-01, extended rev 1.4] Dead-short latch vs. capacitive-load
     * ride-through. The main-loop retry monitor (see OCP retry re-arm block)
     * takes a fresh INA228 VOUT reading before each retry and sets
     * g_ocp_allow_extra when VOUT is climbing attempt-over-attempt — i.e. a
     * large capacitor is charging, not a short. In that case extend the retry
     * budget (bounded by OCP_RETRY_CAP_MAX) so the cap can finish charging.
     * With NO measured progress, keep the original behaviour: a RE-trip (retry
     * counter still running) with a fresh, trusted near-0 V reading is a hard
     * short — latch immediately rather than hammer the FETs / provoke a charger
     * hard reset. Trips with a non-collapsed output (or no valid reading, or
     * before the first retry) keep the normal soft-start retry behaviour. */
    if (g_ocp_total_retries >= OCP_RETRY_LIFETIME_MAX) {
        allowed = 0;   /* absolute per-session retry ceiling reached — latch */
    } else if (g_ocp_allow_extra) {
        if (allowed < OCP_RETRY_CAP_MAX) allowed = OCP_RETRY_CAP_MAX;
    } else if (ocp_retry_count > 0 && g_ocp_noprogress >= 1 &&
               g_ocp_retry_vout_prev >= 0.0f && g_ocp_retry_vout_prev < 1.0f) {
        /* Confirmed hard short: the clean, output-off VOUT read taken by the
         * retry monitor is collapsed (<1 V) AND at least one retry showed no
         * progress (so it is not a capacitor still charging). Using the monitor's
         * own fresh reading (not the async g_ina_reading cache) keeps this
         * decision consistent with the progress logic. The g_ocp_noprogress guard
         * delays the latch by ~1-2 retries vs. the old immediate latch, which is
         * safe on rev 1.4 because the INA310 cuts and holds off each retry's
         * overcurrent in ~1 us (latch mode), and it stops a large capacitive
         * load (held VOUT starts low but climbs) from being mis-latched as a
         * dead short. KNOWN LIMIT (latch mode): a cap load big enough to hit
         * 13.2 A during the ~20 kV/s soft-start (≳660 µF) gains only mV per
         * 1 us attempt, never meets OCP_PROGRESS_MIN_V, and latches as a dead
         * short — bring-up test + documented max-capacitance spec required. */
        allowed = 0;   /* force the latch branch below */
    }

    if (ocp_retry_count < allowed) {
        if (g_ocp_total_retries < 0xFFFFU) g_ocp_total_retries++;
        /* Inrush likely — cut SHDN but keep bleed OFF so output caps stay
         * charged.  This way the retry re-enable sees a smaller voltage delta
         * to the load, reducing inrush on the next try. */
        HAL_GPIO_WritePin(LTC4368_SHDN_GPIO_Port, LTC4368_SHDN_Pin, GPIO_PIN_RESET);
        g_output_enabled = 0;
        ocp_retry_tick = now;
        ocp_retry_pending = 1;
        /* Don't set g_hw_fault — no error screen yet */
    } else {
        /* Real fault or retries exhausted — latch off permanently.
         * (Output_Disable_ISR also clears the retry bookkeeping.) */
        fault_latch_isr(fault_source, 0, 0);
    }
}

/* EXTI callback — LTC4368 fault, INA228 alert, LM5166 power-good, TPD4S480 */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin) {
    /* Suppress ALL faults during inrush/PDO transition window */
    if ((int32_t)(g_fault_suppress_until - HAL_GetTick()) > 0) return;

#if AXXPD_HW_REV14
    if (GPIO_Pin == INA310_ALERT_Pin) {
        /* INA310 fast-trip, LATCH mode (rev 1.4): the hardware clamp cut the
         * FETs in ~1 us and HOLDS them off (CMPOUT latched high) until firmware
         * pulses RST. Handle exactly like an LTC4368 FLT latch: run the OCP
         * retry policy (soft-start retries + dV-progress). The retry re-arm
         * clears the INA310 latch before re-driving SHDN. Re-read the pin to
         * reject noise edges (a real trip holds the pin high). */
        if (HAL_GPIO_ReadPin(INA310_ALERT_GPIO_Port, INA310_ALERT_Pin) != GPIO_PIN_SET)
            return;
        if (g_output_enabled && !g_hw_fault) {
            g_ina310_trip_count++;
            ocp_handle_trip(FAULT_INA310);
        }
        return;
    }
#endif

    if (GPIO_Pin == LTC4368_FLT_Pin) {
        /* Re-read pin to reject noise glitches */
        if (HAL_GPIO_ReadPin(LTC4368_FLT_GPIO_Port, LTC4368_FLT_Pin) != GPIO_PIN_RESET)
            return;
        if (g_output_enabled && !g_hw_fault) {
            ocp_handle_trip(FAULT_LTC4368);
        }
        return;
    }

    if (GPIO_Pin == INA228_ALERT_Pin) {
        /* [FIX 2026-11-21] ARM only — ina_alert_confirm_tick() trips if the
         * (latched) ALERT is still low INA_ALERT_CONFIRM_MS later. */
        if (g_output_enabled && !g_hw_fault) ina_alert_arm();
    }
    else if (GPIO_Pin == LM5166_FGOOD_Pin) {
        /* PGOOD is informational only — if the 3.3V rail truly fails, the
         * MCU's built-in BOR resets it automatically.  Brief PGOOD glitches
         * during PDO transitions and PFM mode switches are harmless and
         * only cause false fault screens.  Ignore entirely. */
        (void)0;
    }
    else if (GPIO_Pin == TPD4S480_FLT_Pin) {
        /* [FIX 2026-11-15] ESD on the enclosure latched "Fault (TPD4S480)"
         * (bench-reproduced). Only ARM here; tpd_flt_confirm_tick() latches if
         * FLT stays low >= TPD_FLT_CONFIRM_MS. The TPD4S480 isolates CC/SBU
         * in its own hardware (ns) — the firmware output cut is secondary,
         * so a few ms of confirmation costs no protection. */
        if (g_output_enabled && !g_hw_fault) tpd_flt_arm();
    }
}

/* ---------------------------------------------------------------------------
 * Fault log — ring buffer
 * ---------------------------------------------------------------------------*/
void FaultLog_Push(uint8_t source, uint16_t mv, uint16_t ma) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint8_t idx = g_fault_log_head;
    g_fault_log[idx].tick = HAL_GetTick();
    g_fault_log[idx].source = source;
    g_fault_log[idx].voltage_mv = mv;
    g_fault_log[idx].current_ma = ma;
    g_fault_log_head = (idx + 1) % FAULT_LOG_SIZE;
    if (g_fault_log_count < FAULT_LOG_SIZE) g_fault_log_count++;
    g_fault_seq++;   /* new fault instance — re-arms the UI fault overlay */
    __set_PRIMASK(primask);
}

FaultLog_t* FaultLog_Get(uint8_t index) {
    if (index >= g_fault_log_count) return 0;
    uint8_t actual = (g_fault_log_head - g_fault_log_count + index + FAULT_LOG_SIZE) % FAULT_LOG_SIZE;
    return (FaultLog_t*)&g_fault_log[actual];
}

uint8_t FaultLog_Count(void) {
    return g_fault_log_count;
}

/* ---------------------------------------------------------------------------
 * Timer auto-shutoff
 * ---------------------------------------------------------------------------*/
void Timer_Start(void) {
    uint16_t seconds = Settings_GetTimerSeconds();
    if (seconds == 0) return;
    timer_end_tick = HAL_GetTick() + (uint32_t)seconds * 1000U;
    timer_running = 1;
}

void Timer_Stop(void) {
    timer_running = 0;
}

uint16_t Timer_GetRemaining(void) {
    if (!timer_running) return 0;
    int32_t rem = (int32_t)(timer_end_tick - HAL_GetTick());
    if (rem <= 0) return 0;
    return (uint16_t)(rem / 1000U);
}

/* ---------------------------------------------------------------------------
 * Hardware version detection — reads PC13/PC14/PC15 straps
 * ---------------------------------------------------------------------------*/
uint8_t get_hw_version(void) {
    /* The 3 strap pins encode the board revision starting from 0, so the
     * first production board reads as straps=0. Offset by +1 so it reports
     * as HW revision 1 (whole numbers, no decimals). */
    uint8_t v = 0;
    if (HAL_GPIO_ReadPin(VERSION_BIT_1_GPIO_Port, VERSION_BIT_1_Pin) == GPIO_PIN_SET) v |= 1;
    if (HAL_GPIO_ReadPin(VERSION_BIT_2_GPIO_Port, VERSION_BIT_2_Pin) == GPIO_PIN_SET) v |= 2;
    if (HAL_GPIO_ReadPin(VERSION_BIT_3_GPIO_Port, VERSION_BIT_3_Pin) == GPIO_PIN_SET) v |= 4;
    return (uint8_t)(v + 1U);
}

void App_SetTargetVoltage(uint32_t mv, uint32_t ma)
{
    /* Persist the user's selection so "Restore last V/I" can bring it back on
     * the next boot.  This wrapper is only called from user-initiated UI
     * selections (dashboard edit-confirm, preset recall); boot auto-select,
     * the restore poll, the voltage sweep and self-test all call
     * axxpd_request_voltage() directly and therefore never clobber the saved
     * value.  Saving here (before the request) means a 48V/EPR selection made
     * while still on the old non-EPR contract commits to flash immediately;
     * once EPR is active the write defers (10s timeout / EPR drop). */
    if (mv >= 3300U) Settings_SaveLastSettings(mv, ma);
    Boot_PdoRequestCancel();   /* [FIX 2026-11-15] user choice beats the boot-PDO retry */
    axxpd_request_voltage(mv, ma);
}

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  __disable_irq();
  /* [FIX 2026-08-01] Fail-safe: a fatal error must never leave the output
   * live while we wait for the watchdog reset. Direct register writes only
   * (no HAL, no SysTick dependency): SHDN (PA1) low = LTC4368 off, BLEED
   * (PC6) high = discharge output caps. GPIO clocks are enabled first in
   * case we got here before MX_GPIO_Init(); if the pins are not yet
   * configured as outputs this is a harmless no-op (SHDN has an external
   * pull-down, so the output defaults to off anyway). */
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();
  LTC4368_SHDN_GPIO_Port->BRR = LTC4368_SHDN_Pin;   /* SHDN low   = output off */
  BLEED_CTRL_GPIO_Port->BSRR  = BLEED_CTRL_Pin;     /* BLEED high = bleed on   */
  /* [FIX 2026-11-15] M5: reset at once. The old "short IWDG" trick did not
   * work once the IWDG was running (a new RLR only applies at the next
   * refresh, which never came) — a fatal error took the full 5 s timeout.
   * Breadcrumb first so the next boot reports it (Diag_Format: fault=5). */
  if (DIAG_BKP_MAGIC_REG == DIAG_BKP_MAGIC) {
      DIAG_BKP_FAULT_REG = (DIAG_FAULT_ERROR << 24) | ((DIAG_BKP_FAULT_REG + 1U) & 0x00FFFFFFU);
      DIAG_BKP_PC_REG    = (uint32_t)__builtin_return_address(0);
      DIAG_BKP_LR_REG    = 0U;
      DIAG_BKP_STAGE_REG |= DIAG_STAGE_CRASH_BIT;
  }
  __DSB();
  NVIC_SystemReset();
  while (1) { }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
