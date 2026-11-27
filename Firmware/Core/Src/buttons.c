// Copyright 2026 Axel Johansson
// SPDX-License-Identifier: GPL-3.0-only
//
// This file is part of AxxPD. See LICENSE for details.

/**
 * @file    buttons.c
 * @brief   Polling-based button driver with per-button state machine.
 *
 * Based on the AxxSolder button pattern: pure GPIO polling from a 5ms
 * SysTick tick, no EXTI for buttons. Eliminates edge-triggered
 * double-fire issues entirely.
 *
 * Buttons are active-high with external 10k pull-down + 100nF RC debounce.
 * INC/DEC are physically swapped (INC button = DEC action and vice versa).
 *
 * Event types:
 *   INC/DEC: press event after debounce, repeat while held
 *   SEL/PWR: short press on release (<600ms), long press at 600ms threshold
 *            (the release after a long press is swallowed)
 *   Extended mode (main UI only, Buttons_SetExtended): BTN_SEL_DOWN at the
 *   SELECT debounce-confirm, and the - and + chord (BTN_CHORD_BEGIN when the
 *   second key lands within the first key's initial 400 ms, BTN_CHORD_LOCK
 *   after 1 s of both held).
 */

#include "buttons.h"
#include "main.h"   /* BUTTON_*_GPIO_Port / _Pin macros */

/* -------------------------------------------------------------------------
 * Timing constants (in 5ms ticks)
 * ---------------------------------------------------------------------- */
/* All timing values are in units of the 5ms SysTick polling interval. */
#define DEBOUNCE_TICKS        2U    /* 10ms  — PCB has hardware RC debounce, software can be short */
#define RELEASE_TICKS         4U    /* 20ms  — consecutive low samples required to accept a release.
                                     * Without this, one chattery low sample mid-press fired the
                                     * SEL/PWR short-press early AND again on the real release
                                     * (double-fire), or re-confirmed INC/DEC for a double step. */
#define LOCKOUT_TICKS         6U    /* 30ms  — ignore the button right after a release so trailing
                                     * contact chatter can't start a new press */
#define LONG_PRESS_TICKS      120U  /* 600ms — threshold for PWR/SEL long-press */
#define REPEAT_INIT_TICKS     60U   /* 300ms — hold delay before first auto-repeat (INC/DEC) */
#define REPEAT_INTERVAL_TICKS 16U   /* 80ms  — interval between subsequent repeats */
#define MAX_HOLD_TICKS        2000U /* 10s   — stop repeats after 10s (stuck button protection) */
/* Extended (main UI) mode — see Buttons_SetExtended() */
#define REPEAT_INIT_TICKS_EXT     80U   /* 400ms */
#define REPEAT_INTERVAL_TICKS_EXT 25U   /* 125ms (8 Hz) */
#define CHORD_LOCK_TICKS          200U  /* 1s of - and + both held */

/* -------------------------------------------------------------------------
 * Per-button state machine
 *
 * Transitions:
 *   IDLE --[pin high]--> DEBOUNCE --[stable DEBOUNCE_TICKS]--> PRESSED
 *   DEBOUNCE --[pin low]--> IDLE  (bounce/noise rejected)
 *   PRESSED --[release]--> IDLE   (fires short-press for PWR/SEL)
 *   PRESSED --[hold timeout]--> LONG_FIRED  (fires long-press or first repeat)
 *   LONG_FIRED --[release]--> IDLE
 *   LONG_FIRED --[still held, INC/DEC]--> stays, fires repeat every 80ms
 * ---------------------------------------------------------------------- */
typedef enum {
    ST_IDLE = 0,
    ST_DEBOUNCE,        /* rising edge detected, confirming */
    ST_PRESSED,         /* confirmed press, timing long/repeat */
    ST_LONG_FIRED,      /* long press or repeat mode active */
} BtnState_t;

typedef struct {
    GPIO_TypeDef   *port;
    uint16_t        pin;
    BtnState_t      state;
    uint16_t        ticks;          /* ticks in current sub-state */
    uint16_t        hold_ticks;     /* total ticks since confirmed press */
    uint16_t        rel_ticks;      /* consecutive low samples while pressed */
    uint16_t        lockout;        /* post-release lockout countdown */
    ButtonEvent_t   ev_press;       /* event after debounce (or on release for PWR/SEL) */
    ButtonEvent_t   ev_long;        /* event at long-press threshold (BTN_NONE = disabled) */
    ButtonEvent_t   ev_repeat;      /* auto-repeat event while held (BTN_NONE = disabled) */
    uint8_t         press_on_confirm; /* 1: fire ev_press immediately at debounce (INC/DEC)
                                       * 0: fire ev_press on release only (PWR/SEL) — allows
                                       *    distinguishing short vs long press */
    uint8_t         muted;          /* part of a -/+ chord: no repeats until released */
} BtnCtx_t;

static BtnCtx_t s_btns[4];

/* Extended mode + chord tracking. s_ext is written from thread context before
 * the events matter; the chord state only from Buttons_Tick(). */
static volatile uint8_t s_ext = 0U;
static uint8_t  s_chord = 0U;        /* 0 idle, 1 both down (timing), 2 lock fired */
static uint16_t s_chord_ticks = 0U;

#define BTN_IS_DOWN(b) ((b)->state == ST_PRESSED || (b)->state == ST_LONG_FIRED)

/* -------------------------------------------------------------------------
 * Event ring buffer
 *
 * Lock-free SPSC (single-producer, single-consumer) FIFO.
 * Producer: Buttons_Tick() running in SysTick ISR context.
 * Consumer: Buttons_GetEvent() called from the main loop.
 * No critical section needed because head is only written by the producer
 * and tail is only written by the consumer.
 * ---------------------------------------------------------------------- */
#define EVT_BUF_SIZE 8U
static volatile ButtonEvent_t s_evt_buf[EVT_BUF_SIZE];
static volatile uint8_t s_evt_head = 0U;  /* next write index (producer) */
static volatile uint8_t s_evt_tail = 0U;  /* next read  index (consumer) */

static void evt_push(ButtonEvent_t ev)
{
    uint8_t next = (s_evt_head + 1U) % EVT_BUF_SIZE;
    if (next != s_evt_tail) {          /* full: the NEW event is dropped */
        s_evt_buf[s_evt_head] = ev;
        s_evt_head = next;
    }
}

/* -------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------- */

void Buttons_Init(void)
{
    /* INC/DEC: immediate press event + auto-repeat while held.
     * No long-press event — holding just repeats the increment/decrement.
     *
     * SEL/PWR: deferred press event (fires on release for short-press).
     * Long-press fires at the 600ms threshold while still held.
     * No auto-repeat — these are modal actions, not value adjusters. */

    /* INCREASE (SW2/PB13) — fires immediately, repeats while held */
    s_btns[0] = (BtnCtx_t){
        .port = BUTTON_INCREASE_GPIO_Port, .pin = BUTTON_INCREASE_Pin,
        .ev_press = BTN_INC_PRESS, .ev_long = BTN_NONE,
        .ev_repeat = BTN_INC_REPEAT, .press_on_confirm = 1U
    };
    /* DECREASE (SW3/PB14) — fires immediately, repeats while held */
    s_btns[1] = (BtnCtx_t){
        .port = BUTTON_DECREASE_GPIO_Port, .pin = BUTTON_DECREASE_Pin,
        .ev_press = BTN_DEC_PRESS, .ev_long = BTN_NONE,
        .ev_repeat = BTN_DEC_REPEAT, .press_on_confirm = 1U
    };
    /* SELECT (SW1/PB12) — short press on release, long press at 600ms */
    s_btns[2] = (BtnCtx_t){
        .port = BUTTON_SELECT_GPIO_Port, .pin = BUTTON_SELECT_Pin,
        .ev_press = BTN_SEL_PRESS, .ev_long = BTN_SEL_LONG,
        .ev_repeat = BTN_NONE, .press_on_confirm = 0U
    };
    /* POWER (SW4/PB15) — short press on release, long press at 600ms */
    s_btns[3] = (BtnCtx_t){
        .port = BUTTON_POWER_GPIO_Port, .pin = BUTTON_POWER_Pin,
        .ev_press = BTN_PWR_SHORT, .ev_long = BTN_PWR_LONG,
        .ev_repeat = BTN_NONE, .press_on_confirm = 0U
    };
}

/**
 * @brief  Run all 4 button state machines. Call every 5ms from SysTick.
 */
void Buttons_Tick(void)
{
    const uint8_t  ext = s_ext;
    const uint16_t rep_init = ext ? REPEAT_INIT_TICKS_EXT : REPEAT_INIT_TICKS;
    const uint16_t rep_ival = ext ? REPEAT_INTERVAL_TICKS_EXT : REPEAT_INTERVAL_TICKS;

    for (uint8_t i = 0U; i < 4U; i++) {
        BtnCtx_t *b = &s_btns[i];
        uint8_t high = (HAL_GPIO_ReadPin(b->port, b->pin) == GPIO_PIN_SET);

        switch (b->state) {

        case ST_IDLE:
            if (b->lockout > 0U) {
                /* Post-release lockout — swallow trailing contact chatter */
                b->lockout--;
            } else if (high) {
                b->state = ST_DEBOUNCE;
                b->ticks = 0U;
            }
            break;

        case ST_DEBOUNCE:
            if (!high) {
                /* Bounce or noise — discard */
                b->state = ST_IDLE;
            } else if (++b->ticks >= DEBOUNCE_TICKS) {
                /* Confirmed press */
                b->state = ST_PRESSED;
                b->hold_ticks = 0U;
                b->rel_ticks  = 0U;
                b->muted      = 0U;
                BtnCtx_t *o = &s_btns[(i < 2U) ? (1U - i) : i];
                if (ext && i < 2U && BTN_IS_DOWN(o) && o->rel_ticks == 0U) {
                    /* The other one of - and + is firmly down (not in its
                     * release debounce: a fast - then + rollover is two
                     * presses, not a chord). This key's press is suppressed
                     * and it never repeats.
                     * Only while the other key is still in its INITIAL press
                     * (it has not auto-repeated yet, < 400 ms) is this the
                     * lock chord: stop its repeats too and report it, so the
                     * UI can undo that key's single step. A key that is
                     * already repeating (a ramp in progress) just carries on:
                     * brushing the other key must not undo or lock anything. */
                    b->muted = 1U;
                    if (o->state == ST_PRESSED && !o->muted) {
                        o->muted = 1U;
                        s_chord = 1U;
                        s_chord_ticks = 0U;
                        evt_push(BTN_CHORD_BEGIN);
                    }
                } else if (b->press_on_confirm) {
                    evt_push(b->ev_press);
                } else if (ext && i == 2U) {
                    evt_push(BTN_SEL_DOWN);
                }
            }
            break;

        case ST_PRESSED:
            b->hold_ticks++;
            if (!high) {
                /* Possible release — debounce it: a single low sample from
                 * contact chatter must not end the press (it double-fired
                 * SEL/PWR and double-stepped INC/DEC before). */
                if (++b->rel_ticks >= RELEASE_TICKS) {
                    if (!b->press_on_confirm) {
                        /* PWR/SEL: short press fires on release */
                        evt_push(b->ev_press);
                    }
                    b->state = ST_IDLE;
                    b->lockout = LOCKOUT_TICKS;
                }
            } else {
                b->rel_ticks = 0U;
                if (b->ev_long != BTN_NONE &&
                    b->hold_ticks >= LONG_PRESS_TICKS) {
                    /* Long press threshold reached (PWR) */
                    evt_push(b->ev_long);
                    b->state = ST_LONG_FIRED;
                    b->ticks = 0U;
                    b->rel_ticks = 0U;
                } else if (b->ev_repeat != BTN_NONE &&
                           b->hold_ticks >= rep_init) {
                    /* First repeat (INC/DEC held long enough) */
                    if (!b->muted) evt_push(b->ev_repeat);
                    b->state = ST_LONG_FIRED;
                    b->ticks = 0U;
                    b->rel_ticks = 0U;
                }
            }
            break;

        case ST_LONG_FIRED:
            if (!high) {
                /* Possible release — same debounce as ST_PRESSED */
                if (++b->rel_ticks >= RELEASE_TICKS) {
                    b->state = ST_IDLE;
                    b->lockout = LOCKOUT_TICKS;
                }
            } else {
                b->rel_ticks = 0U;
                /* keep counting so MAX_HOLD_TICKS can actually stop repeats —
                 * saturating: a wrap (after 327 s) would restart a stuck
                 * key's repeats */
                if (b->hold_ticks < 0xFFFFU) b->hold_ticks++;
                if (b->ev_repeat != BTN_NONE && b->hold_ticks < MAX_HOLD_TICKS) {
                    /* Auto-repeat mode (INC/DEC), stop after MAX_HOLD_TICKS */
                    if (++b->ticks >= rep_ival) {
                        b->ticks = 0U;
                        if (!b->muted) evt_push(b->ev_repeat);
                    }
                }
                /* PWR long: just wait for release, no repeat */
            }
            break;
        }
    }

    /* Chord timer: - and + both still down for 1 s -> one BTN_CHORD_LOCK.
     * Ends (re-arms) as soon as either key is released. */
    if (s_chord != 0U) {
        if (!BTN_IS_DOWN(&s_btns[0]) || !BTN_IS_DOWN(&s_btns[1])) {
            s_chord = 0U;
        } else if (s_chord == 1U && ++s_chord_ticks >= CHORD_LOCK_TICKS) {
            s_chord = 2U;
            evt_push(BTN_CHORD_LOCK);
        }
    }
}

void Buttons_SetExtended(uint8_t on)
{
    s_ext = on ? 1U : 0U;
}

uint8_t Buttons_SelDown(void)
{
    return (uint8_t)BTN_IS_DOWN(&s_btns[2]);
}

uint8_t Buttons_AnyDown(void)
{
    for (uint8_t i = 0U; i < 4U; i++) {
        if (BTN_IS_DOWN(&s_btns[i])) return 1U;
    }
    return 0U;
}

void Buttons_Update(void)
{
    /* No-op — state machines run from Buttons_Tick() in SysTick.
     * Kept for API compatibility with boot_selector.c and main.c. */
}

ButtonEvent_t Buttons_GetEvent(void)
{
    if (s_evt_head == s_evt_tail) return BTN_NONE;
    ButtonEvent_t ev = s_evt_buf[s_evt_tail];
    s_evt_tail = (s_evt_tail + 1U) % EVT_BUF_SIZE;
    return ev;
}

/* -------------------------------------------------------------------------
 * EXTI callbacks — REMOVED
 *
 * Buttons are polled from SysTick (see above). Fault EXTI handlers are
 * in main.c (HAL_GPIO_EXTI_Callback). The STM32 HAL only dispatches to
 * HAL_GPIO_EXTI_Callback — Rising/Falling variants are never called.
 * ---------------------------------------------------------------------- */
