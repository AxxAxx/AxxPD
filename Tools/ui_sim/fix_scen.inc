/* Fix-round scenarios: each reproduces one review finding. Built against the
 * pre-fix sources (-DOLD) the logic checks FAIL; against the fixed tree they
 * PASS. Shots f_* are for the visual / wording items. */
#define C_YELLOW 0xFF40
#define C_SELBG  0xEA01

static void chord(uint32_t ms) { down(B_DEC); run(60); down(B_INC); run(ms); up(B_DEC); up(B_INC); run(200); }
/* known state: carousel on HOME, unlocked, output off, given charger/contract */
static void fresh(int ch, uint8_t pos, uint32_t mv, uint32_t ma)
{
    quiet = 1;
    up(B_INC | B_DEC | B_SEL | B_PWR);
    pd_reject = 0; pd_delay = 80; pd_rdy_delay = 150; autostart = 0; timer_rem = 0;
    if (g_hw_fault) { run(100); tap(B_SEL); run(600); }
    if (UI_IsLocked()) UI_SetLocked(0);
    run(600); tap(B_SEL); run(450);     /* leave HOME once: -/+ target back on volts */
    sync_home();
    Output_Disable();
    charger(ch); contract(pos, mv, ma);
    run(3500);
    max_jump = 0;
    quiet = 0;
}

void fix_scenarios(void)
{
    unsigned long n, e;

    section("C1 chord undo must not restore a stale snapshot");
    fresh(2, 6, 11000, 5000); Output_Enable(); run(200);
    quiet = 1; down(B_DEC); run(4000); quiet = 0;
    printf("after 4 s of -: contract %u mV\n", c_mv);
    max_jump = 0;
    down(B_INC); run(150); up(B_INC); run(300); up(B_DEC); run(2500);
    printf("after brushing +: contract %u mV, biggest step %u mV\n", c_mv, max_jump);
    expect(max_jump <= 500, "C1 ramp down, brush +: no step > 0.5 V");
    expect(c_mv < 9000, "C1 the ramp is not undone");
    expect(!UI_IsLocked(), "C1 brushing + during a ramp does not lock");

    section("C1 fast - then + rollover is not a chord");
    fresh(2, 6, 9000, 5000);
    n = n_ev[BTN_CHORD_BEGIN];
    down(B_DEC); run(80); up(B_DEC); run(8); down(B_INC); run(80); up(B_INC); run(1200);
    expect(n_ev[BTN_CHORD_BEGIN] == n, "C1 rollover (+ lands in -'s release debounce): no chord");
    expect(c_mv == 9000, "C1 rollover: -0.1 then +0.1 = back at 9.0 V");

    section("C1 a real chord still locks and undoes the first step");
    fresh(2, 6, 9000, 5000);
    n = n_rq;
    chord(1200);
    expect(UI_IsLocked(), "C1 - then + held 1 s locks");
    expect(n_rq == n && c_mv == 9000, "C1 chord's first step never reached the charger");
    chord(1200); run(2300);
    expect(!UI_IsLocked(), "C1 chord again unlocks");

    section("I1 rejected request: trigger re-pinned to the contract");
    fresh(3, 1, 5000, 3000);
    pd_reject = 1; n = n_repin;
    tap(B_INC); hold(B_SEL, 800); run(4000);
    shot("f_i1_rejected");
    expect(n_repin == n + 1, "I1 reject -> DPM trigger re-pinned");
    pd_reject = 0;

    section("I2 short suppression for live steps");
    fresh(2, 6, 9000, 5000); Output_Enable(); run(200);
    tap(B_INC); run(700);
    expect(last_sup == 80, "I2 PPS live step: 80 ms window");
    fresh(4, 11, 20000, 5000); Output_Enable(); run(200);
    tap(B_INC); run(700);
    expect(last_sup == 100, "I2 AVS live step: 100 ms window");

    section("I3 LIM shown == LIM armed");
    fresh(2, 6, 9000, 1000);            /* PPS restored at 1 A, nothing armed */
    run(500); shot("f_i3_pps_restored_1a");
    expect(cc_ma == 1000, "I3 PPS contract below max: limit is armed");
    fresh(2, 2, 9000, 3000);            /* Fixed, no limit */
    shot("f_i3_fixed_lim_max");
    expect(cc_ma == 0, "I3 Fixed without a limit: nothing armed (LIM reads max)");
    hold(B_SEL, 800); tap(B_DEC); run(600); shot("f_i3_fixed_lim_2_95");
    expect(cc_ma == 2950, "I3 Fixed: first - from max arms 2.95 A");
    hold(B_SEL, 800); run(2000);

    section("I4 LIST: a hold acts on the row it started on, or not at all");
    fresh(2, 1, 5000, 3000);
    tap(B_SEL); tap(B_INC); run(100);   /* LIST, cursor on 2: FIX 9 V */
    n = n_rq;
    down(B_SEL); run(300); down(B_INC); run(60); up(B_INC); run(500); up(B_SEL); run(400);
    expect(n_rq == n, "I4 cursor moved during the hold: nothing requested");
    expect(UI_GetScreen() == UI_SCREEN_LIST, "I4 still on LIST");
    tap(B_DEC); run(9500);              /* back on 9 V; idle almost 10 s */
    n = n_rq;
    down(B_SEL); run(800); up(B_SEL); run(600);     /* the hold spans the 10 s mark */
    expect(n_rq == n + 1 && rq_mv == 9000, "I4 no re-seed under a hold: the held row (9 V) is used");
    run(4000);

    section("M1 no ON into an unsent / in-flight step; sent steps capped at 0.5 V");
    fresh(2, 6, 9000, 5000);
    pd_delay = 600;
    tap(B_INC); run(100);               /* 9.1 V sent, not accepted yet */
    tap(B_PWR); run(50);
    expect(!g_output_enabled, "M1 ON refused while a live step is in flight");
    run(1500); tap(B_PWR); run(100);
    expect(g_output_enabled, "M1 ON works once the step has landed");
    fresh(2, 6, 5000, 5000); Output_Enable(); run(200);
    pd_delay = 1500;                    /* source stalls: requests time out in the UI */
    quiet = 1; down(B_INC); run(1300); up(B_INC); quiet = 0; run(200);
    pd_delay = 80; run(6000);
    printf("stalled ramp: contract %u mV, biggest step %u mV\n", c_mv, max_jump);
    expect(max_jump <= 500, "M1 output on, stalled request: no sent step > 0.5 V");
    Output_Disable(); run(300);
    autostart = 1; run(100); hold(B_SEL, 800); run(100); shot("f_m1_autostart_hold");
    expect(autostart == 0, "M1 SELECT hold during the autostart countdown aborts it");
    run(2500);

    section("M2 deferred last-V/I write stays out of key holds and PD exchanges");
    fresh(2, 6, 9000, 5000);
    flash_chk = 1; n = n_bang;
    tap(B_INC); run(2000);              /* live step done; its save is queued, due ~2 s later */
    down(B_SEL); run(4000); up(B_SEL); run(600);    /* a key is down when it comes due */
    hold(B_SEL, 800); run(3000);        /* (the long hold switched the target: switch back) */
    expect(n_bang == n, "M2 no flash erase with a key down / request in flight");
    flash_chk = 0;

    section("M3 one writer for last V/I: OFF costs no extra erase");
    fresh(3, 2, 9000, 3000);
    hold(B_SEL, 800); taps(B_DEC, 3); run(600); hold(B_SEL, 800);    /* LIM 2.85 A on Fixed */
    run(5000);
    Output_Enable(); run(500);
    e = n_erase;
    quiet = 1; Output_Disable(); run(3500); quiet = 0;
    expect(n_erase == e, "M3 OFF after a limit change: no second flash erase");

    section("M4 chord's first key undone on GRAPH / LIST / Settings");
    fresh(2, 6, 9000, 5000);
    taps(B_SEL, 2); run(100);
    n = Settings_GetGraphWindow();
    chord(1200); chord(1200); run(2300);
    expect(Settings_GetGraphWindow() == n, "M4 GRAPH: lock chord leaves the window alone");
    tap(B_INC); run(700); shot("f_m4_graph_window_msg");
    expect(Settings_GetGraphWindow() != n, "M4 GRAPH: a plain + still changes the window");
    tap(B_DEC); run(700);

    section("M5 lock chord inside Settings goes back to HOME");
    fresh(2, 6, 9000, 5000);
    taps(B_SEL, 4); hold(B_SEL, 800); tap(B_SEL); run(100);     /* Settings > Mode */
    chord(1200); run(100); shot("f_m5_locked_from_settings");
    expect(UI_IsLocked() && UI_GetScreen() == UI_SCREEN_DASHBOARD, "M5 locked from Settings: on HOME");
    chord(1200); run(2300);

    section("M6 stuck key: repeats do not restart after 327 s");
    fresh(2, 6, 5000, 5000);
    quiet = 1; down(B_INC); run(20000); n = n_ev[BTN_INC_REPEAT]; run(330000);
    e = n_ev[BTN_INC_REPEAT]; up(B_INC); run(3000); quiet = 0;
    expect(e == n, "M6 no repeats between 20 s and 350 s of a stuck key");

    section("M7 lost SELECT release: no hold fill under - / +");
    fresh(2, 6, 5000, 5000);
    quiet = 1;
    down(B_INC);
    for (int i = 0; i < 1500; i++) { now_ms++; if (now_ms % 5 == 0) Buttons_Tick(); if (i == 900) down(B_SEL); if (i == 1000) up(B_SEL); }
    run(50); up(B_INC); run(300); down(B_DEC); run(300); quiet = 0;
    shot("f_m7_dec_held_after_lost_release");
    expect(px(HOLD_X_PX + 3, 144) != C_SELBG, "M7 no fill while only - is down");
    up(B_DEC); run(3000);

    section("M8 Applied / ON only after PS_RDY");
    fresh(3, 1, 5000, 3000);
    pd_rdy_delay = 1200;
    tap(B_INC); hold(B_SEL, 800); run(100);     /* applied ~400 ms ago: accepted, no PS_RDY yet */
    shot("f_m8_still_negotiating");
    tap(B_PWR); run(50);
    expect(!g_output_enabled, "M8 ON refused between Accept and PS_RDY");
    run(1500); shot("f_m8_applied"); tap(B_PWR); run(100);
    expect(g_output_enabled, "M8 ON works after PS_RDY");

    section("M9 numeric edit accelerates");
    fresh(2, 6, 9000, 5000);
    taps(B_SEL, 4); hold(B_SEL, 800); taps(B_INC, 3); tap(B_SEL); taps(B_INC, 4); run(100);
    shot("f_m9_on_ah_limit"); tap(B_SEL); run(100); shot("f_edit_bar_yellow");
    quiet = 1; down(B_INC); run(4000); up(B_INC); quiet = 0; run(200); shot("f_m9_ah_after_4s");
    tap(B_SEL); run(100);
    printf("Ah limit after a 4 s hold: %u mAh\n", (unsigned)Settings_GetAhLimitMah());
    expect(Settings_GetAhLimitMah() >= 10000, "M9 4 s hold reaches >= 10 Ah");
    hold(B_SEL, 800); run(100); shot("f_settings_groups_title"); hold(B_SEL, 800); run(300);

    section("M10 a warning cannot be dismissed in its first 2 s");
    fresh(2, 6, 9000, 5000);
    UI_FlashMessage("PD voltage changed-OFF", 6000); run(500);
    tap(B_INC); run(100); shot("f_m10_warning_survives_key");
    expect(px(2, 150) == C_YELLOW, "M10 key at 0.5 s: warning still shown");
    run(2000); tap(B_DEC); run(100);
    expect(px(2, 150) != C_YELLOW, "M10 key after 2 s: dismissed");
    run(2500);

    section("visual / wording shots");
    fresh(2, 6, 9000, 5000);
    taps(B_SEL, 4); hold(B_SEL, 800); taps(B_INC, 4); tap(B_SEL); run(100); shot("f_v8_tools_menu");
    tap(B_SEL); run(100); shot("f_v8_charger_info"); hold(B_SEL, 800);
    tap(B_INC); tap(B_SEL); run(100); shot("f_v1_selftest_dialog");
    tap(B_SEL); run(100);               /* NO */
    hold(B_SEL, 800); taps(B_INC, 2); tap(B_SEL); run(100); shot("f_w_system_rows");
    hold(B_SEL, 800); taps(B_DEC, 3); tap(B_SEL); run(100); shot("f_w_protection_opp_off");
    hold(B_SEL, 800); hold(B_SEL, 800); run(300);
    fresh(2, 6, 9000, 5000);
    tap(B_SEL); run(100); shot("f_v4_list_rows"); taps(B_SEL, 2); run(100); shot("f_v2_stats");
    taps(B_SEL, 1); run(100); shot("f_v5_set_preview"); tap(B_SEL);
    fresh(2, 6, 9000, 5000); Output_Enable(); run(300);
    quiet = 1; down(B_INC); run(3500); up(B_INC); quiet = 0; run(100); shot("f_w_edge_hint");
    run(2500); tap(B_INC); run(100); shot("f_v3_pending_box_output_goes_off");
    down(B_SEL); run(330); shot("f_v6_fill_a"); run(100); shot("f_v6_fill_b"); run(100); shot("f_v6_fill_c"); up(B_SEL); run(100);
    tap(B_SEL); run(300); tap(B_SEL); run(2500);    /* cancel */
    fault(FAULT_INA228_OCP); run(200); shot("f_w_fault_overcurrent"); tap(B_SEL); run(600);
    fault(FAULT_THERMAL); run(200); shot("f_w_fault_thermal"); tap(B_SEL); run(600);
    fresh(0, 0, 0, 0); shot("f_w_no_charger_home");
    UI_SetLocked(1); run(200); shot("f_v7_padlock"); UI_SetLocked(0); run(200);
    fresh(2, 6, 9000, 5000); taps(B_SEL, 2); run(100); shot("f_w_graph_bar"); tap(B_SEL); run(300);
    fresh(2, 6, 9000, 5000);
}
