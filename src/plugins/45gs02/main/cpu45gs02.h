#pragma once

#include "libcore/main/icore.h"
#include "libtoolchain/main/idisasm.h"
#include "imap_controller.h"
#include "plugins/devices/map_mmu/main/map_mmu.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <spdlog/spdlog.h>

/**
 * 45GS02 Status Flags (same as 6502).
 */
#define FLAG_C 0x01
#define FLAG_Z 0x02
#define FLAG_I 0x04
#define FLAG_D 0x08
#define FLAG_B 0x10
#define FLAG_E 0x20
#define FLAG_R 0x20 // Alias for bit 5
#define FLAG_V 0x40
#define FLAG_N 0x80

/**
 * 45GS02 Internal State.
 */
struct CPU45GS02State {
    uint8_t  a;
    uint8_t  x;
    uint8_t  y;
    uint8_t  z;
    uint8_t  b;      // Base page register
    uint16_t sp;     // 16-bit stack pointer
    uint16_t pc;
    uint8_t  p;
    uint64_t cycles;

    uint8_t  irqLine;
    uint8_t  nmiLine;
    uint8_t  nmiPrev;
    uint8_t  haltLine;

    // MAP instruction interrupt inhibit: defer IRQ/NMI until EOM
    bool     mapInterruptInhibit;  // true = interrupts deferred during MAP/EOM sequence

    // Hypervisor state
    bool     hypervisor;    // true = hypervisor mode active
};

/**
 * Hypervisor virtualisation control registers ($D640-$D67F).
 * Stores saved CPU state on hypervisor entry; restored on exit ($D67F write).
 */
struct HypervisorState {
    uint8_t  regA, regX, regY, regZ, regB;
    uint8_t  spl, sph;
    uint8_t  pflags;
    uint16_t pc;
    // MAP state ($D64A-$D64F). As with the MAP instruction, there is one offset
    // per 32KB half (address bits 19:8), not one per block.
    uint32_t mapOffsetLow, mapOffsetHigh;  // offsets for blocks 0-3 and 4-7
    uint8_t  mapEnables;  // bitmask: bit i = block i enabled
    uint32_t megabyteLow, megabyteHigh;  // MAP megabyte base addresses
    uint8_t  port00, port01;
    uint8_t  vicMode;
    // DMA state ($D653-$D659): saved during hypervisor transitions
    uint8_t  dmaSrcMB;         // $D653 — Source megabyte (bits 27:20)
    uint8_t  dmaDstMB;         // $D654 — Destination megabyte (bits 27:20)
    uint32_t dmaListAddr;      // $D655-$D658 — DMA list address (28-bit)
};

/**
 * Flat 32-bit JMP/JSR/RTS state (gs4510.vhdl). Two CLDs in a row arm the
 * next JMP/JSR/RTS: JMP/JSR take a 32-bit address (bit 31 = virtual, looked
 * up in the four page registers $D660-$D66F; a miss traps to the hypervisor,
 * trap $41) and map its 16 KB page in at $4000-$7FFF; RTS pulls one.
 */
struct Flat32State {
    bool     enabled = true;      ///< $D67D bit 1 (JMP32EN); RTS ignores it, as the VHDL does
    bool     prime = false;       ///< flat32_address_prime: the last instruction was CLD
    bool     armed = false;       ///< flat32_address: the last two were CLD CLD
    uint32_t pageNumber = 0;      ///< reg_pagenumber (18 bits): page of the last far jump ($D65D-$D65F)
    bool     pageActive = false;  ///< $D65D bit 4
    uint8_t  pageId = 0;          ///< which page register matched
    uint8_t  pagesDirty = 0;      ///< $D65D bits 0-3 (stored)
    uint16_t logical[4] = {};     ///< $D660/1, $D664/5, $D668/9, $D66C/D
    uint16_t physical[4] = {};    ///< $D662/3, $D666/7, $D66A/B, $D66E/F
};

/**
 * MEGA65 45GS02 CPU Implementation.
 */
class MOS45GS02 : public ICore {
public:
    /** The VHDL's reg_addr (the last operand address, as its states leave it). */
    uint16_t regAddr() const { return m_regAddr; }
    void setRegAddr(uint16_t a) { m_regAddr = a; }
    MOS45GS02();
    virtual ~MOS45GS02() { delete[] m_hyperRam; }

    // ISA identification
    const char* isaName()     const override { return "45GS02"; }
    const char* variantName() const override { return "MEGA65 45GS02"; }
    uint32_t    isaCaps()     const override { return 0; }

    // Register descriptor table
    int                  regCount()             const override { return 9; }
    const RegDescriptor* regDescriptor(int idx) const override;
    uint32_t             regRead (int idx)      const override;
    void                 regWrite(int idx, uint32_t val) override;

    // Convenience accessors
    uint32_t pc() const override { return m_state.pc; }
    void     setPc(uint32_t addr) override { m_state.pc = (uint16_t)addr; }
    uint32_t sp() const override { return m_state.sp; }

    // Execution
    int  step()  override;
    void reset() override;

    // Interrupts
    void triggerIrq()   override;
    void triggerNmi()   override;
    void triggerReset() override { reset(); }
    void setIrqLine(bool asserted) override { m_state.irqLine = asserted ? 1 : 0; }
    void setNmiLine(bool asserted) override { m_state.nmiLine = asserted ? 1 : 0; }
    void setHaltLine(bool asserted) override;  // Implemented in .cpp with logging

    // Disassembly (stubs for now)
    int disassembleOne  (IBus* bus, uint32_t addr, char* buf, int bufsz) override;
    int disassembleEntry(IBus* bus, uint32_t addr, void* entryOut)      override;
    int decodeEntry     (IBus* bus, uint32_t addr, void* entryOut)      override;

    // Snapshot support
    bool   snapshotRegs(CpuRegSnapshot& out) const override;
    size_t stateSize()             const override { return sizeof(CPU45GS02State); }
    void   saveState(uint8_t* buf) const override;
    void   loadState(const uint8_t* buf) override;

    // Step-over / step-out heuristics
    int  isCallAt    (IBus* bus, uint32_t addr) override;
    bool isReturnAt  (IBus* bus, uint32_t addr) override;
    bool isProgramEnd(IBus* bus)                override;

    int writeCallHarness(IBus* bus, uint32_t scratch, uint32_t routineAddr) override;

    // Bus attachment
    void setDataBus(IBus* bus) override { m_bus = bus; }
    void setCodeBus(IBus* bus) override { m_bus = bus; }
    void setIoBus  (IBus* bus) override { (void)bus; }

    IBus* getDataBus() const override { return m_bus; }
    IBus* getCodeBus() const override { return m_bus; }
    IBus* getIoBus()   const override { return nullptr; }
    bool isHalted() const override { return m_state.haltLine; }

    uint64_t cycles() const override { return m_state.cycles; }

    // MEGA65 MAP instruction support (optional — only set if MapMmu is in use)
    IMapController* getMapMmu() const override { return m_mapMmu; }
    void setMapMmu(IMapController* mmu) override { m_mapMmu = mmu; }

    // Hypervisor support
    bool isHypervisor() const { return m_state.hypervisor; }
    /** During step(): the CPU cycle, from the instruction's start, that its
     *  operand access falls on (taken as the instruction's last cycle, where
     *  a load or store's access is); 0 outside an instruction. A device that
     *  times itself in clocks (the divider) adds it to the clock the
     *  instruction started at. */
    int accessCycle() const { return m_accessCycle; }
    void setHypervisorMode(bool on) { m_state.hypervisor = on; invalidateFastPages(); }
    void setHypervisorRom(const uint8_t* data, uint32_t size);
    void enterHypervisor(uint16_t trapAddr);
    void exitHypervisor();

    /**
     * Machine hooks for state the CPU can't see (CPU port, VIC I/O mode, DMA
     * list address). onEnter runs after the registers are saved on a trap: it
     * saves that state into the HypervisorState and applies the hypervisor
     * defaults. onExit runs on return and restores it (gs4510.vhdl
     * TrapToHypervisor / ReturnFromHypervisor).
     */
    void setHypervisorHooks(std::function<void(HypervisorState&)> onEnter,
                            std::function<void(const HypervisorState&)> onExit) {
        m_onHyperEnter = std::move(onEnter);
        m_onHyperExit  = std::move(onExit);
    }

    /** Flat 32-bit JMP/JSR/RTS state and virtual page registers. */
    Flat32State& flat32() { return m_flat32; }
    const Flat32State& flat32() const { return m_flat32; }

    /**
     * Interrupts (gs4510.vhdl): an NMI edge is latched as pending, an IRQ
     * while its line is held; neither is taken in the hypervisor. While
     * `deferred` returns true ($D67D bit 6's 65535-clock window) neither is
     * latched.
     */
    bool nmiPending() const { return m_nmiPending; }
    void setNmiPending(bool on) { m_nmiPending = on; }
    /** An IRQ raised inside the CPU (gs4510.vhdl irq_internal, the audio
     *  DMA's): taken like the IRQ line when I is clear, dropped when the
     *  CPU checks for interrupts with I set (or in MAP, or deferred). */
    void raiseInternalIrq() { m_internalIrq = true; }
    /** The 6502 personality (gs4510.vhdl emu6502): the hook says whether the
     *  instruction at `pc` runs as a 6502 (C64 I/O, $D67D bit 5 clear, no
     *  MAP, ...). Never in the hypervisor. */
    void setPersonality6502(std::function<bool(uint16_t pc)> is6502) { m_is6502 = std::move(is6502); }
    /** Fast reads through the MAP unit's page table (MapMmu::fastPages()).
     *  With `phys` (MapMmu::fastPagesPhys()) a fast read tells the observers
     *  of `physBus` and `m_bus` what the slow read would have; without it a
     *  read takes the slow path while either is observed. */
    void setFastReadPages(const uint8_t* const* pages, IBus* physBus, const bool* chip = nullptr,
                          const uint32_t* phys = nullptr) {
        m_fastPages = pages; m_fastPhysBus = physBus; m_fastChip = chip; m_fastPhys = phys;
    }
    /** The last step's clocks (at 40.5 MHz) that left chip RAM free, bit i
     *  for its clock i: an audio DMA fetch takes only such a clock
     *  (gs4510.vhdl is_pending_dma_access_lower). From the GHDL-simulated
     *  patterns (bus_45gs02.h); a read that reached no chip RAM frees its
     *  clocks. 0 for an interrupt or a 6502-personality instruction. */
    uint32_t busFree() const { return m_busFree; }
    bool internalIrqPending() const { return m_internalIrq; }
    void setInterruptDefer(std::function<bool()> deferred) { m_interruptsDeferred = std::move(deferred); }

    // Virtualisation control registers ($D640-$D67F)
    HypervisorState& hyperState() { return m_hyperState; }
    const HypervisorState& hyperState() const { return m_hyperState; }

    // Experimental mode: NEG/NEG prefix behavior
    // Default (experimental=false): NEG/NEG always consumes as QUAD prefix (current "buggy" behavior)
    // Experimental (experimental=true): NEG/NEG only consumes if QUAD instruction follows
    void setExperimentalPrefixMode(bool enable) { m_experimentalPrefixMode = enable; }
    bool isExperimentalPrefixMode() const { return m_experimentalPrefixMode; }

    /** Instruction timing by CPU speed (xemu's tables; the 40 MHz one
     *  measured on hardware with MEGAcyc): Slow = 1/2 MHz (6502 cycles,
     *  with the page-crossing penalty), C65 = 3.5 MHz (65CE02), Fast =
     *  40.5 MHz. The machine sets it from the speed select. */
    enum class Timing { Slow, C65, Fast };
    void setTiming(Timing t) { m_timing = t; }
    /** $D710 bit 3 (BRCOST): at 1 and 2 MHz taken branches cost their extra
     *  cycles (gs4510.vhdl charge_for_branches_taken, reset on). */
    void setChargeBranches(bool on) { m_chargeBranches = on; }
    /** Whether the last instruction ended in gs4510.vhdl's InstructionFetch
     *  (an interrupt pending by then is taken straight after it). */
    bool endedInFetch() const { return m_endedViaFetch; }
    /** $D710 bit 1 (SLIEN): below 40.5 MHz an IRQ/NMI is charged 7 cycles. */
    void setSlowInterrupts(bool on) { m_slowInterrupts = on; }
    /** What the last step() ran: an instruction, a hardware interrupt (IRQ
     *  or NMI) or a BRK. An IRQ/NMI's slow-speed charge is the CPU's
     *  (setSlowInterrupts); the machine adds BRK's 7 by $D710 bit 1. */
    enum class StepKind { Instruction, Interrupt, Brk };
    StepKind lastStepKind() const { return m_lastStepKind; }
    Timing timing() const { return m_timing; }

    // Access hypervisor RAM (writable copy) for bus overlay
    uint8_t* hyperRam() const { return m_hyperRam; }
    uint32_t hyperRomSize() const { return m_hyperRomSize; }

private:
    CPU45GS02State  m_state;
    HypervisorState m_hyperState;
    IBus*           m_bus;
    IMapController* m_mapMmu = nullptr;
    const uint8_t* const* m_fastPages = nullptr;
    DisasmEntry m_stepEntry;   // step()'s decode for the observer, reused
    const bool* m_fastChip = nullptr;
    const uint32_t* m_fastPhys = nullptr;
    uint32_t m_chipAccesses = 0;    // this step's chip-RAM accesses (physical < $80000)
    uint32_t m_otherReads = 0;      // and its reads of anything else
    uint32_t m_busFree = 0;
    bool m_bbTaken = false;         // the last BBR/BBS branched
    IBus*           m_fastPhysBus = nullptr;
    void invalidateFastPages() { if (m_mapMmu) m_mapMmu->invalidateFastPages(); }
    std::function<void(HypervisorState&)>       m_onHyperEnter;
    std::function<void(const HypervisorState&)> m_onHyperExit;

    const uint8_t*  m_hyperRom     = nullptr;
    uint8_t*        m_hyperRam     = nullptr;  // writable copy for hypervisor mode
    uint32_t        m_hyperRomSize = 0;

    Flat32State     m_flat32;
    uint16_t        m_regAddr = 0;     // the VHDL's reg_addr: what a 6502-personality ARR writes to
    uint16_t        m_indPtr = 0;      // the last ($nn),Z / [$nn],Z pointer's low 16 bits
    /** reg_addr after an instruction of the main decode, as gs4510.vhdl's states leave it. */
    void finishRegAddr(uint8_t op, uint16_t before, bool isQuad, uint8_t zBefore);
    bool            m_nmiPending = false;
    bool            m_internalIrq = false;
    std::function<bool(uint16_t)> m_is6502;
    std::function<bool()> m_interruptsDeferred;
    /** Far JMP/JSR (op $4C/$6C/$20/$22/$23) after CLD CLD; returns extra cycles. */
    int  flat32Jump(uint8_t op);
    /** Far RTS: pull a 32-bit address; returns extra cycles. */
    int  flat32Return();
    /** An opcode the 6502 personality decodes differently: @return its
     *  cycles, or 0 when the 4502's decode applies. */
    int  step6502(uint8_t op);
    /** Flat32Translate + Flat32Dispatch: false if it trapped (page fault). */
    bool flat32Dispatch(uint32_t addr32);

    Timing          m_timing = Timing::Fast;
    bool            m_experimentalPrefixMode = false;  // false = buggy (always consume NEG/NEG), true = fixed (peek-ahead)

    bool            m_loggerChecked = false;
    spdlog::logger* m_logger = nullptr;

    /** The cycles an instruction took at the current timing (see Timing). */
    int m_accessCycle = 0;
    bool m_chargeBranches = true;
    StepKind m_lastStepKind = StepKind::Instruction;
    bool m_slowInterrupts = true;   // $D710 bit 1 (SLIEN), set by the machine
    // gs4510.vhdl no_interrupt: set by a single-cycle instruction (prefixes
    // included), cleared by an implied/accumulator/immediate one; while set
    // the interrupt check at the next decode is skipped. The check in
    // InstructionFetch (after the instructions that end there) ignores it.
    bool m_noInterrupt = false;
    bool m_endedViaFetch = false;
    bool m_iJustCleared = false;    // the last instruction cleared I (irq_pending latches a clock later)
    uint8_t m_pAtStart = 0;
    /** After an instruction: no_interrupt and whether it ended in InstructionFetch. */
    void noteInterruptWindow(uint8_t op, bool prefixed);
    /** An IRQ/NMI entry: at 40.5 MHz its clocks (7 straight from
     *  InstructionFetch, else 8 with the aborted decode); below, its phi
     *  backlog charge (7 with SLIEN, plus the aborted decode's opcode). */
    int interruptCycles();
    int instructionCycles(uint8_t op, uint16_t opPc, bool quad, bool ind32,
                          int negNegs, int nops, bool pageCrossed) const;

    // Logger initialization helper
    void _ensureLogger();

    // Helper for address translation (MAP)
    uint32_t translate(uint16_t addr);
    uint32_t read32(uint16_t addr);
    void     write32(uint16_t addr, uint32_t val);
    uint32_t read32_phys(uint32_t physAddr);
    void     write32_phys(uint32_t physAddr, uint32_t val);
    uint8_t  read8(uint16_t addr);
    void     write8(uint16_t addr, uint8_t val);
    uint8_t  read8_phys(uint32_t physAddr);
    void     write8_phys(uint32_t physAddr, uint8_t val);
    void     doAdc8(uint8_t v);
    void     doSbc8(uint8_t v);
    void     updateNZ(uint8_t val);
    void     updateNZ16(uint16_t val);
    void     updateNZ32(uint32_t val);
    void     push8(uint8_t v);
    uint8_t  pull8();
    void     push16(uint16_t v);
    uint16_t pull16();
};
