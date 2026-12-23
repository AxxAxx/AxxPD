# AxxPD — Project Guide & Handover

USB-C PD 3.1 EPR bench power controller. STM32G491CCU6 (Cortex-M4F, 128 MHz).
A small custom bootloader lives at `0x08000000`; the **app is linked at `0x08006000`**
behind it (see `Firmware/bootloader/bl_layout.h`). `make all` builds both `AxxPD_boot.bin`
and the header-patched `AxxPD.bin`. Firmware update = the web dashboard's Firmware Update
panel or `python Tools/axxpd_fwup.py` (both drive `fwup` + the bootloader USB protocol),
or ROM DFU / SWD for recovery. NOTE (2026-11-21): in EPR mode (every boot on an EPR
charger enters it to list 28 V+; pdsink has no sink-initiated EPR exit) `fwup` sets a one-shot
flag (TAMP BKP14R) and reboots; that boot negotiates plain 5 V SPR (no EPR/USB/selector, ≤15 s)
and enters the bootloader itself. Relies on the PC data port powering the board (D5). The old
`-FWUP` → `reboot` fallback in `axxpd_fwup.py` remains for older firmware. HW-tested 2026-12-23: updated over USB from EPR mode (stepped to 5 V first).

---

## Classic UI (2026-12-23, was branch `ui-classic`) — newest, on `main`; flashed 2026-12-23 (USB, app CRC 0x637843BB). Bench: only the graph (5 s scale timed by hand) is confirmed; the load tests are open

All work is on the single branch `main` since 2026-12-23. Built on `fixes-and-ui-v2` (all its bug fixes included). Axel preferred the old navigation, so the front panel has the six tabs again: **DSH PDO GRP PRE NRG SET**.
- **Browsing:** −/+ = previous/next tab, SELECT click = enter, hold = hint only.
- **Changing (yellow bar):** −/+ act on a working copy; click = cancel; hold (600 ms) = confirm; 10 s idle = cancel. Nothing is sent or stored before the hold. DSH: click goes V → A → cancel, a hold applies both.
- **Settings:** click opens / changes, hold saves, "Back" is the last row. Dialogs: click = NO, hold = YES. On-screen text says "click", never "tap".
- **Kept from v3:** the request, negotiation-watch, re-pin, reject and lock-chord code. `dsh_apply()` picks the path: same PPS/AVS span with the output on, or current only → `live_service()` walks there in ≤0.5 V requests (~2 V/s, short protection windows); anything else → `ui_request()`, output OFF first. PDO and PRE always use `ui_request()`.
- **Gone from v3:** live steps per key press, LIST, the SET preview, "NOT SENT".
- **LIM:** the current row says LIM; it shows the charger's maximum when no limit is armed. It is a trip limit at 1.15×. A limiter that lowers the PPS voltage to hold the current was built, simulated and **rejected by Axel (2026-12-23)**: too complicated, and the voltage must not move by itself. Do not re-propose it.
- **Graph:** `graph.c` keeps four histories (5/10/30/60 s) that record on every screen (`Graph_Tick()` each main loop pass). GRP previews the window being chosen (`Graph_SetWindow()`); cancel goes back. 5 time divisions, 4 V/I divisions. A late main loop fills every column that is due, so the time axis is right at any loop speed (lost samples made 5 s show ~11 s). Drawing text is the slowest part of a pass: the top bar is redrawn on change plus once a second, the GRP numbers 5 times a second.
- **Open:** a power loss during a settings save can reset everything to defaults (single copy in flash); most beeps are still 1 kHz while the CSS-73B16K peaks near 2.7 kHz.
- **Simulator:** `Tools/ui_sim/run_sim.sh` (~30 s): `tour`, `regress` and 3 fuzz seeds in parallel. It now stops on a compile error (it used to re-run the old binary and report its passes).
- **Bench plan:** `Documentation/ui_classic.md`. The v3 section below is history where it describes keys and screens; its protection notes still apply.

## `fixes-and-ui-v2` (2026-11-27, merged into `main`) — flashed 2026-12-18, NOT bench-tested

**Bug fixes** (`2ed91f6`..`7dfd347`, plus `55733e0`) from a three-agent Fable review:
- **PD.**
  - A by-position trigger is one-shot: it converts to variant+mV.
  - `axxpd_unexpected_contract_change()` turns the output off if the PD voltage changes without a request. It is evaluated on an RDO change only, which ignores the caps/RDO transient.
  - SPR AVS decode.
  - Suppress-window tick wrap.
  - EPR give-up re-pins a stale position trigger.
- **Settings.** No forced settings flash write in EPR while the output is on.
- **Protection.**
  - Raw INA samples feed SW-OVP, VOUT_LOST and OPP; OPP confirms over 8 samples (80 ms).
  - `swovp_ref` and the auto-off timer reset per session.
  - ON/OFF in an OCP retry gap = OFF.
- **CLI.**
  - Strict number parsing (no hex, exponent or trailing junk).
  - `:CONF:OCP/OVP` range-checked; a bare number above 6 / 55 is read as mA/mV.
  - `setpdo` errors.
  - `:SOUR:VOLT` reachability check.
  - `spr` cannot leave active EPR (pdsink has no sink-initiated exit).
- **Stream.** Temperatures always in °C.
- **Tools.**
  - `fwup.py` checks the image CRC before erase.
  - The dashboard reconnect re-finds the port.
  - The selftest restores OVP/OCP in `finally`.
- **CI.**
  - The release ships the header-patched `AxxPD.bin` and `AxxPD_boot.bin`.
  - The flash gate uses the 230 KB app region, failing above 95 % and warning above 90 %.

**Front-panel UI v3** (`fbf91d0`..`2d1eb04`, three review rounds; final verdict: no Critical or Important left).
**Design record, open items and the ordered bench-test plan: `Documentation/ui_v3/README.md`.** Spec: `Documentation/ui_v3/UI_v3_spec.md` (§10 overrides).
- **Screens.** 5 screens: HOME, LIST (presets + PDOs), GRAPH, STATS, SET.
- **Buttons.**
  - SELECT tap = next screen.
  - SELECT hold (600 ms, with a fill in the bar cell above the key) = the named action.
  - −/+ never change screen.
- **Live vs pending.**
  - **Live:** small steps inside a PPS/AVS range go out as APDO-only requests (`axxpd_request_apdo`). They are trailing-edge, gated on the previous request completing plus 250 ms, and limited to 0.5 V per step with the output on. They use an 80 / 100 ms suppression window outside the 3 s chain cap.
  - **Pending:** fixed, EPR and gap jumps become a yellow "NOT SENT" change. Applying it with the output on turns the output OFF first. "Applied" and ON wait for PE Ready plus VBUS within tolerance.
- **Lock.** The −/+ chord, detected in the driver (`BTN_CHORD_BEGIN`/`LOCK`), undoes only a fresh, unsent first step.
- **Confirms.** tap = No, hold = Yes, 10 s = No.
- **Settings.** tap = OK, hold = BACK; numeric edits work on a copy.
- **LIM** is shown only when armed.
- **Button events.** The extended events are opt-in (`Buttons_SetExtended`), so the boot selector keeps the old events and timing.
- **Simulator.** `Tools/ui_sim/run_sim.sh` compiles the REAL ui/buttons/settings/menu code on the host (gcc + Pillow) against faked HAL/PD/main.c: 56/56 checks, screenshots, a 60000-step fuzz. `run_sim.sh fix3` runs the 23 review-regression checks. Re-run after any UI change. It does not cover protection timing or real PD.

**Size.** App 192076 B = 81 % of the region since 2026-12-23 (was 94 %).
- The splash logo is stored packed: edit `Firmware/tools/splash_logo.png`, then run `python Firmware/tools/pack_splash.py`. Never edit `splash_logo.c` by hand.
- Do not call `strtof`/`strtod`/`atof`/`sscanf`: they pull ~5 KB of newlib in. The CLI uses `parse_numeric_unit()`.

**NEXT STEP when resuming:** build (`make -j8 all`, zero warnings expected), flash at 5 V SPR with the output OFF (never in EPR), then work through the bench plan in `Documentation/ui_v3/README.md`. When it passes: merge into `main`, then push only when Axel asks.

**Bench tests needed (summary):**
- live PPS/AVS ramps under load (no nuisance trips, no false "PD voltage changed-OFF");
- back-to-back PPS requests;
- fixed↔PPS crossings with the output on;
- LIM trip;
- chord with real fingers;
- hold-fill smoothness;
- the boot selector feels unchanged;
- the self-test tool;
- EPR LIST plus deferred saves;
- the earlier P1/P2/P3/P6 protection items.

## Audit fix batch (2026-11-15)

Two Fable audits (full firmware + "freeze after PDO select") → ~30 fixes, implemented by three
parallel agents (bootloader / PD+CLI / core), merged, then reviewed by two independent reviewers
(no criticals; all Important items fixed). App flashed + self-test 44/47 (same as the pre-change
baseline on this SPR-only charger — see below). Bootloader flashed via SWD 2026-11-21, then fully verified (INFO valid=1, USB update through it OK)
(the USB updater only replaces the app); idle exit verified: mailbox armed over SWD, no host →
back in the app after ~30 s (VTOR 0 → 0x08006000). The OLD bootloader parked >50 s in the same test.
- **Freeze suspects fixed:** bootloader no longer parks forever after a mailbox entry (30 s idle
  exit if no erase started; `bl_flash_dirty`); EPR fast-retry no longer forces a 5 V target
  (single `cli_request_epr_entry()`, capped escalation, `Output_Disable` before
  `error_recovery`); boot PDO request verified + retried (`boot_request_service`, re-verified
  after auto-EPR); `CDC_Transmit_Blocking` never blocks in ISR context (copies into a static
  buffer). Auto-EPR is skipped after a selector pick only if EPR is already up.
- **Diagnostics:** `diag` CLI (TAMP BKP5–13: reset cause, boots, boot stage, crash PC/LR/CFSR,
  NMI mailbox count, `vin`). Fault handlers are naked stubs → dedicated 512 B fault stack →
  `diag_fault_entry` (output off first). IWDG 5 s now starts right after `HAL_Init`.
- **Contract loss (audit Critical):** pdsink clears `rdo_contracted` on hard reset / detach /
  init; `is_vbus_ok()` uses `Vbus_InputMv()` (ADC3 on V_SENSE, one conversion per SysTick,
  ≥2.5 V present, 25 ms debounce, 2.5 s hard-reset grace). Contract loss → output OFF.
  Bench: this charger hard-resets on PPS 3.3 V → output now turns off (old fw silently stayed on
  at the 5 V fallback). Data-port-powered unplug test still TODO.
- **Protection:** `Fault_SuppressFor` (extend-only, wrap-guarded) for PDO transitions;
  `Fault_SuppressExact` for Output_Enable/OCP retry (keeps the 100 ms window); bounded
  continuous suppression (3 s cap); `fault_latch()/fault_latch_isr()` helpers (atomic first
  cause); INA228 config check/restore ~1 Hz + ALERT level poll; VOUT_LOST dead-open on PPS/AVS
  (after 1 s stable contract); OCP CC helper (min(user, 1.15×I)); unsigned cooldowns.
- **Other:** settings write verify+retry + per-field range check + `layout_ver`; fault beep full
  320 ms; PWR OFF allowed when UI locked; boot selector tracks PDO identity; UI/CLI self-tests
  use guarded enable + abort; Fixed PDO preferred over AVS (only if its current fits);
  `fwup.py` pins the port + verifies `*IDN?`; dashboard text for the 30 s BL idle exit.
- **Deferred:** settings journal (power-loss during save still resets settings, now verified
  + counted), full `renegotiate()` refactor, UI OCP menu edit doesn't re-apply a PPS CC limit,
  UART CLI over-long line, LCD per-string cache.
- **Hardware tests still needed:** bootloader (SWD flash, fwup with host killed → app in ~30 s),
  EPR charger (boot pick SPR/EPR, `set 28`, escalation cap), data-port-powered charger unplug,
  forced crash → `diag`, settings survive flash/power-cycle, piezo test with ADC sampling.

## ESD enclosure-touch fix (2026-11-15)

Symptom: touching the metal enclosure after walking on carpet latched the output off. Reproduced
and captured over CLI: **`COMP1_OVP`** and **`TPD4S480`** — both ISRs latched on a single edge.
Fix (`main.c`, see `[FIX 2026-11-14/15]`): **confirm-before-latch** driven from
`Fault_ConfirmTick()` in `SysTick_Handler` (1 ms). COMP1: IRQ only arms; level-based confirm,
latch if high ≥2 ticks (`ovplatch=1`) or 5 glitches/100 ms (`ovplatch=2`). The first version's
~16 µs instant-latch stage was REMOVED after a piezo spark held COMP1 high longer than that —
**owner-approved trade-off: COMP1 OVP response µs → 1–2 ms** (LTC4368 HW OVP ~55 V still µs;
default user OVP = 55 V). TPD4S480 FLT: edge-armed, confirm low ≥5 ms, burst latch; a pending
TPD trip is HELD (not cleared) across suppression windows and re-checked when they close.
ESD self-heal: `ovp_chain_check_heal()` compares DAC1 DHR/DOR/EN and the whole COMP1 CSR against
the commanded/golden values (saved by `OVP_SaveCompConfig()` after init; raw register writes —
`HAL_COMP_Start` is a no-op once BUSY). Runs every ~100 ms AND right before a sustained COMP1
latch: if the chain was corrupted it is healed and counted as a glitch instead of latching.
Counters in `protect status`: `ovpglitches`, `ovplatch`, `ccglitches`. Also: software OVP now
reports its own `FAULT_SW_OVP` (15, "OVP (Software)" / `SW_OVP`); CLI `clear` no longer sets
`g_fault_suppress_until = 0` (24.8-day signed-wrap bug).
Piezo test result: ~23+23 spikes rejected with output ON; one sustained (>1 ms) COMP1 upset
after 10–15 direct close hits remains. **Rest is hardware (next spin):** RC on PB1 V_SENSE,
external pull-up + cap on TPD FLT (PF1 has internal pull-up only).
**Enclosure ground (2026-12-23, replaces the earlier 1 MΩ ‖ 4.7 nF idea):** bond the case directly to
GND. Both USB-C shells are hard GND and touch the case now and then, which bypasses any R‖C. H4 (USB
end) is the bond and needs bare metal, no anodizing; proposed for the next spin: ground H1 too, keep
H2/H3 (output end) isolated. Output + touching the case is then a short circuit (manual).
Bench 2026-12-23: case to USB shell 0–1 Ω, the owner could no longer provoke a fault, and all glitch
counters were 0. Method and output state during that test were not recorded, so repeat the piezo test
with the output on.
INA228 ALERT (2026-11-21): same confirm scheme — EXTI arms, SysTick trips via `ocp_handle_trip` if
still low ≥2 ms (chip latch → real trips persist), else `ocpglitches`. The main-loop ALERT safety
net must NOT clear the latch while a confirm is pending (review-found: ping-pong = OCP never
fires). Adds ~1–2 ms to soft-OCP latency. NOT yet HW-tested.
Self-test on the current bench charger (SPR only, 6 PDOs): 43–44/47 — EPR n/a, PPS-min reads high
(no-load cap decay), and **`setpdo 3` (Fixed 12 V) intermittently lands at 5 V**. A/B-tested:
identical on the pre-change `68c3928` build → pre-existing PD/charger behavior, not this fix.

## STATUS 2026-10-30 (single branch `main`)

**Branches consolidated to ONE `main`** (was `rev1_4_ready`; `hardware_1_4` / `shunt-3m4` / old
`main` merged and deleted; **`pd-trace` merged in** — PD message trace + dashboard v1.3 with CSV
export/themes/resizable panels; `exp-fast-retry` discarded). `main` is the production firmware:
INA310 latch tier + dV-progress + 3.5 mΩ cal (`AXXPD_SHUNT_OHMS 0.0035f`) + the **fix-4
`FAULT_VOUT_LOST` watchdog** (output-collapse backstop, "Output lost" / CLI `VOUT_LOST`),
flashed 2026-10-30.

**Hardware = PRODUCTION-VERIFIED (per Axel, 2026-10-30):** rev-1.4 board with the INA310 CMPOUT
pull-up reworked to **1.5 kΩ**, **R36 = 5.62 k**, **R5 = 3.5 mΩ single shunt**, and **C11 = 1 nF /
100 V** (100 V part — **48 V EPR is OK**; the earlier "no 48 V on this unit" 50 V-X7R limit no longer
applies).

**OVERLOAD-BROWNOUT fix (2026-10-30, advisor-reviewed):** a moderate OVERLOAD (e.g. 9 V into 1 Ω =
9 A on a 9 V/3 A charger, 3× over) browns out + reboots (BOR, proven via RAM-sentinel SWD test) — a
dead zone above the 5.5 A sw-OCP (charger current-limits *below* it) and below the ~13 A fast tiers.
The overload shows as a VOLTAGE SAG, not overcurrent (so a current-OCP-at-contract is the WRONG
detector — it would nuisance-trip at legitimate full load). Fix (advisor + review-panel
reconciled, 2026-10-30, committed): tune the `FAULT_VOUT_LOST` sag watchdog — arm on VOUT < 40 % of a
FIXED contract (voltage-ONLY, so it catches BOTH a dead-open rail from a missed hardware trip *and* a
CC-fold overload; the 40 % gate already excludes a healthy full load, so no current gate is needed — a
current conjunction would have blinded the dead-open case). Current is used only to pick the dwell:
unambiguous dead-open (<25 % & <0.1 A) → 30 ms, a collapse still carrying current → 200 ms. NOT yet
bench-exercised. **Residual limit (document,
not a bug):** a full VBUS→0 hard-reset browns out the MCU before any firmware can sample — only an
LM5166-VIN hold-up cap (board spin) touches that case; you cannot draw 3× a charger's rating. Full
detail: memory `project_overload_brownout_2026_10_30`.

---

## Feature: PD message trace + dashboard v1.3 (merged into `main` from `pd-trace`, 2026-10-11)

**FLASHED + verified on the bench unit (17/17 live checks):** `pdtrace on|off`
streams every PD message (except GoodCRC) as `#PD <t_ms> <RX|TX> <SOP|SOPP> <hdr> <NAME>
<ndo>[ <do0>]` lines (+ `HARDRESET`/`OVF` variants); full format in
`Documentation/AxxPD_Command_Reference.md`. Architecture: 32-entry PRIMASK-guarded ring fed
from the UCPD ISR (RX tap AFTER the GoodCRC fast path), `req_transmit()` (tap after the last
abort path — no phantom TX lines), cable-emu VDM TX and both hard-reset paths; drained in
`cli_poll()` ≤4 lines/pass via `CDC_Transmit_Blocking(..,20)` hooked into the shared
`s_cdc_tx_stalls` watchdog (wedged host ⇒ 2 ms probes, lines drop + count, PD timing safe).
Default OFF, not persisted, **auto-disables on DTR drop** (`CDC_HostDtr()` accessor in
usbd_cdc_if.c USER CODE block) so Python tools never see `#PD` chatter. Dashboard v1.1:
PD Trace collapsible panel (enable toggle + clear, 400-row cap, textContent-only) and chart
markers (REQ/ACC/REJ/RDY/EPR/EREQ/SRST/HRST/ALRT + contract `#EVT` markers incl. red LOST on
CONTRACT NONE) interpolated onto the time axis by host arrival time. **Dashboard v1.2
(2026-10-11, same day): full industrial-modern redesign** — IBM Plex Sans chrome + JetBrains
Mono data + Chakra Petch silkscreen headers (Google Fonts, offline-degradable), matte
machined surfaces (no glows, border-OR-shadow depth grammar, 2-3px radii), raised type scale
(hero 4.5rem voltage, 13px+ axis ticks, muted text ≥4.5:1), instrument-style OUTPUT pill
(disabled when disconnected — also fixes an old label-desync), **graph PAUSE** (frozen window,
live buffers keep filling, tooltip inspects frozen data) and **CSV session export**
(40k-sample log, header row). Design pass guided by the frontend-design skill + the
Impeccable rule set (repo cloned read-only; full plugin not installed). **v1.3 (same day):**
dark/LIGHT THEME (all colors as CSS tokens on :root[data-theme], canvas palette re-read via
refreshPalette(), chart markers store semantic keys not colors, sun/moon header toggle,
localStorage + prefers-color-scheme, pre-paint boot script); ALL panels collapsible
(keyboard-accessible, persisted) + term/pd logs and chart panel drag-RESIZABLE (persisted);
readouts aligned via subgrid; responsive breakpoints 560/640/700/900/1680px; header slimmed;
"GUI v1.3" version chip (decoupled from fw version). Harness grew to 35/35; WCAG contrast
computed for both themes (light hero V = #8f6d00 to clear 4.5:1). Still pending: eyes-on
browser check in both themes at several widths. Files:
`ucpd_driver.h/.cpp`, `cli.cpp`, `usbd_cdc_if.c/h`, `Tools/AxxPD_Dashboard.html`. Both make
configs build clean (app 207080 B ≈ 88 % of 230 KB). Self-test after flash: 50/53 — the 3
fails are all "28 V measures 23.09 V" and reproduce IDENTICALLY on the pre-feature binary
(A/B tested 2026-10-11): a bench charger/cable condition, NOT a firmware regression —
re-test 28 V after replugging the charger alone. Not browser-tested: the dashboard panel was
verified headless (node vm harness, 15/15 against live-captured lines); eyes-on check pending.

## STATUS 2026-10-10 (historical — pre-consolidation branch structure + ECO detail)

**This branch = `hardware_1_4` (INA310 tier + dV-progress) merged with `shunt-3m4` (3.4 mΩ cal,
fast retry windows) + the INA310 converted from transparent to LATCH mode.** It is the firmware
intended for the rev-1.4 PCB after its pre-test rework (see ECO below). Board config (shunt value,
INA310 fitted) lives in `Core/Inc/board_config.h`; select per board at build time:
`make all` = rev 1.4 (default), **`make HW_REV14=0 all` = pre-1.4 bench unit** (no INA310; a
rev-1.4 image on the old board leaves PA0 a floating EXTI → spurious "OCP (fast trip)" faults).
**Known limit of latch mode (from the 2026-10-10 review):** a capacitive load ≳660 µF draws
>13.2 A during the ~20 kV/s soft-start, gains only mV per ~1 µs latched attempt, and dead-short
latches after 2-3 retries (transparent mode's accidental bang-bang charging is gone). Bring-up
must measure the real max-C (test 470 µF / 1 mF / 2.2 mF) and the spec sheet must state it.

**Protection architecture (2026-10-10 revision, after adversarial design review):** the INA310
now runs in **latch mode** (PA2 = INA310_RST driven HIGH; pulsed LOW to clear before each retry
re-arm and at Output_Enable). Rationale: with the shunt halved to 3.4 mΩ, the LTC4368 breaker
threshold (50 mV = 14.7 A typ, 11.8–17.6 A over tolerance) sits ABOVE the INA310 trip
(44.9 mV = 13.2 A). A transparent (non-latching) clamp below a latching breaker can chatter into
a dead short forever (the breaker never sees 50 mV long enough to latch) — seconds of linear FET
dissipation. In latch mode the 1 µs clamp IS the breaker: one bounded cut per attempt, held off,
firmware retries with dV-progress (capacitive loads climb the ladder; shorts latch in 2–3).
Verify-before-latch and the glitch counters are REMOVED (transparent-mode concepts); an ESD
transient now costs one ~150 ms output blink (auto-recovered) instead of invisible ride-through.
Ladder: INA228 fw OCP ≤6 A (ms) → INA310 13.2 A (~1 µs, latch, retry policy) → LTC4368 14.7 A
(~250 µs, latch, backstop) + OVP/RCP. Faults: `FAULT_INA310` (13) displays "OCP (fast trip)".
**Nothing on the INA310 tier is hardware-proven yet** — gating test: 0 Ω short at 48 V with an
input-side current probe. **Do NOT run CubeMX regen** on the `.ioc` (hand-maintained:
PA0/PA2/PA1/SHDN). Handover: `AxxPD_dev/Documentation/HANDOVER_rev1_4_protection_2026-09-15.md`
(describes the superseded transparent-mode design — this file + git log is current).

**⚠ THE BENCH UNIT'S HARDWARE DIVERGES FROM THE SCHEMATIC (2026-10-10 rework, EX-6007 fix):**
(1) C11 (LTC4368 gate cap) 3.3nF → **1nF** — output slew ~6.4 → ~20 kV/s so converter-input
loads reach 20 V before their start-up surge. **[SUPERSEDED 2026-10-30: C11 is now a 100 V 1nF
part — 48 V EPR is OK; disregard the 50 V "no 48 V" limit below.]** ~~the fitted 1nF is a Samsung
CL10B102KB8NNNC (X7R, 50 V) on a node that sits at VBUS+9 V DC (~57 V at 48 V EPR) → contracts
≤28 V are OK, NO 48 V on this unit~~ until a 100 V 1nF (e.g. GRM1555C2A102JA01) is fitted; X7R bias derating
makes the effective C ~0.8 nF (slew slightly faster than the 1 nF model — measured fine). (2) Second 6.8 mΩ paralleled on R5 → **3.4 mΩ**, LTC4368
breaker 7.35 → **14.7 A** (EX-6007PoE start surge >7.35 A even at full 20 V — verified: VBUS
held, fault said OCP (LTC4368)). Matching INA228 cal (0.0034f, Imax 10 A) is on branch
**`shunt-3m4`** (`1aaf498`) — **until that is flashed, the device reads current 2× high.**
Result: EX-6007PoE (previously impossible) now starts at 20 V; surge ~6 A rides through.
**Rev-1.4 PCB pre-test ECO (FINAL 2026-10-11, parts ordered — supersedes the 2026-10-10
parallel-shunt version):** R5 → **3.5 mΩ single shunt** (2512 metal-strip ≥2 W, e.g.
ERJ-M1WSF3M5U; LTC4368 breaker 14.29 A); **R36 → 5.62 k** (R37 stays 10.2 k; INA310 trip
13.29 A); C11 → 1 nF 100 V C0G (GRM1555C2A102JA01); firmware = this branch **after**
`AXXPD_SHUNT_OHMS` 0.0034f → **0.0035f** + rebuild (staged `Firmware/release/` binaries are
stale for rev 1.4; the bench unit stays 3.4 mΩ/0.0034f). Full rework + test sequence:
`AxxPD_dev/Documentation/REV1_4_BRINGUP.md`.

## STATUS 2026-10-09

**OCP retry retuned to fast equal-spaced windows (`e7d77b2`, flashed + verified via SWD):**
`OCP_RETRY_DELAY_MS` 200→30, `OCP_RETRY_SUPPRESS_MS` 500→100, and `Output_Enable()`'s inrush
window 1000ms→`OCP_RETRY_SUPPRESS_MS` (equal windows = evenly spaced retry attempts ~150ms
apart). Rationale: a hardware-latched LTC4368 FLT is only *discovered* when the suppression
window closes, so the old long windows let the load drain the output caps before each retry —
the dead-short check then read decayed voltage and mis-latched converter loads as shorts.
Found while investigating an EX-6007PoE switch that cannot be powered at 20 V: its DC-DC
start-up surge (~5-6.5 A) lands mid-soft-start and trips the LTC4368 7.35 A breaker every
attempt — **firmware retry pacing cannot fix that load class** (verified by experiment, branch
`exp-fast-retry`); needs a faster gate ramp (CGATE) or higher breaker threshold on a future
board spin. PDO-transition suppression windows (axxpd_main/cli, 2 s) unchanged.

## PRIOR STATUS (2026-08-29)

**UI/display polish (2026-08-29, flashed + verified via SWD):** all tool screens
(Charger info, Self-test) now use the standard black background with a pinned yellow
`=== Charger Info ===` header; the "Cable info" Tools entry is **hidden** (its
`axxpd_get_cable_info` is a stub — always "No e-marker detected" — until the VCONN
hardware rev; restore = re-add to `tools_items[]` in `menu_settings.c`). Advertised /
negotiated currents display with **two decimals** everywhere (status bar, PDOs screen,
Charger info, dashboard SET row, web dashboard, `ocp` reply) so e.g. a 20 V 3.25 A PDO
no longer reads "3.2A". Status-bar SRC text moved left 25 px to fit (UGUI does not clip
at the panel edge). Reminder from the debug session that motivated this: a source may
only advertise >3 A when the cable e-marker is 5 A-rated — a plain cable capping an
IKEA 65 W charger at 20 V/3.0 A is correct PD behavior, not a bug.

**v1.1.0 (2026-08-07): "Autoscale I" feature** — new Display-menu toggle: 1 s after
output-on the graph's I-axis ceiling is pinned to 2x the measured load current (floor
100 mA, capped at the negotiated max; output-off reverts to charger max). Capture runs
in the main loop (works from any screen); labels get 2 decimals below 1 A. Built clean,
**flashed over USB via the new `Tools/axxpd_fwup.py`**, `*IDN?` confirms 1.1.0.
On-device menu behavior + graph rescale still need an eyes-on check.

**Firmware verified good: the full standalone self-test passes 53/53** on hardware —
all voltages (5/9/15/20/28 V EPR + PPS + AVS ranges), EPR mode entry, measurements,
output on/off, protection config, and telemetry stream. **PD/EPR negotiation works.**
Commits are on local `main`. `origin/main` (`357ae83`) is the prior baseline.

### Pre-release bug hunt (2026-08-02..03, `666b190`+`f134c01`) — FLASHED, 53/53 on hardware
A last-chance 5-reviewer panel produced ~15 fixes across bootloader/PD/protection/UI/updater,
plus an EPR-entry auto-retry. **Flashed and verified: full self-test 53/53** on a healthy
charger (all voltages incl. 28 V EPR + AVS, PPS, protections, telemetry). Builds clean
(app ~198 KB, boot 20 KB). Highlights: settings-page torn-DW brick recovery in the app NMI
handler (`stm32g4xx_it.c` + `Settings_EraseSelf`); SW-OVP down-step reference hold (`main.c`);
`req_transmit` RXMSGEND race guard; DPM trigger PRIMASK critical section; INA idle callback →
`axxpd_tick_pd`; LCD DMA-timeout `HAL_SPI_Abort`; remote `on` refuses a latched fault (code 3);
**EPR fast auto-retry** (`f134c01`): the first `EPR_Mode(Enter)` is often ignored by the source,
so re-issue every 2 s up to 4× — makes `epr` reliable (was ~0-1/5 first-attempt).

**EPR lesson (2026-08-03):** a "degenerate" EPR cap set (reduced currents, AVS 0-0, no 28 V)
is the charger advertising a *shared/limited power budget* — e.g. a second sink on the same
charger, or a charger needing a power-cycle. It is NOT a cable or firmware fault. Confirmed:
after clearing the shared charger, the same cable gave full caps and 53/53. Do NOT add firmware
that CC-resets on "missing EPR fixed PDOs" — a legitimately limited charger would loop (this
was tried and reverted). Bench-power the AxxPD from a charger with no other devices attached.
(2026-10-06: degenerate APDOs — zero voltage range or 0 W PDP — are now HIDDEN from the boot
selector, PDO screen, PPS/AVS range calc and self-test plan (`UI_PdoUsable` in `ui.c`,
`pdo_usable` in `boot_selector.c`); the Charger Info tool still shows them raw as the
diagnostic clue that the charger is budget-limited. Built clean, NOT yet flashed.)

### The "unfindable layout-sensitive bug" was a BUILD-SYSTEM artifact — RESOLVED
For days the new firmware appeared to fault-loop on boot, and "any code change (even a
no-op line) unmasked it." **Root cause: the Makefile did not track header dependencies**,
so editing a header (e.g. `afsm.h`) left stale `.o` files and produced inconsistent
binaries that crashed. Every "bisect contradiction", apparent "layout sensitivity", and
the phantom "afsm dispatch corruption" was stale incremental builds. **A clean rebuild of
the real fixes boots and passes 53/53.** Fixed at the source: the `Makefile` now uses
`-MMD -MP` + `-include *.d` (`d63c723`). **If you ever suspect a stale build, `make clean`.**

Follow-ups from the hunt:
- The `afsm` dispatch guard added mid-hunt was a **false positive** (it required
  `interceptor_table` to be in flash, but that table is a *runtime-initialized static in
  RAM*) — reverted (`86d333a`).
- The real fixes (`92cf4a9`..`494a118`: source_caps clamp, timer/resize bounds guards,
  fault-handler safe-off + fast reset, contract-relative sw OVP, docs, host tools) are all
  good and verified on hardware.

The field symptom "sometimes I must restart the charger" is a SEPARATE real issue — a
crash/latch interaction analysed in §5b/§6 of the handover; the charger-hang hardening
(fast reset + output-off fault handlers + boot loop-breakers, and the message-size bounds
guards as defense-in-depth) is in place.

### NEXT STEPS
1. `cd Firmware && make -j8 all` (clean incremental builds are safe now); flash (see Flash
   below); confirm COM15 enumerates and `python Tools/axxpd_selftest_full.py` -> 53/53.
2. Push `main`; send the PDF report via the AxxPdfTelegram tool at
   `C:\Users\Axel Johansson\Nextcloud\2_Project\00_AxxProjects\AxxPdfTelegram`.

(The historical `Documentation/HANDOVER_2026-08-01.md` bug-hunt notes were removed in the
2026-09-18 doc cleanup — the resolution is summarized above.)

---

## Build

Toolchain is the STM32CubeIDE 1.14.0 bundle (not on PATH by default):
```
GCC:  C:\ST\STM32CubeIDE_1.14.0\STM32CubeIDE\plugins\com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.13.3.rel1.win32_1.0.0.202411081344\tools\bin
MAKE: C:\ST\STM32CubeIDE_1.14.0\STM32CubeIDE\plugins\com.st.stm32cube.ide.mcu.externaltools.make.win32_2.2.0.202409170845\tools\bin
```
Build (add both to PATH first): `cd Firmware && make -j8 all` -> `build/AxxPD.elf`.
For a `.hex`: `arm-none-eabi-objcopy -O ihex build/AxxPD.elf build/AxxPD.hex`.
The Makefile now tracks header deps (`-MMD`), so incremental builds are reliable — but a
`make clean` is always the safe fallback. Keep CubeIDE working — do NOT replace the setup.

## Flash (SWD via ST-Link)
```
CLI: C:\ST\STM32CubeIDE_1.14.0\STM32CubeIDE\plugins\com.st.stm32cube.ide.mcu.externaltools.cubeprogrammer.win32_2.2.400.202601091506\tools\bin\STM32_Programmer_CLI.exe
# Full chip (bootloader + app): flash both binaries at their bases.
STM32_Programmer_CLI -c port=SWD mode=UR reset=HWrst -w build/AxxPD_boot.bin 0x08000000 -w build/AxxPD.bin 0x08006000 -v --start
# App-only iteration (bootloader already on-chip): AxxPD.bin at 0x08006000.
```
- The build patches `AxxPD.bin`'s header (size + CRC) so the bootloader accepts it; a raw
  `.bin` flashed at 0x08006000 without the patch still boots (dev images skip the CRC gate).
- **Erase fails on the 1st attempt, succeeds on retry** — loop the command 2–3×.
- `mode=UR` (connect-under-reset) is required. Read regs with `-r32 <addr> <bytes>` /
  `-coreReg PC`. Reset flags at RCC_CSR `0x40021094`.
- **Flash hazard:** halting a live PD sink at EPR/high voltage makes the charger latch VBUS
  off -> brownout mid-write -> brick. Only flash at a 5 V SPR / output-off state, or with
  external 3.3 V. Never flash while in EPR mode. (With external 3.3 V, SWD halt/debug is
  fully safe — that is how the 53/53 test build was verified.)

## Device
- AxxPD CDC serial: VID:PID `0483:5740` (typically COM15). Detect by VID:PID, not
  manufacturer string (Windows usbser reports "Microsoft").
- ST-Link: VID:PID `0483:3754` (COM3).

## Git conventions (MANDATORY)
- Commit author MUST be **`axel.johansson10@gmail.com`** (name "Axel Johansson").
  Use `git -c user.name="Axel Johansson" -c user.email="axel.johansson10@gmail.com"
  commit --author="Axel Johansson <axel.johansson10@gmail.com>" ...`.
- **Do NOT mention Claude anywhere in git commits** (overrides any default trailer).
- **Short commit messages.**
- Push only when the user asks. `origin/main` currently must stay a fast-forward.

## Layout
- `Firmware/` — CubeIDE project. `Core/Src` app; `axxpd_firmware/` PD glue + CLI;
  `pdsink/` vendored MIT PD stack (afsm FSM, ETL containers); `etl/` vendored ETL.
- `Tools/` — `axxpd_selftest_full.py` (full test), `charger_test.py`, `AxxPD_Dashboard.html`, `axxpd_fwup.py`, `ui_sim/` (host UI simulator).
- `Documentation/ui_classic.md` — current front-panel UI: rules and bench plan.
- `Documentation/ui_v3/` — previous front-panel UI v3 spec, research, renders, review history, bench plan.
- `Documentation/` — command reference, schematic, handover docs.
- Private dev repo `AxxPD_dev/` is separate/gitignored — do NOT touch from here.
