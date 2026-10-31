/* board_config.h — per-board hardware configuration (single source of truth).
 *
 * This header exists so the firmware can never again fork over a hardware
 * constant (the 6.8 mΩ/3.4 mΩ cal split between branches, 2026-10).
 * Everything that differs between physical board builds lives here.
 */
#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

/* ---------------------------------------------------------------------------
 * AXXPD_HW_REV14 — 1 = rev-1.4 PCB (INA310 fast-trip tier fitted on PA0/PA2),
 *                  0 = pre-1.4 board (PA0/PA2 unconnected: PA0 EXTI must stay
 *                      disabled or a floating pin fakes overcurrent trips).
 * ------------------------------------------------------------------------- */
#ifndef AXXPD_HW_REV14
#define AXXPD_HW_REV14 1
#endif

/* ---------------------------------------------------------------------------
 * Shunt (R5) — shared by the INA228 monitor, the LTC4368 breaker and (rev 1.4)
 * the INA310 fast-trip comparator. ECO 2026-10-11 (FINAL, supersedes the
 * 2026-10-10 parallel-shunt version): rev-1.4 production fits a single standard
 * 3.5 mΩ 2512 metal-strip shunt (e.g. ERJ-M1WSF3M5U), moving the LTC4368 breaker
 * (50 mV) from 7.35 A to 14.29 A so converter-input loads with ~8 A start-up
 * surges (e.g. PoE switches) can start. The INA228 cal below MUST match the
 * physical shunt or every current/energy reading is wrong by the same ratio.
 * The pre-1.4 bench unit still has its stacked 3.4 mΩ pair: leave it on its
 * existing 0.0034f flash. Only if its R5 is reworked to a single 3.5 mΩ does it
 * get rebuilt (make HW_REV14=0 all, now also 0.0035f). See the bring-up doc.
 * ------------------------------------------------------------------------- */
#ifndef AXXPD_SHUNT_OHMS
#define AXXPD_SHUNT_OHMS 0.0035f
#endif

/* INA228 current-LSB full-scale = the point where the 20-bit CURRENT register
 * saturates. MUST sit ABOVE the ~13.2 A INA310 fast-trip region: at 10 A the
 * register overflowed (MATHOF) and wrapped NEGATIVE in the 10-13 A band, which
 * the driver then clamps to 0 A — a 12 A overload read as ~0 A, blinding the sw
 * OPP check and the FAULT_VOUT_LOST dead-open classifier (I<0.1 A). 16 A gives
 * LSB = 16/2^19 = 30.5 uA and SHUNT_CAL = 13107.2e6 x 30.5e-6 x 0.0035 ~= 1399
 * (15-bit-safe); resolution stays ample. (Audit 2026-10-31.) */
#ifndef AXXPD_IMAX_A
#define AXXPD_IMAX_A 16.0f
#endif

#endif /* BOARD_CONFIG_H */
