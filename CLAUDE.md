# AxxPD — Project Guide & Handover

USB-C PD 3.1 EPR bench power controller. STM32G491CCU6 (Cortex-M4F, 128 MHz).
A small custom bootloader lives at `0x08000000`; the **app is linked at `0x08006000`**
behind it (see `Firmware/bootloader/bl_layout.h`). `make all` builds both `AxxPD_boot.bin`
and the header-patched `AxxPD.bin`. Firmware update = the web dashboard's Firmware Update
panel or `python Tools/axxpd_fwup.py` (both drive `fwup` + the bootloader USB protocol),
or ROM DFU / SWD for recovery. NOTE: `fwup` refuses while the sink is in EPR mode even at
a 5 V contract (pdsink has no sink-initiated EPR exit) — `axxpd_fwup.py` auto-falls-back
to `reboot` first.

---

## CURRENT STATUS — read this first (2026-09-18)

**Protection redesign (rev 1.4) — firmware on branch `hardware_1_4` (commit `58fbc1c`),
reviewed but NOT hardware-tested; NOT pushed.** The output now switches off far faster on a
hard short. A discrete **INA310 fast-trip tier** (an analog current comparator on the existing
6.8 mΩ shunt) clamps the MOSFET gate in ~1 µs at ~13 A, on top of the existing LTC4368 breaker —
fast enough to keep the cable-side let-through under the charger's own short-circuit protection,
so a dead short no longer resets the whole unit (the current LTC4368-only board measured ~250 µs
to cut a near-short). Firmware adds: fault `FAULT_INA310` (13) — display "OCP (fast trip)",
CLI `INA310_FASTTRIP`, `fasttrips=` in `protect status`; new signals PA0 = INA310_ALERT (EXTI)
and PA2 = INA310_RST (driven LOW = transparent mode); **verify-before-latch** (the ISR only
records the event — the hardware clamp already acted — and the main loop re-reads INA228: ≥8 A
escalates to the fault/retry path, an ESD glitch rides through); and a **dV-progress adaptive
OCP retry** (a large capacitive load charges across many soft-start retries while a genuine dead
short latches in ~2). Builds clean (app 204 KB / 86 %); firmware version still v1.1.0 (bump when
finalized). The rev-1.4 PCB is being ordered — **nothing on the new tier is hardware-proven yet**;
the gating test is a 0 Ω short at 48 V across a charger fleet. **Do NOT run CubeMX regen** on the
`.ioc` (it is divergent and hand-maintained: PA0/PA2/PA1/SHDN). Full detail:
`AxxPD_dev/Documentation/HANDOVER_rev1_4_protection_2026-09-15.md` (private dev repo).

## CURRENT STATUS (2026-08-29)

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
- `Tools/` — `axxpd_selftest_full.py` (full test), `charger_test.py`, `AxxPD_Dashboard.html`.
- `Documentation/` — command reference, schematic, handover docs.
- Private dev repo `AxxPD_dev/` is separate/gitignored — do NOT touch from here.
