// Copyright 2026 Axel Johansson
// SPDX-License-Identifier: GPL-3.0-only
//
// This file is part of AxxPD. See LICENSE for details.

/**
 * @file    ui.c
 * @brief   TFT UI — DSH, PDO, GRP, PRE, NRG, SET + settings menu (LCD 320x172)
 *
 * Screen layout (320x172 landscape):
 *
 *   +-----------------------------------------+  y=0
 *   |  STATUS BAR  (30px)  ON/OFF + SRC info  |  y=0..29   — color-coded: grey=off, green=on, red=fault
 *   +-----------------------------------------+  y=30
 *   |                                         |  y=37 (CONTENT_Y = STATUSBAR_H + 7)
 *   |  CONTENT AREA  (105px)                  |  — screen-specific
 *   |                                         |
 *   +-----------------------------------------+  y=142 (NAVBAR_Y)
 *   |  TABS [DSH] PDO GRP PRE NRG SET         |  y=142..171 — yellow while something is being changed
 *   +-----------------------------------------+  y=171
 *
 * Four keys in a row:  -  +  SELECT  ON/OFF
 *
 *                 - / +                      SELECT tap          SELECT hold (600 ms)
 *   Browsing      previous / next screen     enter the screen    (hint)
 *   Changing      change value / cursor      leave, no change    confirm and leave
 *
 *   On DSH the tap goes V -> A -> leave; a hold applies both. Nothing is ever
 *   sent or stored before the hold. 10 s without a key = leave, no change.
 *   Menus: tap = open the row ("Back" rows go up). Dialogs: tap = NO, hold = YES.
 *   - and + together, held 1 s = lock / unlock.   ON/OFF = output (main.c).
 *
 * Flicker-free drawing: each function overdraws with background color (no
 * full-screen clears), and incremental redraw tracking skips unchanged rows.
 * Every view change resets all of those caches (see UI_Update).
 */

#include "ui.h"
#include "main.h"   /* BLEED_CTRL pin — selftest tracks VBUS down-steps */
#include "lcd.h"
#include "graph.h"
#include "settings.h"
#include "axxpd_main.h"
#include "buzzer.h"
#include "ina228.h"
#include <stdio.h>
#include <string.h>

/* Fonts (generated with ttf2ugui from arial.ttf) ----------------------------
 * LG/XL only contain digits + V/A/W glyphs — cannot render arbitrary text.
 * SM/MD have the full ASCII charset for labels and menus. */
extern UG_FONT FONT_arial_17X18[];
extern UG_FONT FONT_arial_23X24[];
extern UG_FONT FONT_arial_35X26[];
extern UG_FONT FONT_arial_35X37[];
extern UG_FONT FONT_arial_49X37[];

#define FONT_SM   FONT_arial_17X18   /* 18px — status bar, nav bar, PDO list */
#define FONT_MD   FONT_arial_23X24   /* 24px — labels, menus, power readout */
#define FONT_LG   FONT_arial_35X26   /* 26px — dashboard W, graph numerics */
#define FONT_XL   FONT_arial_49X37   /* 37px — dashboard V+A (digits-only font) */

/* Colors — LEGACY() reproduces the old visual look, RGB() for new colors */
#define COL_BG      RGB(0,0,0)
#define COL_WHITE   RGB(255,255,255)
#define COL_YELLOW  RGB(255,234,0)              /* AxxPD brand yellow */
#define COL_GREEN   RGB(0,200,0)
#define COL_GREY    RGB(150,150,150)
#define COL_BLACK   RGB(0,0,0)
#define COL_SEL_BG  RGB(232, 64, 8)              /* red-orange selection bg (matches original) */
#define TEXT_VPAD   0                              /* list-row text offset in a 20 px row: descenders
                                                   * stay 2 px clear of the row highlight's edge */

/* Layout — bars fill edge-to-edge, matching boot selector style ------------ */
#define SCREEN_W     320
#define SCREEN_H     172
#define STATUSBAR_H  30                        /* top bar height (matches navbar) */
#define NAVBAR_H     30                        /* bottom bar height */
#define NAVBAR_Y     (SCREEN_H - NAVBAR_H)     /* 142 — top of navbar */
#define CONTENT_Y    (STATUSBAR_H + 7)         /* 37 — first usable content row */
#define DRAW_X       15                        /* left margin for all content text */

/* Padlock icon — 13x18 monochrome bitmap, no keyhole (from lock.png)
 *  Col: C B A 9 8 7 6 5 4 3 2 1 0
 *   0:  . . . . . 1 1 1 . . . . .  shackle top
 *   1:  . . . 1 1 1 1 1 1 1 . . .
 *   2:  . . 1 1 . . . . 1 1 . . .  symmetric shackle
 *   3:  . . 1 1 . . . . 1 1 . . .
 *   4:  . . 1 1 . . . . 1 1 . . .
 *   5:  . . 1 1 . . . . 1 1 . . .
 *   6:  . 1 1 1 1 1 1 1 1 1 1 . .  body
 *   7:  . 1 1 1 1 1 1 1 1 1 1 . .
 *  8-15: same as row 7
 *  16:  . 1 1 1 1 1 1 1 1 1 1 . .
 *  17:  . . 1 1 1 1 1 1 1 1 . . .  rounded bottom
 */
static const uint16_t padlock_bmp[18] = {
    0x00E0,  /* 0000 0000 1110 0000 */
    0x01F8,  /* 0000 0001 1111 1000 */
    0x030C,  /* 0000 0011 0000 1100 */
    0x030C,  /* 0000 0011 0000 1100 */
    0x030C,  /* 0000 0011 0000 1100 */
    0x030C,  /* 0000 0011 0000 1100 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x07FE,  /* 0000 0111 1111 1110 */
    0x03FC,  /* 0000 0011 1111 1100 */
};
#define PADLOCK_W 13
#define PADLOCK_H 18

/** Draw or erase the padlock icon at (x,y) with given foreground color.
 *  To erase, pass bg as fg. */
static void draw_padlock(uint16_t x, uint16_t y, uint16_t fg, uint16_t bg)
{
    /* Clear the icon area first */
    LCD_Fill(x, y, x + PADLOCK_W - 1, y + PADLOCK_H - 1, bg);
    /* Draw foreground pixels */
    for (uint8_t row = 0; row < PADLOCK_H; row++) {
        uint16_t bits = padlock_bmp[row];
        for (uint8_t col = 0; col < PADLOCK_W; col++) {
            if (bits & (1U << (PADLOCK_W - 1 - col))) {
                LCD_Fill(x + col, y + row, x + col, y + row, fg);
            }
        }
    }
}

/* Format a float to always produce exactly 4 characters (3 significant digits):
 *   0.00 ..  9.99  -> "X.XX"  (%.2f)
 *  10.0  .. 99.9   -> "XX.X"  (%.1f)
 * 100    .. 999    -> " XXX"  (%.0f)
 * Thresholds use the ROUNDED boundary to prevent %.2f rounding 9.995 to "10.00". */
static int fmt_3sig(char *buf, size_t sz, float val, const char *unit, const char *trail)
{
    if (val < 0.0f) val = 0.0f;
    if (val >= 99.95f)
        return snprintf(buf, sz, "%4.0f%s%s", (double)val, unit, trail);
    if (val >= 9.995f)
        return snprintf(buf, sz, "%4.1f%s%s", (double)val, unit, trail);
    return snprintf(buf, sz, "%4.2f%s%s", (double)val, unit, trail);
}

/* Voltage variant with 4 significant digits: above 10 V the 3-sig format
 * only resolves 100 mV, hiding regulation and cable-drop effects on what is
 * a precision readout ("48.04V" instead of "48.0V").  Used where the column
 * is wide enough (Graph and Energy screens); the dashboard XL row keeps
 * 3 sig figs because a 7th XL glyph won't fit beside the current column. */
static int fmt_v4sig(char *buf, size_t sz, float val, const char *unit, const char *trail)
{
    if (val < 0.0f) val = 0.0f;
    if (val >= 99.995f)
        return snprintf(buf, sz, "%5.1f%s%s", (double)val, unit, trail);
    if (val >= 9.9995f)
        return snprintf(buf, sz, "%5.2f%s%s", (double)val, unit, trail);
    return snprintf(buf, sz, "%5.3f%s%s", (double)val, unit, trail);
}

/* Scrollbar — shown on right edge of scrollable lists */
#define SBAR_W       4
#define SBAR_X       (SCREEN_W - SBAR_W)
#define SBAR_TRACK   RGB(60,60,60)
#define SBAR_THUMB   RGB(255,234,0)    /* AxxPD brand yellow */

/** Draw a proportional scrollbar for any scrollable list.
 *  total:   total item count
 *  visible: max items visible at once
 *  scroll:  index of first visible item
 *  y0, h:   pixel region for the scrollbar track */
static void ui_draw_scrollbar(uint8_t total, uint8_t visible,
                               uint8_t scroll, uint16_t y0, uint16_t h)
{
    /* [FIX 2026-10-31] Paint each pixel exactly ONCE per call — track above the
     * thumb, thumb, track below — never grey-then-yellow over the same region.
     * The list draws (PDO/settings/presets) run every UI_Update and this call is
     * not change-gated, so the old "fill whole track grey, then thumb yellow"
     * flipped the thumb pixels grey<->yellow every frame = visible flicker. With
     * one color per pixel, redrawing every frame rewrites identical values and
     * produces no flicker, regardless of how often it's called. */
    if (total <= visible) {
        LCD_Fill(SBAR_X, y0, SCREEN_W - 1, y0 + h - 1, SBAR_THUMB);
        return;
    }
    uint16_t thumb_h = (uint16_t)((uint32_t)h * visible / total);
    if (thumb_h < 4U) thumb_h = 4U;
    uint16_t max_scroll = (uint16_t)(total - visible);
    uint16_t thumb_y = y0 + (uint16_t)((uint32_t)(h - thumb_h) * scroll / max_scroll);
    uint16_t thumb_end = thumb_y + thumb_h - 1U;   /* last thumb row  */
    uint16_t track_end = y0 + h - 1U;              /* last track row  */
    if (thumb_y > y0)                              /* grey above thumb */
        LCD_Fill(SBAR_X, y0, SCREEN_W - 1, thumb_y - 1U, SBAR_TRACK);
    LCD_Fill(SBAR_X, thumb_y, SCREEN_W - 1, thumb_end, SBAR_THUMB);  /* thumb */
    if (thumb_end < track_end)                     /* grey below thumb */
        LCD_Fill(SBAR_X, thumb_end + 1U, SCREEN_W - 1, track_end, SBAR_TRACK);
}

#define COL_RED     RGB(255, 60, 60)

/* Defined in main.c */
extern volatile uint8_t g_hw_fault;       /* set by HW fault ISR, cleared by UI ack */
extern volatile uint8_t g_fault_source;   /* sequential fault code: FAULT_COMP_OVP, FAULT_LTC4368, etc. */
extern volatile uint32_t g_fault_seq;     /* bumped on every new fault instance (FaultLog_Push) */
extern volatile uint8_t g_output_enabled;
extern INA228_t g_ina;
extern uint8_t Ocp_RetryPending(void);    /* output logically on, in an OCP soft-start retry gap */

/* Boot autostart countdown (main.c) */
extern uint8_t Boot_AutostartPending(void);
extern int     Boot_AutostartSecsRemaining(void);
extern void    Boot_AutostartAbort(void);
uint16_t Timer_GetRemaining(void);        /* declared in main.h, defined in main.c */


/* ------------------------------------------------------------------ */
/*  UI state                                                           */
/* ------------------------------------------------------------------ */
static UIScreen_t  current_screen = UI_SCREEN_DASHBOARD;
static uint8_t     ui_locked = 0;         /* 1 = keys locked: only the - and + chord
                                           * (unlock) and PWR-to-OFF work (main.c) */

/* Changing mode: SELECT tapped on DSH / PDO / GRP / PRE. - and + then act on
 * the working copies below; only a SELECT hold sends or stores them. */
static uint8_t     s_edit = 0;
static uint8_t     s_fld = 0;            /* DSH: 0 = volts, 1 = amps */
static uint32_t    e_mv = 0, e_lim = 0;  /* DSH: chosen voltage; current limit, 0 = none */
static uint32_t    s_edit_tick = 0;      /* last key while changing (10 s idle = leave) */

/* Settings menu — entered from the SET screen with a tap */
static uint8_t     s_in_settings = 0;
static uint8_t     settings_group = 0;   /* cursor in group list (level 0) */
static uint8_t     settings_item  = 0;   /* cursor within a group (level 1) */
static uint8_t     settings_level = 0;   /* 0=browsing groups, 1=inside a group */
static uint8_t     settings_adjusting_flag = 0;  /* 1 while changing a setting */
static int32_t     s_edit_val = 0;       /* working copy of that value (also the GRP window) */

/* Confirm dialog (hold = YES, tap = NO, 10 s idle = NO) */
enum { DLG_NONE = 0, DLG_DEFAULTS, DLG_REBOOT, DLG_PRESETS, DLG_STATS, DLG_SELFTEST };
static uint8_t     s_dlg = DLG_NONE;
static uint32_t    s_dlg_tick = 0;

/* PDO and PRE screens share one list. Rows 0..PRESET_SLOTS-1 are the presets,
 * the rows after them the usable PDOs (Fixed, PPS, AVS). */
static uint8_t     list_cursor = 0, list_scroll = 0;
static uint8_t     s_list_prev_cursor = 0xFF, s_list_prev_scroll = 0xFF;
static uint32_t    s_list_prev_hash = 0;
static uint8_t     l_pos[14], l_n = 0;   /* PDO rows: 1-based source_caps positions */

/* Sender for a change that keeps the output as it is: one inside the PPS/AVS
 * span in use, or of the current limit only (see dsh_apply). */
static uint8_t     s_live = 0;           /* SET row shows the live targets below */
static uint8_t     s_live_dirty = 0;     /* target not (completely) sent yet */
static uint8_t     s_live_infl = 0;      /* request sent, contract not there yet */
static uint32_t    s_live_mv = 0, s_live_lim = 0;   /* limit: 0 = none (PDO maximum) */
static uint32_t    s_live_sent = 0, s_live_touch = 0;
static uint32_t    s_live_lim0 = 0;      /* limit armed before the change... */
static uint8_t     s_live_landed = 0;    /* ...comes back if not one request was accepted */
static uint8_t     s_live_ann = 0;       /* say "Applied" when it has arrived */
static uint8_t     s_neg = 0, s_neg_off = 0;   /* applied request being negotiated */
/* Whose request is the contract? s_my_seq is the DPM trigger sequence after
 * the front panel's own last request; a different value now means the CLI (or
 * another part of the firmware) has requested something since. Then the UI
 * neither re-pins the trigger (that would cancel their request) nor arms a
 * current limit they did not ask for. */
static uint32_t    s_my_seq = 0;
static uint8_t     s_mine = 1;           /* the contract is the UI's (or the boot restore's) */
/* A request was abandoned while still in flight (lock chord, fault, reject):
 * ON stays refused until the PD exchange has settled. */
static uint8_t     s_block = 0;
static uint32_t    s_block_tick = 0;
static uint32_t    s_neg_mv = 0, s_neg_tick = 0;
static uint8_t     s_rep_n = 0;          /* auto-repeats since the last fresh -/+ press */
static uint8_t     s_rep_block = 0;      /* repeat stopped at an edge: needs a fresh press */

/* What the last fresh -/+ press changed — restored when it turns out to be
 * the first key of the - and + chord (BTN_CHORD_BEGIN). */
static struct {
    uint32_t mv, lim, tick;
    int32_t  edit;
    uint8_t  scr, cursor, group, item;
} s_undo;
/* The snapshot may only be restored for THAT press: before it repeated and
 * within the driver's 400 ms chord window. */
static uint8_t     s_undo_ok = 0;

/* SELECT validity. s_ctx is bumped on every mode change that must void a
 * SELECT that is already down (fault, apply, cancel, dialog, lock...); a tap
 * or hold only counts if nothing changed since its BTN_SEL_DOWN. */
static uint8_t     s_ctx = 0, s_sel_ctx = 0;
static uint8_t     s_sel_ok = 0;         /* SELECT is down and still valid */
static uint32_t    s_sel_tick = 0;       /* when it went down (hold fill) */
static uint32_t    s_guard_tick = 0;     /* SELECT ignored for 400 ms after this */

/* Bottom-bar message — "Applied 12.0V", hints, warnings. Drawn IN the bar
 * for its lifetime; never over the readouts. life 0 = none. */
static char        s_msg[40];
static uint16_t    s_msg_col = 0;
static uint32_t    s_msg_tick = 0, s_msg_life = 0;
static uint32_t    s_msg_hold = 0;       /* a key press cannot dismiss it before this tick */
static uint8_t     s_msg_seq = 0;

/* Redraw caches: view = what owns the content area. A change clears it and
 * resets every per-screen cache (see UI_Update). */
static uint16_t    s_prev_view = 0xFFFF;
static uint8_t     s_home_inv = 1;       /* the view was cleared: DSH and GRP text must be redrawn */

/* Fault overlay state.  s_fault_acked_seq holds the g_fault_seq value the
 * user last dismissed with SELECT.  A fault is "unacknowledged" — and the
 * red overlay/status bar are shown — whenever a hardware fault is active
 * AND a newer fault instance has been logged since that dismiss.  Keying off
 * the monotonic sequence (not a g_hw_fault rising edge) means a fault that
 * re-asserts within one UI frame still re-displays: dismissing a fault whose
 * cause is still present used to silently revert to the normal screen and
 * draw live readings over the half-erased red overlay. */
static uint32_t    s_fault_acked_seq = 0;

/* True while there is an active, unacknowledged hardware fault. Public
 * (declared in ui.h): the main loop's graph blit runs at sample cadence
 * outside UI_Update and must not paint over the latched fault overlay. */
uint8_t UI_FaultActive(void)
{
    return (uint8_t)(g_hw_fault && (g_fault_seq != s_fault_acked_seq));
}

/* Show a bar message. txt == NULL: the caller already formatted s_msg. */
static void ui_msg(const char *txt, uint16_t col, uint32_t life_ms)
{
    if (txt != NULL) snprintf(s_msg, sizeof(s_msg), "%s", txt);
    s_msg_col  = col;
    s_msg_tick = s_msg_hold = HAL_GetTick();
    s_msg_life = life_ms;
    s_msg_seq++;
}

/* A key press dismisses the bar message (so the bar and the hold fill show
 * again) — unless it is a warning still inside its guaranteed 2 s. */
static void msg_dismiss(void)
{
    if ((int32_t)(HAL_GetTick() - s_msg_hold) >= 0) s_msg_life = 0;
}

/* Public message hook (e.g. main.c boot-PDO request failure, unrequested PD
 * voltage change). The text is copied. These are warnings: a key press
 * cannot dismiss them during their first 2 s. */
void UI_FlashMessage(const char *msg, uint32_t life_ms)
{
    ui_msg(msg, COL_YELLOW, life_ms);
    s_msg_hold = s_msg_tick + ((life_ms < 2000U) ? life_ms : 2000U);
}

/* ------------------------------------------------------------------ */
/*  Text helpers                                                       */
/* ------------------------------------------------------------------ */

/** Bitmap and pixel width of one character in a UGUI font that has a width
 *  table (FONT_SM and FONT_MD do). Header: [1] cell width, [2] height,
 *  [3..4] chars, [5..6] offsets, [7..8] bytes per char, then the width table,
 *  the offset table (a range is a start with bit 15 set, followed by its end)
 *  and the bitmaps (rows of (cell width + 7) / 8 bytes, LSB = left pixel).
 *  Returns NULL (width 0) for a character the font does not have. */
static const uint8_t *font_glyph(const uint8_t *f, char ch, uint8_t *w)
{
    uint16_t noff = (uint16_t)(((uint16_t)f[5] << 8) | f[6]);
    const uint8_t *wt = f + 10;
    const uint8_t *ot = wt + (((uint16_t)f[3] << 8) | f[4]);
    uint16_t idx = 0, c = (uint8_t)ch;
    *w = 0;
    for (uint16_t i = 0; i < noff; i++) {
        uint16_t o = (uint16_t)(((uint16_t)ot[2U * i] << 8) | ot[2U * i + 1U]);
        if (o & 0x8000U) {
            uint16_t s = o & 0x7FFFU;
            i++;
            uint16_t e = (uint16_t)(((uint16_t)ot[2U * i] << 8) | ot[2U * i + 1U]);
            if (c >= s && c <= e) { idx = (uint16_t)(idx + c - s); goto found; }
            idx = (uint16_t)(idx + e - s + 1U);
        } else {
            if (o == c) goto found;
            idx++;
        }
    }
    return NULL;
found:
    *w = wt[idx];
    return ot + 2U * noff + (uint32_t)idx * (((uint16_t)f[7] << 8) | f[8]);
}

static uint8_t font_cw(const uint8_t *f, char ch)
{
    uint8_t w;
    (void)font_glyph(f, ch, &w);
    return w;
}

static uint16_t text_w(const uint8_t *font, const char *s)
{
    uint16_t w = 0;
    while (*s) w = (uint16_t)(w + font_cw(font, *s++));
    return w;
}

/* "12.0V" / "3.25A" into b (FMT_SZ bytes); returns b. */
#define FMT_SZ 16
static char *fmt_mv(char *b, uint32_t mv)
{
    snprintf(b, FMT_SZ, "%lu.%luV", (unsigned long)(mv / 1000U), (unsigned long)((mv % 1000U) / 100U));
    return b;
}

static char *fmt_ma(char *b, uint32_t ma)
{
    snprintf(b, FMT_SZ, "%lu.%02luA", (unsigned long)(ma / 1000U), (unsigned long)((ma % 1000U) / 10U));
    return b;
}

/* ------------------------------------------------------------------ */
/*  Source capabilities                                                */
/*  PDO bit-field decoding per USB PD 3.1 spec:                        */
/*    bits[31:30] = type (0=Fixed, 3=Augmented)                        */
/*    For Fixed:  bits[19:10]*50mV = voltage, bits[9:0]*10mA = current */
/*    For APDO:   bits[29:28] = subtype (0=PPS, 1=AVS/EPR)            */
/* ------------------------------------------------------------------ */

/** A budget-limited charger (e.g. a second sink sharing its power budget)
 *  may advertise degenerate APDOs with zeroed range/power (AVS 0.0-0.0V 0W).
 *  Those cannot be requested, so hide them from all selection lists and
 *  range calculations. Charger Info still shows the raw set (diagnostic). */
static uint8_t UI_PdoUsable(uint32_t pdo)
{
    if (pdo == 0U) return 0U;                 /* zero padding (EPR SPR gap) */
    uint32_t type = (pdo >> 30U) & 0x3U;
    uint32_t sub  = (pdo >> 28U) & 0x3U;
    if (type == 3U && sub == 0U) {            /* SPR PPS */
        uint32_t max_mv = ((pdo >> 17U) & 0xFFU) * 100U;
        uint32_t max_ma = ((pdo >> 0U) & 0x7FU) * 50U;
        return (max_mv != 0U && max_ma != 0U) ? 1U : 0U;
    }
    if (type == 3U && sub == 1U) {            /* EPR AVS */
        uint32_t max_mv = ((pdo >> 17U) & 0x1FFU) * 100U;
        uint32_t pdp_w  = pdo & 0xFFU;
        return (max_mv != 0U && pdp_w != 0U) ? 1U : 0U;
    }
    return 1U;
}

/* 0 = Fixed, 1 = PPS, 2 = EPR AVS, 3 = anything else (not offered) */
static uint8_t pdo_kind(uint32_t pdo)
{
    uint32_t type = (pdo >> 30U) & 0x3U;
    uint32_t sub  = (pdo >> 28U) & 0x3U;
    if (type == 0U) return 0U;
    if (type == 3U && sub <= 1U) return (uint8_t)(sub + 1U);
    return 3U;
}

static uint32_t pdo_fixed_mv(uint32_t pdo) { return ((pdo >> 10U) & 0x3FFU) * 50U; }

/* Maximum current of a PDO; for AVS it follows from the PDP at mv (5 A cap). */
static uint32_t pdo_max_ma(uint32_t pdo, uint32_t mv)
{
    uint8_t k = pdo_kind(pdo);
    if (k == 0U) return (pdo & 0x3FFU) * 10U;
    if (k == 1U) return (pdo & 0x7FU) * 50U;
    if (k == 2U && mv != 0U) {
        uint32_t ma = (pdo & 0xFFU) * 1000000U / mv;
        return (ma > 5000U) ? 5000U : (ma / 50U) * 50U;
    }
    return 0U;
}

/* Snapshot of the source caps and of the programmable ranges in them. Taken
 * by ui_sync() at the top of every UI_Update / UI_HandleButton. */
typedef struct {
    uint32_t lo, hi;      /* mV */
    uint32_t pdo;
    uint8_t  pos;         /* 1-based position in source_caps */
    uint8_t  avs;         /* 1 = EPR AVS, 0 = PPS */
} VRange_t;

static uint32_t c_pdo[14];
static uint8_t  c_n = 0;
static uint8_t  c_active = 0;     /* 1-based position of the contract, 0 = none */
static VRange_t c_rng[6];
static uint8_t  c_nrng = 0;

static void caps_scan(void)
{
    c_n = axxpd_get_src_pdos(c_pdo, 14);
    c_active = axxpd_get_active_pdo_index();
    if (c_active > c_n) c_active = 0;
    uint8_t epr = axxpd_is_epr_active();
    c_nrng = 0;
    for (uint8_t i = 0; i < c_n && c_nrng < 6U; i++) {
        uint32_t p = c_pdo[i];
        uint8_t k = pdo_kind(p);
        if (!UI_PdoUsable(p) || (k != 1U && k != 2U)) continue;
        if (k == 2U && !epr) continue;        /* AVS needs EPR mode: never a live target */
        VRange_t *r = &c_rng[c_nrng++];
        r->lo  = ((p >> 8U) & 0xFFU) * 100U;
        r->hi  = ((p >> 17U) & ((k == 2U) ? 0x1FFU : 0xFFU)) * 100U;
        r->pdo = p;
        r->pos = (uint8_t)(i + 1U);
        r->avs = (uint8_t)(k == 2U);
    }
}

/* PDO rows in display order: Fixed, then PPS, then AVS. */
static void list_build(void)
{
    l_n = 0;
    for (uint8_t pass = 0; pass < 3U; pass++) {
        for (uint8_t f = 0; f < c_n; f++) {
            if (UI_PdoUsable(c_pdo[f]) && pdo_kind(c_pdo[f]) == pass)
                l_pos[l_n++] = (uint8_t)(f + 1U);
        }
    }
}

/* The APDO a voltage is requested from: of the kind in use if one covers it
 * (so a ramp stays on its APDO), else the first that covers it. NULL = no
 * programmable range reaches mv. Mirrors the DPM's first-match-by-variant. */
static const VRange_t *rng_for(uint32_t mv)
{
    const VRange_t *best = NULL;
    uint8_t want = (uint8_t)(c_active != 0U && pdo_kind(c_pdo[c_active - 1U]) == 2U);
    for (uint8_t i = 0; i < c_nrng; i++) {
        const VRange_t *r = &c_rng[i];
        if (mv < r->lo || mv > r->hi) continue;
        if (best == NULL || (best->avs != want && r->avs == want)) best = r;
    }
    return best;
}

/* Position of a Fixed PDO with exactly this voltage, 0 = none. */
static uint8_t fix_pos(uint32_t mv)
{
    for (uint8_t i = 0; i < c_n; i++) {
        if (c_pdo[i] != 0U && pdo_kind(c_pdo[i]) == 0U && pdo_fixed_mv(c_pdo[i]) == mv)
            return (uint8_t)(i + 1U);
    }
    return 0U;
}

/* The contiguous programmable span around cur (overlapping/abutting ranges
 * merged). Returns 0 when cur is not inside any range. */
static uint8_t v_span(uint32_t cur, uint32_t *lo, uint32_t *hi)
{
    uint8_t in = 0;
    *lo = *hi = cur;
    for (uint8_t pass = 0; pass < c_nrng; pass++) {
        for (uint8_t i = 0; i < c_nrng; i++) {
            const VRange_t *r = &c_rng[i];
            if (r->lo <= *hi && r->hi >= *lo) {
                in = 1;
                if (r->lo < *lo) *lo = r->lo;
                if (r->hi > *hi) *hi = r->hi;
            }
        }
    }
    return in;
}

/* Nearest reachable voltage strictly beyond cur in direction dir: a Fixed
 * PDO voltage or the near edge of a range. 0 = nothing further. */
static uint32_t v_outside(uint32_t cur, int dir)
{
    uint32_t best = 0;
    for (uint8_t i = 0; i < (uint8_t)(c_n + c_nrng); i++) {
        uint32_t v;
        if (i < c_n) {
            if (c_pdo[i] == 0U || pdo_kind(c_pdo[i]) != 0U) continue;
            v = pdo_fixed_mv(c_pdo[i]);
        } else {
            v = (dir > 0) ? c_rng[i - c_n].lo : c_rng[i - c_n].hi;
        }
        if (dir > 0) { if (v > cur && (best == 0U || v < best)) best = v; }
        else         { if (v < cur && v > best) best = v; }
    }
    return best;
}

/* One -/+ step from cur. Inside a programmable span: `step` mV, snapped to a
 * multiple of step and clamped to the span. At the edge of a span, or on a
 * Fixed-only voltage: the next reachable point, with *gap = 2 (left a span)
 * or 1 (from a Fixed-only point). Returns cur when nothing lies further. */
static uint32_t v_step(uint32_t cur, int dir, uint32_t step, uint8_t *gap)
{
    uint32_t lo, hi;
    uint8_t in = v_span(cur, &lo, &hi);
    *gap = 0;
    if (in) {
        uint32_t c = (dir > 0) ? (cur / step + 1U) * step
                               : ((cur - 1U) / step) * step;
        if (c > hi) c = hi;
        if (c < lo) c = lo;
        if (c != cur) return c;
    }
    uint32_t n = v_outside(cur, dir);
    if (n == 0U) return cur;
    *gap = in ? 2U : 1U;
    return n;
}

/* Contract voltage / current in mV / mA, 0 without a contract. */
static uint32_t neg_mv(void)
{
    return c_active ? (uint32_t)(axxpd_get_negotiated_v() * 1000.0f + 0.5f) : 0U;
}

static uint32_t neg_ma(void)
{
    return c_active ? (uint32_t)(axxpd_get_negotiated_a() * 1000.0f + 0.5f) : 0U;
}

/* The SET voltage on screen: the live target while a live change is being
 * sent, else what the contract says. */
static uint32_t cur_mv(void) { return s_live ? s_live_mv : neg_mv(); }

/* The current limit: 0 = none (the PDO's maximum applies). While idle this is
 * exactly what is ARMED (axxpd_get_cc_limit): the INA228 OCP sits at
 * min(user OCP, 1.15 x limit), and on PPS/AVS the same value is the requested
 * operating current. Without a limit the SET row shows the maximum. A PPS contract that came up below the
 * APDO's maximum (e.g. "restore last V/I" at boot) is armed by UI_Update. */
static uint32_t cur_lim(void)
{
    return s_live ? s_live_lim : axxpd_get_cc_limit();
}

/* The most the contract (at the SET voltage) can deliver. */
static uint32_t act_max_ma(void)
{
    return c_active ? pdo_max_ma(c_pdo[c_active - 1U], cur_mv()) : 0U;
}

/* The most the source can give at mv, from the PDO dsh_apply would use. */
static uint32_t max_at(uint32_t mv)
{
    if (mv == cur_mv()) return act_max_ma();
    const VRange_t *r = rng_for(mv);
    uint8_t fp = fix_pos(mv);
    return r ? pdo_max_ma(r->pdo, mv) : fp ? pdo_max_ma(c_pdo[fp - 1U], mv) : 0U;
}

/* The limit as a number: the limit, or the maximum when there is none. */
static uint32_t cur_ma(void)
{
    uint32_t lim = cur_lim();
    return lim ? lim : act_max_ma();
}

/* DSH while changing: the chosen current as a number, never above what the
 * source can give at the chosen voltage. */
static uint32_t e_ma(void)
{
    uint32_t mx = max_at(e_mv);
    return (e_lim == 0U || e_lim > mx) ? mx : e_lim;
}

static uint8_t dsh_changed(void)
{
    return (uint8_t)(e_mv != cur_mv() || e_ma() != cur_ma());
}

/* 1 = mv can be reached from the contract without leaving the programmable
 * range, so the output may stay on. */
static uint8_t same_span(uint32_t mv)
{
    uint32_t lo, hi;
    return (uint8_t)(v_span(neg_mv(), &lo, &hi) && mv >= lo && mv <= hi);
}

/* What "restore last V/I" stores: the contract exactly as Output_Disable()
 * stores it (same truncation), so the two writers never disagree and an OFF
 * does not cost a second flash erase. Deferred: no write in this context. */
static void save_last(void)
{
    uint32_t lv = (uint32_t)(axxpd_get_negotiated_v() * 1000.0f);
    uint32_t la = (uint32_t)(axxpd_get_negotiated_a() * 1000.0f);
    if (c_active != 0U && lv >= 3300U) Settings_SetLastDeferred(lv, la);
}


/* ------------------------------------------------------------------ */
/*  Status bar — 30px, shared across all screens                       */
/*  Shows output state (ON/OFF) and negotiated PD contract info.       */
/*  Background color provides at-a-glance status:                      */
/*    grey = output off, green = output on, red = HW fault active      */
/* ------------------------------------------------------------------ */
static void UI_DrawStatusBar(uint8_t output_on, float ntc_temp)
{
    char buf[32];
    uint16_t bar_bg, bar_fg;

    /* Background color encodes system state visually */
    if (UI_FaultActive()) {
        bar_bg = RGB(180,0,0); bar_fg = COL_WHITE;           /* red = fault */
    } else if (output_on) {
        bar_bg = RGB(90,220,90); bar_fg = COL_BLACK;         /* bright green = on */
    } else {
        bar_bg = RGB(122,122,122); bar_fg = RGB(255,255,255); /* grey = off, white text */
    }

    /* Only repaint bar background on state transitions to avoid flicker */
    static uint16_t prev_bar_bg = 0xFFFF;
    static uint8_t prev_lock_drawn = 0xFF;  /* track padlock state to avoid flicker */
    static uint8_t prev_timer = 0xFF, prev_tw = 0;   /* shutoff-timer text on screen */
    /* Text is the slowest thing to draw (tens of ms for this bar): only when
     * it changed, and once a second in case the panel lost something. */
    static char     prev_txt[32] = "";
    static uint32_t prev_txt_t = 0;
    if (bar_bg != prev_bar_bg) {
        LCD_Fill(0, 0, SCREEN_W - 1, STATUSBAR_H - 1, bar_bg);
        prev_bar_bg = bar_bg;
        prev_lock_drawn = 0xFF;  /* force padlock redraw after bg wipe */
        prev_timer = 0xFF;
        prev_txt[0] = '\0';
    }

    /* Text is drawn with matching bgcolor so it overwrites in-place (no flicker).
     * Bottom-aligned within the 30px bar (font is 18px, 4px pad from bottom). */
    #define SBAR_TY  (STATUSBAR_H - 18)
    if (UI_FaultActive()) {
        LCD_PutStr(DRAW_X, SBAR_TY, "FAULT! HW PROTECTION              ", FONT_SM, COL_WHITE, bar_bg);
    } else {
        /* Show PD mode (SPR/PPS/EPR) and negotiated contract */
        const char *mode = axxpd_is_epr_active() ? "EPR" :
                           (axxpd_is_pps_active() ? "PPS" : "SPR");
        float v = axxpd_get_negotiated_v();
        float a = axxpd_get_negotiated_a();
        /* Padlock icon — only redraw on state change to prevent flicker */
        if (ui_locked != prev_lock_drawn) {
            uint16_t lock_x = DRAW_X + 40;
            uint16_t lock_y = SBAR_TY - 3;   /* 3 px clear of the bar's bottom edge */
            if (ui_locked)
                draw_padlock(lock_x, lock_y, bar_fg, bar_bg);
            else
                LCD_Fill(lock_x, lock_y, lock_x + PADLOCK_W - 1, lock_y + PADLOCK_H - 1, bar_bg);
            prev_lock_drawn = ui_locked;
        }

        /* Contract text at x=+75 (the 2-decimal amps need the width; UGUI
         * draws past the panel edge, no clip). While the shutoff timer counts
         * down the "SRC: " prefix is dropped so both fit, and the timer is
         * right-aligned: its text gets shorter as it runs (1000s -> 999s), so
         * whatever the previous, wider text covered is cleared. */
        {
            uint16_t rem = Timer_GetRemaining();
            uint8_t tv = (uint8_t)(rem > 0U);
            if (tv != prev_timer) {
                LCD_Fill(DRAW_X + 75, SBAR_TY, SCREEN_W - 1, SBAR_TY + 17, bar_bg);
                prev_timer = tv;
                prev_tw = 0;
                prev_txt[0] = '\0';
            }
            if (axxpd_get_active_pdo_index() == 0U)
                snprintf(buf, sizeof(buf), "No charger%20s", "");
            else
                snprintf(buf, sizeof(buf), "%s%s %.1fV %.2fA   ", tv ? "" : "SRC: ",
                         mode, (double)v, (double)a);
            if (strcmp(buf, prev_txt) != 0 || (HAL_GetTick() - prev_txt_t) >= 1000U) {
                strcpy(prev_txt, buf);
                prev_txt_t = HAL_GetTick();
                LCD_PutStr(DRAW_X, SBAR_TY, output_on ? "ON " : "OFF", FONT_SM, bar_fg, bar_bg);
                LCD_PutStr(DRAW_X + 75, SBAR_TY, buf, FONT_SM, bar_fg, bar_bg);
            }
            if (tv) {
                snprintf(buf, sizeof(buf), "T:%us", (unsigned)rem);
                uint8_t w = (uint8_t)text_w(FONT_SM, buf);
                if (w < prev_tw)
                    LCD_Fill(SCREEN_W - 2 - prev_tw, SBAR_TY, SCREEN_W - 3 - w, SBAR_TY + 17, bar_bg);
                LCD_PutStr(SCREEN_W - 2 - w, SBAR_TY, buf, FONT_SM, bar_fg, bar_bg);
                prev_tw = w;
            }
        }

        /* Padlock icon drawn above alongside ON/OFF text */
    }
}

/* ------------------------------------------------------------------ */
/*  DSH screen                                                         */
/*                                                                     */
/*  y=37  | 12.4V  (XL, yellow)  |  1.23A  (XL, orange)  |  measured  */
/*  y=79  | SET: 12.0V           |  LIM: 3.00A            |  targets   */
/*  y=105 | 15.25 W  (LG, green) | CC/CV (SM, blue)       |  power    */
/*                                                                     */
/*  While changing, the value - and + act on is black in a yellow box.  */
/*  Without a contract both read "--". The set current is the PPS/AVS   */
/*  constant-current request plus the OCP trip; on a Fixed contract     */
/*  only the OCP trip. Without a limit it is the charger's maximum.     */
/* ------------------------------------------------------------------ */
#define COL_CURRENT    RGB(255, 100, 40)   /* lighter orange for current readings */
#define COL_POWER      RGB(90, 220, 90)    /* bright green for power readings */
#define COL_CCCV       RGB(93, 162, 240)
#define COL_RIGHT      168                 /* X pixel where the right column (current) begins */
#define SET_Y          (CONTENT_Y + 42)    /* y of the SET row */
#define SET_VX         (DRAW_X + 60)       /* value x: after "SET: " (60 px in FONT_MD) */
#define SET_AX         (COL_RIGHT + 60)
#define BAN_Y0         (CONTENT_Y + 66)    /* top of the bottom region */

/* One SET value: repainted only when its text or its box changed. The box is
 * 2 px taller than the digits above and ends 3 px above the watts row; the
 * glyph cell is 24 px, so the two rows it paints below the box are blacked
 * out again. */
static void set_value(uint16_t x, uint16_t xr, const char *t, char *prev,
                      uint8_t box, uint8_t *pbox, uint16_t col)
{
    if (box == *pbox && strcmp(t, prev) == 0) return;
    uint16_t x1 = (uint16_t)(x + text_w(FONT_MD, t) + 3U);
    if (box != *pbox || strlen(t) != strlen(prev)) {
        LCD_Fill(x - 4, SET_Y - 2, xr, SET_Y + 23, COL_BG);
        if (box) LCD_Fill(x - 4, SET_Y - 2, x1, SET_Y + 21, COL_YELLOW);
    }
    strcpy(prev, t);
    *pbox = box;
    LCD_PutStr(x, SET_Y, (char *)t, FONT_MD, box ? COL_BLACK : col, box ? COL_YELLOW : COL_BG);
    if (box) LCD_Fill(x, SET_Y + 22, x1, SET_Y + 23, COL_BG);
}

static void UI_DrawDashboard(INA228_Reading_t *r, float ntc_temp, uint8_t output_on)
{
    char buf[32];
    static char    p_v[FMT_SZ + 2], p_a[FMT_SZ];
    static uint8_t p_vbox, p_abox, p_slot, s_autostart_banner, cable_warn_shown;
    uint8_t inv = s_home_inv;
    s_home_inv = 0;

    UI_DrawStatusBar(output_on, ntc_temp);

    if (inv) {      /* content was cleared: forget what is on screen */
        p_v[0] = p_a[0] = '\0';
        p_vbox = p_abox = p_slot = 0xFF;
        s_autostart_banner = 0;
        cable_warn_shown = 0;
        LCD_PutStr(DRAW_X, SET_Y, "SET: ", FONT_MD, COL_YELLOW, COL_BG);
        LCD_PutStr(COL_RIGHT, SET_Y, "LIM: ", FONT_MD, COL_CURRENT, COL_BG);
    }

    /* Measured voltage / current — auto-format to 3 significant digits */
    fmt_3sig(buf, sizeof(buf), r->voltage_v, "V", " ");
    LCD_PutStr(DRAW_X, CONTENT_Y, buf, FONT_XL, COL_YELLOW, COL_BG);
    fmt_3sig(buf, sizeof(buf), r->current_a, "A", " ");
    LCD_PutStr(COL_RIGHT, CONTENT_Y, buf, FONT_XL, COL_CURRENT, COL_BG);

    /* SET row: the values being chosen, else the present ones */
    if (c_active == 0U) strcpy(buf, "--");
    else fmt_mv(buf, s_edit ? e_mv : cur_mv());
    set_value(SET_VX, COL_RIGHT - 6, buf, p_v, (uint8_t)(s_edit && !s_fld), &p_vbox, COL_YELLOW);
    if (c_active == 0U) strcpy(buf, "--");
    else fmt_ma(buf, s_edit ? e_ma() : cur_ma());
    set_value(SET_AX, SCREEN_W - 1, buf, p_a, (uint8_t)(s_edit && s_fld), &p_abox, COL_CURRENT);

    /* Bottom region: normally the power + CC/CV + cable-drop readouts, but while
     * a boot autostart is counting down it is REPLACED by the countdown banner.
     * Drawing one OR the other (never both) in this region is essential — the
     * banner and the power/CC-CV readouts share these pixels, and letting both
     * paint every frame is what caused the flicker/overwrite. Output is off
     * during the countdown, so the readouts carry no useful info meanwhile. */
    if (Boot_AutostartPending()) {
        if (!s_autostart_banner) {           /* fill once, then only text repaints */
            LCD_Fill(0, BAN_Y0, SCREEN_W - 1, NAVBAR_Y - 1, COL_SEL_BG);
            s_autostart_banner = 1;
        }
        int secs = Boot_AutostartSecsRemaining();
        if (secs > 0) snprintf(buf, sizeof(buf), "Autostarting in: %d", secs);
        else          snprintf(buf, sizeof(buf), "Autostarting...   ");
        LCD_PutStr(DRAW_X, CONTENT_Y + 68, buf,               FONT_SM, COL_WHITE, COL_SEL_BG);
        LCD_PutStr(DRAW_X, CONTENT_Y + 86, "SELECT to abort", FONT_SM, COL_WHITE, COL_SEL_BG);
        return;
    }
    if (s_autostart_banner) {            /* leaving the countdown — clear the strip */
        LCD_Fill(0, BAN_Y0, SCREEN_W - 1, NAVBAR_Y - 1, COL_BG);
        s_autostart_banner = 0;
        p_slot = 0xFF;
        cable_warn_shown = 0;
    }

    /* Power reading — >=100W:"123W"  >=10W:"77.8W"  <10W:"5.23W" */
    fmt_3sig(buf, sizeof(buf), r->power_w, "W", " ");
    LCD_PutStr(DRAW_X, CONTENT_Y + 68, buf, FONT_LG, COL_POWER, COL_BG);

    /* Mode slot: CV / CC with the output on; "Output goes OFF" (red) when a
     * chosen voltage can only be applied with the output off — it is turned
     * off first. 0 = empty, 1 = CV, 2 = CC, 3 = warning. */
    {
        uint8_t slot = 0;
        if (output_on) {
            float neg_a = (float)cur_ma() / 1000.0f;
            slot = (r->current_a > 0.1f && neg_a > 0.1f && r->current_a >= neg_a * 0.95f) ? 2U : 1U;
            if (s_edit && e_mv != neg_mv() && !same_span(e_mv)) slot = 3U;
        }
        if (slot != p_slot) {
            LCD_Fill(DRAW_X + 160, CONTENT_Y + 68, SCREEN_W - 1, CONTENT_Y + 85, COL_BG);
            if (slot == 3U)
                LCD_PutStr(DRAW_X + 160, CONTENT_Y + 68, "Output goes OFF", FONT_SM, COL_RED, COL_BG);
            else if (slot != 0U)
                LCD_PutStr(DRAW_X + 160, CONTENT_Y + 68, (slot == 2U) ? "CC" : "CV",
                           FONT_SM, COL_CCCV, COL_BG);
            p_slot = slot;
        }
    }

    /* Cable voltage drop warning — shown when INA228 available and drop > 0.3V */
    {
        float drop = axxpd_get_negotiated_v() - r->voltage_v;
        if (output_on && g_ina.hi2c != NULL && r->current_a > 0.1f && drop > 0.3f) {
            snprintf(buf, sizeof(buf), "Cable:-%4.2fV", (double)drop);
            LCD_PutStr(DRAW_X + 160, CONTENT_Y + 86, buf, FONT_SM, COL_WHITE, COL_BG);
            cable_warn_shown = 1;
        } else if (cable_warn_shown) {
            LCD_Fill(DRAW_X + 160, CONTENT_Y + 86, SCREEN_W - 1, CONTENT_Y + 104, COL_BG);
            cable_warn_shown = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Graph screen — V/I rolling trace with numeric readouts above       */
/*  Changing: - and + pick the time window, shown at once.             */
/* ------------------------------------------------------------------ */
static void UI_DrawGraph(INA228_Reading_t *r, float ntc_temp, uint8_t output_on)
{
    char buf[16];

    UI_DrawStatusBar(output_on, ntc_temp);

    /* Numeric readouts above the plot, 5 times a second: drawing text on every
     * pass slowed the scrolling down to half speed. Trailing spaces overwrite
     * residual chars when the value string shrinks. */
    static uint32_t text_t = 0;
    if (s_home_inv || (HAL_GetTick() - text_t) >= 200U) {
    s_home_inv = 0;
    text_t = HAL_GetTick();
    fmt_v4sig(buf, sizeof(buf), r->voltage_v, "V", "  ");
    LCD_PutStr(DRAW_X, CONTENT_Y, buf, FONT_MD, COL_YELLOW, COL_BG);

    fmt_3sig(buf, sizeof(buf), r->current_a, "A", "  ");
    LCD_PutStr(DRAW_X + 155, CONTENT_Y, buf, FONT_MD, COL_CURRENT, COL_BG);
    }

    /* Graph scrolling is blitted from the sample cadence in the main loop
     * (beat-free 1 px steps). This call is a cheap no-op unless the grid/axes
     * need a full redraw (screen entry or axis rescale) or the window changed.
     * While changing, the window being chosen is shown; cancel goes back. */
    Graph_SetWindow(s_edit ? (uint8_t)s_edit_val : Settings_GetGraphWindow());
    Graph_Draw();
}

/* ------------------------------------------------------------------ */
/*  PDO screen — every usable PDO;  PRE screen — presets P1..P5        */
/*                                                                     */
/*  |1:  FIX          5.0V  3.00A     green bar = the entry in use     */
/*   5:  PPS     3.3-21.0V  5.00A                                      */
/*   P1: PRESET      12.0V  2.00A     yellow; an empty slot is grey    */
/*                                                                     */
/*  The cursor only shows while choosing. Hold: USE the entry, or SAVE */
/*  the present SET V + A into an empty preset.                        */
/* ------------------------------------------------------------------ */
#define LIST_ROW_H   20
#define LIST_VISIBLE 5
#define LIST_X1      313      /* rows stop short of the scrollbar */

/* First row and number of rows of the list on the current screen. */
static uint8_t list_first(void) { return (current_screen == UI_SCREEN_PDOS) ? PRESET_SLOTS : 0U; }
static uint8_t list_count(void) { return (current_screen == UI_SCREEN_PDOS) ? l_n : PRESET_SLOTS; }

/* PDO row of the entry in use (cursor seed); the first one without a contract. */
static uint8_t list_seed(void)
{
    for (uint8_t k = 0; k < l_n; k++) {
        if (l_pos[k] == c_active) return (uint8_t)(PRESET_SLOTS + k);
    }
    return PRESET_SLOTS;
}

/* What a hold does on the highlighted row, for the bar's hold cell. */
static void list_hold_label(char *buf, size_t sz, uint8_t *raw)
{
    if (list_cursor < PRESET_SLOTS) {
        if (Settings_PresetIsEmpty(list_cursor)) snprintf(buf, sz, "SAVE");
        else snprintf(buf, sz, "USE P%u", (unsigned)(list_cursor + 1U));
        return;
    }
    uint8_t k = (uint8_t)(list_cursor - PRESET_SLOTS);
    if (k >= l_n) return;
    uint32_t pdo = c_pdo[l_pos[k] - 1U];
    uint8_t kind = pdo_kind(pdo);
    if (l_pos[k] == c_active) {
        *raw = 1;
        snprintf(buf, sz, "in use");
    } else {
        char v[FMT_SZ];
        snprintf(buf, sz, "USE %s", (kind == 0U) ? fmt_mv(v, pdo_fixed_mv(pdo))
                                  : (kind == 1U) ? "PPS" : "AVS");
    }
}

static void UI_DrawList(float ntc_temp, uint8_t output_on)
{
    UI_DrawStatusBar(output_on, ntc_temp);

    uint8_t first = list_first(), total = list_count();
    uint8_t visible = (total < LIST_VISIBLE) ? total : LIST_VISIBLE;
    uint8_t cur = s_edit ? (uint8_t)(list_cursor - first) : 0xFEU;
    /* Row to keep in view: the cursor, or while only looking the entry in use */
    uint8_t show = s_edit ? cur : (first != 0U) ? (uint8_t)(list_seed() - first) : 0U;
    if (show < list_scroll) list_scroll = show;
    if (show >= list_scroll + visible) list_scroll = (uint8_t)(show - visible + 1U);
    if (list_scroll + visible > total) list_scroll = (uint8_t)(total - visible);

    /* Everything a row shows goes into the hash: the PDO words, which one is
     * in use, and the preset values. Any change repaints the whole list. */
    uint32_t hash = c_active + total * 64U;
    for (uint8_t i = 0; i < c_n; i++) hash = hash * 31U + c_pdo[i];
    for (uint8_t i = 0; i < PRESET_SLOTS; i++) {
        if (!Settings_PresetIsEmpty(i)) {
            Preset_t *p = Settings_GetPreset(i);
            hash = hash * 31U + p->voltage_mv + (p->current_ma << 16) + i + 1U;
        }
    }
    uint8_t full = (s_list_prev_cursor == 0xFF || list_scroll != s_list_prev_scroll ||
                    hash != s_list_prev_hash);
    if (full && visible < LIST_VISIBLE)          /* rows that are no longer there */
        LCD_Fill(0, CONTENT_Y, SCREEN_W - 1, CONTENT_Y + LIST_VISIBLE * LIST_ROW_H - 1, COL_BG);
    if (full && total == 0U)
        LCD_PutStr(DRAW_X, CONTENT_Y, "No charger", FONT_SM, COL_GREY, COL_BG);

    for (uint8_t i = 0; i < visible; i++) {
        uint8_t row = (uint8_t)(list_scroll + i), idx = (uint8_t)(first + row);
        uint8_t sel = (row == cur);
        if (!full && sel == (row == s_list_prev_cursor)) continue;

        uint16_t y  = (uint16_t)(CONTENT_Y + i * LIST_ROW_H);
        uint16_t bg = sel ? COL_SEL_BG : COL_BG;
        uint16_t fg = COL_WHITE;
        char tag[6], v[24], a[FMT_SZ];
        const char *typ;
        a[0] = '\0';
        LCD_Fill(0, y, LIST_X1, y + LIST_ROW_H - 1, bg);

        if (idx < PRESET_SLOTS) {
            snprintf(tag, sizeof(tag), "P%u:", (unsigned)(idx + 1U));
            typ = "PRESET";
            if (Settings_PresetIsEmpty(idx)) {
                strcpy(v, "empty");
                fg = COL_GREY;
            } else {
                Preset_t *p = Settings_GetPreset(idx);
                fmt_mv(v, p->voltage_mv);
                fmt_ma(a, p->current_ma);
                fg = COL_YELLOW;
            }
        } else {
            uint8_t k = (uint8_t)(idx - PRESET_SLOTS);
            uint8_t pos = l_pos[k];
            uint32_t pdo = c_pdo[pos - 1U];
            uint8_t kind = pdo_kind(pdo);
            snprintf(tag, sizeof(tag), "%u:", (unsigned)(k + 1U));
            if (pos == c_active)       /* marker: this entry is in use */
                LCD_Fill(4, y + 2, 7, y + 14, sel ? COL_WHITE : COL_POWER);
            if (kind == 0U) {
                typ = "FIX";
                fmt_mv(v, pdo_fixed_mv(pdo));
                fmt_ma(a, pdo_max_ma(pdo, 0));
            } else {
                uint32_t lo = ((pdo >> 8U) & 0xFFU) * 100U;
                uint32_t hi = ((pdo >> 17U) & ((kind == 2U) ? 0x1FFU : 0xFFU)) * 100U;
                snprintf(v, sizeof(v), "%lu.%lu-%s",
                         (unsigned long)(lo / 1000U), (unsigned long)((lo % 1000U) / 100U),
                         fmt_mv(a, hi));
                if (kind == 1U) {
                    typ = "PPS";
                    fmt_ma(a, pdo_max_ma(pdo, 0));
                } else {
                    typ = "AVS";
                    snprintf(a, sizeof(a), "%luW", (unsigned long)(pdo & 0xFFU));
                }
            }
        }
        if (sel) fg = COL_WHITE;
        LCD_PutStr(DRAW_X, y + TEXT_VPAD, tag, FONT_SM, fg, bg);
        LCD_PutStr(DRAW_X + 36, y + TEXT_VPAD, (char *)typ, FONT_SM, fg, bg);
        LCD_PutStr((uint16_t)(180U - text_w(FONT_SM, v)), y + TEXT_VPAD, v, FONT_SM, fg, bg);
        LCD_PutStr((uint16_t)(240U - text_w(FONT_SM, a)), y + TEXT_VPAD, a, FONT_SM, fg, bg);
    }
    s_list_prev_cursor = cur;
    s_list_prev_scroll = list_scroll;
    s_list_prev_hash   = hash;

    if (total > visible)
        ui_draw_scrollbar(total, visible, list_scroll, CONTENT_Y, LIST_VISIBLE * LIST_ROW_H);
}

/* ------------------------------------------------------------------ */
/*  Energy screen — cumulative Ah/Wh from INA228 hardware accumulators */
/*  A SELECT tap asks to reset the counters (hold = YES).               */
/*                                                                     */
/*  y=37  |  12.40V              |  (full width, large font)           */
/*  y=77  |  1.234A   |  15.25 W |  (two columns: current + power)    */
/*  y=103 |  0.123 Ah | 1.234 Wh |  (two columns: charge + energy)    */
/* ------------------------------------------------------------------ */
/* Format an accumulated charge in Ah with 3 sig figs. */
static void fmt_charge(char *buf, size_t sz, float ah)
{
    if (ah < 0.0f) ah = 0.0f;
    if (ah < 9.995f)
        snprintf(buf, sz, "%.3fAh", (double)ah);
    else if (ah < 99.95f)
        snprintf(buf, sz, "%.1fAh", (double)ah);
    else
        snprintf(buf, sz, "%.0fAh", (double)ah);
}

/* Format accumulated energy in Wh with 3 sig figs. */
static void fmt_energy(char *buf, size_t sz, float wh)
{
    if (wh < 0.0f) wh = 0.0f;
    if (wh < 9.995f)
        snprintf(buf, sz, "%.3fWh", (double)wh);
    else if (wh < 99.95f)
        snprintf(buf, sz, "%.1fWh", (double)wh);
    else
        snprintf(buf, sz, "%.0fWh", (double)wh);
}

static void UI_DrawEnergy(INA228_Reading_t *r, float ntc_temp, uint8_t output_on)
{
    char buf[26], num[16];

    /* Row layout (content area is y=37..141; the last row ends 4 px above
     * the bar, and avg / peak do not touch):
     *   37  SM   live V | A | W (3 columns, color-coded)
     *   56  ---- divider
     *   58  SM   SESSION label | hh:mm:ss runtime
     *   77  MD   accumulated charge | energy (the headline numbers)
     *  101  SM   avg current | avg power      (since reset)
     *  120  SM   peak current | peak power    (since reset)  */
    #define NRG_COL2   118
    #define NRG_COL3   222
    #define NRG_COL_R  165

    UI_DrawStatusBar(output_on, ntc_temp);

    /* Live readings */
    fmt_v4sig(buf, sizeof(buf), r->voltage_v, "V", " ");
    LCD_PutStr(DRAW_X, CONTENT_Y, buf, FONT_SM, COL_YELLOW, COL_BG);
    fmt_3sig(buf, sizeof(buf), r->current_a, "A", " ");
    LCD_PutStr(NRG_COL2, CONTENT_Y, buf, FONT_SM, COL_CURRENT, COL_BG);
    fmt_3sig(buf, sizeof(buf), r->power_w, "W", " ");
    LCD_PutStr(NRG_COL3, CONTENT_Y, buf, FONT_SM, COL_POWER, COL_BG);

    LCD_Fill(DRAW_X, CONTENT_Y + 19, SCREEN_W - DRAW_X - 1, CONTENT_Y + 19, COL_GREY);

    /* Session runtime since accumulator reset */
    {
        uint32_t secs = (HAL_GetTick() - g_session_t0) / 1000U;
        if (secs > 359999U) secs = 359999U;  /* cap display at 99:59:59 */
        LCD_PutStr(DRAW_X, CONTENT_Y + 21, "ENERGY SESSION", FONT_SM, COL_CCCV, COL_BG);
        snprintf(buf, sizeof(buf), "%02lu:%02lu:%02lu",
                 (unsigned long)(secs / 3600U),
                 (unsigned long)((secs / 60U) % 60U),
                 (unsigned long)(secs % 60U));
        LCD_PutStr(NRG_COL3, CONTENT_Y + 21, buf, FONT_SM, COL_WHITE, COL_BG);

        /* Accumulators — the headline numbers */
        fmt_charge(num, sizeof(num), r->charge_ah);
        snprintf(buf, sizeof(buf), "%-9s", num);
        LCD_PutStr(DRAW_X, CONTENT_Y + 40, buf, FONT_MD, COL_CURRENT, COL_BG);
        fmt_energy(num, sizeof(num), r->energy_wh);
        snprintf(buf, sizeof(buf), "%-9s", num);
        LCD_PutStr(NRG_COL_R, CONTENT_Y + 40, buf, FONT_MD, COL_POWER, COL_BG);

        /* Averages since reset.  In the first seconds the rate is too noisy
         * to be meaningful, so show 0 (a fixed-width number) rather than a
         * shorter "--" placeholder that would leave the wider populated value
         * (and its unit) half-overwritten on screen. */
        {
            float hours = (secs >= 10U) ? ((float)secs / 3600.0f) : 0.0f;
            float avg_a = (hours > 0.0f) ? (r->charge_ah / hours) : 0.0f;
            fmt_3sig(num, sizeof(num), avg_a, "A", "");
            snprintf(buf, sizeof(buf), "avg %s ", num);
            LCD_PutStr(DRAW_X, CONTENT_Y + 64, buf, FONT_SM, COL_CURRENT, COL_BG);
            float avg_w = (hours > 0.0f) ? (r->energy_wh / hours) : 0.0f;
            fmt_3sig(num, sizeof(num), avg_w, "W", "");
            snprintf(buf, sizeof(buf), "avg %s ", num);
            LCD_PutStr(NRG_COL_R, CONTENT_Y + 64, buf, FONT_SM, COL_POWER, COL_BG);
        }
    }

    /* Peaks since reset */
    fmt_3sig(num, sizeof(num), g_peak_current_a, "A", "");
    snprintf(buf, sizeof(buf), "peak %s ", num);
    LCD_PutStr(DRAW_X, CONTENT_Y + 83, buf, FONT_SM, COL_CURRENT, COL_BG);
    fmt_3sig(num, sizeof(num), g_peak_power_w, "W", "");
    snprintf(buf, sizeof(buf), "peak %s ", num);
    LCD_PutStr(NRG_COL_R, CONTENT_Y + 83, buf, FONT_SM, COL_POWER, COL_BG);
}

/* Settings incremental redraw tracking */
static uint8_t s_set_prev_group = 0xFF;
static uint8_t s_set_prev_level = 0xFF;
static uint8_t s_set_scroll = 0;
static uint8_t s_set_prev_adj = 0;              /* previous adjusting_flag state */
static uint8_t s_set_dirty = 0;                 /* highlighted row's value changed: repaint it */
static uint8_t s_dlg_drawn = 0;                 /* confirm dialog is on screen */

/* ------------------------------------------------------------------ */
/*  Tool overlay state                                                 */
/* ------------------------------------------------------------------ */
#define TOOL_NONE           0
#define TOOL_CHARGER_INFO   1
#define TOOL_CABLE_INFO     3
#define TOOL_SELFTEST       4

static uint8_t tool_active = TOOL_NONE;  /* currently active tool (TOOL_*) */
static int8_t  tool_scroll = 0;           /* scroll offset within tool display */
static uint8_t tool_drawn  = 0;           /* 0 = needs redraw */

/* Selftest — walks all PDOs (Fixed + PPS mid + AVS mid) + random, measures, pass/fail */
#define ST_MAX_STEPS 40
#define ST_RANDOM_STEPS 5
typedef struct {
    char     label[26];
    uint16_t req_mv;
    uint16_t meas_mv;
    uint8_t  pass;    /* 0=pending, 1=pass, 2=fail */
} SelftestResult_t;

static SelftestResult_t st_results[ST_MAX_STEPS];
static uint8_t  st_count     = 0;
static uint8_t  st_step      = 0;
static uint8_t  st_done      = 0;
static uint8_t  st_running   = 0;
/* [FIX 2026-11-15] I7: the self-test energizes the output and steps it up to
 * the charger's max — it starts from the standard confirm dialog (hold = YES)
 * and reports why a run was aborted (fault / enable refused). */
static const char *st_abort_msg = NULL;   /* non-NULL = run aborted, shown in header */

/* Tool screens: yellow "[ title ]" like the settings groups, then rows at a
 * 20 px pitch from the common left margin. */
#define TOOL_TITLE_Y  (CONTENT_Y - 2)
#define TOOL_ROW_Y    (CONTENT_Y + 19)
#define TOOL_ROW_H    20U
#define TOOL_ROWS     4U
static uint32_t st_step_tick = 0;

/* Forward declaration for tool draw functions */
static void Tool_DrawChargerInfo(void);
static void Tool_DrawSelftest(void);

/* ------------------------------------------------------------------ */
/*  PDO type decoder — returns a human-readable line into buf          */
/* ------------------------------------------------------------------ */
static void DecodePDO(uint32_t pdo, uint8_t idx, char *buf, uint8_t bufsz)
{
    uint32_t type = (pdo >> 30U) & 0x3U;
    if (type == 0U) {
        /* Fixed PDO */
        uint32_t mv = ((pdo >> 10U) & 0x3FFU) * 50U;
        uint32_t ma = ((pdo >>  0U) & 0x3FFU) * 10U;
        snprintf(buf, bufsz, "PDO%u: Fixed %lu.%luV %lu.%02luA",
                 (unsigned)idx,
                 (unsigned long)(mv / 1000U), (unsigned long)((mv % 1000U) / 100U),
                 (unsigned long)(ma / 1000U), (unsigned long)((ma % 1000U) / 10U));
    } else if (type == 3U) {
        uint32_t sub = (pdo >> 28U) & 0x3U;
        if (sub == 0U) {
            /* PPS */
            uint32_t min_mv = ((pdo >> 8U) & 0xFFU) * 100U;
            uint32_t max_mv = ((pdo >> 17U) & 0xFFU) * 100U;
            uint32_t max_ma = ((pdo >> 0U) & 0x7FU) * 50U;
            snprintf(buf, bufsz, "PDO%u: PPS %lu.%lu-%lu.%luV %lu.%02luA",
                     (unsigned)idx,
                     (unsigned long)(min_mv / 1000U), (unsigned long)((min_mv % 1000U) / 100U),
                     (unsigned long)(max_mv / 1000U), (unsigned long)((max_mv % 1000U) / 100U),
                     (unsigned long)(max_ma / 1000U), (unsigned long)((max_ma % 1000U) / 10U));
        } else if (sub == 1U) {
            /* AVS/EPR */
            uint32_t min_mv = ((pdo >> 8U) & 0xFFU) * 100U;
            uint32_t max_mv = ((pdo >> 17U) & 0x1FFU) * 100U;
            uint32_t pdp_w  = (pdo & 0xFFU);
            snprintf(buf, bufsz, "PDO%u: AVS %lu.%lu-%lu.%luV %luW",
                     (unsigned)idx,
                     (unsigned long)(min_mv / 1000U), (unsigned long)((min_mv % 1000U) / 100U),
                     (unsigned long)(max_mv / 1000U), (unsigned long)((max_mv % 1000U) / 100U),
                     (unsigned long)pdp_w);
        } else {
            snprintf(buf, bufsz, "PDO%u: APDO sub%lu", (unsigned)idx, (unsigned long)sub);
        }
    } else {
        snprintf(buf, bufsz, "PDO%u: type%lu", (unsigned)idx, (unsigned long)type);
    }
}

/* ------------------------------------------------------------------ */
/*  Tool: Charger Info                                                 */
/* ------------------------------------------------------------------ */
static void Tool_DrawChargerInfo(void)
{
    LCD_Fill(0, STATUSBAR_H, SCREEN_W - 1, NAVBAR_Y - 1, COL_BG);

    LCD_PutStr(DRAW_X, TOOL_TITLE_Y, "[ Charger info ]", FONT_SM, COL_YELLOW, COL_BG);

    /* Build scrollable line list (header is pinned above, not scrolled) */
    char lines[20][40];
    uint8_t nlines = 0;

    snprintf(lines[nlines++], 40, "EPR capable: %s", axxpd_is_src_epr_capable() ? "Yes" : "No");
    snprintf(lines[nlines++], 40, "EPR active:  %s", axxpd_is_epr_active()      ? "Yes" : "No");

    /* SPR PDOs */
    uint32_t pdos[7];
    uint8_t cnt = axxpd_get_src_pdos(pdos, 7);
    snprintf(lines[nlines++], 40, "SPR PDOs: %u", (unsigned)cnt);
    for (uint8_t i = 0; i < cnt && nlines < 18U; i++) {
        if (pdos[i] != 0U) {
            DecodePDO(pdos[i], i + 1U, lines[nlines], 40);
            nlines++;
        }
    }

    /* EPR PDOs */
    uint32_t epdos[7];
    uint8_t ecnt = axxpd_get_epr_src_pdos(epdos, 7);
    if (ecnt > 0U) {
        snprintf(lines[nlines++], 40, "EPR PDOs: %u", (unsigned)ecnt);
        for (uint8_t i = 0; i < ecnt && nlines < 18U; i++) {
            if (epdos[i] != 0U) {
                DecodePDO(epdos[i], i + 1U, lines[nlines], 40);
                nlines++;
            }
        }
    }

    /* Clamp scroll — list area starts below the pinned header */
    uint8_t row_h = TOOL_ROW_H;
    uint8_t visible = TOOL_ROWS;
    /* [FIX 2026-11-15] M10: clamp to 0 when everything fits — INC used to
     * scroll a short (<= visible) list off the top of the screen. */
    int8_t max_scroll = (nlines > visible) ? (int8_t)(nlines - visible) : 0;
    if (tool_scroll < 0) tool_scroll = 0;
    if (tool_scroll > max_scroll) tool_scroll = max_scroll;

    /* Draw visible lines */
    for (uint8_t r = 0; r < visible; r++) {
        int8_t li = (int8_t)(tool_scroll + (int8_t)r);
        if (li >= 0 && li < (int8_t)nlines) {
            uint16_t y = (uint16_t)(TOOL_ROW_Y + r * row_h);
            LCD_PutStr(DRAW_X, y, lines[li], FONT_SM, COL_WHITE, COL_BG);
        }
    }
    ui_draw_scrollbar(nlines, visible, (uint8_t)tool_scroll,
                      TOOL_ROW_Y, visible * row_h);
}

static void Tool_DrawSelftest(void)
{
    #define ST_BG       COL_BG
    #define ST_COL_PASS RGB(90, 220, 90)    /* bright green — same as output ON */
    #define ST_COL_FAIL RGB(255, 60, 60)    /* red */
    #define ST_COL_PEND RGB(160, 160, 160)  /* grey for pending/in-progress */

    static uint8_t st_cleared;

    /* Clear once on first draw */
    if (!st_cleared) {
        LCD_Fill(0, STATUSBAR_H, SCREEN_W - 1, NAVBAR_Y - 1, ST_BG);
        st_cleared = 1;
    }

    /* Header line — shows live progress or final summary */
    char hdr[40];
    if (st_done && st_abort_msg != NULL) {
        LCD_PutStr(DRAW_X, TOOL_TITLE_Y, (char *)st_abort_msg, FONT_SM, ST_COL_FAIL, ST_BG);
    } else if (st_done) {
        uint8_t pass_cnt = 0, fail_cnt = 0;
        for (uint8_t i = 0; i < st_count; i++) {
            if (st_results[i].pass == 1) pass_cnt++;
            else if (st_results[i].pass == 2) fail_cnt++;
        }
        snprintf(hdr, sizeof(hdr), "Result: %u/%u PASS  %u FAIL",
                 (unsigned)pass_cnt, (unsigned)st_count, (unsigned)fail_cnt);
        LCD_PutStr(DRAW_X, TOOL_TITLE_Y, hdr, FONT_SM,
                   fail_cnt == 0 ? ST_COL_PASS : ST_COL_FAIL, ST_BG);
    } else if (st_count == 0) {
        LCD_PutStr(DRAW_X, TOOL_TITLE_Y, "Building test plan...     ", FONT_SM,
                   COL_YELLOW, ST_BG);
        return;
    } else {
        snprintf(hdr, sizeof(hdr), "[ Self-test %u / %u ]     ",
                 (unsigned)(st_step + 1U), (unsigned)st_count);
        LCD_PutStr(DRAW_X, TOOL_TITLE_Y, hdr, FONT_SM, COL_YELLOW, ST_BG);
    }

    /* Scrollable result list — shows completed results live and current step */
    uint8_t row_h = TOOL_ROW_H;
    uint8_t visible = TOOL_ROWS;

    /* Total lines: completed results + the step in progress */
    uint8_t nlines = st_step;  /* completed results */
    if (!st_done && st_step < st_count) nlines++;  /* current in-progress step */

    int8_t max_scroll = (nlines > visible) ? (int8_t)(nlines - visible) : 0;

    /* Auto-scroll to keep latest result visible during test */
    if (!st_done) {
        tool_scroll = max_scroll;
    }
    if (tool_scroll < 0) tool_scroll = 0;
    if (tool_scroll > max_scroll) tool_scroll = max_scroll;

    for (uint8_t r = 0; r < visible; r++) {
        uint8_t li = (uint8_t)((uint8_t)tool_scroll + r);
        uint16_t y = (uint16_t)(TOOL_ROW_Y + r * row_h);

        /* Clear row first to prevent leftover pixels from previous content */
        LCD_Fill(0, y, SBAR_X - 1, y + row_h - 1U, ST_BG);

        if (li < st_step) {
            /* Completed result */
            char line[40];
            uint16_t mv = st_results[li].meas_mv;
            snprintf(line, sizeof(line), "%-12s %u.%uV %s",
                     st_results[li].label,
                     (unsigned)(mv / 1000U), (unsigned)((mv % 1000U) / 100U),
                     st_results[li].pass == 1 ? "OK" :
                     st_results[li].pass == 2 ? "FAIL" : "..");
            uint16_t col = st_results[li].pass == 1 ? ST_COL_PASS : ST_COL_FAIL;
            LCD_PutStr(DRAW_X, y, line, FONT_SM, col, ST_BG);
        } else if (!st_done && li == st_step && st_step < st_count) {
            /* Current in-progress step */
            char line[40];
            snprintf(line, sizeof(line), "%-12s ...", st_results[st_step].label);
            LCD_PutStr(DRAW_X, y, line, FONT_SM, ST_COL_PEND, ST_BG);
        }
    }

    if (nlines > visible) {
        ui_draw_scrollbar(nlines, visible, (uint8_t)tool_scroll,
                          TOOL_ROW_Y, visible * row_h);
    }

    if (st_done) {
        st_cleared = 0;  /* reset for next selftest run */
    }
}

/* ------------------------------------------------------------------ */
/*  Settings menu                                                      */
/*  A yellow "[ Settings ]" / "[ group ]" title, then 4 rows: the      */
/*  groups, or the items of the open group, and a last "Back" row.     */
/*  On the SET screen itself (not entered) no row is highlighted.      */
/*  A setting is changed on a working copy, black on yellow: hold      */
/*  saves it, a tap leaves it as it was.                               */
/* ------------------------------------------------------------------ */
#define MENU_TITLE_Y  (CONTENT_Y - 2)     /* leaves 4 px between title and first row */
#define MENU_ROW_Y    (CONTENT_Y + 20)

/* On/off items (and the temperature unit) as opposed to actions. */
static uint8_t mi_is_bool(uint16_t mi)
{
    const MI_Entry *e = Menu_FindMI(mi);
    return (uint8_t)(e != NULL && e->fi != MI_NO_FLASH);
}

/* Stored value of a changeable item, and the text for a value of it. */
static int32_t mi_get(uint16_t mi)
{
    return mi_is_bool(mi) ? (int32_t)(Settings_GetBool(Menu_FindMI(mi)->fi) != 0U)
                          : (int32_t)Settings_GetNumericValue(mi);
}

static const char *mi_str(uint16_t mi, int32_t v)
{
    if (!mi_is_bool(mi)) return Menu_FormatNumeric(mi, v);
    if (mi == MI_TEMP_UNIT) return v ? "F" : "C";
    return v ? "YES" : "NO";
}

static void UI_DrawSettings(float ntc_temp, uint8_t output_on)
{
    const uint8_t row_h = 20;
    static uint8_t grp_scroll = 0, s_set_prev_scroll = 0xFF, s_grp_prev_scroll = 0xFF;
    static int32_t s_set_prev_val = 0;

    UI_DrawStatusBar(output_on, ntc_temp);

    const MenuGroup *grp = &g_menu_groups[settings_group];
    uint8_t back    = settings_level ? grp->count : g_menu_group_count;   /* "Back" row */
    uint8_t total   = (uint8_t)(back + 1U);
    uint8_t visible = 4U;
    uint8_t *scroll = settings_level ? &s_set_scroll : &grp_scroll;
    uint8_t cursor  = settings_level ? settings_item : settings_group;
    static uint8_t prev = 0xFF;                   /* highlighted row on screen */
    if (visible > total) visible = total;
    if (cursor < *scroll) *scroll = cursor;
    if (cursor >= *scroll + visible) *scroll = (uint8_t)(cursor - visible + 1U);
    if (!s_in_settings) cursor = 0xFEU;           /* only looking: no highlight */

    /* Full content clear when the level or a scroll position changed (or the
     * caches were invalidated) — otherwise only the changed rows repaint. */
    uint8_t full = (settings_level != s_set_prev_level || s_set_prev_group == 0xFF ||
                    s_set_scroll != s_set_prev_scroll || grp_scroll != s_grp_prev_scroll);
    if (full) {
        char buf[28];
        LCD_Fill(0, STATUSBAR_H, SCREEN_W - 1, NAVBAR_Y - 1, COL_BG);
        snprintf(buf, sizeof(buf), "[ %s ]", settings_level ? grp->title : "Settings");
        LCD_PutStr(DRAW_X, MENU_TITLE_Y, buf, FONT_SM, COL_YELLOW, COL_BG);
    }

    for (uint8_t r = 0; r < visible; r++) {
        uint8_t idx = (uint8_t)(*scroll + r);
        uint8_t sel = (idx == cursor);
        uint8_t adj = (uint8_t)(sel && settings_adjusting_flag);
        /* this row changed its look: edit started/ended, or a value was toggled */
        uint8_t chg = (uint8_t)(sel && (settings_adjusting_flag != s_set_prev_adj || s_set_dirty));
        uint8_t val_only = (uint8_t)(!full && !chg && adj && sel == (idx == prev) &&
                                     s_edit_val != s_set_prev_val);
        if (!full && !chg && !val_only && sel == (idx == prev)) continue;

        uint16_t y  = (uint16_t)(MENU_ROW_Y + r * row_h);
        uint16_t bg = (sel && !adj) ? COL_SEL_BG : COL_BG;
        LCD_Fill(val_only ? 210 : 0, y, 313, y + row_h - 1, bg);
        if (!settings_level || idx == back) {
            LCD_PutStr(DRAW_X, y + TEXT_VPAD, (idx == back) ? "Back" : (char *)g_menu_groups[idx].title, FONT_SM, COL_WHITE, bg);
            continue;
        }
        uint16_t mi = grp->items[idx];
        if (!val_only) {
            const MI_Entry *entry = Menu_FindMI(mi);
            LCD_PutStr(DRAW_X, y + TEXT_VPAD, (char *)(entry ? entry->name : "?"), FONT_SM, COL_WHITE, bg);
        }
        if (adj) {
            const char *val = mi_str(mi, s_edit_val);
            LCD_Fill(214, y, (uint16_t)(220U + text_w(FONT_SM, val) + 5U), y + row_h - 1, COL_YELLOW);
            LCD_PutStr(220, y + TEXT_VPAD, (char *)val, FONT_SM, COL_BLACK, COL_YELLOW);
            for (uint16_t c = 0; c < 6U; c++)          /* pointer: this row is being edited */
                LCD_Fill(DRAW_X - 10 + c, y + 4 + c, DRAW_X - 10 + c, y + 14 - c, COL_WHITE);
        } else {
            LCD_PutStr(220, y + TEXT_VPAD, (char *)Menu_GetValueStr(mi), FONT_SM,
                       sel ? COL_WHITE : COL_YELLOW, bg);
        }
    }
    ui_draw_scrollbar(total, visible, *scroll, MENU_ROW_Y, visible * row_h);

    s_set_prev_group  = settings_group;
    prev              = cursor;
    s_set_prev_level  = settings_level;
    s_set_prev_scroll = s_set_scroll;
    s_grp_prev_scroll = grp_scroll;
    s_set_prev_adj    = settings_adjusting_flag;
    s_set_prev_val    = s_edit_val;
    s_set_dirty       = 0;
}

/* Confirm dialog for the destructive actions and the self-test:
 * hold = YES, tap = NO. */
static void UI_DrawDialog(void)
{
    static const char * const ask[] = { "", "Load defaults?", "Save and reboot?",
                                        "Clear presets?", "Reset counters?",
                                        "Run self-test?" };
    static const char * const what[] = { "", "All settings back to factory values.",
                                         "The output turns off first.",
                                         "All five presets are erased.",
                                         "Charge, energy, time and peaks.",
                                         "Output turns ON, up to max V." };
    LCD_PutStr(DRAW_X, MENU_TITLE_Y, (s_dlg == DLG_STATS) ? "[ Energy ]" :
               (s_dlg == DLG_SELFTEST) ? "[ Tools ]" : "[ System ]",
               FONT_SM, COL_YELLOW, COL_BG);
    LCD_PutStr(DRAW_X, CONTENT_Y + 30, (char *)ask[s_dlg], FONT_MD, COL_WHITE, COL_BG);
    LCD_PutStr(DRAW_X, CONTENT_Y + 62, (char *)what[s_dlg],
               FONT_SM, (s_dlg == DLG_SELFTEST) ? COL_RED : COL_GREY, COL_BG);
}

/* ------------------------------------------------------------------ */
/*  Bottom bar — y=142..171                                            */
/*                                                                     */
/*  Browsing: [DSH] PDO  GRP  PRE  NRG  SET                            */
/*  Changing: yellow, what a tap does | hold: APPLY |                  */
/*  Menus:    grey, what a tap does   | -/+: move   |                  */
/*  The right cell sits above the SELECT key.                          */
/*  Message:  the whole bar, black with a coloured stripe + text.      */
/*                                                                     */
/*  While SELECT is held the cell fills left to right (starts 120 ms   */
/*  after the key goes down, full at the 600 ms long-press), with a    */
/*  straight edge that runs through the text.                          */
/*  Everything is cached: nothing is repainted unless it changed.      */
/* ------------------------------------------------------------------ */
#define NAVBAR_BG  RGB(122,122,122)
#define BAR_TY     (NAVBAR_Y + 8)        /* text y: caps centred in the 30 px bar */
#define HOLD_X     176                   /* left edge of the hold cell */
#define HOLD_W     (SCREEN_W - HOLD_X)   /* 144 px */
#define HOLD_TX    (HOLD_X + 6)          /* "hold:" text x */
#define HOLD_AX     (HOLD_TX + 44)        /* action text x: after "hold: " (44 px in FONT_SM) */
#define NAV_TY     (NAVBAR_Y + 3)        /* tab text y */

enum { BAR_NAV = 0, BAR_EDIT, BAR_MODAL, BAR_MSG };

/* One tab: "[GRP]" for the current screen, " GRP " otherwise. */
static void nav_tab(uint8_t i, uint8_t cur)
{
    static const char * const names[UI_SCREEN_COUNT] = { "DSH", "PDO", "GRP", "PRE", "NRG", "SET" };
    char b[8];
    uint16_t x = (uint16_t)(DRAW_X + i * 50U);
    snprintf(b, sizeof(b), cur ? "[%s]" : " %s ", names[i]);
    LCD_Fill(x, NAV_TY, x + 49, NAV_TY + 17, NAVBAR_BG);
    LCD_PutStr(x, NAV_TY, b, FONT_SM, COL_WHITE, NAVBAR_BG);
}

/* Fill [xa..xb] of the hold cell's text band, clipped to [l..r]. */
static void bar_band(uint16_t xa, uint16_t xb, uint16_t l, uint16_t r)
{
    if (xa > l) l = xa;
    if (xb < r) r = xb;
    if (l <= r) LCD_Fill(l, BAR_TY, r, BAR_TY + 17, COL_SEL_BG);
}

/* Draw one FONT_SM glyph of the hold cell in white with the fill edge running
 * through it: background COL_SEL_BG left of column `edge`, SBAR_TRACK from it
 * on. Painted as horizontal runs, each pixel exactly once (no flicker). */
static void bar_glyph(uint16_t x, char ch, uint16_t edge)
{
    uint8_t w;
    const uint8_t *g = font_glyph(FONT_SM, ch, &w);
    if (g == NULL) return;
    const uint8_t bn = (uint8_t)((FONT_SM[1] + 7U) / 8U);
    for (uint8_t j = 0; j < FONT_SM[2]; j++, g += bn) {
        uint8_t c0 = 0;
        uint16_t col0 = 0;
        for (uint8_t c = 0; c <= w; c++) {
            uint16_t col = COL_WHITE;
            if (c < w && !((g[c >> 3] >> (c & 7U)) & 1U))
                col = ((uint16_t)(x + c) < edge) ? COL_SEL_BG : SBAR_TRACK;
            if (c == 0U) col0 = col;
            if (c == w || col != col0) {            /* run [c0, c) ends */
                LCD_Fill(x + c0, BAR_TY + j, (uint16_t)(x + c - 1U), BAR_TY + j, col0);
                c0 = c;
                col0 = col;
            }
        }
    }
}

/* Draw the hold cell with no fill. hold "" = empty cell; raw = plain note
 * without the "hold:" prefix (e.g. "in use"). */
static void bar_hold_draw(const char *hold, uint8_t raw)
{
    LCD_Fill(HOLD_X, NAVBAR_Y, SCREEN_W - 1, SCREEN_H - 1, SBAR_TRACK);
    if (hold[0] == '\0') return;
    if (raw) {
        LCD_PutStr(HOLD_TX, BAR_TY, (char *)hold, FONT_SM, COL_WHITE, SBAR_TRACK);
    } else {
        LCD_PutStr(HOLD_TX, BAR_TY, "hold: ", FONT_SM, COL_WHITE, SBAR_TRACK);
        LCD_PutStr(HOLD_AX, BAR_TY, (char *)hold, FONT_SM, COL_YELLOW, SBAR_TRACK);
    }
}

/* Grow the hold fill from p0 to p1 px (0..HOLD_W). Only the new slice is
 * painted, and the edge is straight over the whole cell height: every glyph
 * the slice touches is redrawn with the edge clipped through it. */
static void bar_hold_fill(const char *hold, uint16_t p0, uint16_t p1)
{
    uint16_t xa = (uint16_t)(HOLD_X + p0), xb = (uint16_t)(HOLD_X + p1 - 1U);
    char t[20];
    snprintf(t, sizeof(t), "hold: %s", hold);
    if (p0 == 0U) {          /* fill starts: the action text turns white */
        LCD_PutStr(HOLD_AX, BAR_TY, (char *)hold, FONT_SM, COL_WHITE, SBAR_TRACK);
    }
    LCD_Fill(xa, NAVBAR_Y, xb, BAR_TY - 1, COL_SEL_BG);
    LCD_Fill(xa, BAR_TY + 18, xb, SCREEN_H - 1, COL_SEL_BG);
    uint16_t x = HOLD_TX;
    bar_band(xa, xb, HOLD_X, (uint16_t)(x - 1U));
    for (const char *c = t; *c; c++) {
        uint16_t w = font_cw(FONT_SM, *c);
        if (w != 0U && x <= xb && (uint16_t)(x + w - 1U) >= xa)
            bar_glyph(x, *c, (uint16_t)(xb + 1U));
        x = (uint16_t)(x + w);
    }
    bar_band(xa, xb, x, SCREEN_W - 1);
}

static void UI_DrawBar(uint32_t now)
{
    static uint8_t  p_kind = 0xFF, p_seq = 0, p_scr = 0xFF, p_raw = 0;
    static char     p_left[24] = "", p_hold[12] = "";
    static uint16_t p_fill = 0;

    uint8_t kind = BAR_NAV, raw = 0;
    char left[24] = "", hold[12] = "";

    if (s_msg_life != 0U) {
        kind = BAR_MSG;
    } else if (UI_FaultActive()) {
        kind = BAR_MODAL; strcpy(left, "click: clear");
    } else if (ui_locked) {
        /* tabs only */
    } else if (s_dlg != DLG_NONE) {
        kind = BAR_MODAL; strcpy(left, "click: NO"); strcpy(hold, "YES");
    } else if (tool_active != TOOL_NONE) {
        kind = BAR_MODAL; strcpy(left, "click: BACK"); raw = 1; strcpy(hold, "-/+: scroll");
    } else if (s_in_settings && settings_adjusting_flag) {
        kind = BAR_EDIT; strcpy(left, "click: CANCEL"); strcpy(hold, "SAVE");
    } else if (s_in_settings) {
        const MenuGroup *g = &g_menu_groups[settings_group];
        kind = BAR_MODAL; raw = 1;
        if (settings_level ? (settings_item >= g->count) : (settings_group >= g_menu_group_count)) {
            strcpy(left, "click: BACK");
        } else if (!settings_level) {
            strcpy(left, "click: OPEN");
        } else {
            uint16_t mi = g->items[settings_item];      /* note: 0 is a valid id */
            strcpy(left, (Menu_IsNumeric(mi) || mi_is_bool(mi)) ? "click: CHANGE" : "click: OK");
        }
        strcpy(hold, "-/+: move");
    } else if (s_edit) {
        kind = BAR_EDIT;
        strcpy(left, "click: CANCEL");
        strcpy(hold, "APPLY");
        if (current_screen == UI_SCREEN_DASHBOARD) {
            if (!s_fld) strcpy(left, "click: SET A");
        } else if (current_screen != UI_SCREEN_GRAPH) {
            list_hold_label(hold, sizeof(hold), &raw);
        }
    }

    /* Hold fill: from the time SELECT has been down */
    uint16_t fill = 0;
    if (kind != BAR_MSG && hold[0] != '\0' && !raw) {
        if (s_sel_ok && s_sel_ctx == s_ctx && Buttons_SelDown()) {
            uint32_t held = now - s_sel_tick;
            if (held > 120U) fill = (uint16_t)((held - 120U) * HOLD_W / 480U);
        }
        if (fill > HOLD_W) fill = HOLD_W;
    }

    uint8_t full = (kind != p_kind) || strcmp(left, p_left) != 0 ||
                   (kind == BAR_MSG && s_msg_seq != p_seq);
    if (full) {
        if (kind == BAR_MSG) {
            LCD_Fill(0, NAVBAR_Y, SCREEN_W - 1, NAVBAR_Y, NAVBAR_BG);   /* 1 px rule */
            LCD_Fill(0, NAVBAR_Y + 1, 4, SCREEN_H - 1, s_msg_col);      /* stripe */
            LCD_Fill(5, NAVBAR_Y + 1, SCREEN_W - 1, SCREEN_H - 1, COL_BG);
            LCD_PutStr(DRAW_X, BAR_TY, s_msg, FONT_SM, s_msg_col, COL_BG);
        } else {
            uint16_t bg = (kind == BAR_EDIT) ? COL_YELLOW : NAVBAR_BG;
            LCD_Fill(0, NAVBAR_Y, (kind == BAR_NAV) ? (SCREEN_W - 1) : (HOLD_X - 1), SCREEN_H - 1, bg);
            LCD_PutStr(DRAW_X, BAR_TY, left, FONT_SM, (kind == BAR_EDIT) ? COL_BLACK : COL_WHITE, bg);
        }
    }
    if (kind == BAR_NAV) {          /* only the tabs that changed */
        for (uint8_t i = 0; i < UI_SCREEN_COUNT; i++) {
            uint8_t cur = (uint8_t)(i == (uint8_t)current_screen);
            if (full || cur != (uint8_t)(i == p_scr)) nav_tab(i, cur);
        }
    }
    if (kind == BAR_EDIT || kind == BAR_MODAL) {
        if (full || raw != p_raw || fill < p_fill || strcmp(hold, p_hold) != 0) {
            bar_hold_draw(hold, raw);
            p_fill = 0;
        }
        if (fill > p_fill) {
            bar_hold_fill(hold, p_fill, fill);
            p_fill = fill;
        }
    }
    p_kind = kind; strcpy(p_left, left); p_seq = s_msg_seq; p_raw = raw;
    p_scr = (uint8_t)current_screen;
    strcpy(p_hold, hold);
}

/* ================================================================== */
/*  State changes shared by the draw and the key paths                 */
/* ================================================================== */

static void ui_goto(UIScreen_t s)
{
    current_screen = s;
    s_in_settings  = 0;
    settings_level = settings_group = settings_item = 0;
    s_edit         = 0;
}

/* Stop changing without applying anything. why != NULL: say so. */
static void edit_leave(const char *why)
{
    s_edit = 0;
    settings_adjusting_flag = 0;
    s_ctx++;
    if (why != NULL) ui_msg(why, COL_YELLOW, 1500U);
}

/* Is there a chosen value that leaving would throw away? */
static uint8_t edit_dirty(void)
{
    if (settings_adjusting_flag)
        return (uint8_t)(s_edit_val != mi_get(g_menu_groups[settings_group].items[settings_item]));
    if (!s_edit) return 0;
    if (current_screen == UI_SCREEN_DASHBOARD) return dsh_changed();
    if (current_screen == UI_SCREEN_GRAPH) return (uint8_t)(s_edit_val != mi_get(MI_GRAPH_WINDOW));
    return 0;                       /* lists: only a cursor moved */
}

/* The front panel just made a power request. */
static void req_mark(void)
{
    s_my_seq = axxpd_trigger_seq();
    s_mine = 1;
}

/* Give up on the UI's own request: point the sticky DPM trigger back at the
 * contract that is there, so it cannot land later on its own (on a
 * Source_Capabilities re-send or the PPS refresh), and keep ON refused until
 * the exchange has settled. Not when somebody else has requested since — the
 * trigger is theirs then. */
static void ui_repin(void)
{
    if (axxpd_trigger_seq() == s_my_seq) {
        axxpd_repin_trigger();
        s_my_seq = axxpd_trigger_seq();
    }
    s_block = 1;
    s_block_tick = HAL_GetTick();
}

/* "Setting 12.0V..." / "Negotiating..." must not outlive the change they report. */
static void setting_msg_end(void)
{
    if (strncmp(s_msg, "Setting ", 8) == 0 || strncmp(s_msg, "Negot", 5) == 0) s_msg_life = 0;
}

/* Drop everything half-done: a change being made, an unsent step, negotiation
 * watch, confirm dialog, chord-undo snapshot. A SELECT that is down stops
 * counting. A request that is still in flight is taken back (re-pin) and
 * blocks ON until it has settled. */
static void ui_abort_all(void)
{
    if (s_neg || s_live_infl) ui_repin();
    setting_msg_end();
    s_edit = 0;
    s_live = s_live_dirty = s_live_infl = 0;
    s_neg  = 0;
    s_dlg  = DLG_NONE;
    settings_adjusting_flag = 0;
    s_undo_ok = 0;
    s_ctx++;
}

/* Leave a tool screen. A self-test that is still running energizes the output
 * (up to the charger's maximum): turn it off and go back to 5 V, the same
 * cleanup as its normal completion. Output_Disable() also re-engages the bleed. */
static void tool_close(void)
{
    if (tool_active == TOOL_SELFTEST && st_running) {
        Output_Disable();
        axxpd_request_voltage(5000, 0);
    }
    tool_active = TOOL_NONE;    /* the view change repaints what was underneath */
    tool_scroll = 0;
    st_running  = 0;
}

/* DSH hold: apply the chosen voltage and current. Inside the programmable
 * range in use (or when only the current changes) the output stays as it is
 * and live_service takes the voltage there; anything else is a jump, for
 * which ui_request turns the output off first. */
static void ui_request(uint32_t mv, uint32_t ma, uint8_t pos, const VRange_t *r, uint8_t by_pos);
static void dsh_apply(uint32_t now)
{
    uint32_t mv = e_mv, lim = (e_ma() >= max_at(e_mv)) ? 0U : e_lim;
    uint8_t changed = dsh_changed();
    uint8_t on = (uint8_t)(g_output_enabled || Ocp_RetryPending());

    edit_leave(NULL);
    s_guard_tick = now;
    if (!changed) return;
    if (mv != cur_mv() && !(on && same_span(mv))) {
        ui_request(mv, lim, fix_pos(mv), rng_for(mv), 0);
        return;
    }
    if (!s_live) s_live_infl = 0;
    s_my_seq = axxpd_trigger_seq();     /* a request by anyone else from now on ends it */
    s_live_lim0 = axxpd_get_cc_limit();
    s_live_landed = 0;
    s_live = s_live_dirty = s_live_ann = 1;
    s_live_mv = mv;
    s_live_lim = lim;
    s_live_touch = now;
    char v[FMT_SZ];
    snprintf(s_msg, sizeof(s_msg), "Setting %s...", fmt_mv(v, mv));
    ui_msg(NULL, COL_YELLOW, 60000U);
}

/* Runs at the top of UI_Update and UI_HandleButton: refresh the caps
 * snapshot and react to things that happen behind the UI's back. */
static void ui_sync(void)
{
    static uint8_t  s_fault_prev = 0, s_had_contract = 0;
    static uint32_t s_caps_hash = 0;

    /* A fault takes the screen: nothing half-done survives it, and a SELECT
     * hold in progress must not fire (or acknowledge the fault on release). */
    uint8_t fa = UI_FaultActive();
    if (fa && !s_fault_prev) ui_abort_all();
    s_fault_prev = fa;

    /* Contract lost or new source capabilities: a voltage or PDO being chosen
     * comes from the old list, so it is discarded; unsent steps are dropped. */
    caps_scan();
    uint32_t hash = c_n;
    for (uint8_t i = 0; i < c_n; i++) hash = hash * 31U + c_pdo[i];
    if (hash != s_caps_hash || (c_active == 0U && s_had_contract)) {
        setting_msg_end();
        if (s_edit && (current_screen == UI_SCREEN_DASHBOARD || current_screen == UI_SCREEN_PDOS)) {
            edit_leave("Cancelled - charger reset");
            s_msg_life = 3000U;
        }
        s_live = s_live_dirty = s_live_infl = 0;
    }
    s_caps_hash = hash;
    s_had_contract = (uint8_t)(c_active != 0U);
    list_build();
}

/* Protection-suppression window for a small step inside the APDO in use: just the source's own transition (PPS steps settle in < 25 ms, AVS is
 * slower). These short windows are not chained/capped (see
 * axxpd_transition_suppress), so a long ramp behaves the same throughout. */
#define LIVE_SUPPRESS_PPS_MS  80U
#define LIVE_SUPPRESS_AVS_MS  100U

/* Send the target. Voltage: as the APDO that covers it (never a
 * Fixed PDO). With the output on, one request moves the voltage by at most
 * 0.5 V: a target further away is approached in several requests, with the
 * protection active all the way. The current limit is
 * re-applied afterwards (every power request clears it). On a Fixed contract
 * with the voltage unchanged only the limit is set — no PD request. */
static void live_send(uint32_t now)
{
    uint32_t nv = neg_mv(), tgt = s_live_mv, ma = s_live_lim, mx;
    uint32_t act = c_pdo[c_active - 1U];
    uint8_t  act_kind = pdo_kind(act);

    if (g_output_enabled || Ocp_RetryPending()) {
        /* whole 100 mV: an AVS request has no finer resolution */
        if (tgt > nv + 500U)      { tgt = (nv + 500U) / 100U * 100U; s_live_dirty = 1; }
        else if (tgt + 500U < nv) { tgt = (nv - 500U + 99U) / 100U * 100U; s_live_dirty = 1; }
    }
    const VRange_t *r = rng_for(tgt);
    if (r == NULL && tgt != nv) {       /* no range leads there any more */
        s_live = s_live_dirty = 0;
        setting_msg_end();
        return;
    }

    if (r != NULL && (act_kind != 0U || tgt != nv)) {
        mx = pdo_max_ma(r->pdo, tgt);
        if (ma >= mx) ma = 0;           /* at or above the maximum: no limit */
        if (tgt != nv || (ma ? ma : mx) != neg_ma() || (uint8_t)(r->avs + 1U) != act_kind) {
            uint32_t d = (tgt > nv) ? (tgt - nv) : (nv - tgt);
            uint32_t sup = 1000U;
            if (r->pos == c_active && d <= 500U)
                sup = r->avs ? LIVE_SUPPRESS_AVS_MS : LIVE_SUPPRESS_PPS_MS;
            Boot_PdoRequestCancel();     /* a user step beats the boot-PDO retry */
            axxpd_request_apdo(r->avs, 0, tgt, ma, sup);
            req_mark();
            s_live_infl = 1;
            s_live_sent = now;
        }
    } else {
        mx = pdo_max_ma(act, nv);
        if (ma >= mx) ma = 0;
    }
    /* Only for this step: on the way, a step whose maximum is lower must not
     * erase the limit chosen for the target. */
    axxpd_set_cc_limit(ma);
    s_live_touch = now;
}

/* Sender, every frame: the next request goes out once the previous one shows
 * in the contract and >= 250 ms after it. Then "Applied"; 1.5 s later the SET
 * row goes back to showing the contract and the values are queued for the
 * "restore last V/I" save (deferred, no flash write here).
 *
 * A request the contract still does not show after 1.5 s was rejected (or the
 * source is stuck): the change is given up — SET snaps back to the contract,
 * the trigger is re-pinned so the refused voltage cannot land later, and the
 * bar says so. */
static void live_service(uint32_t now)
{
    if (!s_live) return;
    if (c_active == 0U) { s_live = s_live_dirty = s_live_infl = 0; return; }
    if (axxpd_trigger_seq() != s_my_seq) {
        /* Somebody else (CLI, sequencer) has requested since: theirs wins. */
        s_live = s_live_dirty = s_live_infl = 0;
        setting_msg_end();
        return;
    }
    if (s_live_infl) {
        if (axxpd_request_done()) {
            s_live_infl = 0;
            s_live_landed = 1;
        } else if ((now - s_live_sent) >= 1500U) {
            char v[FMT_SZ];
            uint32_t lim = s_live_landed ? axxpd_get_cc_limit() : s_live_lim0;
            ui_repin();
            axxpd_set_cc_limit(lim);
            s_live = s_live_dirty = s_live_infl = 0;
            snprintf(s_msg, sizeof(s_msg), "Rejected - now %s", fmt_mv(v, neg_mv()));
            ui_msg(NULL, COL_RED, 3000U);
            Buzzer_Warn();
            return;
        }
    }
    if (s_live_dirty) {
        if (!s_live_infl && (now - s_live_sent) >= 250U) {
            s_live_dirty = 0;
            live_send(now);
        }
    } else if (!s_live_infl && s_live_ann) {
        char v[FMT_SZ], a[FMT_SZ];
        s_live_ann = 0;
        s_live_touch = now;
        snprintf(s_msg, sizeof(s_msg), "Applied %s %s", fmt_mv(v, neg_mv()), fmt_ma(a, cur_ma()));
        ui_msg(NULL, COL_GREEN, 2000U);
    } else if (!s_live_infl && (now - s_live_touch) >= 1500U) {
        s_live = 0;
        save_last();
    }
}

/* A consequential request (DSH apply, PDO / PRE use): with the output on and
 * the voltage about to change, the output is turned OFF first. Then request,
 * go to DSH and watch the negotiation (see UI_Update).
 *   r != NULL : as that programmable range's kind; by_pos pins the exact APDO
 *   else      : the Fixed PDO at position pos
 * ma = current limit to keep (0 = none; one at or above the PDO's maximum
 * is dropped). */
static void ui_request(uint32_t mv, uint32_t ma, uint8_t pos, const VRange_t *r, uint8_t by_pos)
{
    uint32_t mx;

    ui_abort_all();
    if (r == NULL && pos == 0U) {       /* nothing on this charger has it */
        ui_msg("Not available on this charger", COL_YELLOW, 2500U);
        return;
    }
    s_neg_off = 0;
    if ((g_output_enabled || Ocp_RetryPending()) && mv != neg_mv()) {
        Output_Disable();
        Buzzer_Disable();
        s_neg_off = 1;
    }
    Boot_PdoRequestCancel();
    if (r != NULL) {
        mx = pdo_max_ma(r->pdo, mv);
        if (ma >= mx) ma = 0;
        axxpd_request_apdo(r->avs, by_pos ? r->pos : 0U, mv, ma, 1000U);
        req_mark();
    } else {
        mx = pdo_max_ma(c_pdo[pos - 1U], mv);
        if (ma >= mx) ma = 0;
        axxpd_request_pdo_position(pos);
        req_mark();
    }
    axxpd_set_cc_limit(ma);

    s_neg = 1;
    s_neg_mv = mv;
    s_neg_tick = s_guard_tick = HAL_GetTick();
    ui_msg("Negotiating...", COL_YELLOW, 5000U);
    ui_goto(UI_SCREEN_DASHBOARD);
}

static void dlg_open(uint8_t which)
{
    s_dlg = which;
    s_dlg_tick = HAL_GetTick();
    s_ctx++;
}

static void dlg_close(uint8_t yes)
{
    uint8_t which = s_dlg;
    s_dlg = DLG_NONE;
    s_ctx++;
    if (!yes) return;
    switch (which) {
    case DLG_DEFAULTS:
        Settings_LoadDefaults();
        Settings_SaveDeferred();
        axxpd_ocp_rearm();                       /* arm the default limits now */
        OVP_SetThreshold(Settings_GetOvpMv());
        ui_msg("Defaults loaded", COL_GREEN, 2000U);
        break;
    case DLG_REBOOT:
        Output_Disable();
        Settings_SaveImmediate();  /* blocking — a deferred save would be lost on reset */
        NVIC_SystemReset();
        break;
    case DLG_PRESETS:
        Settings_PresetsClear();
        ui_msg("Presets cleared", COL_GREEN, 2000U);
        break;
    case DLG_STATS:
        if (g_ina.hi2c != NULL) {
            INA228_ResetEnergy(&g_ina);
            Energy_SessionReset();
        }
        Buzzer_Confirm();
        ui_msg("Counters reset", COL_GREEN, 2000U);
        break;
    case DLG_SELFTEST:
        ui_abort_all();                 /* a voltage change still under way ends here */
        tool_active  = TOOL_SELFTEST;   /* UI_ToolTick builds the plan and runs it */
        tool_scroll  = 0;
        st_running   = 1;
        st_done      = 0;
        st_abort_msg = NULL;
        st_step      = 0;
        st_count     = 0;
        break;
    default:
        break;
    }
}

/* ================================================================== */
/*  Public API                                                         */
/* ================================================================== */

void UI_Init(void)
{
    /* LCD already initialized in Phase 2 boot — don't reinit here,
     * it wipes the "Requesting X.XV..." transition message. */
    Graph_Init();
    Buttons_SetExtended(1);     /* SELECT-down + chord events, 400/125 ms repeat */
    s_my_seq = axxpd_trigger_seq();
    current_screen = UI_SCREEN_DASHBOARD;
}

/** Main UI draw loop — called from main loop at ~30Hz.
 *  Runs the UI timers (messages, idle timeout, negotiation watch, step
 *  sender), handles view changes and the fault overlay, and delegates to the
 *  per-screen draw function and the bottom bar. */
void UI_Update(INA228_Reading_t *reading, float ntc_temp, uint8_t output_on)
{
    uint32_t now = HAL_GetTick();
    static uint8_t prev_on = 0;

    ui_sync();

    /* One-time warning when saved settings were corrupt at boot and the
     * device fell back to defaults (OCP/OVP, presets, calibration lost). */
    {
        extern volatile uint8_t g_settings_reset_warning;
        if (g_settings_reset_warning) {
            g_settings_reset_warning = 0;
            ui_msg("Settings reset to defaults!", COL_YELLOW, 8000U);
            Buzzer_Warn();
        }
    }

    /* ---- timers ---- */
    if (s_msg_life != 0U && (now - s_msg_tick) >= s_msg_life) s_msg_life = 0;
    if (output_on && !prev_on && !s_neg) msg_dismiss();    /* "press ON" was followed */
    prev_on = output_on;

    /* A SELECT press whose release or hold event got lost (event queue full
     * in a stalled main loop) must not leave the hold fill armed. */
    if (s_sel_ok && (now - s_sel_tick) > 700U) s_sel_ok = 0;

    /* Changing: a timeout never applies. 10 s without a key leaves. */
    if (s_edit || settings_adjusting_flag) {
        if (Buttons_AnyDown()) s_edit_tick = now;
        else if ((now - s_edit_tick) >= 10000U) {
            s_guard_tick = now;
            edit_leave(edit_dirty() ? "Not changed" : NULL);
        }
    }

    /* Applied request: "Applied" (and the ON key) only once the contract
     * shows it, the source has sent PS_RDY (the contract itself changes at
     * Accept, before VBUS moves) and the charger-side VBUS has arrived. After
     * 3 s it counts as rejected; the sticky DPM trigger is then pointed back
     * at the contract we have, or a later Source_Capabilities would request
     * the refused voltage again on its own. */
    if (s_neg) {
        uint32_t nv = neg_mv(), vb = Vbus_InputMv();
        uint8_t ok = (uint8_t)((now - s_neg_tick) >= 150U && axxpd_pd_ready() &&
                               nv + 100U >= s_neg_mv && nv <= s_neg_mv + 100U &&
                               (vb == 0xFFFFFFFFU ||
                                (vb + s_neg_mv / 8U + 400U >= s_neg_mv &&
                                 vb <= s_neg_mv + s_neg_mv / 8U + 400U)));
        if (ok || (now - s_neg_tick) >= 3000U) {
            char v[FMT_SZ], w[FMT_SZ];
            /* The source took the request (contract + PS_RDY) but the
             * charger-side VBUS is still off target after 3 s: that is not a
             * reject — say what was applied and what VBUS reads. */
            uint8_t vbus_off = (uint8_t)(!ok && axxpd_pd_ready() &&
                                         nv + 100U >= s_neg_mv && nv <= s_neg_mv + 100U);
            s_neg = 0;
            if (vbus_off) {
                snprintf(s_msg, sizeof(s_msg), "Applied %s - VBUS %s", fmt_mv(v, nv), fmt_mv(w, vb));
                ui_msg(NULL, COL_YELLOW, 5000U);
                s_msg_hold = s_msg_tick + 2000U;
            } else if (ok && s_neg_off) {
                ui_msg("Output OFF: press ON when ready", COL_YELLOW, 4000U);
            } else {
                snprintf(s_msg, sizeof(s_msg), ok ? "Applied %s" : "Rejected - now %s", fmt_mv(v, nv));
                ui_msg(NULL, ok ? COL_GREEN : COL_RED, ok ? 2000U : 3000U);
            }
            if (ok || vbus_off) {
                save_last();            /* "restore last V/I" */
            } else {
                ui_repin();
                Buzzer_Warn();
            }
        }
    }

    live_service(now);

    /* Somebody else (CLI, sequencer) has made a power request since the
     * front panel's last one: the contract is theirs. */
    if (axxpd_trigger_seq() != s_my_seq) s_mine = 0;

    /* An abandoned request has settled: ON is allowed again. */
    if (s_block && (c_active == 0U ||
                    (axxpd_pd_ready() && (now - s_block_tick) >= 500U))) s_block = 0;

    /* A PPS contract below its APDO's maximum current with no limit armed,
     * requested by the front panel or by the boot "restore last V/I": arm
     * it, so the set current shown is always the one protection uses. A
     * contract the CLI set up is left as the CLI armed it. */
    if (s_mine && !s_live && !s_neg && c_active != 0U && axxpd_get_cc_limit() == 0U &&
        pdo_kind(c_pdo[c_active - 1U]) == 1U && axxpd_pd_ready()) {
        uint32_t ma = neg_ma();
        if (ma != 0U && ma < pdo_max_ma(c_pdo[c_active - 1U], 0)) axxpd_set_cc_limit(ma);
    }

    if (s_dlg != DLG_NONE && (now - s_dlg_tick) >= 10000U) dlg_close(0);

    /* View change: instant clear, no animation, and EVERY redraw cache is
     * reset so the first frame of the new view draws in full. Suppressed
     * while the fault overlay is up so the COL_BG clear can't erase the red
     * screen (the overlay is latched and would not be redrawn). */
    uint16_t view = (uint16_t)((uint16_t)current_screen | (s_in_settings ? 0x10U : 0U) |
                               ((uint16_t)s_dlg << 5) | ((uint16_t)tool_active << 8));
    if (view != s_prev_view && !UI_FaultActive()) {
        LCD_Fill(0, STATUSBAR_H, SCREEN_W - 1, NAVBAR_Y - 1, COL_BG);
        if (current_screen == UI_SCREEN_GRAPH) {
            Graph_InvalidateGrid();  /* graph needs its grid redrawn from scratch */
        }
        s_list_prev_cursor = 0xFF;
        s_set_prev_group = 0xFF; s_set_prev_adj = 0;
        s_home_inv  = 1;
        s_dlg_drawn = 0;
        tool_drawn  = 0;
        s_prev_view = view;
    }

    /* ---- Fault overlay state machine ----
     * The overlay is shown whenever UI_FaultActive() is true (an active
     * hardware fault whose instance the user hasn't dismissed). It is drawn
     * once and stays static until dismissed; pressing SEL records the current
     * g_fault_seq as acked, which hides it. Because visibility is driven by
     * the fault sequence rather than a g_hw_fault rising edge, a fault that
     * re-asserts within one frame (e.g. dismissed while still physically
     * present) re-displays instead of leaving the normal screen drawn over a
     * half-erased red overlay. */
    static uint8_t  fault_overlay_active = 0;
    static uint32_t fault_shown_seq = 0;   /* g_fault_seq currently on screen */

    if (UI_FaultActive()) {
        /* (Re)draw when the overlay isn't up, or a newer fault instance has
         * been logged since the one on screen (the cause/text may differ). */
        if (!fault_overlay_active || fault_shown_seq != g_fault_seq) {
            /* Repaint the status bar too — it shows the red "FAULT! HW
             * PROTECTION" banner, and the per-screen draw that would normally
             * call it is skipped while the overlay is up. */
            UI_DrawStatusBar(output_on, ntc_temp);
            uint16_t fault_bg = RGB(220, 50, 50);
            LCD_Fill(0, STATUSBAR_H, SCREEN_W - 1, NAVBAR_Y - 1, fault_bg);
            /* Must use FONT_SM/MD here — LG/XL only contain digit glyphs */
            {
                /* Decode g_fault_source to human-readable cause */
                /* Chip-level detail, indexed by fault code */
                static const char * const names[] = {
                    [FAULT_COMP_OVP]        = "COMP1",
                    [FAULT_LTC4368]         = "LTC4368",
                    [FAULT_INA228_OCP]      = "INA228",
                    [FAULT_INA310]          = "fast trip",
                    [FAULT_SW_OVP]          = "software",
                    [FAULT_VOUT_LOST]       = "output collapsed",
                    [FAULT_LM5166_PGOOD]    = "PGOOD (LM5166)",
                    [FAULT_TPD4S480]        = "USB-C port (TPD4S480)",
                    [FAULT_OPP]             = "power limit",
                    [FAULT_TIMER]           = "shutoff timer",
                    [FAULT_AH_LIMIT]        = "Ah limit",
                    [FAULT_WH_LIMIT]        = "Wh limit",
                    [FAULT_CHARGE_COMPLETE] = "charge complete",
                    [FAULT_THERMAL]         = "board temperature",
                };
                /* What happened, in plain words */
                uint8_t src = g_fault_source;
                const char *cause =
                    (src == FAULT_INA228_OCP || src == FAULT_LTC4368 || src == FAULT_INA310) ? "Over-current" :
                    (src == FAULT_COMP_OVP || src == FAULT_SW_OVP)                          ? "Over-voltage" :
                    (src == FAULT_OPP)                                                      ? "Over-power" :
                    (src == FAULT_THERMAL)                                                  ? "Too hot" :
                    (src == FAULT_VOUT_LOST)                                                ? "Output lost" :
                    (src >= FAULT_TIMER && src <= FAULT_CHARGE_COMPLETE)                    ? "Output stopped" :
                                                                                              "Hardware fault";
                const char *detail = (src < sizeof(names) / sizeof(names[0])) ? names[src] : NULL;
                #define FAULT_X  22
                LCD_PutStr(FAULT_X, 56, (char *)cause, FONT_MD, COL_WHITE, fault_bg);
                if (detail != NULL)
                    LCD_PutStr(FAULT_X, 92, (char *)detail, FONT_SM, COL_WHITE, fault_bg);
            }
            fault_overlay_active = 1;
            fault_shown_seq = g_fault_seq;
        }
        /* While fault overlay is active, skip all normal screen drawing */
    } else {
        if (fault_overlay_active) {
            /* Fault just dismissed — the next frame takes the view-change
             * path above: content wiped, every cache reset, full redraw. */
            s_prev_view = 0xFFFF;
            fault_overlay_active = 0;
        } else if (s_dlg != DLG_NONE) {
            UI_DrawStatusBar(output_on, ntc_temp);
            if (!s_dlg_drawn) { UI_DrawDialog(); s_dlg_drawn = 1; }
        } else if (tool_active != TOOL_NONE) {
            /* Tool overlay — replaces the content area. The status bar keeps
             * showing the real output state (the self-test turns it on). */
            UI_DrawStatusBar(output_on, ntc_temp);
            if (!tool_drawn) {
                switch (tool_active) {
                case TOOL_CHARGER_INFO:  Tool_DrawChargerInfo();  break;
                case TOOL_SELFTEST:      Tool_DrawSelftest();     break;
                default: break;
                }
                tool_drawn = 1;
            }
        } else if (current_screen == UI_SCREEN_SETTINGS) {
            UI_DrawSettings(ntc_temp, output_on);
        } else {
            switch (current_screen) {
            case UI_SCREEN_DASHBOARD: UI_DrawDashboard(reading, ntc_temp, output_on); break;
            case UI_SCREEN_PDOS:
            case UI_SCREEN_PRESETS:   UI_DrawList(ntc_temp, output_on);               break;
            case UI_SCREEN_GRAPH:     UI_DrawGraph(reading, ntc_temp, output_on);     break;
            case UI_SCREEN_ENERGY:    UI_DrawEnergy(reading, ntc_temp, output_on);    break;
            default: break;
            }
        }
    }

    UI_DrawBar(now);
}

/* ------------------------------------------------------------------ */
/*  Key handling                                                       */
/* ------------------------------------------------------------------ */

/* Move a list cursor one row; wraps only on a fresh press, never on repeat. */
static void cursor_move(uint8_t *cur, uint8_t total, int dir, uint8_t rep)
{
    if (total == 0U) return;
    if (dir < 0) {
        if (*cur > 0U) (*cur)--;
        else if (!rep) *cur = (uint8_t)(total - 1U);
    } else {
        if (*cur + 1U < total) (*cur)++;
        else if (!rep) *cur = 0;
    }
}

/* DSH, changing: - and + step the chosen value (dir = +1 / -1, rep =
 * auto-repeat). Nothing is sent. Held for ~1.5 s (400 ms delay + 9 repeats at
 * 125 ms) the steps grow from 0.1 V / 0.05 A to 1 V / 0.5 A. */
static void dsh_step(int dir, uint8_t rep)
{
    if (rep && s_rep_block) return;
    uint8_t fast = (uint8_t)(s_rep_n > 9U);
    char t[FMT_SZ];

    if (s_fld) {
        uint32_t step = fast ? 500U : 50U;
        uint32_t mx = max_at(e_mv), cur = e_ma(), n;
        if (dir > 0) {
            n = (cur / step + 1U) * step;
            if (n > mx) n = mx;
        } else {
            n = (cur > step) ? ((cur - 1U) / step) * step : 0U;
            if (n < 100U) n = 100U;
            if (n > cur) n = cur;
        }
        if (n != cur) {
            e_lim = (n >= mx) ? 0U : n;
            return;
        }
        fmt_ma(t, cur);
    } else {
        uint8_t gap;
        uint32_t n = v_step(e_mv, dir, fast ? 1000U : 100U, &gap);
        /* From one fixed voltage to the next a held key goes at 2 per second */
        if (n != e_mv && gap && rep && (s_rep_n & 3U)) return;
        if (n != e_mv) {
            e_mv = n;
            return;
        }
        fmt_mv(t, e_mv);
    }
    /* End of what the charger offers: chirp, and wait for a fresh press */
    Buzzer_Warn();
    s_rep_block = 1;
    snprintf(s_msg, sizeof(s_msg), "%s %s", (dir > 0) ? "max" : "min", t);
    ui_msg(NULL, COL_YELLOW, 1500U);
}

/* PDO / PRE: hold on the highlighted row. */
static void list_use(void)
{
    uint32_t cc = cur_lim();

    edit_leave(NULL);
    s_guard_tick = HAL_GetTick();

    if (list_cursor < PRESET_SLOTS) {
        if (Settings_PresetIsEmpty(list_cursor)) {
            /* SAVE the present SET V and limit into the empty slot */
            uint32_t mv = cur_mv();
            char name[FMT_SZ];
            if (mv < 3300U) { ui_msg("No charger", COL_YELLOW, 2000U); return; }
            Settings_PresetSet(list_cursor, mv, cur_ma(), fmt_mv(name, mv));
            snprintf(s_msg, sizeof(s_msg), "Saved P%u", (unsigned)(list_cursor + 1U));
            ui_msg(NULL, COL_GREEN, 2000U);
            Buzzer_Confirm();
            return;
        }
        Preset_t *p = Settings_GetPreset(list_cursor);
        const VRange_t *r = rng_for(p->voltage_mv);
        uint8_t fp = fix_pos(p->voltage_mv);
        /* An exact Fixed PDO wins unless only a programmable range can give
         * the preset's current. */
        if (fp != 0U && r != NULL && p->current_ma > pdo_max_ma(c_pdo[fp - 1U], 0)) fp = 0;
        if (fp == 0U && r == NULL) {
            Buzzer_Warn();
            ui_msg("Not available on this charger", COL_YELLOW, 2500U);
            return;
        }
        ui_request(p->voltage_mv, p->current_ma, fp, fp ? NULL : r, 0);
        return;
    }

    uint8_t k = (uint8_t)(list_cursor - PRESET_SLOTS);
    if (k >= l_n || l_pos[k] == c_active) return;      /* in use: just leave */
    uint8_t pos = l_pos[k];
    uint32_t pdo = c_pdo[pos - 1U];
    if (pdo_kind(pdo) == 0U) {
        ui_request(pdo_fixed_mv(pdo), cc, pos, NULL, 0);
        return;
    }
    for (uint8_t i = 0; i < c_nrng; i++) {
        const VRange_t *r = &c_rng[i];
        if (r->pos != pos) continue;
        /* PPS/AVS row: the present SET V, clamped into this range */
        uint32_t mv = cur_mv();
        if (mv < r->lo) mv = r->lo;
        if (mv > r->hi) mv = r->hi;
        ui_request(mv, cc, pos, r, 1);
        return;
    }
    ui_msg("Not available on this charger", COL_YELLOW, 2500U);
}

/* Settings menu keys. */
static void settings_key(ButtonEvent_t ev, int dir, uint8_t rep)
{
    const MenuGroup *grp = &g_menu_groups[settings_group];

    if (settings_adjusting_flag) {
        /* Changing a working copy: hold stores it (and re-arms the protection
         * it belongs to), a tap drops it. */
        uint16_t mi = grp->items[settings_item];
        if (dir != 0) {
            if (mi_is_bool(mi)) {
                if (!rep) s_edit_val = !s_edit_val;
            } else {    /* held for ~1.5 s: ten steps at a time (Ah / Wh limits, timer) */
                s_edit_val = Settings_NumericStep(mi, s_edit_val, (s_rep_n > 9U) ? dir * 10 : dir);
            }
        } else if (ev == BTN_SEL_LONG) {
            uint8_t changed = edit_dirty();
            edit_leave(NULL);
            if (!changed) return;
            if (mi_is_bool(mi)) Menu_ToggleBool(mi);
            else                Settings_SetNumericValue(mi, s_edit_val);
            if (mi == MI_OCP_LIMIT) axxpd_ocp_rearm();   /* min(user OCP, current limit) */
            if (mi == MI_OVP_LIMIT) OVP_SetThreshold(Settings_GetOvpMv());
            Buzzer_Confirm();
            ui_msg("Saved", COL_GREEN, 1000U);
        } else if (ev == BTN_SEL_PRESS) {
            edit_leave(edit_dirty() ? "Not changed" : NULL);
        }
        return;
    }

    if (dir != 0) {                         /* the last row is "Back" */
        if (settings_level) cursor_move(&settings_item, (uint8_t)(grp->count + 1U), dir, rep);
        else                cursor_move(&settings_group, (uint8_t)(g_menu_group_count + 1U), dir, rep);
        return;
    }
    if (ev == BTN_SEL_LONG) {
        ui_msg("Click SELECT", COL_YELLOW, 1500U);
        return;
    }
    if (ev != BTN_SEL_PRESS) return;

    if (settings_level == 0U) {
        if (settings_group >= g_menu_group_count) {
            ui_goto(UI_SCREEN_SETTINGS);    /* back to browsing the screens */
        } else {
            settings_level = 1;
            settings_item  = 0;
            s_set_scroll   = 0;
        }
        return;
    }
    if (settings_item >= grp->count) {
        settings_level = 0;
        return;
    }

    uint16_t mi = grp->items[settings_item];
    if (Menu_IsNumeric(mi) || mi_is_bool(mi)) {
        s_edit_val = mi_get(mi);
        s_edit_tick = HAL_GetTick();
        settings_adjusting_flag = 1;
    } else if (mi == MI_LOAD_DEFAULT) {
        dlg_open(DLG_DEFAULTS);
    } else if (mi == MI_SAVE_REBOOT) {
        dlg_open(DLG_REBOOT);
    } else if (mi == MI_CLEAR_PRESETS) {
        dlg_open(DLG_PRESETS);
    } else if (mi == MI_LOCK_NOW) {
        ui_abort_all();
        ui_goto(UI_SCREEN_DASHBOARD);
        ui_locked = 1;
        ui_msg("Locked: hold - and + to unlock", COL_YELLOW, 3000U);
    } else if (mi == MI_TOOL_CHARGER_INFO) {
        tool_active = TOOL_CHARGER_INFO;
        tool_scroll = 0;
    } else if (mi == MI_TOOL_SELFTEST) {
        dlg_open(DLG_SELFTEST);     /* it turns the output on: hold = YES */
    } else if (mi == MI_VERSION) {
        /* Read-only — value column shows FW only; a tap shows FW + HW */
        snprintf(s_msg, sizeof(s_msg), "FW %s  HW rev %u",
                 FW_Version(), (unsigned)get_hw_version());
        ui_msg(NULL, COL_YELLOW, 3000U);
    }
}

/* SELECT tap while browsing: enter the screen. */
static void screen_enter(uint32_t now)
{
    switch (current_screen) {
    case UI_SCREEN_ENERGY:
        dlg_open(DLG_STATS);
        return;
    case UI_SCREEN_SETTINGS:
        s_in_settings = 1;                  /* starts at the top of the group list */
        s_set_scroll  = 0;
        return;
    case UI_SCREEN_DASHBOARD:
    case UI_SCREEN_PDOS:
        if (c_active == 0U || l_n == 0U) {
            ui_msg("No charger", COL_YELLOW, 2000U);
            return;
        }
        s_fld = 0;
        e_mv  = cur_mv();
        e_lim = cur_lim();
        list_cursor = list_seed();          /* the entry in use */
        break;
    case UI_SCREEN_PRESETS:
        list_cursor = 0;
        break;
    default:                                /* GRP */
        s_edit_val = mi_get(MI_GRAPH_WINDOW);
        break;
    }
    s_edit = 1;
    s_edit_tick = now;
}

/* Keys while changing something on DSH / PDO / GRP / PRE. */
static void edit_key(ButtonEvent_t ev, int dir, uint8_t rep, uint32_t now)
{
    s_edit_tick = now;
    if (ev == BTN_SEL_PRESS) {
        if (current_screen == UI_SCREEN_DASHBOARD && !s_fld) s_fld = 1;    /* V, then A */
        else edit_leave(edit_dirty() ? "Not changed" : NULL);
        return;
    }
    switch (current_screen) {
    case UI_SCREEN_DASHBOARD:
        if (dir != 0) dsh_step(dir, rep);
        else if (ev == BTN_SEL_LONG) { Buzzer_Confirm(); dsh_apply(now); }
        break;
    case UI_SCREEN_GRAPH:
        if (dir != 0) {
            s_edit_val = Settings_NumericStep(MI_GRAPH_WINDOW, s_edit_val, dir);
        } else if (ev == BTN_SEL_LONG) {
            uint8_t changed = edit_dirty();
            edit_leave(NULL);
            s_guard_tick = now;
            Buzzer_Confirm();
            if (!changed) break;
            Settings_SetNumericValue(MI_GRAPH_WINDOW, s_edit_val);
        }
        break;
    default:                                /* PDO, PRE */
        if (dir != 0) {
            /* A cursor move voids a SELECT that is already down: the hold must
             * not act on a row other than the one it started on. */
            uint8_t row = (uint8_t)(list_cursor - list_first()), was = row;
            cursor_move(&row, list_count(), dir, rep);
            list_cursor = (uint8_t)(list_first() + row);
            if (row != was) s_ctx++;
        } else if (ev == BTN_SEL_LONG) {
            list_use();
        }
        break;
    }
}

/** Button event handler — called from the main loop for every event except
 *  the ON/OFF key, which main.c owns (output toggle; see UI_BlocksOutputOn).
 *
 *  Priority: fault overlay > autostart abort > lock > negotiating > confirm
 *  dialog > tool > settings menu > changing > browsing the screens.
 *
 *  SELECT: a tap or hold only counts when nothing changed mode since the key
 *  went down, and not within 400 ms of an apply / cancel / acknowledge. The
 *  driver fires the hold at 600 ms and swallows that release, so one long
 *  hold can never chain two actions. */
void UI_HandleButton(ButtonEvent_t event)
{
    uint32_t now = HAL_GetTick();
    int dir = 0;
    uint8_t rep = 0;

    ui_sync();

    /* Any SELECT may change what - and + act on: the chord snapshot is void */
    if (event == BTN_SEL_DOWN || event == BTN_SEL_PRESS || event == BTN_SEL_LONG) s_undo_ok = 0;
    if (event == BTN_SEL_DOWN) {
        s_sel_ok   = (uint8_t)((now - s_guard_tick) >= 400U);
        s_sel_ctx  = s_ctx;
        s_sel_tick = now;
        if (!s_neg) msg_dismiss();      /* show the bar (and the hold fill) again */
        return;
    }
    if (event == BTN_SEL_PRESS || event == BTN_SEL_LONG) {
        uint8_t ok = (uint8_t)(s_sel_ok && s_sel_ctx == s_ctx);
        s_sel_ok = 0;
        if (!ok) return;
    }
    switch (event) {
    case BTN_INC_REPEAT: rep = 1; dir = 1;  break;
    case BTN_INC_PRESS:  dir = 1;           break;
    case BTN_DEC_REPEAT: rep = 1; dir = -1; break;
    case BTN_DEC_PRESS:  dir = -1;          break;
    default: break;
    }
    if (dir != 0) {                     /* repeats since the fresh press: acceleration */
        if (!rep) { s_rep_n = 0; s_rep_block = 0; }
        else if (s_rep_n < 255U) s_rep_n++;
    }

    /* Fault overlay takes absolute priority — a SELECT tap clears it, all else
     * is blocked. Acking records the current fault sequence; if the cause is
     * still present and re-asserts, FaultLog_Push bumps g_fault_seq and the
     * overlay returns. */
    if (UI_FaultActive()) {
        if (event == BTN_SEL_PRESS) {
            s_fault_acked_seq = g_fault_seq;
            Fault_Clear();
            s_guard_tick = now;
        }
        return;
    }

    /* Autostart countdown — SELECT (tap or hold) cancels this boot's auto
     * power-on, and does nothing else. */
    if (Boot_AutostartPending() && (event == BTN_SEL_PRESS || event == BTN_SEL_LONG)) {
        Boot_AutostartAbort();
        s_guard_tick = now;
        ui_msg("Autostart cancelled", COL_GREEN, 2000U);
        return;
    }

    /* Lock: - and + held 1 s toggles it (anything half-done is cancelled
     * first; from the settings menu or a tool it goes back to DSH, and a
     * running self-test is stopped). While locked every other key only shows
     * how to unlock. */
    if (event == BTN_CHORD_LOCK) {
        ui_abort_all();
        ui_locked = !ui_locked;
        if (ui_locked && (s_in_settings || tool_active != TOOL_NONE)) {
            tool_close();
            ui_goto(UI_SCREEN_DASHBOARD);
        }
        Buzzer_Confirm();
        ui_msg(ui_locked ? "Locked: hold - and + to unlock" : "Unlocked", COL_YELLOW, 2000U);
        return;
    }
    if (ui_locked) {
        if (event != BTN_CHORD_BEGIN && !rep)
            ui_msg("Locked: hold - and + to unlock", COL_YELLOW, 2000U);
        return;
    }

    if (s_neg) return;                  /* keys wait for the negotiation result */

    if (event == BTN_CHORD_BEGIN) {
        /* The first key of the chord already made one step: take it back —
         * but only that one step. The snapshot is good for the press it was
         * taken at: not repeated, inside the chord window. */
        if (s_undo_ok && s_rep_n == 0U && (now - s_undo.tick) < 400U) {
            if (list_cursor != s_undo.cursor || current_screen != s_undo.scr) s_ctx++;
            current_screen = (UIScreen_t)s_undo.scr;
            e_mv = s_undo.mv;
            e_lim = s_undo.lim;
            s_edit_val = s_undo.edit;
            list_cursor = s_undo.cursor;
            settings_group = s_undo.group;
            settings_item = s_undo.item;
            s_msg_life = 0;
        }
        s_undo_ok = 0;
        return;
    }
    if (dir != 0 && !rep) {
        s_undo.mv = e_mv;           s_undo.lim = e_lim;
        s_undo.edit = s_edit_val;   s_undo.cursor = list_cursor;
        s_undo.group = settings_group; s_undo.item = settings_item;
        s_undo.scr = (uint8_t)current_screen;
        s_undo.tick = now;
        s_undo_ok = 1;
    }
    if (!rep) msg_dismiss();            /* a key press dismisses the bar message */

    /* Confirm dialog: hold = YES, tap = NO */
    if (s_dlg != DLG_NONE) {
        s_dlg_tick = now;
        if (event == BTN_SEL_PRESS)     dlg_close(0);
        else if (event == BTN_SEL_LONG) dlg_close(1);
        return;
    }

    /* Tool screen — - and + scroll, tap = back (stops a running self-test) */
    if (tool_active != TOOL_NONE) {
        if (dir != 0) {
            if (dir > 0) tool_scroll++;
            else if (tool_scroll > 0) tool_scroll--;
            tool_drawn = 0;
        } else if (event == BTN_SEL_PRESS) {
            tool_close();
        }
        return;
    }

    if (s_in_settings) {
        s_edit_tick = now;
        settings_key(event, dir, rep);
        return;
    }
    if (s_edit) {
        edit_key(event, dir, rep, now);
        return;
    }

    /* Browsing: - and + go through the screens (wrapping, no auto-repeat) */
    if (dir != 0) {
        if (!rep) ui_goto((UIScreen_t)(((int)current_screen + dir + (int)UI_SCREEN_COUNT) % (int)UI_SCREEN_COUNT));
    } else if (event == BTN_SEL_PRESS) {
        screen_enter(now);
    } else if (event == BTN_SEL_LONG) {
        ui_msg("Click SELECT to enter", COL_YELLOW, 1500U);
    }
}

UIScreen_t UI_GetScreen(void) { return current_screen; }
void UI_SetLocked(uint8_t locked) { ui_locked = locked; }
uint8_t UI_IsLocked(void) { return ui_locked; }

/** Asked by main.c before the ON/OFF key turns the output ON. Returns 1 when
 *  that must be refused: a voltage being chosen has to be applied or left
 *  first, and nothing is switched on while a request is unsent, in flight or
 *  being negotiated — the voltage on screen is not on the terminals yet.
 *  (OFF always works.) */
uint8_t UI_BlocksOutputOn(void)
{
    if (s_neg) return 1;                /* the bar already says "Negotiating..." */
    if (s_live_dirty || s_live_infl || s_block) {     /* being sent */
        ui_msg("Wait - adjusting", COL_YELLOW, 1500U);
        return 1;
    }
    if (s_edit && current_screen == UI_SCREEN_DASHBOARD && dsh_changed()) {
        ui_msg("Apply or cancel first", COL_YELLOW, 2000U);
        return 1;
    }
    return 0;
}

/** main.c made a power request on the user's behalf (boot "restore last
 *  V/I"): treat the resulting contract like one the front panel requested. */
void UI_NoteRequest(void)
{
    req_mark();
}

/** 1 while the front panel has something in progress with the charger (or a
 *  key is down): no deferred flash write (its page erase stalls the PD tick)
 *  and no boot autostart now. Pure query, no side effects. */
uint8_t UI_Busy(void)
{
    return (uint8_t)((s_edit && current_screen == UI_SCREEN_DASHBOARD) || s_neg || s_live_dirty || s_live_infl || s_block || Buttons_AnyDown());
}

/** Tool state-machine tick — call from the main loop every iteration.
 *  Only the self-test drives a tick; axxpd_run() and IWDG refresh are the
 *  caller's responsibility (main loop). */
static void UI_SelftestTick(INA228_Reading_t *reading);

void UI_ToolTick(INA228_Reading_t *reading)
{
    if (tool_active == TOOL_SELFTEST && st_running && !st_done) {
        UI_SelftestTick(reading);
    }
}

/* ------------------------------------------------------------------ */
/*  Self-test tick — walks all PDOs (Fixed + PPS mid + AVS mid)        */
/* ------------------------------------------------------------------ */
static void st_add_step(const char *label, uint16_t req_mv)
{
    if (st_count >= ST_MAX_STEPS) return;
    snprintf(st_results[st_count].label, 26, "%s", label);
    st_results[st_count].req_mv = req_mv;
    st_results[st_count].meas_mv = 0;
    st_results[st_count].pass = 0;
    st_count++;
}

/* Simple LFSR pseudo-random for random voltage steps (no stdlib needed) */
static uint32_t st_rng_state = 0;
static uint32_t st_rng_next(void)
{
    /* xorshift32 */
    uint32_t x = st_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    st_rng_state = x;
    return x;
}

/* Generate a random voltage (in mV) within a PDO's range, respecting step size */
static uint16_t st_random_voltage(uint32_t pdo)
{
    uint32_t type = (pdo >> 30U) & 0x3U;
    if (type == 0U) {
        /* Fixed — just return the fixed voltage */
        return (uint16_t)(((pdo >> 10U) & 0x3FFU) * 50U);
    }
    uint32_t sub = (pdo >> 28U) & 0x3U;
    if (type == 3U && sub == 0U) {
        /* PPS — 20 mV steps */
        uint32_t vmin = ((pdo >> 8U) & 0xFFU) * 100U;
        uint32_t vmax = ((pdo >> 17U) & 0xFFU) * 100U;
        if (vmax <= vmin) return (uint16_t)vmin;
        uint32_t steps = (vmax - vmin) / 20U;
        uint32_t pick = st_rng_next() % (steps + 1U);
        return (uint16_t)(vmin + pick * 20U);
    }
    if (type == 3U && sub == 1U) {
        /* EPR AVS — 100 mV steps */
        uint32_t vmin = ((pdo >> 8U) & 0xFFU) * 100U;
        uint32_t vmax = ((pdo >> 17U) & 0x1FFU) * 100U;
        if (vmax <= vmin) return (uint16_t)vmin;
        uint32_t steps = (vmax - vmin) / 100U;
        uint32_t pick = st_rng_next() % (steps + 1U);
        return (uint16_t)(vmin + pick * 100U);
    }
    return 5000U;
}

static void UI_SelftestTick(INA228_Reading_t *reading)
{
    if (st_step == 0 && st_count == 0) {
        /* First call: build the test plan from source_caps.
         * Fixed: one step per PDO. PPS/AVS: min, mid, max.
         * Then add ST_RANDOM_STEPS random voltage steps. */
        uint32_t raw[14];
        uint8_t cnt = axxpd_get_src_pdos(raw, 14);
        st_count = 0;

        /* Collect non-zero PDOs for random step generation */
        uint32_t avail_pdos[14];
        uint8_t  avail_cnt = 0;

        for (uint8_t i = 0; i < cnt; i++) {
            uint32_t pdo = raw[i];
            if (!UI_PdoUsable(pdo)) continue;   /* skip padding + degenerate APDOs */
            uint32_t type = (pdo >> 30U) & 0x3U;
            uint8_t  pos  = (uint8_t)(i + 1U);
            char lbl[26];

            avail_pdos[avail_cnt++] = pdo;

            if (type == 0U) {
                uint32_t mv = ((pdo >> 10U) & 0x3FFU) * 50U;
                snprintf(lbl, 26, "P%u %lu.%luV Fix",
                         (unsigned)pos, (unsigned long)(mv/1000U),
                         (unsigned long)((mv%1000U)/100U));
                st_add_step(lbl, (uint16_t)mv);
            } else if (type == 3U) {
                uint32_t sub = (pdo >> 28U) & 0x3U;
                if (sub == 0U) {
                    /* PPS — min, mid, max */
                    uint32_t vmin = ((pdo >> 8U) & 0xFFU) * 100U;
                    uint32_t vmax = ((pdo >> 17U) & 0xFFU) * 100U;
                    uint32_t vmid = ((vmin + vmax) / 2U / 20U) * 20U;
                    snprintf(lbl, 26, "P%u %lu.%luV PPS min", (unsigned)pos,
                             (unsigned long)(vmin/1000U), (unsigned long)((vmin%1000U)/100U));
                    st_add_step(lbl, (uint16_t)vmin);
                    snprintf(lbl, 26, "P%u %lu.%luV PPS mid", (unsigned)pos,
                             (unsigned long)(vmid/1000U), (unsigned long)((vmid%1000U)/100U));
                    st_add_step(lbl, (uint16_t)vmid);
                    snprintf(lbl, 26, "P%u %lu.%luV PPS max", (unsigned)pos,
                             (unsigned long)(vmax/1000U), (unsigned long)((vmax%1000U)/100U));
                    st_add_step(lbl, (uint16_t)vmax);
                } else if (sub == 1U) {
                    /* EPR AVS — min, mid, max (100mV steps) */
                    uint32_t vmin = ((pdo >> 8U) & 0xFFU) * 100U;
                    uint32_t vmax = ((pdo >> 17U) & 0x1FFU) * 100U;
                    uint32_t vmid = ((vmin + vmax) / 2U / 100U) * 100U;
                    snprintf(lbl, 26, "P%u %lu.%luV AVS min", (unsigned)pos,
                             (unsigned long)(vmin/1000U), (unsigned long)((vmin%1000U)/100U));
                    st_add_step(lbl, (uint16_t)vmin);
                    snprintf(lbl, 26, "P%u %lu.%luV AVS mid", (unsigned)pos,
                             (unsigned long)(vmid/1000U), (unsigned long)((vmid%1000U)/100U));
                    st_add_step(lbl, (uint16_t)vmid);
                    snprintf(lbl, 26, "P%u %lu.%luV AVS max", (unsigned)pos,
                             (unsigned long)(vmax/1000U), (unsigned long)((vmax%1000U)/100U));
                    st_add_step(lbl, (uint16_t)vmax);
                }
            }
        }

        /* Add random voltage steps */
        if (avail_cnt > 0U) {
            st_rng_state = HAL_GetTick() ^ 0xDEADBEEFU;
            for (uint8_t r = 0; r < ST_RANDOM_STEPS && st_count < ST_MAX_STEPS; r++) {
                uint32_t pick_pdo = avail_pdos[st_rng_next() % avail_cnt];
                uint16_t mv = st_random_voltage(pick_pdo);
                char lbl[26];
                snprintf(lbl, 26, "Rnd %lu.%luV",
                         (unsigned long)(mv/1000U), (unsigned long)((mv%1000U)/100U));
                st_add_step(lbl, mv);
            }
        }

        if (st_count == 0U) {
            st_done = 1;
            st_running = 0;
            tool_drawn = 0;
            return;
        }

        /* Enable output so INA228 can measure actual VBUS.
         * [FIX 2026-11-15] I7: guarded enable — the bare Output_Enable()
         * silently cleared a latched fault and skipped the thermal/cooldown
         * guards. A refusal aborts the run with the reason. */
        {
            uint8_t r = Output_Enable_Guarded();
            if (r != 0U) {
                st_abort_msg = (r == 1U) ? "Aborted: output cooldown"
                             : (r == 2U) ? "Aborted: too hot"
                             :             "Aborted: fault latched";
                st_step    = 0;
                st_done    = 1;
                st_running = 0;
                tool_drawn = 0;
                return;
            }
        }

        /* Keep the bleed resistor (10k, ~40-80mW) on for the whole run.
         * The INA228 measures the OUTPUT side of the LTC4368, which blocks
         * reverse current: on a downward step with no load the output caps
         * stay parked at the old voltage and the measurement reads high
         * (e.g. 18V for the PPS 3.3V step after the 20V step), failing the
         * +/-15% check even though the contract negotiated fine.  The bleed
         * (tau ~0.5s with the 49uF output bulk) lets the caps track VBUS
         * down well within the 2.5s dwell.  Output_Enable() cleared it. */
        HAL_GPIO_WritePin(BLEED_CTRL_GPIO_Port, BLEED_CTRL_Pin, GPIO_PIN_SET);

        /* Request first voltage */
        axxpd_request_voltage(st_results[0].req_mv, 0);
        st_step_tick = HAL_GetTick();
        tool_drawn = 0;
        return;
    }

    /* [FIX 2026-11-15] I7: abort on ANY latched fault — the old loop kept
     * stepping (and re-requesting higher voltages) after a fault. */
    if (g_hw_fault) {
        if (st_step < st_count) st_results[st_step++].pass = 2U;
        Output_Disable();
        axxpd_request_voltage(5000, 0);
        st_abort_msg = "Aborted: fault";
        st_done    = 1;
        st_running = 0;
        tool_drawn = 0;
        return;
    }

    /* Wait 2.5 seconds at each step for voltage to settle */
    if ((HAL_GetTick() - st_step_tick) < 2500U) return;

    /* Record measurement — use actual INA228 bus voltage reading */
    if (st_step < st_count) {
        extern INA228_Reading_t g_ina_reading;
        uint16_t meas_mv = (uint16_t)(g_ina_reading.voltage_v * 1000.0f + 0.5f);
        st_results[st_step].meas_mv = meas_mv;
        uint16_t req_mv = st_results[st_step].req_mv;
        if (req_mv > 0U) {
            uint32_t lo = (uint32_t)req_mv * 85U / 100U;
            uint32_t hi = (uint32_t)req_mv * 115U / 100U;
            st_results[st_step].pass = (meas_mv >= (uint16_t)lo && meas_mv <= (uint16_t)hi) ? 1U : 2U;
        } else {
            st_results[st_step].pass = 1U;
        }
    }

    st_step++;
    tool_drawn = 0;  /* trigger redraw so new result appears immediately */

    if (st_step >= st_count) {
        /* Done — disable output and return to minimum PDO */
        Output_Disable();
        axxpd_request_voltage(5000, 0);
        st_done    = 1;
        st_running = 0;
        Buzzer_Confirm();
        return;
    }

    /* Request next voltage. Re-assert the bleed in case an OCP retry
     * cleared it mid-run (the retry path writes BLEED low). */
    HAL_GPIO_WritePin(BLEED_CTRL_GPIO_Port, BLEED_CTRL_Pin, GPIO_PIN_SET);
    axxpd_request_voltage(st_results[st_step].req_mv, 0);
    st_step_tick = HAL_GetTick();
}
