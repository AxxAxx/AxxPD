# AxxPD Command Reference

AxxPD provides a dual-layer command interface over USB CDC serial (115200 baud). Commands can be sent from any serial terminal, the built-in WebSerial dashboard (`Tools/AxxPD_Dashboard.html`), or programmatically via SCPI.

**Connection:** USB-C data port. The command interface is always available; no setting has to be enabled.

**Echo:** the interface echoes every character it receives (it is also an interactive terminal), so the first line a script reads back after sending a command is the command itself. Skip the echo (and blank lines) before parsing a response -- see [Scripting Examples](#scripting-examples).

**DTR required:** AxxPD only emits CDC output while the host has the port open with DTR asserted. Serial libraries (pyserial) and terminal programs assert DTR on open by default; if you see no responses or events, check that your client raises DTR.

**Conventions:**
- Commands are case-insensitive
- Numeric arguments accept V/mV/A/mA suffixes (e.g. `setpps 7500mV 2A`). Numbers are plain decimals: hex (`0x10`), exponents (`1e1`) and anything after the unit (`5Volts`) are rejected
- Multiple commands can be chained with `;` (e.g. `mode avs; set 24V`)
- Lines prefixed with `#` are asynchronous events (not command responses)
- SCPI commands start with `*` or `:`; everything else is a shortcut command

## Table of Contents

- [Quick Start](#quick-start)
- [Shortcut Commands](#shortcut-commands)
  - [State Inspection](#state-inspection)
  - [Voltage Control](#voltage-control)
  - [Mode Control](#mode-control)
  - [Output Control](#output-control)
  - [Protection](#protection)
  - [Sequences](#sequences)
  - [Data Streaming](#data-streaming)
  - [Diagnostics](#diagnostics)
- [SCPI Commands](#scpi-commands)
  - [IEEE 488.2 Common Commands](#ieee-4882-common-commands)
  - [:OUTPut](#output)
  - [:SOURce](#source)
  - [:MEASure](#measure)
  - [:PD](#pd)
  - [:SYSTem](#system)
  - [:CONFigure](#configure)
- [Asynchronous Events](#asynchronous-events)
- [Data Stream Format](#data-stream-format)
- [Scripting Examples](#scripting-examples)

---

## Quick Start

A typical interactive session:

```
list                    # see what PDOs the charger offers
setpdo 3                # select 15V fixed PDO
on                      # enable output
meas                    # read voltage, current, temperatures
setpps 9V 3A            # switch to PPS 9V / 3A
epr                     # enter EPR mode (list expands to include 28-48V)
setavs 24V              # select EPR AVS 24V
rst                     # renegotiate back to 5V
off                     # disable output
```

---

## Shortcut Commands

Short, human-friendly commands for interactive use. These are the primary interface.

### State Inspection

| Command | Description | Example Response |
|---------|-------------|------------------|
| `list` (alias `pdos`) | List available source PDOs (SPR only until EPR entered) | `1,FIXED,5.000,3.000,SPR` |
| `list all` | List all PDOs including EPR (auto-enters EPR if capable) | Includes PDO8+ |
| `ct` (alias `contract`) | Show the active contract | `PDO4,FIXED,20.000V,3.000A,SPR` |
| `meas` | Measured V, I, die/NTC temperatures + I2C diagnostics | `V=20.012 I=0.000 Tdie=32.5C Tntc=28.3C i2c=0 s=32 e=0x0` |
| `fault` (alias `faults`) | Show fault status (same as `protect status`) | `fault=0 src=0` (+ counter lines) |
| `help` / `h` / `?` | Print built-in command reference | |

**`meas` format:** `V=%.3f I=%.3f Tdie=%.1f<u> Tntc=%.1f<u> i2c=%d s=%lu e=0x%lX` where `<u>` is `C` or `F` per the temperature-unit setting, `i2c` is the HAL status of the INA228 read, and `s`/`e` are the I2C peripheral state and error code. Note that `meas` does **not** report power, Wh or Ah -- use `:MEAS:ALL?` (CSV incl. W/Wh/Ah) or `stream on` for those.

### Voltage Control

| Command | Description | Notes |
|---------|-------------|-------|
| `setpdo <N>` | Request fixed PDO at slot N (1-11) | N >= 8 auto-enters EPR. A slot that is not advertised, or is a PPS/AVS APDO, is refused with a message (use `setpps` / `setavs`) |
| `setpps <V> [<I>]` | SPR PPS at V volts, optional current limit | 20 mV voltage step, 50 mA current step |
| `setavs <V>` | EPR AVS at V volts | 100 mV effective step. Requires `epr` first |
| `set <V> [<I>]` | Auto-select best PDO type for voltage V | Filtered by current `mode` setting. Auto-enters EPR when V > 21 V and the source is EPR-capable. An invalid current rejects the whole command |
| `mode AUTO\|FIX\|PPS\|AVS` | Set PDO type filter for `set` command | Default: AUTO. Only `mode` / `:SOUR:MODE` change it (`setpps` / `setavs` do not) |

**Voltage examples:**
```
setpdo 1                # 5V fixed
setpdo 4                # 20V fixed
setpps 7.5V 2A          # PPS 7.5V / 2A
setpps 11V              # PPS 11V (keeps current unchanged)
setavs 24V              # EPR AVS 24V
setavs 27.5V            # EPR AVS 27.5V
set 12V                 # auto-select: finds best PDO for 12V
set 9V 2A               # auto-select with current limit
```

### Mode Control

| Command | Description | Notes |
|---------|-------------|-------|
| `epr` | Enter EPR mode | Resets target to 5V; use `setpdo`/`setavs` next. Auto-retries entry (some sources ignore the first `EPR_Mode(Enter)`) |
| `spr` | Cancel a pending EPR entry / auto-retry | Does **not** leave an EPR session that is already active (the PD stack has no sink-initiated EPR exit) -- it then prints a notice; EPR ends when the cable is replugged or the unit reboots (`reboot`) |
| `rst` | Renegotiate to 5V PDO1 | Also disables the output. Stays in EPR if already entered (replug or `reboot` to leave). Not a hard reset -- unplug for full link reset |

### Output Control

| Command | Description |
|---------|-------------|
| `on` | Enable output (LTC4368 SHDN HIGH). Blocked during the 1.5 s toggle cooldown or thermal cooldown |
| `off` | Disable output (LTC4368 SHDN LOW) |
| `lock` | Lock UI buttons |
| `unlock` | Unlock UI buttons |
| `clear` | Clear active fault and reset fault state |

### Protection

| Command | Description |
|---------|-------------|
| `protect` or `protect status` | Show current fault state and source (`fault=<n> src=<n> [NAME]`) |
| `protect ocp <A>` | Set over-current protection threshold (0.1-6 A, default 5.5 A) |
| `protect ovp <V>` | Set over-voltage protection threshold (5-55 V, default 55 V) |
| `protect clear` | Clear fault latch |

`prot` is accepted for `protect`; `stat` and `clr` are accepted for the `status` / `clear` sub-commands. Thresholds persist to flash settings; `:CONF:OCP?` / `:CONF:OVP?` query the stored values.

**`protect status` output** (four lines):

```
fault=<0|1> src=<n> [NAME]
fasttrips=<n>                  INA310 fast-trip events since boot
ovpglitches=<n> ovplatch=<n>   COMP1 OVP transients rejected; last OVP latch reason (0 none, 1 sustained, 2 glitch burst)
ccglitches=<n> ocpglitches=<n> TPD4S480 FLT / INA228 OCP-alert transients rejected
```

The output can also switch off **without** a latched fault when the charger changes the contract voltage on its own while the output is on (for example after re-sending its capabilities): the display shows "PD voltage changed-OFF" and, with the stream on, `#EVT PD_VCHANGE_OFF <mV>` is emitted. Re-enable with `on` after checking the voltage.

`NAME` is one of `INA228_OCP`, `COMP1_OVP` (hardware comparator OVP), `SW_OVP` (contract-relative software OVP, 1 s sustained), `LTC4368`, `INA310_FASTTRIP`, `VOUT_LOST`, `TPD4S480`, `LM5166_PG`, `OPP`, `TIMER`, `AH_LIMIT`, `WH_LIMIT`, `CHARGE_COMPLETE`, `THERMAL`.

COMP1 OVP and TPD4S480 faults are *confirmed before latching* (ESD immunity): a COMP1 trip must persist ≥1–2 ms (or 5 transients within 100 ms) a TPD4S480 FLT ≥5 ms and an INA228 OCP alert ≥2 ms (the alert is latched in the INA228, so a real over-limit always persists); shorter transients are discarded and counted in `ovpglitches` / `ccglitches` / `ocpglitches`. The LTC4368 hardware OVP (~55 V) still acts in microseconds.

### Sequences

Programmable voltage sequences with configurable step times.

| Command | Description |
|---------|-------------|
| `seq add <V> <t_ms>` | Add a voltage step (voltage in V, dwell time in ms). Legacy 3-arg form: `seq add <mV> <mA> <t_ms>` (plain non-negative integers, 0-6000 mA) |
| `seq clear` | Clear all sequence steps (rejected while running) |
| `seq list` | List current sequence steps |
| `seq run` | Execute the voltage sequence (non-blocking; prints a measurement after each step) |
| `seq stop` | Stop a running sequence |

Maximum 16 steps; voltage must be 3.3-48 V and dwell time > 0 ms.

**Sequence example:**
```
seq clear
seq add 5V 2000         # 5V for 2 seconds
seq add 12V 3000        # 12V for 3 seconds
seq add 20V 5000        # 20V for 5 seconds
seq run                 # execute the sequence
```

### Data Streaming

| Command | Description |
|---------|-------------|
| `stream on [rate_hz]` | Enable CSV data streaming (default 20 Hz, 1-1000 Hz, e.g. `stream on 100`) |
| `stream off` | Disable data streaming |
| `stream` | Toggle streaming at the current rate |

When streaming is enabled, lines prefixed with `#S` are emitted at the configured rate. See [Data Stream Format](#data-stream-format) for the field layout.

### PD Message Trace

| Command | Description |
|---------|-------------|
| `pdtrace on` | Enable live PD protocol tracing (resets counters, flushes the ring) |
| `pdtrace off` | Disable tracing |
| `pdtrace` | Query status: `PDTRACE <ON\|OFF> captured=<n> lost=<n> dropped=<n>` (does **not** toggle) |

When enabled, every sent/received PD message (except GoodCRC) is emitted as an unsolicited line:

```
#PD <t_ms> <RX|TX> <SOP|SOPP> <hdr> <NAME> <ndo>[ <do0>]    e.g. #PD 43267 TX SOP 2889 EPR_Request 2 3144B12C
#PD <t_ms> <RX|TX> HARDRESET                                 (hard reset signaling)
#PD <t_ms> OVF <n>                                           (trace ring overflowed, n messages lost)
```

`t_ms` = device ms since boot, `hdr` = raw 16-bit PD header (hex), `NAME` = decoded message type, `ndo` = data-object count, `do0` = first data object (hex; for extended messages its low 16 bits are the extended header). `SOPP` marks SOP' (cable) traffic. Capture covers SOP + SOP' RX, all TX including cable-emulation VDM replies, and hard resets in both directions. Tracing is default-off, is **not** persisted, and auto-disables when the host closes the CDC port (DTR drop), so scripted tools never see `#PD` chatter. Messages are captured in a 32-entry ISR-safe ring and drained at up to 4 lines per main-loop pass; `lost` counts ring overwrites, `dropped` counts lines abandoned on a stalled host. The web dashboard's **PD Trace** panel displays these lines and annotates the chart with negotiation markers (Request/Accept/PS_RDY, EPR entry, hard resets, contract changes).

### Diagnostics

| Command | Description |
|---------|-------------|
| `selftest` (alias `test`) | Walk all advertised PDOs and report pass/fail per step. The confirm (`OK`) must be on its own line; aborts on any fault or if the output is switched off |
| `diag` | One line of reset/crash diagnostics from backup registers: `rst=<flags>[(crash)] boots=N stage=<last boot stage of previous boot> fault=<type> nfault=N fault_pc lr cfsr hfsr bl_mbox=N ecc_set=N vin=<charger VBUS mV, -1 = n/a>`. Stages: 1 pre-PD, 2 PD done, 3 clock switched, 4 selector, 5 settle done, 6 main loop |
| `reboot` | Turns the output off, flushes pending settings (skipped in EPR), then full MCU reset (NVIC) |
| `fwup` (aliases `fwupd`, `bootloader`) | Step down to 5 V, then enter the custom AxxPD bootloader for a USB firmware update via the web dashboard or `Tools/axxpd_fwup.py`. Replies `+FWUP` and resets, or `-FWUP <reason>` if it cannot reach a 5 V contract. If no host talks to the bootloader for 30 s (and no erase has started) it resets back into the app. In EPR mode (entered on every boot with an EPR charger, to list 28 V+; the PD stack has no sink-initiated EPR exit) it replies `+FWUP leaving EPR via reboot...`, reboots, negotiates a plain 5 V SPR contract with no EPR/USB, then enters the bootloader by itself (needs the PC data port powering the board, which it does during an update) |
| `dfu` | Jump to the STM32 ROM (system memory) DFU bootloader for recovery via USB DFU / USART1. Refused while the output is on or in EPR. Power cycle or reset to return to AxxPD |
| `trace on\|off` | Enable/disable diagnostic prints ([CC]/[RX]/[TX]/[UCPD] + PE state trace / `#EVT PE_STATE`). `trace` alone queries the state |
| `stat` | Dump UCPD ISR counters (TX ok/fail/requests, RX msgend/err/ovr/etc.) |

**Hardware test commands** (bench/bring-up diagnostics, no arguments):

| Command | Description |
|---------|-------------|
| `gpio` | Read the four button GPIO pins once |
| `btntest` (alias `btnt`) | Poll raw button state for 5 seconds |
| `i2cscan` | Scan the I2C3 bus and list responding addresses |
| `ina228diag` (alias `ina228`) | Reset I2C3, probe the INA228 and dump its registers |
| `lcdtest` (alias `lcdt`) | Low-level SPI display test (draws red pixels) |
| `colortest` | Draw labeled color swatches (blocks until a button is pressed) |
| `swaptest` | LCD byte-order test, Fill vs DrawPixel (blocks until a button is pressed) |
| `buzzsweep` | Sweep the buzzer 700-1500 Hz in 100 Hz steps |

**Selftest:** Walks every advertised PDO: one step per Fixed PDO, min/mid/max for each PPS and AVS APDO, plus 5 random voltage steps. Auto-enters EPR if the source supports it. Takes roughly 20-60 seconds. `selftest` first prints a safety warning and waits for a confirmation line — type `OK` to start (anything else aborts). Do not have a load on VBUS during the test (the output voltage jumps between all PDO voltages). The output bleed resistor is engaged during the run so the reported measurements track VBUS on downward steps. Responds with PASS/FAIL per step (judged on the negotiated contract) and prints the measured voltage for each.

**Host-side test tools:** for automated bench/CI validation over this command interface (no load required), the repository ships `Tools/charger_test.py` (walks every PDO and checks voltage tolerance) and `Tools/axxpd_selftest_full.py` (a comprehensive standalone feature test: SCPI plumbing, capability discovery, the full voltage sweep with per-step measured voltages, measurements, output control, protection configuration, EPR mode, the fault log and the telemetry stream). Both write a timestamped report and exit non-zero on failure. See the README "Testing" section.

---

## SCPI Commands

Standard Commands for Programmable Instruments. Use these for automated scripting. SCPI commands accept both short and long forms (the uppercase letters in the canonical spelling are the short form).

### IEEE 488.2 Common Commands

| Command | Description |
|---------|-------------|
| `*IDN?` | Returns identification string: `AxxPD,USBPD-Sink,<serial>,<version>` -- the serial field is the MCU's 96-bit unique device ID as 24 hex digits |
| `*RST` | Reset to 5V PDO1 and disable output (equivalent to `rst`) |
| `*CLS` | Clear error queue and status |
| `*OPC?` | Returns `1` when the last voltage request has settled, `0` if still pending |
| `*WAI` | Block until operation complete; prints `OK`, or `TIMEOUT` after 5 seconds with the output off / **300 ms with the output on** (protection is not serviced while it blocks). With the output on, poll `*OPC?` instead |

### :OUTPut

| Command | Description |
|---------|-------------|
| `:OUTP ON` or `:OUTP 1` | Enable output |
| `:OUTP OFF` or `:OUTP 0` | Disable output |
| `:OUTP?` | Query output state (returns `1` or `0`) |

### :SOURce

| Command | Description |
|---------|-------------|
| `:SOUR:VOLT <value>` | Set target voltage (3.3-48 V). Rejected (error -222 plus a message) when no advertised PDO allowed by the `mode` filter provides it -- EPR voltages need `:PD:MODE EPR` first |
| `:SOUR:VOLT?` | Query target voltage |
| `:SOUR:CURR <value>` | Set target current limit (0-6 A) |
| `:SOUR:CURR?` | Query target current |
| `:SOUR:MODE <mode>` | Set PDO type filter (AUTO/FIX/PPS/AVS) |
| `:SOUR:MODE?` | Query current mode |
| `:SOUR:APPL` | Apply pending voltage/current changes |

### :MEASure

| Command | Description | Response Format |
|---------|-------------|-----------------|
| `:MEAS:VOLT?` | Measured VBUS voltage | Volts, `%.3f` |
| `:MEAS:CURR?` | Measured current | Amps, `%.3f` |
| `:MEAS:ALL?` | All measurements | Unlabeled CSV: `<V>,<I>,<W>,<Wh>,<Ah>,<Tdie>,<Tntc>` (e.g. `20.012,1.503,30.078,0.1234,0.0062,32.5,28.3`) |
| `:MEAS:POW?` | Measured power | Watts, `%.3f` |
| `:MEAS:TEMP?` | INA228 die and board NTC temperatures | CSV: `<Tdie>,<Tntc>` (`%.1f`, unit per temp setting) |
| `:MEAS:ENER?` | Energy accumulators | CSV: `<Wh>,<Ah>` (`%.4f`) |
| `:MEAS:ENER:RES` | Reset energy counters (also resets the Energy screen's session runtime and peak stats) | `Energy counters reset` |

### :PD

| Command | Description |
|---------|-------------|
| `:PD:MODE EPR` | Enter EPR mode |
| `:PD:MODE SPR` | Cancel a pending EPR entry / auto-retry. Does not leave an active EPR session (see `spr`) |
| `:PD:MODE?` | Query current PD mode (returns `EPR` or `SPR`) |
| `:PD:CONTR?` | Query active contract |
| `:PD:PDO?` | List available PDOs |
| `:PD:PDO? ALL` | List all PDOs including EPR (auto-enters EPR; `EPR` is accepted as a synonym for `ALL`) |
| `:PD:PDO:COUN?` | Query PDO count |
| `:PD:PDO:LIST?` | List PDOs (explicit; also accepts `ALL`/`EPR`) |
| `:PD:PDO<n>?` | Query single PDO by index |

### :SYSTem

| Command | Description |
|---------|-------------|
| `:SYST:HELP?` | Print built-in command reference |
| `:SYST:ERR?` | Pop one entry from the SCPI error queue (`<code>,"<message>"`, or `0,"No error"`) |
| `:SYST:EVEN ON\|OFF` | Enable/disable unsolicited `#EVT` event notifications (default ON) |
| `:SYST:EVEN?` | Query whether event notifications are enabled (`ON`/`OFF`) |
| `:SYST:TRAC ON\|OFF` | Enable/disable diagnostic trace (query with `:SYST:TRAC?`) |
| `:SYST:REB` | Reboot MCU |
| `:SYST:FWUP` | Enter the custom AxxPD bootloader (web dashboard update) |
| `:SYST:DFU` | Enter the STM32 ROM DFU bootloader (recovery) |
| `:SYST:TEST` | Run self-test (requires the same `OK` confirmation as `selftest`) |
| `:SYST:LOCK ON\|OFF` | Lock/unlock UI |
| `:SYST:LOCK?` | Query lock state (returns `1` or `0`) |

### :CONFigure

| Command | Description |
|---------|-------------|
| `:CONF:OCP <value>` | Set OCP threshold, 0.1-6 A, stored in 100 mA steps (default 5500 mA). Units: an `A`/`mA` suffix is always honoured; a **bare number up to 6 is amps, above 6 is milliamps**, so the value returned by the query can be written back (`:CONF:OCP 3`, `:CONF:OCP 3000` and `:CONF:OCP 3A` all mean 3 A; `:CONF:OCP 500` is 0.5 A). Replies `OK`; an out-of-range value is rejected with error -222 and an `Error:` line (never clamped) |
| `:CONF:OCP?` | Query OCP threshold -- returns **milliamps** (e.g. `5500`) |
| `:CONF:OVP <value>` | Set OVP threshold, 5-55 V, stored in 1 V steps (default 55000 mV). Units: a `V`/`mV` suffix is always honoured; a **bare number up to 55 is volts, above 55 is millivolts** (`:CONF:OVP 20` = `:CONF:OVP 20000` = 20 V). Replies `OK`; out-of-range values are rejected with error -222 |
| `:CONF:OVP?` | Query OVP threshold -- returns **millivolts** (e.g. `55000`) |
| `:CONF:OPP?` | Query OPP threshold (100 mW units; query only) |
| `:CONF:WH?` | Query energy limit (mWh; query only) |
| `:CONF:AH?` | Query charge limit (mAh; query only) |
| `:CONF:CC?` | Query charge-complete detection (`<mA threshold>,<seconds>`; query only) |

---

## Asynchronous Events

Events are emitted automatically when state changes. All event lines are prefixed with `#EVT`.

| Event | Description | Example |
|-------|-------------|---------|
| `#EVT PDO_COUNT <n>` | Number of available PDOs changed | `#EVT PDO_COUNT 7` |
| `#EVT PDO <line>` | PDO details (emitted once on first cap reception) | `#EVT PDO 1,FIXED,5.000,3.000,SPR` |
| `#EVT EPR_CAPABLE <0\|1>` | Source EPR capability | `#EVT EPR_CAPABLE 1` |
| `#EVT PD_MODE <EPR\|SPR>` | PD mode changed | `#EVT PD_MODE EPR` |
| `#EVT CONTRACT <info>` | Active contract changed | `#EVT CONTRACT PDO4,FIXED,20.000V,3.000A,SPR` |
| `#EVT CONTRACT NONE` | No active contract | |
| `#EVT PE_STATE <id>` | PE state machine transition (trace mode only) | `#EVT PE_STATE 12` |
| `#EVT EPR_FAILED` | EPR entry was given up after the automatic retries / recoveries; the unit stays in SPR | |
| `#EVT PD_VCHANGE_OFF <mV>` | The output was switched off because the source changed the contract voltage unrequested; `<mV>` is the new contract voltage (emitted while the stream is on) | `#EVT PD_VCHANGE_OFF 15000` |
| `#EVT I2C_RECOVER <n>` | The INA228 I2C bus was recovered after repeated read failures; `<n>` counts recoveries (emitted while the stream is on) | `#EVT I2C_RECOVER 1` |

---

## Data Stream Format

When streaming is enabled, lines with the prefix `#S` are emitted at the configured rate -- 20 Hz by default, 1-1000 Hz with `stream on <rate_hz>`:

```
#S <V>,<I>,<W>,<Wh>,<Ah>,<Tdie>,<Tntc>,<output>
```

| Field | Description | Unit | Format |
|-------|-------------|------|--------|
| V | VBUS voltage | Volts | `%.3f` |
| I | Load current | Amps | `%.3f` |
| W | Power | Watts | `%.3f` |
| Wh | Accumulated energy | Watt-hours | `%.4f` |
| Ah | Accumulated charge | Amp-hours | `%.4f` |
| Tdie | INA228 die temperature | deg C (always, regardless of the temperature-unit setting) | `%.1f` |
| Tntc | Board NTC temperature | deg C (always) | `%.1f` |
| output | Output state | 0 or 1 | `%u` |

**Example:**
```
#S 20.012,1.503,30.078,0.1234,0.0062,32.5,28.3,1
```

---

## Scripting Examples

The interface echoes each command, and asynchronous `#EVT` / `#S` / `#PD` lines can arrive at any time, so read responses through a small helper that skips the echo, blank lines and `#` lines:

```python
import serial, time
ser = serial.Serial('COM3', 115200, timeout=0.2)   # pyserial asserts DTR on open

def cmd(line, wait=1.0):
    """Send one command; return its response lines (echo and # events removed)."""
    ser.reset_input_buffer()
    ser.write((line + '\r\n').encode())
    out, deadline = [], time.time() + wait
    while time.time() < deadline:
        s = ser.readline().decode(errors='replace').strip()
        if s and s != line and not s.startswith('#'):
            out.append(s)
    return out
```

**Python -- read voltage and current:**
```python
print(cmd('meas'))            # ['V=20.012 I=0.000 Tdie=32.5C Tntc=28.3C i2c=0 s=32 e=0x0']
```

**Python -- set voltage and wait for settle:**
```python
cmd('set 12V')
deadline = time.time() + 5
while cmd('*OPC?', 0.3) != ['1']:      # works with the output on or off
    assert time.time() < deadline, 'voltage change did not complete'
```

`*WAI` can be used instead while the output is off (`cmd('*WAI', 6) == ['OK']`); with the output on it gives up after 300 ms.

**Python -- record 10 seconds of data:**
```python
ser.write(b'stream on\r\n')
t0 = time.time()
while time.time() - t0 < 10:
    line = ser.readline().decode().strip()
    if line.startswith('#S '):
        fields = line[3:].split(',')
        v, i, w = float(fields[0]), float(fields[1]), float(fields[2])
        print(f'{v:.3f}V  {i:.3f}A  {w:.2f}W')
ser.write(b'stream off\r\n')
```

**Command chaining:**
```
mode pps; set 9V 2A; *WAI; meas
```

### Behaviour notes (2026-11-15)

- **Contract loss turns the output OFF.** A charger hard reset or detach clears the PD contract (`#EVT CONTRACT NONE`) and the firmware switches the output off; re-enable with `on`. Charger-side VBUS is sensed on V_SENSE (`vin=` in `diag`).
- `epr` is refused when the source does not advertise EPR; EPR entry retries keep the current target and give up after 2 recoveries with `#EVT EPR_FAILED`.
- Refused while the output is on: `ina228`, `lcdtest`, `colortest`, `swaptest`, `i2cscan`, `btntest`, `buzzsweep`, `dfu`. `*WAI` waits at most 300 ms while the output is on.
- `on` while already on is a no-op. Input overrun / over-long lines are discarded (`ERR input overrun`, -363 / `ERR line too long`, -223), never executed truncated.
- `setpps V I` arms OCP at min(user OCP, 1.15 × I); the CC limit is dropped on the next request or when leaving PPS.
