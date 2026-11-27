// Copyright 2026 Axel Johansson
// SPDX-License-Identifier: GPL-3.0-only
//
// This file is part of AxxPD. See LICENSE for details.

#ifndef __UI_H
#define __UI_H

#include "ina228.h"
#include "buttons.h"

/* The carousel, in SELECT-tap order. The settings menu is not a screen of its
 * own: it opens from UI_SCREEN_SETTINGS (the SET preview) with a hold. */
typedef enum {
    UI_SCREEN_DASHBOARD,    /* HOME  */
    UI_SCREEN_LIST,         /* presets + PDOs */
    UI_SCREEN_GRAPH,
    UI_SCREEN_STATS,        /* energy / session statistics */
    UI_SCREEN_SETTINGS,     /* SET   */
    UI_SCREEN_COUNT,
} UIScreen_t;

void UI_Init(void);
void UI_Update(INA228_Reading_t *reading, float ntc_temp, uint8_t output_on);
void UI_HandleButton(ButtonEvent_t event);
uint8_t UI_BlocksOutputOn(void); /* 1 = refuse turning the output ON now (pending / unsent / negotiating change) */
void UI_NoteRequest(void);       /* main.c made a request on the user's behalf (boot "restore last V/I") */
uint8_t UI_Busy(void);           /* 1 = PD request in progress or a key down: hold flash writes and autostart */
UIScreen_t UI_GetScreen(void);
void UI_SetLocked(uint8_t locked);
uint8_t UI_IsLocked(void);
void UI_ToolTick(INA228_Reading_t *reading);  /* Call from main loop every iteration for tool state machines */
/* Show a transient yellow message in the bottom bar for life_ms (text is copied). */
void UI_FlashMessage(const char *msg, uint32_t life_ms);
uint8_t UI_FaultActive(void);  /* 1 while an unacknowledged hardware fault owns the screen (red overlay) */

#endif /* __UI_H */
