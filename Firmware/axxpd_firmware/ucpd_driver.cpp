// Copyright 2026 Axel Johansson
// SPDX-License-Identifier: GPL-3.0-only
//
// This file is part of AxxPD. See LICENSE for details.

// UcpdDriver — pdsink IDriver for STM32G4 UCPD.
// Implements CC scanning, polarity selection, DMA-based RX/TX, hard reset,
// and SOP' cable e-marker emulation (cable_emu.{cpp,h}).

#include "ucpd_driver.h"
#include "cable_emu.h"
#include "pd/port.h"
#include "pd/messages.h"

#include "stm32g4xx_ll_ucpd.h"
#include "stm32g4xx_ll_dma.h"
#include "stm32g4xx_ll_bus.h"
#include "stm32g4xx_ll_pwr.h"
#include "stm32g4xx_hal.h"

#include <cstring>
#include <cstdio>

volatile uint8_t  g_stream_enabled = 0;
volatile uint32_t g_stream_interval_ms = 50;  // default 20 Hz; settable via CLI

// Staging buffer for RX DMA: DMA writes to dma_buf_, ISR pushes to rx_queue_.
// Size must match UcpdDriver::RX_BUF_SIZE (272 B) so chunked extended
// messages (EPR_Source_Capabilities, up to 30 B per chunk on-wire) fit
// with headroom.
static uint8_t dma_buf_[272] __attribute__((aligned(4)));
static_assert(sizeof(dma_buf_) >= 30, "dma_buf_ must hold a full on-wire chunk");

// ---------------------------------------------------------------------------
// Debug helpers (UART2, blocking)
// ---------------------------------------------------------------------------
extern "C" UART_HandleTypeDef huart2;

// Gated by axxpd_low_trace so [CC]/[RX]/[TX]/[UCPD] lines don't clutter
// the interactive console. Toggle at runtime via the CLI 'trace on/off'
// command (or SCPI :SYST:TRACE:LOW ON|OFF).
volatile bool axxpd_low_trace = false;

static void dbg(const char* msg) {
    if (!axxpd_low_trace) return;
    // 100 ms timeout; see axxpd_main.cpp dbg() for rationale.
    HAL_UART_Transmit(&huart2, reinterpret_cast<const uint8_t*>(msg),
                      static_cast<uint16_t>(strlen(msg)), 100);
}

// ---------------------------------------------------------------------------
// PD message trace ring (CLI 'pdtrace'; see declarations in ucpd_driver.h)
//
// Producers run in BOTH the UCPD ISR (priority 0) and the main loop
// (req_transmit / req_hr_send); the consumer is cli_poll(). Push and pop
// therefore each wrap their critical section in PRIMASK save/disable/restore.
// A push is a ~12-byte copy — a few cycles of masked time, acceptable even
// against the ISR GoodCRC fast path.
// ---------------------------------------------------------------------------

volatile bool g_pdtrace_enabled = false;   // gates ALL tap points; default OFF

static constexpr uint32_t PDTRACE_RING = 32;   // power of two (index = count % RING)
static PdTraceEntry pdtrace_ring_[PDTRACE_RING];
static volatile uint32_t pdtrace_head_ = 0;        // total pushes (writer)
static volatile uint32_t pdtrace_tail_ = 0;        // total pops (reader)
static volatile uint16_t pdtrace_lost_ = 0;        // overwrites since last OVF line
static volatile uint32_t pdtrace_lost_total_ = 0;  // overwrites since enable
static volatile uint32_t pdtrace_captured_ = 0;    // pushes since enable

static void pdtrace_push(uint16_t hdr, uint32_t do0, uint8_t flags, uint8_t kind) {
    uint32_t prim = __get_PRIMASK();
    __disable_irq();
    if (pdtrace_head_ - pdtrace_tail_ >= PDTRACE_RING) {
        pdtrace_tail_ = pdtrace_tail_ + 1;      // full: overwrite oldest
        if (pdtrace_lost_ != 0xFFFF) pdtrace_lost_ = pdtrace_lost_ + 1;
        pdtrace_lost_total_ = pdtrace_lost_total_ + 1;
    }
    PdTraceEntry& e = pdtrace_ring_[pdtrace_head_ % PDTRACE_RING];
    e.t_ms  = HAL_GetTick();
    e.do0   = do0;
    e.hdr   = hdr;
    e.flags = flags;
    e.kind  = kind;
    pdtrace_head_ = pdtrace_head_ + 1;
    pdtrace_captured_ = pdtrace_captured_ + 1;
    __set_PRIMASK(prim);
}

bool pdtrace_pop(PdTraceEntry& e) {
    uint32_t prim = __get_PRIMASK();
    __disable_irq();
    bool have = (pdtrace_head_ != pdtrace_tail_);
    if (have) {
        e = pdtrace_ring_[pdtrace_tail_ % PDTRACE_RING];
        pdtrace_tail_ = pdtrace_tail_ + 1;
    }
    __set_PRIMASK(prim);
    return have;
}

uint16_t pdtrace_take_lost() {
    uint32_t prim = __get_PRIMASK();
    __disable_irq();
    uint16_t n = pdtrace_lost_;
    pdtrace_lost_ = 0;
    __set_PRIMASK(prim);
    return n;
}

void pdtrace_readd_lost(uint16_t n) {
    uint32_t prim = __get_PRIMASK();
    __disable_irq();
    uint32_t sum = (uint32_t)pdtrace_lost_ + n;
    pdtrace_lost_ = (sum > 0xFFFF) ? 0xFFFF : (uint16_t)sum;
    __set_PRIMASK(prim);
}

void pdtrace_reset() {
    uint32_t prim = __get_PRIMASK();
    __disable_irq();
    pdtrace_tail_ = pdtrace_head_;    // discard stale entries
    pdtrace_lost_ = 0;
    pdtrace_lost_total_ = 0;
    pdtrace_captured_ = 0;
    __set_PRIMASK(prim);
}

uint32_t pdtrace_captured()   { return pdtrace_captured_; }
uint32_t pdtrace_lost_total() { return pdtrace_lost_total_; }

// ---------------------------------------------------------------------------
// Construction + setup
// ---------------------------------------------------------------------------

UcpdDriver::UcpdDriver(pd::Port& port) : port_(port) {}

void UcpdDriver::setup() {
    // Peripheral clocks (DMA/CRC already enabled by MX_DMA_Init, but be safe)
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_PWR);
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);

    // Disable dead battery pull-downs — they conflict with UCPD active CC
    // control (double Rd causes wrong impedance).  The TPD4S480 dead-battery
    // Rd provides sink detection at cold boot; once UCPD takes over, MCU
    // DBCC must be off.
    LL_PWR_DisableUCPDDeadBattery();

    // UCPD1 peripheral init (CubeMX already did GPIO + DMA mux, but we
    // re-initialise the UCPD registers ourselves for full control)
    LL_UCPD_Disable(ucpd_);

    LL_UCPD_InitTypeDef cfg = {};
    LL_UCPD_StructInit(&cfg);
    LL_UCPD_Init(ucpd_, &cfg);

    // Accept SOP + SOP' + Hard Reset + Cable Reset ordered sets.
    // SOP' must be in the filter — some chargers (Anker A2697) require the
    // sink's UCPD to acknowledge SOP' at the PHY level for cable discovery
    // to succeed.  cable_emu starts DISABLED (cable_emu_disabled_=true) so
    // we receive SOP' but don't respond, letting the real e-marker handle it.
    // If there's no e-marker, Pattern B in cli_poll() enables cable_emu.
    LL_UCPD_SetRxOrderSet(ucpd_,
        LL_UCPD_ORDERSET_SOP | LL_UCPD_ORDERSET_SOP1 |
        LL_UCPD_ORDERSET_HARDRST | LL_UCPD_ORDERSET_CABLERST);

    // Enable DMA for RX and TX
    LL_UCPD_RxDMAEnable(ucpd_);
    LL_UCPD_TxDMAEnable(ucpd_);

    // Enable UCPD peripheral FIRST — CR config bits need UCPDEN=1
    LL_UCPD_Enable(ucpd_);

    // NOW set sink mode: Rd on both CC lines (must be after Enable)
    LL_UCPD_SetSNKRole(ucpd_);
    LL_UCPD_SetccEnable(ucpd_, LL_UCPD_CCENABLE_CC1CC2);

    // Configure NVIC + IMR BEFORE enabling RX — if a message arrives
    // between RxEnable and IMR setup, the RXMSGEND flag gets stuck.
    NVIC_SetPriority(UCPD1_IRQn, 0);
    NVIC_EnableIRQ(UCPD1_IRQn);

    ucpd_->IMR = UCPD_IMR_TYPECEVT1IE | UCPD_IMR_TYPECEVT2IE |
                 UCPD_IMR_RXMSGENDIE  | UCPD_IMR_RXHRSTDETIE  |
                 UCPD_IMR_RXOVRIE     | UCPD_IMR_RXORDDETIE    |
                 UCPD_IMR_TXMSGSENTIE |
                 UCPD_IMR_TXMSGDISCIE | UCPD_IMR_TXMSGABTIE    |
                 UCPD_IMR_HRSTSENTIE  | UCPD_IMR_HRSTDISCIE;

    // NOW enable RX + DMA (interrupts already configured)
    setup_rx_dma();
    LL_UCPD_RxEnable(ucpd_);
    rx_enabled_ = true;

    dbg("[UCPD] setup done\r\n");
}

// ---------------------------------------------------------------------------
// ErrorRecovery — USB Type-C Spec Section 4.5.x
// ---------------------------------------------------------------------------

void UcpdDriver::error_recovery() {
    // [FIX 2026-11-15] The source drops VBUS and the contract when it sees the
    // detach below, so the contract is gone from this point on. Clearing it
    // makes main.c's "output off on contract loss" and the contract-relative
    // protections see the truth instead of a stale RDO.
    port_.rdo_contracted = 0;

    // 1. Remove Rd from both CC lines — charger sees cable unplug.
    LL_UCPD_SetccEnable(ucpd_, LL_UCPD_CCENABLE_NONE);
    LL_UCPD_RxDisable(ucpd_);
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_1);  // RX DMA
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);  // TX DMA
    rx_enabled_ = false;

    // Clear all pending TX/RX flags — nothing can be in flight now.
    goodcrc_tx_pending_ = false;
    cable_goodcrc_tx_pending_ = false;
    cable_response_tx_pending_ = false;
    tx_awaiting_goodcrc_ = false;
    sop1_deferred_pending_ = false;
    // RX is disabled above, so the ISR (producer) cannot push concurrently.
    rx_queue_.clear_from_producer();

    // 2. Wait tErrorRecovery.  Spec minimum is 25 ms; we use 200 ms
    //    because some chargers need a longer CC-absent window to fully
    //    reset their PD state machine (observed on 240W EPR sources).
    uint32_t t0 = HAL_GetTick();
    while ((int32_t)(HAL_GetTick() - t0) < 200) { /* spin */ }

    // 3. Re-assert Rd on both CC lines — charger will re-detect us.
    LL_UCPD_SetSNKRole(ucpd_);
    LL_UCPD_SetccEnable(ucpd_, LL_UCPD_CCENABLE_CC1CC2);

    // 4. Reset cable_emu message ID.  Do NOT change cable_emu_disabled_ —
    //    if a real e-marker was detected (TXMSGDISC), re-enabling cable_emu
    //    here would cause a collision on the next SOP' exchange.  Only fresh
    //    CC attach (new cable via req_set_polarity) toggles cable_emu_disabled_.
    cable_emu_reset();

    // pdsink's TC layer will re-detect CC on the next tick() and
    // drive a fresh SPR negotiation → PE_SNK_Ready → EPR auto-entry.
}

void UcpdDriver::enable_cable_emu() {
    cable_emu_disabled_ = false;
    cable_emu_reset();
    // Add SOP' to the RX filter so the ISR can see Discover_Identity.
    LL_UCPD_SetRxOrderSet(ucpd_,
        LL_UCPD_ORDERSET_SOP | LL_UCPD_ORDERSET_SOP1 |
        LL_UCPD_ORDERSET_HARDRST | LL_UCPD_ORDERSET_CABLERST);
}

// ---------------------------------------------------------------------------
// CC scanning (synchronous — UCPD has analog comparators on-chip)
// ---------------------------------------------------------------------------

pd::TCPC_CC_LEVEL::Type UcpdDriver::decode_cc(uint32_t vstate) {
    // UCPD SR VSTATE for sink: 0=open, 1=default Rp, 2=1.5A, 3=3.0A
    switch (vstate) {
        case 0:  return pd::TCPC_CC_LEVEL::NONE;
        case 1:  return pd::TCPC_CC_LEVEL::RP_0_5;
        case 2:  return pd::TCPC_CC_LEVEL::RP_1_5;
        case 3:  return pd::TCPC_CC_LEVEL::RP_3_0;
        default: return pd::TCPC_CC_LEVEL::NONE;
    }
}

void UcpdDriver::req_scan_cc() {
    static uint32_t scan_count = 0;
    uint32_t sr = ucpd_->SR;
    cc1_level_ = decode_cc((sr >> UCPD_SR_TYPEC_VSTATE_CC1_Pos) & 0x3);
    cc2_level_ = decode_cc((sr >> UCPD_SR_TYPEC_VSTATE_CC2_Pos) & 0x3);
    cc_scan_done_ = true;
    if (++scan_count <= 5) {
        char b[40]; snprintf(b,sizeof(b),"[CC] scan#%lu cc1=%u cc2=%u\r\n",
            (unsigned long)scan_count, (unsigned)cc1_level_, (unsigned)cc2_level_);
        dbg(b);
    }
}

bool UcpdDriver::try_scan_cc_result(pd::TCPC_CC_LEVEL::Type& cc1,
                                     pd::TCPC_CC_LEVEL::Type& cc2) {
    if (!cc_scan_done_) return false;
    cc1 = cc1_level_;
    cc2 = cc2_level_;
    cc_scan_done_ = false;
    return true;
}

void UcpdDriver::req_active_cc() {
    req_scan_cc();  // Same as full scan for UCPD
}

bool UcpdDriver::try_active_cc_result(pd::TCPC_CC_LEVEL::Type& cc) {
    if (!cc_scan_done_) return false;
    cc = (polarity_ == pd::TCPC_POLARITY::CC1) ? cc1_level_ : cc2_level_;
    cc_scan_done_ = false;
    return true;
}

// ---------------------------------------------------------------------------
// VBUS + polarity
// ---------------------------------------------------------------------------

// [FIX 2026-11-15] Charger-side VBUS from the V_SENSE divider (PB1). Strong
// definition lives in main.c (Core); this weak fallback keeps the PD glue
// linkable on its own and means "reading not available". Must be ISR-safe
// and non-blocking: pdsink's TC layer calls is_vbus_ok() from the SysTick
// PD tick as well as from the main loop.
extern "C" __attribute__((weak)) uint32_t Vbus_InputMv(void) { return 0xFFFFFFFFu; }

// Last hard-reset event (sent or received) — see is_vbus_ok().
static volatile uint32_t s_last_hr_tick = 0;
static volatile bool     s_hr_seen = false;

bool UcpdDriver::is_vbus_ok() {
    // [FIX 2026-11-15] Was hardcoded true, so TC never left SINK_ATTACHED and a
    // charger unplug (MCU kept alive by the data port) left a stale contract.
    //
    // Design (deliberately conservative — a false "absent" drops the contract):
    //  - Present  : VBUS >= 2.5 V. Below every legal level incl. PPS 3.3 V
    //               minimum, and below any PDO-to-PDO transition trough.
    //  - Absent   : only after VBUS stays < 2.5 V for >= 25 ms continuously.
    //  - Unknown  : reading unavailable (0xFFFFFFFF) -> "present" (old
    //               behaviour). Also "present" until the first valid reading
    //               >= 2.5 V has been seen, so an ADC that isn't running yet
    //               (axxpd_init runs before MX_ADC*_Init) or a broken channel
    //               can never block the initial attach.
    //  - Hard reset: the source deliberately takes VBUS to vSafe0V for
    //               ~0.7-1.9 s (tSafe0V + tSrcRecover + tSrcTurnOn). Per the
    //               Type-C/PD spec a sink must not treat that as a detach, so
    //               VBUS absence is ignored for 2.5 s after any hard reset
    //               (sent or received) and pdsink's own HR recovery path runs
    //               unchanged. If VBUS is still gone after that, it is a real
    //               detach (e.g. charger latched off) and TC goes DETACHED.
    // No detach loop: once DETACHED, TC only re-attaches after VBUS is back
    // >= 2.5 V for its own 100 ms debounce.
    static constexpr uint32_t VBUS_PRESENT_MV  = 2500;
    static constexpr uint32_t VBUS_ABSENT_MS   = 25;
    static constexpr uint32_t VBUS_HR_GRACE_MS = 2500;
    static bool     armed = false;        // a valid "present" reading was seen
    static bool     low_pending = false;
    static uint32_t low_since = 0;

    uint32_t mv = Vbus_InputMv();
    if (mv == 0xFFFFFFFFu) { low_pending = false; return true; }

    uint32_t now = HAL_GetTick();
    if (mv >= VBUS_PRESENT_MV) {
        armed = true;
        low_pending = false;
        return true;
    }
    if (!armed) return true;
    if (s_hr_seen && (uint32_t)(now - s_last_hr_tick) < VBUS_HR_GRACE_MS) {
        low_pending = false;              // HR in progress: VBUS loss is expected
        return true;
    }
    if (!low_pending) { low_pending = true; low_since = now; return true; }
    return (uint32_t)(now - low_since) < VBUS_ABSENT_MS;
}

void UcpdDriver::req_set_polarity(pd::TCPC_POLARITY active_cc) {
    polarity_ = active_cc;
    if (active_cc == pd::TCPC_POLARITY::NONE) {
        LL_UCPD_RxDisable(ucpd_);
        rx_enabled_ = false;
        return;
    }
    LL_UCPD_SetCCPin(ucpd_, (active_cc == pd::TCPC_POLARITY::CC1)
                     ? LL_UCPD_CCPIN_CC1 : LL_UCPD_CCPIN_CC2);
    // Enable RX + DMA only on first call; ISR handles DMA restarts after
    if (!rx_enabled_) {
        setup_rx_dma();
        LL_UCPD_RxEnable(ucpd_);
        rx_enabled_ = true;
    }
}

bool UcpdDriver::is_set_polarity_done() { return true; }

// ---------------------------------------------------------------------------
// RX path — DMA setup + enable/disable + fetch
// ---------------------------------------------------------------------------

volatile uint32_t ucpd_rxmsgend_count = 0;
volatile uint32_t ucpd_cable_emu_sent = 0;
volatile uint32_t ucpd_cable_emu_fail = 0;
volatile uint32_t ucpd_rxhrstdet_count = 0;
volatile uint32_t ucpd_rxovr_count = 0;
volatile uint32_t ucpd_rxerr_count = 0;
volatile uint32_t ucpd_goodcrc_filtered = 0;

// ISR event log for debugging. do0 holds the first data object
// (little-endian from dma_buf_[2..5]) if the message carries one; 0 otherwise.
struct RxLogEntry { uint32_t ordset; uint16_t size; uint16_t hdr; uint32_t do0; };
volatile RxLogEntry rx_log[16];
volatile uint32_t rx_log_idx = 0;

void UcpdDriver::setup_rx_dma() {
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_1);
    // Ensure correct DMA config: periph-to-memory, byte, memory increment
    LL_DMA_SetPeriphAddress(DMA1, LL_DMA_CHANNEL_1,
        reinterpret_cast<uint32_t>(&ucpd_->RXDR));
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_1,
        reinterpret_cast<uint32_t>(dma_buf_));
    LL_DMA_SetDataTransferDirection(DMA1, LL_DMA_CHANNEL_1,
        LL_DMA_DIRECTION_PERIPH_TO_MEMORY);
    LL_DMA_SetMemoryIncMode(DMA1, LL_DMA_CHANNEL_1, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphIncMode(DMA1, LL_DMA_CHANNEL_1, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetPeriphSize(DMA1, LL_DMA_CHANNEL_1, LL_DMA_PDATAALIGN_BYTE);
    LL_DMA_SetMemorySize(DMA1, LL_DMA_CHANNEL_1, LL_DMA_MDATAALIGN_BYTE);
    LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_1, RX_BUF_SIZE);
    LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_1);
}

void UcpdDriver::req_rx_enable(bool enable) {
    if (enable) {
        if (!rx_enabled_) {
            // First enable — start DMA and RX
            setup_rx_dma();
            LL_UCPD_RxEnable(ucpd_);
            rx_enabled_ = true;
            dbg("[UCPD] RX enabled\r\n");
        }
        // Subsequent calls are no-ops: UCPD RX + DMA are already running.
        // The ISR restarts DMA after each message; don't touch it here.
    } else {
        LL_UCPD_RxDisable(ucpd_);
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_1);
        rx_enabled_ = false;
    }
}

bool UcpdDriver::is_rx_enable_done() { return true; }

bool UcpdDriver::fetch_rx_data() {
    // Software GoodCRC timeout (tReceive ~1.1 ms). Polled here because the
    // PRL calls fetch_rx_data() on every task tick (1 ms SysTick + main
    // loop). If the partner's GoodCRC never arrived for the last TX, report
    // FAILED so the PRL retry machinery (nRetryCount) fires. The CAS
    // resolves the race against the ISR reporting SUCCEEDED concurrently.
    if (tx_awaiting_goodcrc_ &&
        (int32_t)(HAL_GetTick() - tx_goodcrc_deadline_) >= 0) {
        tx_awaiting_goodcrc_ = false;
        auto expected = pd::TCPC_TRANSMIT_STATUS::SENDING;
        if (port_.tcpc_tx_status.compare_exchange_strong(expected,
                pd::TCPC_TRANSMIT_STATUS::FAILED)) {
            tx_done_ = true;
            tx_success_ = false;
        }
    }

    // Pop the oldest pending message straight into port.rx_chunk.
    // spsc_overwrite_queue::pop() detects a concurrent ISR overwrite and
    // re-reads, so no critical section is needed here.
    if (!rx_queue_.pop(port_.rx_chunk)) return false;

    static uint32_t fetch_cnt = 0;
    if (++fetch_cnt <= 3) {
        char b[60];
        snprintf(b, sizeof(b), "[RX] hdr=%04X ndo=%u sz=%u ord=%lu\r\n",
                 port_.rx_chunk.header.raw_value,
                 (unsigned)port_.rx_chunk.header.data_obj_count,
                 (unsigned)port_.rx_chunk.data_size(),
                 (unsigned long)rx_ordset_);
        dbg(b);
    }

    return true;
}

// ---------------------------------------------------------------------------
// TX path — DMA setup + transmit + ISR callbacks
// ---------------------------------------------------------------------------

void UcpdDriver::setup_tx_dma(const uint8_t* data, uint16_t size) {
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);
    LL_DMA_ConfigAddresses(DMA1, LL_DMA_CHANNEL_2,
        reinterpret_cast<uint32_t>(data),
        reinterpret_cast<uint32_t>(&ucpd_->TXDR),
        LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
    LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_2, size);
    LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_2);
}

volatile uint32_t ucpd_tx_count = 0;

void UcpdDriver::req_transmit() {
    auto& chunk = port_.tx_chunk;
    port_.tcpc_tx_status.store(pd::TCPC_TRANSMIT_STATUS::SENDING);

    tx_done_ = false;
    tx_success_ = false;
    // Record the message ID for the software GoodCRC match in the ISR.
    // A new attempt invalidates any stale wait state.
    tx_awaiting_goodcrc_ = false;
    tx_goodcrc_msg_id_ = chunk.header.message_id;

    // Build TX buffer: header (2 bytes LE) + data objects
    uint16_t payload = static_cast<uint16_t>(chunk.data_size());
    uint16_t total = 2 + payload;

    ucpd_tx_count++;
    // Reset ISR log on first TX so we capture messages around the Request
    if (ucpd_tx_count == 1) { rx_log_idx = 0; }
    tx_buf_[0] = chunk.header.raw_value & 0xFF;
    tx_buf_[1] = (chunk.header.raw_value >> 8) & 0xFF;
    if (payload > 0) {
        const auto& data = chunk.get_data();
        memcpy(&tx_buf_[2], data.data(), payload);
    }
    {
        static uint32_t tx_dbg = 0;
        if (++tx_dbg <= 5) {
            char b[70];
            uint32_t rdo = (payload >= 4) ? (tx_buf_[2] | (tx_buf_[3]<<8) | (tx_buf_[4]<<16) | (tx_buf_[5]<<24)) : 0;
            snprintf(b,sizeof(b),"[TX] hdr=%04X ndo=%u sz=%u rdo=%08lX\r\n",
                chunk.header.raw_value, (unsigned)chunk.header.data_obj_count, total, (unsigned long)rdo);
            dbg(b);
        }
    }

    // Acquire DMA CH2: the ISR sends GoodCRC and cable_emu VDM responses on
    // the same channel, and the main loop can reach here in ~50-100 us —
    // before the ISR's TX finishes.  Mask the UCPD IRQ FIRST and only then
    // check the busy flags: checking first leaves a window where an
    // RXMSGEND between the last check and NVIC_DisableIRQ lets the ISR
    // start a GoodCRC on the channel we are about to reconfigure.
    //
    // The wait bound is a loop counter, NOT HAL_GetTick(): this function
    // can run in SysTick context (PD tick), where HAL_GetTick() does not
    // advance and a tick-based timeout would never expire.
    // ~1500 * ~4 us ≈ 6 ms covers the worst-case ISR TX chain
    // (SOP' GoodCRC + 22-byte VDM ACK ≈ 2 ms on-wire).
    bool ch2_acquired = false;
    for (uint32_t tries = 0; tries < 1500; ++tries) {
        NVIC_DisableIRQ(UCPD1_IRQn);
        __DSB(); __ISB();   // guarantee no late ISR entry after the disable
        if (!goodcrc_tx_pending_ && !cable_goodcrc_tx_pending_ &&
            !cable_response_tx_pending_) {
            ch2_acquired = true;   // keep the IRQ masked for the setup below
            break;
        }
        NVIC_EnableIRQ(UCPD1_IRQn);
        for (volatile uint32_t d = 0; d < 128; ++d) { /* ~4 us @ 128 MHz */ }
    }
    if (!ch2_acquired) {
        // The ISR TX may genuinely still be in flight — do NOT force-clear
        // its flags or touch DMA CH2 (that would corrupt the message on the
        // wire).  Report failure; the PRL retry machinery resends.
        port_.tcpc_tx_status.store(pd::TCPC_TRANSMIT_STATUS::FAILED);
        return;
    }

    // An RX message may have COMPLETED inside the masked window (RXMSGEND
    // latched in SR, ISR not yet run).  If we started our TX now, the ISR's
    // rxmsgend GoodCRC fast path would reconfigure DMA CH2 and fire TXSEND
    // the instant the IRQ is re-enabled — mid-transmission — corrupting
    // both our message and the GoodCRC.  Back off and let PRL retry; the
    // pending RX gets serviced first.
    if (ucpd_->SR & UCPD_SR_RXMSGEND) {
        NVIC_EnableIRQ(UCPD1_IRQn);
        port_.tcpc_tx_status.store(pd::TCPC_TRANSMIT_STATUS::FAILED);
        return;
    }

    // UCPD IRQ is masked here: safe to set up DMA CH2 + fire TXSEND.
    // If a message arrives between setup_tx_dma and SendMessage, the ISR
    // would send a GoodCRC on the same DMA channel, clobbering our Request.
    LL_UCPD_WriteTxOrderSet(ucpd_, LL_UCPD_ORDERED_SET_SOP);
    LL_UCPD_SetTxMode(ucpd_, LL_UCPD_TXMODE_NORMAL);
    LL_UCPD_WriteTxPaySize(ucpd_, total);
    setup_tx_dma(tx_buf_, total);

    // PD message trace (CLI 'pdtrace'): capture only after the last abort
    // path above (CH2 acquire, RXMSGEND backoff) — an earlier tap logged TX
    // attempts that never hit the wire, and the PRL retry logged them again.
    // pdtrace_push saves/restores PRIMASK, so the masked context here is
    // safe. req_transmit never sends GoodCRC (those go out from the ISR fast
    // path), so no GoodCRC filter is needed.
    if (g_pdtrace_enabled) {
        uint32_t do0 = 0;
        if (payload >= 4) {
            do0 = (uint32_t)tx_buf_[2]
                | ((uint32_t)tx_buf_[3] << 8)
                | ((uint32_t)tx_buf_[4] << 16)
                | ((uint32_t)tx_buf_[5] << 24);
        }
        pdtrace_push(chunk.header.raw_value, do0, PDTRACE_F_TX, PDTRACE_KIND_MSG);
    }

    LL_UCPD_SendMessage(ucpd_);
    NVIC_EnableIRQ(UCPD1_IRQn);
}

// ---------------------------------------------------------------------------
// BIST + Hard Reset
// ---------------------------------------------------------------------------

void UcpdDriver::req_set_bist(pd::TCPC_BIST_MODE mode) {
    if (mode == pd::TCPC_BIST_MODE::Carrier) {
        LL_UCPD_SetTxMode(ucpd_, LL_UCPD_TXMODE_BIST_CARRIER2);
        LL_UCPD_SendMessage(ucpd_);
    }
    // Off / TestData: nothing extra needed
}

bool UcpdDriver::is_set_bist_done() { return true; }

void UcpdDriver::req_hr_send() {
    hr_sent_ = false;
    s_last_hr_tick = HAL_GetTick();   // [FIX 2026-11-15] VBUS-loss grace (is_vbus_ok)
    s_hr_seen = true;
    // [FIX 2026-11-15] Report the HR result truthfully through tcpc_tx_status,
    // as pdsink's PRL_HR_Wait_for_PHY_Hard_Reset_Complete expects (same scheme
    // as the reference FUSB302 driver): SENDING now, SUCCEEDED on HRSTSENT,
    // FAILED on HRSTDISC. Previously the status was never set, so PRL acted on
    // whatever a previous message left there (or the 5 ms timeout), and a
    // discarded HR was reported as sent. A stale software-GoodCRC wait must
    // not be able to overwrite the HR status either.
    tx_awaiting_goodcrc_ = false;
    port_.tcpc_tx_status.store(pd::TCPC_TRANSMIT_STATUS::SENDING);
    LL_UCPD_SendHardReset(ucpd_);
    if (g_pdtrace_enabled) pdtrace_push(0, 0, PDTRACE_F_TX, PDTRACE_KIND_HR);
    dbg("[UCPD] HR send\r\n");
}

bool UcpdDriver::is_hr_send_done() { return hr_sent_; }

auto UcpdDriver::get_hw_features() -> pd::TCPC_HW_FEATURES {
    // STM32G4 UCPD capabilities:
    //   rx_auto_goodcrc_send = false — G4 has NO AUTOCRCRX; GoodCRC is sent
    //       manually from the ISR (irq_handle_rxmsgend fast-path).  PRL's
    //       PRL_Rx_Send_GoodCRC state is a pass-through regardless of this flag,
    //       so setting it false is safe and accurate.
    //   tx_auto_goodcrc_check = true — the G4 UCPD is a raw PHY: TXMSGSENT
    //       only means "transmitted", not "acknowledged".  The driver
    //       verifies the partner's GoodCRC in software (message-ID match in
    //       irq_handle_rxmsgend + tReceive timeout polled in fetch_rx_data)
    //       before reporting SUCCEEDED/FAILED, so from PRL's point of view
    //       the confirmation behaves like hardware GoodCRC checking.
    //   tx_auto_retry = false — G4 UCPD has NO hardware auto-retry.  Setting
    //       this false enables PRL software retries (up to nRetryCount = 2),
    //       giving 3 total TX attempts instead of 1.  Previously true, which
    //       caused PRL to skip retries and immediately report Transmission_Error
    //       on any single TX failure — a likely contributor to EPR bootloops.
    return { false, true, false };
}

// ---------------------------------------------------------------------------
// ITimer
// ---------------------------------------------------------------------------

static uint32_t ucpd_get_tick() { return HAL_GetTick(); }

UcpdDriver::TimeFunc UcpdDriver::get_time_func() const {
    return &ucpd_get_tick;
}

void UcpdDriver::rearm(uint32_t /*interval*/) {
    // No-op: 1 ms SysTick provides the tick; pdsink polls via task.tick()
}

bool UcpdDriver::is_rearm_supported() { return false; }

// ---------------------------------------------------------------------------
// ISR callbacks — called from axxpd_ucpd_irq() in ISR context
// ---------------------------------------------------------------------------

void UcpdDriver::irq_handle_rxmsgend() {
    ucpd_rxmsgend_count++;
    LL_UCPD_ClearFlag_RxMsgEnd(ucpd_);

    // Check for CRC / RX errors
    if (ucpd_->SR & UCPD_SR_RXERR) {
        ucpd_rxerr_count++;
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_1);
        LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_1, RX_BUF_SIZE);
        LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_1,
                                reinterpret_cast<uint32_t>(dma_buf_));
        LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_1);
        return;
    }

    // Read ordered set and size BEFORE restarting DMA
    uint32_t ordset = LL_UCPD_ReadRxOrderSet(ucpd_);
    uint16_t remaining = static_cast<uint16_t>(
        LL_DMA_GetDataLength(DMA1, LL_DMA_CHANNEL_1));
    uint16_t size = static_cast<uint16_t>(RX_BUF_SIZE - remaining);

    // Snapshot header from DMA buffer BEFORE any DMA restart
    uint16_t raw_hdr = 0;
    if (size >= 2) {
        raw_hdr = dma_buf_[0] | (dma_buf_[1] << 8);
    }

    // Classify message: is it SOP' or GoodCRC (will be filtered)?
    bool is_sop1 = (ordset == LL_UCPD_RXORDSET_SOP1);
    bool is_sop  = (ordset == LL_UCPD_RXORDSET_SOP);
    bool is_goodcrc = false;
    if (is_sop && size >= 2) {
        uint8_t msg_type = raw_hdr & 0x1F;
        uint8_t ndo = (raw_hdr >> 12) & 0x07;
        is_goodcrc = (msg_type == 1 && ndo == 0);
    }

    // ================================================================
    // FAST PATH: Send GoodCRC for SOP messages IMMEDIATELY.
    //
    // STM32G4 UCPD does NOT have auto-GoodCRC (AUTOCRCRX exists only on
    // G0/H5/U5).  We must manually send GoodCRC within tReceive (1.1 ms).
    //
    // Fire the GoodCRC DMA NOW — before memcpy, logging, and DMA restart.
    // This minimises the latency path to just: error-check → read
    // ordset/hdr → classify → GoodCRC-send (~20 instructions, <1 us at
    // 128 MHz).  All remaining bookkeeping runs while the UCPD PHY is
    // already transmitting the GoodCRC preamble on CC.
    // ================================================================
    if (is_sop && !is_goodcrc) {
        uint8_t msg_id_bits = (raw_hdr >> 9) & 0x07;
        uint16_t goodcrc_hdr = 0x0001            // msg_type = 1 (GoodCRC)
                             | (0 << 5)           // port_data_role = 0 (UFP/Sink)
                             | ((raw_hdr & 0x00C0)) // copy spec_revision bits [7:6]
                             | (0 << 8)           // port_power_role = 0 (Sink)
                             | (msg_id_bits << 9); // mirror msg_id

        static uint8_t gcrc_buf[2];
        gcrc_buf[0] = goodcrc_hdr & 0xFF;
        gcrc_buf[1] = (goodcrc_hdr >> 8) & 0xFF;

        // If cable_emu was mid-TX (VDM response), abort it — SOP GoodCRC
        // has absolute priority.
        cable_goodcrc_tx_pending_ = false;
        cable_response_tx_pending_ = false;

        // Setup TX DMA (channel 2) for GoodCRC
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);
        LL_DMA_ConfigAddresses(DMA1, LL_DMA_CHANNEL_2,
            reinterpret_cast<uint32_t>(gcrc_buf),
            reinterpret_cast<uint32_t>(&ucpd_->TXDR),
            LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
        LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_2, 2);
        LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_2);

        LL_UCPD_WriteTxOrderSet(ucpd_, LL_UCPD_ORDERED_SET_SOP);
        LL_UCPD_SetTxMode(ucpd_, LL_UCPD_TXMODE_NORMAL);
        LL_UCPD_WriteTxPaySize(ucpd_, 2);
        LL_UCPD_SendMessage(ucpd_);
        goodcrc_tx_pending_ = true;
    }

    // --- GoodCRC is now on the wire (or N/A for SOP'/GoodCRC). ----------
    // Remaining work is non-time-critical and runs while the UCPD PHY
    // transmits the preamble + GoodCRC body on CC (~213 us).

    // Enqueue ONLY messages that will be forwarded to PRL.  GoodCRC and
    // SOP' must NOT be enqueued — they would contaminate a pending SRC_CAPA
    // or Accept that hasn't been fetched yet.  The queue (vs a single slot)
    // keeps back-to-back messages we already GoodCRC-acknowledged from
    // being silently dropped before the PRL fetches them.
    if (is_sop && !is_goodcrc && size >= 2 && size <= RX_BUF_SIZE) {
        pd::PD_CHUNK pkt{};
        pkt.header.raw_value = raw_hdr;
        auto& buf = pkt.get_data();
        for (uint16_t i = 2; i < size && buf.available() > 0; ++i) {
            buf.push_back(dma_buf_[i]);
        }
        rx_queue_.push(pkt);
        rx_ordset_ = ordset;   // debug only
    }

    // First data object (bytes 2..5, little-endian) — shared by the rx_log
    // diagnostic ring and the pdtrace capture. Extracted BEFORE the RX DMA
    // restart so a fast back-to-back message cannot overwrite the bytes.
    uint32_t do0 = 0;
    if (size >= 6) {
        do0 = (uint32_t)dma_buf_[2]
            | ((uint32_t)dma_buf_[3] << 8)
            | ((uint32_t)dma_buf_[4] << 16)
            | ((uint32_t)dma_buf_[5] << 24);
    }

    // PD message trace (CLI 'pdtrace'): capture SOP + SOP' messages. GoodCRC
    // (either SOP flavor: ext=0, type=1, ndo=0) is deliberately NOT traced —
    // it doubles the traffic and carries no protocol insight. Note is_goodcrc
    // above only classifies SOP (it feeds the TX-ack match below), so check
    // the header pattern directly here to cover SOP' GoodCRCs too.
    if (g_pdtrace_enabled && (is_sop || is_sop1) && size >= 2) {
        bool gcrc = ((raw_hdr & 0x801F) == 0x0001) &&
                    (((raw_hdr >> 12) & 0x07) == 0);
        if (!gcrc) {
            pdtrace_push(raw_hdr, do0,
                         is_sop1 ? PDTRACE_F_SOPP : 0, PDTRACE_KIND_MSG);
        }
    }

    // Restart RX DMA (writes to dma_buf_; forwarded data is already queued)
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_1);
    LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_1, RX_BUF_SIZE);
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_1,
                            reinterpret_cast<uint32_t>(dma_buf_));
    LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_1);

    // Log ALL received messages to a circular ring buffer (using snapshot
    // header). Capture first data object (bytes 2..5) if present so EPRMDO
    // action codes and similar diagnostic payloads are visible post-hoc.
    // Circular so late messages (around Hard Reset) stay visible.
    {
        uint32_t i = (rx_log_idx++) % 16;
        rx_log[i].ordset = ordset;
        rx_log[i].size = size;
        rx_log[i].hdr = raw_hdr;
        rx_log[i].do0 = do0;
    }

    // SOP' (cable e-marker emulation) — respond to Discover_Identity VDM
    // requests so the source sees an EPR-capable cable (50V/5A).  240W/48V
    // sources perform strict cable discovery; without this they Hard-Reset
    // right after EPR Enter_Succeeded.
    //
    // Two-phase ISR TX: (1) send SOP' GoodCRC now, (2) on TXMSGSENT send the
    // VDM ACK response.  See irq_handle_txmsgsent for phase 2.
    if (is_sop1) {
        // If a real cable e-marker was detected (TXMSGDISC on a previous
        // attempt), stay silent so we don't collide on the CC wire.
        if (cable_emu_disabled_) return;

        // If TX is busy (e.g. SOP GoodCRC is still being transmitted),
        // queue the SOP' request instead of silently dropping it.  The
        // queued request will be serviced from irq_handle_txmsgsent()
        // once the current TX completes.
        if (goodcrc_tx_pending_ || cable_goodcrc_tx_pending_ ||
            cable_response_tx_pending_) {
            // Save SOP' data for deferred processing after TX completes.
            if (!sop1_deferred_pending_) {
                sop1_deferred_size_ = size;
                sop1_deferred_hdr_ = raw_hdr;
                // cable_emu_build_response reads from dma_buf_ which will
                // be overwritten once RX DMA is re-armed. Copy the first
                // 30 bytes (max PD message) so we can build the response
                // later. dma_buf_ is still valid here because RX DMA
                // restart (above) doesn't clear the buffer contents.
                uint16_t copy_len = (size <= 30) ? size : 30;
                memcpy(sop1_deferred_buf_, dma_buf_, copy_len);
                sop1_deferred_pending_ = true;
            }
            return;
        }

        uint16_t resp_sz = cable_emu_build_response(
            dma_buf_, size, cable_tx_buf_, sizeof(cable_tx_buf_));
        if (resp_sz == 0) return;   // not Discover_Identity — drop

        cable_tx_size_ = resp_sz;

        // Phase 1: send SOP' GoodCRC (Cable Plug = 1 in bit 8).
        uint8_t msg_id_bits = (raw_hdr >> 9) & 0x07;
        uint16_t goodcrc_hdr = 0x0001            // msg_type = GoodCRC
                             | (1 << 8)           // Cable Plug = 1 (bit 8 in SOP' headers; bit 5 is reserved)
                             | (raw_hdr & 0x00C0) // spec_revision
                             | (msg_id_bits << 9);

        static uint8_t sop1_gcrc_buf[2];
        sop1_gcrc_buf[0] = goodcrc_hdr & 0xFF;
        sop1_gcrc_buf[1] = goodcrc_hdr >> 8;

        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);
        LL_DMA_ConfigAddresses(DMA1, LL_DMA_CHANNEL_2,
            reinterpret_cast<uint32_t>(sop1_gcrc_buf),
            reinterpret_cast<uint32_t>(&ucpd_->TXDR),
            LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
        LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_2, 2);
        LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_2);

        LL_UCPD_WriteTxOrderSet(ucpd_, LL_UCPD_ORDERED_SET_SOP1);
        LL_UCPD_SetTxMode(ucpd_, LL_UCPD_TXMODE_NORMAL);
        LL_UCPD_WriteTxPaySize(ucpd_, 2);
        LL_UCPD_SendMessage(ucpd_);
        cable_goodcrc_tx_pending_ = true;
        return;
    }

    // GoodCRC from the partner — this is the acknowledgment of our own SOP
    // TX.  Match the message ID against the message we sent and report
    // SUCCEEDED to the PRL.  Never forwarded to the PRL itself.
    if (is_goodcrc) {
        ucpd_goodcrc_filtered++;
        if (tx_awaiting_goodcrc_ &&
            ((raw_hdr >> 9) & 0x07) == tx_goodcrc_msg_id_) {
            tx_awaiting_goodcrc_ = false;
            tx_done_ = true;
            tx_success_ = true;
            auto expected = pd::TCPC_TRANSMIT_STATUS::SENDING;
            port_.tcpc_tx_status.compare_exchange_strong(expected,
                pd::TCPC_TRANSMIT_STATUS::SUCCEEDED);
        }
        return;
    }

    // SOP message: GoodCRC was already sent in the fast-path above, and the
    // message was pushed to rx_queue_ for the PRL to pick up.
}

volatile uint32_t ucpd_tx_ok = 0, ucpd_tx_fail = 0;

void UcpdDriver::irq_handle_txmsgsent() {
    ucpd_tx_ok++;
    LL_UCPD_ClearFlag_TxMSGSENT(ucpd_);
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);

    // SOP GoodCRC — hot path, checked first (every SOP message hits this).
    if (goodcrc_tx_pending_) {
        goodcrc_tx_pending_ = false;

        // Service deferred SOP' cable_emu request that was queued because
        // TX was busy when the SOP' Discover_Identity arrived.
        if (sop1_deferred_pending_ && !cable_emu_disabled_) {
            sop1_deferred_pending_ = false;

            uint16_t resp_sz = cable_emu_build_response(
                sop1_deferred_buf_, sop1_deferred_size_,
                cable_tx_buf_, sizeof(cable_tx_buf_));
            if (resp_sz > 0) {
                cable_tx_size_ = resp_sz;

                // Send SOP' GoodCRC for the deferred Discover_Identity.
                uint8_t msg_id_bits = (sop1_deferred_hdr_ >> 9) & 0x07;
                uint16_t gcrc_hdr = 0x0001
                                  | (1 << 8)   // Cable Plug = 1 (bit 8 in SOP' headers)
                                  | (sop1_deferred_hdr_ & 0x00C0)
                                  | (msg_id_bits << 9);

                static uint8_t sop1_def_gcrc[2];
                sop1_def_gcrc[0] = gcrc_hdr & 0xFF;
                sop1_def_gcrc[1] = gcrc_hdr >> 8;

                LL_DMA_ConfigAddresses(DMA1, LL_DMA_CHANNEL_2,
                    reinterpret_cast<uint32_t>(sop1_def_gcrc),
                    reinterpret_cast<uint32_t>(&ucpd_->TXDR),
                    LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
                LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_2, 2);
                LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_2);

                LL_UCPD_WriteTxOrderSet(ucpd_, LL_UCPD_ORDERED_SET_SOP1);
                LL_UCPD_SetTxMode(ucpd_, LL_UCPD_TXMODE_NORMAL);
                LL_UCPD_WriteTxPaySize(ucpd_, 2);
                LL_UCPD_SendMessage(ucpd_);
                cable_goodcrc_tx_pending_ = true;
            }
        }
        return;
    }

    // Cable e-marker phase 1 complete: SOP' GoodCRC was sent.
    // Now fire phase 2: the actual Discover_Identity VDM ACK response.
    if (cable_goodcrc_tx_pending_) {
        cable_goodcrc_tx_pending_ = false;

        // PD message trace (CLI 'pdtrace'): the SOP' VDM ACK built by
        // cable_emu — header in cable_tx_buf_[0..1] LE, first VDO in
        // bytes 2..5 (cable_emu_build_response layout).
        if (g_pdtrace_enabled && cable_tx_size_ >= 6) {
            uint16_t hdr = static_cast<uint16_t>(
                cable_tx_buf_[0] | (cable_tx_buf_[1] << 8));
            uint32_t do0 = (uint32_t)cable_tx_buf_[2]
                         | ((uint32_t)cable_tx_buf_[3] << 8)
                         | ((uint32_t)cable_tx_buf_[4] << 16)
                         | ((uint32_t)cable_tx_buf_[5] << 24);
            pdtrace_push(hdr, do0, PDTRACE_F_TX | PDTRACE_F_SOPP,
                         PDTRACE_KIND_MSG);
        }

        LL_DMA_ConfigAddresses(DMA1, LL_DMA_CHANNEL_2,
            reinterpret_cast<uint32_t>(cable_tx_buf_),
            reinterpret_cast<uint32_t>(&ucpd_->TXDR),
            LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
        LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_2, cable_tx_size_);
        LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_2);

        LL_UCPD_WriteTxOrderSet(ucpd_, LL_UCPD_ORDERED_SET_SOP1);
        LL_UCPD_SetTxMode(ucpd_, LL_UCPD_TXMODE_NORMAL);
        LL_UCPD_WriteTxPaySize(ucpd_, cable_tx_size_);
        LL_UCPD_SendMessage(ucpd_);
        cable_response_tx_pending_ = true;
        return;
    }

    // Cable e-marker phase 2 complete: VDM response was sent.
    if (cable_response_tx_pending_) {
        cable_response_tx_pending_ = false;
        ucpd_cable_emu_sent++;
        return;
    }

    // PRL message left the wire.  Do NOT report SUCCEEDED yet — TXMSGSENT
    // only confirms transmission, not the partner's GoodCRC.  Arm the
    // software check: a matching SOP GoodCRC (irq_handle_rxmsgend) reports
    // SUCCEEDED; fetch_rx_data() reports FAILED if tReceive expires first.
    // HAL tick is 1 ms, so +2 guarantees at least ~1.1 ms of real time.
    tx_goodcrc_deadline_ = HAL_GetTick() + 2;
    tx_awaiting_goodcrc_ = true;
}

void UcpdDriver::irq_handle_txmsgdisc() {
    ucpd_tx_fail++;
    LL_UCPD_ClearFlag_TxMSGDISC(ucpd_);
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);

    if (goodcrc_tx_pending_) { goodcrc_tx_pending_ = false; return; }
    if (cable_goodcrc_tx_pending_ || cable_response_tx_pending_) {
        cable_goodcrc_tx_pending_ = false;
        cable_response_tx_pending_ = false;
        ucpd_cable_emu_fail++;
        cable_emu_disabled_ = true;
        return;
    }

    tx_done_ = true;
    tx_success_ = false;

    auto expected = pd::TCPC_TRANSMIT_STATUS::SENDING;
    port_.tcpc_tx_status.compare_exchange_strong(expected,
        pd::TCPC_TRANSMIT_STATUS::FAILED);
}

void UcpdDriver::irq_handle_txmsgabt() {
    ucpd_tx_fail++;
    LL_UCPD_ClearFlag_TxMSGABT(ucpd_);
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);

    if (goodcrc_tx_pending_) { goodcrc_tx_pending_ = false; return; }
    if (cable_goodcrc_tx_pending_ || cable_response_tx_pending_) {
        cable_goodcrc_tx_pending_ = false;
        cable_response_tx_pending_ = false;
        ucpd_cable_emu_fail++;
        cable_emu_disabled_ = true;
        return;
    }

    tx_done_ = true;
    tx_success_ = false;

    auto expected = pd::TCPC_TRANSMIT_STATUS::SENDING;
    port_.tcpc_tx_status.compare_exchange_strong(expected,
        pd::TCPC_TRANSMIT_STATUS::FAILED);
}

void UcpdDriver::irq_handle_rxhrstdet() {
    ucpd_rxhrstdet_count++;
    LL_UCPD_ClearFlag_RxHRST(ucpd_);
    s_last_hr_tick = HAL_GetTick();   // [FIX 2026-11-15] VBUS-loss grace (is_vbus_ok)
    s_hr_seen = true;
    if (g_pdtrace_enabled) pdtrace_push(0, 0, 0, PDTRACE_KIND_HR);

    // Cancel any in-flight cable_emu TX and reset message ID counter.
    cable_goodcrc_tx_pending_ = false;
    cable_response_tx_pending_ = false;
    cable_emu_reset();
    // Do NOT clear cable_emu_disabled_ — same cable, same e-marker.

    // Clear pending RX/TX flags — hard reset invalidates all in-flight state.
    rx_queue_.clear_from_producer();   // ISR context == producer side
    sop1_deferred_pending_ = false;
    goodcrc_tx_pending_ = false;
    tx_awaiting_goodcrc_ = false;

    port_.notify_prl(pd::MsgToPrl_TcpcHardReset{});
}

void UcpdDriver::irq_handle_hrstsent() {
    LL_UCPD_ClearFlag_TxHRSTSENT(ucpd_);
    hr_finish(pd::TCPC_TRANSMIT_STATUS::SUCCEEDED);
}

// [FIX 2026-11-15] HR discarded by the PHY (e.g. an incoming message won the
// line). Previously routed to irq_handle_hrstsent() and reported as sent.
// The PRL still advances (is_hr_send_done) but now sees FAILED and logs it;
// pdsink then proceeds with its normal hard-reset recovery either way.
void UcpdDriver::irq_handle_hrstdisc() {
    LL_UCPD_ClearFlag_TxHRSTDISC(ucpd_);
    hr_finish(pd::TCPC_TRANSMIT_STATUS::FAILED);
}

void UcpdDriver::hr_finish(pd::TCPC_TRANSMIT_STATUS status) {
    auto expected = pd::TCPC_TRANSMIT_STATUS::SENDING;
    port_.tcpc_tx_status.compare_exchange_strong(expected, status);
    cable_goodcrc_tx_pending_ = false;
    cable_response_tx_pending_ = false;
    cable_emu_reset();

    // Clear pending RX/TX flags — hard reset invalidates all in-flight state.
    rx_queue_.clear_from_producer();   // ISR context == producer side
    sop1_deferred_pending_ = false;
    goodcrc_tx_pending_ = false;
    tx_awaiting_goodcrc_ = false;

    hr_sent_ = true;
}

void UcpdDriver::irq_handle_typec_event() {
    LL_UCPD_ClearFlag_TypeCEventCC1(ucpd_);
    LL_UCPD_ClearFlag_TypeCEventCC2(ucpd_);
    // TC layer will re-scan CC on next axxpd_run() tick
}
