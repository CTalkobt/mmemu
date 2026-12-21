#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>
#include "libcore/main/icore.h"   // CpuRegSnapshot

/**
 * One instruction as it was about to run (ExecutionHistory). 32 bytes, POD.
 */
struct HistoryInstr {
    /** flags: what kind of instruction it was and how control left it. */
    static constexpr uint8_t CALL      = 0x01;  ///< JSR/BSR, any form
    static constexpr uint8_t RETURN    = 0x02;  ///< RTS/RTI/RTN
    /** The next instruction wasn't the one after it (a branch or jump taken,
     *  a call, return or BRK); an interrupt taken after it doesn't count. */
    static constexpr uint8_t TAKEN     = 0x04;
    static constexpr uint8_t BRK       = 0x08;
    /** Bits 4-5: the first instruction of a handler, and which
     *  (ExecutionObserver::InterruptKind: 1 IRQ, 2 NMI, 3 trap). */
    static constexpr uint8_t INT_SHIFT = 4;
    static constexpr uint8_t INT_MASK  = 0x30;

    uint64_t cycles;    ///< CPU cycles before it ran
    uint32_t pc;        ///< CPU address
    uint32_t physPc;    ///< physical address (the MAP's resolvePhysical), or pc with no MAP
    CpuRegSnapshot regs;  ///< A X Y Z B P SP before it ran (0 where the CPU has none)
    uint8_t  len;       ///< length in bytes, prefixes included
    uint8_t  bytes[4];  ///< its first 4 bytes (the rest of a longer one: len says)
    uint8_t  flags;
    uint8_t  reserved;

    int interruptKind() const { return (flags & INT_MASK) >> INT_SHIFT; }
};
static_assert(sizeof(CpuRegSnapshot) == 8, "CpuRegSnapshot packs into 8 bytes");
static_assert(sizeof(HistoryInstr) == 32, "HistoryInstr is 32 bytes");

/**
 * One memory write as a bus reported it (ExecutionHistory). 16 bytes, POD.
 */
struct HistoryWrite {
    static constexpr uint8_t BUS_CPU  = 0;  ///< the CPU's own bus: addr is a CPU address
    static constexpr uint8_t BUS_PHYS = 1;  ///< any other bus (MEGA65: physical, DMA included)

    uint64_t instrSeq;  ///< sequence number of the latest instruction before it
    uint32_t addr;
    uint8_t  before, after;
    uint8_t  bus;
    uint8_t  reserved;
};
static_assert(sizeof(HistoryWrite) == 16, "HistoryWrite is 16 bytes");

/** A contiguous run of records starting at sequence number `firstSeq`. */
template <typename T>
struct HistorySpan {
    const T* data = nullptr;
    size_t   count = 0;
    uint64_t firstSeq = 0;
};

/**
 * The debugger's execution history (#490): fixed-size records of every
 * instruction and every memory write, in two rings, for a front end that
 * records history (m65ide) to read in bulk instead of observing each step.
 *
 * Off until enable(). Sequence numbers count from 0 and keep rising across
 * wraps; a reader passes the next one it wants and is told how many it
 * missed if the ring overtook it. Spans point into the rings and stay valid
 * until the CPU runs again: copy them out before the next step. Not thread
 * safe: read on the thread that steps the CPU.
 */
class ExecutionHistory {
public:
    /** Start recording; capacities round up to a power of two (min 16). Clears the rings. */
    void enable(size_t instrCapacity, size_t writeCapacity);
    /** Stop recording and free the rings. Sequence numbers carry on from where they were. */
    void disable();
    bool enabled() const { return m_enabled; }

    size_t instrCapacity() const { return m_instrs.size(); }
    size_t writeCapacity() const { return m_writes.size(); }
    /** Sequence number the next instruction / write will get. */
    uint64_t nextInstrSeq() const { return m_instrSeq; }
    uint64_t nextWriteSeq() const { return m_writeSeq; }

    /**
     * Instructions from `fromSeq` to the newest, as up to two spans (two when
     * they wrap); returns how many spans. `dropped` (if given) gets how many
     * from `fromSeq` on were already overwritten. The newest record's TAKEN
     * flag is settled from `currentPc` (the CPU's PC now).
     */
    int readInstrs(uint64_t fromSeq, uint32_t currentPc, HistorySpan<HistoryInstr> out[2],
                   uint64_t* dropped = nullptr);
    /** Writes from `fromSeq` on, as readInstrs. */
    int readWrites(uint64_t fromSeq, HistorySpan<HistoryWrite> out[2], uint64_t* dropped = nullptr);

    // ---- Recording (DebugContext) ----

    /** A new instruction record, its fields to be filled; settles the previous one's TAKEN. */
    HistoryInstr& pushInstr(uint32_t pc) {
        settleTaken(pc);
        HistoryInstr& r = m_instrs[m_instrSeq & m_instrMask];
        ++m_instrSeq;
        r.flags = m_pendingInterrupt;
        m_pendingInterrupt = 0;
        m_lastValid = true;
        return r;
    }
    /**
     * The next instruction starts a handler of this kind (InterruptKind).
     * `returnPc` is where the interrupted code resumes, the address the last
     * instruction went on to: its TAKEN is settled from that, not the handler.
     */
    void noteInterrupt(uint8_t kind, uint32_t returnPc) {
        settleTaken(returnPc);
        m_pendingInterrupt = (uint8_t)((kind << HistoryInstr::INT_SHIFT) & HistoryInstr::INT_MASK);
    }
    void pushWrite(uint32_t addr, uint8_t before, uint8_t after, uint8_t bus) {
        HistoryWrite& w = m_writes[m_writeSeq & m_writeMask];
        ++m_writeSeq;
        w.instrSeq = m_instrSeq ? m_instrSeq - 1 : 0;
        w.addr = addr;
        w.before = before;
        w.after = after;
        w.bus = bus;
        w.reserved = 0;
    }

private:
    /** The previous record's TAKEN from where the CPU went next. */
    void settleTaken(uint32_t nextPc) {
        if (!m_lastValid) return;
        HistoryInstr& prev = m_instrs[(m_instrSeq - 1) & m_instrMask];
        if (((nextPc - prev.pc) & 0xFFFF) != prev.len) prev.flags |= HistoryInstr::TAKEN;
        m_lastValid = false;
    }

    template <typename T>
    static int spans(const std::vector<T>& ring, uint64_t mask, uint64_t base, uint64_t next,
                     uint64_t fromSeq, HistorySpan<T> out[2], uint64_t* dropped);

    bool m_enabled = false;
    std::vector<HistoryInstr> m_instrs;
    std::vector<HistoryWrite> m_writes;
    uint64_t m_instrMask = 0, m_writeMask = 0;
    uint64_t m_instrSeq = 0, m_writeSeq = 0;
    uint64_t m_instrBase = 0, m_writeBase = 0;   // first sequence numbers since enable()
    uint8_t  m_pendingInterrupt = 0;
    bool     m_lastValid = false;   // the newest record's TAKEN is still open
};
