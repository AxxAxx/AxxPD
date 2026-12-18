void scenarios(void)
{
    /* ---------- 1. screens (charger 2: fixed 5/9/12/15/20 + PPS 3.3-11) ---------- */
    section("screens");
    contract(6, 9000, 5000);            /* PPS 9.0 V */
    Output_Enable();
    run(300); shot("01_home_pps_on");
    hold(B_SEL, 800); run(100); shot("02_home_target_amps");
    hold(B_SEL, 800); run(100);
    tap(B_SEL); run(100); shot("03_list");
    tap(B_DEC); run(100); shot("04_list_cursor_up");
    taps(B_DEC, 5); run(100); shot("05_list_preset_empty");
    tap(B_SEL); run(100); shot("06_graph");
    tap(B_INC); run(100); shot("07_graph_window_msg");
    run(1600);
    tap(B_SEL); run(100); shot("08_stats");
    tap(B_SEL); run(100); shot("09_set_preview");
    tap(B_SEL); run(100); shot("10_home_again");

    /* ---------- 2. live ramp with the output on through the PPS edge into fixed 12 V ---------- */
    section("live ramp to the PPS edge, then pending 12 V, apply");
    quiet = 1;
    down(B_INC); run(3500); shot("11_ramp_edge_hint"); up(B_INC); run(300);
    quiet = 0;
    shot("12_ramp_at_11v");
    run(2500);
    tap(B_INC); run(100); shot("13_pending_12v_output_on");
    tap(B_PWR); run(50);                 /* OFF works while pending */
    tap(B_PWR); run(100); shot("14_on_refused");
    run(2100);
    tap(B_SEL); run(60); shot("15_first_tap_hint_nudge");
    run(2200); shot("16_hint_gone");
    Output_Enable(); run(100);
    down(B_SEL); run(400); shot("17_hold_fill_mid"); run(300); shot("18_after_apply_negotiating"); run(300); up(B_SEL);
    run(200); shot("19_output_off_press_on");
    tap(B_PWR); run(200); shot("20_on_at_12v");

    /* ---------- 3. pending, second tap cancels; pending timeout ---------- */
    section("pending cancel + timeout");
    tap(B_INC); run(100);                /* 12 -> 15 fixed: pending */
    shot("21_pending_15");
    tap(B_SEL); run(300); tap(B_SEL); run(100); shot("22_cancelled");
    run(1600);
    tap(B_DEC); run(100);                /* 12 -> 11.0 (PPS edge): pending (gap) */
    shot("23_pending_11_gap");
    run(10300); shot("24_timeout_cancelled");
    run(1600);

    /* ---------- 4. chord: - first, then + ---------- */
    section("chord - then +");
    contract(6, 9000, 5000); run(100);
    down(B_DEC); run(60); down(B_INC); run(300); shot("25_chord_begin_restored"); run(900); shot("26_locked");
    up(B_DEC); up(B_INC); run(300);
    tap(B_INC); run(100); shot("27_locked_hint");
    tap(B_SEL); run(100);
    tap(B_PWR); run(100);                /* locked + ON: OFF only */
    run(2200); shot("28_locked_idle");
    down(B_DEC); run(60); down(B_INC); run(1200); up(B_DEC); up(B_INC); run(200); shot("29_unlocked");
    run(2100);

    /* ---------- 5. contract loss while pending ---------- */
    section("pending then contract loss");
    contract(3, 12000, 3000); run(100);
    tap(B_INC); run(100);                /* pending 15 */
    down(B_SEL); run(300);
    c_pos = 0; run(400); up(B_SEL); run(100); shot("30_cancelled_charger_reset");
    contract(3, 12000, 3000); run(3200);

    /* ---------- 6. fault during a hold ---------- */
    section("fault during a hold");
    tap(B_INC); run(100);                /* pending 15 */
    down(B_SEL); run(300); fault(FAULT_INA228_OCP); run(500); shot("31_fault_overlay"); up(B_SEL); run(200);
    shot("32_fault_still_there_after_release");
    tap(B_SEL); run(600); shot("33_fault_acked_home");

    /* ---------- 7. LIST ---------- */
    section("LIST: fixed 20 V with output on");
    sync_home();
    Output_Enable(); run(100);
    tap(B_SEL); run(100); shot("34a_list_seeded_on_12v");
    taps(B_INC, 2); run(100); shot("34_list_on_20v");
    hold(B_SEL, 800); run(400); shot("35_after_use20");
    run(4200);

    section("LIST: preset P1 (default 5V 3A) with output on, then save P2");
    tap(B_PWR); run(200);
    tap(B_SEL); run(100);                 /* LIST, cursor on 5: FIX 20 V = row 9 */
    taps(B_DEC, 9); run(100); shot("36_list_on_p1");
    hold(B_SEL, 800); run(400); shot("37_after_use_p1");
    run(4200);
    hold(B_SEL, 800);                     /* target amps */
    taps(B_DEC, 4); run(600); shot("37b_lim_2_80_on_fixed_5v");
    hold(B_SEL, 800); run(1800);
    tap(B_SEL); run(100);                 /* LIST, seeded on 1: FIX 5 V = row 5 */
    taps(B_DEC, 4); run(100); shot("38_list_on_p2_empty");
    hold(B_SEL, 800); run(200); shot("38b_saved_p2");
    run(2100);

    section("LIST: PPS row with output on (clamp 5.0 V into 3.3-11: no change -> stays on)");
    tap(B_PWR); run(200);
    taps(B_DEC, 2); run(100); shot("38c_wrapped_to_pps_row");   /* row 1 -> 0 -> wraps to last = PPS */
    hold(B_SEL, 800); run(400); shot("39_after_use_pps");
    run(2500);
    quiet = 1; down(B_DEC); run(2500); up(B_DEC); quiet = 0; run(400); shot("39b_ramp_down_with_limit");
    run(2000);
    Output_Disable(); run(100);

    /* ---------- 8. settings ---------- */
    section("settings");
    sync_home();
    taps(B_SEL, 4); run(100);
    hold(B_SEL, 800); run(100); shot("40_settings_groups");
    tap(B_PWR); run(200); shot("40b_output_on_inside_settings"); tap(B_PWR); run(100);
    taps(B_INC, 3); tap(B_SEL); run(100); shot("41_protection");
    tap(B_SEL); run(100); shot("42_ocp_edit");
    taps(B_DEC, 5); run(100); shot("43_ocp_edit_5_down");
    hold(B_SEL, 800); run(100); shot("44_edit_cancelled");
    tap(B_SEL); taps(B_DEC, 3); tap(B_SEL); run(100); shot("45_ocp_committed");
    taps(B_INC, 6); run(100); shot("46_scrolled");
    hold(B_SEL, 800); run(100);
    taps(B_INC, 3); tap(B_SEL); run(100); shot("47_system");
    taps(B_INC, 2); tap(B_SEL); run(100); shot("48_confirm_defaults");
    tap(B_SEL); run(100); shot("49_confirm_no");
    tap(B_SEL); run(100);
    down(B_SEL); run(350); shot("50_confirm_hold_fill"); run(400); up(B_SEL); run(200); shot("51_defaults_loaded");
    run(2100);
    tap(B_DEC); run(100); tap(B_SEL); run(100); shot("51b_version_msg");
    run(3100);
    taps(B_INC, 2); tap(B_SEL); run(100); shot("51c_confirm_clear_presets");
    hold(B_SEL, 800); run(200); shot("51d_presets_cleared");
    run(2100);
    hold(B_SEL, 800); taps(B_DEC, 1); tap(B_SEL); run(100); shot("51e_tools");   /* groups: System -> Calibration? see shot */
    hold(B_SEL, 800); taps(B_DEC, 1); tap(B_SEL); tap(B_SEL); run(100); shot("51f_charger_info");
    tap(B_INC); tap(B_INC); run(100); shot("51g_charger_info_scrolled");
    hold(B_SEL, 800); run(100); tap(B_INC); tap(B_SEL); run(100); shot("51h_selftest_dialog");
    tap(B_SEL); run(100); shot("51i_back_in_tools");
    hold(B_SEL, 800); taps(B_INC, 2); tap(B_SEL); run(100); shot("51j_system_again");
    tap(B_SEL); run(100); shot("52_locked_now_home");
    tap(B_SEL); run(2300);
    down(B_DEC); run(60); down(B_INC); run(1200); up(B_DEC); up(B_INC); run(2300);

    /* ---------- 9. stats reset: the hold that opens the dialog must not also confirm it ---------- */
    section("stats reset dialog");
    sync_home();
    taps(B_SEL, 3); run(100);
    down(B_SEL); run(2500); shot("53_stats_dialog_held_through"); up(B_SEL); run(200);
    run(10200); shot("54_dialog_timed_out");
    hold(B_SEL, 800); run(100); hold(B_SEL, 800); run(100); shot("55_stats_reset_done");
    run(2100);

    /* ---------- 10. other chargers ---------- */
    section("no charger");
    sync_home();
    charger(0); run(200); shot("60_home_no_charger");
    tap(B_INC); run(100); shot("61_no_charger_msg");
    run(2100); tap(B_SEL); run(100); shot("62_list_no_charger");
    hold(B_SEL, 800); run(100); shot("63_save_no_charger");
    run(2100);

    section("5 V only");
    sync_home();
    charger(1); run(200);
    tap(B_INC); run(100); shot("64_single_pdo_max");
    run(2100); tap(B_SEL); run(100); shot("65_list_single");

    section("fixed only");
    sync_home();
    charger(3); run(200);
    tap(B_INC); run(100); shot("66_fixed_only_pending_9");
    down(B_INC); run(1500); up(B_INC); run(100); shot("67_fixed_only_repeat_does_not_move");
    tap(B_INC); run(100); shot("67b_pending_15");
    tap(B_DEC); tap(B_DEC); run(100); shot("67c_back_to_5_clears_pending");
    tap(B_INC); hold(B_SEL, 800); run(500); shot("68_fixed_applied_9");
    run(2100);
    hold(B_SEL, 800); run(100);          /* target amps */
    taps(B_DEC, 3); run(400); shot("69_fixed_lim_2_85");
    taps(B_INC, 5); run(400); shot("69b_fixed_lim_back_to_max");
    hold(B_SEL, 800); run(2000);

    section("EPR 11 slots");
    sync_home();
    charger(4); contract(4, 20000, 5000); run(200);
    tap(B_SEL); run(100); shot("70_list_epr");
    taps(B_INC, 5); run(100); shot("71_list_epr_avs_row");
    hold(B_SEL, 800); run(500); shot("72_use_avs_row");
    run(2500);
    quiet = 1; down(B_INC); run(8000); up(B_INC); quiet = 0; run(400); shot("73_avs_ramp_output_off");
    run(2000);
    Output_Enable(); run(100);
    quiet = 1; down(B_DEC); run(5000); up(B_DEC); quiet = 0; run(400); shot("73b_avs_ramp_down_output_on");
    run(2000); Output_Disable();

    section("14 PDO words");
    sync_home();
    charger(5); run(200);
    tap(B_SEL); run(100); taps(B_DEC, 6); run(100); shot("74_list_14_wrap_to_last");
    taps(B_DEC, 3); run(100); shot("74b_list_14_up");

    section("timer + autostart + status bar");
    sync_home();
    charger(2); contract(6, 9000, 5000); timer_rem = 1000; Output_Enable(); run(200); shot("80_timer_1000");
    timer_rem = 999; run(100); shot("81_timer_999");
    timer_rem = 0; run(100); shot("82_timer_gone");
    Output_Disable(); autostart = 1; run(100); shot("83_autostart");
    tap(B_SEL); run(100); shot("84_autostart_aborted");
    run(2100);
    memset(px_band, 0, sizeof(px_band)); px_writes = 0; run(1000); printf("idle HOME (screen %d): %lu px/s (status %lu, content %lu, bar %lu)\n", (int)UI_GetScreen(), px_writes, px_band[0], px_band[1], px_band[2]);
    tap(B_SEL); run(300); shot("85_idle_list_probe"); memset(px_band, 0, sizeof(px_band)); px_writes = 0; run(1000); printf("idle LIST (screen %d): %lu px/s (status %lu, content %lu, bar %lu)\n", (int)UI_GetScreen(), px_writes, px_band[0], px_band[1], px_band[2]);
    taps(B_SEL, 3); hold(B_SEL, 800); run(300); memset(px_band, 0, sizeof(px_band)); px_writes = 0; run(1000); printf("idle settings (screen %d): %lu px/s (status %lu, content %lu, bar %lu)\n", (int)UI_GetScreen(), px_writes, px_band[0], px_band[1], px_band[2]);

    section("rejected request; lock chord while pending; LIST idle reseed");
    hold(B_SEL, 800); run(300);          /* leave the settings menu */
    sync_home();
    charger(3); run(200);
    pd_reject = 1;
    tap(B_INC); hold(B_SEL, 800); run(600); shot("90_negotiating_rejected_pending");
    run(1500); shot("91_rejected_msg");
    pd_reject = 0; run(3200);
    tap(B_INC); run(100);
    down(B_DEC); run(60); down(B_INC); run(1200); up(B_DEC); up(B_INC); run(200); shot("92_chord_cancelled_pending_and_locked");
    down(B_DEC); run(60); down(B_INC); run(1200); up(B_DEC); up(B_INC); run(2200);
    tap(B_SEL); run(100); taps(B_DEC, 3); run(100); shot("93_list_moved");
    run(10200); shot("94_list_reseeded_after_10s");
}
