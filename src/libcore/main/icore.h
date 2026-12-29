#pragma once

#include <cstdint>
#include <cstddef>
#include <functional>
#include "libmem/main/ibus.h"

class ISignalLine;
class IMapController;

/**
 * Register width.
 */
enum class RegWidth {
    R8 = 1,
    R16 = 2,
    R32 = 4
};

/**
 * Register flags.
 */
#define REGFLAG_PC          0x01  // Program counter
#define REGFLAG_SP          0x02  // Stack pointer
#define REGFLAG_STATUS      0x04  // Flags / status register
#define REGFLAG_ACCUMULATOR 0x08  // Primary accumulator
#define REGFLAG_INTERNAL    0x10  // Hidden from UI
#define REGFLAG_SHADOW      0x20  // Alternate/shadow register

/**
 * ISA capabilities bitmask.
 */
#define ISA_CAP_HARVARD       0x0001
#define ISA_CAP_IO_PORT_SPACE 0x0002
#define ISA_CAP_32BIT_ADDR    0x0004
#define ISA_CAP_MULTI_PREFIX  0x0008
#define ISA_CAP_16BIT_DATA    0x0010
#define ISA_CAP_THUMB_MODE    0x0020

/**
 * Register descriptor.
 */
struct RegDescriptor {
    const char* name;
    RegWidth    width;
    uint32_t    flags;
    const char* alias;      // e.g., "F" for 6502 "P"
    const char* flagNames;  // For REGFLAG_STATUS: 8 chars MSB→LSB (e.g. "NV-BDIZC"), or nullptr
};

class ExecutionObserver;
class PcInterceptHook;

/**
 * The 65xx-style registers of a CPU in one go, for the debugger's execution
 * history (ICore::snapshotRegs). Registers a CPU lacks read 0.
 */
struct CpuRegSnapshot {
    uint8_t  a = 0, x = 0, y = 0, z = 0, b = 0, p = 0;
    uint16_t sp = 0;
};

/**
 * Interface for CPU register access.
 */
class ICpuRegs {
public:
    virtual ~ICpuRegs() {}

    // Register descriptor table
    virtual int                  regCount()             const = 0;
    virtual const RegDescriptor* regDescriptor(int idx) const = 0;
    virtual uint32_t             regRead (int idx)      const = 0;
    virtual void                 regWrite(int idx, uint32_t val) = 0;

    // Named register helpers
    virtual uint32_t regReadByName (const char* name) const;
    virtual void     regWriteByName(const char* name, uint32_t val);
    virtual int      regIndexByName(const char* name) const;
};

/**
 * Interface for CPU disassembly.
 */
class ICpuDisasm {
public:
    virtual ~ICpuDisasm() {}

    virtual int disassembleOne  (IBus* bus, uint32_t addr, char* buf, int bufsz) = 0;
    virtual int disassembleEntry(IBus* bus, uint32_t addr, void* entryOut)      = 0;

    /**
     * Like disassembleEntry() but without the text: fills addr, bytes, the
     * call/return/branch/illegal flags, targetAddr and stackOp; mnemonic,
     * operands and complete may be left empty. Called on every step while a
     * debugger is attached, so cores should override it with a cheap decode.
     */
    virtual int decodeEntry(IBus* bus, uint32_t addr, void* entryOut) {
        return disassembleEntry(bus, addr, entryOut);
    }
};

/**
 * Abstract interface for a CPU core.
 */
class ICore : public ICpuRegs, public ICpuDisasm, public ISnapshotable {
public:
    virtual ~ICore();

    // ISA identification
    virtual const char* isaName()     const = 0;
    virtual const char* variantName() const = 0;
    virtual uint32_t    isaCaps()     const = 0;

    // Convenience accessors
    virtual uint32_t pc() const = 0;
    virtual void     setPc(uint32_t addr) = 0;
    virtual uint32_t sp() const = 0;

    // Execution
    virtual int  step()  = 0;   // Returns cycle count
    /** The write cycles of the last step(): bit i set when its cycle i (from
     *  0) wrote to the bus. 0 when the core doesn't say (all reads). For
     *  RDY/BA: a read cycle waits while BA is low, a write doesn't. */
    virtual uint32_t lastStepWrites() const { return 0; }
    /** Cycle-exact device access (#304): when set, the core calls `sync(k)`
     *  before its access in cycle k (from 0) of the instruction in step(),
     *  so the machine can bring its devices up to that cycle first; and
     *  polls its interrupt lines in the instruction's second-to-last cycle
     *  (after a sync to it), as the 6502 does. `sync` returns the cycles of
     *  the instruction so far (bit k: cycle k) that waited for BA, for the
     *  NMOS opcodes whose result depends on RDY (SHA/SHX/SHY/SHS, ANE). A
     *  core without it ignores it. */
    virtual void setAccessSync(std::function<uint32_t(int)> sync) { (void)sync; }
    virtual void reset() = 0;

    // Interrupts
    virtual void triggerIrq()   = 0;
    virtual void triggerNmi()   = 0;
    virtual void triggerReset() = 0;
    virtual void setIrqLine(bool asserted) { if (asserted) triggerIrq(); }
    virtual void setNmiLine(bool asserted) { if (asserted) triggerNmi(); }
    virtual void setHaltLine(bool asserted) { (void)asserted; }
    /** Call `fn` when an interrupt sequence (BRK, IRQ, NMI) has pushed its
     *  three bytes, before it reads the vector: the 65C02's VPB, and the
     *  moment a C64 freezer cartridge switches itself in (#425). False if the
     *  core has no such hook. One hook per core; an empty `fn` removes it. */
    virtual bool setVectorPullHook(std::function<void()> fn) { (void)fn; return false; }
    /** The video chip's Phi1 bus value (IBaSource::phi1Value): a 6510 write
     *  to $00/$01 puts it in the RAM under the port. Other cores ignore it. */
    virtual void setPhi1Source(std::function<int()> src) { (void)src; }
    /** The value of the CPU's last bus access (read or written), or -1: what
     *  the C64's VIC-II sees on the bus in Phi2 (VICE last_bus_phi2). */
    virtual int lastBusData() const { return -1; }
    virtual bool isHalted() const { return false; }

    /** Return a named signal line output (e.g. "loram"/"hiram"/"charen" for MOS6510). */
    virtual ISignalLine* getSignalLine(const char*) { return nullptr; }

    // Step-over / step-out heuristics
    virtual int  isCallAt    (IBus* bus, uint32_t addr) = 0;
    virtual bool isReturnAt  (IBus* bus, uint32_t addr) = 0;
    virtual bool isProgramEnd(IBus* bus)                = 0;

    // Helper to write a call harness
    virtual int writeCallHarness(IBus* bus, uint32_t scratch, uint32_t routineAddr) = 0;

    // Bus attachment
    virtual void setDataBus(IBus* bus) = 0;
    virtual void setCodeBus(IBus* bus) = 0;
    virtual void setIoBus  (IBus* bus) = 0;

    virtual IBus* getDataBus() const = 0;
    virtual IBus* getCodeBus() const = 0;
    virtual IBus* getIoBus()   const = 0;

    virtual uint64_t cycles() const = 0;

    /**
     * Fill `out` with the registers as they are now, without one regRead()
     * per register (the debugger's history asks before every instruction).
     * False when the CPU doesn't offer it: the caller reads them by name.
     */
    virtual bool snapshotRegs(CpuRegSnapshot& out) const { (void)out; return false; }

    // Memory map support (MEGA65 MAP instruction)
    virtual void          setMapMmu(IMapController*) { }
    virtual IMapController* getMapMmu() const { return nullptr; }

    void setObserver(ExecutionObserver* obs) { m_observer = obs; }
    ExecutionObserver* getObserver() const { return m_observer; }

    /**
     * The machine's PC intercepts (libcore/main/intercept.h), installed from
     * its configuration. Cores test it before fetching each opcode.
     */
    void setPcInterceptHook(PcInterceptHook* hook) { m_pcHook = hook; }
    PcInterceptHook* getPcInterceptHook() const { return m_pcHook; }

    virtual void setLogger(void* handle, void (*logFn)(void*, int, const char*)) {
        m_logger = handle;
        m_logNamed = logFn;
    }

    virtual void log(int level, const char* msg) const {
        if (m_logger && m_logNamed) m_logNamed(m_logger, level, msg);
    }

protected:
    ExecutionObserver* m_observer = nullptr;
    PcInterceptHook*   m_pcHook = nullptr;
    void*              m_logger = nullptr;
    void               (*m_logNamed)(void*, int, const char*) = nullptr;
};
