# AxxPD UI v3: implementation spec

> Repo copy (2026-11-27). Paths below that point at the session scratchpad map to this folder: `uxr/img` → `img/`, `uxr/screens_after.py` → `render/`, `uiwork/sim` → `Tools/ui_sim/`.

v3 is revision 2 changed by two research rounds: the few-button UX literature, and a competitor survey of Riden/UniSoft, Korad, DPS5005, DP100, PocketPD, IronOS, KM003C and Flipper.

Hardware:
- 320×172 LCD;
- four buttons in a row: `−` `+` `SELECT` `ON/OFF`;
- ON/OFF is the rightmost key; SELECT is the third.

## 0. Research conclusions that shaped v3

1. **Small voltage and current changes apply live.** Every comparable PSU applies fine steps live, and none needs a confirm for them; owners would call hold-to-apply on every 0.1 V step "slow". So a step applies live whenever it is small and stays within what the charger can give without a big jump.
2. **Pending plus hold-to-apply is kept only for consequential jumps.** That means fixed-PDO jumps, leaving the PPS/AVS range, SPR↔EPR, and steps over 1 V. Hold-to-commit for rare, consequential actions has precedent: PocketPD profile commit, ZY12PDN, DPS5005 store.
3. **Short press means OK almost everywhere**, and a first-time user will tap SELECT to apply.
   - If that tap cancelled, it would destroy their edit. So the first tap while pending does NOT cancel. It shows the hint "Hold SELECT to apply" and a short fill nudge.
   - A second tap within 2 s cancels.
4. **The bar always names what a hold does**, in a cell directly above SELECT. This soft-key label is the strongest no-manual pattern.
5. **The hold fill starts 120 ms after SELECT goes down.** The action fires at 600 ms while the key is still held, and nothing more happens until it is released, so one long hold can never chain two actions.
6. **A timeout never applies.** Pending changes cancel after 10 s idle, and the bar says "Cancelled".
7. **Every mode shows two cues:** the yellow value box plus the yellow bar.
8. **Lock is the − and + chord held 1 s, plus a Settings › "Lock keys now" item**, because chords are not discoverable. When locked, any key shows how to unlock.

## 1. Screens (6 → 4), forward-only carousel with SELECT tap

`HOME → LIST → GRAPH → SET → HOME`

- **HOME** is the existing dashboard: measured V, I, W and CC/CV, plus SET V and SET I.
- **LIST** merges Presets and PDOs. The order is:
  - preset rows `P1..P5` (yellow; empty slots are grey "P3 empty");
  - then usable fixed PDOs, then PPS, then AVS, sorted as today.
  - Columns: tag, type, volts and amps.
  - The entry in use gets a green marker. It turns WHITE when that row is selected (the orange row background).
- **GRAPH** is the existing graph. A hold toggles to the **Stats** view, which is today's Energy screen; in Stats a hold asks to reset.
- **SET** is a read-only preview of four settings (OCP, OVP, Buzzer, Power on boot) in the Settings layout. A hold opens Settings.

Tools (Charger info, Self-test) stay inside Settings, as today.

## 2. Button grammar

| State | −/+ tap (repeat while held) | SELECT tap | SELECT hold (600 ms, fill) | ON/OFF |
|---|---|---|---|---|
| HOME, idle | Step the target (V by default) | Next screen | Toggle the −/+ target: label "SET A" / "SET V" | Toggle output |
| HOME, live step | Applies live (see §3) | Next screen | Same as idle | Toggle |
| HOME, pending (yellow) | Adjust the pending value; back to the present value = clear | 1st tap: hint "Hold SELECT to apply · tap again: cancel" for 2 s. 2nd tap within 2 s: cancel | APPLY | OFF works. ON is refused with "Apply or cancel first" |
| LIST | Move the cursor (seeded on the entry in use) | Next screen | USE the entry. On an empty preset: SAVE the present V/I. On the entry in use: the label says "in use" and a hold does nothing | Toggle |
| GRAPH | Time window 5/10/30/60 s (or the existing ranges) | Next screen | Switch to Stats | Toggle |
| GRAPH › Stats | (none) | Next screen | RESET → confirm dialog | Toggle |
| SET preview | (none) | Next screen (to HOME) | OPEN Settings | Toggle |
| Settings, group list | Move the cursor | Open the group | BACK (leave Settings → SET preview) | Toggle (NOT forced off any more) |
| Settings, inside a group | Move the cursor | Toggle a boolean, run an action, or start a numeric edit | BACK to the group list | Toggle |
| Settings, numeric edit | Change the value (pending, yellow) | Same two-tap cancel as HOME | APPLY (stays on the item) | Toggle |
| Confirm dialog | (none) | NO | YES | Toggle; 10 s idle = NO |
| Locked | Bar shows "Locked · hold − and + to unlock" for 2 s | Same | Same | OFF only (as today) |
| Fault overlay | — | Acknowledge (TAP, as today) | — | As today |
| Autostart countdown | — | Abort (TAP, as today) | — | — |

- **Settings has no "Back" rows any more**, because a hold = BACK. Keep them only if removing them costs too much code; if kept, a tap on Back still works.
- **Destructive actions go through the confirm dialog:** Load defaults, Save & reboot, Delete preset, Stats reset.
- **Presets › Delete** is a Settings group or item: pick the slot with −/+, then a hold asks for confirmation.
- **"Serial terminal" is removed** from the menu; it has no effect.
- **New item "Lock keys now"** goes in a sensible group (System or Display).

## 3. Live vs pending rule (HOME and Settings numerics)

A V step on HOME is **live** if ALL of these hold:
- the new target is reachable by a PPS/AVS APDO, or equals a fixed PDO voltage;
- it does not cross SPR↔EPR (the EPR state needed equals the EPR state now);
- |new target − last applied/requested target| ≤ 1.0 V;
- a contract exists.

**Live** requests are coalesced:
- Send at most one `App_SetTargetVoltage` every 150 ms, always with the latest target.
- Send the final value after the key is released (at most 150 ms later).
- Show it in the existing "SET" row; no pending box.

Otherwise the step **starts a pending change**:
- the yellow box is around SET V and the bar is yellow;
- further −/+ adjust the pending value;
- if it returns to the last applied value, pending clears.

The **current limit (I target)** is always live and clamped to what the active contract allows. Show the clamp by not moving past it, plus a short beep or chirp at the edge.

**APPLY of a pending V change when the output is ON:**
- turn the output OFF, then request;
- show "Output OFF · press ON when ready" in the bar after the apply.
- Show the warning "OFF to apply" in red in the CV/CC slot BEFORE the hold, whenever pending is active and the output is on.

**Feedback after APPLY:**
- "Negotiating…" (yellow), then "Applied 20.0V" (green) or "Rejected · now 5.0V" (red), based on the negotiated contract within about 1.5 s.
- ON is refused while negotiating.

**Fixed-only charger:** each ± press moves to the next or previous fixed PDO, which is always pending.

## 4. Stepping and repeat

**Button driver (`buttons.c`):**
- Repeat delay: 300 ms → **400 ms**. Interval: 80 ms → **125 ms (8 Hz)**.
- Report a per-hold repeat count (or a hold-duration accessor) so the UI can accelerate.
- Add `BTN_SEL_DOWN`, pushed at debounce-confirm, so the UI can start the fill animation at 120 ms. It could instead expose `Buttons_SelHeldMs()`. The UI draws the fill progress from held time.
- `BTN_SEL_LONG` fires at 600 ms while held, then the release is swallowed (already the case: ST_LONG_FIRED).

**Chord:**
- − and + both down for 1000 ms → `BTN_CHORD_LOCK` (toggle).
- While both are down, the repeats of both keys stop.
- Because the first key fires its press immediately, the UI must UNDO the first key's step when the chord fires. Simplest: the UI remembers the target value before the most recent − or + press that happened within 200 ms of the other key going down, and restores it.
- The chord also cancels a pending change, then locks.

**V acceleration:**
- tap = 0.1 V in a PPS/AVS range;
- repeat = 0.1 V for the first 1.5 s of holding;
- then 1 V steps snapped to whole volts.

**I acceleration:** tap = 0.05 A; repeat = 0.05 A for 1.5 s, then 0.5 A steps snapped.

**Repeat STOPS** (it needs a fresh press to cross) at:
- the edge of the reachable range;
- the point where the next step would turn a live change into a pending one (leaving the APDO in use or the 1 V live window);
- the SPR/EPR edge;
- the present applied value, when stepping back in pending.

**The reachable V set** is the union of all usable fixed PDO voltages and all usable PPS/AVS ranges. This fixes today's bug where the coarse step was clamped to the PPS range, so fixed 20 V could not be reached.

## 5. Timing guards

- **Pending timeout:** 10 s idle, frozen while any key is down. Show the countdown in the bar for the last 3 s. On expiry, "Cancelled" for 1.5 s.
- **SELECT is ignored for 400 ms** after an apply, a timeout cancel, a fault acknowledge or an autostart abort.
- **The V/I target reverts to V** after 10 s idle, or on leaving HOME.
- **The LIST cursor re-seeds** to the entry in use after 10 s idle or on leaving LIST.
- **Confirm dialog:** 10 s idle = NO.

## 6. Abnormal events while pending

- **Fault:** discard the pending change and abort the hold; the fault overlay shows as today.
- **Contract lost or new source caps:** discard; bar shows "Cancelled · charger reset".
- **No contract:** −/+ show "No charger" and nothing starts.
- **Lock chord:** cancel, then lock.

## 7. Bottom bar layout (replaces the 6-tab navbar)

Grey `NAVBAR_BG` bar, y = 142..171.
- **Left:** the screen name in a white-outlined tab (HOME / LIST / GRAPH / SET; "STATS" in Stats; "SETTINGS" or the group name inside Settings).
- **Dots for position**, 4 dots, at fixed x.
- **Hold cell** at x≈176..313, `SBAR_TRACK` dark grey:
  - text "hold: " in white plus the ACTION in yellow;
  - while SELECT is held, the cell fills left→right with `COL_SEL_BG`, and the action text turns white;
  - empty cell when there is no hold action.

**Pending state:**
- the whole bar is `COL_YELLOW` with black text;
- left text: "NOT SENT", or "NOT SENT 3" during the countdown;
- the hold cell stays, saying APPLY.

**Messages** ("Applied…", "Cancelled…", hints, Locked…) are drawn IN the bar for their lifetime, replacing the left part (or the whole bar). This removes today's flash-message overlap with content.

**Colours:** existing firmware palette only:

| Constant | RGB |
|---|---|
| COL_YELLOW | 255,234,0 |
| COL_CURRENT | 255,100,40 |
| COL_POWER | 90,220,90 |
| COL_GREEN | 0,200,0 |
| COL_SEL_BG | 232,64,8 |
| NAVBAR_BG | 122,122,122 |
| SBAR_TRACK | 60,60,60 |
| COL_GREY | 150,150,150 |
| COL_CCCV | 93,162,240 |
| Red | 255,60,60 |

**Spacing:** keep ≥3 px between boxes or markers and text.

**HOME edit pointer:** a small yellow triangle in the left margin at the row of the current −/+ target (SET V or SET I). This replaces today's inverted blinking digit.

## 8. Also fix in the UI (bugs from the review)

- **Status bar during the Self-test tool** must show the real output state: call `UI_DrawStatusBar` every frame in the tool branch.
- **Load defaults:** behind a confirm. Then:
  - `Settings_SaveDeferred()` (or the right save call);
  - re-arm OCP (`INA228_SetAlertOverCurrent`, plus any PPS CC helper) and call `OVP_SetThreshold`.
- **LIST/PDO list:** fully redraw when the PDO contents change (keep a hash of the PDO array), not just the count, and when caps go away and come back.
- **Flash-message expiry** no longer erases content (messages now live in the bar).
- **Timer text `T:%3us`:** pad and clear correctly between 1000 and 999.
- **Preset names** keep decimals: "7.5V 3.25A".
- **Settings numeric OCP edits** use the same re-arm path as the CLI (`min(user OCP, PPS CC)` helper), not a raw `INA228_SetAlertOverCurrent`.

## 9. Constraints

- **Flash:** the app is at about 91 % of its 230 KB region. Aim for net size neutral or smaller (removing the separate PDO, Presets and Energy screens should pay for LIST and Stats). Hard ceiling: +6 KB.
- Zero new compiler warnings.
- Keep the text-cache and incremental-redraw discipline: no full-screen clears per frame, and invalidate the caches on every screen or state change.
- **The boot selector is unchanged** (tap acts there; the output is off).
- The CLI is unaffected.

---

## 10. v3.1 AMENDMENTS (advisor review): these OVERRIDE the sections above

**A1. Live vs pending, the simpler rule (replaces §3's rule):**
- A V target that lies inside a usable PPS/AVS range, without changing the SPR/EPR state, is **LIVE**.
  - It is ALWAYS requested as that APDO ("APDO-sticky"), never as a Fixed PDO, even when a fixed PDO has the same voltage.
  - Add a request variant in `axxpd_main.cpp`, e.g. `axxpd_request_voltage_apdo(mv, ma)`, or a flag. Check how the CLI's `setpps`/`setavs` already force an APDO and reuse that.
- A target only a Fixed PDO can deliver, or anything that changes the EPR state, is **PENDING** (hold to APPLY).
- There is no 1 V window.
- **Stepping:**
  - −/+ walk the sorted union of reachable voltages: 0.1 V steps inside ranges, and fixed PDO voltages as discrete points.
  - Repeat stops at a range edge.
  - A fresh press crosses to the next point, which is then pending if it is fixed-only.
  - When repeat stops at an edge, the bar shows e.g. "max 11.0V on PPS · + again for 12V" for 2 s.

**A2. Live steps must NOT call `App_SetTargetVoltage`**, which does a synchronous flash write per call (`settings.c:563` `Settings_SaveLastSettings` → `Settings_Save`).
- Request directly with the APDO-sticky variant.
- Persist last V/I once, 3 s after the last live change, through a deferred or idle path. The fix agent's EPR rule in `settings.c` now forbids a forced write in EPR with the output on; respect it.
- Keep `Boot_PdoRequestCancel()` on the first live step.

**A3. Live send gating:**
- **Trailing edge:** the first send happens at least 150 ms after the press, so a chord's first key never reaches the charger.
- **Then** send only when the previous request has completed (an `axxpd_is_opc_done()`-style accessor; find or add one) AND at least 250 ms have passed since the last send, with a 1 s completion timeout.
- Always send the latest target.

**A4. Suppression windows:**
- A live step within the same APDO, of at most 0.5 V from the last sent value, uses a SHORT suppression window (~200 ms) instead of the 1000 ms transition window. A held ramp must not leave software OVP/OCP blind most of the time.
- Implement it as a parameter or variant in `axxpd_main.cpp` (`axxpd_transition_suppress` is extend-only, with a chain cap).
- Keep the 1000 ms window for anything else.
- The fix agent added a "PD voltage changed without a pending request → output off" safety net in commit b315a1d. Live requests MUST register as expected or requested with it. Read that commit.

**A5. Re-apply the current limit (the PPS CC OCP helper) after every live V request**, because `cli_on_power_request()` clears the CC override.

**A6. With the output ON, acceleration is capped:** V accelerates to 0.5 V steps (not 1 V) and I to 0.1 A steps. With the output OFF: 1 V and 0.5 A.

**A7. Chord is detected in the driver:**
- If one of −/+ is held when the other confirms, suppress the second key's press, stop both repeats and emit `BTN_CHORD_BEGIN`. After 1 s of both held, emit `BTN_CHORD_LOCK`.
- The UI snapshots the target at every −/+ press and restores it on `BTN_CHORD_BEGIN`. With trailing-edge sends (A3), nothing has reached the charger yet.
- No 200 ms timer.

**A8. Settings is "menu world":**
- tap = OK (open, toggle, run, accept a numeric edit);
- hold = BACK, which also cancels a numeric edit in progress and restores the old value.
- The bar says "tap: OK  hold: BACK".
- Numeric edits change a working copy; tap commits it, re-arms protection and saves.
- Hold-to-APPLY with the pending two-tap rule stays for HOME, LIST USE and the confirm dialog (hold = YES, tap = NO).

**A9. Screens become 5: HOME → LIST → GRAPH → STATS → SET** (STATS is its own carousel stop, with 5 dots).
- GRAPH: −/+ change the time window; there is no hold action.
- STATS: hold = RESET → confirm.

**A10. The V/I target reverts to V only on leaving HOME.** There is no 10 s timer.

**A11. LIST:**
- **Cursor:** wraps on a fresh press only, not on repeat. It starts on the entry in use.
- **Rows:** presets first. Then, for each usable PDO, one row: Fixed shows "FIX 20.0V 3.25A"; PPS and AVS show "PPS 3.3-11.0V 5.00A".
- **Hold USE:**
  - on a fixed row or a filled preset, it is pending-equivalent: if the output is ON and the voltage would change, the output turns OFF first ("Output OFF · press ON when ready"). Then request, and go to HOME;
  - on a PPS/AVS row, request clamp(present SET V, range) as that APDO, go to HOME, then live stepping works;
  - on an unreachable preset, show "Not available on this charger" and do nothing;
  - on an empty preset, SAVE the present SET V/I, with the name "7.5V 3.25A".
- **Presets:** deleting a single preset is DROPPED. Add Settings › System › "Clear presets" (behind a confirm).

**A12. Drop:**
- the pending countdown digits (show plain "NOT SENT");
- the two-tap timer inside Settings, which is not needed with A8.
- Keep: the pending 10 s timeout, which cancels with "Cancelled" for 1.5 s; and the HOME two-tap cancel (the first tap shows the hint).

**A13. SET I meaning:**
- On a PPS/AVS contract, it is the CC limit request plus OCP (existing behaviour of the ma argument).
- On Fixed, it is the OCP trip limit (existing behaviour).
- Label it "LIM" next to SET I, so users don't expect true CC on fixed contracts.
- Keep whatever `App_SetTargetVoltage` and `ocp_rearm` do today for ma; just make the I path live and clamped.
