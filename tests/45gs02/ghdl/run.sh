#!/bin/sh
# Simulate gs4510.vhdl in GHDL and regenerate timings.csv, program.hex and
# src/plugins/45gs02/main/bus_45gs02.h, and irqprogram.hex and interrupts.csv
# (IRQ/NMI entry). usage: run.sh MEGA65_CORE [WORKDIR]
# (GHDL 4.x; about 13 minutes, the 1 MHz runs the longest)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
CORE=$(cd "$1" && pwd)
W=${2:-${TMPDIR:-/tmp}/gs4510-timing}
mkdir -p "$W"
sim() {   # dir speed stop-time
    cd "$1"
    ghdl -i -fsynopsys -frelaxed $(cat sources.txt)
    ghdl -m -fsynopsys -frelaxed cpu_only > /dev/null
    ghdl -r -fsynopsys -frelaxed cpu_only -gSPEED=$2 --stop-time=$3 --asserts=disable > /dev/null 2>&1 || true
}
for sp in 40 1 3; do
    python3 "$HERE/setup.py" "$CORE" "$W/s$sp"
    (cd "$W/s$sp" && python3 "$HERE/gen.py")
done
python3 "$HERE/setup.py" "$CORE" "$W/dma" 11
(cd "$W/dma" && python3 "$HERE/dma_rate.py" gen)
for sp in 40 1 3; do
    python3 "$HERE/setup.py" "$CORE" "$W/i$sp" 11 irq
    (cd "$W/i$sp" && python3 "$HERE/irqgen.py")
done
(sim "$W/s40" 40 300us) & (sim "$W/s1" 1 4000us) & (sim "$W/s3" 3 1400us) & (sim "$W/dma" 40 60us) &
(sim "$W/i40" 40 120us) & (sim "$W/i1" 1 9500us) & (sim "$W/i3" 3 3700us) &
wait
cd "$W/s40" && python3 "$HERE/analyse.py" 40 tbtrace.txt cputrace.txt > "$W/r40.json"
cd "$W/s1" && python3 "$HERE/effective.py" . 1 > "$W/e1.json"
cd "$W/s3" && python3 "$HERE/effective.py" . 3 > "$W/e3.json"
cd "$W" && cp s40/chipram.bin s40/manifest.json .
python3 "$HERE/export.py" "$HERE"
python3 "$HERE/irqexport.py" "$W" "$HERE"
python3 "$HERE/mkbus.py" "$HERE/../../../src/plugins/45gs02/main/bus_45gs02.h"
cd "$W/dma" && python3 "$HERE/dma_rate.py" count | sort | uniq -c
python3 "$HERE/mkdoc.py" "$HERE/../../../doc/README-45GS02-TIMING.md"
