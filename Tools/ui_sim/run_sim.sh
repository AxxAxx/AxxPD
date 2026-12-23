#!/bin/bash
# Host simulator for the AxxPD front-panel UI: compiles the REAL ui.c, buttons.c,
# settings.c, menu_settings.c and UGUI fonts against fakes for the HAL, LCD, PD
# stack and main.c (sim_main.c), runs scripted scenarios + a random fuzz, and
# dumps 320x172 screenshots (out/*.ppm -> out/sheet_NN.png contact sheets).
# Needs gcc (host) and Python 3 + Pillow.
# Parts run in parallel, one log each in out/: tour (every screen + the key
# rules), regress (earlier review findings), fuzz (3 seeds x 20000 steps).
# main.c and the PD stack are FAKED: protection timing / real PD are not covered.
cd "$(dirname "$0")" || exit 1
FW="$(cd ../../Firmware && pwd)"
U="$FW/Drivers/UGUI"
mkdir -p out; rm -f out/*.ppm out/*.png out/*.txt sim.exe
gcc -O2 -g -w -DHOLD_X_PX=176 -Iinc -I"$FW/Core/Inc" -I"$FW/axxpd_firmware" -I"$U" \
    sim_main.c "$FW/Core/Src/ui.c" "$FW/Core/Src/buttons.c" "$FW/Core/Src/settings.c" \
    "$FW/Core/Src/menu_settings.c" "$FW/Core/Src/graph.c" "$U/ugui.c" "$U"/Fonts/arial_*.c \
    -o sim.exe || { echo "COMPILE FAILED"; exit 1; }
rc=0; pids=()
for a in "tour" "regress" "fuzz 12345" "fuzz 777" "fuzz 4242"; do
    ./sim.exe $a > "out/${a// /_}.txt" 2>&1 & pids+=($!)
done
for p in "${pids[@]}"; do wait "$p" || { echo "sim part crashed"; rc=1; }; done
grep -h "!-marks" out/*.txt
if grep -H "!!!\|FAIL" out/*.txt | head -30 | grep .; then rc=1; fi
python sheet.py
exit $rc
