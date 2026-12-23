/* One check per finding of the earlier review rounds that still applies. */
static void regress(void)
{
    unsigned long n, e, p;

    section("chord");
    fresh(2, 6, 9000, 5000);
    tap(B_SEL); taps(B_INC, 2); chord(300); n = n_rq; run(300);
    hold(B_SEL, 800); run(800);
    expect(c_mv == 9200, "short chord while changing takes back only its own step");
    fresh(2, 6, 9000, 5000);
    n = n_ev[BTN_CHORD_BEGIN];
    down(B_DEC); run(80); up(B_DEC); run(8); down(B_INC); run(80); up(B_INC); run(1200);
    expect(n_ev[BTN_CHORD_BEGIN] == n && UI_GetScreen() == UI_SCREEN_DASHBOARD, "fast - then + is not a chord");
    tap(B_SEL); quiet = 1; down(B_DEC); run(3000); down(B_INC); run(150); up(B_INC); run(300); up(B_DEC); quiet = 0;
    hold(B_SEL, 800); run(800);
    expect(c_mv < 8000 && !UI_IsLocked(), "brushing + during a held - does not undo it or lock");
    fresh(2, 6, 9000, 5000); n = n_rq;
    tap(B_SEL); tap(B_INC); chord(1200); run(3000);
    expect(UI_IsLocked() && n_rq == n, "locking drops the change"); UI_SetLocked(0);
    open_group(0); chord(1200); run(100); shot("r_locked_from_settings");
    expect(UI_IsLocked() && UI_GetScreen() == UI_SCREEN_DASHBOARD, "locked from Settings: on DSH");

    section("rejects");
    fresh(3, 1, 5000, 3000); pd_reject = 1; p = n_repin;
    tap(B_SEL); tap(B_INC); hold(B_SEL, 800); run(3500); shot("r_rejected");
    expect(n_repin == p + 1 && px(2, 150) == C_RED, "rejected jump: re-pinned, red message");
    fresh(2, 6, 9000, 5000); Output_Enable(); run(200); pd_reject = 1; p = n_repin;
    tap(B_SEL); taps(B_INC, 8); hold(B_SEL, 800);
    tap(B_PWR); run(50); tap(B_PWR); run(100);
    expect(!g_output_enabled, "ON refused while a step is unresolved");
    run(2000); shot("r_step_rejected");
    expect(px(2, 150) == C_RED && n_repin == p + 1 && !UI_Busy(), "rejected step: given up, re-pinned once");
    n = n_rq; run(8000); expect(n_rq == n, "nothing more is requested after a reject");

    section("faults and contract loss");
    fresh(3, 1, 5000, 3000); pd_delay = 1500; p = n_repin;
    tap(B_SEL); tap(B_INC); hold(B_SEL, 800);
    fault(FAULT_INA228_OCP); run(100); shot("r_fault");
    expect(n_repin == p + 1, "fault while negotiating takes the request back");
    expect(px(2, 150) != C_YELLOW, "the fault screen shows tap: clear, not Negotiating");
    tap(B_SEL); run(450); tap(B_PWR); run(100); expect(!g_output_enabled, "ON refused until settled");
    run(3000); expect(c_mv == 5000, "the aborted request did not stick");
    fresh(2, 6, 10000, 5000); Output_Enable(); run(200);
    tap(B_SEL); quiet = 1; down(B_DEC); run(3000); up(B_DEC); quiet = 0; hold(B_SEL, 800); run(400);
    fault(FAULT_THERMAL); run(300); shot("r_fault_in_ramp"); n = n_rq; tap(B_SEL); run(5000); shot("r_fault_in_ramp_after");
    expect(n_rq == n && px(2, 150) != C_YELLOW, "fault ends a ramp and its message");
    fresh(2, 3, 12000, 3000); n = n_rq;
    tap(B_SEL); tap(B_INC); down(B_SEL); run(300); fault(FAULT_INA228_OCP); run(600); up(B_SEL); run(200);
    expect(UI_FaultActive() && n_rq == n, "a hold cut by a fault neither applies nor clears it");
    fresh(2, 3, 12000, 3000); n = n_rq;
    tap(B_SEL); tap(B_INC); down(B_SEL); run(300); c_pos = 0; run(500); up(B_SEL); run(100); shot("r_charger_reset");
    expect(n_rq == n && !EDITING(), "contract loss drops the change");
    fresh(2, 6, 10000, 5000); Output_Enable(); run(200);
    tap(B_SEL); quiet = 1; down(B_DEC); run(3000); up(B_DEC); quiet = 0; hold(B_SEL, 800); run(400);
    c_pos = 0; run(300); n = n_rq; run(3000); shot("r_loss_in_ramp"); expect(n_rq == n && px(2, 150) != C_YELLOW, "contract loss ends a ramp and its message");

    section("lists: a hold acts on the row it started on, or not at all");
    fresh(2, 1, 5000, 3000); go(UI_SCREEN_PDOS); tap(B_SEL); tap(B_INC); n = n_rq;
    down(B_SEL); run(300); down(B_INC); run(60); up(B_INC); run(500); up(B_SEL); run(400);
    expect(n_rq == n, "cursor moved during the hold: nothing requested");
    tap(B_DEC); run(9500); down(B_SEL); run(900); up(B_SEL); run(600);
    expect(n_rq == n + 1 && rq_mv == 9000, "hold across the 10 s mark still counts");
    fresh(2, 1, 5000, 3000); tap(B_SEL); down(B_SEL); run(5000); up(B_SEL); run(300);
    expect(!EDITING(), "one long hold does one thing");

    section("protection windows, limits, readiness");
    fresh(2, 6, 9000, 5000); Output_Enable(); run(200); tap(B_SEL); tap(B_INC); hold(B_SEL, 800); run(500);
    expect(last_sup == 80, "PPS step: 80 ms window");
    fresh(4, 11, 20000, 5000); Output_Enable(); run(200); tap(B_SEL); tap(B_INC); hold(B_SEL, 800); run(500);
    expect(last_sup == 100, "AVS step: 100 ms window");
    fresh(2, 6, 9000, 1000); run(500); expect(cc_ma == 1000, "restored PPS current is armed");
    fresh(2, 1, 5000, 3000); cli_req(6, 9000, 1000); run(1500); expect(cc_ma == 0, "CLI contract is left alone");
    fresh(3, 1, 5000, 3000); pd_rdy_delay = 1200; tap(B_SEL); tap(B_INC); hold(B_SEL, 800); run(100); tap(B_PWR); run(50);
    expect(!g_output_enabled, "ON refused between Accept and PS_RDY"); run(1500); tap(B_PWR); run(100); expect(g_output_enabled, "ON works after PS_RDY");
    fresh(4, 1, 5000, 3000); vbus_drop = 4900; p = n_repin; go(UI_SCREEN_PDOS); tap(B_SEL); taps(B_INC, 4); hold(B_SEL, 800); run(3300); shot("r_vbus_off_target");
    expect(c_mv == 28000 && n_repin == p && px(2, 150) == C_YELLOW, "applied but VBUS off target: warning, no reject");
    fresh(3, 1, 5000, 3000); pd_reject = 1; p = n_repin; tap(B_SEL); tap(B_INC); hold(B_SEL, 800); pd_reject = 0; pd_delay = 3500; cli_req(3, 15000, 0); run(6000);
    expect(n_repin == p && c_mv == 15000, "no re-pin over a newer CLI request");

    section("review 2026-12-23: a ramp and somebody else's request");
    for (int ph = 0; ph < 6; ph++) {
        fresh(4, 5, 9000, 5000); pd_delay = 20; pd_rdy_delay = 40; Output_Enable(); run(200);
        tap(B_SEL); quiet = 1; down(B_INC); run(3800); up(B_INC); quiet = 0; hold(B_SEL, 800); run(700 + 45 * ph);
        cli_req(1, 5000, 0); run(6000);
        expect(c_mv == 5000 && !UI_Busy(), "a CLI request ends the ramp (EPR)");
    }
    for (int ph = 0; ph < 6; ph++) {
        fresh(2, 6, 5000, 5000); pd_delay = 20; pd_rdy_delay = 40; Output_Enable(); run(200);
        tap(B_SEL); quiet = 1; down(B_INC); run(2500); up(B_INC); quiet = 0; hold(B_SEL, 800); run(300 + 45 * ph);
        cli_req(5, 20000, 0); run(4000); n = n_rq; Output_Disable(); run(3000);
        expect(c_mv == 20000 && n_rq == n && !UI_Busy(), "a CLI jump out of the range ends the ramp");
    }
    fresh(2, 6, 5000, 5000); Output_Enable(); run(200);
    tap(B_SEL); quiet = 1; down(B_INC); run(2500); up(B_INC); quiet = 0; hold(B_SEL, 800);
    open_group(4); tap(B_INC); tap(B_SEL); hold(B_SEL, 800); run(3000); shot("r_selftest_running");
    n = n_rq; tap(B_SEL); run(3000);
    expect(!g_output_enabled && c_mv == 5000 && !UI_Busy(), "self-test after a ramp: a tap stops it, output off, 5 V");
    leave_menu(1, 4); tap(B_INC);

    section("review 2026-12-23: limits, stale snapshot, 100 mV, current reject");
    fresh(5, 14, 48000, 2900); Output_Enable(); run(200);
    tap(B_SEL); quiet = 1; down(B_DEC); run(5000); up(B_DEC); quiet = 0; tap(B_SEL);
    taps(B_DEC, 3); hold(B_SEL, 800); run(30000);
    printf("AVS limit: contract %u mV %u mA, armed %u mA\n", c_mv, c_ma, cc_ma); shot("r_avs_limit");
    expect(cc_ma != 0 && c_ma == cc_ma, "the chosen limit survives a ramp");
    fresh(4, 5, 21000, 5000); tap(B_SEL); taps(B_INC, 10); tap(B_SEL); tap(B_SEL); run(1700);
    charger(2); contract(6, 9000, 5000); run(3500); n = n_rq;
    down(B_INC); run(60); down(B_SEL); run(60); up(B_SEL); run(60); down(B_DEC); run(100); up(B_INC | B_DEC); run(200); shot("r_stale_chord");
    hold(B_SEL, 800); run(500);
    expect(n_rq == n && c_mv == 9000, "a chord after a tap restores nothing stale");
    fresh(4, 5, 20560, 5000); Output_Enable(); run(200);
    tap(B_SEL); quiet = 1; down(B_INC); run(2500); up(B_INC); quiet = 0; hold(B_SEL, 800); run(20000);
    printf("PPS to AVS: %u mV\n", c_mv); expect(c_mv > 23000, "PPS to AVS ramp from an odd voltage gets there");
    fresh(2, 6, 9000, 5000); Output_Enable(); run(200); pd_reject = 1;
    tap(B_SEL); tap(B_SEL); taps(B_DEC, 4); hold(B_SEL, 800); run(1800); shot("r_current_reject");
    expect(px(2, 150) == C_RED && cc_ma == 0, "a rejected current says so and is not left armed");

    section("graph time scale, also with a slow main loop");
    fresh(2, 6, 9000, 5000); Output_Enable(); go(UI_SCREEN_GRAPH);
    { static const uint32_t lm[] = { 1, 21, 45, 100 }, full[] = { 5000, 10000, 30000, 60000 }; uint32_t was = Settings_GetGraphWindow();
      for (int w = 0; w < 4; w++) for (int k = 0; k < 4; k++) {
          Settings_SetNumericValue(MI_GRAPH_WINDOW, w); loop_ms = lm[k];
          Output_Enable(); run(full[w] + 500); Output_Disable(); run(full[w] * 2 / 5);     /* 2 divisions = 96 px ago */
          int x = 280; while (x > 41 && px(x, 67) != RGB(255, 234, 0)) x--;
          char t[64]; snprintf(t, sizeof(t), "%2u s, loop %3u ms: 2 divisions = %.2f s", full[w] / 1000, lm[k], (280 - x) * full[w] / 240000.0);
          expect(abs(280 - x - 96) <= 4 + (int)(lm[k] / 21), t);
      }
      loop_ms = 1; Settings_SetNumericValue(MI_GRAPH_WINDOW, was); }

    section("settings bar: first row of a group is not Back");
    { static uint16_t b0[W * 30]; fresh(2, 6, 9000, 5000); open_group(0); shot("r_mode_row0"); memcpy(b0, &fb[142 * W], sizeof(b0));
      tap(B_INC); run(100); shot("r_mode_row1"); expect(!memcmp(b0, &fb[142 * W], sizeof(b0)), "Mode: row 1 says the same as row 2 (CHANGE)");
      taps(B_DEC, 2); run(100); shot("r_mode_back"); expect(memcmp(b0, &fb[142 * W], sizeof(b0)) != 0, "Back row says something else"); }
    tap(B_SEL); tap(B_DEC); tap(B_SEL); run(100); tap(B_INC);

    section("flash writes, stuck and lost keys, warnings");
    fresh(2, 6, 9000, 5000); flash_chk = 1; n = n_bang; tap(B_SEL); tap(B_INC); hold(B_SEL, 800); run(1500); down(B_SEL); run(4000); up(B_SEL); run(3000);
    expect(n_bang == n, "no flash erase with a key down / request in flight"); flash_chk = 0;
    fresh(3, 2, 9000, 3000); tap(B_SEL); tap(B_SEL); taps(B_DEC, 3); hold(B_SEL, 800); run(5000); Output_Enable(); run(500); e = n_erase; Output_Disable(); run(3500);
    expect(n_erase == e, "OFF after a limit change: no second erase");
    fresh(2, 6, 5000, 5000); tap(B_SEL); quiet = 1; down(B_INC); run(20000); n = n_ev[BTN_INC_REPEAT]; run(330000); e = n_ev[BTN_INC_REPEAT]; up(B_INC); run(3000);
    expect(e == n, "stuck key: no repeats after 20 s");
    fresh(2, 6, 9000, 5000); UI_FlashMessage("PD voltage changed-OFF", 6000); run(500); tap(B_INC); run(100);
    expect(px(2, 150) == C_YELLOW, "a warning survives a key in its first 2 s"); run(2000); tap(B_DEC); run(100); expect(px(2, 150) != C_YELLOW, "and goes with a key after that");
    open_group(3); taps(B_INC, 4); tap(B_SEL); quiet = 1; down(B_INC); run(4000); up(B_INC); quiet = 0; hold(B_SEL, 800); run(100); shot("r_ah_4s");
    expect(Settings_GetAhLimitMah() >= 10000, "numeric edit accelerates"); run(1000); leave_menu(4, 3); tap(B_INC);
    fresh(2, 6, 9000, 5000);
}
