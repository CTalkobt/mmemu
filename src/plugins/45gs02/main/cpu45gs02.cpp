#include "libcore/main/intercept.h"
#include "cpu45gs02.h"
#include "timings_45gs02.h"
#include "bus_45gs02.h"
#include "libdebug/main/execution_observer.h"
#include "plugins/devices/map_mmu/main/map_mmu.h"
#include "util/logging.h"
#include "libmem/main/byte_window_bus.h"
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <spdlog/spdlog.h>
#include <spdlog/fmt/fmt.h>

static const RegDescriptor s_regDescriptors[] = {
    { "A",  RegWidth::R8,  REGFLAG_ACCUMULATOR, nullptr, nullptr    },
    { "X",  RegWidth::R8,  0,                   nullptr, nullptr    },
    { "Y",  RegWidth::R8,  0,                   nullptr, nullptr    },
    { "Z",  RegWidth::R8,  0,                   nullptr, nullptr    },
    { "B",  RegWidth::R8,  0,                   nullptr, nullptr    },
    { "SP", RegWidth::R16, REGFLAG_SP,          nullptr, nullptr    },
    { "PC", RegWidth::R16, REGFLAG_PC,          nullptr, nullptr    },
    { "P",  RegWidth::R8,  REGFLAG_STATUS,      "F",     "NV-BDIZC" },
    { "Q",  RegWidth::R32, REGFLAG_INTERNAL,    nullptr, nullptr    }
};

MOS45GS02::MOS45GS02() : m_bus(nullptr), m_loggerChecked(false), m_logger(nullptr) {
    memset(&m_state, 0, sizeof(m_state));
    memset(&m_hyperState, 0, sizeof(m_hyperState));
    MOS45GS02::reset();
}

void MOS45GS02::_ensureLogger() {
    if (!m_loggerChecked) {
        m_loggerChecked = true;
        try {
            auto loggerShared = LogRegistry::instance().getLogger("45gs02");
            m_logger = loggerShared.get();
        } catch (...) {
            // LogRegistry may not be initialized yet; skip logging
            m_logger = nullptr;
        }
    }
}

void MOS45GS02::reset() {
    m_state.a = 0; m_state.x = 0; m_state.y = 0; m_state.z = 0; m_state.b = 0;
    m_state.sp = 0x01FF; m_state.p = FLAG_I | FLAG_E; m_state.cycles = 0;
    m_state.irqLine = 0; m_state.nmiLine = 0; m_state.nmiPrev = 0; m_state.haltLine = 0;
    m_state.mapInterruptInhibit = false;
    memset(&m_hyperState, 0, sizeof(m_hyperState));
    m_nmiPending = false;
    m_internalIrq = false;
    m_noInterrupt = m_endedViaFetch = m_iJustCleared = false;
    m_flat32.prime = m_flat32.armed = false;

    if (m_hyperRom) {
        // MEGA65 reset, as in xemu: leave hypervisor mode and clear MAP, take the
        // normal reset vector, reload HYPPO into hypervisor RAM (a previous run
        // leaves its variables there), then enter the reset trap at $8100.
        // Without this, a second reset saves the hypervisor's own context
        // (PC=$8100) as the program state and HYPPO "returns" into itself.
        m_state.hypervisor = false;
        invalidateFastPages();
        if (m_mapMmu) m_mapMmu->clearMapState();
        if (m_bus) m_state.pc = read8(0xFFFC) | ((uint16_t)read8(0xFFFD) << 8);
        if (m_hyperRam) memcpy(m_hyperRam, m_hyperRom, m_hyperRomSize);
        enterHypervisor(0x8100);
    } else if (m_bus) {
        // Fallback: standard 6502 reset vector
        uint16_t lo = read8(0xFFFC); uint16_t hi = read8(0xFFFD);
        m_state.pc = lo | (hi << 8);
    }
}

void MOS45GS02::setHypervisorRom(const uint8_t* data, uint32_t size) {
    m_hyperRom = data;
    m_hyperRomSize = size;
    // Create writable copy — hypervisor RAM is read-write (HYPPO uses it for
    // stack at $BE00, base page at $BF00, and scratch variables)
    delete[] m_hyperRam;
    m_hyperRam = new uint8_t[size];
    memcpy(m_hyperRam, data, size);
}

void MOS45GS02::enterHypervisor(uint16_t trapAddr) {
    // Tell the debugger first: the PC is still where the trapping code resumes
    if (m_observer) m_observer->onInterrupt(this, ExecutionObserver::InterruptKind::Trap);
    // Save current CPU state into virtualisation control registers
    m_hyperState.regA   = m_state.a;
    m_hyperState.regX   = m_state.x;
    m_hyperState.regY   = m_state.y;
    m_hyperState.regZ   = m_state.z;
    m_hyperState.regB   = m_state.b;
    m_hyperState.spl    = m_state.sp & 0xFF;
    m_hyperState.sph    = (m_state.sp >> 8) & 0xFF;
    m_hyperState.pflags = m_state.p;
    m_hyperState.pc     = m_state.pc;

    // Save MAP state (one offset per 32KB half, as set by the MAP instruction)
    if (m_mapMmu) {
        MapState ms = m_mapMmu->getMapState();
        m_hyperState.mapOffsetLow  = ms.offsets[0] & 0xFFF00;
        m_hyperState.mapOffsetHigh = ms.offsets[4] & 0xFFF00;
        m_hyperState.mapEnables = ms.enables;
        m_hyperState.megabyteLow  = ms.megabyteLow;
        m_hyperState.megabyteHigh = ms.megabyteHigh;
    }

    // Enter hypervisor mode (gs4510.vhdl TrapToHypervisor)
    m_state.hypervisor = true;
    invalidateFastPages();
    m_state.p |= FLAG_I | FLAG_E;  // Interrupts disabled, 8-bit stack
    m_state.p &= ~FLAG_D;          // Never leave decimal mode set in the hypervisor
    m_state.pc = trapAddr;

    // Stack at $BEFF, base page at $BF00
    m_state.sp = 0xBEFF;
    m_state.b  = 0xBF;

    // Keep the lower 32KB mapping (unless it points at megabyte $FF, where the
    // hypervisor itself lives); map blocks 4-5 to hypervisor memory at $FFF8000.
    if (m_mapMmu) {
        MapState ms = m_mapMmu->getMapState();
        if (ms.megabyteLow == (0xFFu << 20)) ms.megabyteLow = 0;
        for (int i = 4; i < 8; i++) ms.offsets[i] = 0xF0000;
        ms.enables      = (ms.enables & 0x0F) | 0x30;
        ms.megabyteHigh = 0xFFu << 20;
        m_mapMmu->setMapState(ms);
    }

    if (m_onHyperEnter) m_onHyperEnter(m_hyperState);
}

void MOS45GS02::exitHypervisor() {
    m_state.a  = m_hyperState.regA;
    m_state.x  = m_hyperState.regX;
    m_state.y  = m_hyperState.regY;
    m_state.z  = m_hyperState.regZ;
    m_state.b  = m_hyperState.regB;
    m_state.sp = m_hyperState.spl | ((uint16_t)m_hyperState.sph << 8);
    m_state.p  = m_hyperState.pflags;
    m_state.pc = m_hyperState.pc;

    // Restore MAP state
    if (m_mapMmu) {
        MapState ms;
        memset(&ms, 0, sizeof(ms));
        for (int i = 0; i < 8; i++)
            ms.offsets[i] = (i < 4) ? m_hyperState.mapOffsetLow : m_hyperState.mapOffsetHigh;
        ms.enables      = m_hyperState.mapEnables;
        ms.megabyteLow  = m_hyperState.megabyteLow;
        ms.megabyteHigh = m_hyperState.megabyteHigh;
        m_mapMmu->setMapState(ms);
    }

    if (m_onHyperExit) m_onHyperExit(m_hyperState);

    // Exit hypervisor mode
    m_state.hypervisor = false;
    invalidateFastPages();
}

const RegDescriptor* MOS45GS02::regDescriptor(int idx) const { return (idx >= 0 && idx < 9) ? &s_regDescriptors[idx] : nullptr; }

uint32_t MOS45GS02::regRead(int idx) const {
    switch (idx) {
        case 0: return m_state.a; case 1: return m_state.x; case 2: return m_state.y; case 3: return m_state.z;
        case 4: return m_state.b; case 5: return m_state.sp; case 6: return m_state.pc; case 7: return m_state.p;
        case 8: return (uint32_t)m_state.a | ((uint32_t)m_state.x << 8) | ((uint32_t)m_state.y << 16) | ((uint32_t)m_state.z << 24);
        default: return 0;
    }
}

void MOS45GS02::regWrite(int idx, uint32_t val) {
    switch (idx) {
        case 0: m_state.a = (uint8_t)val; break; case 1: m_state.x = (uint8_t)val; break;
        case 2: m_state.y = (uint8_t)val; break; case 3: m_state.z = (uint8_t)val; break;
        case 4: m_state.b = (uint8_t)val; break; case 5: m_state.sp = (uint16_t)val; break;
        case 6: m_state.pc = (uint16_t)val; break; case 7: m_state.p = (uint8_t)val; break;
        case 8: 
            m_state.a = (uint8_t)(val & 0xFF);
            m_state.x = (uint8_t)((val >> 8) & 0xFF);
            m_state.y = (uint8_t)((val >> 16) & 0xFF);
            m_state.z = (uint8_t)((val >> 24) & 0xFF);
            break;
    }
}

uint32_t MOS45GS02::translate(uint16_t addr) {
    // If MapMmu is in use, it handles all translation via setMapState()
    // The CPU's internal translate() is bypassed for MapMmu integration
    if (m_mapMmu) return addr;
    return addr;  // No internal translation without MapMmu
}

uint32_t MOS45GS02::read32(uint16_t addr) {
    return (uint32_t)read8(addr) | ((uint32_t)read8(addr + 1) << 8) |
           ((uint32_t)read8(addr + 2) << 16) | ((uint32_t)read8(addr + 3) << 24);
}

void MOS45GS02::write32(uint16_t addr, uint32_t val) {
    write8(addr, (uint8_t)(val & 0xFF));
    write8(addr + 1, (uint8_t)((val >> 8) & 0xFF));
    write8(addr + 2, (uint8_t)((val >> 16) & 0xFF));
    write8(addr + 3, (uint8_t)((val >> 24) & 0xFF));
}

uint32_t MOS45GS02::read32_phys(uint32_t physAddr) {
    return (uint32_t)read8_phys(physAddr) | ((uint32_t)read8_phys(physAddr + 1) << 8) |
           ((uint32_t)read8_phys(physAddr + 2) << 16) | ((uint32_t)read8_phys(physAddr + 3) << 24);
}

void MOS45GS02::write32_phys(uint32_t physAddr, uint32_t val) {
    write8_phys(physAddr, (uint8_t)(val & 0xFF));
    write8_phys(physAddr + 1, (uint8_t)((val >> 8) & 0xFF));
    write8_phys(physAddr + 2, (uint8_t)((val >> 16) & 0xFF));
    write8_phys(physAddr + 3, (uint8_t)((val >> 24) & 0xFF));
}

uint8_t MOS45GS02::read8(uint16_t addr) {
    // Hypervisor mode: $8000-$BFFF reads from hypervisor RAM
    if (m_state.hypervisor && m_hyperRam && addr >= 0x8000 && addr <= 0xBFFF) {
        uint16_t off = addr - 0x8000;
        ++m_otherReads;
        return (off < m_hyperRomSize) ? m_hyperRam[off] : 0xFF;
    }
    if (m_fastPages && addr > 1) {
        if (const uint8_t* p = m_fastPages[addr >> 8]) {
            ExecutionObserver* busObs = readingObserver(m_bus->getReadObserver());
            ExecutionObserver* physObs = m_fastPhysBus ? readingObserver(m_fastPhysBus->getReadObserver()) : nullptr;
            if (!((busObs || physObs) && !m_fastPhys)) {
                if (m_fastChip && m_fastChip[addr >> 8]) ++m_chipAccesses; else ++m_otherReads;
                const uint8_t v = p[addr & 0xFF];
                // The observers hear what MapMmu::read8 would tell them: the
                // physical bus's (RAM only), then the CPU bus's
                if (physObs) {
                    const uint32_t base = m_fastPhys[addr >> 8];
                    if (base != ~0u) physObs->onMemoryRead(m_fastPhysBus, base | (addr & 0xFF), v);
                }
                if (busObs) busObs->onMemoryRead(m_bus, addr, v);
                return v;
            }
        }
    }
    if (!m_bus) return 0xFF;
    const uint32_t pa = translate(addr);
    if (pa < 0x80000) ++m_chipAccesses; else ++m_otherReads;
    return m_bus->read8(pa);
}
void MOS45GS02::write8(uint16_t addr, uint8_t val) {
    // Hypervisor mode: $8000-$BFFF writes go to hypervisor RAM
    // (matching real hardware — both reads and writes access hypervisor_ram)
    if (m_state.hypervisor && m_hyperRam && addr >= 0x8000 && addr <= 0xBFFF) {
        uint16_t off = addr - 0x8000;
        if (off < m_hyperRomSize) m_hyperRam[off] = val;
        return;
    }
    if (!m_bus) return;
    const uint32_t pa = translate(addr);
    if (pa < 0x80000) ++m_chipAccesses;
    m_bus->write8(pa, val);
}
uint8_t MOS45GS02::read8_phys(uint32_t physAddr) {
    // 32-bit physical access bypasses MapMmu overlay (hypervisor RAM, I/O hooks).
    // Route directly to the physical bus when MapMmu is in use.
    IBus* phys = m_mapMmu ? m_mapMmu->getPhysBus() : nullptr;
    if ((physAddr & 0x0FFFFFFF) < 0x80000) ++m_chipAccesses; else ++m_otherReads;
    return (phys ? phys : m_bus) ? (phys ? phys : m_bus)->read8(physAddr & 0x0FFFFFFF) : 0xFF;
}
void MOS45GS02::write8_phys(uint32_t physAddr, uint8_t val) {
    IBus* phys = m_mapMmu ? m_mapMmu->getPhysBus() : nullptr;
    if ((physAddr & 0x0FFFFFFF) < 0x80000) ++m_chipAccesses;
    if (phys) phys->write8(physAddr & 0x0FFFFFFF, val);
    else if (m_bus) m_bus->write8(physAddr & 0x0FFFFFFF, val);
}
void MOS45GS02::updateNZ(uint8_t val) { m_state.p &= ~(FLAG_N | FLAG_Z); if (!val) m_state.p |= FLAG_Z; if (val & 0x80) m_state.p |= FLAG_N; }
void MOS45GS02::updateNZ16(uint16_t val) { m_state.p &= ~(FLAG_N | FLAG_Z); if (!val) m_state.p |= FLAG_Z; if (val & 0x8000) m_state.p |= FLAG_N; }
// Immediate opcodes that some assemblers pair with NEG NEG; the hardware has no quad immediates.
static bool isQuadImmediateOpcode(uint8_t op) {
    return op == 0x09 || op == 0x29 || op == 0x49 || op == 0x69 || op == 0xA9 || op == 0xC9 || op == 0xE9;
}

void MOS45GS02::updateNZ32(uint32_t val) { m_state.p &= ~(FLAG_N | FLAG_Z); if (!val) m_state.p |= FLAG_Z; if (val & 0x80000000) m_state.p |= FLAG_N; }

void MOS45GS02::doAdc8(uint8_t v) {
    uint8_t a = m_state.a;
    if (m_state.p & FLAG_D) {
        // BCD mode, ported from gs4510.vhdl alu_op_add (6502 semantics):
        // Z from the binary sum, N/V from the intermediate before the high-nibble fixup.
        int c = m_state.p & FLAG_C;
        unsigned lo = (a & 0x0F) + (v & 0x0F) + c;
        if (lo > 9) lo += 6;
        unsigned t = (lo & 0x0F) + (a & 0xF0) + (v & 0xF0) + (lo < 0x10 ? 0 : 0x10);
        m_state.p &= ~(FLAG_N | FLAG_V | FLAG_Z | FLAG_C);
        if (((a + v + c) & 0xFF) == 0) m_state.p |= FLAG_Z;
        if (t & 0x80) m_state.p |= FLAG_N;
        if (((a ^ t) & 0x80) && !((a ^ v) & 0x80)) m_state.p |= FLAG_V;
        if (((t >> 4) & 0x1F) > 9) {
            t = (t + 0x60) & 0xFF;
            m_state.p |= FLAG_C;
        }
        m_state.a = (uint8_t)t;
    } else {
        uint16_t s = (uint16_t)a + v + (m_state.p & FLAG_C);
        m_state.p &= ~(FLAG_V | FLAG_C);
        if (~(a ^ v) & (a ^ s) & 0x80) m_state.p |= FLAG_V;
        if (s > 0xFF) m_state.p |= FLAG_C;
        m_state.a = (uint8_t)s;
        updateNZ(m_state.a);
    }
}

void MOS45GS02::doSbc8(uint8_t v) {
    uint8_t a = m_state.a;
    if (m_state.p & FLAG_D) {
        // BCD mode, ported from gs4510.vhdl alu_op_sub: all flags come from the
        // binary subtraction; only the result is BCD-corrected.
        int borrow = (m_state.p & FLAG_C) ? 0 : 1;
        uint16_t bin = (uint16_t)a - v - borrow;
        m_state.p &= ~(FLAG_N | FLAG_V | FLAG_Z | FLAG_C);
        if (bin <= 0xFF) m_state.p |= FLAG_C;
        if ((a ^ v) & (a ^ bin) & 0x80) m_state.p |= FLAG_V;
        if (bin & 0x80) m_state.p |= FLAG_N;
        if ((bin & 0xFF) == 0) m_state.p |= FLAG_Z;
        unsigned d = ((a & 0x0F) - (v & 0x0F) - borrow) & 0x1FF;
        if (d & 0x10) {
            d = (((d & 0x0F) - 6) & 0x0F) | ((((a >> 4) - (v >> 4) - 1) & 0x1F) << 4);
        } else {
            d = (d & 0x0F) | ((((a >> 4) - (v >> 4)) & 0x1F) << 4);
        }
        if (d & 0x100) d = (d - 0x60) & 0x1FF;
        m_state.a = (uint8_t)d;
    } else {
        uint16_t d = (uint16_t)a - v - ((m_state.p & FLAG_C) ? 0 : 1);
        m_state.p &= ~(FLAG_V | FLAG_C);
        if ((a ^ v) & (a ^ d) & 0x80) m_state.p |= FLAG_V;
        if (d <= 0xFF) m_state.p |= FLAG_C;
        m_state.a = (uint8_t)d;
        updateNZ(m_state.a);
    }
}

void MOS45GS02::push8(uint8_t v) {
    write8(m_state.sp, v);
    if (m_state.p & FLAG_E) {
        // 8-bit stack mode: wrap within current stack page (SPH, set via TYS)
        m_state.sp = (m_state.sp & 0xFF00) | ((m_state.sp - 1) & 0xFF);
    } else {
        // 16-bit stack mode: full 16-bit decrement (page crossing is natural)
        m_state.sp--;
    }
}
uint8_t MOS45GS02::pull8() {
    if (m_state.p & FLAG_E) {
        // 8-bit stack mode: wrap within current stack page (SPH, set via TYS)
        m_state.sp = (m_state.sp & 0xFF00) | ((m_state.sp + 1) & 0xFF);
    } else {
        // 16-bit stack mode: full 16-bit increment (page crossing is natural)
        m_state.sp++;
    }
    return read8(m_state.sp);
}
void MOS45GS02::push16(uint16_t v) { push8(v >> 8); push8(v & 0xFF); }
uint16_t MOS45GS02::pull16() { uint8_t l = pull8(); uint8_t h = pull8(); return l | (h << 8); }

int MOS45GS02::step() {
    if (m_bus && m_bus->isHaltRequested()) {
        m_state.haltLine = 1;
        _ensureLogger();
        if (m_logger) {
            m_logger->debug("[45GS02] CPU halt: Bus halt requested at PC=${:04X} cycle={}",
                m_state.pc, m_state.cycles);
        }
        return 1;
    }
    m_state.haltLine = 0;
    m_lastStepKind = StepKind::Instruction;
    m_chipAccesses = m_otherReads = 0;
    m_busFree = 0;

    // Interrupts, as gs4510.vhdl's check_for_interrupts: between MAP and EOM
    // nothing is latched (and the NMI edge detector waits); in $D67D bit 6's
    // defer window neither is latched. An NMI edge stays pending until taken;
    // nothing is taken in the hypervisor (InstructionFetch), so an NMI that
    // arrives there waits for the exit ($D67D bit 7 shows it).
    // (asked only when something could be latched: it is used for nothing else)
    const bool wanted = m_internalIrq || m_state.irqLine || (m_state.nmiLine && !m_state.nmiPrev);
    const bool deferred = wanted && m_interruptsDeferred && m_interruptsDeferred();
    bool irqPending = false;
    if (!m_state.mapInterruptInhibit) {
        if (m_state.nmiLine && !m_state.nmiPrev && !deferred) m_nmiPending = true;
        m_state.nmiPrev = m_state.nmiLine;
        irqPending = m_state.irqLine && !(m_state.p & FLAG_I) && !deferred;
    }
    // irq_internal: kept only while it could be taken
    if (m_internalIrq) {
        if (m_state.mapInterruptInhibit || (m_state.p & FLAG_I) || deferred) m_internalIrq = false;
        else irqPending = true;
    }
    // Taken only where gs4510.vhdl checks: at a decode not just after a
    // single-cycle instruction (no_interrupt), or in InstructionFetch
    const bool window = !m_noInterrupt || m_endedViaFetch;
    if (m_nmiPending && !m_state.hypervisor && window) {
        const int c = interruptCycles();   // (reads the opcode it pre-empts)
        if (m_observer) m_observer->onInterrupt(this, ExecutionObserver::InterruptKind::Nmi);
        m_nmiPending = false;
        m_flat32.prime = m_flat32.armed = false;
        push8((uint8_t)(m_state.pc >> 8));
        push8((uint8_t)(m_state.pc & 0xFF));
        push8((m_state.p & ~FLAG_B) | FLAG_E);
        m_state.p |= FLAG_I;
        uint8_t lo = read8(0xFFFA);
        uint8_t hi = read8(0xFFFB);
        m_state.pc = (uint16_t)lo | ((uint16_t)hi << 8);
        m_endedViaFetch = false;
        m_state.cycles += c;
        m_lastStepKind = StepKind::Interrupt;
        return c;
    }

    // IRQ (level-sensitive: while the line is held and I is clear)
    if (irqPending && !m_state.hypervisor && window) {
        const int c = interruptCycles();
        if (m_observer) m_observer->onInterrupt(this, ExecutionObserver::InterruptKind::Irq);
        m_internalIrq = false;
        m_flat32.prime = m_flat32.armed = false;
        push8((uint8_t)(m_state.pc >> 8));
        push8((uint8_t)(m_state.pc & 0xFF));
        push8((m_state.p & ~FLAG_B) | FLAG_E);
        m_state.p |= FLAG_I;
        uint8_t lo = read8(0xFFFE);
        uint8_t hi = read8(0xFFFF);
        uint16_t irqHandler = (uint16_t)lo | ((uint16_t)hi << 8);
        _ensureLogger();
        if (m_logger) m_logger->trace("IRQ taken at PC=${:04X} -> handler=${:04X}", m_state.pc, irqHandler);
        m_state.pc = irqHandler;
        m_endedViaFetch = false;
        m_state.cycles += c;
        m_lastStepKind = StepKind::Interrupt;
        return c;
    }

    // Configured intercepts (e.g. a KERNAL routine served from the host)
    if (m_pcHook && m_pcHook->armed(m_state.pc) && m_pcHook->fire(this, m_state.pc)) {
        m_state.cycles += 6;
        return 6;
    }

    uint16_t startPc = m_state.pc;
    m_pAtStart = m_state.p;
    const uint64_t cyclesAtStart = m_state.cycles;
    bool isQuad = false;
    bool is32BitInd = false;
    int negNegPrefixes = 0, nopPrefixes = 0;
    bool pageCrossed = false;   // an indexed address crossed a page (not charged: gs4510.vhdl)

    // Reset PC to startPc if observer fails
    if (m_observer) {
        if (m_observer->needsDisasm()) {
            // No text: the trace formats lazily. One entry, kept: its strings
            // aren't built and freed on every instruction.
            decodeEntry(m_bus, startPc, &m_stepEntry);
            if (!m_observer->onStep(this, m_bus, m_stepEntry)) {
                return 1;
            }
        } else {
            m_observer->onStepLite(this, startPc);
        }
    }

    // The 6502 personality: no prefixes, and its own decode of 106 opcodes
    if (!m_state.hypervisor && m_is6502 && m_is6502(m_state.pc)) {
        const int c = step6502(read8(m_state.pc));
        m_accessCycle = 0;
        if (c) {
            m_noInterrupt = m_endedViaFetch = false;   // its decode checks regardless
            m_flat32.prime = m_flat32.armed = false;
            m_state.cycles = cyclesAtStart + c;
            return c;
        }
    }

    uint8_t op;
    const int MAX_PREFIXES = 16;
    int prefixCount = 0;
    while (prefixCount < MAX_PREFIXES) {
        op = read8(m_state.pc++);
        m_state.cycles++;
        if (op == 0x42) {
            if (read8(m_state.pc) == 0x42) {
                // NEG/NEG detected. Behavior depends on experimental prefix mode:
                // Default (m_experimentalPrefixMode=false): Always consume as QUAD prefix (buggy behavior)
                // Experimental (m_experimentalPrefixMode=true): Only consume if next instruction supports QUAD

                bool shouldConsume = false;

                if (m_experimentalPrefixMode) {
                    // Experimental mode: Peek ahead to check if instruction supports QUAD
                    uint8_t afterNegNeg = read8(m_state.pc + 1);

                    // Instructions that support QUAD (32-bit) mode: LDA, STA, ADC, SBC, CMP, etc.
                    switch (afterNegNeg) {
                        // Load/Store instructions that support QUAD
                        case 0x85: case 0xA9: case 0xA5: case 0xB5: case 0xAD: case 0xBD: case 0xB9:
                        case 0xA1: case 0xB1: case 0xB2: case 0xA2: case 0xB6: case 0xAE: case 0xBE:
                        // ADC/SBC/CMP instructions that support QUAD
                        case 0x69: case 0x65: case 0x75: case 0x6D: case 0x7D: case 0x79: case 0x61: case 0x71:
                        case 0xE9: case 0xE5: case 0xF5: case 0xED: case 0xFD: case 0xF9: case 0xE1: case 0xF1:
                        case 0xC9: case 0xC5: case 0xD5: case 0xCD: case 0xDD: case 0xD9: case 0xC1: case 0xD1:
                            shouldConsume = true;
                            break;
                    }
                } else {
                    // Default (buggy) mode: Always consume NEG/NEG as QUAD prefix
                    shouldConsume = true;
                }

                // gs4510.vhdl has no 32-bit immediate forms: before an immediate
                // opcode the two NEGs execute as ordinary instructions.
                if (isQuadImmediateOpcode(read8(m_state.pc + 1))) shouldConsume = false;

                if (shouldConsume) {
                    // Consume the NEG/NEG prefix and set QUAD mode. The hardware
                    // executes both NEG A ops: A is restored, but N/Z are set from A.
                    m_state.pc++;
                    m_state.cycles++;
                    updateNZ(m_state.a);
                    isQuad = true;
                    negNegPrefixes++;
                    prefixCount++;
                    continue;
                } else {
                    // NEG/NEG not consumed as prefix. Execute first NEG as regular instruction.
                    break;
                }
            }
            break;
        } else if (op == 0xEA) {
            uint8_t next = read8(m_state.pc);
            if (next == 0x12 || next == 0x32 || next == 0x52 || next == 0x72 ||
                next == 0x92 || next == 0xB2 || next == 0xD2 || next == 0xF2) {
                is32BitInd = true;
                nopPrefixes++;
                prefixCount++;
                continue;
            }
            break;
        }
        break;
    }

    const uint16_t opPc = (uint16_t)(m_state.pc - 1);   // the opcode byte, after any prefix
    m_accessCycle = instructionCycles(op, opPc, isQuad, is32BitInd, negNegPrefixes, nopPrefixes, false) - 1;
    struct AccessReset { int& c; ~AccessReset() { c = 0; } } accessReset{m_accessCycle};

    // Each mode leaves its address in m_regAddr (the VHDL's reg_addr, which a
    // 6502-personality ARR writes to); finishRegAddr() corrects it after the
    // instruction for the modes that leave something else there
    const uint16_t regAddrBefore = m_regAddr;
    const uint8_t zBefore = m_state.z;
    // Cycle2's operand byte in the low half of what reg_addr was (8-bit
    // branches, BBR/BBS, PHW #)
    auto operandLow = [&](uint8_t v) { m_regAddr = (uint16_t)((regAddrBefore & 0xFF00) | v); return v; };
    auto getAbs = [&]() { uint16_t l=read8(m_state.pc++); uint16_t h=read8(m_state.pc++); m_state.cycles+=2; m_regAddr = (uint16_t)((h<<8)|l); return m_regAddr; };
    auto getZp  = [&]() { uint8_t z=read8(m_state.pc++); m_state.cycles++; m_regAddr = (uint16_t)((m_state.b << 8) | z); return m_regAddr; };
    auto indexed = [&](uint16_t base, uint8_t i) {
        uint16_t ea = (uint16_t)(base + i);
        if ((ea ^ base) & 0xFF00) pageCrossed = true;
        m_regAddr = ea;
        return (uint32_t)base + i;
    };
    auto getAbsX = [&]() { return indexed(getAbs(), m_state.x); };
    auto getAbsY = [&]() { return indexed(getAbs(), m_state.y); };
    auto getZpX  = [&]() { uint8_t z=read8(m_state.pc++); m_state.cycles++; m_regAddr = (uint16_t)((m_state.b << 8) | (uint8_t)(z + m_state.x)); return m_regAddr; };
    auto getZpY  = [&]() { uint8_t z=read8(m_state.pc++); m_state.cycles++; m_regAddr = (uint16_t)((m_state.b << 8) | (uint8_t)(z + m_state.y)); return m_regAddr; };

    auto getIndX = [&]() {
        uint8_t z = read8(m_state.pc++);
        uint16_t ptrAddr = (uint16_t)((m_state.b << 8) | (uint8_t)(z + m_state.x));
        uint16_t ptr = (uint16_t)read8(ptrAddr) | ((uint16_t)read8(ptrAddr + 1) << 8);
        m_state.cycles += 4;
        m_regAddr = ptr;
        return ptr;
    };

    auto getIndY = [&]() {
        uint8_t z = read8(m_state.pc++);
        uint16_t ptrAddr = (uint16_t)((m_state.b << 8) | z);
        uint16_t ptr = (uint16_t)read8(ptrAddr) | ((uint16_t)read8(ptrAddr + 1) << 8);
        m_state.cycles += 3;
        return indexed(ptr, m_state.y);
    };

    auto getStackRelIndY = [&]() {
        uint8_t offset = read8(m_state.pc++);
        uint16_t ptrAddr = m_state.sp + offset;
        uint16_t ptr = (uint16_t)read8(ptrAddr) | ((uint16_t)read8(ptrAddr + 1) << 8);
        m_state.cycles += 4;
        m_regAddr = (uint16_t)(ptr + m_state.y);
        return ptr + m_state.y;
    };

    auto getIndPhys = [&]() {
        uint16_t zpAddr = getZp();
        uint32_t ptr;
        if (is32BitInd) {
            // The pointer is in the base page as the CPU sees it (MAP, and the
            // hypervisor's base page $BF in hypervisor RAM); only the target
            // address is a flat 28-bit one.
            ptr = (uint32_t)read8(zpAddr) |
                  ((uint32_t)read8(zpAddr + 1) << 8) |
                  ((uint32_t)read8(zpAddr + 2) << 16) |
                  ((uint32_t)read8(zpAddr + 3) << 24);
            ptr &= 0x0FFFFFFF; // 28-bit
            m_state.cycles += 4;
        } else {
            ptr = (uint32_t)read8(zpAddr) | ((uint32_t)read8(zpAddr + 1) << 8);
            m_state.cycles += 2;
        }
        m_indPtr = (uint16_t)ptr;
        return ptr;
    };

    auto doAdc32 = [&](uint32_t v) {
        uint32_t q = regRead(8);
        uint64_t res = (uint64_t)q + v + (m_state.p & FLAG_C);
        m_state.p &= ~(FLAG_V | FLAG_C);
        if (~(q ^ v) & (q ^ (uint32_t)res) & 0x80000000) m_state.p |= FLAG_V;
        if (res > 0xFFFFFFFF) m_state.p |= FLAG_C;
        regWrite(8, (uint32_t)res);
        updateNZ32((uint32_t)res);
        m_state.cycles += 4;
    };

    auto doSbc32 = [&](uint32_t v) {
        uint32_t q = regRead(8);
        uint64_t d = (uint64_t)q - v - ((m_state.p & FLAG_C) ? 0 : 1);
        m_state.p &= ~(FLAG_V | FLAG_C);
        if ((q ^ v) & (q ^ (uint32_t)d) & 0x80000000) m_state.p |= FLAG_V;
        if (d <= 0xFFFFFFFF) m_state.p |= FLAG_C;
        regWrite(8, (uint32_t)d);
        updateNZ32((uint32_t)d);
        m_state.cycles += 4;
    };

    auto doCmp32 = [&](uint32_t v) {
        uint32_t q = regRead(8);
        uint64_t d = (uint64_t)q - v;
        m_state.p &= ~FLAG_C;
        if (q >= v) m_state.p |= FLAG_C;
        updateNZ32((uint32_t)d);
        m_state.cycles += 4;
    };

    auto doAnd32 = [&](uint32_t v) { uint32_t q = regRead(8) & v; regWrite(8, q); updateNZ32(q); m_state.cycles += 4; };
    auto doOra32 = [&](uint32_t v) { uint32_t q = regRead(8) | v; regWrite(8, q); updateNZ32(q); m_state.cycles += 4; };
    auto doEor32 = [&](uint32_t v) { uint32_t q = regRead(8) ^ v; regWrite(8, q); updateNZ32(q); m_state.cycles += 4; };

    // Flat 32-bit JMP/JSR/RTS (gs4510.vhdl): each instruction clears
    // flat32_address(_prime); CLD sets prime and passes the old prime on, so
    // CLD CLD arms the next JMP/JSR/RTS. $7C is not among them; RTS #imm ($62)
    // keeps the flag but is fast-tracked to the normal RTS.
    {
        const bool prime = m_flat32.prime, armed = m_flat32.armed;
        m_flat32.prime = m_flat32.armed = false;
        if (op == 0xD8) {
            m_flat32.prime = true;
            m_flat32.armed = prime;
        } else if (armed) {
            int extra = -1;
            if (op == 0x60)
                extra = flat32Return();
            else if (m_flat32.enabled &&
                     (op == 0x4C || op == 0x6C || op == 0x20 || op == 0x22 || op == 0x23))
                extra = flat32Jump(op);
            if (extra >= 0) {
                noteInterruptWindow(op, false);
                if (!m_state.haltLine)
                    m_state.cycles = cyclesAtStart + extra +
                        instructionCycles(op, opPc, isQuad, is32BitInd, negNegPrefixes, nopPrefixes, false);
                return (int)(m_state.cycles - cyclesAtStart);
            }
        }
    }

    switch (op) {
        case 0x00: { // BRK — software interrupt
            m_state.pc++; // BRK skips signature byte
            push8((uint8_t)(m_state.pc >> 8));
            push8((uint8_t)(m_state.pc & 0xFF));
            push8(m_state.p | FLAG_B);
            m_state.p |= FLAG_I;
            m_state.p &= ~FLAG_D;
            uint8_t lo = read8(0xFFFE);
            uint8_t hi = read8(0xFFFF);
            m_state.pc = (uint16_t)lo | ((uint16_t)hi << 8);
            m_state.cycles += 7;
            m_lastStepKind = StepKind::Brk;
            break;
        }
        case 0x02: m_state.p &= ~FLAG_E; break; // CLE
        case 0x03: m_state.p |=  FLAG_E; break; // SEE
        case 0x0B: m_state.y = (uint8_t)((m_state.sp >> 8) & 0xFF); updateNZ(m_state.y); break; // TSY
        case 0x2B: m_state.sp = (m_state.sp & 0x00FF) | ((uint16_t)m_state.y << 8); break; // TYS
        case 0xEA: {  // EOM (End of Map) / NOP
            // Clear interrupt inhibit flag set by MAP instruction
            m_state.mapInterruptInhibit = false;
            break;
        }
        
        // --- 1. Load / Store ---
        case 0xA9: { // LDA #imm (no quad form: NEG NEG + immediate runs as 8-bit, per gs4510.vhdl)
            m_state.a = read8(m_state.pc++); updateNZ(m_state.a); m_state.cycles++;
            break;
        }
        case 0xAD: { // LDA abs / LDQ abs
            uint16_t addr = getAbs();
            if (isQuad) {
                m_state.a = read8(addr); m_state.x = read8(addr + 1); m_state.y = read8(addr + 2); m_state.z = read8(addr + 3);
                updateNZ32(regRead(8)); m_state.cycles += 4; 
            } else {
                m_state.a = read8(addr); updateNZ(m_state.a); m_state.cycles++;
            }
            break;
        }
        case 0xBD: m_state.a = read8(getAbsX()); updateNZ(m_state.a); m_state.cycles++; break;
        case 0xB9: m_state.a = read8(getAbsY()); updateNZ(m_state.a); m_state.cycles++; break;
        case 0xA5: { // LDA zp / LDQ zp
            uint16_t addr = getZp();
            if (isQuad) {
                m_state.a = read8(addr); m_state.x = read8(addr + 1); m_state.y = read8(addr + 2); m_state.z = read8(addr + 3);
                updateNZ32(regRead(8)); m_state.cycles += 4;
            } else {
                m_state.a = read8(addr); updateNZ(m_state.a); m_state.cycles++;
            }
            break;
        }
        case 0xB5: { // LDA zp,X / LDQ zp,X
            uint16_t addr = getZpX();
            if (isQuad) {
                m_state.a = read8(addr); m_state.x = read8(addr + 1); m_state.y = read8(addr + 2); m_state.z = read8(addr + 3);
                updateNZ32(regRead(8)); m_state.cycles += 4;
            } else {
                m_state.a = read8(addr); updateNZ(m_state.a); m_state.cycles++;
            }
            break;
        }
        case 0xE2: m_state.a = read8(getStackRelIndY()); updateNZ(m_state.a); break; // LDA (d,S),Y

        case 0xA1: m_state.a = read8(getIndX()); updateNZ(m_state.a); break; // LDA (zp,X)
        case 0xB1: m_state.a = read8(getIndY()); updateNZ(m_state.a); break; // LDA (zp),Y
        case 0xB2: { // LDA (zp),z / LDQ (zp),z
            // Per gs4510.vhdl (InnZReadVectorHigh/Byte2), LDQ is the only quad op
            // that adds Z to the pointer; all other XXXQ ($nn)/[$nn] ops ignore Z.
            uint32_t base = getIndPhys();
            uint32_t addr = base + m_state.z;
            if (isQuad) {
                uint32_t v = is32BitInd ? read32_phys(addr) : read32((uint16_t)addr);
                regWrite(8, v);
                updateNZ32(v); m_state.cycles += 4;
            } else {
                m_state.a = is32BitInd ? read8_phys(addr) : read8((uint16_t)addr);
                updateNZ(m_state.a); m_state.cycles++;
            }
            break;
        }

        // LDX
        case 0xA2: m_state.x = read8(m_state.pc++); updateNZ(m_state.x); m_state.cycles++; break;
        case 0xAE: m_state.x = read8(getAbs()); updateNZ(m_state.x); m_state.cycles++; break;
        case 0xBE: m_state.x = read8(getAbsY()); updateNZ(m_state.x); m_state.cycles++; break;
        case 0xA6: m_state.x = read8(getZp()); updateNZ(m_state.x); m_state.cycles++; break;
        case 0xB6: m_state.x = read8(getZpY()); updateNZ(m_state.x); m_state.cycles++; break;

        // LDY
        case 0xA0: m_state.y = read8(m_state.pc++); updateNZ(m_state.y); m_state.cycles++; break;
        case 0xAC: m_state.y = read8(getAbs()); updateNZ(m_state.y); m_state.cycles++; break;
        case 0xBC: m_state.y = read8(getAbsX()); updateNZ(m_state.y); m_state.cycles++; break;
        case 0xA4: m_state.y = read8(getZp()); updateNZ(m_state.y); m_state.cycles++; break;
        case 0xB4: m_state.y = read8(getZpX()); updateNZ(m_state.y); m_state.cycles++; break;

        // LDZ
        case 0xA3: m_state.z = read8(m_state.pc++); updateNZ(m_state.z); m_state.cycles++; break;
        case 0xAB: m_state.z = read8(getAbs()); updateNZ(m_state.z); m_state.cycles++; break;
        case 0xBB: m_state.z = read8(getAbsX()); updateNZ(m_state.z); m_state.cycles++; break;

        case 0x8D: { // STA abs / STQ abs
            uint16_t addr = getAbs();
            if (isQuad) { write32(addr, regRead(8)); m_state.cycles += 4; }
            else { write8(addr, m_state.a); m_state.cycles++; }
            break;
        }
        case 0x9D: write8(getAbsX(), m_state.a); m_state.cycles++; break;
        case 0x99: write8(getAbsY(), m_state.a); m_state.cycles++; break;
        case 0x85: { // STA zp / STQ zp
            uint16_t addr = getZp();
            if (isQuad) { write32(addr, regRead(8)); m_state.cycles += 4; }
            else { write8(addr, m_state.a); m_state.cycles++; }
            break;
        }
        case 0x95: { // STA zp,X / STQ zp,X
            uint16_t addr = getZpX();
            if (isQuad) { write32(addr, regRead(8)); m_state.cycles += 4; }
            else { write8(addr, m_state.a); m_state.cycles++; }
            break;
        }
        case 0x82: write8(getStackRelIndY(), m_state.a); break; // STA (d,S),Y

        case 0x81: write8(getIndX(), m_state.a); break; // STA (zp,X)
        case 0x91: write8(getIndY(), m_state.a); break; // STA (zp),Y
        case 0x92: { // STA (zp),z / STQ (zp),z
            uint32_t base = getIndPhys();
            uint32_t addr = base + (isQuad ? 0 : m_state.z);
            if (isQuad) {
                uint32_t q = regRead(8);
                if (is32BitInd) write32_phys(addr, q);
                else write32((uint16_t)addr, q);
                m_state.cycles += 4;
            } else {
                if (is32BitInd) write8_phys(addr, m_state.a);
                else write8((uint16_t)addr, m_state.a);
                m_state.cycles++;
            }
            break;
        }

        // STX, STY, STZ
        case 0x8E: write8(getAbs(), m_state.x); m_state.cycles++; break;
        case 0x86: write8(getZp(), m_state.x); m_state.cycles++; break;
        case 0x96: write8(getZpY(), m_state.x); m_state.cycles++; break;
        case 0x9B: write8(getAbsY(), m_state.x); m_state.cycles++; break; // STX abs,Y
        case 0x8B: write8(getAbsX(), m_state.y); m_state.cycles++; break; // STY abs,X
        case 0x8C: write8(getAbs(), m_state.y); m_state.cycles++; break;
        case 0x84: write8(getZp(), m_state.y); m_state.cycles++; break;
        case 0x94: write8(getZpX(), m_state.y); m_state.cycles++; break;
        case 0x9C: write8(getAbs(), m_state.z); m_state.cycles++; break;
        case 0x64: write8(getZp(), m_state.z); m_state.cycles++; break;
        case 0x74: write8(getZpX(), m_state.z); m_state.cycles++; break;
        case 0x9E: write8(getAbsX(), m_state.z); m_state.cycles++; break;

        // --- 2. Arithmetic / Logic ---
        case 0x69: { // ADC #imm (no quad form: NEG NEG + immediate runs as 8-bit, per gs4510.vhdl)
            uint8_t v=read8(m_state.pc++); doAdc8(v); m_state.cycles++;
            break;
        }
        case 0x6D: { // ADC abs / ADCQ abs
            uint16_t addr = getAbs();
            if (isQuad) doAdc32(read32(addr));
            else { uint8_t v=read8(addr); doAdc8(v); m_state.cycles++; }
            break;
        }
        case 0x7D: { // ADC abs,X / ADCQ abs,X
            uint16_t addr = getAbsX();
            if (isQuad) doAdc32(read32(addr));
            else { uint8_t v=read8(addr); doAdc8(v); m_state.cycles++; }
            break;
        }
        case 0x79: { // ADC abs,Y / ADCQ abs,Y
            uint16_t addr = getAbsY();
            if (isQuad) doAdc32(read32(addr));
            else { uint8_t v=read8(addr); doAdc8(v); m_state.cycles++; }
            break;
        }
        case 0x65: { // ADC zp / ADCQ zp
            uint16_t addr = getZp();
            if (isQuad) doAdc32(read32(addr));
            else { uint8_t v=read8(addr); doAdc8(v); m_state.cycles++; }
            break;
        }
        case 0x75: { // ADC zp,X / ADCQ zp,X
            uint16_t addr = getZpX();
            if (isQuad) doAdc32(read32(addr));
            else { uint8_t v=read8(addr); doAdc8(v); m_state.cycles++; }
            break;
        }
        case 0x61: m_state.a = (uint8_t)(regRead(0)); { uint8_t v=read8(getIndX()); doAdc8(v); break; }
        case 0x71: m_state.a = (uint8_t)(regRead(0)); { uint8_t v=read8(getIndY()); doAdc8(v); break; }
        case 0x72: { // ADC (zp),z / ADCQ (zp),z
            uint32_t base = getIndPhys(); uint32_t addr = base + (isQuad ? 0 : m_state.z);
            if (isQuad) doAdc32(is32BitInd ? read32_phys(addr) : read32((uint16_t)addr));
            else { uint8_t v = is32BitInd ? read8_phys(addr) : read8((uint16_t)addr); doAdc8(v); m_state.cycles++; }
            break;
        }

        case 0xE9: { // SBC #imm (no quad form: NEG NEG + immediate runs as 8-bit, per gs4510.vhdl)
            uint8_t v=read8(m_state.pc++); doSbc8(v); m_state.cycles++;
            break;
        }
        case 0xED: { // SBC abs / SBCQ abs
            uint16_t addr = getAbs();
            if (isQuad) doSbc32(read32(addr));
            else { uint8_t v=read8(addr); doSbc8(v); m_state.cycles++; }
            break;
        }
        case 0xFD: { // SBC abs,X / SBCQ abs,X
            uint16_t addr = getAbsX();
            if (isQuad) doSbc32(read32(addr));
            else { uint8_t v=read8(addr); doSbc8(v); m_state.cycles++; }
            break;
        }
        case 0xF9: { // SBC abs,Y / SBCQ abs,Y
            uint16_t addr = getAbsY();
            if (isQuad) doSbc32(read32(addr));
            else { uint8_t v=read8(addr); doSbc8(v); m_state.cycles++; }
            break;
        }
        case 0xE5: { // SBC zp / SBCQ zp
            uint16_t addr = getZp();
            if (isQuad) doSbc32(read32(addr));
            else { uint8_t v=read8(addr); doSbc8(v); m_state.cycles++; }
            break;
        }
        case 0xF5: { // SBC zp,X / SBCQ zp,X
            uint16_t addr = getZpX();
            if (isQuad) doSbc32(read32(addr));
            else { uint8_t v=read8(addr); doSbc8(v); m_state.cycles++; }
            break;
        }
        case 0xE1: m_state.a = (uint8_t)(regRead(0)); { uint8_t v=read8(getIndX()); doSbc8(v); break; }
        case 0xF1: m_state.a = (uint8_t)(regRead(0)); { uint8_t v=read8(getIndY()); doSbc8(v); break; }
        case 0xF2: { // SBC (zp),z / SBCQ (zp),z
            uint32_t base = getIndPhys(); uint32_t addr = base + (isQuad ? 0 : m_state.z);
            if (isQuad) doSbc32(is32BitInd ? read32_phys(addr) : read32((uint16_t)addr));
            else { uint8_t v = is32BitInd ? read8_phys(addr) : read8((uint16_t)addr); doSbc8(v); m_state.cycles++; }
            break;
        }
        
        case 0xC9: { // CMP #imm (no quad form: NEG NEG + immediate runs as 8-bit, per gs4510.vhdl)
            uint8_t v=read8(m_state.pc++); uint16_t d=(uint16_t)m_state.a-v; m_state.p &= ~FLAG_C; if(m_state.a>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)d); m_state.cycles++;
            break;
        }
        case 0xCD: { // CMP abs / CMPQ abs
            uint16_t addr = getAbs();
            if (isQuad) doCmp32(read32(addr));
            else { uint8_t v=read8(addr); uint16_t d=(uint16_t)m_state.a-v; m_state.p &= ~FLAG_C; if(m_state.a>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)d); m_state.cycles++; }
            break;
        }
        case 0xDD: { // CMP abs,X / CMPQ abs,X
            uint16_t addr = getAbsX();
            if (isQuad) doCmp32(read32(addr));
            else { uint8_t v=read8(addr); uint16_t d=(uint16_t)m_state.a-v; m_state.p &= ~FLAG_C; if(m_state.a>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)d); m_state.cycles++; }
            break;
        }
        case 0xD9: { // CMP abs,Y / CMPQ abs,Y
            uint16_t addr = getAbsY();
            if (isQuad) doCmp32(read32(addr));
            else { uint8_t v=read8(addr); uint16_t d=(uint16_t)m_state.a-v; m_state.p &= ~FLAG_C; if(m_state.a>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)d); m_state.cycles++; }
            break;
        }
        case 0xC5: { // CMP zp / CMPQ zp
            uint16_t addr = getZp();
            if (isQuad) doCmp32(read32(addr));
            else { uint8_t v=read8(addr); uint16_t d=(uint16_t)m_state.a-v; m_state.p &= ~FLAG_C; if(m_state.a>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)d); m_state.cycles++; }
            break;
        }
        case 0xD5: { // CMP zp,X / CMPQ zp,X
            uint16_t addr = getZpX();
            if (isQuad) doCmp32(read32(addr));
            else { uint8_t v=read8(addr); uint16_t d=(uint16_t)m_state.a-v; m_state.p &= ~FLAG_C; if(m_state.a>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)d); m_state.cycles++; }
            break;
        }
        case 0xC1: { uint8_t v=read8(getIndX()); uint16_t d=(uint16_t)m_state.a-v; m_state.p &= ~FLAG_C; if(m_state.a>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)d); break; }
        case 0xD1: { uint8_t v=read8(getIndY()); uint16_t d=(uint16_t)m_state.a-v; m_state.p &= ~FLAG_C; if(m_state.a>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)d); break; }
        case 0xD2: { // CMP (zp),z / CMPQ (zp),z
            uint32_t base = getIndPhys(); uint32_t addr = base + (isQuad ? 0 : m_state.z);
            if (isQuad) doCmp32(is32BitInd ? read32_phys(addr) : read32((uint16_t)addr));
            else { uint8_t v = is32BitInd ? read8_phys(addr) : read8((uint16_t)addr); uint16_t d=(uint16_t)m_state.a-v; m_state.p &= ~FLAG_C; if(m_state.a>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)d); m_state.cycles++; }
            break;
        }

        case 0x29: { // AND #imm (no quad form: NEG NEG + immediate runs as 8-bit, per gs4510.vhdl)
            m_state.a &= read8(m_state.pc++); updateNZ(m_state.a); m_state.cycles++;
            break;
        }
        case 0x2D: { // AND abs / ANDQ abs
            uint16_t addr = getAbs();
            if (isQuad) doAnd32(read32(addr));
            else { m_state.a &= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x3D: { // AND abs,X / ANDQ abs,X
            uint16_t addr = getAbsX();
            if (isQuad) doAnd32(read32(addr));
            else { m_state.a &= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x39: { // AND abs,Y / ANDQ abs,Y
            uint16_t addr = getAbsY();
            if (isQuad) doAnd32(read32(addr));
            else { m_state.a &= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x25: { // AND zp / ANDQ zp
            uint16_t addr = getZp();
            if (isQuad) doAnd32(read32(addr));
            else { m_state.a &= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x35: { // AND zp,X / ANDQ zp,X
            uint16_t addr = getZpX();
            if (isQuad) doAnd32(read32(addr));
            else { m_state.a &= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x21: m_state.a &= read8(getIndX()); updateNZ(m_state.a); break;
        case 0x31: m_state.a &= read8(getIndY()); updateNZ(m_state.a); break;
        case 0x32: { // AND (zp),z / ANDQ (zp),z
            uint32_t base = getIndPhys(); uint32_t addr = base + (isQuad ? 0 : m_state.z);
            if (isQuad) doAnd32(is32BitInd ? read32_phys(addr) : read32((uint16_t)addr));
            else { m_state.a &= (is32BitInd ? read8_phys(addr) : read8((uint16_t)addr)); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }

        case 0x09: { // ORA #imm (no quad form: NEG NEG + immediate runs as 8-bit, per gs4510.vhdl)
            m_state.a |= read8(m_state.pc++); updateNZ(m_state.a); m_state.cycles++;
            break;
        }
        case 0x0D: { // ORA abs / ORAQ abs
            uint16_t addr = getAbs();
            if (isQuad) doOra32(read32(addr));
            else { m_state.a |= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x1D: { // ORA abs,X / ORAQ abs,X
            uint16_t addr = getAbsX();
            if (isQuad) doOra32(read32(addr));
            else { m_state.a |= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x19: { // ORA abs,Y / ORAQ abs,Y
            uint16_t addr = getAbsY();
            if (isQuad) doOra32(read32(addr));
            else { m_state.a |= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x05: { // ORA zp / ORAQ zp
            uint16_t addr = getZp();
            if (isQuad) doOra32(read32(addr));
            else { m_state.a |= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x15: { // ORA zp,X / ORAQ zp,X
            uint16_t addr = getZpX();
            if (isQuad) doOra32(read32(addr));
            else { m_state.a |= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x01: m_state.a |= read8(getIndX()); updateNZ(m_state.a); break;
        case 0x11: m_state.a |= read8(getIndY()); updateNZ(m_state.a); break;
        case 0x12: { // ORA (zp),z / ORAQ (zp),z
            uint32_t base = getIndPhys(); uint32_t addr = base + (isQuad ? 0 : m_state.z);
            if (isQuad) doOra32(is32BitInd ? read32_phys(addr) : read32((uint16_t)addr));
            else { m_state.a |= (is32BitInd ? read8_phys(addr) : read8((uint16_t)addr)); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }

        case 0x49: { // EOR #imm (no quad form: NEG NEG + immediate runs as 8-bit, per gs4510.vhdl)
            m_state.a ^= read8(m_state.pc++); updateNZ(m_state.a); m_state.cycles++;
            break;
        }
        case 0x4D: { // EOR abs / EORQ abs
            uint16_t addr = getAbs();
            if (isQuad) doEor32(read32(addr));
            else { m_state.a ^= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x5D: { // EOR abs,X / EORQ abs,X
            uint16_t addr = getAbsX();
            if (isQuad) doEor32(read32(addr));
            else { m_state.a ^= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x59: { // EOR abs,Y / EORQ abs,Y
            uint16_t addr = getAbsY();
            if (isQuad) doEor32(read32(addr));
            else { m_state.a ^= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x45: { // EOR zp / EORQ zp
            uint16_t addr = getZp();
            if (isQuad) doEor32(read32(addr));
            else { m_state.a ^= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x55: { // EOR zp,X / EORQ zp,X
            uint16_t addr = getZpX();
            if (isQuad) doEor32(read32(addr));
            else { m_state.a ^= read8(addr); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }
        case 0x41: m_state.a ^= read8(getIndX()); updateNZ(m_state.a); break;
        case 0x51: m_state.a ^= read8(getIndY()); updateNZ(m_state.a); break;
        case 0x52: { // EOR (zp),z / EORQ (zp),z
            uint32_t base = getIndPhys(); uint32_t addr = base + (isQuad ? 0 : m_state.z);
            if (isQuad) doEor32(is32BitInd ? read32_phys(addr) : read32((uint16_t)addr));
            else { m_state.a ^= (is32BitInd ? read8_phys(addr) : read8((uint16_t)addr)); updateNZ(m_state.a); m_state.cycles++; }
            break;
        }

        case 0x04: { uint16_t a=getZp(); uint8_t v=read8(a); if(!(m_state.a&v)) m_state.p|=FLAG_Z; else m_state.p&=~FLAG_Z; write8(a,v|m_state.a); m_state.cycles++; break; } // TSB zp
        case 0x0C: { uint16_t a=getAbs(); uint8_t v=read8(a); if(!(m_state.a&v)) m_state.p|=FLAG_Z; else m_state.p&=~FLAG_Z; write8(a,v|m_state.a); m_state.cycles++; break; } // TSB abs
        case 0x14: { uint16_t a=getZp(); uint8_t v=read8(a); if(!(m_state.a&v)) m_state.p|=FLAG_Z; else m_state.p&=~FLAG_Z; write8(a,v&~m_state.a); m_state.cycles++; break; } // TRB zp
        case 0x1C: { uint16_t a=getAbs(); uint8_t v=read8(a); if(!(m_state.a&v)) m_state.p|=FLAG_Z; else m_state.p&=~FLAG_Z; write8(a,v&~m_state.a); m_state.cycles++; break; } // TRB abs

        case 0x43: { // ASR A / ASRQ A
            if (isQuad) {
                uint32_t q = regRead(8); m_state.p = (m_state.p & ~FLAG_C) | (q & 1);
                q = (q & 0x80000000) | (q >> 1); regWrite(8, q); updateNZ32(q);
            } else {
                m_state.p = (m_state.p & ~FLAG_C) | (m_state.a & 1);
                m_state.a = (m_state.a & 0x80) | (m_state.a >> 1);
                updateNZ(m_state.a);
            }
            break;
        }
        case 0x44: { // ASR zp / ASRQ zp
            uint16_t a=getZp();
            if (isQuad) {
                uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q & 1);
                q = (q & 0x80000000) | (q >> 1); write32(a, q); updateNZ32(q);
            } else {
                uint8_t v=read8(a); m_state.p = (m_state.p & ~FLAG_C) | (v & 1);
                v = (v & 0x80) | (v >> 1); write8(a, v); updateNZ(v);
            }
            break;
        }
        case 0x54: { // ASR zp,X / ASRQ zp,X
            uint16_t a=getZpX();
            if (isQuad) {
                uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q & 1);
                q = (q & 0x80000000) | (q >> 1); write32(a, q); updateNZ32(q);
            } else {
                uint8_t v=read8(a); m_state.p = (m_state.p & ~FLAG_C) | (v & 1);
                v = (v & 0x80) | (v >> 1); write8(a, v); updateNZ(v);
            }
            break;
        }

        // --- 3. Increments / Decrements ---
        case 0xE8: m_state.x++; updateNZ(m_state.x); break;
        case 0xCA: m_state.x--; updateNZ(m_state.x); break;
        case 0xC8: m_state.y++; updateNZ(m_state.y); break;
        case 0x88: m_state.y--; updateNZ(m_state.y); break;
        case 0x1B: m_state.z++; updateNZ(m_state.z); break; // INZ
        case 0x3B: m_state.z--; updateNZ(m_state.z); break; // DEZ
        case 0x1A: { // INC A / INQ A
            if (isQuad) { uint32_t q = regRead(8) + 1; regWrite(8, q); updateNZ32(q); }
            else { m_state.a++; updateNZ(m_state.a); }
            break;
        }
        case 0x3A: { // DEC A / DEQ A
            if (isQuad) { uint32_t q = regRead(8) - 1; regWrite(8, q); updateNZ32(q); }
            else { m_state.a--; updateNZ(m_state.a); }
            break;
        }
        case 0xEE: { // INC abs / INQ abs
            uint16_t a=getAbs();
            if (isQuad) { uint32_t q = read32(a) + 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a)+1; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0xFE: { // INC abs,X / INQ abs,X
            uint16_t a=getAbsX();
            if (isQuad) { uint32_t q = read32(a) + 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a)+1; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0xE6: { // INC zp / INQ zp
            uint16_t a=getZp();
            if (isQuad) { uint32_t q = read32(a) + 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a)+1; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0xF6: { // INC zp,X / INQ zp,X
            uint16_t a=getZpX();
            if (isQuad) { uint32_t q = read32(a) + 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a)+1; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0xCE: { // DEC abs / DEQ abs
            uint16_t a=getAbs();
            if (isQuad) { uint32_t q = read32(a) - 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a)-1; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0xDE: { // DEC abs,X / DEQ abs,X
            uint16_t a=getAbsX();
            if (isQuad) { uint32_t q = read32(a) - 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a)-1; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0xC6: { // DEC zp / DEQ zp
            uint16_t a=getZp();
            if (isQuad) { uint32_t q = read32(a) - 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a)-1; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0xD6: { // DEC zp,X / DEQ zp,X
            uint16_t a=getZpX();
            if (isQuad) { uint32_t q = read32(a) - 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a)-1; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }

        // --- 4. Transfers ---
        case 0xAA: m_state.x = m_state.a; updateNZ(m_state.x); break;
        case 0x8A: m_state.a = m_state.x; updateNZ(m_state.a); break;
        case 0xA8: m_state.y = m_state.a; updateNZ(m_state.y); break;
        case 0x98: m_state.a = m_state.y; updateNZ(m_state.a); break;
        case 0x4B: m_state.z = m_state.a; updateNZ(m_state.z); break;
        case 0x6B: m_state.a = m_state.z; updateNZ(m_state.a); break;
        case 0x5B: m_state.b = m_state.a; break;  // TAB (affects no flags)
        case 0x7B: m_state.a = m_state.b; updateNZ(m_state.a); break;
        case 0xBA: m_state.x = (uint8_t)(m_state.sp & 0xFF); updateNZ(m_state.x); break;
        case 0x9A: m_state.sp = (m_state.sp & 0xFF00) | m_state.x; break;

        // --- 5. Flags ---
        case 0x18: m_state.p &= ~FLAG_C; break;
        case 0x38: m_state.p |=  FLAG_C; break;
        case 0x58: m_state.p &= ~FLAG_I; break;
        case 0x78: m_state.p |=  FLAG_I; break;
        case 0xD8: m_state.p &= ~FLAG_D; break;
        case 0xF8: m_state.p |=  FLAG_D; break;
        case 0xB8: m_state.p &= ~FLAG_V; break;

        // --- 6. Stack ---
        case 0x48: push8(m_state.a); break;
        case 0x68: m_state.a = pull8(); updateNZ(m_state.a); break;
        case 0x08: push8(m_state.p | FLAG_B | FLAG_E); break; // gs4510.vhdl: B and E always set when pushed
        case 0x28: { uint8_t pulled = pull8(); m_state.p = (pulled & ~(FLAG_B|FLAG_E)) | (m_state.p & (FLAG_B|FLAG_E)); break; } // PLP
        case 0xDA: push8(m_state.x); break;
        case 0xFA: m_state.x = pull8(); updateNZ(m_state.x); break;
        case 0x5A: push8(m_state.y); break;
        case 0x7A: m_state.y = pull8(); updateNZ(m_state.y); break;
        case 0xDB: push8(m_state.z); break;
        case 0xFB: m_state.z = pull8(); updateNZ(m_state.z); break;

        case 0x22: { uint16_t a=getAbs(); uint16_t t=read8(a)|(read8(a+1)<<8); push16(m_state.pc-1); m_state.pc=t; m_state.cycles+=2; break; } // JSR (abs)
        case 0x23: { uint16_t a=(getAbs()+m_state.x); uint16_t t=read8(a)|(read8(a+1)<<8); push16(m_state.pc-1); m_state.pc=t; m_state.cycles+=2; break; } // JSR (abs,X)

        case 0xF4: { uint8_t lo=operandLow(read8(m_state.pc++)); uint8_t hi=read8(m_state.pc++); m_state.cycles+=2; push8(lo); push8(hi); break; } // PHW #imm16
        case 0xFC: { uint16_t a=getAbs(); uint8_t lo=read8(a); uint8_t hi=read8(a+1); m_state.cycles+=2; push8(lo); push8(hi); break; } // PHW abs

        // --- 7. Flow Control ---
        case 0x4C: m_state.pc = getAbs(); break;
        case 0x6C: {
            uint16_t a=getAbs();
            uint8_t lo = read8(a);
            uint8_t hi = read8(a+1);
            uint16_t target = (hi << 8) | lo;
            if (a >= 0x0300 && a <= 0x0330) {  // KERNAL/BASIC RAM vector dispatch
                _ensureLogger();
                if (m_logger) m_logger->trace("JMP (${:04X}) -> ${:04X} SP=${:04X}", a, target, m_state.sp);
            }
            m_state.pc = target;
            m_state.cycles += 2;
            break;
        }
        case 0x20: { uint16_t t=getAbs(); uint16_t r=m_state.pc-1; push16(r); m_state.pc=t; m_state.cycles++; break; } // JSR
        case 0x60: { m_state.pc = pull16() + 1; m_state.cycles += 3; break; } // RTS
        case 0x40: { uint8_t pulled = pull8(); m_state.p = (pulled & ~(FLAG_B|FLAG_E)) | (m_state.p & (FLAG_B|FLAG_E)); m_state.pc = pull16(); m_state.cycles += 3; break; } // RTI
        case 0x80: { int8_t r=(int8_t)operandLow(read8(m_state.pc++)); m_state.pc+=r; m_state.cycles++; break; } // BRA
        case 0x63: { // BSR (16-bit) — per xemu _BRA16 and VHDL B16TakeBranch: target = PC + 2 + offset
            int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r;
            uint16_t ret=m_state.pc+1; // return addr = instruction_addr + 3 - 1 = PC_after_opcode + 2 - 1
            push16(ret);
            m_state.pc+=1+r; // PC is at first offset byte; target = PC + 1 + offset = instruction_addr + 2 + offset
            m_state.cycles+=4; break;
        }
        case 0x62: { uint16_t ret = pull16(); uint8_t imm = read8(m_state.pc++); m_state.pc = ret + 1; m_state.sp += imm; m_state.cycles += 4; break; } // RTN (RTS imm)

        case 0xF0: { int8_t r=(int8_t)operandLow(read8(m_state.pc++)); if(m_state.p&FLAG_Z) { m_state.pc+=r; m_state.cycles++; } break; }
        case 0xD0: { int8_t r=(int8_t)operandLow(read8(m_state.pc++)); if(!(m_state.p&FLAG_Z)) { m_state.pc+=r; m_state.cycles++; } break; }
        case 0xB0: { int8_t r=(int8_t)operandLow(read8(m_state.pc++)); if(m_state.p&FLAG_C) { m_state.pc+=r; m_state.cycles++; } break; }
        case 0x90: { int8_t r=(int8_t)operandLow(read8(m_state.pc++)); if(!(m_state.p&FLAG_C)) { m_state.pc+=r; m_state.cycles++; } break; }
        case 0x10: { int8_t r=(int8_t)operandLow(read8(m_state.pc++)); if(!(m_state.p&FLAG_N)) { m_state.pc+=r; m_state.cycles++; } break; }
        case 0x30: { int8_t r=(int8_t)operandLow(read8(m_state.pc++)); if(m_state.p&FLAG_N) { m_state.pc+=r; m_state.cycles++; } break; }
        case 0x50: { int8_t r=(int8_t)operandLow(read8(m_state.pc++)); if(!(m_state.p&FLAG_V)) { m_state.pc+=r; m_state.cycles++; } break; }
        case 0x70: { int8_t r=(int8_t)operandLow(read8(m_state.pc++)); if(m_state.p&FLAG_V) { m_state.pc+=r; m_state.cycles++; } break; }

        // Long branches (relfar) — offset is relative to PC+1, not PC+2
        // (confirmed via xemu _BRA16 and gs4510.vhdl B16TakeBranch: reg_pc + offset - 1)
        case 0x83: { int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r; m_state.pc+=1+r; m_state.cycles+=3; break; } // LBRA
        case 0xD3: { int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r; m_state.pc+=1; if(!(m_state.p&FLAG_Z)) { m_state.pc+=r; m_state.cycles++; } else m_state.pc++; m_state.cycles+=2; break; } // LBNE
        case 0xF3: { int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r; m_state.pc+=1; if(m_state.p&FLAG_Z) { m_state.pc+=r; m_state.cycles++; } else m_state.pc++; m_state.cycles+=2; break; } // LBEQ
        case 0x93: { int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r; m_state.pc+=1; if(!(m_state.p&FLAG_C)) { m_state.pc+=r; m_state.cycles++; } else m_state.pc++; m_state.cycles+=2; break; } // LBCC
        case 0xB3: { int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r; m_state.pc+=1; if(m_state.p&FLAG_C) { m_state.pc+=r; m_state.cycles++; } else m_state.pc++; m_state.cycles+=2; break; } // LBCS
        case 0x13: { int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r; m_state.pc+=1; if(!(m_state.p&FLAG_N)) { m_state.pc+=r; m_state.cycles++; } else m_state.pc++; m_state.cycles+=2; break; } // LBPL
        case 0x33: { int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r; m_state.pc+=1; if(m_state.p&FLAG_N) { m_state.pc+=r; m_state.cycles++; } else m_state.pc++; m_state.cycles+=2; break; } // LBMI
        case 0x53: { int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r; m_state.pc+=1; if(!(m_state.p&FLAG_V)) { m_state.pc+=r; m_state.cycles++; } else m_state.pc++; m_state.cycles+=2; break; } // LBVC
        case 0x73: { int16_t r=(int16_t)read8(m_state.pc)|((int16_t)read8(m_state.pc+1)<<8); m_regAddr=(uint16_t)r; m_state.pc+=1; if(m_state.p&FLAG_V) { m_state.pc+=r; m_state.cycles++; } else m_state.pc++; m_state.cycles+=2; break; } // LBVS
        
        // CPX/CPY/CPZ (additional modes)
        case 0xE0: { uint8_t v=read8(m_state.pc++); uint16_t d=(uint16_t)m_state.x-v; m_state.p &= ~FLAG_C; if(m_state.x>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)(d&0xFF)); m_state.cycles++; break; } // CPX #imm
        case 0xEC: { uint8_t v=read8(getAbs()); uint16_t d=(uint16_t)m_state.x-v; m_state.p &= ~FLAG_C; if(m_state.x>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)(d&0xFF)); m_state.cycles++; break; } // CPX abs
        case 0xE4: { uint8_t v=read8(getZp()); uint16_t d=(uint16_t)m_state.x-v; m_state.p &= ~FLAG_C; if(m_state.x>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)(d&0xFF)); m_state.cycles++; break; } // CPX zp
        case 0xC0: { uint8_t v=read8(m_state.pc++); uint16_t d=(uint16_t)m_state.y-v; m_state.p &= ~FLAG_C; if(m_state.y>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)(d&0xFF)); m_state.cycles++; break; } // CPY #imm
        case 0xCC: { uint8_t v=read8(getAbs()); uint16_t d=(uint16_t)m_state.y-v; m_state.p &= ~FLAG_C; if(m_state.y>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)(d&0xFF)); m_state.cycles++; break; } // CPY abs
        case 0xC4: { uint8_t v=read8(getZp()); uint16_t d=(uint16_t)m_state.y-v; m_state.p &= ~FLAG_C; if(m_state.y>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)(d&0xFF)); m_state.cycles++; break; } // CPY zp
        case 0xC2: { uint8_t v=read8(m_state.pc++); uint16_t d=(uint16_t)m_state.z-v; m_state.p &= ~FLAG_C; if(m_state.z>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)(d&0xFF)); m_state.cycles++; break; } // CPZ #imm (45GS02)
        case 0xD4: { uint8_t v=read8(getZp()); uint16_t d=(uint16_t)m_state.z-v; m_state.p &= ~FLAG_C; if(m_state.z>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)(d&0xFF)); m_state.cycles++; break; } // CPZ zp (45GS02)
        case 0xDC: { uint8_t v=read8(getAbs()); uint16_t d=(uint16_t)m_state.z-v; m_state.p &= ~FLAG_C; if(m_state.z>=v) m_state.p|=FLAG_C; updateNZ((uint8_t)(d&0xFF)); m_state.cycles++; break; } // CPZ abs (45GS02)

        // --- 8. Bit Manipulation ---
        case 0x24: { // BIT zp / BITQ zp
            uint16_t addr = getZp();
            if (isQuad) { uint32_t v=read32(addr); m_state.p &= ~(FLAG_Z|FLAG_N|FLAG_V); if(!(regRead(8)&v)) m_state.p|=FLAG_Z; if(v&0x80000000) m_state.p|=FLAG_N; if(v&0x40000000) m_state.p|=FLAG_V; }
            else { uint8_t v=read8(addr); m_state.p &= ~(FLAG_Z|FLAG_N|FLAG_V); if(!(m_state.a&v)) m_state.p|=FLAG_Z; if(v&0x80) m_state.p|=FLAG_N; if(v&0x40) m_state.p|=FLAG_V; }
            break;
        }
        case 0x2C: { // BIT abs / BITQ abs
            uint16_t addr = getAbs();
            if (isQuad) { uint32_t v=read32(addr); m_state.p &= ~(FLAG_Z|FLAG_N|FLAG_V); if(!(regRead(8)&v)) m_state.p|=FLAG_Z; if(v&0x80000000) m_state.p|=FLAG_N; if(v&0x40000000) m_state.p|=FLAG_V; }
            else { uint8_t v=read8(addr); m_state.p &= ~(FLAG_Z|FLAG_N|FLAG_V); if(!(m_state.a&v)) m_state.p|=FLAG_Z; if(v&0x80) m_state.p|=FLAG_N; if(v&0x40) m_state.p|=FLAG_V; }
            break;
        }
        case 0x34: { uint8_t v=read8(getZpX()); m_state.p &= ~(FLAG_Z|FLAG_N|FLAG_V); if(!(m_state.a&v)) m_state.p|=FLAG_Z; if(v&0x80) m_state.p|=FLAG_N; if(v&0x40) m_state.p|=FLAG_V; break; }
        case 0x3C: { uint8_t v=read8(getAbsX()); m_state.p &= ~(FLAG_Z|FLAG_N|FLAG_V); if(!(m_state.a&v)) m_state.p|=FLAG_Z; if(v&0x80) m_state.p|=FLAG_N; if(v&0x40) m_state.p|=FLAG_V; break; }
        case 0x89: { uint8_t v=read8(m_state.pc++); m_state.cycles++; m_state.p &= ~(FLAG_Z|FLAG_N|FLAG_V); if(!(m_state.a&v)) m_state.p|=FLAG_Z; if(v&0x80) m_state.p|=FLAG_N; if(v&0x40) m_state.p|=FLAG_V; break; } // gs4510.vhdl: N/V from operand in all modes
        
        // RMBx / SMBx (Rockwell/W65C02/45GS02)
        case 0x07: case 0x17: case 0x27: case 0x37: case 0x47: case 0x57: case 0x67: case 0x77: {
            uint16_t a = getZp(); uint8_t v = read8(a); uint8_t bit = (op >> 4); 
            v &= ~(1 << bit); write8(a, v); break;
        }
        case 0x87: case 0x97: case 0xA7: case 0xB7: case 0xC7: case 0xD7: case 0xE7: case 0xF7: {
            uint16_t a = getZp(); uint8_t v = read8(a); uint8_t bit = ((op - 0x87) >> 4); 
            v |= (1 << bit); write8(a, v); break;
        }
        // BBRx / BBSx
        case 0x0F: case 0x1F: case 0x2F: case 0x3F: case 0x4F: case 0x5F: case 0x6F: case 0x7F: {
            uint16_t a = getZp(); operandLow((uint8_t)a); uint8_t v = read8(a); int8_t r = (int8_t)read8(m_state.pc++); 
            uint8_t bit = (op >> 4);
            m_bbTaken = !(v & (1 << bit));
            if (m_bbTaken) m_state.pc += r;
            break;
        }
        case 0x8F: case 0x9F: case 0xAF: case 0xBF: case 0xCF: case 0xDF: case 0xEF: case 0xFF: {
            uint16_t a = getZp(); operandLow((uint8_t)a); uint8_t v = read8(a); int8_t r = (int8_t)read8(m_state.pc++); 
            uint8_t bit = ((op - 0x8F) >> 4);
            m_bbTaken = (v & (1 << bit)) != 0;
            if (m_bbTaken) m_state.pc += r;
            break;
        }

        // --- 9. Shifts ---
        case 0x0A: { // ASL A / ASLQ
            if (isQuad) {
                uint32_t q = regRead(8); m_state.p = (m_state.p & ~FLAG_C) | (q >> 31);
                q <<= 1; regWrite(8, q); updateNZ32(q); m_state.cycles++;
            } else {
                uint8_t c=m_state.a>>7; m_state.a<<=1; m_state.p=(m_state.p&~FLAG_C)|c; updateNZ(m_state.a);
            }
            break;
        }
        case 0x0E: { // ASL abs / ASLQ abs
            uint16_t a=getAbs();
            if (isQuad) { uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q >> 31); q <<= 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=v>>7; v<<=1; m_state.p=(m_state.p&~FLAG_C)|c; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x1E: { // ASL abs,X / ASLQ abs,X
            uint16_t a=getAbsX();
            if (isQuad) { uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q >> 31); q <<= 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=v>>7; v<<=1; m_state.p=(m_state.p&~FLAG_C)|c; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x06: { // ASL zp / ASLQ zp
            uint16_t a=getZp();
            if (isQuad) { uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q >> 31); q <<= 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=v>>7; v<<=1; m_state.p=(m_state.p&~FLAG_C)|c; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x16: { // ASL zp,X / ASLQ zp,X
            uint16_t a=getZpX();
            if (isQuad) { uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q >> 31); q <<= 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=v>>7; v<<=1; m_state.p=(m_state.p&~FLAG_C)|c; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }

        case 0x4A: { // LSR A / LSRQ
            if (isQuad) {
                uint32_t q = regRead(8); m_state.p = (m_state.p & ~FLAG_C) | (q & 1);
                q >>= 1; regWrite(8, q); updateNZ32(q); m_state.cycles++;
            } else {
                uint8_t c=m_state.a&1; m_state.a>>=1; m_state.p=(m_state.p&~FLAG_C)|c; updateNZ(m_state.a);
            }
            break;
        }
        case 0x4E: { // LSR abs / LSRQ abs
            uint16_t a=getAbs();
            if (isQuad) { uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q & 1); q >>= 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=v&1; v>>=1; m_state.p=(m_state.p&~FLAG_C)|c; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x5E: { // LSR abs,X / LSRQ abs,X
            uint16_t a=getAbsX();
            if (isQuad) { uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q & 1); q >>= 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=v&1; v>>=1; m_state.p=(m_state.p&~FLAG_C)|c; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x46: { // LSR zp / LSRQ zp
            uint16_t a=getZp();
            if (isQuad) { uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q & 1); q >>= 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=v&1; v>>=1; m_state.p=(m_state.p&~FLAG_C)|c; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x56: { // LSR zp,X / LSRQ zp,X
            uint16_t a=getZpX();
            if (isQuad) { uint32_t q = read32(a); m_state.p = (m_state.p & ~FLAG_C) | (q & 1); q >>= 1; write32(a, q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=v&1; v>>=1; m_state.p=(m_state.p&~FLAG_C)|c; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }

        case 0x2A: { // ROL A / ROLQ
            if (isQuad) {
                uint32_t q = regRead(8); uint32_t c = (m_state.p & FLAG_C) ? 1 : 0;
                m_state.p = (m_state.p & ~FLAG_C) | (q >> 31);
                q = (q << 1) | c; regWrite(8, q); updateNZ32(q); m_state.cycles++;
            } else {
                uint8_t c=(m_state.p&FLAG_C)?1:0; uint8_t oldC = m_state.a>>7; m_state.a=(m_state.a<<1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; updateNZ(m_state.a);
            }
            break;
        }
        case 0x2E: { // ROL abs / ROLQ abs
            uint16_t a=getAbs();
            if (isQuad) { uint32_t q = read32(a); uint32_t c = (m_state.p & FLAG_C)?1:0; m_state.p=(m_state.p&~FLAG_C)|(q>>31); q=(q<<1)|c; write32(a,q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=(m_state.p&FLAG_C)?1:0; uint8_t oldC=v>>7; v=(v<<1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x3E: { // ROL abs,X / ROLQ abs,X
            uint16_t a=getAbsX();
            if (isQuad) { uint32_t q = read32(a); uint32_t c = (m_state.p & FLAG_C)?1:0; m_state.p=(m_state.p&~FLAG_C)|(q>>31); q=(q<<1)|c; write32(a,q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=(m_state.p&FLAG_C)?1:0; uint8_t oldC=v>>7; v=(v<<1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x26: { // ROL zp / ROLQ zp
            uint16_t a=getZp();
            if (isQuad) { uint32_t q = read32(a); uint32_t c = (m_state.p & FLAG_C)?1:0; m_state.p=(m_state.p&~FLAG_C)|(q>>31); q=(q<<1)|c; write32(a,q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=(m_state.p&FLAG_C)?1:0; uint8_t oldC=v>>7; v=(v<<1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x36: { // ROL zp,X / ROLQ zp,X
            uint16_t a=getZpX();
            if (isQuad) { uint32_t q = read32(a); uint32_t c = (m_state.p & FLAG_C)?1:0; m_state.p=(m_state.p&~FLAG_C)|(q>>31); q=(q<<1)|c; write32(a,q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=(m_state.p&FLAG_C)?1:0; uint8_t oldC=v>>7; v=(v<<1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }

        case 0x6A: { // ROR A / RORQ
            if (isQuad) {
                uint32_t q = regRead(8); uint32_t c = (m_state.p & FLAG_C) ? 0x80000000 : 0;
                m_state.p = (m_state.p & ~FLAG_C) | (q & 1);
                q = (q >> 1) | c; regWrite(8, q); updateNZ32(q); m_state.cycles++;
            } else {
                uint8_t c=(m_state.p&FLAG_C)?0x80:0; uint8_t oldC=m_state.a&1; m_state.a=(m_state.a>>1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; updateNZ(m_state.a);
            }
            break;
        }
        case 0x6E: { // ROR abs / RORQ abs
            uint16_t a=getAbs();
            if (isQuad) { uint32_t q = read32(a); uint32_t c=(m_state.p&FLAG_C)?0x80000000:0; m_state.p=(m_state.p&~FLAG_C)|(q&1); q=(q>>1)|c; write32(a,q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=(m_state.p&FLAG_C)?0x80:0; uint8_t oldC=v&1; v=(v>>1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x7E: { // ROR abs,X / RORQ abs,X
            uint16_t a=getAbsX();
            if (isQuad) { uint32_t q = read32(a); uint32_t c=(m_state.p&FLAG_C)?0x80000000:0; m_state.p=(m_state.p&~FLAG_C)|(q&1); q=(q>>1)|c; write32(a,q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=(m_state.p&FLAG_C)?0x80:0; uint8_t oldC=v&1; v=(v>>1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x66: { // ROR zp / RORQ zp
            uint16_t a=getZp();
            if (isQuad) { uint32_t q = read32(a); uint32_t c=(m_state.p&FLAG_C)?0x80000000:0; m_state.p=(m_state.p&~FLAG_C)|(q&1); q=(q>>1)|c; write32(a,q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=(m_state.p&FLAG_C)?0x80:0; uint8_t oldC=v&1; v=(v>>1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }
        case 0x76: { // ROR zp,X / RORQ zp,X
            uint16_t a=getZpX();
            if (isQuad) { uint32_t q = read32(a); uint32_t c=(m_state.p&FLAG_C)?0x80000000:0; m_state.p=(m_state.p&~FLAG_C)|(q&1); q=(q>>1)|c; write32(a,q); updateNZ32(q); }
            else { uint8_t v=read8(a); uint8_t c=(m_state.p&FLAG_C)?0x80:0; uint8_t oldC=v&1; v=(v>>1)|c; m_state.p=(m_state.p&~FLAG_C)|oldC; write8(a,v); updateNZ(v); }
            m_state.cycles++; break;
        }

        // --- 10. 45GS02 Extensions ---
        case 0x42: { // NEG A / NEGQ A
            if (isQuad) { uint32_t q = -(int32_t)regRead(8); regWrite(8, q); updateNZ32(q); }
            else { m_state.a = -(int8_t)m_state.a; updateNZ(m_state.a); }
            m_state.cycles++; break;
        }
        case 0x5C: { // MAP - Set memory mapping
            // Encoding per gs4510.vhdl / xemu (cpu65_do_aug_callback):
            //   Lower 32KB: X == $0F selects megabyte_low = A << 20; otherwise
            //               offset = ((X & $0F) << 16) | (A << 8), enables blocks 0-3 = X[7:4].
            //   Upper 32KB: Z == $0F selects megabyte_high = Y << 20; otherwise
            //               offset = ((Z & $0F) << 16) | (Y << 8), enables blocks 4-7 = Z[7:4].
            // In hypervisor mode the upper offset/enables are not changed (MB select still is).
            if (m_mapMmu) {
                MapState state = m_mapMmu->getMapState();

                if (m_state.x == 0x0F) {
                    state.megabyteLow = (uint32_t)m_state.a << 20;
                } else {
                    uint32_t loOff = ((uint32_t)(m_state.x & 0x0F) << 16) | ((uint32_t)m_state.a << 8);
                    for (int i = 0; i < 4; i++)
                        state.offsets[i] = loOff;
                    state.enables = (state.enables & 0xF0) | ((m_state.x >> 4) & 0x0F);
                }

                if (m_state.z == 0x0F) {
                    state.megabyteHigh = (uint32_t)m_state.y << 20;
                } else if (!m_state.hypervisor) {
                    uint32_t hiOff = ((uint32_t)(m_state.z & 0x0F) << 16) | ((uint32_t)m_state.y << 8);
                    for (int i = 4; i < 8; i++)
                        state.offsets[i] = hiOff;
                    state.enables = (state.enables & 0x0F) | (m_state.z & 0xF0);
                }

                m_mapMmu->setMapState(state);
            }
            // Set interrupt inhibit flag: defer IRQ/NMI until EOM ($EA)
            m_state.mapInterruptInhibit = true;
            _ensureLogger();
            if (m_logger) m_logger->trace("MAP at PC=${:04X} cycle={}: interrupts inhibited until EOM",
                                          startPc, m_state.cycles);
            m_state.cycles++;
            break;
        }
        case 0x7C: { // JMP (abs,X) — jump absolute indexed indirect
            // 65C02/45GS02: reads 16-bit target from (operand + X)
            uint16_t base = getAbs();
            uint16_t ea = (base + m_state.x) & 0xFFFF;
            uint16_t target = read8(ea) | (read8(ea + 1) << 8);
            m_state.pc = target;
            m_state.cycles += 2;
            break;
        }

        // 16-bit word operations
        case 0xE3: { uint16_t a = getZp(); uint16_t v = (uint16_t)read8(a) | ((uint16_t)read8(a+1) << 8); v++; write8(a, (uint8_t)(v&0xFF)); write8(a+1, (uint8_t)(v>>8)); updateNZ16(v); break; } // INW
        case 0xC3: { uint16_t a = getZp(); uint16_t v = (uint16_t)read8(a) | ((uint16_t)read8(a+1) << 8); v--; write8(a, (uint8_t)(v&0xFF)); write8(a+1, (uint8_t)(v>>8)); updateNZ16(v); break; } // DEW
        case 0xCB: { uint16_t a = getAbs(); uint16_t v = (uint16_t)read8(a) | ((uint16_t)read8(a+1) << 8); m_state.p = (m_state.p & ~FLAG_C) | (v >> 15); v <<= 1; write8(a, (uint8_t)(v&0xFF)); write8(a+1, (uint8_t)(v>>8)); updateNZ16(v); break; } // ASW
        case 0xEB: { uint16_t a = getAbs(); uint16_t v = (uint16_t)read8(a) | ((uint16_t)read8(a+1) << 8); uint16_t c = (m_state.p & FLAG_C) ? 1 : 0; m_state.p = (m_state.p & ~FLAG_C) | (v >> 15); v = (v << 1) | c; write8(a, (uint8_t)(v&0xFF)); write8(a+1, (uint8_t)(v>>8)); updateNZ16(v); break; } // ROW

        default:
            m_state.haltLine = 1;
            _ensureLogger();
            if (m_logger) {
                m_logger->warn("[45GS02] CPU halt: Invalid opcode ${:02X} at PC=${:04X} cycle={}",
                    op, startPc, m_state.cycles);
            }
            break;
    }

    finishRegAddr(op, regAddrBefore, isQuad, zBefore);

    noteInterruptWindow(op, isQuad || is32BitInd);

    // Cycles this instruction took (the scheduler advances the devices by it)
    if (!m_state.haltLine)
        m_state.cycles = cyclesAtStart + instructionCycles(op, opPc, isQuad, is32BitInd,
                                                           negNegPrefixes, nopPrefixes, pageCrossed);
    {
        namespace B = bus45gs02;
        const B::Pattern& pt = (isQuad && is32BitInd) ? B::BUS_NEG_NEG_NOP[op]
                             : isQuad ? B::BUS_NEG_NEG[op] : is32BitInd ? B::BUS_NOP[op] : B::BUS[op];
        m_busFree = pt.free;
        if (m_otherReads) {
            m_busFree |= pt.data;                       // its operand read reached no chip RAM
            if (!m_chipAccesses) m_busFree |= pt.code;  // nor anything else (hypervisor code, I/O)
        }
    }
    return (int)(m_state.cycles - cyclesAtStart);
}

int MOS45GS02::instructionCycles(uint8_t op, uint16_t opPc, bool quad, bool ind32,
                                 int negNegs, int nops, bool pageCrossed) const {
    // xemu cpu65.c: the opcode's table entry, or the prefixed form's own
    // count, plus each prefix byte as the instruction it is (NEG, NOP).
    namespace T = timings45gs02;
    // The common case, an unprefixed instruction at 40.5 MHz: the table, and
    // a taken branch's charge (below), looked at only for the branches
    if (m_timing == Timing::Fast && !quad && !ind32 && !negNegs && !nops) {
        int cyc = T::FAST[op];
        const uint8_t lo = op & 0x1F;
        if (lo == 0x10 || lo == 0x13) {                      // conditional 8- and 16-bit branches
            static const uint8_t flag[4] = { FLAG_N, FLAG_V, FLAG_C, FLAG_Z };
            if (((m_state.p & flag[op >> 6]) != 0) == ((op & 0x20) != 0)) cyc += lo == 0x10 ? 2 : 1;
        } else if ((op & 0x0F) == 0x0F && m_bbTaken) {       // BBR/BBS taken
            cyc += 1;
        }
        return cyc;                                          // (BRA/BRL: in the table)
    }
    const uint8_t* tbl = m_timing == Timing::Slow ? T::SLOW : m_timing == Timing::C65 ? T::C65 : T::FAST;
    int cyc;
    if (m_timing == Timing::Fast) {
        if (quad && ind32 && T::NEG_NEG_NOP[op]) cyc = T::NEG_NEG_NOP[op];
        else if (quad && T::NEG_NEG[op])         cyc = T::NEG_NEG[op];
        else if (ind32 && T::NOP[op])            cyc = T::NOP[op];
        else                                     cyc = tbl[op];
    } else {
        // Below 40.5 MHz the phi backlog charges each byte from the speed's
        // own column of cycle_count_lut, prefixes included. A GHDL run of
        // every form measures a cycle more for some (the backlog runs dry:
        // the CPU runs one instruction ahead of it only when it charges):
        // at 1/2 MHz the NEG NEG forms (2 for the (zp) ones), CLE, JSR (ind)
        // and the (zp),Z ops; at 3.5 MHz the Q (zp) forms but STQ, the Q
        // read-modify-writes and the Q [zp] forms.
        cyc = tbl[op];
        if (m_timing == Timing::Slow) {
            if (quad) cyc += (!ind32 && tbl[op] == 0) ? 2 : 1;
            else if (!ind32 && (op == 0x02 || op == 0x22 || (op & 0x1F) == 0x12)) cyc += 1;
        } else if (quad) {
            const bool rmw = ((op & 0x07) == 0x06 && (op < 0x80 || op >= 0xC0)) || op == 0x44 || op == 0x54;   // shifts, INQ, DEQ in memory
            if (ind32 || rmw || ((op & 0x1F) == 0x12 && op != 0x92)) cyc += 1;
        }
    }
    cyc += negNegs * 2 * tbl[0x42] + nops * tbl[0xEA];

    // Taken branches (gs4510.vhdl, checked by a GHDL run of every opcode).
    // At 40.5 MHz an 8-bit one costs 2 more (BRA's are in the table),
    // BBR/BBS and 16-bit ones 1 more (BRA's again in the table), with no
    // page crossing charge. At 1 and 2 MHz (charge_for_branches_taken) an
    // 8-bit one, BRA included, costs 1 more, and 1 more if the target's
    // page differs from the next instruction's; a 16-bit one 1 more (BRA
    // included, BSR not: it takes CallSubroutine, not B16TakeBranch);
    // BBR/BBS nothing. At 3.5 MHz nothing: the 65CE02 never charges them.
    const uint8_t p = m_state.p;
    const uint16_t pc = m_state.pc;
    static const uint8_t flag[4] = { FLAG_N, FLAG_V, FLAG_C, FLAG_Z };
    const bool cond = ((p & flag[op >> 6]) != 0) == ((op & 0x20) != 0);
    const bool b8Taken = op == 0x80 || ((op & 0x1F) == 0x10 && cond);
    const bool b16Taken = op == 0x83 || ((op & 0x1F) == 0x13 && cond);
    if (m_timing == Timing::Fast) {
        if (op == 0x80 || op == 0x83) {}
        else if (b8Taken) cyc += 2;
        else if (b16Taken) cyc += 1;
        else if ((op & 0x0F) == 0x0F && m_bbTaken) cyc += 1;   // BBR/BBS taken
    } else if (m_timing == Timing::Slow && m_chargeBranches) {
        if (b8Taken) cyc += 1 + (((pc ^ (uint16_t)(opPc + 2)) & 0xFF00) ? 1 : 0);
        else if (b16Taken) cyc += 1;
    }
    (void)pageCrossed;   // the VHDL charges no indexed page crossing
    return cyc;
}

namespace {
// Per-opcode flags for noteInterruptWindow(), built once from its lists
enum : uint8_t { IW_SINGLE = 1, IW_CLEARS = 2, IW_VIA_FETCH = 4 };
struct InterruptWindowTable {
    uint8_t f[256] = {};
    InterruptWindowTable() {
        // gs4510.vhdl op_is_single_cycle, and the non-single-cycle opcodes whose
        // mode_lut entry is M_impl, M_A or M_immnn (they clear no_interrupt)
        static const uint8_t SINGLE[] = { 0x03, 0x0A, 0x0B, 0x18, 0x1A, 0x1B, 0x2A, 0x2B, 0x38, 0x3A, 0x3B,
            0x42, 0x43, 0x4A, 0x4B, 0x5B, 0x6A, 0x6B, 0x78, 0x7B, 0x88, 0x8A, 0x98, 0x9A, 0xA8, 0xAA,
            0xB8, 0xBA, 0xC8, 0xCA, 0xD8, 0xE8, 0xEA, 0xF8 };
        static const uint8_t CLEARS[] = { 0x00, 0x02, 0x08, 0x09, 0x28, 0x29, 0x40, 0x48, 0x49, 0x58, 0x5A,
            0x5C, 0x60, 0x62, 0x68, 0x69, 0x7A, 0x89, 0xA0, 0xA2, 0xA3, 0xA9, 0xC0, 0xC2, 0xC9, 0xDA,
            0xDB, 0xE0, 0xE9, 0xFA, 0xFB };
        // The instructions that end in InstructionFetch (a GHDL run of every
        // form): read-modify-writes in memory (Q ones too), TSB/TRB, RMB/SMB,
        // BBR/BBS, taken 8-bit and all 16-bit branches (not BSR), CLE, CLI,
        // JMP, MAP, pushes and pulls
        static const uint8_t VIA_FETCH[] = { 0x02, 0x04, 0x06, 0x08, 0x0C, 0x0E, 0x14, 0x16, 0x1C, 0x1E,
            0x26, 0x28, 0x2E, 0x36, 0x3E, 0x44, 0x46, 0x48, 0x4C, 0x4E, 0x54, 0x56, 0x58, 0x5A, 0x5C,
            0x5E, 0x66, 0x68, 0x6C, 0x6E, 0x76, 0x7A, 0x7C, 0x7E, 0xC3, 0xC6, 0xCB, 0xCE, 0xD6, 0xDA,
            0xDB, 0xDE, 0xE3, 0xE6, 0xEB, 0xEE, 0xF4, 0xF6, 0xFA, 0xFB, 0xFC, 0xFE };
        for (uint8_t o : SINGLE) f[o] |= IW_SINGLE;
        for (uint8_t o : CLEARS) f[o] |= IW_CLEARS;
        for (uint8_t o : VIA_FETCH) f[o] |= IW_VIA_FETCH;
        for (int o = 0; o < 256; ++o)
            if ((o & 0x0F) == 0x07 || (o & 0x0F) == 0x0F       // RMB/SMB, BBR/BBS
                || o == 0x80 || o == 0x83 || (o & 0x1F) == 0x13)  // BRA, 16-bit branches
                f[o] |= IW_VIA_FETCH;
    }
};
const InterruptWindowTable IW_TABLE;
}  // namespace

void MOS45GS02::noteInterruptWindow(uint8_t op, bool prefixed) {
    const uint8_t t = IW_TABLE.f[op];
    m_iJustCleared = (m_pAtStart & FLAG_I) && !(m_state.p & FLAG_I);
    if (prefixed || (t & IW_SINGLE)) m_noInterrupt = true;   // a prefix is a single-cycle instruction
    else if (t & IW_CLEARS) m_noInterrupt = false;
    m_endedViaFetch = (t & IW_VIA_FETCH) != 0;
    if (!m_endedViaFetch && (op & 0x1F) == 0x10) {           // taken 8-bit branches
        static const uint8_t flag[4] = { FLAG_N, FLAG_V, FLAG_C, FLAG_Z };
        m_endedViaFetch = ((m_state.p & flag[op >> 6]) != 0) == ((op & 0x20) != 0);
    }
}

int MOS45GS02::interruptCycles() {
    // An IRQ latches (irq_pending) only on a clock with I clear: after CLI,
    // PLP or RTI cleared it, InstructionFetch is a clock too early for it
    // at 40.5 MHz, and the next decode takes it (below, the CPU is waiting
    // on the backlog by then)
    if (m_timing == Timing::Fast)
        return m_endedViaFetch && !(m_iJustCleared && !m_nmiPending) ? 7 : 8;
    // Below 40.5 MHz (GHDL at 1 and 3.5 MHz) only the phi backlog counts:
    // InterruptPushPCL's 7 with SLIEN, and an interrupt taken at a decode
    // has already charged that opcode's cycles (at least 1, as a zero entry
    // measures), charged again when it runs after the RTI
    namespace T = timings45gs02;
    int c = m_slowInterrupts ? 7 : 0;
    if (!m_endedViaFetch && m_bus) {
        const int a = (m_timing == Timing::Slow ? T::SLOW : T::C65)[m_bus->peek8(translate(m_state.pc))];
        c += a ? a : 1;
    }
    return c;
}

void MOS45GS02::triggerIrq() {
    m_state.irqLine = 1;
}
void MOS45GS02::triggerNmi() {
    _ensureLogger();
    if (m_logger) m_logger->debug("NMI triggered: PC=${:04X} A=${:02X} X=${:02X} Y=${:02X} P=${:02X} SP=${:04X}",
                                  m_state.pc, m_state.a, m_state.x, m_state.y, m_state.p, m_state.sp);
    m_state.nmiLine = 1;
}

void MOS45GS02::setHaltLine(bool asserted) {
    m_state.haltLine = asserted ? 1 : 0;
    if (asserted) {
        _ensureLogger();
        if (m_logger) {
            m_logger->debug("[45GS02] CPU halt: setHaltLine(true) at PC=${:04X} cycle={}",
                m_state.pc, m_state.cycles);
        }
    }
}

int MOS45GS02::disassembleOne(IBus* bus, uint32_t addr, char* buf, int bufsz) {
    uint32_t currentAddr = addr;
    bool isQuad = false;
    bool is32BitInd = false;

    const int MAX_PREFIXES = 16;
    int prefixCount = 0;
    while (prefixCount < MAX_PREFIXES) {
        uint8_t op = bus->peek8(currentAddr);
        if (op == 0x42 && bus->peek8(currentAddr + 1) == 0x42 &&
            !isQuadImmediateOpcode(bus->peek8(currentAddr + 2))) {
            isQuad = true;
            currentAddr += 2;
            prefixCount++;
            continue;
        }
        if (op == 0xEA) {
            uint8_t next = bus->peek8(currentAddr + 1);
            if (next == 0x12 || next == 0x32 || next == 0x52 || next == 0x72 ||
                next == 0x92 || next == 0xB2 || next == 0xD2 || next == 0xF2) {
                is32BitInd = true;
                currentAddr++;
                prefixCount++;
                continue;
            }
        }
        break;
    }

    uint8_t op = bus->peek8(currentAddr++);
    const char* prefix = isQuad ? "LDQ" : "LDA";
    const char* s_prefix = isQuad ? "STQ" : "STA";
    const char* adc_pfx = isQuad ? "ADCQ" : "ADC";
    const char* sbc_pfx = isQuad ? "SBCQ" : "SBC";
    const char* cmp_pfx = isQuad ? "CMPQ" : "CMP";
    const char* and_pfx = isQuad ? "ANDQ" : "AND";
    const char* ora_pfx = isQuad ? "ORAQ" : "ORA";
    const char* eor_pfx = isQuad ? "EORQ" : "EOR";
    const char* asl_pfx = isQuad ? "ASLQ" : "ASL";
    const char* lsr_pfx = isQuad ? "LSRQ" : "LSR";
    const char* rol_pfx = isQuad ? "ROLQ" : "ROL";
    const char* ror_pfx = isQuad ? "RORQ" : "ROR";
    const char* bit_pfx = isQuad ? "BITQ" : "BIT";
    const char* inc_pfx = isQuad ? "INQ" : "INC";
    const char* dec_pfx = isQuad ? "DEQ" : "DEC";
    const char* asr_pfx = isQuad ? "ASRQ" : "ASR";
    const char* neg_pfx = isQuad ? "NEGQ" : "NEG";

    switch (op) {
        case 0x00: snprintf(buf, bufsz, "BRK"); return (int)(currentAddr - addr);
        case 0x02: snprintf(buf, bufsz, "CLE"); return (int)(currentAddr - addr);
        case 0x03: snprintf(buf, bufsz, "SEE"); return (int)(currentAddr - addr);
        case 0x0B: snprintf(buf, bufsz, "TSY"); return (int)(currentAddr - addr);
        case 0x2B: snprintf(buf, bufsz, "TYS"); return (int)(currentAddr - addr);
        case 0xAA: snprintf(buf, bufsz, "TAX"); return (int)(currentAddr - addr);
        case 0x8A: snprintf(buf, bufsz, "TXA"); return (int)(currentAddr - addr);
        case 0xA8: snprintf(buf, bufsz, "TAY"); return (int)(currentAddr - addr);
        case 0x98: snprintf(buf, bufsz, "TYA"); return (int)(currentAddr - addr);
        case 0xBA: snprintf(buf, bufsz, "TSX"); return (int)(currentAddr - addr);
        case 0x9A: snprintf(buf, bufsz, "TXS"); return (int)(currentAddr - addr);
        case 0x4B: snprintf(buf, bufsz, "TAZ"); return (int)(currentAddr - addr);
        case 0x6B: snprintf(buf, bufsz, "TZA"); return (int)(currentAddr - addr);
        case 0x5B: snprintf(buf, bufsz, "TAB"); return (int)(currentAddr - addr);
        case 0x7B: snprintf(buf, bufsz, "TBA"); return (int)(currentAddr - addr);
        case 0x18: snprintf(buf, bufsz, "CLC"); return (int)(currentAddr - addr);
        case 0x38: snprintf(buf, bufsz, "SEC"); return (int)(currentAddr - addr);
        case 0x58: snprintf(buf, bufsz, "CLI"); return (int)(currentAddr - addr);
        case 0x78: snprintf(buf, bufsz, "SEI"); return (int)(currentAddr - addr);
        case 0xD8: snprintf(buf, bufsz, "CLD"); return (int)(currentAddr - addr);
        case 0xF8: snprintf(buf, bufsz, "SED"); return (int)(currentAddr - addr);
        case 0xB8: snprintf(buf, bufsz, "CLV"); return (int)(currentAddr - addr);
        case 0x08: snprintf(buf, bufsz, "PHP"); return (int)(currentAddr - addr);
        case 0x28: snprintf(buf, bufsz, "PLP"); return (int)(currentAddr - addr);
        case 0x48: snprintf(buf, bufsz, "PHA"); return (int)(currentAddr - addr);
        case 0x68: snprintf(buf, bufsz, "PLA"); return (int)(currentAddr - addr);
        case 0xDA: snprintf(buf, bufsz, "PHX"); return (int)(currentAddr - addr);
        case 0xFA: snprintf(buf, bufsz, "PLX"); return (int)(currentAddr - addr);
        case 0x5A: snprintf(buf, bufsz, "PHY"); return (int)(currentAddr - addr);
        case 0x7A: snprintf(buf, bufsz, "PLY"); return (int)(currentAddr - addr);
        case 0xDB: snprintf(buf, bufsz, "PHZ"); return (int)(currentAddr - addr);
        case 0xFB: snprintf(buf, bufsz, "PLZ"); return (int)(currentAddr - addr);
        case 0xEA: snprintf(buf, bufsz, "NOP"); return (int)(currentAddr - addr);

        case 0x88: snprintf(buf, bufsz, "DEY"); return (int)(currentAddr - addr);
        case 0xC8: snprintf(buf, bufsz, "INY"); return (int)(currentAddr - addr);
        case 0xCA: snprintf(buf, bufsz, "DEX"); return (int)(currentAddr - addr);
        case 0xE8: snprintf(buf, bufsz, "INX"); return (int)(currentAddr - addr);
        
        case 0x07: case 0x17: case 0x27: case 0x37: case 0x47: case 0x57: case 0x67: case 0x77:
            snprintf(buf, bufsz, "RMB%d $%02X", (op >> 4), bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x87: case 0x97: case 0xA7: case 0xB7: case 0xC7: case 0xD7: case 0xE7: case 0xF7:
            snprintf(buf, bufsz, "SMB%d $%02X", ((op - 0x87) >> 4), bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x0F: case 0x1F: case 0x2F: case 0x3F: case 0x4F: case 0x5F: case 0x6F: case 0x7F:
            snprintf(buf, bufsz, "BBR%d $%02X,$%04X", (op >> 4), bus->peek8(currentAddr), (uint16_t)(currentAddr + 2 + (int8_t)bus->peek8(currentAddr+1))); return (int)(currentAddr + 2 - addr);
        case 0x8F: case 0x9F: case 0xAF: case 0xBF: case 0xCF: case 0xDF: case 0xEF: case 0xFF:
            snprintf(buf, bufsz, "BBS%d $%02X,$%04X", ((op - 0x8F) >> 4), bus->peek8(currentAddr), (uint16_t)(currentAddr + 2 + (int8_t)bus->peek8(currentAddr+1))); return (int)(currentAddr + 2 - addr);
        
        case 0xA9:
            snprintf(buf, bufsz, "LDA #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xAD: snprintf(buf, bufsz, "%s $%04X", prefix, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xBD: snprintf(buf, bufsz, "LDA $%04X,X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xB9: snprintf(buf, bufsz, "LDA $%04X,Y", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xA5: snprintf(buf, bufsz, "%s $%02X", prefix, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xB5: snprintf(buf, bufsz, "%s $%02X,X", prefix, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xE2: snprintf(buf, bufsz, "LDA ($%02X,SP),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xA1: snprintf(buf, bufsz, "LDA ($%02X,X)", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xB1: snprintf(buf, bufsz, "LDA ($%02X),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xB2: 
            if (is32BitInd) snprintf(buf, bufsz, "%s [$%02X],Z", prefix, bus->peek8(currentAddr));
            else snprintf(buf, bufsz, "%s ($%02X),Z", prefix, bus->peek8(currentAddr));
            return (int)(currentAddr + 1 - addr);
        
        case 0x8D: snprintf(buf, bufsz, "%s $%04X", s_prefix, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x9D: snprintf(buf, bufsz, "STA $%04X,X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x99: snprintf(buf, bufsz, "STA $%04X,Y", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x85: snprintf(buf, bufsz, "%s $%02X", s_prefix, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x95: snprintf(buf, bufsz, "%s $%02X,X", s_prefix, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x82: snprintf(buf, bufsz, "STA ($%02X,SP),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x81: snprintf(buf, bufsz, "STA ($%02X,X)", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x91: snprintf(buf, bufsz, "STA ($%02X),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x92:
            if (is32BitInd) snprintf(buf, bufsz, "%s [$%02X],Z", s_prefix, bus->peek8(currentAddr));
            else snprintf(buf, bufsz, "%s ($%02X),Z", s_prefix, bus->peek8(currentAddr));
            return (int)(currentAddr + 1 - addr);

        case 0x69:
            snprintf(buf, bufsz, "ADC #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x6D: snprintf(buf, bufsz, "%s $%04X", adc_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x7D: snprintf(buf, bufsz, "%s $%04X,X", adc_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x79: snprintf(buf, bufsz, "%s $%04X,Y", adc_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x65: snprintf(buf, bufsz, "%s $%02X", adc_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x75: snprintf(buf, bufsz, "%s $%02X,X", adc_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x61: snprintf(buf, bufsz, "ADC ($%02X,X)", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x71: snprintf(buf, bufsz, "ADC ($%02X),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x72: 
            if (is32BitInd) snprintf(buf, bufsz, "%s [$%02X],Z", adc_pfx, bus->peek8(currentAddr));
            else snprintf(buf, bufsz, "%s ($%02X),Z", adc_pfx, bus->peek8(currentAddr));
            return (int)(currentAddr + 1 - addr);

        case 0xE9:
            snprintf(buf, bufsz, "SBC #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xED: snprintf(buf, bufsz, "%s $%04X", sbc_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xFD: snprintf(buf, bufsz, "%s $%04X,X", sbc_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xF9: snprintf(buf, bufsz, "%s $%04X,Y", sbc_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xE5: snprintf(buf, bufsz, "%s $%02X", sbc_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xF5: snprintf(buf, bufsz, "%s $%02X,X", sbc_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xE1: snprintf(buf, bufsz, "SBC ($%02X,X)", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xF1: snprintf(buf, bufsz, "SBC ($%02X),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xF2:
            if (is32BitInd) snprintf(buf, bufsz, "%s [$%02X],Z", sbc_pfx, bus->peek8(currentAddr));
            else snprintf(buf, bufsz, "%s ($%02X),Z", sbc_pfx, bus->peek8(currentAddr));
            return (int)(currentAddr + 1 - addr);

        case 0xC9:
            snprintf(buf, bufsz, "CMP #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xCD: snprintf(buf, bufsz, "%s $%04X", cmp_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xDD: snprintf(buf, bufsz, "%s $%04X,X", cmp_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xD9: snprintf(buf, bufsz, "%s $%04X,Y", cmp_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xC5: snprintf(buf, bufsz, "%s $%02X", cmp_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xD5: snprintf(buf, bufsz, "%s $%02X,X", cmp_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xC1: snprintf(buf, bufsz, "CMP ($%02X,X)", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xD1: snprintf(buf, bufsz, "CMP ($%02X),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xD2:
            if (is32BitInd) snprintf(buf, bufsz, "%s [$%02X],Z", cmp_pfx, bus->peek8(currentAddr));
            else snprintf(buf, bufsz, "%s ($%02X),Z", cmp_pfx, bus->peek8(currentAddr));
            return (int)(currentAddr + 1 - addr);

        case 0x29:
            snprintf(buf, bufsz, "AND #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x2D: snprintf(buf, bufsz, "%s $%04X", and_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x3D: snprintf(buf, bufsz, "%s $%04X,X", and_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x39: snprintf(buf, bufsz, "%s $%04X,Y", and_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x25: snprintf(buf, bufsz, "%s $%02X", and_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x35: snprintf(buf, bufsz, "%s $%02X,X", and_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x21: snprintf(buf, bufsz, "AND ($%02X,X)", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x31: snprintf(buf, bufsz, "AND ($%02X),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x32:
            if (is32BitInd) snprintf(buf, bufsz, "%s [$%02X],Z", and_pfx, bus->peek8(currentAddr));
            else snprintf(buf, bufsz, "%s ($%02X),Z", and_pfx, bus->peek8(currentAddr));
            return (int)(currentAddr + 1 - addr);

        case 0x09:
            snprintf(buf, bufsz, "ORA #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x0D: snprintf(buf, bufsz, "%s $%04X", ora_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x1D: snprintf(buf, bufsz, "%s $%04X,X", ora_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x19: snprintf(buf, bufsz, "%s $%04X,Y", ora_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x05: snprintf(buf, bufsz, "%s $%02X", ora_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x15: snprintf(buf, bufsz, "%s $%02X,X", ora_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x01: snprintf(buf, bufsz, "ORA ($%02X,X)", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x11: snprintf(buf, bufsz, "ORA ($%02X),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x12:
            if (is32BitInd) snprintf(buf, bufsz, "%s [$%02X],Z", ora_pfx, bus->peek8(currentAddr));
            else snprintf(buf, bufsz, "%s ($%02X),Z", ora_pfx, bus->peek8(currentAddr));
            return (int)(currentAddr + 1 - addr);

        case 0x49:
            snprintf(buf, bufsz, "EOR #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x4D: snprintf(buf, bufsz, "%s $%04X", eor_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x5D: snprintf(buf, bufsz, "%s $%04X,X", eor_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x59: snprintf(buf, bufsz, "%s $%04X,Y", eor_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x45: snprintf(buf, bufsz, "%s $%02X", eor_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x55: snprintf(buf, bufsz, "%s $%02X,X", eor_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x41: snprintf(buf, bufsz, "EOR ($%02X,X)", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x51: snprintf(buf, bufsz, "EOR ($%02X),Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x52:
            if (is32BitInd) snprintf(buf, bufsz, "%s [$%02X],Z", eor_pfx, bus->peek8(currentAddr));
            else snprintf(buf, bufsz, "%s ($%02X),Z", eor_pfx, bus->peek8(currentAddr));
            return (int)(currentAddr + 1 - addr);

        case 0x0A: snprintf(buf, bufsz, "%s A", asl_pfx); return (int)(currentAddr - addr);
        case 0x0E: snprintf(buf, bufsz, "%s $%04X", asl_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x1E: snprintf(buf, bufsz, "%s $%04X,X", asl_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x06: snprintf(buf, bufsz, "%s $%02X", asl_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x16: snprintf(buf, bufsz, "%s $%02X,X", asl_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);

        case 0x4A: snprintf(buf, bufsz, "%s A", lsr_pfx); return (int)(currentAddr - addr);
        case 0x4E: snprintf(buf, bufsz, "%s $%04X", lsr_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x5E: snprintf(buf, bufsz, "%s $%04X,X", lsr_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x46: snprintf(buf, bufsz, "%s $%02X", lsr_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x56: snprintf(buf, bufsz, "%s $%02X,X", lsr_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);

        case 0x2A: snprintf(buf, bufsz, "%s A", rol_pfx); return (int)(currentAddr - addr);
        case 0x2E: snprintf(buf, bufsz, "%s $%04X", rol_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x3E: snprintf(buf, bufsz, "%s $%04X,X", rol_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x26: snprintf(buf, bufsz, "%s $%02X", rol_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x36: snprintf(buf, bufsz, "%s $%02X,X", rol_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);

        case 0x6A: snprintf(buf, bufsz, "%s A", ror_pfx); return (int)(currentAddr - addr);
        case 0x6E: snprintf(buf, bufsz, "%s $%04X", ror_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x7E: snprintf(buf, bufsz, "%s $%04X,X", ror_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x66: snprintf(buf, bufsz, "%s $%02X", ror_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x76: snprintf(buf, bufsz, "%s $%02X,X", ror_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);

        case 0x04: snprintf(buf, bufsz, "TSB $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x0C: snprintf(buf, bufsz, "TSB $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x14: snprintf(buf, bufsz, "TRB $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x1C: snprintf(buf, bufsz, "TRB $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x43: snprintf(buf, bufsz, "%s A", asr_pfx); return (int)(currentAddr - addr);
        case 0x44: snprintf(buf, bufsz, "%s $%02X", asr_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x54: snprintf(buf, bufsz, "%s $%02X,X", asr_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);

        // LDX
        case 0xA2: snprintf(buf, bufsz, "LDX #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xAE: snprintf(buf, bufsz, "LDX $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xBE: snprintf(buf, bufsz, "LDX $%04X,Y", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xA6: snprintf(buf, bufsz, "LDX $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xB6: snprintf(buf, bufsz, "LDX $%02X,Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);

        // LDY
        case 0xA0: snprintf(buf, bufsz, "LDY #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xAC: snprintf(buf, bufsz, "LDY $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xBC: snprintf(buf, bufsz, "LDY $%04X,X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xA4: snprintf(buf, bufsz, "LDY $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xB4: snprintf(buf, bufsz, "LDY $%02X,X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);

        // LDZ
        case 0xA3: snprintf(buf, bufsz, "LDZ #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xAB: snprintf(buf, bufsz, "LDZ $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xBB: snprintf(buf, bufsz, "LDZ $%04X,X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);

        // STX, STY, STZ
        case 0x8E: snprintf(buf, bufsz, "STX $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x86: snprintf(buf, bufsz, "STX $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x96: snprintf(buf, bufsz, "STX $%02X,Y", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x9B: snprintf(buf, bufsz, "STX $%04X,Y", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x8B: snprintf(buf, bufsz, "STY $%04X,X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x8C: snprintf(buf, bufsz, "STY $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x84: snprintf(buf, bufsz, "STY $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x94: snprintf(buf, bufsz, "STY $%02X,X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x9C: snprintf(buf, bufsz, "STZ $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x64: snprintf(buf, bufsz, "STZ $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x74: snprintf(buf, bufsz, "STZ $%02X,X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x9E: snprintf(buf, bufsz, "STZ $%04X,X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);

        case 0xE0: snprintf(buf, bufsz, "CPX #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xEC: snprintf(buf, bufsz, "CPX $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xE4: snprintf(buf, bufsz, "CPX $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xC0: snprintf(buf, bufsz, "CPY #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xCC: snprintf(buf, bufsz, "CPY $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xC4: snprintf(buf, bufsz, "CPY $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xC2: snprintf(buf, bufsz, "CPZ #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xD4: snprintf(buf, bufsz, "CPZ $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xDC: snprintf(buf, bufsz, "CPZ $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);

        case 0xE3: snprintf(buf, bufsz, "INW $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xC3: snprintf(buf, bufsz, "DEW $%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xEE: snprintf(buf, bufsz, "%s $%04X", inc_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xFE: snprintf(buf, bufsz, "%s $%04X,X", inc_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xE6: snprintf(buf, bufsz, "%s $%02X", inc_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xF6: snprintf(buf, bufsz, "%s $%02X,X", inc_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xCE: snprintf(buf, bufsz, "%s $%04X", dec_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xDE: snprintf(buf, bufsz, "%s $%04X,X", dec_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xC6: snprintf(buf, bufsz, "%s $%02X", dec_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0xD6: snprintf(buf, bufsz, "%s $%02X,X", dec_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);

        case 0x1B: snprintf(buf, bufsz, "INZ"); return (int)(currentAddr - addr);
        case 0x3B: snprintf(buf, bufsz, "DEZ"); return (int)(currentAddr - addr);

        case 0x1A: snprintf(buf, bufsz, "%s A", inc_pfx); return (int)(currentAddr - addr);
        case 0x3A: snprintf(buf, bufsz, "%s A", dec_pfx); return (int)(currentAddr - addr);

        case 0x20: snprintf(buf, bufsz, "JSR $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x22: snprintf(buf, bufsz, "JSR ($%04X)", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x23: snprintf(buf, bufsz, "JSR ($%04X,X)", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x4C: snprintf(buf, bufsz, "JMP $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x6C: snprintf(buf, bufsz, "JMP ($%04X)", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x60: snprintf(buf, bufsz, "RTS"); return (int)(currentAddr - addr);
        case 0x40: snprintf(buf, bufsz, "RTI"); return (int)(currentAddr - addr);

        case 0x63: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "BSR $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }
        case 0x62: snprintf(buf, bufsz, "RTN #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);

        case 0x80: snprintf(buf, bufsz, "BRA $%04X", (uint16_t)(currentAddr + 1 + (int8_t)bus->peek8(currentAddr))); return (int)(currentAddr + 1 - addr);
        case 0xF0: snprintf(buf, bufsz, "BEQ $%04X", (uint16_t)(currentAddr + 1 + (int8_t)bus->peek8(currentAddr))); return (int)(currentAddr + 1 - addr);
        case 0xD0: snprintf(buf, bufsz, "BNE $%04X", (uint16_t)(currentAddr + 1 + (int8_t)bus->peek8(currentAddr))); return (int)(currentAddr + 1 - addr);
        case 0xB0: snprintf(buf, bufsz, "BCS $%04X", (uint16_t)(currentAddr + 1 + (int8_t)bus->peek8(currentAddr))); return (int)(currentAddr + 1 - addr);
        case 0x90: snprintf(buf, bufsz, "BCC $%04X", (uint16_t)(currentAddr + 1 + (int8_t)bus->peek8(currentAddr))); return (int)(currentAddr + 1 - addr);
        case 0x10: snprintf(buf, bufsz, "BPL $%04X", (uint16_t)(currentAddr + 1 + (int8_t)bus->peek8(currentAddr))); return (int)(currentAddr + 1 - addr);
        case 0x30: snprintf(buf, bufsz, "BMI $%04X", (uint16_t)(currentAddr + 1 + (int8_t)bus->peek8(currentAddr))); return (int)(currentAddr + 1 - addr);
        case 0x50: snprintf(buf, bufsz, "BVC $%04X", (uint16_t)(currentAddr + 1 + (int8_t)bus->peek8(currentAddr))); return (int)(currentAddr + 1 - addr);
        case 0x70: snprintf(buf, bufsz, "BVS $%04X", (uint16_t)(currentAddr + 1 + (int8_t)bus->peek8(currentAddr))); return (int)(currentAddr + 1 - addr);

        case 0x42: snprintf(buf, bufsz, "%s", neg_pfx); return (int)(currentAddr - addr);
        case 0x5C: snprintf(buf, bufsz, "MAP"); return (int)(currentAddr - addr);
        case 0x7C: snprintf(buf, bufsz, "JMP ($%04X,X)", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);

        case 0x89: snprintf(buf, bufsz, "BIT #$%02X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x24: snprintf(buf, bufsz, "%s $%02X", bit_pfx, bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x2C: snprintf(buf, bufsz, "%s $%04X", bit_pfx, bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0x34: snprintf(buf, bufsz, "BIT $%02X,X", bus->peek8(currentAddr)); return (int)(currentAddr + 1 - addr);
        case 0x3C: snprintf(buf, bufsz, "BIT $%04X,X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);

        case 0x83: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "LBRA $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }
        case 0xD3: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "LBNE $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }
        case 0xF3: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "LBEQ $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }
        case 0x93: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "LBCC $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }
        case 0xB3: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "LBCS $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }
        case 0x13: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "LBPL $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }
        case 0x33: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "LBMI $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }
        case 0x53: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "LBVC $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }
        case 0x73: { int16_t r=(int16_t)bus->peek8(currentAddr)|((int16_t)bus->peek8(currentAddr+1)<<8); snprintf(buf, bufsz, "LBVS $%04X", (uint16_t)(currentAddr + 2 + r)); return (int)(currentAddr + 2 - addr); }

        case 0xF4: snprintf(buf, bufsz, "PHW #$%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xFC: snprintf(buf, bufsz, "PHW $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);

        case 0xCB: snprintf(buf, bufsz, "ASW $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);
        case 0xEB: snprintf(buf, bufsz, "ROW $%04X", bus->peek8(currentAddr)|(bus->peek8(currentAddr+1)<<8)); return (int)(currentAddr + 2 - addr);

        default: snprintf(buf, bufsz, "??? ($%02X)", op); return (int)(currentAddr - addr);
    }
}

static StackOp stackOp45(uint8_t op) {
    switch (op) {
        case 0x48: return StackOp::PUSH_A;   // PHA
        case 0xDA: return StackOp::PUSH_X;   // PHX
        case 0x5A: return StackOp::PUSH_Y;   // PHY
        case 0xDB: return StackOp::PUSH_Z;   // PHZ
        case 0x08: return StackOp::PUSH_P;   // PHP
        case 0x68: case 0xFA: case 0x7A: case 0xFB: case 0x28:
            return StackOp::PULL;            // PLA PLX PLY PLZ PLP
        case 0x00: return StackOp::BRK;
        default:   return StackOp::NONE;
    }
}

/** Instruction length of each unprefixed opcode, taken once from disassembleOne(). */
static const uint8_t* opcodeLengths45() {
    static uint8_t lengths[256];
    static bool built = false;
    if (!built) {
        MOS45GS02 cpu;
        char buf[64];
        for (int op = 0; op < 256; op++) {
            const uint8_t bytes[4] = { (uint8_t)op, 0, 0, 0 };
            ByteWindowBus win(0x1000, bytes, 4);
            lengths[op] = (uint8_t)cpu.disassembleOne(&win, 0x1000, buf, sizeof(buf));
        }
        built = true;
    }
    return lengths;
}

/** Number of prefix bytes ($42 $42 quad, $EA 32-bit indirect) before the opcode. */
static int prefixBytes45(IBus* bus, uint32_t addr) {
    uint32_t cur = addr;
    for (int n = 0; n < 16; n++) {
        uint8_t op = bus->peek8(cur);
        if (op == 0x42 && bus->peek8(cur + 1) == 0x42) { cur += 2; continue; }
        if (op == 0xEA) {
            uint8_t next = bus->peek8(cur + 1);
            if (next == 0x12 || next == 0x32 || next == 0x52 || next == 0x72 ||
                next == 0x92 || next == 0xB2 || next == 0xD2 || next == 0xF2) { cur++; continue; }
        }
        break;
    }
    return (int)(cur - addr);
}

// Each opcode's class for the debugger (call/return/branch, stack effect)
// and length, worked out once: the decode runs on every instruction while a
// debugger is attached
namespace {
// Where decodeEntry finds a branch/call/jump target, as disassembleOne() prints it
enum class Target45 : uint8_t { None, Rel8, BbRel8, Rel16, Abs };
struct OpInfo45 {
    uint8_t  len;
    bool     isCall, isReturn, isBranch;
    StackOp  stackOp;
    Target45 target;
};
struct OpTable45 {
    OpInfo45 op[256];
    OpTable45() {
        const uint8_t* lengths = opcodeLengths45();
        for (int i = 0; i < 256; i++) {
            const uint8_t o = (uint8_t)i;
            op[i].len      = lengths[i];
            op[i].isCall   = (o == 0x20 || o == 0x63 || o == 0x22 || o == 0x23);
            op[i].isReturn = (o == 0x60 || o == 0x40 || o == 0x62);
            op[i].isBranch = ((o & 0x1F) == 0x10 || o == 0x80 || o == 0x83 || (o & 0x1F) == 0x13 || (o & 0x0F) == 0x0F);
            op[i].stackOp  = stackOp45(o);
            if ((o & 0x0F) == 0x0F)                                    op[i].target = Target45::BbRel8;  // BBR/BBS zp,rel8
            else if ((o & 0x1F) == 0x10 || o == 0x80)                  op[i].target = Target45::Rel8;    // 8-bit branches
            else if ((o & 0x1F) == 0x13 || o == 0x83 || o == 0x63)     op[i].target = Target45::Rel16;   // 16-bit branches, BSR
            else if (o == 0x20 || o == 0x22 || o == 0x23 || o == 0x4C || o == 0x6C)
                                                                       op[i].target = Target45::Abs;     // JSR/JMP abs and indirect pointers
            else                                                       op[i].target = Target45::None;
        }
    }
};
const OpTable45& opTable45() { static const OpTable45 t; return t; }
} // namespace

static void classify45(DisasmEntry* e, const OpInfo45& info) {
    e->isCall    = info.isCall;
    e->isReturn  = info.isReturn;
    e->isBranch  = info.isBranch;
    e->isIllegal = false;
    e->stackOp   = info.stackOp;
}

int MOS45GS02::decodeEntry(IBus* bus, uint32_t addr, void* entryOut) {
    DisasmEntry* e = (DisasmEntry*)entryOut;
    // The CPU's own bus: plain RAM and ROM pages come from the fast-read table
    // (the MAP unit keeps it equal to its read path, #480), not through a
    // full peek; the CPU port ($00/$01) and every other page peek as before.
    // An instruction inside one such page is copied in one go (raw[] holds
    // MAX_RAW bytes; those past its length are unused): the debugger decodes
    // every instruction.
    const uint8_t* const* fast = (bus == m_bus) ? m_fastPages : nullptr;
    const uint8_t* page = (fast && addr > 1 && addr < 0x10000) ? fast[addr >> 8] : nullptr;
    const bool inPage = page && (addr & 0xFF) <= 0x100 - DisasmEntry::MAX_RAW;
    auto peek = [&](uint32_t a) -> uint8_t {
        if (fast && a > 1 && a < 0x10000)
            if (const uint8_t* p = fast[a >> 8]) return p[a & 0xFF];
        return bus->peek8(a);
    };
    if (inPage) std::memcpy(e->raw, page + (addr & 0xFF), DisasmEntry::MAX_RAW);
    else e->raw[0] = peek(addr);
    const uint8_t op = e->raw[0];
    // Prefixed instructions ($42 $42 quad, $EA 32-bit indirect) are rare: take
    // the full path for them
    if ((op == 0x42 || op == 0xEA) && prefixBytes45(bus, addr) > 0) {
        e->rawLen = 0;
        return disassembleEntry(bus, addr, entryOut);
    }

    static const OpTable45& ops = opTable45();
    const OpInfo45& info = ops.op[op];
    e->addr = addr;
    e->bytes = info.len;
    e->mnemonic.clear();
    e->operands.clear();
    e->complete.clear();
    classify45(e, info);

    // Read the instruction bytes once; the debugger's trace reuses them
    const uint8_t* b = e->raw;
    if (!inPage)
        for (int i = 1; i < e->bytes && i < DisasmEntry::MAX_RAW; i++) e->raw[i] = peek(addr + i);
    e->rawLen = (uint8_t)(e->bytes < DisasmEntry::MAX_RAW ? e->bytes : DisasmEntry::MAX_RAW);

    // Every form worked out and one picked, without a branch on the opcode
    const uint16_t word = (uint16_t)(b[1] | (b[2] << 8));
    const uint32_t targets[5] = {
        0,                                         // None
        (uint16_t)(addr + 2 + (int8_t)b[1]),       // Rel8
        (uint16_t)(addr + 3 + (int8_t)b[2]),       // BbRel8
        (uint16_t)(addr + 3 + (int16_t)word),      // Rel16
        word,                                      // Abs
    };
    e->targetAddr = targets[(int)info.target];
    return e->bytes;
}

int MOS45GS02::disassembleEntry(IBus* bus, uint32_t addr, void* entryOut) {
    DisasmEntry* e = (DisasmEntry*)entryOut;
    e->addr = addr;
    char s_buf[128];
    e->bytes = disassembleOne(bus, addr, s_buf, sizeof(s_buf));
    e->complete = s_buf;

    // Split "MNEM operands"
    const char* sp = strchr(s_buf, ' ');
    if (sp) {
        e->mnemonic.assign(s_buf, sp - s_buf);
        while (*sp == ' ') ++sp;
        e->operands = sp;
    } else {
        e->mnemonic = s_buf;
        e->operands.clear();
    }

    uint8_t op = bus->peek8(addr + prefixBytes45(bus, addr));
    classify45(e, opTable45().op[op]);

    bool isJump = (op == 0x4C || op == 0x6C);
    if (e->isCall || e->isBranch || isJump) {
        const char* lastDol = strrchr(s_buf, '$');
        e->targetAddr = lastDol ? (uint32_t)strtoul(lastDol + 1, nullptr, 16) : 0;
    } else {
        e->targetAddr = 0;
    }

    return e->bytes;
}

bool MOS45GS02::snapshotRegs(CpuRegSnapshot& out) const {
    out.a = m_state.a; out.x = m_state.x; out.y = m_state.y; out.z = m_state.z;
    out.b = m_state.b; out.p = m_state.p; out.sp = m_state.sp;
    return true;
}

void MOS45GS02::saveState(uint8_t* buf) const { memcpy(buf, &m_state, sizeof(m_state)); }
void MOS45GS02::loadState(const uint8_t* buf) { memcpy(&m_state, buf, sizeof(m_state)); invalidateFastPages(); }
int MOS45GS02::isCallAt(IBus* bus, uint32_t addr) { uint8_t op = bus->peek8(addr); return (op == 0x20 || op == 0x22 || op == 0x23) ? 3 : 0; }
bool MOS45GS02::isReturnAt(IBus* bus, uint32_t addr) { uint8_t op = bus->peek8(addr); return op == 0x60 || op == 0x40 || op == 0x62; }
bool MOS45GS02::isProgramEnd(IBus* bus) {
    // Never treat hypervisor mode as program end — the hypervisor runs
    // continuously and manages its own control flow.
    if (m_state.hypervisor) return false;

    // haltLine is set by step() when the bus requests halt (e.g. ExitTrap).
    if (m_state.haltLine) {
        _ensureLogger();
        if (m_logger) {
            m_logger->debug("[45GS02] isProgramEnd detected haltLine at PC=${:04X} cycle={}",
                m_state.pc, m_state.cycles);
        }
        return true;
    }

    // Check for RTS/RTI/RTN on empty stack (SP at initial value)
    // Skip this check if IRQ vector is set (full machine with ROM, not a test program).
    if (m_state.sp == 0x01FF && bus) {
        uint16_t irqVec = bus->peek8(0xFFFE) | ((uint16_t)bus->peek8(0xFFFF) << 8);
        if (irqVec == 0x0000 || irqVec == 0xFFFF) {
            uint8_t op = bus->peek8(m_state.pc);
            if (op == 0x60 || op == 0x40 || op == 0x62) return true;
        }
    }

    // Check for BRK with no valid IRQ handler (uninitialized vector)
    // NOTE: On MEGA65, BRK is used extensively in boot/IRQ handlers for synchronization.
    // The 45GS02 (MEGA65 CPU) should not treat BRK as program end since it's normal
    // operation during hardware initialization. The check is only useful for simple
    // test programs that don't have proper IRQ handlers set up.

    // Check for JMP * (infinite loop at current PC)
    if (bus) {
        uint32_t addr = m_state.pc;
        // Skip prefixes (with iteration limit to prevent infinite loops)
        const int MAX_PREFIXES = 16;
        int prefixCount = 0;
        while (prefixCount < MAX_PREFIXES) {
            uint8_t op = bus->peek8(addr);
            if (op == 0x42 && bus->peek8(addr + 1) == 0x42) { addr += 2; prefixCount++; continue; }
            if (op == 0xEA) {
                uint8_t next = bus->peek8(addr + 1);
                if (next == 0x12 || next == 0x32 || next == 0x52 || next == 0x72 ||
                    next == 0x92 || next == 0xB2 || next == 0xD2 || next == 0xF2) {
                    addr++; prefixCount++; continue;
                }
            }
            break;
        }
        uint8_t op = bus->peek8(addr);
        if (op == 0x4C) { // JMP abs
            uint16_t target = bus->peek8(addr + 1) | (bus->peek8(addr + 2) << 8);
            if (target == m_state.pc) {
                _ensureLogger();
                if (m_logger) {
                    m_logger->debug("[45GS02] isProgramEnd: JMP infinite loop detected at PC=${:04X}",
                        m_state.pc);
                }
                return true;
            }
        }
    }

    return false;
}
int MOS45GS02::writeCallHarness(IBus* bus, uint32_t scratch, uint32_t routineAddr) {
    bus->write8(scratch, 0x20); bus->write8(scratch+1, routineAddr&0xFF); bus->write8(scratch+2, routineAddr>>8); bus->write8(scratch+3, 0x00); return 4;
}

// ---------------------------------------------------------------------------
// Flat 32-bit JMP/JSR/RTS (gs4510.vhdl Flat32Got2ndArgument .. Flat32Dispatch)
// ---------------------------------------------------------------------------

// reg_addr after an instruction of the main decode (gs4510.vhdl). The helpers
// leave the operand's address there; this applies the states that leave
// something else. Per opcode, from the VHDL's mode_lut (4502 half):
//   I  implied, accumulator, immediate: no Cycle2, reg_addr unchanged
//   E  the operand's address (Cycle2/Cycle3, the vector reads)
//   Z  ($nn),Z / [$nn],Z: the pointer + Z (+ 0 for a NEG NEG instruction but LDA)
//   L  8-bit relative, BBR/BBS, PHW #: Cycle2's first operand byte in the low
//      half (operandLow, as the instruction reads it)
//   W  16-bit relative: the 16-bit offset (set as it is read)
//   J  JMP/JSR ($nnnn) / ($nnnn,X): the target (JumpDereference3)
// JMP/JSR/BSR absolute leave the target (BSR: CallSubroutine's sum); INW, DEW,
// ASW and ROW count to the high byte (WordOpWriteLow).
void MOS45GS02::finishRegAddr(uint8_t op, uint16_t before, bool isQuad, uint8_t zBefore) {
    static const char MODES[] =
        "IEIIEEEEIIIIEEELLEZWEEEEIEIIEEEL"
        "EEJJEEEEIIIIEEELLEZWEEEEIEIIEEEL"
        "IEIIEEEEIIIIEEELLEZWEEEEIEIIIEEL"
        "IEIEEEEEIIIIJEELLEZWEEEEIEIIJEEL"
        "LEEWEEEEIIIEEEELLEZWEEEEIEIEEEEL"
        "IEIIEEEEIIIEEEELLEZWEEEEIEIEEEEL"
        "IEIEEEEEIIIEEEELLEZWEEEEIEIIEEEL"
        "IEEEEEEEIIIEEEELLEZWLEEEIEIIEEEL";
    switch (MODES[op]) {
        case 'I': m_regAddr = before; break;
        case 'Z': m_regAddr = (uint16_t)(m_indPtr + ((isQuad && op != 0xB2) ? 0 : zBefore)); break;
        case 'L': case 'W': break;           // set as the operand was read
        case 'J': m_regAddr = m_state.pc; break;
        default:
            if (op == 0x20 || op == 0x4C || op == 0x63) m_regAddr = m_state.pc;
            else if (op == 0xC3 || op == 0xE3 || op == 0xCB || op == 0xEB) m_regAddr++;
            break;
    }
}

int MOS45GS02::flat32Jump(uint8_t op) {
    uint32_t a32;
    int extra;
    const uint16_t lo = read8(m_state.pc++);
    const uint16_t hi = read8(m_state.pc++);
    uint16_t ptr = (uint16_t)((hi << 8) | lo);
    // reg_addr: Cycle2 puts the first operand byte in its low half; ($nnnn)
    // then counts it through the four reads (Flat32Dereference0-3), and
    // ($nnnn,X) through three from the scaled address
    m_regAddr = (uint16_t)((m_regAddr & 0xFF00) | lo);
    if (op == 0x4C || op == 0x20) {
        // Absolute: the operand is the 32-bit address, LSB first
        uint32_t b2 = read8(m_state.pc++);
        uint32_t b3 = read8(m_state.pc++);
        a32 = ptr | (b2 << 16) | (b3 << 24);
        extra = 4;
    } else {
        // The dereference latches each byte one read late (real MEGA65,
        // issue #9): the address's low byte is what the bus read before, the
        // byte after the instruction (Flat32Got2ndArgument's PC fetch).
        // ($nnnn) then takes bytes 1-3 from $nnnn+1..+3 (Flat32Dereference0-4);
        // ($nnnn,X) scales X by 4 (reg_addr(15 downto 2) <= ($nnnn >> 2) + X),
        // enters at Flat32Dereference1 and takes them from the address +0..+2
        if (op == 0x23) {
            ptr = (uint16_t)(((((ptr >> 2) + m_state.x) & 0x3FFF) << 2) | (ptr & 3));
            a32 = (uint32_t)read8(m_state.pc) | ((uint32_t)read8(ptr) << 8) |
                  ((uint32_t)read8((uint16_t)(ptr + 1)) << 16) | ((uint32_t)read8((uint16_t)(ptr + 2)) << 24);
            m_regAddr = (uint16_t)(ptr + 3);
        } else {
            m_regAddr = (uint16_t)(ptr + 4);
            a32 = (uint32_t)read8(m_state.pc) | ((uint32_t)read8((uint16_t)(ptr + 1)) << 8) |
                  ((uint32_t)read8((uint16_t)(ptr + 2)) << 16) | ((uint32_t)read8((uint16_t)(ptr + 3)) << 24);
        }
        extra = 6;
    }
    // Only JSR absolute saves a return address (Flat32Byte4 -> SaveAddress;
    // the indirect forms go straight to Flat32Translate): the page number of
    // the last far jump and the low 14 bits of the PC, most significant byte
    // pushed first, so a far RTS pulls it LSB first. The PC is one past the
    // next instruction (Flat32Byte4's pc_inc; a real MEGA65 pushes $2511 for
    // a JSR whose next instruction is at $2510, issue #9). The first push,
    // the top byte, is never written: SP moves past it, and the stack keeps
    // what was there (the memory process has no write data for
    // Flat32SaveAddress; a real MEGA65 leaves a byte put there by PHA/PLA)
    if (op == 0x20) {
        uint32_t save = (m_flat32.pageNumber << 14) | ((uint16_t)(m_state.pc + 1) & 0x3FFF);
        m_state.sp = (m_state.p & FLAG_E) ? (uint16_t)((m_state.sp & 0xFF00) | (uint8_t)(m_state.sp - 1))
                                          : (uint16_t)(m_state.sp - 1);
        push8((uint8_t)(save >> 16));
        push8((uint8_t)(save >> 8));
        push8((uint8_t)save);
        extra += 4;
    }
    flat32Dispatch(a32);
    return extra;
}

int MOS45GS02::flat32Return() {
    // Flat32RTS: the address from SP + 1 on, as one 16-bit address (no wrap
    // in the stack page, even with E set); SP adds 4, and SPH carries only
    // with E clear. Each byte is latched one read late (real MEGA65, issue
    // #9): the low byte is the second byte after the $60 (the PC fetch
    // before the dereference), bytes 1-3 come from SP + 2..4
    const uint16_t at = (uint16_t)(m_state.sp + 1);
    m_regAddr = (uint16_t)(at + 4);          // counted through Flat32Dereference0-3
    uint32_t a32 = read8((uint16_t)(m_state.pc + 1));
    for (int i = 1; i < 4; i++) a32 |= (uint32_t)read8((uint16_t)(at + i)) << (8 * i);
    const uint8_t spl = (uint8_t)m_state.sp;
    uint16_t sph = m_state.sp & 0xFF00;
    if (!(m_state.p & FLAG_E) && spl >= 0xFC) sph = (uint16_t)(sph + 0x100);
    m_state.sp = (uint16_t)(sph | (uint8_t)(spl + 4));
    flat32Dispatch(a32);
    return 6;
}

bool MOS45GS02::flat32Dispatch(uint32_t a32) {
    // Flat32Translate: remember the page for a far RTS; bit 31 = virtual
    m_flat32.pageNumber = (a32 >> 14) & 0x3FFFF;
    if (a32 & 0x80000000u) {
        const uint16_t logical = (uint16_t)((a32 >> 14) & 0xFFFF);
        int hit = -1;
        for (int i = 0; i < 4 && hit < 0; i++)
            if (m_flat32.logical[i] == logical) hit = i;
        if (hit < 0) {
            // Page fault: trap #65 ($41)
            _ensureLogger();
            if (m_logger) m_logger->debug("Far JMP/JSR/RTS to ${:08X}: page fault, trap $41", a32);
            enterHypervisor((uint16_t)(0x8000 + 0x41 * 4));
            return false;
        }
        a32 = (a32 & 0x3FFF) | ((uint32_t)m_flat32.physical[hit] << 14);
        m_flat32.pageActive = true;
        m_flat32.pageId = (uint8_t)hit;
    }
    // Flat32Dispatch: PC = $4000 + the offset in the page; MAP the lower
    // 32 KB's blocks 2-3 (reg_map_low = "1100") with offset bits 19-14 and
    // megabyte bits 27-20 of the address. The VHDL does not take off the
    // $4000 the PC adds ("the hypervisor's job"), so code runs from the
    // address + $4000.
    m_state.pc = (uint16_t)(0x4000 | (a32 & 0x3FFF));
    if (m_mapMmu) {
        MapState ms = m_mapMmu->getMapState();
        for (int i = 0; i < 4; i++) ms.offsets[i] = a32 & 0xFC000;
        ms.megabyteLow = ((a32 >> 20) & 0xFF) << 20;
        ms.enables = (uint8_t)((ms.enables & 0xF0) | 0x0C);
        m_mapMmu->setMapState(ms);
    }
    return true;
}

// ---------------------------------------------------------------------------
// The 6502 personality (gs4510.vhdl: instruction_lut / mode_lut with emu6502
// set). 106 opcodes decode differently from the 4502's; the rest (the NMOS
// 6502's documented set) run as the 4502 runs them. The VHDL's illegal
// opcodes are its own, not the NMOS ones: its microcode has "only the
// dominant action" of each.
namespace {
enum Kind6502 { K_KIL, K_NOP, K_SLO, K_RLA, K_SRE, K_RRA, K_DCP, K_ISC, K_SAX, K_LAX, K_LAS,
                K_ANC, K_ALR, K_ARR, K_AXS, K_SBC, K_UNSTABLE };
enum Mode6502 { M_IMPL, M_IMM, M_ZP, M_ZPX, M_ZPY, M_ABS, M_ABSX, M_ABSY, M_INDX, M_INDY };
struct Op6502 { uint8_t op; Kind6502 kind; Mode6502 mode; };
const Op6502 OPS_6502[] = {
    {0x02, K_KIL, M_IMPL},  // KIL
    {0x03, K_SLO, M_INDX},  // SLO
    {0x04, K_NOP, M_ZP},  // NOP
    {0x07, K_SLO, M_ZP},  // SLO
    {0x0B, K_ANC, M_IMM},  // ANC
    {0x0C, K_NOP, M_ABS},  // NOP
    {0x0F, K_SLO, M_ABS},  // SLO
    {0x12, K_KIL, M_IMPL},  // KIL
    {0x13, K_SLO, M_INDY},  // SLO
    {0x14, K_NOP, M_ZPX},  // NOP
    {0x17, K_SLO, M_ZPX},  // SLO
    {0x1A, K_NOP, M_IMPL},  // NOP
    {0x1B, K_SLO, M_ABSY},  // SLO
    {0x1C, K_NOP, M_ABSX},  // NOP
    {0x1F, K_SLO, M_ABSX},  // SLO
    {0x22, K_KIL, M_IMPL},  // KIL
    {0x23, K_RLA, M_INDX},  // RLA
    {0x27, K_RLA, M_ZP},  // RLA
    {0x2B, K_ANC, M_IMM},  // ANC
    {0x2F, K_RLA, M_ABS},  // RLA
    {0x32, K_KIL, M_IMPL},  // KIL
    {0x33, K_RLA, M_INDY},  // RLA
    {0x34, K_NOP, M_ZPX},  // NOP
    {0x37, K_RLA, M_ZPX},  // RLA
    {0x3A, K_NOP, M_IMPL},  // NOP
    {0x3B, K_RLA, M_ABSY},  // RLA
    {0x3C, K_NOP, M_ABSX},  // NOP
    {0x3F, K_RLA, M_ABSX},  // RLA
    {0x42, K_KIL, M_IMPL},  // KIL
    {0x43, K_SRE, M_INDX},  // SRE
    {0x44, K_NOP, M_ZP},  // NOP
    {0x47, K_SRE, M_ZP},  // SRE
    {0x4B, K_ALR, M_IMM},  // ALR
    {0x4F, K_SRE, M_ABS},  // SRE
    {0x52, K_KIL, M_IMPL},  // KIL
    {0x53, K_SRE, M_INDY},  // SRE
    {0x54, K_NOP, M_ZPX},  // NOP
    {0x57, K_SRE, M_ZPX},  // SRE
    {0x5A, K_NOP, M_IMPL},  // NOP
    {0x5B, K_SRE, M_ABSY},  // SRE
    {0x5C, K_NOP, M_ABSX},  // NOP
    {0x5F, K_SRE, M_ABSX},  // SRE
    {0x62, K_KIL, M_IMPL},  // KIL
    {0x63, K_RRA, M_INDX},  // RRA
    {0x64, K_NOP, M_ZP},  // NOP
    {0x67, K_RRA, M_ZP},  // RRA
    {0x6B, K_ARR, M_IMM},  // ARR
    {0x6F, K_RRA, M_ABS},  // RRA
    {0x72, K_KIL, M_IMPL},  // KIL
    {0x73, K_RRA, M_INDY},  // RRA
    {0x74, K_NOP, M_ZPX},  // NOP
    {0x77, K_RRA, M_ZPX},  // RRA
    {0x7A, K_NOP, M_IMPL},  // NOP
    {0x7B, K_RRA, M_ABSY},  // RRA
    {0x7C, K_NOP, M_ABSX},  // NOP
    {0x7F, K_RRA, M_ABSX},  // RRA
    {0x80, K_NOP, M_IMM},  // NOP
    {0x82, K_NOP, M_IMM},  // NOP
    {0x83, K_SAX, M_INDX},  // SAX
    {0x87, K_SAX, M_ZP},  // SAX
    {0x89, K_NOP, M_IMM},  // NOP
    {0x8B, K_UNSTABLE, M_IMM},  // XAA
    {0x8F, K_SAX, M_ABS},  // SAX
    {0x92, K_KIL, M_IMPL},  // KIL
    {0x93, K_UNSTABLE, M_INDY},  // AHX
    {0x97, K_SAX, M_ZPY},  // SAX
    {0x9B, K_UNSTABLE, M_ABSY},  // TAS
    {0x9C, K_UNSTABLE, M_ABSX},  // SHY
    {0x9E, K_UNSTABLE, M_ABSY},  // SHX
    {0x9F, K_UNSTABLE, M_ABSY},  // AHX
    {0xA3, K_LAX, M_INDX},  // LAX
    {0xA7, K_LAX, M_ZP},  // LAX
    {0xAB, K_LAX, M_IMM},  // LAX
    {0xAF, K_LAX, M_ABS},  // LAX
    {0xB2, K_KIL, M_IMPL},  // KIL
    {0xB3, K_LAX, M_INDY},  // LAX
    {0xB7, K_LAX, M_ZPY},  // LAX
    {0xBB, K_LAS, M_ABSY},  // LAS
    {0xBF, K_LAX, M_ABSY},  // LAX
    {0xC2, K_NOP, M_IMM},  // NOP
    {0xC3, K_DCP, M_INDX},  // DCP
    {0xC7, K_DCP, M_ZP},  // DCP
    {0xCB, K_AXS, M_IMM},  // AXS
    {0xCF, K_DCP, M_ABS},  // DCP
    {0xD2, K_KIL, M_IMPL},  // KIL
    {0xD3, K_DCP, M_INDY},  // DCP
    {0xD4, K_NOP, M_ZPX},  // NOP
    {0xD7, K_DCP, M_ZPX},  // DCP
    {0xDA, K_NOP, M_IMPL},  // NOP
    {0xDB, K_DCP, M_ABSY},  // DCP
    {0xDC, K_NOP, M_ABSX},  // NOP
    {0xDF, K_DCP, M_ABSX},  // DCP
    {0xE2, K_NOP, M_IMM},  // NOP
    {0xE3, K_ISC, M_INDX},  // ISC
    {0xE7, K_ISC, M_ZP},  // ISC
    {0xEA, K_NOP, M_IMPL},  // NOP
    {0xEB, K_SBC, M_IMM},  // SBC
    {0xEF, K_ISC, M_ABS},  // ISC
    {0xF2, K_KIL, M_IMPL},  // KIL
    {0xF3, K_ISC, M_INDY},  // ISC
    {0xF4, K_NOP, M_ZPX},  // NOP
    {0xF7, K_ISC, M_ZPX},  // ISC
    {0xFA, K_NOP, M_IMPL},  // NOP
    {0xFB, K_ISC, M_ABSY},  // ISC
    {0xFC, K_NOP, M_ABSX},  // NOP
    {0xFF, K_ISC, M_ABSX},  // ISC
};
struct Table6502 {
    bool differs[256] = {};
    Kind6502 kind[256] = {};
    Mode6502 mode[256] = {};
    Table6502() {
        for (const auto& o : OPS_6502) { differs[o.op] = true; kind[o.op] = o.kind; mode[o.op] = o.mode; }
    }
};
const Table6502& table6502() { static const Table6502 t; return t; }
} // namespace

int MOS45GS02::step6502(uint8_t op) {
    const Table6502& t = table6502();
    if (!t.differs[op]) return 0;
    const Kind6502 kind = t.kind[op];
    const Mode6502 mode = t.mode[op];
    m_state.pc++;                                   // past the opcode

    // Decode traps (InstructionDecode): $46 for the unstable XAA, AHX, SHX,
    // SHY and TAS; $47 for KIL. The PC saved is past the opcode.
    if (kind == K_UNSTABLE || kind == K_KIL) {
        enterHypervisor((uint16_t)(0x8000 + (kind == K_KIL ? 0x47 : 0x46) * 4));
        return 2;
    }

    // The operand (the zero page wraps within its page, as on a 6502)
    auto zp = [&](uint8_t z) { return (uint16_t)((m_state.b << 8) | z); };
    uint16_t ea = 0;
    uint8_t imm = 0;
    bool cross = false;
    switch (mode) {
        case M_IMPL: break;
        case M_IMM:  imm = read8(m_state.pc++); break;
        case M_ZP:   ea = zp(read8(m_state.pc++)); break;
        case M_ZPX:  ea = zp((uint8_t)(read8(m_state.pc++) + m_state.x)); break;
        case M_ZPY:  ea = zp((uint8_t)(read8(m_state.pc++) + m_state.y)); break;
        case M_ABS:
        case M_ABSX:
        case M_ABSY: {
            uint16_t base = read8(m_state.pc++);
            base |= (uint16_t)read8(m_state.pc++) << 8;
            const uint8_t i = mode == M_ABSX ? m_state.x : mode == M_ABSY ? m_state.y : 0;
            ea = (uint16_t)(base + i);
            cross = ((ea ^ base) & 0xFF00) != 0;
            break;
        }
        case M_INDX: {
            const uint8_t z = (uint8_t)(read8(m_state.pc++) + m_state.x);
            ea = (uint16_t)(read8(zp(z)) | (read8(zp((uint8_t)(z + 1))) << 8));
            break;
        }
        case M_INDY: {
            const uint8_t z = read8(m_state.pc++);
            const uint16_t base = (uint16_t)(read8(zp(z)) | (read8(zp((uint8_t)(z + 1))) << 8));
            ea = (uint16_t)(base + m_state.y);
            cross = ((ea ^ base) & 0xFF00) != 0;
            break;
        }
    }
    if (mode != M_IMPL && mode != M_IMM) m_regAddr = ea;
    (void)cross;

    // Cycles: the opcode's entry in the speed's table (gs4510.vhdl's
    // cycle_count_lut: Graham's 6502 table at 1 and 2 MHz), no page crossing
    namespace T = timings45gs02;
    const int cyc = (m_timing == Timing::Slow ? T::SLOW : m_timing == Timing::C65 ? T::C65 : T::FAST)[op];
    m_accessCycle = cyc - 1;
    auto setNZ = [&](uint8_t v) { updateNZ(v); };
    auto setC  = [&](bool c) { m_state.p = (uint8_t)((m_state.p & ~FLAG_C) | (c ? FLAG_C : 0)); };
    const bool carry = (m_state.p & FLAG_C) != 0;

    switch (kind) {
        case K_NOP:
            // No memory read: a non-load instruction skips LoadTarget
            return cyc;

        // The RMW ones: is_rmw gates the accumulator half off, so only the
        // shift / increment / decrement happens, with its flags
        case K_SLO: case K_RLA: case K_SRE: case K_RRA: case K_DCP: case K_ISC: {
            const uint8_t v = read8(ea);
            uint8_t r = v;
            switch (kind) {
                case K_SLO: r = (uint8_t)(v << 1); setC(v & 0x80); break;
                case K_RLA: r = (uint8_t)((v << 1) | (carry ? 1 : 0)); setC(v & 0x80); break;
                case K_SRE: r = (uint8_t)(v >> 1); setC(v & 1); break;
                case K_RRA: r = (uint8_t)((v >> 1) | (carry ? 0x80 : 0)); setC(v & 1); break;
                case K_DCP: r = (uint8_t)(v - 1); break;
                default:    r = (uint8_t)(v + 1); break;
            }
            setNZ(r);
            write8(ea, r);
            return cyc;
        }

        // SAX: mcStoreA then mcStoreX, and the last one wins: it stores X
        case K_SAX:
            write8(ea, m_state.x);
            return cyc;

        case K_LAX: {
            const uint8_t v = mode == M_IMM ? imm : read8(ea);
            m_state.a = m_state.x = v;
            setNZ(v);
            return cyc;
        }

        // LAS has no is_load, so the byte it takes is the one read next: the
        // following instruction's first
        case K_LAS: {
            const uint8_t v = read8(m_state.pc);
            m_state.a = v;
            setNZ(v);
            return cyc;
        }

        // ANC: AND, then ROL's flags over it (on the operand)
        case K_ANC: {
            m_state.a &= imm;
            const uint8_t r = (uint8_t)((imm << 1) | (carry ? 1 : 0));
            setNZ(r);
            setC(imm & 0x80);
            return cyc;
        }
        // ALR: AND, then LSR's flags (on the operand)
        case K_ALR: {
            m_state.a &= imm;
            setNZ((uint8_t)(imm >> 1));
            setC(imm & 1);
            return cyc;
        }
        // ARR: ROR of the operand; A is untouched. Its microcode is ROR's
        // (mcDelayedWrite), so the result goes to reg_addr (WriteCommit). An
        // immediate instruction skips Cycle2, so reg_addr is all what an
        // earlier instruction left there
        case K_ARR: {
            const uint8_t r = (uint8_t)((imm >> 1) | (carry ? 0x80 : 0));
            setNZ(r);
            setC(imm & 1);
            write8(m_regAddr, r);
            return cyc;
        }
        // AXS: only its AND
        case K_AXS:
            m_state.a &= imm;
            setNZ(m_state.a);
            return cyc;
        case K_SBC:
            doSbc8(imm);
            return cyc;
        default:
            return cyc;
    }
}
