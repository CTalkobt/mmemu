#!/usr/bin/env python3
"""mkbus.py OUT.h: bus_45gs02.h from r40.json"""
import json, sys
r = json.load(open("r40.json"))
tabs = {"BUS": {}, "BUS_NEG_NEG": {}, "BUS_NOP": {}, "BUS_NEG_NEG_NOP": {}}
for t in r:
    if t["name"].startswith("cal") or "not taken" in t["name"] or "page" in t["name"]: continue
    op = t["op"]
    if op > 0xFFFFFF: k = "BUS_NEG_NEG_NOP"
    elif op > 0xFFFF: k = "BUS_NEG_NEG"
    elif op > 0xFF: k = "BUS_NOP"
    else: k = "BUS"
    pat = t["bus"]; assert len(pat) == t["clocks"] and len(pat) <= 32
    m = lambda ch: sum(1 << i for i, c in enumerate(pat) if c == ch)
    tabs[k][op & 0xFF] = (len(pat), m("."), m("D"), m("C"), pat)
out = ['#pragma once',
 '// 45GS02 bus use at 40.5 MHz, clock by clock, from a GHDL simulation of',
 '// mega65-core gs4510.vhdl (every opcode, its Q and far forms). Bit i is the',
 "// instruction's clock i, from its decode; the count includes the clock the",
 '// next opcode is fetched in after a write. free: no chip RAM access (the',
 '// audio DMA may fetch); data/code: a read of the operand data / of the',
 '// instruction stream (free too when it reaches no chip RAM); the rest write.',
 '// Taken branches; len 0: not simulated (every clock busy).',
 '#include <cstdint>', '', 'namespace bus45gs02 {', '',
 'struct Pattern { uint8_t len; uint32_t free, data, code; };', '']
for k, d in tabs.items():
    out.append('static constexpr Pattern %s[256] = {' % k)
    for op in range(256):
        if op in d:
            n, f, da, co, pat = d[op]
            out.append('    {%2d, 0x%05X, 0x%05X, 0x%05X},  // $%02X %s' % (n, f, da, co, op, pat))
        else:
            out.append('    {0, 0, 0, 0},')
    out.append('};'); out.append('')
out.append('}  // namespace bus45gs02'); out.append('')
open(sys.argv[1], 'w').write('\n'.join(out))
print({k: len(v) for k, v in tabs.items()})
