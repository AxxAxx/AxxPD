[![Build Firmware](https://github.com/AxxAxx/AxxPD/actions/workflows/build.yml/badge.svg)](https://github.com/AxxAxx/AxxPD/actions/workflows/build.yml)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0)

<img src="./Documentation/logo.png" alt="AxxPD" width="200"/>

# AxxPD

AxxPD turns any USB-C PD charger into a programmable bench power supply. It negotiates the best voltage the charger offers — anywhere from 3.3 V to 48 V and up to 240 W — and delivers it through XT30 and 4 mm shrouded banana outputs, with 20-bit measurement, multi-layer hardware protection, a 1.47" color display, and SCPI automation over USB.

Built for embedded developers, ham radio operators, RC/drone hobbyists and electronics enthusiasts. The firmware runs on an [STM32G491CCU6](https://www.st.com/en/microcontrollers-microprocessors/stm32g491ce.html) and is open source under the GPL-3.0 license.

An assembled unit is available through [Crowd Supply](https://www.crowdsupply.com/) (campaign coming soon).

![AxxPD](./Documentation/photos/AxxPD.jpg)

## Features

- USB-C PD 3.1 EPR sink — Fixed, PPS and AVS modes. Available voltages and power depend on the connected charger.
- 20-bit voltage/current/power monitoring (INA228, 6.8 mΩ shunt).
- Multi-layer hardware protection with sub-microsecond response — see [Protection](#protection).
- 1.47" 320×172 IPS display (ST7789V) with 4-button navigation and six screens.
- USB-CDC command interface (SCPI + shortcuts) and 20 Hz CSV telemetry.
- Browser-based WebSerial dashboard — live readout, chart and CSV recording, zero install.
- Programmable presets (5 slots) and voltage sequencing, stored in flash.
- Energy tracking (INA228 Wh/Ah accumulators) and an adjustable current trip limit (also sent to the charger in PPS).
- CNC aluminium enclosure with magnetic mount; dual XT30 + 4 mm banana outputs.

## Specifications

| Parameter | Value |
|-----------|-------|
| Input | USB-C PD 3.1 EPR (3.3–48 V, up to 5 A) |
| PD modes | Fixed PDO, PPS (3.3–21 V), AVS (15–48 V) |
| Max power | 240 W (charger dependent) |
| Measurement | 20-bit, ~1 mV / ~0.1 mA resolution (INA228, 6.8 mΩ) |
| OVP | LTC4368 (~55 V) + COMP1/DAC backup |
| OCP | INA310 fast-trip (~13 A, ~1 µs) + LTC4368 breaker (~7.4 A) + INA228 ALERT backup |
| Display | 1.47" 320×172 IPS TFT (ST7789V, SPI) |
| Outputs | XT30 female + 4 mm shrouded banana (parallel) |
| MCU | STM32G491CCU6 (Cortex-M4F, 128 MHz, 256 KB flash) |
| Enclosure | CNC aluminium, magnetic mount, 93 × 49 × 20 mm |

## Getting Started

Plug a USB-C PD charger into AxxPD. After the splash screen, the **boot PDO selector** lists the voltages your charger supports — use **UP/DOWN** to pick one and **SELECT** to confirm (or wait 10 s for a safe auto-select of ≤ 20 V). The **Dashboard** then shows live V/I/W.

The four buttons are **−** and **+** (previous/next screen, or change the value you are setting), **SELECT** (click: go in or cancel; hold: confirm) and **ON/OFF** (output on/off; long: always off). The output starts **OFF**; the status bar turns green when it is live. See [User Interface](#user-interface) below.

To control it from a PC, connect a USB-C data cable and open [the dashboard](./Tools/AxxPD_Dashboard.html) in Chrome or Edge 89+ (WebSerial required), or use any serial terminal at 115200 baud and type `help`.

**Safety:** verify the voltage before connecting a load; output is OFF by default; the device warns at 60 °C and shuts down at 85 °C; a fault screen must be cleared with SELECT (POWER is blocked during a fault). Maximum output is limited by your charger.

## Protection

Independent protection layers, fastest first. The hardware layers act autonomously, without firmware.

| # | Component | Response | Function |
|---|-----------|----------|----------|
| 1 | SMBJ58A TVS | < 1 ns | Passive VBUS clamp (~64 V) |
| 2 | TPD4S480 | ~100 ns | CC/SBU short-to-VBUS disconnect (48 V EPR rated) |
| 3 | INA310 fast-trip | ~1 µs | Fast over-current — comparator + gate clamp cut the output at ~13 A on a hard short, autonomously (no firmware) |
| 4 | LTC4368 OVP | ~6 µs | Primary over-voltage (~55 V trip) |
| 5 | LTC4368 OCP | ~8 µs | Primary over-current breaker (50 mV / 6.8 mΩ ≈ 7.4 A), latch-off |
| 6 | INA228 ALERT | ~150 µs | Backup OCP (configurable), EXTI disables output |
| 7 | COMP1 + TIM15 | ~275 µs | Backup OVP — comparator forces SHDN low, no CPU |
| 8 | Firmware poll | ~1–10 ms | Thermal, energy and timer limits |
| 9 | SHDN pull-down | passive | Fail-safe — output defaults OFF if MCU/LTC4368 unpowered |

The LTC4368 hot-swap controller drives back-to-back MOSFETs; the COMP1/DAC backup OVP threshold tracks the negotiated voltage. The **INA310 fast-trip tier** clamps a hard output short in about a microsecond — fast enough that the charger's own protection never trips, so a dead short no longer resets the whole unit. Firmware adds three behaviours on top: **verify-before-latch** (a fast-trip is checked against the INA228 before it becomes a fault, so a harmless ESD transient rides through instead of latching), **output-voltage-progress OCP retry** (a large capacitive load is allowed to charge across several soft-start retries while a genuine dead short still latches promptly), charger-disconnect shutoff, and a 1.5 s output-toggle cooldown.

## User Interface

One rule set on every screen:

| | − / + | SELECT click | SELECT hold |
|---|---|---|---|
| **Browsing** (grey tab bar) | Previous / next screen | Enter the screen | — |
| **Changing something** (yellow bar) | Change the value or move the cursor | Cancel, nothing changed | Confirm |

The yellow bar always says what a click and a hold will do, and fills while you hold. Nothing is sent to the charger or saved before the hold. After 10 s without a key press, the change is cancelled. **ON/OFF** only ever switches the output.

Six screens:

1. **DSH** — large V/I/W readout with CC/CV indication. SELECT edits the voltage, SELECT again the current, SELECT once more cancels; a hold applies both.
   - **LIM** is a trip limit: the output switches off at about 1.15× the value. In PPS the value is also sent to the charger, and some chargers then limit the current themselves. AxxPD has no regulator of its own, so it cannot hold a short at the limit.
   - Inside the charger's PPS/AVS range the output stays on and moves to the new voltage in small steps, about 2 V per second.
   - Any other voltage turns the output off first. "Output goes OFF" warns you before you confirm.
2. **PDO** — what the charger offers, including EPR and AVS. A green bar marks the entry in use.
3. **GRP** — rolling V/I plot, one sample per pixel for smooth scrolling, with a 5/10/30/60 s window. All four record in the background, so −/+ previews each one at once. Optional **autoscale current** (Settings > Display) zooms the current axis to 2× the load current, sampled 1 s after output-on, instead of the charger's maximum, so small loads stay readable.
4. **PRE** — five presets. Hold to use one, or to save the present V/I into an empty slot.
5. **NRG** — session runtime, Wh/Ah, plus average and peak I/P. SELECT, then hold, resets them.
6. **SET** — Settings (Mode, Display, Sound, Protection, Tools, Calibration, System). SELECT opens a group or a setting, −/+ change it, a hold saves it. "Back" is the last row of each list (press − on the first row to jump there).

**Lock:** hold **−** and **+** together for 1 s, or use Settings > "Lock keys now". While locked, any key shows how to unlock, and ON/OFF can still turn the output off.

Destructive actions (Load defaults, Save & reboot, Clear presets, counter reset, Self-test) ask for confirmation: click = No, hold = Yes.

Defaults: output OFF at boot, OCP 5.5 A, OVP 55 V, 3-retry, 10 s graph window. Settings persist in the last 2 KB flash page (magic + CRC).

## Command Interface

AxxPD exposes both interactive shortcuts and full SCPI over USB-CDC (115200 baud). See the **[complete command reference](./Documentation/AxxPD_Command_Reference.md)** for every command, the SCPI subsystems, scripting examples and the telemetry format.

| Command | Description |
|---------|-------------|
| `list` | List available source PDOs |
| `set <V> [A]` | Set voltage (auto-selects the best PDO type) |
| `setpps <V> [A]` / `setavs <V>` | PPS / AVS (EPR) request |
| `on` / `off` | Enable / disable output |
| `epr` / `spr` | Enter / leave EPR mode |
| `meas` | Voltage, current, temperatures + I²C diagnostics |
| `stream on [hz]` / `off` | CSV telemetry (default 20 Hz, up to 1 kHz) |
| `protect ocp\|ovp <val>` / `status` / `clear` | Protection control |
| `seq add <V> <ms>` / `run` / `stop` | Voltage sequencing |
| `selftest` · `reboot` | Self-test · reboot |
| `fwup` · `dfu` | Enter custom bootloader (web updater) · enter ROM DFU |

## Testing

Two host-side tools in `Tools/` (Python + pyserial) drive the device over USB-CDC and need **no load connected**:

```bash
python Tools/charger_test.py         # verify PD negotiation across all levels
python Tools/axxpd_selftest_full.py  # full standalone feature test (colour report, CI-friendly)
```

`axxpd_selftest_full.py` writes a timestamped pass/fail report and exits non-zero on failure.

`Tools/ui_sim/run_sim.sh` is a host simulator for the front panel. It compiles the real UI, button and settings code with gcc, then runs scripted scenarios and a random fuzz, and saves screenshots. It needs no hardware.

## Firmware Update

A small custom bootloader lives at `0x08000000`; the application runs from `0x08006000` behind it. Three ways to update, easiest first:

- **Web dashboard (recommended)** — open `Tools/AxxPD_Dashboard.html` in Chrome/Edge, connect, expand **Firmware Update**, and drop a released `AxxPD.bin`. The dashboard reboots the device into the bootloader over USB and flashes it — no button holding, no extra tools. It validates the image header/CRC before touching the device, and a failed transfer leaves the device waiting safely in update mode for a retry.
- **Command line** — `python Tools/axxpd_fwup.py [AxxPD.bin]` (pyserial) drives the same USB bootloader protocol without a browser; useful for scripted or CI updates. Defaults to `Firmware/build/AxxPD.bin`.
- **USB DFU** — for recovery, hold the boot button while applying power (or send `dfu` over serial) to enter the STM32 ROM bootloader, then flash with [STM32CubeProgrammer](https://www.st.com/en/development-tools/stm32cubeprog.html) or `dfu-util`. Write the bootloader at `0x08000000` and the app at `0x08006000`.
- **SWD** — connect an ST-Link to the SWD pads and flash both images:
  ```
  STM32_Programmer_CLI -c port=SWD mode=UR reset=HWrst -w AxxPD_boot.bin 0x08000000 -w AxxPD.bin 0x08006000 -v -rst
  ```

## Building

Import `Firmware/` into STM32CubeIDE, or build from the command line with `arm-none-eabi-gcc` on your PATH:

```bash
cd Firmware && make -j
```

Output is `build/AxxPD.elf`; `-Os`, ~77 % of the 256 KB flash.

## Repository Structure

```
Firmware/         STM32G491 firmware (C/C++17, CubeIDE project)
  axxpd_firmware/ Application code (GPL-3.0)
  Core/ Drivers/  HAL, CMSIS, LCD driver, uGUI
  pdsink/ etl/    USB-PD stack + Embedded Template Library (MIT)
Tools/            WebSerial dashboard, host-side test scripts, UI simulator (ui_sim/)
Documentation/    Schematic (SVG), command reference, photos, UI design record (ui_v3/)
```

The schematic is published as [SVG](./Documentation/AxxPD_Schematic.svg) for reference.

## Licensing

The **firmware is open source** under the [GPL-3.0](LICENSE), with the full toolchain (Makefile, linker script, CubeIDE project) included so you can build and flash it yourself. The **PCB and enclosure design files are proprietary** and not part of this repository; the schematic is published for reference only.

"AxxPD" is a trademark of Axel Johansson. Derivatives may state they are "based on AxxPD" but must not use "AxxPD" as a product name — see [NOTICE](NOTICE).

### Third-party components

| Component | License |
|-----------|---------|
| [pdsink](https://github.com/pdsink/pdsink) — USB-PD stack | MIT |
| [ETL](https://github.com/ETLCPP/etl) — Embedded Template Library | MIT |
| [uGUI](https://github.com/AxxAxx/uGUI) — graphics library | Custom permissive |
| STM32 HAL / USB Device Library | BSD-3-Clause |
| CMSIS | Apache-2.0 |

## Disclaimer

AxxPD is provided as-is, with no warranty. It handles up to 48 V / 5 A — always verify your setup before enabling the output. The author accepts no liability for any harm or loss resulting from its use.

[![Stargazers over time](https://starchart.cc/AxxAxx/AxxPD.svg?variant=adaptive)](https://starchart.cc/AxxAxx/AxxPD)
