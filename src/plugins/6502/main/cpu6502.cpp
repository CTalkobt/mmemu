#include "libcore/main/intercept.h"
#include "cpu6502.h"
#include "libtoolchain/main/idisasm.h"
#include "libdebug/main/execution_observer.h"
#include "mmemu_plugin_api.h"
#include <cstdio>
#include <cstring>

static const RegDescriptor s_regDescriptors[] = {
    { "A",      RegWidth::R8,  REGFLAG_ACCUMULATOR, nullptr, nullptr    },
    { "X",      RegWidth::R8,  0,                   nullptr, nullptr    },
    { "Y",      RegWidth::R8,  0,                   nullptr, nullptr    },
    { "SP",     RegWidth::R8,  REGFLAG_SP,          nullptr, nullptr    },
    { "PC",     RegWidth::R16, REGFLAG_PC,          nullptr, nullptr    },
    { "P",      RegWidth::R8,  REGFLAG_STATUS,      "F",     "NV-BDIZC" },
    { "cycles_lo", RegWidth::R32, REGFLAG_INTERNAL,  nullptr, nullptr   },
    { "cycles_hi", RegWidth::R32, REGFLAG_INTERNAL,  nullptr, nullptr   }
};

MOS6502::MOS6502() {
    MOS6502::reset();
}

int MOS6502::regCount() const {
    return sizeof(s_regDescriptors) / sizeof(RegDescriptor);
}

const RegDescriptor* MOS6502::regDescriptor(int idx) const {
    if (idx >= 0 && idx < regCount()) return &s_regDescriptors[idx];
    return nullptr;
}

uint32_t MOS6502::regRead(int idx) const {
    switch (idx) {
        case 0: return m_state.a;
        case 1: return m_state.x;
        case 2: return m_state.y;
        case 3: return m_state.sp;
        case 4: return m_state.pc;
        case 5: return m_state.p;
        case 6: return (uint32_t)(m_state.cycles & 0xFFFFFFFFu);
        case 7: return (uint32_t)(m_state.cycles >> 32);
        default: return 0;
    }
}

void MOS6502::regWrite(int idx, uint32_t val) {
    switch (idx) {
        case 0: m_state.a = (uint8_t)val; break;
        case 1: m_state.x = (uint8_t)val; break;
        case 2: m_state.y = (uint8_t)val; break;
        case 3: m_state.sp = (uint8_t)val; break;
        case 4: m_state.pc = (uint16_t)val; break;
        case 5: m_state.p = (uint8_t)val; break;
        case 6: m_state.cycles = (m_state.cycles & 0xFFFFFFFF00000000ull) | val; break;
        case 7: m_state.cycles = ((uint64_t)val << 32) | (m_state.cycles & 0xFFFFFFFFu); break;
    }
}

void MOS6502::reset() {
    m_state.a = 0;
    m_state.x = 0;
    m_state.y = 0;
    m_state.sp = 0xFD;
    m_state.p = FLAG_U | FLAG_I;
    m_state.cycles = 0;
    m_state.irqLine = 0;
    m_state.nmiLine = 0;
    m_state.nmiPrev = 0;
    m_irqPending = m_nmiPending = m_replay = m_nmiEdge = false;
    m_state.haltLine = 0;
    m_state.waiting = 0;
    m_state.stopped = 0;

    if (m_bus) {
        uint8_t lo = m_bus->read8(0xFFFC);
        uint8_t hi = m_bus->read8(0xFFFD);
        m_state.pc = (uint16_t)lo | ((uint16_t)hi << 8);
    } else {
        m_state.pc = 0;
    }
}

void MOS6502::softReset() {
    m_state.sp = (uint8_t)(m_state.sp - 3);
    m_state.p |= FLAG_I | FLAG_U;
    m_state.irqLine = 0;
    m_state.nmiLine = 0;
    m_state.nmiPrev = 0;
    m_irqPending = m_nmiPending = m_replay = m_nmiEdge = false;
    m_state.haltLine = 0;
    m_state.waiting = 0;
    m_state.stopped = 0;
    m_polledI = -1;
    if (m_bus) {
        uint8_t lo = m_bus->read8(0xFFFC);
        uint8_t hi = m_bus->read8(0xFFFD);
        m_state.pc = (uint16_t)lo | ((uint16_t)hi << 8);
    }
    m_state.cycles += 7;
}

void MOS6502::triggerIrq() {
    // Treat triggerIrq as a toggle or momentary assertion.
    // For PET we use setIrqLine(true/false) which is cleaner.
    m_state.irqLine = 1;
}

void MOS6502::triggerNmi() {
    // NMIs are edge-triggered (falling edge).
    m_state.nmiLine = 1; 
    m_state.nmiPrev = 0; 
    m_irqPending = m_nmiPending = m_replay = false;
}

void MOS6502::saveState(uint8_t* buf) const {
    std::memcpy(buf, &m_state, sizeof(CPU6502State));
}

void MOS6502::loadState(const uint8_t* buf) {
    std::memcpy(&m_state, buf, sizeof(CPU6502State));
}

uint8_t MOS6502::read(uint16_t addr) {
    if (m_replay) {                     // the RMW result, not a second bus read
        m_replay = false;
        return m_replayValue;
    }
    if (m_readCycle >= 0) syncTo(m_readCycle);
    else if (m_fetchCycle >= 0) {                         // code run from I/O (#304)
        if (!m_bus || !m_bus->isPlainMemory(addr)) syncTo(m_fetchCycle);
        ++m_fetchCycle;
    }
    m_lastBus = m_bus ? m_bus->read8(addr) : 0;
    return m_lastBus;
}

void MOS6502::write(uint16_t addr, uint8_t val) {
    if (m_writeCycle >= 0) syncTo(m_writeCycle);
    m_lastBus = val;
    if (m_bus) {
        m_bus->write8(addr, val);
    }
}

// Access sync: bring the machine to `cycle` of this instruction, polling the
// interrupt lines on the way if that cycle is past the poll
void MOS6502::syncTo(int cycle) {
    if (!m_sync) return;
    if (!m_polled && cycle >= m_pollCycle) pollInterrupts();
    if (!m_lastChecked && cycle >= m_lastCycle) stallPoll(m_lastCycle);
    m_baWaits = m_sync(cycle);
}

// Run the BA waits of the last cycle (`~cycle` to the access sync: its waits,
// not the cycle); if it waited, the interrupt lines count as polled at its
// end (VICE: a steal adds a cycle to the interrupt's delay; not for SEI)
void MOS6502::stallPoll(int cycle) {
    m_lastChecked = true;
    if (!m_sync) return;
    m_baWaits = m_sync(~cycle);
    if (!((m_baWaits >> cycle) & 1)) return;
    if (m_curOp != 0x78 && m_state.irqLine && !(m_state.p & FLAG_I)) m_irqPending = true;
    if ((m_state.nmiLine && !m_state.nmiPrev) || m_nmiEdge) {
        m_nmiPending = true;
        m_nmiEdge = false;
        m_state.nmiPrev = m_state.nmiLine;
    }
}

// The 6502 samples IRQ (level, against I) and NMI (edge) in an instruction's
// second-to-last cycle; what it saw is taken before the next instruction
void MOS6502::pollInterrupts() {
    m_polled = true;
    if (m_sync) m_baWaits = m_sync(m_pollCycle);
    m_irqPending = m_state.irqLine && !(m_state.p & FLAG_I);
    if ((m_state.nmiLine && !m_state.nmiPrev) || m_nmiEdge) m_nmiPending = true;
    m_nmiEdge = false;
    m_state.nmiPrev = m_state.nmiLine;
}

// A read-modify-write instruction's writes: the NMOS 6502 writes the value it
// read back unchanged, then the result (so `ASL $D019` acknowledges a VIC-II
// interrupt with the first write); the 65C02 writes only the result
void MOS6502::rmwWrite(uint16_t addr, uint8_t old, uint8_t val) {
    if (!m_cmos) {
        if (m_writeCycle >= 0) syncTo(m_writeCycle - 1);
        if (m_bus) m_bus->write8(addr, old);
    }
    write(addr, val);
    m_replayValue = val;                // for SLO, RLA, SRE, RRA
}

void MOS6502::push(uint8_t val) {
    write(0x0100 | m_state.sp--, val);
}

uint8_t MOS6502::pop() {
    return read(0x0100 | ++m_state.sp);
}

void MOS6502::updateNZ(uint8_t val) {
    m_state.p &= ~(FLAG_N | FLAG_Z);
    if (val == 0) m_state.p |= FLAG_Z;
    if (val & 0x80) m_state.p |= FLAG_N;
}

int MOS6502::disassembleOne(IBus* bus, uint32_t addr, char* buf, int bufsz) {
    uint8_t op = bus->peek8(addr);
    const Opcode& info = m_ops[op];

    int bytes = 1;
    char operands[32] = "";

    switch (info.mode) {
        case Mode::IMP:    break;
        case Mode::ACC:    std::snprintf(operands, sizeof(operands), "A"); break;
        case Mode::IMM:    std::snprintf(operands, sizeof(operands), "#$%02X", bus->peek8(addr+1)); bytes=2; break;
        case Mode::BP:     std::snprintf(operands, sizeof(operands), "$%02X", bus->peek8(addr+1)); bytes=2; break;
        case Mode::BPX:    std::snprintf(operands, sizeof(operands), "$%02X,X", bus->peek8(addr+1)); bytes=2; break;
        case Mode::BPY:    std::snprintf(operands, sizeof(operands), "$%02X,Y", bus->peek8(addr+1)); bytes=2; break;
        case Mode::REL: {
            int8_t rel = (int8_t)bus->peek8(addr+1);
            std::snprintf(operands, sizeof(operands), "$%04X", (uint16_t)(addr + 2 + rel));
            bytes=2;
            break;
        }
        case Mode::ABS: {
            uint16_t target = bus->peek8(addr+1) | (bus->peek8(addr+2) << 8);
            std::snprintf(operands, sizeof(operands), "$%04X", target);
            bytes=3;
            break;
        }
        case Mode::ABSX: {
            uint16_t target = bus->peek8(addr+1) | (bus->peek8(addr+2) << 8);
            std::snprintf(operands, sizeof(operands), "$%04X,X", target);
            bytes=3;
            break;
        }
        case Mode::ABSY: {
            uint16_t target = bus->peek8(addr+1) | (bus->peek8(addr+2) << 8);
            std::snprintf(operands, sizeof(operands), "$%04X,Y", target);
            bytes=3;
            break;
        }
        case Mode::IND: {
            uint16_t target = bus->peek8(addr+1) | (bus->peek8(addr+2) << 8);
            std::snprintf(operands, sizeof(operands), "($%04X)", target);
            bytes=3;
            break;
        }
        case Mode::BPXIND: std::snprintf(operands, sizeof(operands), "($%02X,X)", bus->peek8(addr+1)); bytes=2; break;
        case Mode::INDBPY: std::snprintf(operands, sizeof(operands), "($%02X),Y", bus->peek8(addr+1)); bytes=2; break;
        case Mode::BPIND:  std::snprintf(operands, sizeof(operands), "($%02X)", bus->peek8(addr+1)); bytes=2; break;
        case Mode::ABSXIND: {
            uint16_t target = bus->peek8(addr+1) | (bus->peek8(addr+2) << 8);
            std::snprintf(operands, sizeof(operands), "($%04X,X)", target);
            bytes=3;
            break;
        }
        case Mode::BPREL: {
            int8_t rel = (int8_t)bus->peek8(addr+2);
            std::snprintf(operands, sizeof(operands), "$%02X,$%04X", bus->peek8(addr+1), (uint16_t)(addr + 3 + rel));
            bytes=3;
            break;
        }
    }

    std::snprintf(buf, bufsz, "%-4s %s", info.mnemonic, operands);
    return bytes;
}

static StackOp stackOpFor(const char* mn) {
    if (mn[0] == 'B' && strcmp(mn, "BRK") == 0) return StackOp::BRK;
    if (mn[0] != 'P' || mn[3] != '\0') return StackOp::NONE;
    if (mn[1] == 'H') {
        switch (mn[2]) {
            case 'A': return StackOp::PUSH_A;
            case 'X': return StackOp::PUSH_X;
            case 'Y': return StackOp::PUSH_Y;
            case 'Z': return StackOp::PUSH_Z;
            case 'P': return StackOp::PUSH_P;
        }
    } else if (mn[1] == 'L') {
        switch (mn[2]) {
            case 'A': case 'X': case 'Y': case 'Z': case 'P': return StackOp::PULL;
        }
    }
    return StackOp::NONE;
}

int MOS6502::decodeEntry(IBus* bus, uint32_t addr, void* entryOut) {
    DisasmEntry* entry = (DisasmEntry*)entryOut;
    uint8_t op = bus->peek8(addr);
    const Opcode& info = m_ops[op];

    entry->addr = addr;
    entry->mnemonic = info.mnemonic;   // short: fits the string's inline buffer
    entry->operands.clear();
    entry->complete.clear();
    switch (info.mode) {
        case Mode::IMP: case Mode::ACC: entry->bytes = 1; break;
        case Mode::ABS: case Mode::ABSX: case Mode::ABSY: case Mode::IND:
        case Mode::ABSXIND: case Mode::BPREL: entry->bytes = 3; break;
        default: entry->bytes = 2; break;  // IMM, BP, BPX, BPY, REL, BPXIND, INDBPY
    }
    // Instruction bytes, reused by the debugger's trace
    entry->raw[0] = op;
    for (int i = 1; i < entry->bytes; i++) entry->raw[i] = bus->peek8(addr + i);
    entry->rawLen = (uint8_t)entry->bytes;

    entry->isCall   = (op == 0x20); // JSR
    entry->isReturn = (op == 0x60 || op == 0x40); // RTS or RTI
    entry->isBranch = (info.mode == Mode::REL || info.mode == Mode::BPREL);
    entry->stackOp  = stackOpFor(info.mnemonic);

    // Mark unofficial/illegal opcodes.  All handlers that exist exclusively
    // for undocumented opcodes are listed here.  opNOP and opSBC each serve
    // one official opcode ($EA and $E9 respectively), so we special-case them.
    auto fn = info.fn;
    entry->isIllegal =
        fn == &MOS6502::opKIL || fn == &MOS6502::opSLO || fn == &MOS6502::opRLA ||
        fn == &MOS6502::opSRE || fn == &MOS6502::opRRA || fn == &MOS6502::opSAX ||
        fn == &MOS6502::opLAX || fn == &MOS6502::opDCP || fn == &MOS6502::opISC ||
        fn == &MOS6502::opANC || fn == &MOS6502::opALR || fn == &MOS6502::opARR ||
        fn == &MOS6502::opXAA || fn == &MOS6502::opAHX || fn == &MOS6502::opTAS ||
        fn == &MOS6502::opSHY || fn == &MOS6502::opSHX || fn == &MOS6502::opLAS ||
        fn == &MOS6502::opAXS || fn == &MOS6502::opLXA ||
        (fn == &MOS6502::opNOP && op != 0xEA) ||   // $EA is the only official NOP
        (fn == &MOS6502::opSBC && op == 0xEB);      // $EB is the unofficial SBC

    if (entry->isCall || entry->isBranch || op == 0x4C || op == 0x6C) {
        // Calculate targetAddr
        if (info.mode == Mode::REL) {
            int8_t rel = (int8_t)bus->peek8(addr + 1);
            entry->targetAddr = (uint16_t)(addr + 2 + rel);
        } else if (info.mode == Mode::BPREL) {
            int8_t rel = (int8_t)bus->peek8(addr + 2);
            entry->targetAddr = (uint16_t)(addr + 3 + rel);
        } else if (info.mode == Mode::ABS || info.mode == Mode::IND) {
            entry->targetAddr = bus->peek8(addr+1) | (bus->peek8(addr+2) << 8);
        } else {
            entry->targetAddr = 0;
        }
    } else {
        entry->targetAddr = 0;
    }

    return entry->bytes;
}

int MOS6502::disassembleEntry(IBus* bus, uint32_t addr, void* entryOut) {
    DisasmEntry* entry = (DisasmEntry*)entryOut;
    decodeEntry(bus, addr, entry);

    char buf[64];
    entry->bytes = disassembleOne(bus, addr, buf, sizeof(buf));

    // Split buf into mnemonic and operands for entry
    const char* sp = strchr(buf, ' ');
    if (sp) {
        while (*sp == ' ') ++sp;
        entry->operands = sp;
    } else {
        entry->operands.clear();
    }
    entry->complete = buf;
    return entry->bytes;
}

int MOS6502::isCallAt(IBus* bus, uint32_t addr) {
    return (bus->peek8(addr) == 0x20) ? 3 : 0;
}

bool MOS6502::isReturnAt(IBus* bus, uint32_t addr) {
    uint8_t op = bus->peek8(addr);
    return (op == 0x60 || op == 0x40);
}

bool MOS6502::isProgramEnd(IBus* bus) {
    // Check for RTS/RTI on empty stack (SP at initial value)
    if (m_state.sp == 0xFF) {
        uint8_t op = bus->peek8(m_state.pc);
        if (op == 0x60 || op == 0x40) return true; // RTS, RTI
    }

    if (bus->peek8(m_state.pc) == 0x4C) {
        uint8_t lo = bus->peek8(m_state.pc + 1);
        uint8_t hi = bus->peek8(m_state.pc + 2);
        uint16_t target = (uint16_t)lo | ((uint16_t)hi << 8);
        return target == m_state.pc;
    }
    return false;
}

int MOS6502::writeCallHarness(IBus* bus, uint32_t scratch, uint32_t routineAddr) {
    bus->write8(scratch, 0x20); // JSR
    bus->write8(scratch + 1, routineAddr & 0xFF);
    bus->write8(scratch + 2, (routineAddr >> 8) & 0xFF);
    bus->write8(scratch + 3, 0x00); // BRK (or some halt)
    return 4;
}

// Addressing modes
uint16_t MOS6502::addrBP() { return read(m_state.pc++); }
uint16_t MOS6502::addrBPX() { return (read(m_state.pc++) + m_state.x) & 0xFF; }
uint16_t MOS6502::addrBPY() { return (read(m_state.pc++) + m_state.y) & 0xFF; }
uint16_t MOS6502::addrABS() {
    uint16_t lo = read(m_state.pc++);
    uint16_t hi = read(m_state.pc++);
    return lo | (hi << 8);
}
uint16_t MOS6502::addrABSX(bool& pageCrossed) {
    uint16_t base = addrABS();
    uint16_t addr = base + m_state.x;
    pageCrossed = (base & 0xFF00) != (addr & 0xFF00);
    return addr;
}
uint16_t MOS6502::addrABSY(bool& pageCrossed) {
    uint16_t base = addrABS();
    uint16_t addr = base + m_state.y;
    pageCrossed = (base & 0xFF00) != (addr & 0xFF00);
    return addr;
}
uint16_t MOS6502::addrIND() {
    uint16_t ptr = addrABS();
    uint16_t lo = read(ptr);
    // NMOS: the high byte comes from the same page (JMP ($12FF) reads $1200);
    // the 65C02 fixed that
    uint16_t hi = m_cmos ? read((uint16_t)(ptr + 1)) : read((ptr & 0xFF00) | ((ptr + 1) & 0x00FF));
    return lo | (hi << 8);
}
uint16_t MOS6502::addrBPIND() {
    uint8_t ptr = read(m_state.pc++);
    uint16_t lo = read(ptr);
    uint16_t hi = read((uint8_t)(ptr + 1));
    return lo | (hi << 8);
}
uint16_t MOS6502::addrABSXIND() {
    uint16_t ptr = (uint16_t)(addrABS() + m_state.x);
    return read(ptr) | (read((uint16_t)(ptr + 1)) << 8);
}
uint16_t MOS6502::addrBPXIND() {
    uint8_t ptr = (read(m_state.pc++) + m_state.x) & 0xFF;
    uint16_t lo = read(ptr);
    uint16_t hi = read((ptr + 1) & 0xFF);
    return lo | (hi << 8);
}
uint16_t MOS6502::addrINDBPY(bool& pageCrossed) {
    uint8_t ptr = read(m_state.pc++);
    uint16_t lo = read(ptr);
    uint16_t hi = read((ptr + 1) & 0xFF);
    uint16_t base = lo | (hi << 8);
    uint16_t addr = base + m_state.y;
    pageCrossed = (base & 0xFF00) != (addr & 0xFF00);
    return addr;
}

// Opcode Implementations
int MOS6502::opADC(uint16_t addr) {
    uint8_t m = read(addr);
    if (m_cmos && (m_state.p & FLAG_D)) return adcDecimalCmos(m);
    if ((m_state.p & FLAG_D) && !m_noDecimal) {
        // NMOS decimal mode (Bruce Clark, "Decimal Mode in NMOS 6500 series"):
        // Z from the binary sum; N and V from the sum before the high-nibble
        // adjustment; C after it
        int c = m_state.p & FLAG_C;
        int a = m_state.a;
        uint8_t bin = (uint8_t)(a + m + c);
        int lo = (a & 0x0F) + (m & 0x0F) + c;
        if (lo >= 0x0A) lo = ((lo + 0x06) & 0x0F) + 0x10;
        int s = (a & 0xF0) + (m & 0xF0) + lo;
        m_state.p &= ~(FLAG_C | FLAG_V | FLAG_Z | FLAG_N);
        if (s & 0x80) m_state.p |= FLAG_N;
        if (~(a ^ m) & (a ^ s) & 0x80) m_state.p |= FLAG_V;
        if (s >= 0xA0) s += 0x60;
        if (s >= 0x100) m_state.p |= FLAG_C;
        if (bin == 0) m_state.p |= FLAG_Z;
        m_state.a = (uint8_t)s;
        return 0;
    }
    uint16_t sum = (uint16_t)m_state.a + (uint16_t)m + (uint16_t)(m_state.p & FLAG_C);
    m_state.p &= ~(FLAG_C | FLAG_V | FLAG_Z | FLAG_N);
    if (sum > 0xFF) m_state.p |= FLAG_C;
    if (~((uint16_t)m_state.a ^ (uint16_t)m) & ((uint16_t)m_state.a ^ sum) & 0x0080) m_state.p |= FLAG_V;
    m_state.a = (uint8_t)sum;
    updateNZ(m_state.a);
    return 0;
}

int MOS6502::opAND(uint16_t addr) {
    m_state.a &= read(addr);
    updateNZ(m_state.a);
    return 0;
}

int MOS6502::opASL(uint16_t addr) {
    uint8_t m;
    if (addr == 0xFFFF) { // Flag for Accumulator mode in this implementation
        m = m_state.a;
        m_state.p &= ~FLAG_C;
        if (m & 0x80) m_state.p |= FLAG_C;
        m_state.a = m << 1;
        updateNZ(m_state.a);
    } else {
        m = read(addr);
        const uint8_t old = m;
        m_state.p &= ~FLAG_C;
        if (m & 0x80) m_state.p |= FLAG_C;
        m <<= 1;
        rmwWrite(addr, old, m);
        updateNZ(m);
    }
    return 0;
}

int MOS6502::opBCC(uint16_t addr) {
    if (!(m_state.p & FLAG_C)) {
        uint16_t old_pc = m_state.pc;
        m_state.pc = addr;
        int c = 1;
        if ((old_pc & 0xFF00) != (m_state.pc & 0xFF00)) c++;
        return c;
    }
    return 0;
}

int MOS6502::opBCS(uint16_t addr) {
    if (m_state.p & FLAG_C) {
        uint16_t old_pc = m_state.pc;
        m_state.pc = addr;
        int c = 1;
        if ((old_pc & 0xFF00) != (m_state.pc & 0xFF00)) c++;
        return c;
    }
    return 0;
}

int MOS6502::opBEQ(uint16_t addr) {
    if (m_state.p & FLAG_Z) {
        uint16_t old_pc = m_state.pc;
        m_state.pc = addr;
        int c = 1;
        if ((old_pc & 0xFF00) != (m_state.pc & 0xFF00)) c++;
        return c;
    }
    return 0;
}

int MOS6502::opBIT(uint16_t addr) {
    uint8_t m = read(addr);
    m_state.p &= ~(FLAG_Z | FLAG_V | FLAG_N);
    if (!(m_state.a & m)) m_state.p |= FLAG_Z;
    if (m & 0x40) m_state.p |= FLAG_V;
    if (m & 0x80) m_state.p |= FLAG_N;
    return 0;
}

int MOS6502::opBMI(uint16_t addr) {
    if (m_state.p & FLAG_N) {
        uint16_t old_pc = m_state.pc;
        m_state.pc = addr;
        int c = 1;
        if ((old_pc & 0xFF00) != (m_state.pc & 0xFF00)) c++;
        return c;
    }
    return 0;
}

int MOS6502::opBNE(uint16_t addr) {
    if (!(m_state.p & FLAG_Z)) {
        uint16_t old_pc = m_state.pc;
        m_state.pc = addr;
        int c = 1;
        if ((old_pc & 0xFF00) != (m_state.pc & 0xFF00)) c++;
        return c;
    }
    return 0;
}

int MOS6502::opBPL(uint16_t addr) {
    if (!(m_state.p & FLAG_N)) {
        uint16_t old_pc = m_state.pc;
        m_state.pc = addr;
        int c = 1;
        if ((old_pc & 0xFF00) != (m_state.pc & 0xFF00)) c++;
        return c;
    }
    return 0;
}

int MOS6502::opBRK(uint16_t addr) {
    (void)addr;
    m_state.pc++;
    // BRK pushes P with bit 4 (B) and bit 5 (U) set.
    interruptSequence(m_state.p | FLAG_B | FLAG_U, 0xFFFE);   // the 65C02 clears D on BRK
    return 0;
}

// The pushes and vector of BRK, IRQ and NMI. With access sync: the pushes on
// cycles 2-4, the vector on 5-6; an NMI edge by cycle 3 takes the NMI
// vector instead (it hijacks a BRK or IRQ, whose pushed B stays), and the
// sequence doesn't poll: the handler's first instruction runs first.
void MOS6502::interruptSequence(uint8_t p, uint16_t vector) {
    if (m_sync) m_writeCycle = 2;
    push((uint8_t)(m_state.pc >> 8));
    if (m_sync) m_writeCycle = 3;
    push((uint8_t)(m_state.pc & 0xFF));
    if (m_sync) {
        m_polled = true;
        if (vector == 0xFFFE && ((m_state.nmiLine && !m_state.nmiPrev) || m_nmiEdge)) {
            vector = 0xFFFA;
            m_nmiEdge = false;
            m_state.nmiPrev = m_state.nmiLine;
        }
        m_writeCycle = 4;
    }
    push(p);
    m_state.p |= FLAG_I;
    if (m_cmos) m_state.p &= ~FLAG_D;
    if (m_sync) m_readCycle = 5;
    if (m_onVectorPull) m_onVectorPull();
    uint8_t lo = read(vector);
    if (m_sync) m_readCycle = 6;
    uint8_t hi = read((uint16_t)(vector + 1));
    m_state.pc = (uint16_t)(lo | (hi << 8));
}

int MOS6502::opBVC(uint16_t addr) {
    if (!(m_state.p & FLAG_V)) {
        uint16_t old_pc = m_state.pc;
        m_state.pc = addr;
        int c = 1;
        if ((old_pc & 0xFF00) != (m_state.pc & 0xFF00)) c++;
        return c;
    }
    return 0;
}

int MOS6502::opBVS(uint16_t addr) {
    if (m_state.p & FLAG_V) {
        uint16_t old_pc = m_state.pc;
        m_state.pc = addr;
        int c = 1;
        if ((old_pc & 0xFF00) != (m_state.pc & 0xFF00)) c++;
        return c;
    }
    return 0;
}

int MOS6502::opCLC(uint16_t addr) { (void)addr; m_state.p &= ~FLAG_C; return 0; }
int MOS6502::opCLD(uint16_t addr) { (void)addr; m_state.p &= ~FLAG_D; return 0; }
int MOS6502::opCLI(uint16_t addr) { (void)addr; m_state.p &= ~FLAG_I; return 0; }
int MOS6502::opCLV(uint16_t addr) { (void)addr; m_state.p &= ~FLAG_V; return 0; }

int MOS6502::opCMP(uint16_t addr) {
    uint8_t m = read(addr);
    uint16_t res = (uint16_t)m_state.a - (uint16_t)m;
    m_state.p &= ~FLAG_C;
    if (m_state.a >= m) m_state.p |= FLAG_C;
    updateNZ((uint8_t)res);
    return 0;
}

int MOS6502::opCPX(uint16_t addr) {
    uint8_t m = read(addr);
    uint16_t res = (uint16_t)m_state.x - (uint16_t)m;
    m_state.p &= ~FLAG_C;
    if (m_state.x >= m) m_state.p |= FLAG_C;
    updateNZ((uint8_t)res);
    return 0;
}

int MOS6502::opCPY(uint16_t addr) {
    uint8_t m = read(addr);
    uint16_t res = (uint16_t)m_state.y - (uint16_t)m;
    m_state.p &= ~FLAG_C;
    if (m_state.y >= m) m_state.p |= FLAG_C;
    updateNZ((uint8_t)res);
    return 0;
}

int MOS6502::opDEC(uint16_t addr) {
    const uint8_t old = read(addr);
    uint8_t m = old - 1;
    rmwWrite(addr, old, m);
    updateNZ(m);
    return 0;
}

int MOS6502::opDEX(uint16_t addr) { (void)addr; m_state.x--; updateNZ(m_state.x); return 0; }
int MOS6502::opDEY(uint16_t addr) { (void)addr; m_state.y--; updateNZ(m_state.y); return 0; }

int MOS6502::opEOR(uint16_t addr) {
    m_state.a ^= read(addr);
    updateNZ(m_state.a);
    return 0;
}

int MOS6502::opINC(uint16_t addr) {
    const uint8_t old = read(addr);
    uint8_t m = old + 1;
    rmwWrite(addr, old, m);
    updateNZ(m);
    return 0;
}

int MOS6502::opINX(uint16_t addr) { (void)addr; m_state.x++; updateNZ(m_state.x); return 0; }
int MOS6502::opINY(uint16_t addr) { (void)addr; m_state.y++; updateNZ(m_state.y); return 0; }

int MOS6502::opJMP(uint16_t addr) {
    m_state.pc = addr;
    return 0;
}

// JSR reads its address's low byte, pushes the return address (the address
// of its high byte) on cycles 3 and 4, and only then reads the high byte: a
// JSR whose high byte is on the stack page reads what it just pushed
// (CPU/jsrselfmod). `addr` is the low byte.
int MOS6502::opJSR(uint16_t addr) {
    const uint16_t ret = m_state.pc;
    if (m_sync) m_writeCycle = 3;
    push((uint8_t)(ret >> 8));
    if (m_sync) m_writeCycle = 4;
    push((uint8_t)(ret & 0xFF));
    if (m_sync) m_writeCycle = 5;
    const uint8_t hi = read(ret);
    m_state.pc = (uint16_t)((hi << 8) | (addr & 0xFF));
    return 0;
}

int MOS6502::opLDA(uint16_t addr) { m_state.a = read(addr); updateNZ(m_state.a); return 0; }
int MOS6502::opLDX(uint16_t addr) { m_state.x = read(addr); updateNZ(m_state.x); return 0; }
int MOS6502::opLDY(uint16_t addr) { m_state.y = read(addr); updateNZ(m_state.y); return 0; }

int MOS6502::opLSR(uint16_t addr) {
    uint8_t m;
    if (addr == 0xFFFF) {
        m = m_state.a;
        m_state.p &= ~FLAG_C;
        if (m & 0x01) m_state.p |= FLAG_C;
        m_state.a = m >> 1;
        updateNZ(m_state.a);
    } else {
        m = read(addr);
        const uint8_t old = m;
        m_state.p &= ~FLAG_C;
        if (m & 0x01) m_state.p |= FLAG_C;
        m >>= 1;
        rmwWrite(addr, old, m);
        updateNZ(m);
    }
    return 0;
}

int MOS6502::opNOP(uint16_t addr) { (void)addr; return 0; }

int MOS6502::opORA(uint16_t addr) {
    m_state.a |= read(addr);
    updateNZ(m_state.a);
    return 0;
}

int MOS6502::opPHA(uint16_t addr) { (void)addr; push(m_state.a); return 0; }
int MOS6502::opPHP(uint16_t addr) { (void)addr; push(m_state.p | FLAG_B); return 0; }
int MOS6502::opPLA(uint16_t addr) { (void)addr; m_state.a = pop(); updateNZ(m_state.a); return 0; }
int MOS6502::opPLP(uint16_t addr) { (void)addr; m_state.p = (pop() & ~FLAG_B) | FLAG_U; return 0; }

int MOS6502::opROL(uint16_t addr) {
    uint8_t m;
    uint8_t c = (m_state.p & FLAG_C) ? 1 : 0;
    if (addr == 0xFFFF) {
        m = m_state.a;
        m_state.p &= ~FLAG_C;
        if (m & 0x80) m_state.p |= FLAG_C;
        m_state.a = (m << 1) | c;
        updateNZ(m_state.a);
    } else {
        m = read(addr);
        const uint8_t old = m;
        m_state.p &= ~FLAG_C;
        if (m & 0x80) m_state.p |= FLAG_C;
        m = (m << 1) | c;
        rmwWrite(addr, old, m);
        updateNZ(m);
    }
    return 0;
}

int MOS6502::opROR(uint16_t addr) {
    uint8_t m;
    uint8_t c = (m_state.p & FLAG_C) ? 0x80 : 0;
    if (addr == 0xFFFF) {
        m = m_state.a;
        m_state.p &= ~FLAG_C;
        if (m & 0x01) m_state.p |= FLAG_C;
        m_state.a = (m >> 1) | c;
        updateNZ(m_state.a);
    } else {
        m = read(addr);
        const uint8_t old = m;
        m_state.p &= ~FLAG_C;
        if (m & 0x01) m_state.p |= FLAG_C;
        m = (m >> 1) | c;
        rmwWrite(addr, old, m);
        updateNZ(m);
    }
    return 0;
}

int MOS6502::opRTI(uint16_t addr) {
    (void)addr;
    // Pulls on cycles 3-5; the poll (cycle 4) sees the pulled I
    if (m_sync) m_readCycle = 3;
    m_state.p = (pop() & ~FLAG_B) | FLAG_U;
    if (m_sync) m_readCycle = 4;
    uint8_t lo = pop();
    if (m_sync) m_readCycle = 5;
    uint8_t hi = pop();
    m_state.pc = lo | (hi << 8);
    return 0;
}

int MOS6502::opRTS(uint16_t addr) {
    (void)addr;
    uint8_t lo = pop();
    uint8_t hi = pop();
    m_state.pc = (lo | (hi << 8)) + 1;
    return 0;
}

int MOS6502::opSBC(uint16_t addr) {
    uint8_t raw = read(addr);
    if (m_cmos && (m_state.p & FLAG_D)) return sbcDecimalCmos(raw);
    uint8_t m = raw ^ 0xFF;
    int carryIn = m_state.p & FLAG_C;
    uint8_t a = m_state.a;
    uint16_t sum = (uint16_t)a + (uint16_t)m + (uint16_t)carryIn;
    m_state.p &= ~(FLAG_C | FLAG_V | FLAG_Z | FLAG_N);
    if (sum > 0xFF) m_state.p |= FLAG_C;
    if (~((uint16_t)a ^ (uint16_t)m) & ((uint16_t)a ^ sum) & 0x0080) m_state.p |= FLAG_V;
    m_state.a = (uint8_t)sum;
    updateNZ(m_state.a);
    if ((m_state.p & FLAG_D) && !m_noDecimal) {
        // NMOS decimal mode (Bruce Clark): flags as in binary (above), the
        // result BCD-adjusted per nibble
        int lo = (a & 0x0F) - (raw & 0x0F) + carryIn - 1;
        if (lo < 0) lo = ((lo - 0x06) & 0x0F) - 0x10;
        int r = (a & 0xF0) - (raw & 0xF0) + lo;
        if (r < 0) r -= 0x60;
        m_state.a = (uint8_t)r;
    }
    return 0;
}

int MOS6502::opSEC(uint16_t addr) { (void)addr; m_state.p |= FLAG_C; return 0; }
int MOS6502::opSED(uint16_t addr) { (void)addr; m_state.p |= FLAG_D; return 0; }
int MOS6502::opSEI(uint16_t addr) { (void)addr; m_state.p |= FLAG_I; return 0; }

int MOS6502::opSTA(uint16_t addr) {
    write(addr, m_state.a);
    return 0;
}
int MOS6502::opSTX(uint16_t addr) { write(addr, m_state.x); return 0; }
int MOS6502::opSTY(uint16_t addr) { write(addr, m_state.y); return 0; }

int MOS6502::opTAX(uint16_t addr) { (void)addr; m_state.x = m_state.a; updateNZ(m_state.x); return 0; }
int MOS6502::opTAY(uint16_t addr) { (void)addr; m_state.y = m_state.a; updateNZ(m_state.y); return 0; }
int MOS6502::opTSX(uint16_t addr) { (void)addr; m_state.x = m_state.sp; updateNZ(m_state.x); return 0; }
int MOS6502::opTXA(uint16_t addr) { (void)addr; m_state.a = m_state.x; updateNZ(m_state.a); return 0; }
int MOS6502::opTXS(uint16_t addr) { (void)addr; m_state.sp = m_state.x; return 0; }
int MOS6502::opTYA(uint16_t addr) { (void)addr; m_state.a = m_state.y; updateNZ(m_state.a); return 0; }

// Illegal Opcodes
int MOS6502::opKIL(uint16_t addr) { (void)addr; return 0; }
int MOS6502::opSLO(uint16_t addr) { opASL(addr); m_replay = true; return opORA(addr); }
int MOS6502::opRLA(uint16_t addr) { opROL(addr); m_replay = true; return opAND(addr); }
int MOS6502::opSRE(uint16_t addr) { opLSR(addr); m_replay = true; return opEOR(addr); }
int MOS6502::opRRA(uint16_t addr) { opROR(addr); m_replay = true; return opADC(addr); }
int MOS6502::opSAX(uint16_t addr) { write(addr, m_state.a & m_state.x); return 0; }
int MOS6502::opLAX(uint16_t addr) { m_state.a = m_state.x = read(addr); updateNZ(m_state.a); return 0; }
int MOS6502::opDCP(uint16_t addr) { const uint8_t m = read(addr); rmwWrite(addr, m, (uint8_t)(m - 1)); m_replay = true; return opCMP(addr); }
int MOS6502::opISC(uint16_t addr) { const uint8_t m = read(addr); rmwWrite(addr, m, (uint8_t)(m + 1)); m_replay = true; return opSBC(addr); }
// The immediate operand is at `addr` (the IMM mode has already stepped the PC)
int MOS6502::opANC(uint16_t addr) { m_state.a &= read(addr); updateNZ(m_state.a); if (m_state.p & FLAG_N) m_state.p |= FLAG_C; else m_state.p &= ~FLAG_C; return 0; }
int MOS6502::opALR(uint16_t addr) { m_state.a &= read(addr); return opLSR(0xFFFF); }
// ARR: AND then ROR A, with its own flags ("No More Secrets", NMOS 6510
// unintended opcodes): C = bit 6, V = bit 6 ^ bit 5; in decimal mode N is
// the old carry, V from the AND result, and each nibble is BCD-adjusted.
int MOS6502::opARR(uint16_t addr) {
    uint8_t t = m_state.a & read(addr);
    uint8_t cin = (m_state.p & FLAG_C) ? 0x80 : 0;
    uint8_t r = (uint8_t)((t >> 1) | cin);
    m_state.p &= ~(FLAG_N | FLAG_Z | FLAG_C | FLAG_V);
    if (!(m_state.p & FLAG_D) || m_noDecimal) {
        if (r & 0x80) m_state.p |= FLAG_N;
        if (!r) m_state.p |= FLAG_Z;
        if (r & 0x40) m_state.p |= FLAG_C;
        if (((r >> 6) ^ (r >> 5)) & 1) m_state.p |= FLAG_V;
        m_state.a = r;
        return 0;
    }
    if (cin) m_state.p |= FLAG_N;
    if (!r) m_state.p |= FLAG_Z;
    if ((t ^ r) & 0x40) m_state.p |= FLAG_V;
    if ((t & 0x0F) + (t & 0x01) > 0x05) r = (uint8_t)((r & 0xF0) | ((r + 0x06) & 0x0F));
    if ((t & 0xF0) + (t & 0x10) > 0x50) { r = (uint8_t)(r + 0x60); m_state.p |= FLAG_C; }
    m_state.a = r;
    return 0;
}
// XAA/ANE and LXA depend on the chip ("magic" constant); $EE is the common
// value (SingleStepTests 6502). ANE whose operand fetch waited for BA (RDY)
// loses bits 0 and 4 of it (VICE: $EF, $EE in the RDY cycle; CPU/ane)
int MOS6502::opXAA(uint16_t addr) {
    const uint8_t imm = read(addr);
    const uint8_t magic = (m_baWaits & 2) ? (uint8_t)(m_aneMagic & 0xEE) : m_aneMagic;
    m_state.a = (uint8_t)((m_state.a | magic) & m_state.x & imm);
    updateNZ(m_state.a);
    return 0;
}
int MOS6502::opLXA(uint16_t addr) { m_state.a = m_state.x = (uint8_t)((m_state.a | m_magic) & read(addr)); updateNZ(m_state.a); return 0; }
int MOS6502::opAXS(uint16_t addr) { uint8_t m = read(addr); uint8_t res = (m_state.a & m_state.x) - m; m_state.p &= ~FLAG_C; if ((m_state.a & m_state.x) >= m) m_state.p |= FLAG_C; m_state.x = res; updateNZ(m_state.x); return 0; }
// SHA/AHX, TAS, SHY, SHX store register & (high byte of the base address + 1);
// when the index crosses a page, that value also becomes the high byte of the
// address written (common NMOS behaviour, as SingleStepTests records it). If
// the cycle before the write waited for BA (sprite or character DMA), the
// value stored drops the & (H+1); the address doesn't (VICE, CPU/sha, shxy)
void MOS6502::storeAndHigh(uint16_t addr, uint8_t index, uint8_t value) {
    uint16_t base = (uint16_t)(addr - index);
    uint8_t v = (uint8_t)(value & ((base >> 8) + 1));
    if ((base ^ addr) & 0xFF00) addr = (uint16_t)((v << 8) | (addr & 0xFF));
    if (m_writeCycle > 0) {
        syncTo(m_writeCycle);           // through the dummy read before the write
        if ((m_baWaits >> (m_writeCycle - 1)) & 1) v = value;
    }
    write(addr, v);
}
int MOS6502::opAHX(uint16_t addr) { storeAndHigh(addr, m_state.y, m_state.a & m_state.x); return 0; }
int MOS6502::opTAS(uint16_t addr) { m_state.sp = m_state.a & m_state.x; storeAndHigh(addr, m_state.y, m_state.sp); return 0; }
int MOS6502::opSHY(uint16_t addr) { storeAndHigh(addr, m_state.x, m_state.y); return 0; }
int MOS6502::opSHX(uint16_t addr) { storeAndHigh(addr, m_state.y, m_state.x); return 0; }
int MOS6502::opLAS(uint16_t addr) { m_state.a = m_state.x = m_state.sp &= read(addr); updateNZ(m_state.a); return 0; }

// An indexed page crossing costs a cycle only for instructions that just read
// (stores and read-modify-write instructions always take the longer path)
bool MOS6502::pagePenalty(uint8_t op) const {
    if (m_cmos) return m_ops[op].penalty;
    static bool table[256];
    static bool built = false;
    if (!built) {
        for (int i = 0; i < 256; i++) {
            OpcodeFn fn = s_opcodes[i].fn;
            table[i] = fn == &MOS6502::opADC || fn == &MOS6502::opAND || fn == &MOS6502::opCMP ||
                       fn == &MOS6502::opEOR || fn == &MOS6502::opLDA || fn == &MOS6502::opLDX ||
                       fn == &MOS6502::opLDY || fn == &MOS6502::opORA || fn == &MOS6502::opSBC ||
                       fn == &MOS6502::opLAX || fn == &MOS6502::opLAS || fn == &MOS6502::opNOP;
        }
        built = true;
    }
    return table[op];
}

// Opcode Table
const MOS6502::Opcode MOS6502::s_opcodes[256] = {
    {"BRK", &MOS6502::opBRK, Mode::IMP, 7}, {"ORA", &MOS6502::opORA, Mode::BPXIND, 6}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"SLO", &MOS6502::opSLO, Mode::BPXIND, 8},
    {"NOP", &MOS6502::opNOP, Mode::BP, 3}, {"ORA", &MOS6502::opORA, Mode::BP, 3}, {"ASL", &MOS6502::opASL, Mode::BP, 5}, {"SLO", &MOS6502::opSLO, Mode::BP, 5},
    {"PHP", &MOS6502::opPHP, Mode::IMP, 3}, {"ORA", &MOS6502::opORA, Mode::IMM, 2}, {"ASL", &MOS6502::opASL, Mode::ACC, 2}, {"ANC", &MOS6502::opANC, Mode::IMM, 2},
    {"NOP", &MOS6502::opNOP, Mode::ABS, 4}, {"ORA", &MOS6502::opORA, Mode::ABS, 4}, {"ASL", &MOS6502::opASL, Mode::ABS, 6}, {"SLO", &MOS6502::opSLO, Mode::ABS, 6},
    {"BPL", &MOS6502::opBPL, Mode::REL, 2}, {"ORA", &MOS6502::opORA, Mode::INDBPY, 5}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"SLO", &MOS6502::opSLO, Mode::INDBPY, 8},
    {"NOP", &MOS6502::opNOP, Mode::BPX, 4}, {"ORA", &MOS6502::opORA, Mode::BPX, 4}, {"ASL", &MOS6502::opASL, Mode::BPX, 6}, {"SLO", &MOS6502::opSLO, Mode::BPX, 6},
    {"CLC", &MOS6502::opCLC, Mode::IMP, 2}, {"ORA", &MOS6502::opORA, Mode::ABSY, 4}, {"NOP", &MOS6502::opNOP, Mode::IMP, 2}, {"SLO", &MOS6502::opSLO, Mode::ABSY, 7},
    {"NOP", &MOS6502::opNOP, Mode::ABSX, 4}, {"ORA", &MOS6502::opORA, Mode::ABSX, 4}, {"ASL", &MOS6502::opASL, Mode::ABSX, 7}, {"SLO", &MOS6502::opSLO, Mode::ABSX, 7},
    {"JSR", &MOS6502::opJSR, Mode::ABS, 6}, {"AND", &MOS6502::opAND, Mode::BPXIND, 6}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"RLA", &MOS6502::opRLA, Mode::BPXIND, 8},
    {"BIT", &MOS6502::opBIT, Mode::BP, 3}, {"AND", &MOS6502::opAND, Mode::BP, 3}, {"ROL", &MOS6502::opROL, Mode::BP, 5}, {"RLA", &MOS6502::opRLA, Mode::BP, 5},
    {"PLP", &MOS6502::opPLP, Mode::IMP, 4}, {"AND", &MOS6502::opAND, Mode::IMM, 2}, {"ROL", &MOS6502::opROL, Mode::ACC, 2}, {"ANC", &MOS6502::opANC, Mode::IMM, 2},
    {"BIT", &MOS6502::opBIT, Mode::ABS, 4}, {"AND", &MOS6502::opAND, Mode::ABS, 4}, {"ROL", &MOS6502::opROL, Mode::ABS, 6}, {"RLA", &MOS6502::opRLA, Mode::ABS, 6},
    {"BMI", &MOS6502::opBMI, Mode::REL, 2}, {"AND", &MOS6502::opAND, Mode::INDBPY, 5}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"RLA", &MOS6502::opRLA, Mode::INDBPY, 8},
    {"NOP", &MOS6502::opNOP, Mode::BPX, 4}, {"AND", &MOS6502::opAND, Mode::BPX, 4}, {"ROL", &MOS6502::opROL, Mode::BPX, 6}, {"RLA", &MOS6502::opRLA, Mode::BPX, 6},
    {"SEC", &MOS6502::opSEC, Mode::IMP, 2}, {"AND", &MOS6502::opAND, Mode::ABSY, 4}, {"NOP", &MOS6502::opNOP, Mode::IMP, 2}, {"RLA", &MOS6502::opRLA, Mode::ABSY, 7},
    {"NOP", &MOS6502::opNOP, Mode::ABSX, 4}, {"AND", &MOS6502::opAND, Mode::ABSX, 4}, {"ROL", &MOS6502::opROL, Mode::ABSX, 7}, {"RLA", &MOS6502::opRLA, Mode::ABSX, 7},
    {"RTI", &MOS6502::opRTI, Mode::IMP, 6}, {"EOR", &MOS6502::opEOR, Mode::BPXIND, 6}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"SRE", &MOS6502::opSRE, Mode::BPXIND, 8},
    {"NOP", &MOS6502::opNOP, Mode::BP, 3}, {"EOR", &MOS6502::opEOR, Mode::BP, 3}, {"LSR", &MOS6502::opLSR, Mode::BP, 5}, {"SRE", &MOS6502::opSRE, Mode::BP, 5},
    {"PHA", &MOS6502::opPHA, Mode::IMP, 3}, {"EOR", &MOS6502::opEOR, Mode::IMM, 2}, {"LSR", &MOS6502::opLSR, Mode::ACC, 2}, {"ALR", &MOS6502::opALR, Mode::IMM, 2},
    {"JMP", &MOS6502::opJMP, Mode::ABS, 3}, {"EOR", &MOS6502::opEOR, Mode::ABS, 4}, {"LSR", &MOS6502::opLSR, Mode::ABS, 6}, {"SRE", &MOS6502::opSRE, Mode::ABS, 6},
    {"BVC", &MOS6502::opBVC, Mode::REL, 2}, {"EOR", &MOS6502::opEOR, Mode::INDBPY, 5}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"SRE", &MOS6502::opSRE, Mode::INDBPY, 8},
    {"NOP", &MOS6502::opNOP, Mode::BPX, 4}, {"EOR", &MOS6502::opEOR, Mode::BPX, 4}, {"LSR", &MOS6502::opLSR, Mode::BPX, 6}, {"SRE", &MOS6502::opSRE, Mode::BPX, 6},
    {"CLI", &MOS6502::opCLI, Mode::IMP, 2}, {"EOR", &MOS6502::opEOR, Mode::ABSY, 4}, {"NOP", &MOS6502::opNOP, Mode::IMP, 2}, {"SRE", &MOS6502::opSRE, Mode::ABSY, 7},
    {"NOP", &MOS6502::opNOP, Mode::ABSX, 4}, {"EOR", &MOS6502::opEOR, Mode::ABSX, 4}, {"LSR", &MOS6502::opLSR, Mode::ABSX, 7}, {"SRE", &MOS6502::opSRE, Mode::ABSX, 7},
    {"RTS", &MOS6502::opRTS, Mode::IMP, 6}, {"ADC", &MOS6502::opADC, Mode::BPXIND, 6}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"RRA", &MOS6502::opRRA, Mode::BPXIND, 8},
    {"NOP", &MOS6502::opNOP, Mode::BP, 3}, {"ADC", &MOS6502::opADC, Mode::BP, 3}, {"ROR", &MOS6502::opROR, Mode::BP, 5}, {"RRA", &MOS6502::opRRA, Mode::BP, 5},
    {"PLA", &MOS6502::opPLA, Mode::IMP, 4}, {"ADC", &MOS6502::opADC, Mode::IMM, 2}, {"ROR", &MOS6502::opROR, Mode::ACC, 2}, {"ARR", &MOS6502::opARR, Mode::IMM, 2},
    {"JMP", &MOS6502::opJMP, Mode::IND, 5}, {"ADC", &MOS6502::opADC, Mode::ABS, 4}, {"ROR", &MOS6502::opROR, Mode::ABS, 6}, {"RRA", &MOS6502::opRRA, Mode::ABS, 6},
    {"BVS", &MOS6502::opBVS, Mode::REL, 2}, {"ADC", &MOS6502::opADC, Mode::INDBPY, 5}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"RRA", &MOS6502::opRRA, Mode::INDBPY, 8},
    {"NOP", &MOS6502::opNOP, Mode::BPX, 4}, {"ADC", &MOS6502::opADC, Mode::BPX, 4}, {"ROR", &MOS6502::opROR, Mode::BPX, 6}, {"RRA", &MOS6502::opRRA, Mode::BPX, 6},
    {"SEI", &MOS6502::opSEI, Mode::IMP, 2}, {"ADC", &MOS6502::opADC, Mode::ABSY, 4}, {"NOP", &MOS6502::opNOP, Mode::IMP, 2}, {"RRA", &MOS6502::opRRA, Mode::ABSY, 7},
    {"NOP", &MOS6502::opNOP, Mode::ABSX, 4}, {"ADC", &MOS6502::opADC, Mode::ABSX, 4}, {"ROR", &MOS6502::opROR, Mode::ABSX, 7}, {"RRA", &MOS6502::opRRA, Mode::ABSX, 7},
    {"NOP", &MOS6502::opNOP, Mode::IMM, 2}, {"STA", &MOS6502::opSTA, Mode::BPXIND, 6}, {"NOP", &MOS6502::opNOP, Mode::IMM, 2}, {"SAX", &MOS6502::opSAX, Mode::BPXIND, 6},
    {"STY", &MOS6502::opSTY, Mode::BP, 3}, {"STA", &MOS6502::opSTA, Mode::BP, 3}, {"STX", &MOS6502::opSTX, Mode::BP, 3}, {"SAX", &MOS6502::opSAX, Mode::BP, 3},
    {"DEY", &MOS6502::opDEY, Mode::IMP, 2}, {"NOP", &MOS6502::opNOP, Mode::IMM, 2}, {"TXA", &MOS6502::opTXA, Mode::IMP, 2}, {"XAA", &MOS6502::opXAA, Mode::IMM, 2},
    {"STY", &MOS6502::opSTY, Mode::ABS, 4}, {"STA", &MOS6502::opSTA, Mode::ABS, 4}, {"STX", &MOS6502::opSTX, Mode::ABS, 4}, {"SAX", &MOS6502::opSAX, Mode::ABS, 4},
    {"BCC", &MOS6502::opBCC, Mode::REL, 2}, {"STA", &MOS6502::opSTA, Mode::INDBPY, 6}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"AHX", &MOS6502::opAHX, Mode::INDBPY, 6},
    {"STY", &MOS6502::opSTY, Mode::BPX, 4}, {"STA", &MOS6502::opSTA, Mode::BPX, 4}, {"STX", &MOS6502::opSTX, Mode::BPY, 4}, {"SAX", &MOS6502::opSAX, Mode::BPY, 4},
    {"TYA", &MOS6502::opTYA, Mode::IMP, 2}, {"STA", &MOS6502::opSTA, Mode::ABSY, 5}, {"TXS", &MOS6502::opTXS, Mode::IMP, 2}, {"TAS", &MOS6502::opTAS, Mode::ABSY, 5},
    {"SHY", &MOS6502::opSHY, Mode::ABSX, 5}, {"STA", &MOS6502::opSTA, Mode::ABSX, 5}, {"SHX", &MOS6502::opSHX, Mode::ABSY, 5}, {"AHX", &MOS6502::opAHX, Mode::ABSY, 5},
    {"LDY", &MOS6502::opLDY, Mode::IMM, 2}, {"LDA", &MOS6502::opLDA, Mode::BPXIND, 6}, {"LDX", &MOS6502::opLDX, Mode::IMM, 2}, {"LAX", &MOS6502::opLAX, Mode::BPXIND, 6},
    {"LDY", &MOS6502::opLDY, Mode::BP, 3}, {"LDA", &MOS6502::opLDA, Mode::BP, 3}, {"LDX", &MOS6502::opLDX, Mode::BP, 3}, {"LAX", &MOS6502::opLAX, Mode::BP, 3},
    {"TAY", &MOS6502::opTAY, Mode::IMP, 2}, {"LDA", &MOS6502::opLDA, Mode::IMM, 2}, {"TAX", &MOS6502::opTAX, Mode::IMP, 2}, {"LXA", &MOS6502::opLXA, Mode::IMM, 2},
    {"LDY", &MOS6502::opLDY, Mode::ABS, 4}, {"LDA", &MOS6502::opLDA, Mode::ABS, 4}, {"LDX", &MOS6502::opLDX, Mode::ABS, 4}, {"LAX", &MOS6502::opLAX, Mode::ABS, 4},
    {"BCS", &MOS6502::opBCS, Mode::REL, 2}, {"LDA", &MOS6502::opLDA, Mode::INDBPY, 5}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"LAX", &MOS6502::opLAX, Mode::INDBPY, 5},
    {"LDY", &MOS6502::opLDY, Mode::BPX, 4}, {"LDA", &MOS6502::opLDA, Mode::BPX, 4}, {"LDX", &MOS6502::opLDX, Mode::BPY, 4}, {"LAX", &MOS6502::opLAX, Mode::BPY, 4},
    {"CLV", &MOS6502::opCLV, Mode::IMP, 2}, {"LDA", &MOS6502::opLDA, Mode::ABSY, 4}, {"TSX", &MOS6502::opTSX, Mode::IMP, 2}, {"LAS", &MOS6502::opLAS, Mode::ABSY, 4},
    {"LDY", &MOS6502::opLDY, Mode::ABSX, 4}, {"LDA", &MOS6502::opLDA, Mode::ABSX, 4}, {"LDX", &MOS6502::opLDX, Mode::ABSY, 4}, {"LAX", &MOS6502::opLAX, Mode::ABSY, 4},
    {"CPY", &MOS6502::opCPY, Mode::IMM, 2}, {"CMP", &MOS6502::opCMP, Mode::BPXIND, 6}, {"NOP", &MOS6502::opNOP, Mode::IMM, 2}, {"DCP", &MOS6502::opDCP, Mode::BPXIND, 8},
    {"CPY", &MOS6502::opCPY, Mode::BP, 3}, {"CMP", &MOS6502::opCMP, Mode::BP, 3}, {"DEC", &MOS6502::opDEC, Mode::BP, 5}, {"DCP", &MOS6502::opDCP, Mode::BP, 5},
    {"INY", &MOS6502::opINY, Mode::IMP, 2}, {"CMP", &MOS6502::opCMP, Mode::IMM, 2}, {"DEX", &MOS6502::opDEX, Mode::IMP, 2}, {"AXS", &MOS6502::opAXS, Mode::IMM, 2},
    {"CPY", &MOS6502::opCPY, Mode::ABS, 4}, {"CMP", &MOS6502::opCMP, Mode::ABS, 4}, {"DEC", &MOS6502::opDEC, Mode::ABS, 6}, {"DCP", &MOS6502::opDCP, Mode::ABS, 6},
    {"BNE", &MOS6502::opBNE, Mode::REL, 2}, {"CMP", &MOS6502::opCMP, Mode::INDBPY, 5}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"DCP", &MOS6502::opDCP, Mode::INDBPY, 8},
    {"NOP", &MOS6502::opNOP, Mode::BPX, 4}, {"CMP", &MOS6502::opCMP, Mode::BPX, 4}, {"DEC", &MOS6502::opDEC, Mode::BPX, 6}, {"DCP", &MOS6502::opDCP, Mode::BPX, 6},
    {"CLD", &MOS6502::opCLD, Mode::IMP, 2}, {"CMP", &MOS6502::opCMP, Mode::ABSY, 4}, {"NOP", &MOS6502::opNOP, Mode::IMP, 2}, {"DCP", &MOS6502::opDCP, Mode::ABSY, 7},
    {"NOP", &MOS6502::opNOP, Mode::ABSX, 4}, {"CMP", &MOS6502::opCMP, Mode::ABSX, 4}, {"DEC", &MOS6502::opDEC, Mode::ABSX, 7}, {"DCP", &MOS6502::opDCP, Mode::ABSX, 7},
    {"CPX", &MOS6502::opCPX, Mode::IMM, 2}, {"SBC", &MOS6502::opSBC, Mode::BPXIND, 6}, {"NOP", &MOS6502::opNOP, Mode::IMM, 2}, {"ISC", &MOS6502::opISC, Mode::BPXIND, 8},
    {"CPX", &MOS6502::opCPX, Mode::BP, 3}, {"SBC", &MOS6502::opSBC, Mode::BP, 3}, {"INC", &MOS6502::opINC, Mode::BP, 5}, {"ISC", &MOS6502::opISC, Mode::BP, 5},
    {"INX", &MOS6502::opINX, Mode::IMP, 2}, {"SBC", &MOS6502::opSBC, Mode::IMM, 2}, {"NOP", &MOS6502::opNOP, Mode::IMP, 2}, {"SBC", &MOS6502::opSBC, Mode::IMM, 2},
    {"CPX", &MOS6502::opCPX, Mode::ABS, 4}, {"SBC", &MOS6502::opSBC, Mode::ABS, 4}, {"INC", &MOS6502::opINC, Mode::ABS, 6}, {"ISC", &MOS6502::opISC, Mode::ABS, 6},
    {"BEQ", &MOS6502::opBEQ, Mode::REL, 2}, {"SBC", &MOS6502::opSBC, Mode::INDBPY, 5}, {"KIL", &MOS6502::opKIL, Mode::IMP, 2}, {"ISC", &MOS6502::opISC, Mode::INDBPY, 8},
    {"NOP", &MOS6502::opNOP, Mode::BPX, 4}, {"SBC", &MOS6502::opSBC, Mode::BPX, 4}, {"INC", &MOS6502::opINC, Mode::BPX, 6}, {"ISC", &MOS6502::opISC, Mode::BPX, 6},
    {"SED", &MOS6502::opSED, Mode::IMP, 2}, {"SBC", &MOS6502::opSBC, Mode::ABSY, 4}, {"NOP", &MOS6502::opNOP, Mode::IMP, 2}, {"ISC", &MOS6502::opISC, Mode::ABSY, 7},
    {"NOP", &MOS6502::opNOP, Mode::ABSX, 4}, {"SBC", &MOS6502::opSBC, Mode::ABSX, 4}, {"INC", &MOS6502::opINC, Mode::ABSX, 7}, {"ISC", &MOS6502::opISC, Mode::ABSX, 7}
};

int MOS6502::step() {
    m_lastWrites = 0;
    // If CPU is halted (e.g. by ANTIC DMA or WSYNC), it consumes 1 cycle and does nothing.
    if (m_state.haltLine) {
        m_state.cycles++;
        return 1;
    }
    // 65C02 STP: stopped until reset. WAI: until an interrupt line is
    // asserted (with I set, execution then continues without the IRQ).
    if (m_state.stopped) {
        m_state.cycles++;
        return 1;
    }
    if (m_state.waiting) {
        if (m_state.irqLine || (m_state.nmiLine && !m_state.nmiPrev)) {
            m_state.waiting = 0;
        } else {
            m_state.cycles++;
            return 1;
        }
    }

    // With access sync the interrupt lines were polled in the last
    // instruction's second-to-last cycle; without, they're looked at now
    bool takeNmi, takeIrq;
    if (m_sync) {
        takeNmi = m_nmiPending;
        takeIrq = !takeNmi && m_irqPending;
        m_nmiPending = m_irqPending = false;
        m_polledI = -1;
        if (takeNmi || takeIrq) {
            m_readCycle = m_writeCycle = 6;     // pushes and vector: RAM, timing aside
            m_pollCycle = 5;
            m_polled = true;                    // polled at the end, I set
            m_lastWrites = 0x1C;
        }
    } else {
        takeNmi = m_state.nmiLine && !m_state.nmiPrev;
        if (!takeNmi) m_state.nmiPrev = m_state.nmiLine;
        // IRQ (level-sensitive). With poll latency, the I flag the last
        // instruction's poll saw (CLI/SEI/PLP change it after the poll).
        const bool masked = m_polledI >= 0 ? m_polledI != 0 : (m_state.p & FLAG_I) != 0;
        m_polledI = -1;
        takeIrq = !takeNmi && m_state.irqLine && !masked;
    }

    // NMI handling (falling edge)
    if (takeNmi) {
        log(SIM_LOG_DEBUG, "6502: Taking NMI");
        // the debugger: the next step is the handler's first instruction (its history marks it)
        if (m_observer) m_observer->onInterrupt(this, ExecutionObserver::InterruptKind::Nmi);
        if (!m_sync) m_state.nmiPrev = 1;
        // IRQ/NMI pushes P with B=0 and U=1
        interruptSequence((m_state.p & ~FLAG_B) | FLAG_U, 0xFFFA);
        m_state.cycles += 7;
        m_lastWrites = 0x1C;                     // pushes on cycles 2-4
        if (m_sync) m_readCycle = m_writeCycle = -1;
        return 7;
    }

    if (takeIrq) {
        log(SIM_LOG_DEBUG, "6502: Taking IRQ");
        // the debugger: the next step is the handler's first instruction (its history marks it)
        if (m_observer) m_observer->onInterrupt(this, ExecutionObserver::InterruptKind::Irq);
        // IRQ/NMI pushes P with B=0 and U=1
        interruptSequence((m_state.p & ~FLAG_B) | FLAG_U, 0xFFFE);
        m_state.cycles += 7;
        m_lastWrites = 0x1C;                     // pushes on cycles 2-4
        if (m_sync) m_readCycle = m_writeCycle = -1;
        return 7;
    }

    // Configured intercepts (e.g. a KERNAL routine served from the host)
    if (m_pcHook && m_pcHook->armed(m_state.pc) && m_pcHook->fire(this, m_state.pc)) {
        m_state.cycles += 6;
        return 6;
    }

    uint16_t pc = m_state.pc;
    // With access sync the opcode and operand fetches (and pointer reads)
    // come on their own cycles, in order: code can run from a timer
    if (m_sync) { m_fetchCycle = 0; m_baWaits = 0; }
    uint8_t op = read(m_state.pc++);
    const Opcode& info = m_ops[op];
    m_curOp = op;
    // A 2-cycle instruction polls in its opcode cycle, before its operand
    // fetch (a fetch past the poll cycle polls first)
    if (m_sync) { m_pollCycle = info.cycles - 2; m_polled = false; }

    int extraCycles = 0;
    bool pageCrossed = false;
    uint16_t addr = 0;

    switch (info.mode) {
        case Mode::IMP:    addr = 0; break;
        case Mode::ACC:    addr = 0xFFFF; break;
        case Mode::IMM:    addr = m_state.pc++; break;
        case Mode::BP:     addr = addrBP(); break;
        case Mode::BPX:    addr = addrBPX(); break;
        case Mode::BPY:    addr = addrBPY(); break;
        case Mode::ABS:    addr = info.fn == &MOS6502::opJSR ? read(m_state.pc++) : addrABS(); break;
        case Mode::ABSX:   addr = addrABSX(pageCrossed); if (pageCrossed && pagePenalty(op)) extraCycles++; break;
        case Mode::ABSY:   addr = addrABSY(pageCrossed); if (pageCrossed && pagePenalty(op)) extraCycles++; break;
        case Mode::IND:    addr = addrIND(); break;
        case Mode::BPXIND: addr = addrBPXIND(); break;
        case Mode::INDBPY: addr = addrINDBPY(pageCrossed); if (pageCrossed && pagePenalty(op)) extraCycles++; break;
        case Mode::REL: {
            int8_t rel = (int8_t)read(m_state.pc++);
            addr = m_state.pc + rel;
            break;
        }
        case Mode::BPIND:   addr = addrBPIND(); break;
        case Mode::ABSXIND: addr = addrABSXIND(); break;
        case Mode::BPREL: {
            addr = read(m_state.pc++);
            int8_t rel = (int8_t)read(m_state.pc++);
            m_branchTarget = (uint16_t)(m_state.pc + rel);
            break;
        }
    }
    m_fetchCycle = -1;

    if (m_observer) {
        if (m_observer->needsDisasm()) {
            uint16_t pcAfterDecode = m_state.pc;
            DisasmEntry entry;
            decodeEntry(m_bus, pc, &entry);   // no text: the trace formats lazily
            m_state.pc = pc;  // expose pre-fetch PC to observer (cpu->pc() == breakpoint addr)
            bool cont = m_observer->onStep(this, m_bus, entry);
            if (!cont) {
                // Breakpoint fired: leave m_state.pc = pc so next step re-executes here.
                return 1;
            }
            m_state.pc = pcAfterDecode;  // restore for execution
        } else {
            m_observer->onStepLite(this, pc);
        }
    }

    const uint8_t iBefore = m_state.p & FLAG_I;
    // The write cycles, and with access sync the cycles of the data accesses
    // (a branch's extra cycles come later and have none)
    const int baseTotal = info.cycles + extraCycles;
    if (m_writeKindFor != m_ops) buildWriteKinds();
    switch (m_writeKind[op]) {
        case W_LAST:  m_lastWrites = 1u << (baseTotal - 1); break;
        case W_LAST2: m_lastWrites = 3u << (baseTotal - 2); break;
        case W_JSR:   m_lastWrites = 0x18; break;    // PCH, PCL pushed on cycles 3-4
        case W_BRK:   m_lastWrites = 0x1C; break;    // PCH, PCL, P on cycles 2-4
        default: break;
    }
    if (m_sync) {
        m_readCycle = m_isRmw[op] ? baseTotal - 3 : baseTotal - 1;
        m_writeCycle = baseTotal - 1;
        m_lastCycle = baseTotal - 1;
        m_lastChecked = false;
        if (!m_polled || m_pollCycle != baseTotal - 2) {
            m_pollCycle = baseTotal - 2;
            m_polled = false;
        }
        // CLI, SEI, PLP: the poll comes before I changes
        if (!m_cmos && (op == 0x58 || op == 0x78 || op == 0x28)) pollInterrupts();
    }
    // NMOS indexed accesses read the address before the carry into its high
    // byte first: on a page crossing, and always for stores and read-modify-
    // write instructions. A dummy read of an I/O register has its effects (a
    // CIA's ICR acknowledged: VICE testprogs CIA/dd0dtest, dd0drw)
    if (m_dummyReads && !m_cmos && (info.mode == Mode::ABSX || info.mode == Mode::ABSY || info.mode == Mode::INDBPY) &&
        (pageCrossed || m_writeKind[op] == W_LAST || m_isRmw[op])) {
        const uint8_t idx = info.mode == Mode::ABSX ? m_state.x : m_state.y;
        const uint16_t dummy = (uint16_t)(((addr - idx) & 0xFF00) | (addr & 0x00FF));
        if (!m_bus || !m_bus->isPlainMemory(dummy)) {
            const int saved = m_readCycle;
            if (m_sync) m_readCycle = info.mode == Mode::INDBPY ? 4 : 3;
            (void)read(dummy);
            m_readCycle = saved;
        }
    }
    if (info.fn) {
        extraCycles += (this->*(info.fn))(addr);
    }
    if (m_pollLatency && !m_sync && (op == 0x58 || op == 0x78 || op == 0x28) && !m_cmos)
        m_polledI = iBefore ? 1 : 0;           // CLI / SEI / PLP: the poll saw the old I

    int total = info.cycles + extraCycles;
    m_state.cycles += total;
    if (m_sync) {
        // A taken branch polls in its operand cycle unless it crosses a page
        // (a page-crossing one polls again, later)
        const bool relCross = info.mode == Mode::REL && total - baseTotal == 2;
        if (!m_polled || relCross) {
            if (info.mode != Mode::REL || total - baseTotal != 1) m_pollCycle = total - 2;
            pollInterrupts();
        }
        // The cycle after the poll: the last, but for a taken branch that
        // doesn't cross a page (which delays interrupts a cycle more) its
        // operand cycle (VICE OPCODE_DELAYS_INTERRUPT; interrupts/irqdma test5)
        const int stallCycle = (info.mode == Mode::REL && total - baseTotal == 1) ? 1 : total - 1;
        if (m_lastCycle != stallCycle) { m_lastCycle = stallCycle; m_lastChecked = false; }
        if (!m_lastChecked) stallPoll(m_lastCycle);
        m_readCycle = m_writeCycle = -1;
        m_lastCycle = -1;
    }
    return total;
}

// Write cycles by opcode (the 6502's cycle-by-cycle bus use): stores write
// last; read-modify-write instructions write twice at the end on the NMOS
// 6502 (the unmodified value, then the result) and once on the 65C02;
// PHA/PHP push last; JSR and BRK push in the middle
void MOS6502::buildWriteKinds() {
    static const char* const stores[] = {"STA", "STX", "STY", "STZ", "SAX", "AHX", "SHX", "SHY", "TAS", "PHA", "PHP",
                                         "PHX", "PHY", "RMB", "SMB", "TSB", "TRB"};
    static const char* const rmw[] = {"ASL", "LSR", "ROL", "ROR", "INC", "DEC", "SLO", "RLA", "SRE", "RRA", "DCP", "ISC"};
    for (int i = 0; i < 256; ++i) {
        const Opcode& o = m_ops[i];
        uint8_t k = W_NONE;
        const char* m = o.mnemonic ? o.mnemonic : "";
        auto is = [m](const char* n) { return std::strncmp(m, n, 3) == 0; };
        for (const char* n : stores) if (is(n)) k = W_LAST;
        if (o.mode != Mode::ACC && o.mode != Mode::IMP)
            for (const char* n : rmw) if (is(n)) k = m_cmos ? W_LAST : W_LAST2;
        if (is("JSR")) k = W_JSR;
        if (is("BRK")) k = W_BRK;
        m_writeKind[i] = k;
        bool r = false;
        if (o.mode != Mode::ACC && o.mode != Mode::IMP) {
            for (const char* n : rmw) if (is(n)) r = true;
            if (is("TSB") || is("TRB") || is("RMB") || is("SMB")) r = true;
        }
        m_isRmw[i] = r;
    }
    m_writeKindFor = m_ops;
}
