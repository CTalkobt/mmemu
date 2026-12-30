#include "via6522.h"
#include <cstring>

VIA6522::VIA6522(const std::string& name, uint32_t baseAddr)
    : m_name(name), m_baseAddr(baseAddr)
{
    m_ca1Conduit.m_via = this;
    m_cb1Conduit.m_via = this;
    m_ca1Line = &m_ca1Conduit;
    m_ca2Line = &m_ca2Conduit;
    m_cb1Line = &m_cb1Conduit;
    m_cb2Line = &m_cb2Conduit;
    m_pb7Proxy.m_reg = &m_regs[ORB];
    m_pb7Proxy.m_bit = 7;
    for (int i = 0; i < 7; ++i) { m_pbProxy[i].m_reg = &m_regs[ORB]; m_pbProxy[i].m_bit = i; }
    for (int i = 0; i < 8; ++i) { m_paIn[i].m_pins = &m_paInPins; m_paIn[i].m_bit = (uint8_t)i; }
    VIA6522::reset();
}

void VIA6522::CA1Conduit::set(bool level) {
    bool prev = m_level;
    m_level = level;
    if (!m_via) return;
    bool activeEdge = (m_via->m_regs[VIA6522::PCR] & 0x01)
        ? (!prev && level)   // positive edge
        : (prev && !level);  // negative edge
    if (activeEdge) {
        m_via->m_regs[VIA6522::IFR] |= 0x02;
        if ((m_via->m_regs[VIA6522::PCR] & 0x0E) == 0x08) m_via->driveCA2(true); // handshake release
        m_via->updateIrq();
    }
    m_via->m_ca1Prev = level;
}

void VIA6522::CB1Conduit::set(bool level) {
    bool prev = m_level;
    m_level = level;
    if (!m_via) return;
    bool activeEdge = (m_via->m_regs[VIA6522::PCR] & 0x10)
        ? (!prev && level)
        : (prev && !level);
    if (activeEdge) {
        m_via->m_regs[VIA6522::IFR] |= 0x10;
        if ((m_via->m_regs[VIA6522::PCR] & 0xE0) == 0x80) m_via->driveCB2(true);
        m_via->updateIrq();
    }
    if (prev != level) m_via->srCb1Edge(level);
    m_via->m_cb1Prev = level;
}

// An SR access: a byte starts (under T2 at its next underflow, at phi2 on
// the next cycle); free-running just keeps going
void VIA6522::srSetup() {
    switch (srMode()) {
        case 0: break;                              // off: doesn't start the count (viasr18)
        case 1: case 5: case 3: case 7:
            if (m_srState == SR_FINISHED) m_srState = 0;
            break;
        case 2: case 6:
            if (m_srState == SR_FINISHED) { m_srState = 0; m_srPhi2Wait = 1; }
            break;
        case 4:
            m_srState &= 0x0F;
            break;
    }
}

// do_shiftregister: even half-bits shift out (CB2 takes the bit), odd ones
// shift in (from CB2); the 16th ends the byte
void VIA6522::srShift() {
    if (m_srState >= SR_FINISHED) return;
    const bool out = m_regs[ACR] & 0x10;
    if ((m_srState & 1) == 0) {
        if (out) {
            const uint8_t bit = (m_regs[SR] >> 7) & 1;
            m_regs[SR] = (uint8_t)((m_regs[SR] << 1) | bit);
            driveCB2(bit);
        }
    } else if (!out) {
        m_regs[SR] = (uint8_t)((m_regs[SR] << 1) | (cb2In() ? 1 : 0));
    }
    if (++m_srState == SR_FINISHED) {
        if (srMode() == 4) m_srState = 0;           // free-running: no flag, round again
        else { m_regs[IFR] |= 0x04; updateIrq(); }
    }
}

// The external clock on CB1: in, a bit sampled from CB2 on each rise; out,
// a bit onto CB2 on each fall; 8 of them set the flag
void VIA6522::srCb1Edge(bool level) {
    const int mode = srMode();
    if (mode != 3 && mode != 7) return;
    if (!level && m_srState == SR_FINISHED) m_srState = 0;
    if (m_srState >= SR_FINISHED) return;
    if (mode == 3 && level) m_regs[SR] = (uint8_t)((m_regs[SR] << 1) | (cb2In() ? 1 : 0));
    if (mode == 7 && !level) {
        const uint8_t bit = (m_regs[SR] >> 7) & 1;
        m_regs[SR] = (uint8_t)((m_regs[SR] << 1) | bit);
        driveCB2(bit);
    }
    if (++m_srState == SR_FINISHED) { m_regs[IFR] |= 0x04; updateIrq(); }
}

void VIA6522::reset() {
    std::memset(m_regs, 0, sizeof(m_regs));
    m_t1Latch = 0xFFFF;
    m_t1Counter = 0xFFFF;
    m_t1Load = m_t1Wrapped = m_t1Armed = false;
    m_t1Pb7 = 0x80;
    m_t2Counter = 0xFFFF;
    m_t2LatchLo = 0xFF;
    m_t2Load = m_t2Armed = m_t2LowWrapped = false;
    m_srState = SR_FINISHED;
    m_srShiftNext = false;
    m_srPhi2Wait = 0;
    m_ca1Prev = true;
    m_ca2Prev = true;
    m_cb1Prev = true;
    m_cb2Prev = true;
    m_lastIrq = false;
    if (m_irqLine) m_irqLine->set(false);
    driveCA2(true);
    driveCB2(true);
}

bool VIA6522::ioRead(IBus* /*bus*/, uint32_t addr, uint8_t* val) { return readReg(addr, val, false); }
bool VIA6522::ioPeek(IBus* /*bus*/, uint32_t addr, uint8_t* val) { return readReg(addr, val, true); }

// A register read; `peek` returns the same value without its side effects
// (interrupt flags cleared, CA2/CB2 handshake, IRQ update, port device reads).
bool VIA6522::readReg(uint32_t addr, uint8_t* val, bool peek) {
    if ((addr & ~addrMask()) != m_baseAddr) return false;

    uint8_t reg = addr & 0xF;
    switch (reg) {
        case ORA:
        case IORA2:
            *val = m_regs[ORA];
            if (m_portADevice || m_paInUsed) {
                uint8_t pins = 0xFF;
                if (m_portADevice) pins = peek ? m_portADevice->peekPort() : m_portADevice->readPort();
                pins &= m_paInPins;
                *val = (m_regs[ORA] & m_regs[DDRA]) | (pins & ~m_regs[DDRA]);
            }
            if (reg == ORA && !peek) {
                m_regs[IFR] &= ~0x02; // Clear CA1 flag
                // Clear CA2 flag if CA2 is input in non-independent mode (PCR[3]=0, PCR[1]=0)
                if (!(m_regs[PCR] & 0x08) && !(m_regs[PCR] & 0x02))
                    m_regs[IFR] &= ~0x01;
                // Drive CA2 for handshake/pulse output modes
                uint8_t ca2mode = (m_regs[PCR] >> 1) & 0x07;
                if      (ca2mode == 0x04) driveCA2(false);                     // handshake: assert
                else if (ca2mode == 0x05) { driveCA2(false); driveCA2(true); } // pulse
                updateIrq();
            }
            break;

        case ORB:
            *val = m_regs[ORB];
            if (m_portBDevice) {
                uint8_t pins = peek ? m_portBDevice->peekPort() : m_portBDevice->readPort();
                *val = (m_regs[ORB] & m_regs[DDRB]) | (pins & ~m_regs[DDRB]);
            }
            if (m_regs[ACR] & 0x80) *val = (uint8_t)((*val & 0x7F) | m_t1Pb7);   // T1 on PB7
            if (peek) break;
            m_regs[IFR] &= ~0x10; // Clear CB1 flag
            // Clear CB2 flag if CB2 is input in non-independent mode (PCR[7]=0, PCR[5]=0)
            if (!(m_regs[PCR] & 0x80) && !(m_regs[PCR] & 0x20))
                m_regs[IFR] &= ~0x08;
            {
                uint8_t cb2mode = (m_regs[PCR] >> 5) & 0x07;
                if      (cb2mode == 0x04) driveCB2(false);
                else if (cb2mode == 0x05) { driveCB2(false); driveCB2(true); }
            }
            updateIrq();
            break;

        case T1CL:
            *val = m_t1Counter & 0xFF;
            if (peek) break;
            m_regs[IFR] &= ~0x40; // Clear T1 interrupt
            updateIrq();
            break;

        case T1CH:
            *val = (m_t1Counter >> 8) & 0xFF;
            break;

        // The T1 latches read back (the 1541 DOS loads T1 from them:
        // LDA $1C07 / STA $1C05)
        case T1LL: *val = m_t1Latch & 0xFF; break;
        case T1LH: *val = (m_t1Latch >> 8) & 0xFF; break;

        case T2CL:
            *val = m_t2Counter & 0xFF;
            if (peek) break;
            m_regs[IFR] &= ~0x20; // Clear T2 interrupt
            updateIrq();
            break;

        case T2CH:
            *val = (m_t2Counter >> 8) & 0xFF;
            break;

        case IFR:
            *val = (uint8_t)((m_regs[IFR] & 0x7F) | ((m_regs[IFR] & m_regs[IER] & 0x7F) ? 0x80 : 0));
            break;

        case IER:
            *val = (uint8_t)(m_regs[IER] | 0x80);   // bit 7 reads 1 (VICE, Rockwell)
            break;

        case SR:
            *val = m_regs[SR];
            if (peek) break;
            srSetup();
            m_regs[IFR] &= ~0x04;
            updateIrq();
            break;

        default:
            *val = m_regs[reg];
            break;
    }
    return true;
}

bool VIA6522::ioWrite(IBus* bus, uint32_t addr, uint8_t val) {
    (void)bus;
    if ((addr & ~addrMask()) != m_baseAddr) return false;

    uint8_t reg = addr & 0xF;
    switch (reg) {
        case ORA:
        case IORA2:
            m_regs[ORA] = val;
            if (m_portADevice) m_portADevice->writePort(val);
            if (m_portAWriteCb) m_portAWriteCb(val);
            if (reg == ORA) {
                m_regs[IFR] &= ~0x02; // Clear CA1 flag
                if (!(m_regs[PCR] & 0x08) && !(m_regs[PCR] & 0x02))
                    m_regs[IFR] &= ~0x01;
                uint8_t ca2mode = (m_regs[PCR] >> 1) & 0x07;
                if      (ca2mode == 0x04) driveCA2(false);
                else if (ca2mode == 0x05) { driveCA2(false); driveCA2(true); }
                updateIrq();
            }
            break;

        case ORB:
            m_regs[ORB] = val;
            if (m_portBDevice) m_portBDevice->writePort(val);
            if (m_portBWriteCb) m_portBWriteCb(val);
            m_regs[IFR] &= ~0x10; // Clear CB1 flag
            if (!(m_regs[PCR] & 0x80) && !(m_regs[PCR] & 0x20))
                m_regs[IFR] &= ~0x08;
            {
                uint8_t cb2mode = (m_regs[PCR] >> 5) & 0x07;
                if      (cb2mode == 0x04) driveCB2(false);
                else if (cb2mode == 0x05) { driveCB2(false); driveCB2(true); }
            }
            updateIrq();
            break;

        case DDRA:
            m_regs[DDRA] = val;
            if (m_portADevice) m_portADevice->setDdr(val);
            break;

        case DDRB:
            m_regs[DDRB] = val;
            if (m_portBDevice) m_portBDevice->setDdr(val);
            break;

        case T1CL:
        case T1LL:
            m_t1Latch = (m_t1Latch & 0xFF00) | val;
            break;

        case T1CH:
            // The latch into the counter from the next cycle; one IRQ armed,
            // PB7 low
            m_t1Latch = (m_t1Latch & 0x00FF) | (val << 8);
            m_t1Load = true;
            m_t1Armed = true;
            m_t1Pb7 = 0;
            m_regs[IFR] &= ~0x40; // Clear T1 interrupt
            updateIrq();
            break;

        case T1LH:
            m_t1Latch = (m_t1Latch & 0x00FF) | (val << 8);
            m_regs[IFR] &= ~0x40; // Clear T1 interrupt
            updateIrq();
            break;

        case T2CL:
            m_t2LatchLo = val;   // the low latch
            break;

        case T2CH:
            // Counter from the latch from the next cycle (in timer mode; when
            // counting PB6 pulses it takes the value and stays); one IRQ armed
            if (m_regs[ACR] & 0x20) m_t2Counter = (uint16_t)((val << 8) | m_t2LatchLo);
            else { m_t2Counter = (uint16_t)((val << 8) | m_t2LatchLo); m_t2Load = true; }
            m_t2LowWrapped = false;
            m_t2Armed = true;
            m_regs[IFR] &= ~0x20; // Clear T2 interrupt
            updateIrq();
            break;

        case ACR:
            // PB7 goes high as T1 takes it over
            if ((val & 0x80) && !(m_regs[ACR] & 0x80)) m_t1Pb7 = 0x80;
            // T2 between timer and PB6 counting: starting takes a cycle
            // before the first decrement; stopping decrements once more
            // (VICE viacore_store VIA_ACR)
            if ((val ^ m_regs[ACR]) & 0x20) {
                if (val & 0x20) --m_t2Counter;
                else m_t2Load = true;
            }
            // The shift register's mode (VICE viacore_store VIA_ACR)
            switch ((val >> 2) & 7) {
                case 0:                                 // off: its flag held at 0, CB2 back to PCR
                    m_srPhi2Wait = 0;
                    m_regs[IFR] &= ~0x04;
                    updateIrq();
                    if (((m_regs[PCR] >> 5) & 7) == 6) driveCB2(false);
                    else if (((m_regs[PCR] >> 5) & 7) == 7) driveCB2(true);
                    break;
                case 2: case 6:
                    if (!m_srPhi2Wait) m_srPhi2Wait = 3;    // SR_PHI2_FIRST_OFFSET
                    break;
                default:
                    m_srPhi2Wait = 0;
                    break;
            }
            m_regs[ACR] = val;
            break;

        case SR:
            m_regs[SR] = val;
            srSetup();
            m_regs[IFR] &= ~0x04;
            updateIrq();
            break;

        case IFR:
            // Bits 0-6 are cleared by writing a 1 to them
            m_regs[IFR] &= ~(val & 0x7F);
            updateIrq();
            break;

        case IER:
            if (val & 0x80) {
                m_regs[IER] |= (val & 0x7F);
            } else {
                m_regs[IER] &= ~(val & 0x7F);
            }
            updateIrq();
            break;

        case PCR:
            m_regs[PCR] = val;
            // For manual output modes, drive the line immediately.
            {
                uint8_t ca2mode = (val >> 1) & 0x07;
                if      (ca2mode == 0x06) driveCA2(false); // manual low
                else if (ca2mode == 0x07) driveCA2(true);  // manual high
                uint8_t cb2mode = (val >> 5) & 0x07;
                if      (cb2mode == 0x06) driveCB2(false);
                else if (cb2mode == 0x07) driveCB2(true);
            }
            break;

        default:
            m_regs[reg] = val;
            break;
    }
    return true;
}

void VIA6522::driveCA2(bool level) {
    if (m_ca2Line) m_ca2Line->set(level);
}

void VIA6522::driveCB2(bool level) {
    if (m_cb2Line) m_cb2Line->set(level);
}

void VIA6522::tick(uint64_t cycles) {
    // CA1 input edge detection → IFR bit 1; in CA2 handshake mode, active CA1 releases CA2.
    // When m_ca1Line == &m_ca1Conduit, CA1Conduit::set() already handled the edge and updated
    // m_ca1Prev, so this tick path becomes a no-op (same level → no active edge).
    // For externally set CA1 lines (unit tests, etc.) this path still detects edges.
    if (m_ca1Line) {
        bool lvl = m_ca1Line->get();
        bool activeEdge = (m_regs[PCR] & 0x01) ? (!m_ca1Prev && lvl)  // positive edge
                                                : (m_ca1Prev && !lvl); // negative edge
        if (activeEdge) {
            m_regs[IFR] |= 0x02;
            if ((m_regs[PCR] & 0x0E) == 0x08) driveCA2(true); // handshake: release
            updateIrq();
        }
        m_ca1Prev = lvl;
    }

    // CA2 input edge detection → IFR bit 0 (only when CA2 is configured as input)
    if (m_ca2Line && !(m_regs[PCR] & 0x08)) {
        bool lvl = m_ca2Line->get();
        bool activeEdge = (m_regs[PCR] & 0x04) ? (!m_ca2Prev && lvl)
                                                : (m_ca2Prev && !lvl);
        if (activeEdge) {
            m_regs[IFR] |= 0x01;
            updateIrq();
        }
        m_ca2Prev = lvl;
    }

    // CB1 input edge detection → IFR bit 4; same dual-path rationale as CA1 above.
    if (m_cb1Line) {
        bool lvl = m_cb1Line->get();
        bool activeEdge = (m_regs[PCR] & 0x10) ? (!m_cb1Prev && lvl)
                                                : (m_cb1Prev && !lvl);
        if (activeEdge) {
            m_regs[IFR] |= 0x10;
            if ((m_regs[PCR] & 0xE0) == 0x80) driveCB2(true); // handshake: release
            updateIrq();
        }
        if (lvl != m_cb1Prev) srCb1Edge(lvl);
        m_cb1Prev = lvl;
    }

    // CB2 input edge detection → IFR bit 3 (only when CB2 is configured as
    // input, and not while the shift register drives it: modes 4-7)
    if (m_cb2Line && !(m_regs[PCR] & 0x80) && !(m_regs[ACR] & 0x10)) {
        bool lvl = m_cb2Line->get();
        bool activeEdge = (m_regs[PCR] & 0x40) ? (!m_cb2Prev && lvl)
                                                : (m_cb2Prev && !lvl);
        if (activeEdge) {
            m_regs[IFR] |= 0x08;
            updateIrq();
        }
        m_cb2Prev = lvl;
    }

    for (uint64_t c = 0; c < cycles; ++c) stepTimers();
}

// One cycle of the timers: the flags of the cycle that ended (VICE's zero
// alarms run after the CPU's access in their cycle), then the counters on
void VIA6522::stepTimers() {
    // The shift register: a shift due from the last T2 underflow, or at phi2
    if (m_srShiftNext) { m_srShiftNext = false; srShift(); }
    if (m_srPhi2Wait && --m_srPhi2Wait == 0) {
        srShift();
        const int mode = srMode();
        if (mode == 2 || mode == 6) m_srPhi2Wait = 1;   // every cycle (SR_PHI2_NEXT_OFFSET)
    }
    // T1: it read 0 in the cycle that ended
    // (only while armed: a T1CH write arms it; a one-shot disarms it as
    // it fires, so switching to free-running later raises nothing - VICE's
    // t1_zero_alarm)
    if (!m_t1Load && !m_t1Wrapped && m_t1Counter == 0 && m_t1Armed) {
        m_regs[IFR] |= 0x40;
        m_t1Pb7 ^= 0x80;
        updateIrq();
        if (!(m_regs[ACR] & 0x40)) m_t1Armed = false;
    }
    if (m_t1Load) { m_t1Counter = m_t1Latch; m_t1Load = false; m_t1Wrapped = false; }
    else if (m_t1Wrapped) { m_t1Counter = m_t1Latch; m_t1Wrapped = false; }
    else if (m_t1Counter == 0) { m_t1Counter = 0xFFFF; m_t1Wrapped = true; }
    else --m_t1Counter;

    // T2, in timer mode
    if (m_regs[ACR] & 0x20) return;            // counting PB6 pulses: none come
    if (m_t2Load) { m_t2Load = false; return; }   // the written value shows
    // The shift register on T2 (in under T2, out free-running, out under
    // T2) makes it an 8-bit timer
    const int sr = (m_regs[ACR] >> 2) & 7;
    const bool srOnT2 = sr == 1 || sr == 4 || sr == 5;
    if (m_t2Counter == 0 && m_t2Armed) {          // read 0000: the 16-bit underflow
        m_regs[IFR] |= 0x20;
        m_t2Armed = false;
        updateIrq();
    }
    if (srOnT2 && m_t2LowWrapped) {               // 8-bit: low reloads after xxFF
        m_t2Counter = (uint16_t)((m_t2Counter & 0xFF00) | m_t2LatchLo);
        m_t2LowWrapped = false;
        m_srShiftNext = true;                      // the shift clock (t2_shift_alarm, a cycle on)
        return;
    }
    if ((m_t2Counter & 0xFF) == 0) m_t2LowWrapped = true;
    --m_t2Counter;
}

void VIA6522::updateIrq() {
    bool irq = (m_regs[IFR] & m_regs[IER] & 0x7F) != 0;
    if (irq) {
        m_regs[IFR] |= 0x80;
    } else {
        m_regs[IFR] &= ~0x80;
    }
    
    if (irq != m_lastIrq) {
        if (m_irqLine) m_irqLine->set(irq);
        m_lastIrq = irq;
    }
}

void VIA6522::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = m_baseAddr;
    out.addrMask = addrMask();

    auto addReg = [&](const std::string& name, Reg reg, const std::string& desc = "") {
        out.registers.push_back({name, (uint32_t)reg, m_regs[reg], desc});
    };

    addReg("ORB", ORB);
    addReg("ORA", ORA);
    addReg("DDRB", DDRB);
    addReg("DDRA", DDRA);
    addReg("T1CL", T1CL);
    addReg("T1CH", T1CH);
    addReg("T1LL", T1LL);
    addReg("T1LH", T1LH);
    addReg("T2CL", T2CL);
    addReg("T2CH", T2CH);
    addReg("SR", SR);
    addReg("ACR", ACR);
    addReg("PCR", PCR);
    addReg("IFR", IFR);
    addReg("IER", IER);
    addReg("IORA2", IORA2);

    char buf[32];
    std::sprintf(buf, "%d", (int)m_t1Counter);
    out.state.push_back({"Timer 1 Counter", buf});
    std::sprintf(buf, "%d", (int)m_t2Counter);
    out.state.push_back({"Timer 2 Counter", buf});
    out.state.push_back({"Timer 1 IRQ armed", m_t1Armed ? "true" : "false"});
    out.state.push_back({"Timer 2 IRQ armed", m_t2Armed ? "true" : "false"});

    out.dependencies.push_back({"Port A Device", m_portADevice ? "connected" : "none"});
    out.dependencies.push_back({"Port B Device", m_portBDevice ? "connected" : "none"});
    out.dependencies.push_back({"IRQ Line", m_irqLine ? "connected" : "none"});
}
