static void rev_scenarios(void)
{
    quiet = 0;
    section("A: chord, 2nd key 200 ms after the 1st, output on");
    charger(4); contract(5, 9000, 5000); run(2500); sync_home();
    Output_Enable(); run(500);
    { unsigned long r0 = n_rq; uint32_t v0 = c_mv;
      down(B_INC); run(200); down(B_DEC); run(1300); up(B_INC); up(B_DEC); run(2500);
      printf("A: requests=%lu contract %u -> %u locked=%u\n", n_rq - r0, v0, c_mv, UI_IsLocked());
      expect(c_mv == v0, "A: late chord leaves the output voltage unchanged"); }
    UI_SetLocked(0); Output_Disable(); run(3000);

    section("B: live ramp, output on, source rejects");
    charger(4); contract(5, 9000, 5000); run(2500); sync_home();
    Output_Enable(); run(500);
    pd_reject = 1;
    { unsigned long r0 = n_rq, p0 = n_repin;
      down(B_INC); run(3000); up(B_INC); run(2000);
      unsigned long r1 = n_rq; run(10000);
      printf("B: requests during hold+2s=%lu, in the next 10 s idle=%lu, repins=%lu, UI_Busy=%u contract=%u\n",
             r1 - r0, n_rq - r1, n_repin - p0, UI_Busy(), c_mv);
      expect(n_rq == r1, "B: no requests after the key is released and all rejected");
      expect(n_repin > p0, "B: trigger re-pinned after a rejected live step");
      expect(!UI_Busy(), "B: UI not busy 12 s after release"); }
    shot("revB");
    pd_reject = 0; Output_Disable(); run(3000);

    section("C: live ramp, output off, source rejects, then ON");
    charger(4); contract(5, 5000, 5000); run(2500); sync_home();
    pd_reject = 1;
    { unsigned long r0 = n_rq, p0 = n_repin;
      down(B_INC); run(4000); up(B_INC); run(3000);
      printf("C: requests=%lu repins=%lu last requested mv=%u contract=%u busy=%u\n", n_rq - r0, n_repin - p0, ap_mv, c_mv, UI_Busy());
      expect(n_repin > p0, "C: trigger re-pinned after a rejected live step");
      tap(B_PWR); run(200);
      printf("C: output=%u (sticky trigger would still name %u mV)\n", g_output_enabled, ap_mv); }
    shot("revC");
    pd_reject = 0; Output_Disable(); run(3000);

}
