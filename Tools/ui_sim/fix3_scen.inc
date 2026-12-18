/* Third round: one check per finding of the final verifier (besides its own
 * scenarios A-C in rev_scen.inc). FAIL against the tree before this round. */
#define C_RED 0xF9E7

static void fix3_scenarios(void)
{
    unsigned long n, p;

    section("IMPORTANT 1: a rejected live step is given up (SET snaps back, ON blocked meanwhile)");
    fresh(4, 5, 9000, 5000); Output_Enable(); run(300);
    pd_reject = 1; p = n_repin;
    tap(B_INC); run(900);               /* 9.1 V sent ~400 ms after the press, rejected */
    tap(B_PWR); run(50);                /* OFF */
    tap(B_PWR); run(100);               /* ON again while the step is unresolved */
    expect(!g_output_enabled, "I1 ON refused while a live request is unresolved");
    run(2500); shot("g_i1_live_rejected");
    expect(px(2, 150) == C_RED, "I1 bar says Rejected");
    expect(n_repin == p + 1, "I1 one re-pin for the rejected live step");
    expect(!UI_Busy(), "I1 UI idle again after the reject");
    pd_reject = 0; run(3500);

    section("MINOR a: nothing is sent during the 400 ms chord window");
    fresh(2, 6, 9000, 5000);
    n = n_rq;
    down(B_INC); run(60); up(B_INC); run(300);
    expect(n_rq == n, "a: tap +, 360 ms later: not sent yet");
    run(400);
    expect(n_rq == n + 1 && c_mv == 9100, "a: sent after the chord window, 9.1 V");
    run(2500);

    section("MINOR b: fault during Negotiating takes the request back; ON blocked until settled");
    fresh(3, 1, 5000, 3000);
    pd_delay = 1500; p = n_repin;
    tap(B_INC); hold(B_SEL, 800);       /* apply 9 V at ~600 ms; source is slow */
    fault(FAULT_INA228_OCP); run(100);
    expect(n_repin == p + 1, "b: abort while in flight re-pins the trigger");
    tap(B_SEL); run(450);               /* acknowledge the fault */
    tap(B_PWR); run(100);
    expect(!g_output_enabled, "b: ON refused until the exchange has settled");
    run(3000);
    expect(c_mv == 5000, "b: the aborted request did not stick (still 5 V)");
    tap(B_PWR); run(100);
    expect(g_output_enabled, "b: ON works afterwards");
    Output_Disable(); pd_delay = 80; run(1000);

    section("MINOR c: contract applied but VBUS off target is not a reject");
    fresh(4, 1, 5000, 3000);
    vbus_drop = 4900; p = n_repin;
    tap(B_SEL); taps(B_INC, 4); hold(B_SEL, 800); run(3300);     /* LIST: USE 28 V fixed */
    shot("g_c_vbus_off_target");
    expect(c_mv == 28000, "c: contract is 28 V");
    expect(px(2, 150) == C_YELLOW, "c: yellow 'Applied .. - VBUS ..', not a red reject");
    expect(n_repin == p, "c: no re-pin");
    vbus_drop = 0; run(5500);

    section("MINOR d: ON refused in flight says why");
    fresh(2, 6, 9000, 5000);
    pd_delay = 800;
    tap(B_INC); run(500);
    tap(B_PWR); run(100); shot("g_d_wait_adjusting");
    expect(!g_output_enabled && px(2, 150) == C_YELLOW, "d: refused ON shows a message");
    pd_delay = 80; run(3500);

    section("MINOR e: a CLI PPS contract is not re-armed by the UI");
    fresh(2, 1, 5000, 3000);
    cli_req(6, 9000, 1000); run(1500);  /* CLI: set 9V 1A -> PPS, no limit armed by the CLI */
    shot("g_e_cli_pps_contract");
    expect(c_mv == 9000 && c_ma == 1000 && cc_ma == 0, "e: CLI contract: UI arms nothing");
    tap(B_INC); run(1500);              /* the user takes over from the front panel */
    expect(c_mv == 9100, "e: front-panel step works on the CLI contract");

    section("MINOR f: no UI re-pin over a newer CLI request");
    fresh(3, 1, 5000, 3000);
    pd_reject = 1; p = n_repin;
    tap(B_INC); hold(B_SEL, 800);       /* UI applies 9 V: rejected */
    pd_reject = 0;
    pd_delay = 3500;                    /* the source is slow to answer */
    cli_req(3, 15000, 0);               /* CLI requests 15 V inside the UI's 3 s window */
    run(6000); pd_delay = 80;
    expect(n_repin == p, "f: UI did not re-pin over the CLI's request");
    expect(c_mv == 15000, "f: the CLI request stands");
    fresh(2, 6, 9000, 5000);
}
