#!/usr/bin/env python3
"""dma_rate.py gen|count: the audio DMA fetching 16-bit samples as fast as it can
while the CPU loops over NOPs, loads, RMWs, stores, (zp),Y, LDQ and JSR/RTS
(the mmsim test audio_dma_fetches_between_cpu_accesses_ghdl)."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
LOOP = 0x1049
if sys.argv[1] == "gen":
    import gen
    gen.stub(f4502=True)
    c = gen.chip
    c[0x80:0x84] = bytes([0x00, 0x30, 0, 0])
    p = [0x1000]
    def b(*v):
        for x in v: c[p[0]] = x & 0xFF; p[0] += 1
    def sta(v, a): b(0xA9, v, 0x8D, a & 0xFF, a >> 8)
    sta(0x00, 0xD721); sta(0x40, 0xD722); sta(0x00, 0xD723)        # base $4000
    sta(0x00, 0xD72A); sta(0x40, 0xD72B); sta(0x00, 0xD72C)        # current
    sta(0xFF, 0xD724); sta(0xFF, 0xD725); sta(0xFF, 0xD726)        # time base max
    sta(0xFF, 0xD727); sta(0xFF, 0xD728); sta(0xFF, 0xD729)        # top, volume
    sta(0xC3, 0xD720)                                              # on, repeat, 16-bit
    sta(0x80, 0xD711)                                              # audio DMA on
    b(0xA0, 0x00, 0x4B)                                            # LDY #0, TAZ
    assert p[0] == LOOP
    for _ in range(12): b(0xEA)
    for _ in range(12): b(0xAD, 0x00, 0x30)
    for _ in range(12): b(0xEE, 0x00, 0x30)
    for _ in range(12): b(0x8D, 0x00, 0x30)
    for _ in range(12): b(0xB1, 0x80)
    for _ in range(12): b(0xA5, 0x90)
    for _ in range(8): b(0x42, 0x42, 0xA5, 0xA0)
    b(0xA9, 0, 0xA2, 0, 0xA0, 0, 0x4B)
    for _ in range(12): b(0x20, 0x00, 0x50)
    b(0x4C, LOOP & 0xFF, LOOP >> 8)
    c[0x5000] = 0x60
    open("hyppo.bin", "wb").write(gen.hyppo); open("chipram.bin", "wb").write(c)
else:
    rows = [l.split() for l in open("cputrace.txt")]
    starts = [i for i, r in enumerate(rows) if r[0] == "instructiondecode" and int(r[1]) == LOOP + 1]
    for a, z in zip(starts, starts[1:]):
        print("pass: %d clocks, %d fetches" % (z - a, int(rows[z][13]) - int(rows[a][13])))
