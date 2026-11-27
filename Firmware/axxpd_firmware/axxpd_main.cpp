// Copyright 2026 Axel Johansson
// SPDX-License-Identifier: GPL-3.0-only
//
// This file is part of AxxPD. See LICENSE for details.

// AxxPD firmware — wires the vendored pdsink PD stack to the STM32G4
// UCPD peripheral.
//
// Memory model: every pdsink object lives in a placement-new'd aligned
// static buffer — no malloc, no heap, deterministic RAM layout. Each
// buffer is sized to its type and 8-byte aligned for ARM ABI compliance.
//
// Wiring order follows pdsink examples (each object captures references
// to the ones it depends on, so construction order matters):
//   Port -> Driver -> Task -> DPM -> PRL -> PE -> TC -> start()
//
// Two tick paths exist:
//   axxpd_run()     — full tick: PD state machine + CLI. Called from the
//                     main super-loop. Always active, even during the
//                     pre-enable_tick stabilization window at boot.
//   axxpd_tick_pd() — PD-only tick: no CLI, no CDC, no UART. Safe to
//                     call from SysTick ISR or blocking-wait idle
//                     callbacks (LCD DMA, INA228 I2C). Gated by
//                     s_pd_tick_enabled so it stays dormant until the
//                     5 V contract is confirmed and axxpd_enable_tick()
//                     is called.
// Both paths funnel into pd::Task::set_event(), which has an internal
// IS_IN_TICK reentrancy guard — concurrent calls are safe.

#include "axxpd_main.h"
#include "ucpd_driver.h"
#include "app_dpm.h"
#include "cli.h"

#include "pd/port.h"
#include "pd/task.h"
#include "pd/prl.h"
#include "pd/pe.h"
#include "pd/tc.h"
#include "pd/data_objects.h"

extern "C" void Fault_SuppressFor(uint32_t ms);   /* main.c — extend-only fault-suppression window */
#include "pd/pe_defs.h"
#include "pd/utils/dobj_utils.h"

#include "stm32g4xx_ll_ucpd.h"
#include "stm32g4xx_hal.h"

#include <new>
#include <cstring>
#include <cstdio>

// USB CDC debug output
extern "C" {
#include "usbd_cdc_if.h"
}

static void dbg(const char* msg) {
    CDC_Transmit_Blocking(reinterpret_cast<const uint8_t*>(msg),
                          static_cast<uint16_t>(strlen(msg)), 100);
}

// ---------------------------------------------------------------------------
// Static object storage (placement-new, no heap)
// ---------------------------------------------------------------------------
// Each pdsink object gets an aligned byte buffer sized to its type, plus
// a typed pointer set during axxpd_init(). The pointers start null and
// serve as "initialized?" guards throughout the file.

static __attribute__((aligned(8))) uint8_t port_mem[sizeof(pd::Port)];
static pd::Port* s_port_ptr = nullptr;   // shared state: caps, RDO, flags

static __attribute__((aligned(8))) uint8_t driver_mem[sizeof(UcpdDriver)];
static __attribute__((aligned(8))) uint8_t task_mem[sizeof(pd::Task)];
static __attribute__((aligned(8))) uint8_t dpm_mem[sizeof(AppDPM)];
static __attribute__((aligned(8))) uint8_t prl_mem[sizeof(pd::PRL)];
static __attribute__((aligned(8))) uint8_t pe_mem[sizeof(pd::PE)];
static __attribute__((aligned(8))) uint8_t tc_mem[sizeof(pd::TC)];

static UcpdDriver* s_driver = nullptr;   // UCPD HAL / LL bridge
static pd::Task*   s_task   = nullptr;   // tick dispatcher (owns event loop)
static AppDPM*     s_dpm    = nullptr;   // device policy manager (voltage requests)
static pd::PRL*    s_prl    = nullptr;   // protocol layer (message framing)
static pd::PE*     s_pe     = nullptr;   // policy engine (PD state machine)
static pd::TC*     s_tc     = nullptr;   // type-C connection manager

// ---------------------------------------------------------------------------
// C-callable API
// ---------------------------------------------------------------------------

extern "C" void axxpd_init(void) {
    dbg("\r\n[AxxPD] boot\r\n");

    // --- Placement-new construction (order matters) ---
    // Port is the shared state bag; every other object takes a Port& ref.
    s_port_ptr = new (port_mem) pd::Port();
    pd::Port& s_port = *s_port_ptr;

    // Driver wraps STM32 UCPD LL calls; Task owns the event-dispatch loop.
    // DPM, PRL, PE, TC are the four pdsink "layers" — wired in dependency
    // order so each constructor receives valid references.
    s_driver = new (driver_mem) UcpdDriver(s_port);
    s_task   = new (task_mem)   pd::Task(s_port, *s_driver);
    s_dpm    = new (dpm_mem)    AppDPM(s_port);
    s_prl    = new (prl_mem)    pd::PRL(s_port, *s_driver);
    s_pe     = new (pe_mem)     pd::PE(s_port, *s_dpm, *s_prl, *s_driver);
    s_tc     = new (tc_mem)     pd::TC(s_port, *s_driver);

    // start() connects the layers inside Task and kicks the state machine.
    s_task->start(*s_tc, *s_dpm, *s_pe, *s_prl, *s_driver);

    // Suppress pdsink's automatic EPR entry.  PE_SNK_Ready::on_enter_state
    // auto-queues EPR_MODE_ENTRY on the very first Ready entry (~200 ms
    // after boot).  This premature attempt fails on chargers that need
    // settling time (Anker A2697), causing soft-resets that poison all
    // subsequent EPR retries.  We block it here and let the boot selector
    // (1 s timer) or main-loop fallback control EPR timing explicitly.
    s_port.pe_flags.set(pd::PE_FLAG::EPR_AUTO_ENTER_DISABLED);

    // Boot at 5 V — safest voltage that establishes a contract without
    // imposing anything on VBUS.
    s_dpm->trigger_any(5000, 0);

    // Kick the task to trigger initial CC scan (charger may already be connected)
    s_port.wakeup();

    // Attach the interactive CLI. This prints the banner + prompt.
    cli_init(s_port_ptr, s_pe, s_dpm, s_driver);
}

// PRL debug counters — defined in prl.cpp, exposed here for the CLI
// `stats` command to read. Not used in normal operation.
namespace pd {
    extern volatile uint32_t prl_rx_dup;
    extern volatile uint32_t prl_rx_new;
    extern volatile int8_t prl_rx_last_stored;
    extern volatile int8_t prl_rx_last_incoming;
    extern volatile uint8_t prl_rx_last_msgtype;
}

// Gate for axxpd_tick_pd(). Stays false during the boot stabilization
// window (~500 ms) to prevent SysTick / idle-callback ticks from firing
// before the 5 V contract is confirmed and LCD init is complete.
// Set to true by axxpd_enable_tick() in main.c after stabilization.
static volatile bool s_pd_tick_enabled = false;

// OPC (Operation Complete) tracking — set when axxpd_request_voltage() is
// called, cleared once the contract lands within 15% of the target voltage.
static volatile uint8_t s_opc_pending = 0;
static uint32_t s_opc_target_mv = 0;
// Snapshot of rdo_contracted when the request was armed, plus a flag set when
// the port was already at the requested target at arm time (a redundant
// request). OPC only completes once a contract DISTINCT from the armed-time
// one has landed — unless the request was redundant — so a stale contract
// that happens to sit near the new target can't report "done" before the
// source has actually switched.
static uint32_t s_opc_arm_rdo   = 0;
static uint8_t  s_opc_arm_match = 0;

extern "C" void axxpd_tick_pd(void) {
    // PD-only tick — safe to call from SysTick ISR, LCD DMA idle
    // callback, or INA228 I2C idle callback. Only drives the PD state
    // machine (TC, PRL, PE). No CLI, no CDC, no UART — those peripherals
    // are not reentrant and must not run from interrupt context.
    //
    // pd::Task::set_event() has an IS_IN_TICK reentrancy guard, so
    // overlapping calls from ISR + main-loop axxpd_run() are safe:
    // the second caller sees the flag and returns immediately.
    if (s_pd_tick_enabled && s_task) {
        s_port_ptr->timers.set_time(HAL_GetTick());
        s_task->set_event(pd::Task::EVENT_TIMER_MSK | pd::Task::EVENT_WAKEUP_MSK);
    }
}

extern "C" void axxpd_enable_tick(void) {
    // Called once from main.c after the 5 V contract is confirmed.
    // Unlocks axxpd_tick_pd() for SysTick and idle-callback callers.
    s_pd_tick_enabled = true;
}

extern "C" void axxpd_run(void) {
    // Full tick: PD state machine + CLI servicing.
    // Called from the main super-loop (and during the boot stabilization
    // window). NOT gated by s_pd_tick_enabled — this is the primary tick
    // path and must work from the moment axxpd_init() returns, even
    // before axxpd_enable_tick() is called.
    if (s_task) {
        s_port_ptr->timers.set_time(HAL_GetTick());
        s_task->set_event(pd::Task::EVENT_TIMER_MSK | pd::Task::EVENT_WAKEUP_MSK);
    }

    // Interactive CLI: services USB CDC RX, emits async contract/EPR
    // events, and handles the opt-in heartbeat (`hb on`). Safe here
    // because the main loop is non-interrupt context.
    cli_poll();
}

extern "C" void axxpd_ucpd_irq(void) {
    // UCPD1 ISR — routed here from UCPD1_IRQHandler in stm32g4xx_it.c.
    // Dispatch order matters:
    //   1. TX completion — lets PRL retire the outgoing message first.
    //   2. Hard-reset RX/TX — must be handled before ordinary RX to avoid
    //      interpreting a post-reset message under stale PRL state.
    //   3. RX message complete — enqueues the message for PRL; comes after
    //      TX to prevent the RX handler from triggering a new TX while the
    //      previous TX completion is still pending (avoids reentrancy).
    //   4. Type-C CC events — lowest urgency; connection state changes.
    //   5. Housekeeping flags — RXORDDET, RXOVR, HRSTDISC, TXUND.
    if (!s_driver) return;

    uint32_t sr  = UCPD1->SR;
    uint32_t imr = UCPD1->IMR;
    uint32_t active = sr & imr;

    // 1) TX completion
    if (active & UCPD_SR_TXMSGSENT) s_driver->irq_handle_txmsgsent();
    if (active & UCPD_SR_TXMSGDISC) s_driver->irq_handle_txmsgdisc();
    if (active & UCPD_SR_TXMSGABT)  s_driver->irq_handle_txmsgabt();

    // 2) Hard reset
    if (active & UCPD_SR_RXHRSTDET) s_driver->irq_handle_rxhrstdet();
    if (active & UCPD_SR_HRSTSENT)  s_driver->irq_handle_hrstsent();

    // 3) RX message complete
    if (active & UCPD_SR_RXMSGEND)  s_driver->irq_handle_rxmsgend();

    // 4) Type-C CC state change
    if (active & (UCPD_SR_TYPECEVT1 | UCPD_SR_TYPECEVT2))
        s_driver->irq_handle_typec_event();

    // 5) Low-priority housekeeping flags
    if (active & UCPD_SR_RXORDDET)  LL_UCPD_ClearFlag_RxOrderSet(UCPD1);
    if (active & UCPD_SR_RXOVR) {
        extern volatile uint32_t ucpd_rxovr_count;
        ucpd_rxovr_count++;
        LL_UCPD_ClearFlag_RxOvr(UCPD1);
    }
    if (active & UCPD_SR_HRSTDISC) {
        // [FIX 2026-11-15] report a discarded HR as FAILED (was reported as sent)
        s_driver->irq_handle_hrstdisc();
    }
    if (active & UCPD_SR_TXUND)     LL_UCPD_ClearFlag_TxUND(UCPD1);
}

// ---------------------------------------------------------------------------
// extern "C" accessor block — bridges pdsink C++ state to C callers
// (ui.c, graph.c, main.c). All reads are live from the pdsink objects.
// ---------------------------------------------------------------------------

extern "C" uint8_t axxpd_get_active_pdo_index(void) {
    if (!s_port_ptr) return 0;
    uint32_t rdo = s_port_ptr->rdo_contracted;
    if (rdo == 0) return 0;
    pd::RDO_ANY rdo_any{rdo};
    return rdo_any.obj_position; // 1-based
}

extern "C" float axxpd_get_negotiated_a(void) {
    if (!s_port_ptr) return 0.0f;
    uint32_t rdo = s_port_ptr->rdo_contracted;
    if (rdo == 0) return 0.0f;

    pd::RDO_ANY rdo_any{rdo};
    uint8_t pos = rdo_any.obj_position;
    if (pos == 0 || pos > s_port_ptr->source_caps.size()) return 0.0f;

    uint32_t pdo = s_port_ptr->source_caps[pos - 1];
    uint8_t pdo_type = static_cast<uint8_t>((pdo >> 30) & 0x3);

    if (pdo_type == pd::PDO_TYPE::FIXED) {
        pd::PDO_FIXED pdo_fixed{pdo};
        return static_cast<float>(pdo_fixed.max_current * 10u) / 1000.0f;
    }
    if (pdo_type == pd::PDO_TYPE::AUGMENTED) {
        uint8_t subtype = static_cast<uint8_t>((pdo >> 28) & 0x3);
        if (subtype == pd::PDO_AUGMENTED_SUBTYPE::SPR_PPS) {
            pd::RDO_PPS rdo_pps{rdo};
            return static_cast<float>(rdo_pps.operating_current * 50u) / 1000.0f;
        }
        /* [FIX 2026-11-27] P8: SPR AVS uses the same AVS RDO as EPR AVS
         * (operating current in 50 mA units); it used to return 0. */
        if (subtype == pd::PDO_AUGMENTED_SUBTYPE::EPR_AVS ||
            subtype == pd::PDO_AUGMENTED_SUBTYPE::SPR_AVS) {
            pd::RDO_AVS rdo_avs{rdo};
            return static_cast<float>(rdo_avs.operating_current * 50u) / 1000.0f;
        }
    }
    return 0.0f;
}

extern "C" float axxpd_get_negotiated_v(void) {
    if (!s_port_ptr) return 0.0f;
    uint32_t rdo = s_port_ptr->rdo_contracted;
    if (rdo == 0) return 0.0f;

    pd::RDO_ANY rdo_any{rdo};
    uint8_t pos = rdo_any.obj_position; // 1-based
    if (pos == 0 || pos > s_port_ptr->source_caps.size()) return 0.0f;

    uint32_t pdo = s_port_ptr->source_caps[pos - 1];
    uint8_t pdo_type = static_cast<uint8_t>((pdo >> 30) & 0x3);

    if (pdo_type == pd::PDO_TYPE::FIXED) {
        // FIXED PDO: voltage is bits[19:10], 50 mV step
        pd::PDO_FIXED pdo_fixed{pdo};
        uint32_t mv = pdo_fixed.voltage * 50u;
        return static_cast<float>(mv) / 1000.0f;
    }

    if (pdo_type == pd::PDO_TYPE::AUGMENTED) {
        uint8_t subtype = static_cast<uint8_t>((pdo >> 28) & 0x3);
        if (subtype == pd::PDO_AUGMENTED_SUBTYPE::SPR_PPS) {
            // PPS RDO: output_voltage bits[20:9], 20 mV step
            pd::RDO_PPS rdo_pps{rdo};
            uint32_t mv = rdo_pps.output_voltage * 20u;
            return static_cast<float>(mv) / 1000.0f;
        }
        if (subtype == pd::PDO_AUGMENTED_SUBTYPE::EPR_AVS ||
            subtype == pd::PDO_AUGMENTED_SUBTYPE::SPR_AVS) {
            // AVS RDO (EPR and SPR AVS share it, PD 3.2 Table 6.26):
            // output_voltage bits[20:9], 25 mV step (least 2 bits are 0 per
            // spec, giving effective 100 mV resolution).
            // [FIX 2026-11-27] P8: SPR AVS used to be guessed as 20/15 V from
            // the APDO instead of read from the request.
            pd::RDO_AVS rdo_avs{rdo};
            uint32_t mv = rdo_avs.output_voltage * 25u;
            return static_cast<float>(mv) / 1000.0f;
        }
    }

    return 0.0f;
}

extern "C" uint8_t axxpd_is_pps_active(void) {
    if (!s_pe) return 0;
    return s_pe->is_in_pps_contract() ? 1u : 0u;
}

/* [FIX 2026-10-31] True when the active contract is an AVS APDO (EPR_AVS or
 * SPR_AVS). AVS is a variable-voltage, CC-capable mode like PPS — the source may
 * legitimately droop voltage under load — so the sag/collapse watchdogs must
 * exclude it (is_in_pps_contract() only covers SPR_PPS, not AVS). 48 V EPR often
 * negotiates as AVS, so this gap was a real false-trip risk. */
extern "C" uint8_t axxpd_is_avs_active(void) {
    if (!s_port_ptr) return 0;
    uint32_t rdo = s_port_ptr->rdo_contracted;
    if (rdo == 0) return 0;
    pd::RDO_ANY rdo_any{rdo};
    uint8_t pos = rdo_any.obj_position;  // 1-based
    if (pos == 0 || pos > s_port_ptr->source_caps.size()) return 0;
    uint32_t pdo = s_port_ptr->source_caps[pos - 1];
    if (static_cast<uint8_t>((pdo >> 30) & 0x3) != pd::PDO_TYPE::AUGMENTED) return 0;
    uint8_t subtype = static_cast<uint8_t>((pdo >> 28) & 0x3);
    return (subtype == pd::PDO_AUGMENTED_SUBTYPE::EPR_AVS ||
            subtype == pd::PDO_AUGMENTED_SUBTYPE::SPR_AVS) ? 1u : 0u;
}

extern "C" uint8_t axxpd_is_epr_active(void) {
    if (!s_pe) return 0;
    return s_pe->is_in_epr_mode() ? 1u : 0u;
}

extern "C" uint8_t axxpd_is_src_epr_capable(void) {
    if (!s_port_ptr || s_port_ptr->source_caps.size() == 0) return 0;
    return ((s_port_ptr->source_caps[0] >> 23) & 1) ? 1u : 0u;
}

extern "C" uint8_t axxpd_get_src_pdos(uint32_t *out, uint8_t max) {
    if (!s_port_ptr || !out || max == 0) return 0;
    const auto& caps = s_port_ptr->source_caps;
    uint8_t count = 0;
    for (size_t i = 0; i < caps.size() && count < max; ++i) {
        out[count++] = caps[i];
    }
    return count;
}

extern "C" uint8_t axxpd_get_epr_src_pdos(uint32_t *out, uint8_t max) {
    if (!s_port_ptr || !out || max == 0) return 0;
    const auto& caps = s_port_ptr->source_caps;
    // EPR PDOs occupy slots 8-11 (0-indexed: 7-10). Per spec and cli.cpp
    // convention: indices >= 7 are EPR entries.
    uint8_t count = 0;
    for (size_t i = 7; i < caps.size() && count < max; ++i) {
        out[count++] = caps[i];
    }
    return count;
}

extern "C" uint8_t axxpd_get_cable_info(uint8_t *type, uint8_t *max_current,
                                          uint8_t *max_voltage, uint8_t *usb_ss) {
    // Cable e-marker reading requires VCONN sourcing, which is not implemented
    // until the VCONN hardware revision. Return "not detected" for all fields.
    if (type)        *type        = 0;
    if (max_current) *max_current = 0;
    if (max_voltage) *max_voltage = 0;
    if (usb_ss)      *usb_ss      = 0;
    return 0; // 0 = cable info not available
}

// [FIX 2026-11-15] Bounded suppression for request-driven PD transitions.
// Fault_SuppressFor() is extend-only, so a host stepping set/setpdo/seq faster
// than the window used to keep software protection blind indefinitely. A
// "chain" of back-to-back windows may cover at most SUP_CHAIN_MAX_MS; after
// that, requests stop extending it until protection has been live for
// SUP_MIN_LIVE_MS. Worst case is therefore 3 s blind / 1 s live, never
// "forever". Hardware protection (LTC4368 / INA310 / COMP1) is never affected.
extern "C" void axxpd_transition_suppress(uint32_t ms) {
    static constexpr uint32_t SUP_CHAIN_MAX_MS = 3000U;
    static constexpr uint32_t SUP_MIN_LIVE_MS  = 1000U;
    static bool     s_any = false;
    static uint32_t s_chain_t0 = 0;
    static uint32_t s_end = 0;
    // Short windows (a small live PPS/AVS step from the front panel, <= 250 ms)
    // do not count toward the chain: a held ramp gets the same short window on
    // every step, from the first to the last, and protection is live between
    // them. Only the long transition windows are chained and capped.
    if (ms <= 250U) { Fault_SuppressFor(ms); return; }
    uint32_t now = HAL_GetTick();
    // [FIX 2026-11-27] P4: s_end can only lie in the future by at most one
    // chain (SUP_CHAIN_MAX_MS). Anything else is the past, however old — the
    // previous signed compare read a window that ended > 2^31 ms (24.8 days)
    // ago as "still running" and then refused every suppression request. A
    // stale end is re-anchored to "live long enough" here.
    bool window_open = (uint32_t)(s_end - now) <= SUP_CHAIN_MAX_MS && s_end != now;
    if (!s_any || (!window_open && (uint32_t)(now - s_end) >= SUP_MIN_LIVE_MS)) {
        s_any = true;
        s_chain_t0 = now;                    // protection was live long enough
        s_end = now;                         // re-anchor (stale or first use)
    }
    uint32_t used = now - s_chain_t0;
    if (used >= SUP_CHAIN_MAX_MS) return;
    if (ms > SUP_CHAIN_MAX_MS - used) ms = SUP_CHAIN_MAX_MS - used;
    Fault_SuppressFor(ms);
    uint32_t end = now + ms;
    if ((int32_t)(end - s_end) > 0) s_end = end;
}

// True when the live contract already delivers `mv` (+-50 mV).
static bool contract_at_mv(uint32_t mv) {
    if (axxpd_get_active_pdo_index() == 0) return false;
    uint32_t cur = static_cast<uint32_t>(axxpd_get_negotiated_v() * 1000.0f + 0.5f);
    return (cur + 50U >= mv) && (cur <= mv + 50U);
}

// [FIX 2026-11-15] Common preamble for every power-level request (UI, boot,
// seq, CLI). `pos` != 0 means a request by PDO position, else by voltage.
//  - A redundant request (already on that position / voltage) causes no VBUS
//    transition, so it does NOT re-arm the fault-suppression window.
//  - Otherwise arm the bounded transition window (see above).
//  - Any new request ends a PPS constant-current OCP override; the CLI's
//    setpps re-applies its own CC limit after calling this.
extern "C" void axxpd_prepare_transition(uint32_t mv, uint8_t pos, uint32_t ms) {
    bool redundant = pos ? (axxpd_get_active_pdo_index() == pos)
                         : contract_at_mv(mv);
    if (!redundant) axxpd_transition_suppress(ms);
    cli_on_power_request();
}

// [FIX 2026-11-27] P1 safety net. Call once per main-loop pass. Returns the
// new contract voltage (mV) when the negotiated voltage has just changed and
// nothing explains it, else 0. "Explained" means either
//   - a power request (any DPM trigger_*() call: UI, CLI, seq, presets, boot,
//     EPR entry re-arm) was issued within the last REQ_WINDOW_MS, or
//   - the new voltage is the voltage the stored trigger asks for (a request
//     that lands late, e.g. after a slow EPR entry).
// Anything else is the source moving VBUS on its own — e.g. it re-sent
// Source_Capabilities without the requested voltage and the stack fell back
// to 5 V — and main.c turns the output off. Contract loss / first contract
// (0 <-> X) are not reported here; main.c already handles contract loss.
extern "C" uint32_t axxpd_unexpected_contract_change(void) {
    static constexpr uint32_t REQ_WINDOW_MS = 5000U;
    static uint32_t s_seq_seen = 0, s_req_tick = 0, s_last_mv = 0;
    static bool     s_req_recent = false;
    if (!s_dpm || !s_port_ptr) return 0;
    uint32_t now = HAL_GetTick();
    uint32_t seq = s_dpm->get_trigger_seq();
    if (seq != s_seq_seen) {
        s_seq_seen = seq; s_req_tick = now; s_req_recent = true;
    } else if (s_req_recent && (uint32_t)(now - s_req_tick) > REQ_WINDOW_MS) {
        s_req_recent = false;
    }
    /* [FIX 2026-11-27 review I1/M1] Evaluate on an RDO change, not on every
     * decode change. Between Evaluate_Capability (source_caps replaced) and
     * Accept (rdo_contracted updated) the OLD RDO is decoded against the NEW
     * caps: the result is 0 (position past the new list) or a wrong voltage.
     * Treating that transient as real either reset the tracker (a later 5 V
     * fallback then looked like a "first contract" and was missed) or turned
     * the output off for nothing. Now: a 0 decode with a live RDO is ignored
     * without touching the tracker, and a decode change under an UNCHANGED
     * RDO must persist for 1 s (the Accept normally lands within ~30 ms). */
    static uint32_t s_last_rdo = 0, s_diff_since = 0;
    uint32_t rdo = s_port_ptr->rdo_contracted;
    if (rdo == 0) { s_last_mv = 0; s_last_rdo = 0; s_diff_since = 0; return 0; }
    uint32_t mv = static_cast<uint32_t>(axxpd_get_negotiated_v() * 1000.0f + 0.5f);
    if (mv == 0) return 0;                       /* transient decode — skip */
    if (rdo == s_last_rdo) {
        if (mv == s_last_mv) { s_diff_since = 0; return 0; }
        if (s_diff_since == 0) { s_diff_since = now ? now : 1U; return 0; }
        if ((uint32_t)(now - s_diff_since) < 1000U) return 0;
    }
    s_last_rdo = rdo;
    s_diff_since = 0;
    if (mv == s_last_mv) return 0;
    uint32_t prev = s_last_mv;
    s_last_mv = mv;
    if (prev == 0 || s_req_recent) return 0;
    uint32_t tgt = s_dpm->get_trigger_target_mv();   // 0 = unresolved by-position
    if (tgt != 0 && mv + 100U >= tgt && mv <= tgt + 100U) return 0;
    return mv;
}

extern "C" void axxpd_request_voltage(uint32_t mv, uint32_t ma) {
    if (!s_dpm) return;
    /* Suppress software fault detection for 1 s.  During a PD voltage
     * transition the VBUS rail swings through intermediate voltages and
     * may trigger the software OVP/UVP window in buttons.c / main.c.
     * The 1 s window covers: PD negotiation (~100 ms) + source VBUS
     * ramp (~30 ms per spec) + inrush / cap settling.
     * Hardware protection (LTC4368 OVP/OCP latch) is NOT affected and
     * remains active at all times. [FIX 2026-11-15] bounded + skipped when
     * the request is redundant (axxpd_prepare_transition). */
    axxpd_prepare_transition(mv, 0, 1000U);
    s_opc_pending  = 1;
    s_opc_target_mv = mv;
    /* Snapshot the contract present now so OPC can tell a fresh contract from
     * the stale one.  "Already matched" uses a tight (~5%) window so a request
     * for a genuinely different voltage isn't mistaken for redundant. */
    s_opc_arm_rdo = s_port_ptr ? s_port_ptr->rdo_contracted : 0;
    {
        uint32_t cur_mv = static_cast<uint32_t>(axxpd_get_negotiated_v() * 1000.0f + 0.5f);
        uint32_t tight  = mv / 20;
        s_opc_arm_match = (axxpd_get_active_pdo_index() > 0 &&
                           cur_mv + tight >= mv && cur_mv <= mv + tight) ? 1 : 0;
    }
    /* [FIX 2026-11-15] only repair the flag when a contract actually exists —
     * during hard-reset recovery rdo_contracted is now 0 and forcing the flag
     * would make the PE treat "no contract" as an explicit one. */
    if (s_port_ptr && s_port_ptr->rdo_contracted != 0)
        s_port_ptr->pe_flags.set(pd::PE_FLAG::HAS_EXPLICIT_CONTRACT);

    /* Smart PDO routing: trigger_any handles Fixed + PPS but not AVS.
     * [FIX 2026-11-15] An exact Fixed PDO always wins (28/36/48 V used to be
     * routed to EPR AVS even when a Fixed EPR PDO matched exactly). Otherwise
     * check whether PPS covers the voltage, and only then fall back to AVS. */
    bool use_avs = false;
    bool exact_fixed = false;
    if (s_port_ptr) {
        /* Find PPS max voltage */
        uint32_t pps_max = 0;
        uint32_t avs_min = 0, avs_max = 0;
        for (size_t i = 0; i < s_port_ptr->source_caps.size(); i++) {
            uint32_t pdo = s_port_ptr->source_caps[i];
            if (pdo == 0) continue;
            uint32_t type = (pdo >> 30) & 0x3;
            uint32_t sub  = (pdo >> 28) & 0x3;
            if (type == 0) {
                /* [FIX 2026-11-15 review] exact voltage AND enough current —
                 * otherwise trigger_variant(FIXED) would fall back to PDO1 (5 V)
                 * where trigger_any/AVS used to pick a PPS/AVS that fits. */
                if (((pdo >> 10) & 0x3FF) * 50 == mv &&
                    (ma == 0 || ma <= (pdo & 0x3FF) * 10)) exact_fixed = true;
            } else if (type == 3 && sub == 0) {
                uint32_t hi = ((pdo >> 17) & 0xFF) * 100;
                if (hi > pps_max) pps_max = hi;
            } else if (type == 3 && sub == 1) {
                avs_min = ((pdo >> 8) & 0xFF) * 100;
                avs_max = ((pdo >> 17) & 0x1FF) * 100;
            }
        }
        /* Only use AVS if no exact Fixed PDO, voltage exceeds PPS range AND fits AVS */
        if (!exact_fixed && mv > pps_max && avs_max > 0 && mv >= avs_min && mv <= avs_max) {
            s_dpm->trigger_variant(pd::PDO_VARIANT::APDO_EPR_AVS, mv, ma);
            if (s_pe && !s_pe->is_in_epr_mode()) {
                cli_request_epr_entry();   /* intent + retry timer + entry request */
                s_port_ptr->wakeup();
            }
            use_avs = true;
        }
    }
    if (exact_fixed) {
        s_dpm->trigger_variant(pd::PDO_VARIANT::FIXED, mv, ma);
    } else if (!use_avs) {
        s_dpm->trigger_any(mv, ma);
    }
}

extern "C" void axxpd_ensure_contract_flag(void) {
    if (!s_port_ptr) return;
    /* If we have a valid contract (rdo_contracted != 0) but HAS_EXPLICIT_CONTRACT
     * is not set, force-set it. This happens after EPR hard resets where the PE
     * re-negotiates a 5V contract but doesn't always set the flag. Without this
     * flag, trigger_by_position() silently drops all PDO switch requests. */
    if (s_port_ptr->rdo_contracted != 0 &&
        !s_port_ptr->pe_flags.test(pd::PE_FLAG::HAS_EXPLICIT_CONTRACT)) {
        s_port_ptr->pe_flags.set(pd::PE_FLAG::HAS_EXPLICIT_CONTRACT);
    }
}

// Front-panel request for a programmable supply: always asks for an APDO of
// the given kind (PPS, or EPR AVS when avs != 0) that covers mv — never a
// Fixed PDO, even when one has the same voltage ("APDO-sticky"), so stepping
// 0.1 V through 9.0 V does not hop between a Fixed and a PPS contract.
// suppress_ms is the software-protection window for this transition: short
// (~200 ms) for a small step inside the APDO in use, 1000 ms otherwise. It goes
// through the same bounded, skip-if-redundant path as every other request, and
// trigger_variant() bumps the DPM trigger sequence, so the unrequested-voltage
// safety net (axxpd_unexpected_contract_change) sees it as a user request.
// ma = 0 asks for the APDO maximum. pos != 0 pins one APDO by its position
// (a PDO-list pick; one-shot, the DPM then keeps it by kind + voltage), pos = 0
// takes the first APDO of that kind that covers mv.
static uint32_t s_apdo_mv = 0, s_apdo_ma = 0;
static uint8_t  s_apdo_avs = 0;

extern "C" void axxpd_request_apdo(uint8_t avs, uint8_t pos, uint32_t mv, uint32_t ma, uint32_t suppress_ms) {
    if (!s_dpm || !s_port_ptr) return;
    axxpd_prepare_transition(mv, 0, suppress_ms);
    s_opc_pending   = 1;
    s_opc_target_mv = mv;
    s_opc_arm_rdo   = s_port_ptr->rdo_contracted;
    s_opc_arm_match = contract_at_mv(mv) ? 1 : 0;
    s_apdo_mv = mv; s_apdo_ma = ma; s_apdo_avs = avs;
    if (s_port_ptr->rdo_contracted != 0)
        s_port_ptr->pe_flags.set(pd::PE_FLAG::HAS_EXPLICIT_CONTRACT);
    if (pos != 0)
        s_dpm->trigger_by_position(pos, mv, ma);
    else
        s_dpm->trigger_variant(avs ? pd::PDO_VARIANT::APDO_EPR_AVS
                                   : pd::PDO_VARIANT::APDO_PPS, mv, ma);
}

// The policy engine is back in Ready: the last request was answered and, if
// accepted, the source has sent PS_RDY (rdo_contracted alone changes at
// Accept, before VBUS has moved).
extern "C" uint8_t axxpd_pd_ready(void) {
    return (s_pe && s_pe->is_ready()) ? 1u : 0u;
}

// Counts every power request (any DPM trigger_*() call: UI, CLI, boot, seq).
// The front panel compares it with the value after its own last request to
// tell whether somebody else has requested something since.
extern "C" uint32_t axxpd_trigger_seq(void) {
    return s_dpm ? s_dpm->get_trigger_seq() : 0U;
}

// Make the stored DPM trigger ask for what the contract already is. The
// trigger is sticky: it is re-evaluated on every Source_Capabilities. After a
// request the source rejected, or a contract the source changed on its own,
// it would still name the old target — and a later caps re-send would then
// request that voltage again, possibly with the output on, as an "explained"
// change. Called when the UI gives up on a request and when the output was
// turned off for an unrequested voltage change. No-op without a contract or
// when the trigger already matches (so no needless re-request).
extern "C" void axxpd_repin_trigger(void) {
    if (!s_dpm || !s_port_ptr || axxpd_get_active_pdo_index() == 0) return;
    uint32_t mv  = static_cast<uint32_t>(axxpd_get_negotiated_v() * 1000.0f + 0.5f);
    uint32_t tgt = s_dpm->get_trigger_target_mv();      // 0 = unresolved by-position
    if (mv < 3300U || (tgt + 50U >= mv && tgt <= mv + 50U)) return;
    uint32_t ma = static_cast<uint32_t>(axxpd_get_negotiated_a() * 1000.0f + 0.5f);
    if (axxpd_is_pps_active())      s_dpm->trigger_variant(pd::PDO_VARIANT::APDO_PPS, mv, ma);
    else if (axxpd_is_avs_active()) s_dpm->trigger_variant(pd::PDO_VARIANT::APDO_EPR_AVS, mv, 0);
    else                            s_dpm->trigger_variant(pd::PDO_VARIANT::FIXED, mv, 0);
}

// True once the contract shows the last axxpd_request_apdo(): same APDO kind,
// its voltage, and its current when one was given. The live-step sender waits
// for this (with its own timeout) before it sends the next value.
extern "C" uint8_t axxpd_request_done(void) {
    if (axxpd_get_active_pdo_index() == 0 || !axxpd_pd_ready()) return 0;
    if ((s_apdo_avs ? axxpd_is_avs_active() : axxpd_is_pps_active()) == 0) return 0;
    uint32_t mv = static_cast<uint32_t>(axxpd_get_negotiated_v() * 1000.0f + 0.5f);
    uint32_t ma = static_cast<uint32_t>(axxpd_get_negotiated_a() * 1000.0f + 0.5f);
    if (mv + 20U < s_apdo_mv || mv > s_apdo_mv + 20U) return 0;
    if (s_apdo_ma != 0 && (ma + 25U < s_apdo_ma || ma > s_apdo_ma + 25U)) return 0;
    return 1;
}

extern "C" uint8_t axxpd_is_opc_done(void) {
    if (!s_opc_pending) return 1;
    // A "fresh" contract is one distinct from the one present when the request
    // was armed, or a request that was already satisfied at arm time. Without
    // this gate a stale contract reports done before the new RDO is accepted.
    bool fresh = s_opc_arm_match ||
                 (s_port_ptr && s_port_ptr->rdo_contracted != s_opc_arm_rdo);
    if (!fresh) return 0;
    // When target_mv==0 (position-based request), any fresh valid contract is enough
    if (s_opc_target_mv == 0) {
        if (axxpd_get_active_pdo_index() > 0) {
            s_opc_pending = 0;
            return 1;
        }
        return 0;
    }
    // Check the fresh contract landed close to the target. The wide (~14%)
    // window is intentional: a requested voltage often snaps to the nearest
    // Fixed PDO, so the negotiated voltage can differ from the request.
    if (axxpd_get_active_pdo_index() > 0) {
        float v = axxpd_get_negotiated_v();
        uint32_t actual_mv = static_cast<uint32_t>(v * 1000.0f + 0.5f);
        uint32_t target = s_opc_target_mv;
        uint32_t margin = target / 7;  // ~14.3%, close enough to 15%
        if (actual_mv + margin >= target && actual_mv <= target + margin) {
            s_opc_pending = 0;
            return 1;
        }
    }
    return 0;
}

extern "C" void axxpd_request_pdo_position(uint8_t position) {
    if (!s_dpm) return;
    /* [FIX 2026-11-27] P1/C3: an SPR slot that is not advertised (or is the
     * zero padding below the EPR block) is refused instead of being stored as
     * a sticky by-position trigger that falls back to 5 V now and may match
     * some unrelated PDO in a later Source_Capabilities. */
    if (position == 0 || (position < 8 && s_port_ptr &&
        (position > s_port_ptr->source_caps.size() ||
         s_port_ptr->source_caps[position - 1] == 0))) return;
    axxpd_prepare_transition(0, position, 2000U);   /* [FIX 2026-11-15] bounded, skip if redundant */
    s_opc_pending = 1;
    s_opc_target_mv = 0;
    /* Snapshot the current contract; OPC completes when a contract distinct
     * from this lands (or immediately if already on the requested position). */
    s_opc_arm_rdo = s_port_ptr ? s_port_ptr->rdo_contracted : 0;
    s_opc_arm_match = (axxpd_get_active_pdo_index() == position) ? 1 : 0;
    // Force-set HAS_EXPLICIT_CONTRACT — after failed EPR entry cycles,
    // clear_all() wipes this flag and request_new_power_level() silently
    // drops the request.  We know a contract exists because the MCU is
    // running (powered from VBUS via negotiated 5V).
    /* [FIX 2026-11-15] only when a contract exists (see axxpd_request_voltage) */
    if (s_port_ptr && s_port_ptr->rdo_contracted != 0)
        s_port_ptr->pe_flags.set(pd::PE_FLAG::HAS_EXPLICIT_CONTRACT);
    s_dpm->trigger_by_position(position);
    /* EPR slots (8+) need EPR mode active — trigger entry if not already.
     * cli_request_epr_entry() refuses a source without EPR capability. */
    if (position >= 8 && s_pe && !s_pe->is_in_epr_mode()) {
        if (cli_request_epr_entry()) s_port_ptr->wakeup();
    }
}

extern "C" void axxpd_enable_epr(void) {
    if (!s_port_ptr) return;
    // Only attempt EPR if source actually advertises EPR capability
    // (checked inside cli_request_epr_entry). Without this check, the
    // ErrorRecovery escalation fired on non-EPR sources, causing CC resets
    // that disrupt PDO switching. The intent (set inside) prevents cli_poll()
    // from re-disabling EPR auto-entry and (re)starts the retry timer.
    if (cli_request_epr_entry()) s_port_ptr->wakeup();
}

extern "C" void axxpd_disable_epr_intent(void) {
    cli_set_epr_intent(false);
}

extern "C" void axxpd_enable_cable_emu(void) {
    if (!s_driver) return;
    s_driver->enable_cable_emu();
}

