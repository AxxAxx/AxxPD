// Copyright 2026 Axel Johansson
// SPDX-License-Identifier: GPL-3.0-only
//
// This file is part of AxxPD. See LICENSE for details.

#ifndef __BUTTONS_H
#define __BUTTONS_H

#include "stm32g4xx_hal.h"

typedef enum {
    BTN_NONE = 0,
    BTN_INC_PRESS,
    BTN_DEC_PRESS,
    BTN_SEL_PRESS,
    BTN_PWR_SHORT,
    BTN_PWR_LONG,
    BTN_SEL_LONG,
    BTN_INC_REPEAT,
    BTN_DEC_REPEAT,
    /* Extended events - only emitted after Buttons_SetExtended(1) (main UI).
     * The boot selector runs with them off and never sees these. */
    BTN_SEL_DOWN,       /* SELECT confirmed down (start of a tap or hold) */
    BTN_CHORD_BEGIN,    /* - and + both down within 400 ms: the 2nd key's press is
                         * suppressed, the 1st key's single step should be undone */
    BTN_CHORD_LOCK,     /* - and + both held for 1 s */
} ButtonEvent_t;

void Buttons_Init(void);
void Buttons_Tick(void);            /* call every 5ms from SysTick */
void Buttons_Update(void);          /* no-op, kept for API compat */
ButtonEvent_t Buttons_GetEvent(void);
/* Main-UI mode: SEL_DOWN + chord events, 400 ms / 125 ms auto-repeat.
 * Off (default, boot selector): original events, 300 ms / 80 ms repeat. */
void Buttons_SetExtended(uint8_t on);
uint8_t Buttons_AnyDown(void);      /* 1 while any button is confirmed down */
uint8_t Buttons_SelDown(void);      /* 1 while SELECT is confirmed down */

#endif /* __BUTTONS_H */
