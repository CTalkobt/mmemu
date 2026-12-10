# MEGA65 audio DMA

`AudioDmaDevice` follows gs4510.vhdl's audio DMA (mega65-core). The register map is in `doc/README-MEGA65.md` §4.3.1.

## Timing

Each 40.5 MHz clock, an enabled channel adds its time base to its 24-bit timing counter. On the clock after the counter carries, a sample is due. That clock's own carry is dropped, so a time base of `$FFFFFF` gives a sample every two clocks. The sample rate is time base × 40.5 MHz / 2^24.

The device doesn't step clock by clock. It works out the clock of each channel's next due sample and of the next output sample, and jumps from one event to the next (`advance`). The machine gives it its 40.5 MHz clock count (`setClock`). Without that, `tick()` counts CPU cycles as clocks.

## Fetches

A due sample sets the channel's `pending` flag. The VHDL's single background fetch serves channels in the order 0, 2, 3, 1. A 16-bit sample takes two fetches, LSB then MSB. Each fetch moves the current address on by one. The fetched byte arrives a few clocks later in the VHDL, but here it arrives at once.

Fetches run only while the CPU is at 40 MHz (`setFullSpeed`). At any slower speed the first fetch stays in flight (`$D711` bit 6) until the CPU is back at full speed.

`sample_valid` (control bit 2) is cleared while a fetch is in flight and set when the sample arrives. Channel 0 clears it only for 16-bit samples. Nothing resets it.

## Top address, stop, repeat

The VHDL checks the top address every clock, whether or not the channel is enabled. When the current address's low 16 bits equal the top address, the channel restarts at the base address if repeat is set, or sets stop otherwise. Stop disables the channel. At power-on every channel is at `$050000` with a top of `$0000`, so every channel reads with stop set.

## IRQ

When a channel's IRQ is enabled (`$D713`) and its current address's low 16 bits reach `(top − offset × 256) & $FF00`, the channel:

- sets its IRQ flag;
- clears its IRQ enable;
- raises the CPU's `irq_internal` (`setIrq` → `MOS45GS02::raiseInternalIrq`).

The CPU takes that IRQ only if I is clear. With I set, the CPU drops it.

## Output

The mix is computed as in the VHDL:

- **Left**: channels 0 and 1 at their volumes, plus channels 2 and 3 at their pan volumes.
- **Right**: the other way round.

Each channel's value is multiplied by the volume and shifted right by 8. Each side clips to 16 bits, and `$D712` bit 1 swaps the sides.

The mix is sampled at the output rate into a stereo `SampleQueue`. The SID pair adds that queue to its own output (`SidPair::setPcmSource`), so the host has a single audio source. While `$D711` bit 7 is clear, the queue holds silence.

Not modelled:

- the MEGA65's audio mixer (`$D6F4`/`$D6F5`, and NOMIX);
- the CPU's direct PCM registers (`$D6F8`-`$D6FB`);
- the fetch latency.
