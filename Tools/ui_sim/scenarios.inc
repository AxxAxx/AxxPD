/* Tour of every screen, with a check for each rule of the key grammar:
 *   browsing: - / + = screens, tap = enter, hold = hint
 *   changing: - / + = value / cursor, tap = leave, hold = confirm */
#define C_YELLOW 0xFF40
#define C_SELBG  0xEA01
#define C_RED    0xF9E7
#define C_GREEN  0x0640
#define EDITING() (px(2, 145) == C_YELLOW && px(100, 144) == C_YELLOW)   /* yellow bar */

static void chord(uint32_t ms) { down(B_DEC); run(60); down(B_INC); run(ms); up(B_DEC); up(B_INC); run(200); }
/* known state: browsing on DSH, unlocked, output off, given charger/contract */
static void fresh(int ch, uint8_t pos, uint32_t mv, uint32_t ma)
{
    quiet = 1;
    up(B_INC | B_DEC | B_SEL | B_PWR);
    pd_reject = 0; pd_delay = 80; pd_rdy_delay = 150; autostart = 0; timer_rem = 0; vbus_drop = 0;
    if (g_hw_fault) { run(100); tap(B_SEL); run(600); }
    if (UI_IsLocked()) UI_SetLocked(0);
    sync_home();
    Output_Disable();
    charger(ch); contract(pos, mv, ma);
    run(3500);
    max_jump = 0;
    quiet = 0;
}
/* from DSH: open the settings menu and group g */
static void open_group(int g) { go(UI_SCREEN_SETTINGS); tap(B_SEL); taps(B_INC, g); tap(B_SEL); run(100); }
/* from inside a group: Back, Back (cursor wraps up to the last row) */
static void leave_menu(int item, int g) { taps(B_DEC, item + 1); tap(B_SEL); taps(B_DEC, g + 1); tap(B_SEL); run(100); }

void scenarios(void)
{
    unsigned long n;
    static const UIScreen_t order[6] = { UI_SCREEN_PDOS, UI_SCREEN_GRAPH, UI_SCREEN_PRESETS, UI_SCREEN_ENERGY, UI_SCREEN_SETTINGS, UI_SCREEN_DASHBOARD };
    static const char *nm[6] = { "02_pdo", "03_grp", "04_pre", "05_nrg", "06_set", "07_dsh_again" };
    int ok = 1;

    section("browsing: + and - go through the tabs");
    fresh(2, 6, 9000, 5000); Output_Enable(); run(300); shot("01_dsh");
    n = n_rq;
    for (int i = 0; i < 6; i++) { tap(B_INC); run(100); shot(nm[i]); ok &= UI_GetScreen() == order[i]; }
    expect(ok, "+ walks DSH PDO GRP PRE NRG SET and wraps");
    tap(B_DEC); expect(UI_GetScreen() == UI_SCREEN_SETTINGS, "- from DSH wraps to SET");
    tap(B_INC);
    down(B_INC); run(2500); up(B_INC); run(200);
    expect(UI_GetScreen() == UI_SCREEN_PDOS, "holding + moves one screen only");
    tap(B_DEC); hold(B_SEL, 800); run(100); shot("08_browse_hold_hint");
    expect(n_rq == n && g_output_enabled, "browsing changes nothing on the output");
    run(1800);

    tap(B_INC); run(100); expect(px(5, 37 + 4 * 20 + 8) == 0x5EEB, "PDO tab: the entry in use (row 6) is in view"); tap(B_DEC);
    section("DSH: tap = V, tap = A, tap = leave");
    tap(B_SEL); run(100); shot("10_edit_v"); expect(EDITING(), "tap enters");
    tap(B_SEL); run(100); shot("11_edit_a"); expect(EDITING(), "second tap: amps");
    tap(B_SEL); run(100); shot("12_left"); expect(!EDITING(), "third tap leaves");
    tap(B_SEL); taps(B_INC, 3); run(1000); shot("13_v_plus_3");
    expect(n_rq == n && c_mv == 9000, "stepping sends nothing");
    tap(B_SEL); tap(B_SEL); run(100); shot("14_not_changed");
    expect(n_rq == n && c_mv == 9000 && g_output_enabled, "leaving sends nothing");
    run(1600);
    tap(B_SEL); taps(B_INC, 3); run(10500); shot("15_timeout");
    expect(n_rq == n && c_mv == 9000 && !EDITING(), "10 s idle leaves, nothing sent");
    run(1600);

    section("DSH: hold applies, output stays on inside the PPS range");
    max_jump = 0;
    tap(B_SEL); taps(B_INC, 3); down(B_SEL); run(400); shot("16_hold_fill"); run(300); up(B_SEL); run(600); shot("17_applied");
    expect(c_mv == 9300 && g_output_enabled, "9.3 V, output still on");
    run(2500);
    tap(B_SEL); quiet = 1; down(B_DEC); run(3500); up(B_DEC); quiet = 0; run(100); shot("18_far_down");
    hold(B_SEL, 800); run(300); shot("19_setting");
    tap(B_PWR); run(100); expect(!g_output_enabled, "OFF works during the ramp");
    run(7000);
    printf("ramp ended at %u mV\n", c_mv);
    fresh(2, 6, 10000, 5000); Output_Enable(); run(300);
    tap(B_SEL); quiet = 1; down(B_DEC); run(3000); up(B_DEC); quiet = 0;
    hold(B_SEL, 800); run(9000); shot("20_ramped");
    printf("ramp: contract %u mV, biggest step %u mV\n", c_mv, max_jump);
    expect(c_mv < 6000 && max_jump <= 500 && g_output_enabled, "long ramp: steps <= 0.5 V, output on");

    section("DSH: volts and amps in one go, one confirm");
    fresh(2, 6, 9000, 5000); Output_Enable(); run(300);
    tap(B_SEL); tap(B_INC); tap(B_SEL); taps(B_DEC, 4); run(100); shot("21_v_and_a");
    hold(B_SEL, 800); run(1500); shot("22_v_and_a_applied");
    expect(c_mv == 9100 && cc_ma == 4800, "9.1 V and 4.80 A applied together");
    run(3000);

    section("DSH: a jump to a fixed voltage turns the output off first");
    fresh(2, 6, 11000, 5000); Output_Enable(); run(300);
    tap(B_SEL); tap(B_INC); run(100); shot("23_output_goes_off");
    tap(B_SEL); tap(B_SEL); run(1700); expect(g_output_enabled && c_mv == 11000, "leaving keeps the output on");
    tap(B_SEL); tap(B_INC); hold(B_SEL, 800); run(500); shot("24_press_on");
    expect(!g_output_enabled && c_mv == 12000, "12 V fixed, output off");
    run(4000);
    tap(B_SEL); tap(B_INC); tap(B_PWR); run(100); shot("25_on_refused");
    expect(!g_output_enabled, "ON refused while a different voltage is chosen");
    tap(B_SEL); tap(B_SEL); run(100); tap(B_PWR); run(100); expect(g_output_enabled, "ON works after leaving");

    section("DSH: held + goes past the PPS edge to 20 V and stops there");
    fresh(2, 6, 9000, 5000);
    tap(B_SEL); quiet = 1; down(B_INC); run(8000); up(B_INC); quiet = 0; run(100); shot("26_max");
    hold(B_SEL, 800); run(800); shot("27_applied_20");
    expect(c_mv == 20000, "20 V applied");

    section("DSH: current on a fixed contract is a trip limit, no PD request");
    fresh(3, 2, 9000, 3000); Output_Enable(); run(200); n = n_rq;
    tap(B_SEL); tap(B_SEL); taps(B_DEC, 3); hold(B_SEL, 800); run(600); shot("28_fixed_2_85");
    expect(cc_ma == 2850 && n_rq == n && g_output_enabled, "2.85 A armed, no request, output on");

    section("PDO");
    fresh(2, 1, 5000, 3000); Output_Enable(); run(200); n = n_rq;
    go(UI_SCREEN_PDOS); tap(B_SEL); run(100); shot("30_pdo_choose");
    taps(B_INC, 4); run(100); shot("31_pdo_20v");
    tap(B_SEL); run(100); shot("32_pdo_left");
    expect(n_rq == n && UI_GetScreen() == UI_SCREEN_PDOS && !EDITING(), "tap leaves the list, nothing sent");
    tap(B_SEL); taps(B_INC, 4); hold(B_SEL, 800); run(500); shot("33_pdo_applied");
    expect(c_mv == 20000 && !g_output_enabled && UI_GetScreen() == UI_SCREEN_DASHBOARD, "hold uses 20 V, output off, back on DSH");
    run(4000);
    go(UI_SCREEN_PDOS); tap(B_SEL); tap(B_INC); run(100); shot("34_pdo_pps"); hold(B_SEL, 800); run(600);
    expect(c_pos == 6 && c_mv == 11000, "PPS row: present voltage clamped into the range");
    run(3000);
    n = n_rq; go(UI_SCREEN_PDOS); tap(B_SEL); run(100); shot("35_in_use"); hold(B_SEL, 800); run(200);
    expect(n_rq == n && !EDITING(), "hold on the entry in use just leaves");

    section("PRE");
    fresh(2, 6, 7500, 2000); run(500);
    go(UI_SCREEN_PRESETS); tap(B_SEL); tap(B_INC); run(100); shot("40_pre_empty");
    tap(B_SEL); run(100); expect(Settings_PresetIsEmpty(1), "tap saves nothing");
    tap(B_SEL); tap(B_INC); hold(B_SEL, 800); run(100); shot("41_pre_saved");
    expect(!Settings_PresetIsEmpty(1) && Settings_GetPreset(1)->voltage_mv == 7500, "hold saves 7.5 V in P2");
    run(2100);
    tap(B_SEL); hold(B_SEL, 800); run(600); shot("42_pre_used");
    expect(c_mv == 5000 && !Settings_PresetIsEmpty(0), "hold uses P1 (5 V) and does not delete it");
    run(3000);

    section("GRP");
    wave = 1; run(61000);
    { static uint16_t a[W * 172], b[W * 172];
      #define PLOT(d) (run(100), memcpy(d, fb, sizeof(d)))
      go(UI_SCREEN_GRAPH); n = Settings_GetGraphWindow(); wave = 0; Output_Disable(); run(400); shot("44_grp");
      { int hit = 0; for (int y = 66; y <= 120; y++) hit += px(62, y) == RGB(255, 100, 40); expect(hit > 0, "the history is there on entry (current trace at the left)"); }
      PLOT(a); tap(B_SEL); run(100); shot("45_grp_edit");
      tap(B_INC); shot("45_grp_edit2"); PLOT(b); expect(memcmp(a + 66 * W, b + 66 * W, 74 * W * 2) != 0, "+ previews the window at once");
      expect(Settings_GetGraphWindow() == n, "nothing stored yet");
      tap(B_INC); shot("45_grp_edit3"); tap(B_INC); shot("45_grp_edit4"); tap(B_INC); run(100);
      expect(px(88, 66 + 21) != 0 && px(100, 66 + 21) == 0, "a grid line every 48 px");
      tap(B_INC); tap(B_SEL); shot("45_grp_cancel"); expect(Settings_GetGraphWindow() == n, "cancel keeps the window"); run(1500); }
    tap(B_SEL); tap(B_INC); hold(B_SEL, 800); run(100); shot("46_grp_30s");
    expect(Settings_GetGraphWindow() == n + 1, "hold changes it"); Output_Enable(); run(200);

    section("NRG");
    go(UI_SCREEN_ENERGY); g_session_t0 = 0; tap(B_SEL); run(100); shot("47_nrg_ask");
    tap(B_SEL); run(100); expect(g_session_t0 == 0, "tap = no");
    run(300); tap(B_SEL); down(B_SEL); run(2500); up(B_SEL); run(100); shot("48_nrg_reset");
    expect(g_session_t0 != 0, "hold = reset");
    run(2000);

    section("SET");
    Output_Enable(); run(100);
    go(UI_SCREEN_SETTINGS); tap(B_SEL); run(100); shot("50_set_groups"); expect(g_output_enabled, "settings leave the output on");
    taps(B_INC, 3); tap(B_SEL); run(100); shot("51_protection");
    { unsigned o = Settings_GetOcpMa();
      tap(B_SEL); taps(B_DEC, 5); run(100); shot("52_ocp_edit"); tap(B_SEL); run(100); shot("53_ocp_not_changed");
      expect(Settings_GetOcpMa() == o, "tap keeps the old OCP");
      tap(B_SEL); taps(B_DEC, 5); run(10500); expect(Settings_GetOcpMa() == o, "timeout keeps the old OCP");
      run(1600); tap(B_SEL); taps(B_DEC, 5); hold(B_SEL, 800); run(100); shot("54_ocp_saved");
      expect(Settings_GetOcpMa() == o - 500, "hold saves OCP"); }
    run(1200); tap(B_DEC); run(100); shot("55_back_row"); tap(B_SEL); run(100);
    taps(B_DEC, 1); tap(B_SEL); run(100); tap(B_SEL); tap(B_INC); run(100); shot("56_bool_edit");
    { uint8_t b = Settings_GetBool(Menu_FindMI(MI_BUZZER_ENABLED)->fi);
      tap(B_SEL); run(100); expect(Settings_GetBool(Menu_FindMI(MI_BUZZER_ENABLED)->fi) == b, "tap keeps the switch");
      run(1600); tap(B_SEL); tap(B_INC); hold(B_SEL, 800); run(100); shot("57_bool_saved");
      expect(Settings_GetBool(Menu_FindMI(MI_BUZZER_ENABLED)->fi) != b, "hold saves the switch"); }
    run(1200); leave_menu(0, 2); shot("58_set_browse");
    tap(B_INC); expect(UI_GetScreen() == UI_SCREEN_DASHBOARD, "Back rows lead out of the menu");
    open_group(6); shot("59_system"); taps(B_INC, 2); tap(B_SEL); run(100); shot("60_defaults_ask");
    tap(B_SEL); run(400); hold(B_SEL, 800); run(100); shot("61_menu_hold_hint"); run(1500);
    tap(B_SEL); hold(B_SEL, 800); run(100); shot("62_defaults_loaded"); expect(Settings_GetOcpMa() == 5500, "hold loads defaults");
    run(2100); tap(B_INC); tap(B_SEL); hold(B_SEL, 800); run(100); expect(Settings_PresetIsEmpty(1), "clear presets"); run(2100);
    taps(B_DEC, 2); tap(B_SEL); run(100); shot("63_version"); run(3100);
    leave_menu(1, 6);
    tap(B_INC); open_group(4); tap(B_SEL); run(100); shot("64_charger_info"); taps(B_INC, 2); run(100); shot("65_charger_scrolled");
    tap(B_SEL); run(100); tap(B_INC); tap(B_SEL); run(100); shot("66_selftest_ask"); tap(B_SEL); run(100);
    leave_menu(1, 4); tap(B_INC);

    section("lock");
    fresh(2, 6, 9000, 5000); n = n_rq;
    down(B_DEC); run(60); down(B_INC); run(100); expect(UI_GetScreen() == UI_SCREEN_DASHBOARD, "chord takes the screen step back");
    run(1200); up(B_DEC | B_INC); run(200); shot("70_locked");
    tap(B_INC); tap(B_SEL); run(100); shot("71_locked_hint");
    expect(UI_IsLocked() && UI_GetScreen() == UI_SCREEN_DASHBOARD && n_rq == n, "locked: keys do nothing");
    run(2200); shot("72_locked_idle"); chord(1200); expect(!UI_IsLocked(), "chord unlocks"); run(2200);

    section("chargers");
    fresh(0, 0, 0, 0); shot("75_no_charger"); tap(B_SEL); run(100); shot("76_no_charger_tap"); expect(!EDITING(), "no charger: nothing to change");
    run(2100); go(UI_SCREEN_PDOS); shot("77_no_charger_pdo");
    fresh(1, 1, 5000, 3000); tap(B_SEL); tap(B_INC); run(100); shot("78_single_pdo"); go(UI_SCREEN_DASHBOARD);
    fresh(4, 4, 20000, 5000); go(UI_SCREEN_PDOS); shot("79_epr"); tap(B_SEL); taps(B_INC, 5); run(100); shot("80_epr_avs");
    hold(B_SEL, 800); run(3000); Output_Enable(); run(200); max_jump = 0;
    tap(B_SEL); quiet = 1; down(B_INC); run(2500); up(B_INC); quiet = 0; run(100); shot("81_avs_up");
    hold(B_SEL, 800); run(20000); printf("AVS ramp: %u mV, biggest step %u\n", c_mv, max_jump); shot("82_avs_there");
    expect(c_mv > 24000 && max_jump <= 500 && g_output_enabled, "AVS ramp with the output on");
    fresh(5, 1, 5000, 3000); go(UI_SCREEN_PDOS); tap(B_SEL); tap(B_DEC); run(100); shot("83_14_pdos");

    section("status bar, autostart, redraw load");
    fresh(2, 6, 9000, 5000); timer_rem = 1000; Output_Enable(); run(200); shot("85_timer_1000"); timer_rem = 999; run(100); shot("86_timer_999"); timer_rem = 0; run(100);
    Output_Disable(); autostart = 1; run(100); shot("87_autostart"); tap(B_SEL); run(100); shot("88_aborted");
    expect(!autostart && !EDITING(), "SELECT only aborts the autostart"); run(2500);
    for (int i = 0; i < 6; i++) { memset(px_band, 0, sizeof(px_band)); px_writes = 0; run(1000); printf("idle screen %d: %lu px/s (status %lu, content %lu, bar %lu)\n", (int)UI_GetScreen(), px_writes, px_band[0], px_band[1], px_band[2]);
        expect(px_band[2] == 0, "bar idle: no repaint"); tap(B_INC); run(100); }
}
