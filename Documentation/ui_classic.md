# Front-panel UI: rules and bench plan

2026-12-23, on `main`. Built and checked in the host simulator. Flashed 2026-12-23. **The bench plan below is still open;** only the graph time scale (5 s, timed by hand) is confirmed on the unit.

## Rules

| | − / + | SELECT click | SELECT hold (600 ms) |
|---|---|---|---|
| Browsing (tab bar) | Previous / next screen | Enter the screen | Hint |
| Changing (yellow bar) | Change the value / move the cursor | Cancel | Confirm |
| Menu | Move | Open / change / Back | Hint |
| Dialog | — | No | Yes |

- Nothing is sent to the charger or stored before a hold. 10 s idle cancels, it never applies.
- ON/OFF only switches the output. ON is refused while a different voltage is chosen or on its way.
- − and + held together for 1 s locks and unlocks.

## Per screen

| Tab | Click | Hold |
|---|---|---|
| DSH | V → A → cancel | Apply V and A |
| PDO | Choose from the list | Use the entry (output off first if the voltage changes) |
| GRP | Choose 5/10/30/60 s, previewed at once with its own history | Keep it |
| PRE | Choose P1–P5 | Use it, or save into an empty slot |
| NRG | Ask to reset | Reset |
| SET | Open the menu | — |

Steps: 0.1 V / 0.05 A; after about 1.5 s of holding, 1 V / 0.5 A.

## Applying a voltage on DSH

- **Output on, target inside the PPS/AVS range in use:** the output stays on and moves in requests of at most 0.5 V, about 2 V/s, with protection active.
- **Everything else:** the output goes off first ("Output goes OFF" warns before the hold), then "press ON when ready".
- **Only the current changed:** no voltage change. On a fixed contract it only sets the trip limit.

## Current limit (LIM)

- A trip limit on every contract: the output switches off at about 1.15× the value. The set voltage is never changed to hold a current.
- In PPS the value is also sent to the charger, and some chargers then limit the current themselves.
- A short always trips.

## Bench plan

Flash at 5 V SPR with the output off, **never in EPR**.

1. Boot selector unchanged, then DSH.
2. Browse all tabs with the output on under load: nothing happens to the output.
3. PPS with a resistive load, output on: change by 0.3 V, then by 5 V or more. No OVP/OCP/VOUT_LOST trip, no "PD voltage changed-OFF".
4. The same on an EPR AVS range (28–48 V).
5. Output on, PPS → fixed voltage: the output goes off first; "Applied" only when the voltage is there.
6. Set V and A in one go on PPS; load above the current → limits or trips.
7. PDO and PRE: use, save, cancel. Nothing happens on a click.
8. Lock chord with real fingers, from DSH and from Settings.
9. OCP/OVP: cancel keeps the old value, hold saves it and it trips there.
10. Self-test: hold starts it, a click stops it and turns the output off.
