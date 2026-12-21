#pragma once
#include "libdevices/main/io_handler.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/isignal_line.h"
#include "libdevices/main/device_info.h"
#include <cstring>
#include <functional>
#include <string>
#include <vector>

/**
 * F018B DMA Controller for MEGA65
 *
 * Register map (base $D700, 16 bytes):
 *
 *   $D700        ADDRLSBTRIG  — DMA list address LSB; write triggers C65-compat DMA
 *   $D701        ADDRMSB      — DMA list address high byte (bits 15:8), no trigger
 *   $D702        ADDRBANK     — DMA list address bank (bits 22:16), no trigger
 *                               Writing resets $D704 (ADDRMB) to zero.
 *   $D703        EN018B (bit 0), NOMBWRAP (bit 1) — control flags, no trigger
 *   $D704        ADDRMB       — DMA list upper address (bits 27:20), no trigger
 *   $D705        ETRIG        — Enhanced DMA trigger (28-bit flat address)
 *   $D706        ETRIGMAPD    — Enhanced DMA trigger (MAP'd 16-bit address)
 *   $D707-$D70F  Reserved
 *
 * F018 DMA job list format (11 bytes per job, EN018B=0):
 *   Byte 0:      Command LSB (bits 1:0 = operation, bit 2 = chain)
 *   Bytes 1-2:   Count (16-bit LE)
 *   Bytes 3-4:   Source address LSB/MSB
 *   Byte 5:      Source address BANK and FLAGS
 *   Bytes 6-7:   Destination address LSB/MSB
 *   Byte 8:      Destination address BANK and FLAGS
 *   Bytes 9-10:  Modulo (16-bit LE)
 *
 * F018B DMA job list format (12 bytes per job, EN018B=1):
 *   Bytes 0-8:   Same as F018
 *   Byte 9:      Command MSB (addressing modes, reserved)
 *   Bytes 10-11: Modulo (16-bit LE)
 *
 * Execution model: DMA processes one byte per tick() call (cycle-by-cycle).
 * Jobs are read one at a time: read→execute→if chained, read next from
 * current list address. This matches gs4510.vhdl behavior.
 * While active, isHaltRequested() returns true to halt the CPU.
 */
class F018bDmaDevice : public IOHandler {
public:
    explicit F018bDmaDevice(uint32_t base = 0xD700);
    virtual ~F018bDmaDevice() = default;

    const char* name() const override { return m_name.c_str(); }
    uint32_t    baseAddr() const override { return m_base; }
    uint32_t    addrMask() const override { return 0x0F; }  // 16 bytes

    void setName(const std::string& n) override { m_name = n; }
    void setBaseAddr(uint32_t a) override { m_base = a; }
    void setDmaBus(IBus* bus) override { m_bus = bus; }
    void setIoRegistry(IORegistry* io) { m_ioRegistry = io; }
    void setIrqLine(ISignalLine* line) { m_irqLine = line; }
    void setExperimentalDmaOps(bool enable) { m_experimentalDmaOps = enable; }
    void setMapController(class IMapController* map) { m_mapController = map; }
    bool isHaltRequested() const override { return m_dmaActive; }

    /** DMA list address (28-bit), saved/restored across hypervisor traps ($D655-$D658). */
    uint32_t listAddr() const { return m_dmaListAddr; }
    void setListAddr(uint32_t addr) { m_dmaListAddr = addr & 0x0FFFFFFF; syncListAddrToRegs(); }

    void reset() override;
    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void tick(uint64_t cycles) override;
    void getDeviceInfo(DeviceInfo& out) const override;

    std::vector<std::string> deviceAliases() const override { return {"F018BDMA", "MEGA65DMA", "F018B", "DMAGIC"}; }
    std::vector<std::pair<std::string, uint32_t>> getDerivedValues() const override {
        return {
            {"LISTADDR", m_dmaListAddr},
            {"ACTIVE",   m_dmaActive ? 1u : 0u},
            {"ENHANCED", m_enhancedMode ? 1u : 0u},
        };
    }

    /** $D70F reads the math unit's DIVBUSY in bit 7 (gs4510.vhdl). */
    void setDivBusyHook(std::function<bool()> busy) { m_divBusy = std::move(busy); }

    /** The CPU's 16-bit view (MAP, ROM banks, I/O): where $D706/$D707 jobs
     *  read their list (gs4510.vhdl dmagic_job_mapped_list). */
    void setCpuBus(IBus* bus) { m_cpuBus = bus; }
    /** The CPU's PC, for inline jobs ($D707): the list starts at the PC after
     *  the write and the CPU continues after the list. */
    void setPcHooks(std::function<uint16_t()> get, std::function<void(uint16_t)> set) {
        m_getPc = std::move(get); m_setPc = std::move(set);
    }
    /** The 40.5 MHz clock count, for the floppy and SID modes' waits. */
    void setClockSource(const uint64_t* clocks) { m_clocks = clocks; }
    /** The right SID's output, top 8 bits of 18 (sid_audio(17 downto 10)),
     *  for SID mode (option $10). */
    void setSidSampleHook(std::function<uint8_t()> f) { m_sidSample = std::move(f); }
    /** The floppy read line (F011Fdc::nextFlux): the next falling edge
     *  after `now` and the gap counter's value then; false with no flux. */
    void setFloppyFlux(std::function<bool(uint64_t now, uint64_t& at, uint16_t& gap)> f) { m_flux = std::move(f); }
    /** The floppy-write COPY's pulses (f_write, low as each byte starts):
     *  called with each one's clock. Back-to-back bytes are 2 x byte + 1
     *  clocks apart. */
    void setFloppyWrite(std::function<void(uint64_t at)> f) { m_floppyWrite = std::move(f); }
    /** pending_dma_busy: an audio DMA fetch in flight. A copy or fill byte
     *  waits for it (DMAgicCopyPauseForAudioDMA / FillPauseForAudioDMA). */
    void setAudioBusy(std::function<bool()> f) { m_audioBusy = std::move(f); }
    /** One SID sample for the SID mode every 919 clocks (gs4510.vhdl sid_sample_counter). */
    static constexpr uint64_t SID_SAMPLE_CLOCKS = 919;
    /** No flux from the drive: the floppy gap counter times out every 4096 clocks. */
    static constexpr uint64_t FLOPPY_GAP_TIMEOUT = 4096;

private:
    std::function<bool()> m_divBusy;
    IBus* m_cpuBus = nullptr;
    std::function<uint16_t()> m_getPc;
    std::function<void(uint16_t)> m_setPc;
    const uint64_t* m_clocks = nullptr;
    std::function<uint8_t()> m_sidSample;
    bool m_listMapped = false;     // $D706/$D707: list read through the CPU's view
    /** The list format (gs4510.vhdl job_is_f018b): $D703 bit 0 at the trigger,
     *  then enhanced options $0A (F018A, 11 bytes) / $0B (F018B, 12 bytes);
     *  chained jobs keep it (#447). */
    bool m_jobIsF018b = false;
    bool m_inline = false;         // $D707: PC follows the list
    // Options $0D-$0F and $10 (reset at the end of a chain)
    bool m_floppyMode = false, m_floppyIgnoreFF = false, m_sidMode = false;
    std::function<bool(uint64_t, uint64_t&, uint16_t&)> m_flux;
    std::function<void(uint64_t)> m_floppyWrite;
    std::function<bool()> m_audioBusy;
    bool m_floppyChain = false;     // the last byte was a floppy write: this one follows it
    uint16_t m_floppyLastGap = 0, m_floppyNextGap = 0;   // floppy_last_gap, and at the edge waited for
    bool m_lastSidToggle = false;
    enum Wait { WAIT_NONE, WAIT_CLOCK, WAIT_FLOPPY_GAP, WAIT_FLOPPY_EDGE, WAIT_SID };
    Wait m_wait = WAIT_NONE;
    uint64_t m_waitUntil = 0;
    bool m_finishAfterWait = false;
    uint64_t clocks() const { return m_clocks ? *m_clocks : 0; }
    bool sidToggle(uint64_t t) const { return ((t / SID_SAMPLE_CLOCKS) & 1) != 0; }
    uint8_t listRead(uint32_t addr) const;
    void finishJob();
    void beginDma(uint32_t listAddr);
    enum DmaOperation {
        DMA_COPY = 0,
        DMA_MIX  = 1,
        DMA_SWAP = 2,
	DMA_FILL = 3
    };

    struct DmaJob {
        uint8_t commandLsb;     // Byte 0: operation (1:0), chain (2), yield (3), minterm (7:4)
        uint8_t commandMsb;     // F018B byte 9: src addr mode (9:8), dst addr mode (11:10)
        uint16_t count;         // Bytes 1-2: transfer size
        uint32_t srcAddr;       // Bytes 3-5: source address (20-bit: 16-bit addr + 4-bit bank)
        uint8_t srcFlags;       // Upper nibble of source BANK+FLAGS byte
        uint32_t dstAddr;       // Bytes 6-8: dest address (20-bit: 16-bit addr + 4-bit bank)
        uint8_t dstFlags;       // Upper nibble of dest BANK+FLAGS byte
        uint16_t modulo;        // Modulo value (16-bit LE)
        uint16_t srcSkipRate;   // Source fractional step rate ($0100 = 1.0 byte)
        uint16_t dstSkipRate;   // Destination fractional step rate
        uint8_t srcMB;          // Enhanced: source megabyte (option $80)
        uint8_t dstMB;          // Enhanced: destination megabyte (option $81)
        bool srcMBset;          // True if srcMB was explicitly set via option $80
        bool dstMBset;          // True if dstMB was explicitly set via option $81
    };

    // Read one job from m_dmaListAddr, set up execution state.
    // Returns false if the job is unsupported (swap/mix).
    void startDma();
    bool fetchAndBeginNextJob();
    void parseJobOptions(uint32_t& addr, DmaJob& job);
    void syncListAddrToRegs();

    // Per-byte tick
    void tickOneByte();

    uint8_t dmaRead(uint32_t addr, bool ioFlag);
    void dmaWrite(uint32_t addr, uint8_t val, bool ioFlag);

    uint32_t m_base;
    std::string m_name{"F018B DMA"};
    IBus* m_bus;
    IORegistry* m_ioRegistry = nullptr;
    class IMapController* m_mapController = nullptr;
    uint8_t m_regs[16];         // Register shadow: $D700–$D70F
    uint32_t m_dmaListAddr;     // 28-bit pointer into job list (advances as bytes are read)
    bool m_dmaActive;           // Set during execution; CPU halts while true
    /** m_dmaActive, and ticks only while a job runs (#490) */
    void setDmaActive(bool on) { m_dmaActive = on; setTickNeeded(on); }
    bool m_enhancedMode;        // Enhanced DMA Jobs mode (triggered via $D705)
    bool m_experimentalDmaOps;  // Enable SWAP, MIX, MODULO (not in real hardware)

    // Current job state
    bool     m_hasChain;        // Current job's chain bit — read next job when done
    uint32_t m_bytesRemaining;  // Bytes left in current job (count 0 = 65536)
    uint32_t m_srcAccum;        // Source address accumulator (fractional, in 256ths)
    uint32_t m_dstAccum;        // Dest address accumulator (fractional, in 256ths)
    uint32_t m_srcBase;         // Physical source base address for current job
    uint32_t m_dstBase;         // Physical dest base address for current job
    uint16_t m_srcStep;         // Source step rate for current job
    uint16_t m_dstStep;         // Dest step rate for current job
    uint8_t  m_fillByte;        // Fill byte for fill operations
    DmaOperation m_currentOp;   // Current operation type
    bool     m_srcDir;          // Source direction: false=forward, true=backward
    bool     m_dstDir;          // Dest direction: false=forward, true=backward
    bool     m_srcHold;         // Source hold: address doesn't change
    bool     m_dstHold;         // Dest hold: address doesn't change
    bool     m_srcIo;           // Source I/O visibility ($D000-$DFFF mapped)
    bool     m_dstIo;           // Dest I/O visibility ($D000-$DFFF mapped)
    bool     m_srcModulo;       // Source uses modulo addressing
    bool     m_dstModulo;       // Dest uses modulo addressing

    // Modulo mode state
    uint16_t m_moduloValue;     // Value added to address at end of each row
    uint16_t m_colLimit;        // Columns per row (from count LSB, 0=256)
    uint16_t m_rowLimit;        // Number of rows (from count MSB, 0=256)
    uint16_t m_colCounter;      // Current column position
    uint16_t m_rowCounter;      // Current row position
    bool     m_moduloActive;    // Modulo counting is in use for this job

    // Transparency
    uint16_t m_transparency;    // Low byte = transparent value; bit 8 set = disabled
    uint8_t  m_transparencyVal; // The transparent byte value (enhanced option $86)

    // Line Drawing Mode (LDM) — per channel
    // Enabled via enhanced option $8F (dest) / $9F (src) bit 7.
    // Uses Bresenham-like slope accumulator for line rendering.
    struct LineMode {
        uint32_t xCol;         // X card boundary offset (options $87/$88 or $97/$98)
        uint32_t yCol;         // Y card boundary offset (options $89/$8A or $99/$9A)
        uint16_t slope;        // Slope value added to accumulator each step ($8B/$8C or $9B/$9C)
        uint32_t slopeAccum;   // Slope accumulator (32-bit to properly detect overflow at 0x10000)
        uint8_t  slopeType;    // Control byte ($8F or $9F): bit7=enable, bit6=Y-major, bit5=negative
    };
    LineMode m_srcLine, m_dstLine;

    // Spiral Mode — draws Shallan Spiral pattern
    // Spirals outward: right, down, left, up with increasing counts
    struct SpiralMode {
        bool     enabled;          // Spiral mode active (option 0x53)
        uint8_t  phase;            // Current spiral phase: 0=right(+1), 1=down(+40), 2=left(-1), 3=up(-40)
        uint16_t rowWidth;         // Width of one row in bytes (typically 40 for VIC-IV)
        uint16_t bytesInPhase;     // Bytes to move in current phase before transition
        uint16_t bytesPhaseStep;   // Bytes in current phase (for phase counter)
    };
    SpiralMode m_spiralMode;

    void stepAddress(uint32_t& accum, uint32_t base, uint16_t step,
                     bool hold, bool dir, LineMode& lm);

    // MIX (MINTERM) operation — 4 masks for the 2-input truth table
    uint8_t  m_minterms[4] = {};  // [0]=~s&~d, [1]=~s&d, [2]=s&~d, [3]=s&d

    // IRQ on completion (command bit 3)
    ISignalLine* m_irqLine = nullptr;
    bool     m_irqOnDone = false;

    // Inherited enhanced options across chained jobs
    uint8_t  m_inheritSrcMB;    bool m_inheritSrcMBset;
    uint8_t  m_inheritDstMB;    bool m_inheritDstMBset;
};
