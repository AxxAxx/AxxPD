#!/bin/bash
# Host simulator for the AxxPD front-panel UI: compiles the REAL ui.c, buttons.c,
# settings.c, menu_settings.c and UGUI fonts against fakes for the HAL, LCD, PD
# stack and main.c (sim_main.c), runs scripted scenarios + a random fuzz, and
# dumps 320x172 screenshots (out/*.ppm -> out/sheet_NN.png contact sheets).
# Needs gcc (host) and Python 3 + Pillow.
#   ./run_sim.sh          full suite + screenshots + 60000-step fuzz (out/log.txt)
#   ./run_sim.sh fix3     review-round regression checks only (out/log.txt)
# main.c and the PD stack are FAKED: protection timing / real PD are not covered.
cd "$(dirname "$0")" || exit 1
FW="$(cd ../../Firmware && pwd)"
U="$FW/Drivers/UGUI"
mkdir -p out; rm -f out/*.ppm out/*.png
gcc -O1 -g -w -DHOLD_X_PX=176 -Iinc -I"$FW/Core/Inc" -I"$FW/axxpd_firmware" -I"$U" \
    sim_main.c "$FW/Core/Src/ui.c" "$FW/Core/Src/buttons.c" "$FW/Core/Src/settings.c" \
    "$FW/Core/Src/menu_settings.c" "$U/ugui.c" "$U"/Fonts/arial_*.c \
    -o sim.exe 2>&1 | grep -i "error" | head
./sim.exe $1 > out/log.txt 2>&1; echo "sim exit=$?"
grep "^checks\|!!!\|FAIL" out/log.txt | tail -20
python sheet.py
