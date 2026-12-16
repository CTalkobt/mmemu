# gs4510.vhdl timing in GHDL

These scripts simulate the MEGA65's CPU (`gs4510.vhdl` from mega65-core) and record every opcode's cycles and its bus use, clock by clock, and how IRQ and NMI are taken. `doc/README-45GS02-GHDL.md` explains the method and how to reproduce it; `doc/README-45GS02-TIMING.md` has the results.

    ./run.sh ~/m65/mega65-core [workdir]     # GHDL 4.x, about 13 minutes

| File | |
|---|---|
| `setup.py` | Makes the simulation sources in a work directory: a traced copy of `gs4510.vhdl`, and `cpu_only.vhdl`'s test bench with a speed generic and HYPPO RAM |
| `shadowram-sim.vhdl` | Chip RAM loaded from `chipram.bin`. The core's own copy is generated during an FPGA build. |
| `gen.py` | The test program: a HYPPO stub that exits to user mode, then every opcode between `SEI` fillers. Also writes `manifest.json`. |
| `analyse.py` | 40.5 MHz: clocks and bus pattern of each instruction |
| `effective.py` | 1/2/3.5 MHz: backlog charged, and the cycles measured between normalised points |
| `export.py`, `mkbus.py`, `mkdoc.py` | `program.hex` and `timings.csv` (read by `gs02_timing_every_form_ghdl`), `src/plugins/45gs02/main/bus_45gs02.h`, the doc |
| `dma_rate.py` | The audio DMA beside a CPU loop (`audio_dma_fetches_between_cpu_accesses_ghdl`) |
| `irqgen.py`, `irqan.py`, `irqexport.py` | IRQ/NMI cases (`setup.py ... 11 irq`): where each interrupt is taken and what it costs; `irqprogram.hex` and `interrupts.csv` (read by `gs02_interrupts_ghdl`) |
| `ends.py` | The instructions that end in `InstructionFetch` (main 40.5 MHz run) |
