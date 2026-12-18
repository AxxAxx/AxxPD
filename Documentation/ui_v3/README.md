# Front-panel UI v3: design record and handover

Status 2026-11-27: implemented on branch `fixes-and-ui-v2`, built clean, and checked in the host simulator. **Not flashed, not bench-tested, not merged.**

## Files

| File | What it is |
|---|---|
| `UI_v3_spec.md` | **The binding spec.** §10 (v3.1 amendments, from the advisor review) overrides §0–9. |
| `AxxPD_UI_Investigation.md` / `.pdf` | Revision 2 investigation: problems with the old UI, before/after renders, plan. Superseded by the spec where they differ (e.g. live steps, 5 screens). |
| `img/` | Design renders. `b_*` = old UI, `a_*` = proposed (rev 2), `legend.png` = key meanings. |
| `render/` | Python/PIL scripts that drew the renders and built the PDF. They contain absolute scratch paths, so fix those before re-running. |
| `sim_screens/` | Contact sheets from the simulator running the **real** firmware drawing code: what the device should look like. |
| `../../Tools/ui_sim/` | Host simulator. `./run_sim.sh` runs the full suite, screenshots and fuzz; `./run_sim.sh fix3` runs the review regression checks. |

## Why the design is what it is (research summary)

Two web research rounds covered:
- few-button UX: Garmin, Flipper, NN/g, WCAG;
- competitor supplies: Riden/UniSoft, Korad, DPS5005, DP100, PocketPD, IronOS, KM003C, MDP-P906.

An independent design review followed.

1. **Live fine steps.** Every comparable supply applies small V/I changes live. Hold-to-apply on every 0.1 V step would feel slow.
2. **Short press = OK everywhere.**
   - So a tap must never destroy work: the first SELECT tap on a pending change only shows "Hold SELECT to apply"; the second tap cancels.
   - Hold-to-commit is kept for consequential actions only (PDO jumps, presets, destructive actions), where it has precedent (PocketPD, DPS5005, ZY12PDN).
3. **On-screen soft-key label above the physical key** is the strongest "no manual" pattern. The bar always names what a hold does, and fills while held: the fill starts at 120 ms and fires at 600 ms, then requires a release.
4. **A timeout never applies.** Pending changes cancel after 10 s with "Cancelled".
5. **Lock is a −/+ chord** (as on PocketPD and IronOS), plus a Settings item, because chords are undiscoverable.
6. **Two cues per mode:** yellow box plus yellow bar.

## Review history (all fixed unless listed under Open)

- **Round 1 (logic, safety, visual).**
  - Found by two reviewers: chord undo could restore a stale value during a held ramp, a voltage jump with the output on.
  - Also fixed: a sticky DPM trigger re-requesting an old voltage; short suppression windows hitting the 3 s chain cap; LIM shown but not armed; a LIST hold acting on another row; about 20 minor and visual items.
- **Round 2.**
  - A rejected or stalled live step was never given up.
  - The re-pin was skipped with the output off.
  - Plus minors: the chord window against the send delay, VBUS-vs-reject text, CLI contract handling.
- **Round 3 verdict:** "Ready for bench testing. No Critical or Important issues remain."
- **Before UI v3:** a separate 3-agent review of the ~30 non-UI bug fixes on the same branch, plus a verification pass. Its one Important (a caps/RDO transient blinding the safety net) is fixed in `55733e0`.

## Open (minor, accepted for now)

- **5 s blind window.** Any trigger call, including a re-pin, makes an unrequested contract change within 5 s count as "explained" (`axxpd_main.cpp`). It can only ever land on a voltage the stack chose itself.
- **Firmware-own retries vs. the re-pin.** The UI skips its re-pin if any other trigger happened since its own request. That is intended for the CLI; not verified for the firmware's own boot-PDO and EPR retries.
- **Message overlap.** "Wait - adjusting" can overwrite a "Rejected" message pressed within 500 ms. Cosmetic.
- **GRAPH lag.** A −/+ press on GRAPH acts after 0.4 s, so a lock chord never wipes the trace.
- **Flash headroom.** The app is 94.3 % of its 230 KB region; the CI gate fails above 95 %.
- **Command reference.** It does not describe the front panel (README does).

## Bench test plan (do in this order)

Flash at 5 V SPR with the output off, **never in EPR**. Use `mode=UR`; see CLAUDE.md.

1. **Boot selector** feels unchanged, then HOME appears.
2. **Live PPS ramp** with a resistive load, output ON: tap and hold +/−.
   - No OVP/OCP/VOUT_LOST nuisance trips, no "PD voltage changed-OFF".
   - Steps ≤0.5 V; about 0.4 s from tap to output change.
3. **The same ramp on an EPR AVS range** (28–48 V).
4. **Fixed↔PPS crossing:**
   - pending (yellow "NOT SENT");
   - hold to apply with the output ON → the output goes OFF first;
   - "Applied" only after the voltage is really there.
5. **Range edge:** repeat stops, and "max X: press + for Y" appears.
6. **LIM:**
   - set 1.00 A on PPS and on Fixed, then load above it → trip;
   - reboot with "Restore last V/I" → LIM is still armed.
7. **LIST:**
   - USE a fixed PDO, a PPS row and a preset, with the output on and off;
   - SAVE to an empty slot;
   - an unreachable preset shows its message.
8. **Lock chord with real fingers:**
   - nothing reaches the charger;
   - unlock hint on every key;
   - OFF works while locked;
   - "Start locked".
9. **Confirms:**
   - Load defaults (re-arms OCP/OVP);
   - Clear presets;
   - Stats reset;
   - Save & reboot;
   - Self-test (tap = No, hold = Yes; the status bar is live during the run).
10. **Multi-port charger:** plug a second device in while at 20 V, output on and off → output OFF / "Charger changed to X".
11. **Visuals:** hold fill smoothness, no flicker at 30 Hz, the 1000→999 s timer.
12. **Then the earlier protection items:** P1/P2/P3/P6 (see CLAUDE.md), and the full `Tools/axxpd_selftest_full.py`.
