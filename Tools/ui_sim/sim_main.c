/* Host simulator for the AxxPD on-device UI: real ui.c + buttons.c +
 * settings.c + menu_settings.c + UGUI, fake PD source / output / LCD.
 * Drives scripted key sequences and dumps the 320x172 framebuffer. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "ui.h"
#include "lcd.h"
#include "main.h"
#include "settings.h"
#include "axxpd_main.h"
#include "buzzer.h"
#include "graph.h"

static uint8_t quiet = 0;
#include <stdarg.h>
static unsigned long n_bang = 0, n_ev[16];
static int sim_printf(const char *fmt, ...)
{
    if (strstr(fmt, "!!!")) n_bang++;
    if (quiet >= 2 && !strstr(fmt, "!!!")) return 0;
    va_list ap; va_start(ap, fmt); int n = vprintf(fmt, ap); va_end(ap); return n;
}
#define printf sim_printf

/* ---------------- time + GPIO ---------------- */
static uint32_t now_ms = 1000;
GPIO_TypeDef sim_gpiob, sim_gpioc;
SIM_RCC_t sim_rcc; SIM_CRC_t sim_crc;
static uint16_t btn_pins = 0;
static uint8_t flash_chk = 0, in_deferred = 0;        /* check that deferred writes stay out of key holds / PD exchanges */
uint32_t HAL_GetTick(void) { return now_ms; }
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *p, uint16_t pin) { (void)p; return (btn_pins & pin) ? GPIO_PIN_SET : GPIO_PIN_RESET; }
void HAL_GPIO_WritePin(GPIO_TypeDef *p, uint16_t pin, GPIO_PinState s) { (void)p; (void)pin; (void)s; }
void NVIC_SystemReset(void) { printf("[%6u] *** NVIC_SystemReset\n", now_ms); }
HAL_StatusTypeDef HAL_FLASH_Unlock(void) { return HAL_OK; }
HAL_StatusTypeDef HAL_FLASH_Lock(void) { return HAL_OK; }
static unsigned long n_erase = 0;
static uint8_t sim_pd_busy(void);
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *e, uint32_t *err)
{
    (void)e; (void)err; n_erase++;
    if (!quiet) printf("[%6u] flash: settings write\n", now_ms);
    if (flash_chk && in_deferred && (Buttons_AnyDown() || sim_pd_busy())) printf("[%6u] !!! flash erase %s\n", now_ms, Buttons_AnyDown() ? "with a key down" : "inside a PD exchange");
    return HAL_ERROR;
}
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t t, uint32_t a, uint64_t d) { (void)t; (void)a; (void)d; return HAL_ERROR; }

/* ---------------- LCD ---------------- */
#define W 320
#define H 172
static uint16_t fb[W * H];
static unsigned long px_writes = 0;       /* pixels written since the last reset (redraw-load check) */
static unsigned long px_band[3];
static void pset(UG_S16 x, UG_S16 y, UG_COLOR c) { if (x >= 0 && x < W && y >= 0 && y < H) { fb[x + y * W] = (uint16_t)c; px_writes++; px_band[y < 30 ? 0 : y < 142 ? 1 : 2]++; } }
static void flush(void) {}
static UG_GUI gui;
static UG_DEVICE dev = { W, H, pset, flush };
int8_t LCD_Fill(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t c)
{
    if (x1 < x0 || y1 < y0) { printf("[%6u] !!! LCD_Fill inverted rect %u,%u-%u,%u\n", now_ms, x0, y0, x1, y1); return -1; }
    if (x1 >= W || y1 >= H) printf("[%6u] !!! LCD_Fill out of panel %u,%u-%u,%u\n", now_ms, x0, y0, x1, y1);
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) pset((UG_S16)x, (UG_S16)y, c);
    return 0;
}
void LCD_PutChar(uint16_t x, uint16_t y, char ch, UG_FONT *font, uint16_t color, uint16_t bg)
{ UG_FontSelect(font); UG_PutChar(ch, (UG_S16)x, (UG_S16)y, color, bg); }
static int ov_x = 0; static char ov_s[48];
static void pset_chk(UG_S16 x, UG_S16 y, UG_COLOR c) { if (x >= W || y >= H || x < 0 || y < 0) { if (x > ov_x) ov_x = x; } pset(x, y, c); }
void LCD_PutStr(uint16_t x, uint16_t y, char *str, UG_FONT *font, uint16_t color, uint16_t bg)
{
    ov_x = 0; dev.pset = pset_chk;
    UG_FontSelect(font); UG_SetForecolor(color); UG_SetBackcolor(bg); UG_PutString((UG_S16)x, (UG_S16)y, str);
    dev.pset = pset;
    /* trailing pad spaces may run past the edge (as in the firmware); report only real overflow */
    if (ov_x >= W + 12 && strcmp(ov_s, str) != 0) { snprintf(ov_s, sizeof(ov_s), "%s", str); printf("[%6u] !!! text past the panel edge (x=%d): '%s' at %u,%u\n", now_ms, ov_x, str, x, y); }
}

static void shot(const char *name)
{
    char fn[200];
    snprintf(fn, sizeof(fn), "out/%s.ppm", name);
    FILE *f = fopen(fn, "wb");
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t c = fb[i];
        unsigned char rgb[3] = { (unsigned char)(((c >> 11) & 0x1F) * 255 / 31), (unsigned char)(((c >> 5) & 0x3F) * 255 / 63), (unsigned char)((c & 0x1F) * 255 / 31) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    printf("[%6u] shot %s\n", now_ms, name);
}

/* ---------------- fake PD source ---------------- */
static volatile uint8_t *g_hw_fault_p = NULL;
static uint32_t caps[14]; static uint8_t ncaps = 0;
static uint8_t  epr_on = 0;
static uint8_t  c_pos = 0; static uint32_t c_mv = 0, c_ma = 0;     /* contract */
static uint8_t  rq_active = 0, rq_pos; static uint32_t rq_mv, rq_ma, rq_t;
static uint32_t pd_delay = 80;      /* ms until Accept: the contract (RDO) changes */
static uint32_t pd_rdy_delay = 150; /* ms from Accept to PS_RDY: VBUS arrives, PE back in Ready */
static uint32_t rdy_t = 0; static uint8_t rdy_wait = 0;
static uint32_t vbus_mv = 5000;     /* charger-side VBUS */
static unsigned long n_repin = 0;
static uint32_t last_sup = 0, max_jump = 0;   /* last suppress window; biggest voltage step requested */
static uint8_t sim_pd_busy(void) { extern uint8_t sim_rq_active(void); return (uint8_t)(sim_rq_active() || rdy_wait); }
static uint8_t  pd_reject = 0;
static uint32_t cc_ma = 0;
static uint32_t ap_mv, ap_ma; static uint8_t ap_avs;

#define FIX(mv, ma) ((uint32_t)(((mv) / 50) << 10) | ((ma) / 10))
#define PPS(lo, hi, ma) ((3u << 30) | ((uint32_t)((hi) / 100) << 17) | ((uint32_t)((lo) / 100) << 8) | ((ma) / 50))
#define AVS(lo, hi, w) ((3u << 30) | (1u << 28) | ((uint32_t)((hi) / 100) << 17) | ((uint32_t)((lo) / 100) << 8) | (w))
static int kind(uint32_t p) { uint32_t t = p >> 30, s = (p >> 28) & 3; return t == 0 ? 0 : (t == 3 && s <= 1) ? (int)s + 1 : 3; }
static uint32_t pmax(uint32_t p, uint32_t mv) { int k = kind(p); if (k == 0) return (p & 0x3FF) * 10; if (k == 1) return (p & 0x7F) * 50; uint32_t m = (p & 0xFF) * 1000000u / mv; return m > 5000 ? 5000 : m; }

uint8_t axxpd_get_src_pdos(uint32_t *out, uint8_t max) { uint8_t n = ncaps < max ? ncaps : max; memcpy(out, caps, n * 4u); return n; }
uint8_t axxpd_get_epr_src_pdos(uint32_t *out, uint8_t max) { uint8_t n = 0; for (uint8_t i = 7; i < ncaps && n < max; i++) out[n++] = caps[i]; return n; }
uint8_t axxpd_get_active_pdo_index(void) { return c_pos; }
float axxpd_get_negotiated_v(void) { return c_pos ? (float)c_mv / 1000.0f : 0.0f; }
float axxpd_get_negotiated_a(void) { return c_pos ? (float)c_ma / 1000.0f : 0.0f; }
uint8_t axxpd_is_pps_active(void) { return c_pos && kind(caps[c_pos - 1]) == 1; }
uint8_t axxpd_is_avs_active(void) { return c_pos && kind(caps[c_pos - 1]) == 2; }
uint8_t axxpd_is_epr_active(void) { return epr_on; }
uint8_t axxpd_is_src_epr_capable(void) { return epr_on; }
uint8_t axxpd_get_cable_info(uint8_t *a, uint8_t *b, uint8_t *c, uint8_t *d) { (void)a; (void)b; (void)c; (void)d; return 0; }
static unsigned long n_rq = 0, n_rq_bad = 0, n_scr[8], n_lock = 0, n_off = 0;
static uint32_t trig_seq = 0; static uint8_t rq_repin = 0;
static uint32_t trig_mv = 5000;
static uint32_t vbus_drop = 0;      /* charger-side VBUS reads this much low (bad cable / charger) */
uint32_t axxpd_trigger_seq(void) { return trig_seq; }
static void rq(uint8_t pos, uint32_t mv, uint32_t ma)
{
    n_rq++; trig_seq++; rq_repin = 0;
    if (g_hw_fault_p && *g_hw_fault_p) printf("[%6u] !!! request while a fault is latched\n", now_ms);
    if (cc_ma) { cc_ma = 0; printf("[%6u]   (request cleared the CC limit)\n", now_ms); }
    if (pos == 0 || pos > ncaps) { printf("[%6u] !!! request with no matching PDO (mv=%u)\n", now_ms, mv); return; }
    { uint32_t d = mv > c_mv ? mv - c_mv : c_mv - mv; if (d > max_jump) max_jump = d; }
    rq_active = 1; rq_pos = pos; rq_mv = mv; rq_ma = ma ? ma : pmax(caps[pos - 1], mv); rq_t = now_ms + pd_delay;
    trig_mv = mv;
}
uint8_t sim_rq_active(void) { return rq_active; }
uint8_t axxpd_pd_ready(void) { return (uint8_t)(!rq_active && !rdy_wait); }
uint32_t Vbus_InputMv(void) { return vbus_mv; }
/* like the firmware: no-op when the trigger already names the contract, else
 * a real request for the present contract (always accepted), replacing the
 * one in flight */
void axxpd_repin_trigger(void)
{
    if (!c_pos || trig_mv == c_mv) return;
    n_repin++; trig_seq++; trig_mv = c_mv;
    printf("[%6u] trigger re-pinned to the contract (%u mV)\n", now_ms, c_mv);
    rq_active = 1; rq_repin = 1; rq_pos = c_pos; rq_mv = c_mv; rq_ma = c_ma; rq_t = now_ms + pd_delay;
}
/* a request from the CLI: same source, not made by the front panel */
static void cli_req(uint8_t pos, uint32_t mv, uint32_t ma) { printf("[%6u] CLI request pos=%u mv=%u ma=%u\n", now_ms, pos, mv, ma); rq(pos, mv, ma); n_rq--; }
void axxpd_request_voltage(uint32_t mv, uint32_t ma)
{
    printf("[%6u] REQ voltage mv=%u ma=%u\n", now_ms, mv, ma);
    for (uint8_t i = 0; i < ncaps; i++) if (kind(caps[i]) == 0 && ((caps[i] >> 10) & 0x3FF) * 50 == mv) { rq((uint8_t)(i + 1), mv, ma); return; }
    rq(1, 5000, 0);
}
/* the front panel never moves a live output by more than 0.5 V per request */
static void live_jump(uint32_t mv)
{
    extern volatile uint8_t g_output_enabled;
    uint32_t d = mv > c_mv ? mv - c_mv : c_mv - mv;
    if (g_output_enabled && d > 500) printf("[%6u] !!! %u mV jump requested with the output on\n", now_ms, d);
}
void axxpd_request_pdo_position(uint8_t pos)
{
    printf("[%6u] REQ position %u\n", now_ms, pos);
    uint32_t p = caps[pos - 1];
    if (kind(p) == 0) live_jump(((p >> 10) & 0x3FF) * 50);
    rq(pos, kind(p) == 0 ? ((p >> 10) & 0x3FF) * 50 : ((p >> 8) & 0xFF) * 100, 0);
}
void axxpd_request_apdo(uint8_t avs, uint8_t pos, uint32_t mv, uint32_t ma, uint32_t sup)
{
    static uint32_t last = 0;
    printf("[%6u] REQ apdo %s pos=%u mv=%u ma=%u suppress=%u  (dt=%u)\n", now_ms, avs ? "AVS" : "PPS", pos, mv, ma, sup, now_ms - last);
    last = now_ms; last_sup = sup;
    ap_mv = mv; ap_ma = ma; ap_avs = avs;
    live_jump(mv);
    if (!pos) for (uint8_t i = 0; i < ncaps; i++) {
        uint32_t p = caps[i]; if (kind(p) != (avs ? 2 : 1)) continue;
        uint32_t lo = ((p >> 8) & 0xFF) * 100, hi = ((p >> 17) & (avs ? 0x1FF : 0xFF)) * 100;
        if (mv >= lo && mv <= hi && (ma == 0 || ma <= pmax(p, mv))) { pos = (uint8_t)(i + 1); break; }
    }
    rq(pos, avs ? mv / 100 * 100 : mv, ma);      /* the AVS RDO has 100 mV resolution */
}
uint8_t axxpd_request_done(void)
{
    if (!c_pos) return 0;
    if (!axxpd_pd_ready()) return 0;
    if ((ap_avs ? axxpd_is_avs_active() : axxpd_is_pps_active()) == 0) return 0;
    if (c_mv + 20 < ap_mv || c_mv > ap_mv + 20) return 0;
    if (ap_ma && (c_ma + 25 < ap_ma || c_ma > ap_ma + 25)) return 0;
    return 1;
}
void axxpd_set_cc_limit(uint32_t ma) { if (ma != cc_ma) printf("[%6u] CC limit -> %u mA\n", now_ms, ma); cc_ma = ma; }
uint32_t axxpd_get_cc_limit(void) { return cc_ma; }
void axxpd_ocp_rearm(void) { printf("[%6u] OCP re-arm (user %u mA)\n", now_ms, (unsigned)Settings_GetOcpMa()); }
uint8_t axxpd_is_opc_done(void) { return !rq_active; }
static void pd_tick(void)
{
    if (rq_active && (int32_t)(now_ms - rq_t) >= 0) {
        rq_active = 0;
        if (pd_reject && !rq_repin) { printf("[%6u]   source REJECTED the request\n", now_ms); return; }
        c_pos = rq_pos; c_mv = rq_mv; c_ma = rq_ma;
        rdy_wait = 1; rdy_t = now_ms + pd_rdy_delay;
    }
    if (rdy_wait && (int32_t)(now_ms - rdy_t) >= 0) { rdy_wait = 0; vbus_mv = c_mv - vbus_drop; }
}

/* ---------------- fake main.c ---------------- */
volatile uint8_t g_hw_fault = 0, g_fault_source = 0, g_output_enabled = 0;
volatile uint32_t g_fault_seq = 0, g_session_t0 = 0;
volatile float g_peak_current_a = 1.5f, g_peak_power_w = 18.0f;
INA228_t g_ina; INA228_Reading_t g_ina_reading;
static I2C_HandleTypeDef hi2c;
static uint8_t autostart = 0; static uint16_t timer_rem = 0;
uint8_t Ocp_RetryPending(void) { return 0; }
uint8_t Boot_AutostartPending(void) { return autostart; }
int Boot_AutostartSecsRemaining(void) { return 3; }
void Boot_AutostartAbort(void) { autostart = 0; printf("[%6u] autostart aborted\n", now_ms); }
uint16_t Timer_GetRemaining(void) { return timer_rem; }
void Output_Enable(void) { g_output_enabled = 1; printf("[%6u] OUTPUT ON\n", now_ms); }
uint8_t Output_Enable_Guarded(void) { Output_Enable(); return 0; }
void Output_Disable(void)
{
    if (g_output_enabled) printf("[%6u] OUTPUT OFF\n", now_ms);
    g_output_enabled = 0;
    uint32_t lv = (uint32_t)(axxpd_get_negotiated_v() * 1000.0f), la = (uint32_t)(axxpd_get_negotiated_a() * 1000.0f);
    if (lv >= 3300) Settings_SaveLastSettings(lv, la);
}
void Fault_Clear(void) { g_hw_fault = 0; g_fault_source = 0; printf("[%6u] fault cleared\n", now_ms); }
void Boot_PdoRequestCancel(void) {}
void OVP_SetThreshold(uint32_t mv) { printf("[%6u] OVP threshold %u mV\n", now_ms, mv); }
uint8_t get_hw_version(void) { return 1; }
const char *FW_Version(void) { return "1.2.0"; }
void Energy_SessionReset(void) { printf("[%6u] stats reset\n", now_ms); g_session_t0 = now_ms; }
HAL_StatusTypeDef INA228_ResetEnergy(INA228_t *d) { (void)d; return HAL_OK; }
void Buzzer_Click(void) {} void Buzzer_Confirm(void) {} void Buzzer_Fault(void) {}
void Buzzer_Enable(void) {} void Buzzer_Disable(void) {}
void Buzzer_Warn(void) { printf("[%6u] (chirp)\n", now_ms); }
static uint32_t loop_ms = 1;        /* graph tick only every loop_ms: a slow main loop */
static uint8_t wave = 0;            /* 1 = V and I vary, to see the graph */
void LCD_DrawImage(uint16_t x, uint16_t y, UG_BMP *b)
{ for (int j = 0; j < b->height; j++) for (int i = 0; i < b->width; i++) if (x + i < W && y + j < 172) fb[(y + j) * W + x + i] = ((uint16_t *)b->p)[j * b->width + i]; }
static void fault(uint8_t src) { g_hw_fault = 1; g_fault_source = src; g_fault_seq++; Output_Disable(); printf("[%6u] FAULT %u\n", now_ms, src); }

/* ---------------- main loop ---------------- */
static const char *evn[] = { "NONE", "INC", "DEC", "SEL_TAP", "PWR", "PWR_LONG", "SEL_HOLD", "inc~", "dec~", "sel_down", "CHORD_BEGIN", "CHORD_LOCK" };
static void loop_1ms(void)
{
    now_ms++;
    if (now_ms % 5 == 0) Buttons_Tick();
    pd_tick();
    g_ina_reading.voltage_v = g_output_enabled ? (float)c_mv / 1000.0f : 0.0f;
    g_ina_reading.current_a = g_output_enabled ? 1.23f : 0.0f;
    if (wave) { g_ina_reading.voltage_v = 7.0f + ((now_ms / 2000) % 2); g_ina_reading.current_a = 1.0f + (float)(now_ms % 10000) / 5000.0f; }
    g_ina_reading.power_w = g_ina_reading.voltage_v * g_ina_reading.current_a;
    {   /* as in main.c */
        static uint8_t was = 0; uint8_t on = UI_GetScreen() == UI_SCREEN_GRAPH;
        if (on != was) Graph_InvalidateGrid();
        was = on;
        if (now_ms % loop_ms == 0 && Graph_Tick(now_ms, g_ina_reading.voltage_v, g_ina_reading.current_a) && on && !UI_FaultActive()) Graph_Draw();
    }
    for (ButtonEvent_t ev = Buttons_GetEvent(); ev != BTN_NONE; ev = Buttons_GetEvent()) {
        n_ev[ev]++;
        if (!quiet && ev != BTN_INC_REPEAT && ev != BTN_DEC_REPEAT) printf("[%6u] ev %s\n", now_ms, evn[ev]);
        uint8_t off_req = (ev == BTN_PWR_LONG) || (ev == BTN_PWR_SHORT && UI_IsLocked() && g_output_enabled);
        if ((ev == BTN_PWR_LONG || ev == BTN_PWR_SHORT) && g_hw_fault) { /* refused */ }
        else if (off_req) Output_Disable();
        else if (ev == BTN_PWR_SHORT && !UI_IsLocked()) {
            if (!g_output_enabled && UI_BlocksOutputOn()) printf("[%6u] ON refused by UI\n", now_ms);
            else if (g_output_enabled) Output_Disable(); else Output_Enable();
        } else UI_HandleButton(ev);
    }
    if (now_ms % 10 == 0) UI_ToolTick(&g_ina_reading);
in_deferred = 1;
    if (!UI_Busy()) Settings_ProcessDeferred();
    in_deferred = 0;
    if (now_ms % 33 == 0) UI_Update(&g_ina_reading, 25.0f, g_output_enabled);
}
static void run(uint32_t ms) { while (ms--) loop_1ms(); }
#define B_INC GPIO_PIN_13
#define B_DEC GPIO_PIN_14
#define B_SEL GPIO_PIN_12
#define B_PWR GPIO_PIN_15
static void down(uint16_t b) { btn_pins |= b; }
static void up(uint16_t b) { btn_pins &= (uint16_t)~b; }
static void tap(uint16_t b) { down(b); run(80); up(b); run(120); }
static void hold(uint16_t b, uint32_t ms) { down(b); run(ms); up(b); run(120); }
static void taps(uint16_t b, int n) { while (n--) tap(b); }

static void charger(int which)
{
    memset(caps, 0, sizeof(caps)); epr_on = 0;
    switch (which) {
    case 0: ncaps = 0; break;                                   /* nothing attached */
    case 1: caps[0] = FIX(5000, 3000); ncaps = 1; break;         /* 5 V only */
    case 2:                                                     /* fixed + PPS 3.3-11 (12 V is fixed-only) */
        caps[0] = FIX(5000, 3000); caps[1] = FIX(9000, 3000); caps[2] = FIX(12000, 3000);
        caps[3] = FIX(15000, 3000); caps[4] = FIX(20000, 3250); caps[5] = PPS(3300, 11000, 5000); ncaps = 6; break;
    case 3:                                                     /* fixed only */
        caps[0] = FIX(5000, 3000); caps[1] = FIX(9000, 3000); caps[2] = FIX(15000, 3000); caps[3] = FIX(20000, 5000); ncaps = 4; break;
    case 4:                                                     /* EPR: 11 slots, AVS 15-48 */
        caps[0] = FIX(5000, 3000); caps[1] = FIX(9000, 3000); caps[2] = FIX(15000, 3000); caps[3] = FIX(20000, 5000);
        caps[4] = PPS(3300, 21000, 5000); caps[7] = FIX(28000, 5000); caps[8] = FIX(36000, 5000); caps[9] = FIX(48000, 5000);
        caps[10] = AVS(15000, 48000, 240); ncaps = 11; epr_on = 1; break;
    case 5:                                                     /* 14 PDO words */
        for (int i = 0; i < 7; i++) caps[i] = FIX(5000 + 1000 * i, 3000);
        for (int i = 7; i < 13; i++) caps[i] = FIX(28000 + 2000 * (i - 7), 5000);
        caps[13] = AVS(15000, 48000, 140); ncaps = 14; epr_on = 1; break;
    }
    c_pos = ncaps ? 1 : 0; c_mv = 5000; c_ma = 3000; rq_active = 0; cc_ma = 0; rdy_wait = 0; vbus_mv = 5000;
}
static void contract(uint8_t pos, uint32_t mv, uint32_t ma) { c_pos = pos; c_mv = mv; c_ma = ma; vbus_mv = mv; rq_active = 0; rdy_wait = 0; trig_mv = mv; }
static int n_pass = 0, n_fail = 0;
static void expect(int cond, const char *what) { quiet = 0; printf("CHECK %-58s %s\n", what, cond ? "PASS" : "FAIL"); if (cond) n_pass++; else n_fail++; }
static uint16_t px(int x, int y) { return fb[x + y * W]; }
static void section(const char *s) { printf("\n===== %s =====\n", s); }
/* back to DSH from any tab (not from inside the settings menu): an edit that
 * is open times out first */
static void sync_home(void)
{
    uint8_t q = quiet; quiet = 1;
    run(10600);
    if (UI_IsLocked()) UI_SetLocked(0);
    for (int i = 0; i < 6 && UI_GetScreen() != UI_SCREEN_DASHBOARD; i++) tap(B_INC);
    run(2200); quiet = q;
}
static void go(UIScreen_t s) { for (int i = 0; i < 6 && UI_GetScreen() != s; i++) tap(B_INC); run(100); }

/* Random keys, chargers, faults and contract losses: looks for crashes,
 * drawing outside the panel, and requests no PDO can serve. */
static unsigned fuzz_seed = 12345; static long fuzz_steps = 20000;
static void fuzz(void)
{
    static const uint16_t keys[4] = { B_INC, B_DEC, B_SEL, B_PWR };
    unsigned seed = fuzz_seed;
    quiet = 2;
    section("fuzz");
    for (long it = 0; it < fuzz_steps; it++) {
        seed = seed * 1103515245u + 12345u; unsigned r = (seed >> 8) & 0xFFFF;
        seed = seed * 1103515245u + 12345u; unsigned r2 = (seed >> 8) & 0xFFFF;
        switch (r % 40) {
        case 0: charger((int)(r2 % 6)); if (ncaps && (r2 & 64)) { uint8_t p = (uint8_t)(1 + r2 % ncaps); if (caps[p - 1]) { int k = kind(caps[p - 1]); contract(p, k == 0 ? ((caps[p - 1] >> 10) & 0x3FF) * 50 : ((caps[p - 1] >> 8) & 0xFF) * 100 + 100, pmax(caps[p - 1], 20000)); } } break;
        case 1: if (r2 & 1) fault((uint8_t)(1 + r2 % 15)); break;
        case 2: c_pos = 0; break;
        case 3: pd_reject = (uint8_t)(r2 & 1); break;
        case 4: down(B_INC); down(B_DEC); run(200 + r2 % 1500); up(B_INC); up(B_DEC); break;
        case 5: autostart = (uint8_t)((r2 & 7) == 0); break;
        case 6: UI_SetLocked(0); break;
        case 7: timer_rem = (uint16_t)((r2 & 3) ? 0 : r2 % 4000); break;
        default: {
            uint16_t k = keys[r % 4];
            if (r2 & 1) { down(k); run(20 + r2 % 2500); up(k); }
            else { down(k); run(30 + r2 % 150); up(k); }
            run(20 + (r2 >> 3) % 400);
        } break;
        }
        run(1 + r2 % 60);
        n_scr[UI_GetScreen()]++; n_lock += UI_IsLocked();
    }
    quiet = 0;
    printf("fuzz: %lu requests; screen visits %lu %lu %lu %lu %lu %lu; locked %lu\n", n_rq, n_scr[0], n_scr[1], n_scr[2], n_scr[3], n_scr[4], n_scr[5], n_lock);
    printf("fuzz done at t=%u\n", now_ms);
}

#include "scenarios.inc"
#include "regress.inc"

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    g_hw_fault_p = &g_hw_fault;
    UG_Init(&gui, &dev); UG_FontSetHSpace(0); UG_FontSetVSpace(0);
    g_ina.hi2c = &hi2c;
    Settings_LoadDefaults();
    Buttons_Init();
    charger(2);
    UI_Init();
    run(200);
    const char *part = (argc > 1) ? argv[1] : "tour";
    if (!strcmp(part, "tour")) scenarios();
    else if (!strcmp(part, "regress")) regress();
    else { if (argc > 2) fuzz_seed = (unsigned)atoi(argv[2]); flash_chk = 1; fuzz(); }
    printf("%s %s: %d pass, %d fail, !-marks %lu\n", part, argc > 2 ? argv[2] : "", n_pass, n_fail, n_bang);
    return 0;
}
