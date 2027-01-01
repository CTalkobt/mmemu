#include "f018b_dma.h"
#include "libmem/main/ibus.h"
#include "include/mmemu_plugin_api.h"
#include "include/imap_controller.h"
#include <cstring>
#include <iomanip>
#include <iostream>

F018bDmaDevice::F018bDmaDevice(uint32_t base)
    : m_base(base), m_bus(nullptr), m_dmaListAddr(0), m_dmaActive(false),
      m_enhancedMode(false), m_experimentalDmaOps(false), m_hasChain(false), m_bytesRemaining(0),
      m_srcAccum(0), m_dstAccum(0), m_srcBase(0), m_dstBase(0),
      m_srcStep(0x0100), m_dstStep(0x0100), m_fillByte(0),
      m_currentOp(DMA_COPY), m_srcDir(false), m_dstDir(false),
      m_srcHold(false), m_dstHold(false), m_srcIo(false), m_dstIo(false),
      m_srcModulo(false), m_dstModulo(false),
      m_moduloValue(0), m_colLimit(0), m_rowLimit(0),
      m_colCounter(0), m_rowCounter(0), m_moduloActive(false),
      m_transparency(0x100), m_transparencyVal(0),
      m_inheritSrcMB(0), m_inheritSrcMBset(false),
      m_inheritDstMB(0), m_inheritDstMBset(false) {
    std::memset(m_regs, 0, sizeof(m_regs));
    m_spiralMode.enabled = false;
    m_spiralMode.phase = 0;
    m_spiralMode.rowWidth = 40;  // Default to 40 bytes/row (VIC-IV standard)
    m_spiralMode.bytesInPhase = 1;
    m_spiralMode.bytesPhaseStep = 0;
    setTickNeeded(false);   // until a job starts (#490)
}

void F018bDmaDevice::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = m_base;
    out.addrMask = addrMask();

    auto addReg = [&](const std::string& rname, uint32_t offset, const std::string& desc) {
        out.registers.push_back({rname, offset, m_regs[offset], desc});
    };

    addReg("ADDRLSBTRIG",  0x00, "DMA list addr LSB; write triggers C65-compat DMA");
    addReg("ADDRMSB",      0x01, "DMA list addr high (bits 15:8)");
    addReg("ADDRBANK",     0x02, "DMA list addr bank (bits 22:16); resets ADDRMB");
    addReg("EN018B",       0x03, "EN018B (bit 0), NOMBWRAP (bit 1)");
    addReg("ADDRMB",       0x04, "DMA upper address (bits 27:20)");
    addReg("ETRIG",        0x05, "Enhanced DMA trigger (flat 28-bit addr)");
    addReg("ETRIGMAPD",    0x06, "Enhanced DMA trigger (MAP'd 16-bit addr)");
    for (uint32_t i = 0x07; i <= 0x0F; ++i) {
        addReg("RSV_" + std::to_string(i), i, "Reserved");
    }

    char buf[32];
    std::snprintf(buf, sizeof(buf), "$%07X", m_dmaListAddr);
    out.state.push_back({"List Address", buf});
    out.state.push_back({"DMA Active", m_dmaActive ? "true" : "false"});
    out.state.push_back({"Enhanced Mode", m_enhancedMode ? "true" : "false"});

    out.dependencies.push_back({"DMA Bus", m_bus ? "connected" : "none"});
}

void F018bDmaDevice::reset() {
    std::memset(m_regs, 0, sizeof(m_regs));
    m_dmaListAddr = 0;
    setDmaActive(false);
    m_hasChain = false;
    m_bytesRemaining = 0;
    m_inheritSrcMB = 0; m_inheritSrcMBset = false;
    m_inheritDstMB = 0; m_inheritDstMBset = false;
}

bool F018bDmaDevice::ioRead(IBus* /*bus*/, uint32_t addr, uint8_t* val) {
    uint32_t offset = addr - m_base;
    if (offset >= 16) return false;
    // gs4510.vhdl: $D70F bit 7 DIVBUSY; MULBUSY (bit 6) is never set
    if (offset == 0x0F) { *val = (m_divBusy && m_divBusy()) ? 0x80 : 0x00; return true; }
    *val = m_regs[offset];
    return true;
}

bool F018bDmaDevice::ioWrite(IBus* bus, uint32_t addr, uint8_t val) {
    uint32_t offset = addr - m_base;
    if (offset >= 16) return false;

    m_regs[offset] = val;
    if (!m_bus) m_bus = bus;  // Use explicit DMA bus if set, fall back to I/O bus

    // $D702: ADDRBANK clears ADDRMB's upper 5 bits, and updates the lower bits of ADDRMB
    //  to match ADDRBANK's upper 3 bits, since on HW they share a register.
    if (offset == 0x02) {
        m_regs[0x04] = (val & 0x70) >> 4;
    }

    // $D704: ADDRMB should also set the upper 3 bits of ADDRBANK, since on HW they share a register.
    if (offset == 0x04) {
        m_regs[0x02] = (m_regs[0x02] & 0x8F) | ((val & 0x07) << 4);
    }

    // $D700: ADDRLSBTRIG — write triggers C65-compatible DMA execution, clears ADDRMB.7-3
    if (offset == 0x00) {
        m_enhancedMode = false;
        m_listMapped = m_inline = false;
        m_regs[0x04] &= 0x07;
        m_regs[0x05] = val; // update ETRIG's value to match
        startDma();
    }

    // $D705: ETRIG — write triggers Enhanced DMA (flat 28-bit address)
    else if (offset == 0x05) {
        m_enhancedMode = true;
        m_listMapped = m_inline = false;
        m_regs[0x00] = val; // update ADDRLSBTRIG's value to match
        startDma();
    }

    // $D706: ETRIGMAPD — Enhanced DMA with the list read through the CPU's
    // memory map (each byte, as gs4510.vhdl's resolve_address does)
    else if (offset == 0x06) {
        m_enhancedMode = true;
        m_listMapped = m_cpuBus != nullptr || m_mapController != nullptr;
        m_inline = false;
        m_regs[0x00] = m_regs[0x05] = val;
        startDma();
    }

    // $D707: ETRIGINLINE — Enhanced DMA, the list inline at the PC (after
    // this write), read through the CPU's map; the CPU continues after it
    else if (offset == 0x07) {
        if (m_getPc && m_cpuBus) {
            m_enhancedMode = true;
            m_listMapped = m_inline = true;
            beginDma((m_dmaListAddr & 0x0FFF0000) | m_getPc());
        }
    }

    return true;
}

void F018bDmaDevice::tick(uint64_t /*cycles*/) {
    if (!m_dmaActive) return;
    tickOneByte();
}

// ---------------------------------------------------------------------------
// DMA initiation: assemble list address, read first job
// ---------------------------------------------------------------------------

void F018bDmaDevice::startDma() {
    if (!m_bus) return;

    // Assemble 28-bit DMA list address from registers.
    uint32_t addr_low = m_enhancedMode ? m_regs[0x05] : m_regs[0x00];
    uint32_t addr_mid = m_regs[0x01];
    uint32_t addr_bank = m_regs[0x02] & 0x7F; // exclude I/O flag
    uint32_t addr_upper = m_regs[0x04] >> 3; // drop lower 3 bits since they overlap

    beginDma((addr_low) | (addr_mid << 8) | (addr_bank << 16) | (addr_upper << 23));
}

void F018bDmaDevice::beginDma(uint32_t listAddr) {
    if (!m_bus) return;
    m_dmaListAddr = listAddr & 0x0FFFFFFF;
    m_wait = WAIT_NONE;
    m_finishAfterWait = false;
    // Every trigger takes the list format from $D703 (gs4510.vhdl: "use
    // pre-set F018A/B mode"); options $0A/$0B change it from there
    m_jobIsF018b = (m_regs[0x03] & 0x01) != 0;

    // Reset inherited options for a new DMA trigger
    m_transparency = 0x100; // disabled by default
    m_transparencyVal = 0;
    m_inheritSrcMB = 0; m_inheritSrcMBset = false;
    m_inheritDstMB = 0; m_inheritDstMBset = false;
    memset(&m_srcLine, 0, sizeof(m_srcLine));
    memset(&m_dstLine, 0, sizeof(m_dstLine));
    // Reset spiral mode
    m_spiralMode.enabled = false;
    m_spiralMode.phase = 0;
    m_spiralMode.bytesInPhase = 1;
    m_spiralMode.bytesPhaseStep = 0;

    // Read and begin the first job
    if (!fetchAndBeginNextJob()) {
        setDmaActive(false);
        if (m_inline && m_setPc) m_setPc((uint16_t)m_dmaListAddr);
        m_inline = false;
        return;
    }

    setDmaActive(true);
}

// ---------------------------------------------------------------------------
// Read one job from m_dmaListAddr, advance the pointer, set up execution
// ---------------------------------------------------------------------------

bool F018bDmaDevice::fetchAndBeginNextJob() {
    if (!m_bus) return false;

    uint32_t addr = m_dmaListAddr;

    DmaJob job = {};
    job.srcSkipRate = 0x0100;
    job.dstSkipRate = 0x0100;
    // Inherit megabyte settings from previous jobs in the chain
    job.srcMB = m_inheritSrcMB; job.srcMBset = m_inheritSrcMBset;
    job.dstMB = m_inheritDstMB; job.dstMBset = m_inheritDstMBset;

    if (m_enhancedMode) {
        parseJobOptions(addr, job);
    }

    // Update inherited values for next chained job
    if (job.srcMBset) { m_inheritSrcMB = job.srcMB; m_inheritSrcMBset = true; }
    if (job.dstMBset) { m_inheritDstMB = job.dstMB; m_inheritDstMBset = true; }

    job.commandLsb = listRead(addr + 0);

    uint8_t count_lo = listRead(addr + 1);
    uint8_t count_hi = listRead(addr + 2);
    job.count = count_lo | (count_hi << 8);

    uint8_t src_lo = listRead(addr + 3);
    uint8_t src_mid = listRead(addr + 4);
    uint8_t src_bankflags = listRead(addr + 5);
    job.srcAddr = src_lo | (src_mid << 8) | ((src_bankflags & 0x0F) << 16);
    job.srcFlags = (src_bankflags >> 4) & 0x0F;

    uint8_t dst_lo = listRead(addr + 6);
    uint8_t dst_mid = listRead(addr + 7);
    uint8_t dst_bankflags = listRead(addr + 8);
    job.dstAddr = dst_lo | (dst_mid << 8) | ((dst_bankflags & 0x0F) << 16);
    job.dstFlags = (dst_bankflags >> 4) & 0x0F;

    // The format from the trigger's $D703, or an option $0A/$0B since (#447)
    const bool f018b = m_jobIsF018b;
    uint32_t jobSize = f018b ? 12 : 11;

    if (f018b) {
        job.commandMsb = listRead(addr + 9);
        uint8_t mod_lo = listRead(addr + 10);
        uint8_t mod_hi = listRead(addr + 11);
        job.modulo = mod_lo | (mod_hi << 8);
    } else {
        job.commandMsb = 0x00;
        uint8_t mod_lo = listRead(addr + 9);
        uint8_t mod_hi = listRead(addr + 10);
        job.modulo = mod_lo | (mod_hi << 8);
    }

    addr += jobSize;

    // Advance list address past this job
    m_dmaListAddr = addr & 0x0FFFFFFF;
    syncListAddrToRegs();

    // Store chain bit for when this job finishes
    m_hasChain = (job.commandLsb & 0x04) != 0;

    // Set up execution state from job
    // Per gs4510.vhdl: count of 0 means 65536 bytes
    m_bytesRemaining = job.count ? job.count : 0x10000;
    m_currentOp = static_cast<DmaOperation>(job.commandLsb & 0x03);

    // Extend 20-bit addresses to 28-bit using megabyte register.
    // Per gs4510.vhdl DMAgicGetReady:
    //   F018B: addr(27:20) = (reg_src_mb + bank_byte(6:4)) & 0xFF, addr(19:16) = bank_byte(3:0)
    //   F018A: addr(27:20) = reg_src_mb,                            addr(19:16) = bank_byte(3:0)
    // In F018A, bank_byte bits 6:4 are direction/modulo/hold flags, not address bits.
    uint32_t srcMB, dstMB;
    if (f018b) {
        srcMB = (uint32_t)((m_inheritSrcMB + (job.srcFlags & 0x07)) & 0xFF) << 20;
        dstMB = (uint32_t)((m_inheritDstMB + (job.dstFlags & 0x07)) & 0xFF) << 20;
    } else {
        srcMB = (uint32_t)m_inheritSrcMB << 20;
        dstMB = (uint32_t)m_inheritDstMB << 20;
    }
    m_srcBase = (job.srcAddr & 0x0FFFFF) | srcMB;
    m_dstBase = (job.dstAddr & 0x0FFFFF) | dstMB;

    m_srcStep = job.srcSkipRate ? job.srcSkipRate : 0x0100;
    m_dstStep = job.dstSkipRate ? job.dstSkipRate : 0x0100;
    m_fillByte = job.srcAddr & 0xFF;  // For fill ops

    // I/O visibility — bank byte bit 7 (bit 3 of srcFlags/dstFlags)
    m_srcIo = (job.srcFlags & 0x08) != 0;
    m_dstIo = (job.dstFlags & 0x08) != 0;

    // Direction, hold, and modulo — per gs4510.vhdl lines 5946-5965:
    //   F018B: direction from command LSB bits 4-5, hold/modulo from subcommand individual bits
    //   F018A: direction/modulo/hold from bank byte bits 6/5/4
    if (f018b) {
        m_srcDir    = (job.commandLsb & 0x10) != 0;  // command bit 4
        m_dstDir    = (job.commandLsb & 0x20) != 0;  // command bit 5
        m_srcHold   = (job.commandMsb & 0x02) != 0;  // subcommand bit 1
        m_dstHold   = (job.commandMsb & 0x08) != 0;  // subcommand bit 3
        // MODULO is experimental (not in real hardware) — only enable if experimental ops are on
        m_srcModulo = m_experimentalDmaOps && ((job.commandMsb & 0x01) != 0);  // subcommand bit 0
        m_dstModulo = m_experimentalDmaOps && ((job.commandMsb & 0x04) != 0);  // subcommand bit 2
    } else {
        m_srcDir    = (job.srcFlags & 0x04) != 0;    // bank byte bit 6
        m_dstDir    = (job.dstFlags & 0x04) != 0;    // bank byte bit 6
        m_srcHold   = (job.srcFlags & 0x01) != 0;    // bank byte bit 4
        m_dstHold   = (job.dstFlags & 0x01) != 0;    // bank byte bit 4
        // MODULO is experimental (not in real hardware) — only enable if experimental ops are on
        m_srcModulo = m_experimentalDmaOps && ((job.srcFlags & 0x02) != 0);    // bank byte bit 5
        m_dstModulo = m_experimentalDmaOps && ((job.dstFlags & 0x02) != 0);    // bank byte bit 5
    }

    // MIX minterms — 4 boolean masks derived from command/subcommand bits 4-7.
    // F018A: bits 4-7 of command byte; F018B: bits 4-7 of subcommand byte.
    if (m_currentOp == DMA_MIX) {
        uint8_t mintermBits = f018b ? job.commandMsb : job.commandLsb;
        m_minterms[0] = (mintermBits & 0x10) ? 0xFF : 0x00;  // ~src & ~dst
        m_minterms[1] = (mintermBits & 0x20) ? 0xFF : 0x00;  // ~src &  dst
        m_minterms[2] = (mintermBits & 0x40) ? 0xFF : 0x00;  //  src & ~dst
        m_minterms[3] = (mintermBits & 0x80) ? 0xFF : 0x00;  //  src &  dst
    }

    // NOTE: Real MEGA65 hardware does NOT generate IRQs from DMAgic.
    // Command bit 3 is reserved/unused. Hypervisor handles interrupt scheduling separately.
    // m_irqOnDone = (job.commandLsb & 0x08) != 0;  // DISABLED per issue #101

    // Modulo mode: count LSB = columns, count MSB = rows, modulo value from job
    // NOTE: MODULO is not supported in real MEGA65 hardware (pre-PR #887), enable only if experimental ops are on
    m_moduloActive = m_experimentalDmaOps && (m_srcModulo || m_dstModulo);
    if (m_moduloActive) {
        m_colLimit = (job.count & 0xFF) ? (job.count & 0xFF) : 256;
        m_rowLimit = (job.count >> 8) ? (job.count >> 8) : 256;
        m_colCounter = 0;
        m_rowCounter = 0;
        m_moduloValue = job.modulo;
        // Override bytesRemaining — modulo uses its own counters
        m_bytesRemaining = (uint32_t)m_colLimit * m_rowLimit;
    } else if (m_srcModulo || m_dstModulo) {
        // Modulo requested but experimental ops disabled — use standard addressing
        m_bytesRemaining = job.count ? job.count : 65536;
    }

    // Issue #3 Fix: Line mode and modulo addressing are mutually exclusive.
    // If both would be enabled for a channel, disable line mode (modulo takes precedence).
    if (m_moduloActive) {
        if (m_srcModulo && (m_srcLine.slopeType & 0x80)) {
            // Source has both modulo and line mode enabled — disable line mode
            m_srcLine.slopeType &= ~0x80;
        }
        if (m_dstModulo && (m_dstLine.slopeType & 0x80)) {
            // Destination has both modulo and line mode enabled — disable line mode
            m_dstLine.slopeType &= ~0x80;
        }
    }

    // Set up transparency for this job
    m_transparency = (m_transparency & 0x100) | m_transparencyVal;

    m_srcAccum = 0;
    m_dstAccum = 0;

    // Zero-length job: chain immediately if possible.
    // Real hardware has no chain depth limit; we trust that valid programs don't have
    // circular chains. If a circular chain is encountered, it will simply consume cycles
    // until interrupted by an external event or the program is forcibly terminated.
    if (m_bytesRemaining == 0) {
        if (m_hasChain) {
            return fetchAndBeginNextJob();
        } else {
            setDmaActive(false);
            return false;
        }
    }

    return true;
}

// ---------------------------------------------------------------------------
// Process one byte of the current DMA operation
// ---------------------------------------------------------------------------

uint8_t F018bDmaDevice::dmaRead(uint32_t addr, bool ioFlag) {
    // When I/O flag is set and address is in $xDxxx range (lower 16 bits),
    // route through IORegistry for $D000-$DFFF I/O register access.
    if (ioFlag && m_ioRegistry && ((addr & 0xF000) == 0xD000)) {
        uint8_t val = 0xFF;
        uint32_t ioAddr = addr & 0xFFFF;
        if (m_ioRegistry->dispatchRead(m_bus, ioAddr, &val))
            return val;
    }
    return m_bus->read8(addr);
}

void F018bDmaDevice::dmaWrite(uint32_t addr, uint8_t val, bool ioFlag) {
    if (ioFlag && m_ioRegistry && ((addr & 0xF000) == 0xD000)) {
        uint32_t ioAddr = addr & 0xFFFF;
        if (m_ioRegistry->dispatchWrite(m_bus, ioAddr, val))
            return;
    }
    m_bus->write8(addr, val);
}

// Address stepping: normal mode or line drawing mode.
// In line mode (slopeType bit 7 set), uses Bresenham-like slope accumulator
// to trace lines across VIC-IV 8×8 card-based pixel addresses
// (gs4510.vhdl; the slope accumulator as xemu's dma65.c address_stepping()).
void F018bDmaDevice::stepAddress(uint32_t& accum, uint32_t base,
                                  uint16_t step, bool hold, bool dir,
                                  LineMode& lm) {
    if (hold) return;

    if (!(lm.slopeType & 0x80)) {
        // Normal addressing: fixed-point accumulator step
        // Check for spiral mode (applies to destination only during copy)
        if (m_spiralMode.enabled && accum == m_dstAccum) {
            // Spiral pattern: +1 (right), +40 (down), -1 (left), -40 (up), repeat
            static const int32_t spiralSteps[] = { 1, 40, -1, -40 };
            int32_t spiralStep = spiralSteps[m_spiralMode.phase];

            accum += spiralStep;

            // Increment counter within current phase
            m_spiralMode.bytesPhaseStep++;
            if (m_spiralMode.bytesPhaseStep >= m_spiralMode.bytesInPhase) {
                m_spiralMode.bytesPhaseStep = 0;
                m_spiralMode.phase = (m_spiralMode.phase + 1) & 3;

                // Increase bytesInPhase every 2 phase transitions (after up phase)
                if (m_spiralMode.phase == 0) {
                    m_spiralMode.bytesInPhase++;
                }
            }
            return;
        }

        if (dir) accum -= step;
        else     accum += step;
        return;
    }

    // Line Drawing Mode (LDM), as gs4510.vhdl steps dmagic_dest_addr: the
    // card checks look at the whole address (the job's start + the steps so
    // far, 8 fraction bits: X within the card at bits 10-8, Y at 13-11), and
    // before the step. A pixel past a card's last column or row also adds
    // the X or Y column bytes.
    lm.slopeAccum += lm.slope;
    const bool minor = lm.slopeAccum >= 0x10000;
    if (minor) lm.slopeAccum -= 0x10000;
    int dx = 0, dy = 0;
    if (lm.slopeType & 0x40) {
        dy = 1;                                        // Y major (always forward)
        if (minor) dx = (lm.slopeType & 0x20) ? -1 : 1;
    } else {
        dx = 1;                                        // X major
        if (minor) dy = (lm.slopeType & 0x20) ? -1 : 1;
    }
    const uint32_t at = accum + (base << 8);
    if (dx > 0)      accum += 0x100 + (((at & 0x700) == 0x700) ? lm.xCol : 0);
    else if (dx < 0) accum -= 0x100 + (((at & 0x700) == 0) ? lm.xCol : 0);
    if (dy > 0)      accum += 0x800 + (((at & 0x3800) == 0x3800) ? lm.yCol : 0);
    else if (dy < 0) accum -= 0x800 + (((at & 0x3800) == 0) ? lm.yCol : 0);
}

uint8_t F018bDmaDevice::listRead(uint32_t addr) const {
    if (m_listMapped) {
        if (m_cpuBus) return m_cpuBus->read8(addr & 0xFFFF);
        if (m_mapController) return m_bus->read8(m_mapController->resolvePhysical(addr & 0xFFFF));
    }
    return m_bus->read8(addr);
}

void F018bDmaDevice::tickOneByte() {
    // The floppy and SID modes' pauses (gs4510.vhdl DMAgicCopyFloppyWrite,
    // DMAgicFillPauseForFloppyWait, DMAgicFillPauseForSIDWait)
    if (m_wait != WAIT_NONE) {
        const uint64_t now = clocks();
        switch (m_wait) {
            case WAIT_CLOCK:
            case WAIT_FLOPPY_GAP:
            case WAIT_FLOPPY_EDGE:
                if (now < m_waitUntil) return;
                // an edge sets floppy_last_gap; the timeout leaves it
                if (m_wait == WAIT_FLOPPY_EDGE) m_floppyLastGap = m_floppyNextGap;
                if (m_wait != WAIT_CLOCK) m_fillByte = (uint8_t)(m_floppyLastGap >> 1);
                break;
            case WAIT_SID:
                if (sidToggle(now) == m_lastSidToggle) return;
                m_lastSidToggle = sidToggle(now);
                m_fillByte = m_sidSample ? m_sidSample() : 0;
                break;
            default: break;
        }
        m_wait = WAIT_NONE;
        if (m_finishAfterWait) { m_finishAfterWait = false; finishJob(); return; }
    }
    if (!m_bus || m_bytesRemaining == 0) {
        setDmaActive(false);
        return;
    }

    // A copy or fill byte waits while an audio DMA fetch is in flight
    if ((m_currentOp == DMA_COPY || m_currentOp == DMA_FILL) && m_audioBusy && m_audioBusy()) return;

    // gs4510.vhdl steps the whole 28.8 address (dmagic_src_addr +/- skip)
    // but keeps its megabyte part (35..28): the offset wraps within the
    // job's megabyte. The accumulator is the signed distance travelled, in
    // 256ths: a downwards job takes it below 0, and its two's complement
    // wraps the same way (#576).
    uint32_t srcAddr = (m_srcBase & 0x0FF00000) | ((m_srcBase + (m_srcAccum >> 8)) & 0x000FFFFF);
    uint32_t dstAddr = (m_dstBase & 0x0FF00000) | ((m_dstBase + (m_dstAccum >> 8)) & 0x000FFFFF);

    switch (m_currentOp) {
        case DMA_COPY: {
            uint8_t byte = dmaRead(srcAddr, m_srcIo);
            if (m_floppyMode) {
                // Write flux: the byte is half the gap to the next pulse, and
                // nothing goes to the destination
                if (m_clocks) {
                    const uint64_t at = m_floppyChain ? m_waitUntil : clocks();
                    if (m_floppyWrite) m_floppyWrite(at);
                    m_wait = WAIT_CLOCK;
                    m_waitUntil = at + 2u * byte + 1;
                    m_floppyChain = true;
                }
                break;
            }
            // Transparency: skip write if byte matches transparent value
            if ((unsigned)byte != m_transparency)
                dmaWrite(dstAddr, byte, m_dstIo);
            break;
        }
        case DMA_FILL: {
            dmaWrite(dstAddr, m_fillByte, m_dstIo);
            break;
        }
        case DMA_SWAP: {
            if (!m_experimentalDmaOps) {
                // Real MEGA65 hardware doesn't support SWAP — abort like the real device
                setDmaActive(false);
                break;
            }
            uint8_t s = dmaRead(srcAddr, m_srcIo);
            uint8_t d = dmaRead(dstAddr, m_dstIo);
            dmaWrite(dstAddr, s, m_dstIo);
            dmaWrite(srcAddr, d, m_srcIo);
            break;
        }
        case DMA_MIX: {
            if (!m_experimentalDmaOps) {
                // Real MEGA65 hardware doesn't support MIX — abort like the real device
                setDmaActive(false);
                break;
            }
            // MINTERM: combine source and dest using 4 boolean masks
            uint8_t s = dmaRead(srcAddr, m_srcIo);
            uint8_t d = dmaRead(dstAddr, m_dstIo);
            uint8_t result = (( s) & ( d) & m_minterms[3])
                           | (( s) & (~d) & m_minterms[2])
                           | ((~s) & ( d) & m_minterms[1])
                           | ((~s) & (~d) & m_minterms[0]);
            dmaWrite(dstAddr, result, m_dstIo);
            break;
        }
    }

    // Advance addresses (normal or line drawing mode)
    if (!m_srcHold)
        stepAddress(m_srcAccum, m_srcBase, m_srcStep, m_srcHold, m_srcDir, m_srcLine);
    if (!m_dstHold)
        stepAddress(m_dstAccum, m_dstBase, m_dstStep, m_dstHold, m_dstDir, m_dstLine);

    // Modulo addressing: at end of each row, add modulo value to affected channels
    if (m_moduloActive) {
        m_colCounter++;
        if (m_colCounter >= m_colLimit) {
            m_colCounter = 0;
            m_rowCounter++;
            if (m_rowCounter >= m_rowLimit) {
                m_bytesRemaining = 0;
            } else {
                // Add modulo value (as fixed-point) to channels with modulo enabled
                if (m_srcModulo) m_srcAccum += (uint32_t)m_moduloValue << 8;
                if (m_dstModulo) m_dstAccum += (uint32_t)m_moduloValue << 8;
            }
        }
    }

    if (m_bytesRemaining > 0) m_bytesRemaining--;

    // Between FILL bytes the floppy and SID modes wait for the next gap or sample
    if (m_bytesRemaining > 0 && m_currentOp == DMA_FILL && m_clocks) {
        const uint64_t now = clocks();
        // (the gap counter times out every 4096 clocks with no flux: its
        // strobe lasts one clock, so the byte just written used it up)
        if (m_floppyMode) {
            // The next edge from the drive ($0E skips gaps of $FF); with no
            // flux, the gap counter's timeout
            uint64_t at = now, edge;
            uint16_t gap;
            bool flux = false;
            for (int i = 0; m_flux && i < 1000 && (flux = m_flux(at, edge, gap)); i++) {
                if (!(m_floppyIgnoreFF && gap == 0xFF)) break;
                at = edge;
            }
            if (flux && !(m_floppyIgnoreFF && gap == 0xFF)) {
                m_wait = WAIT_FLOPPY_EDGE;
                m_waitUntil = edge;
                m_floppyNextGap = gap;
            } else {
                m_wait = WAIT_FLOPPY_GAP;
                m_waitUntil = (now / FLOPPY_GAP_TIMEOUT + 1) * FLOPPY_GAP_TIMEOUT;
            }
        }
        if (m_sidMode && sidToggle(now) == m_lastSidToggle) m_wait = WAIT_SID;
    }

    if (m_bytesRemaining == 0) {
        if (m_wait == WAIT_CLOCK) { m_finishAfterWait = true; return; }
        finishJob();
    }
}

void F018bDmaDevice::finishJob() {
    m_floppyChain = false;
    {
        // NOTE: Real MEGA65 hardware does NOT generate IRQs from DMAgic completion.
        // The hypervisor handles interrupt scheduling separately.
        // If an external agent needs to know DMA is done, they check isHaltRequested().

        // Current job done — if chain bit was set, read next job from list
        if (m_hasChain) {
            if (!fetchAndBeginNextJob()) {
                setDmaActive(false);
            }
        } else {
            // Last job in chain: reset enhanced options (dmagic_reset_options)
            m_inheritSrcMB = 0; m_inheritSrcMBset = false;
            m_inheritDstMB = 0; m_inheritDstMBset = false;
            m_floppyMode = m_floppyIgnoreFF = m_sidMode = false;
            setDmaActive(false);
            // An inline job: the CPU continues after the list
            if (m_inline && m_setPc) m_setPc((uint16_t)m_dmaListAddr);
            m_inline = false;
        }
    }
}

// ---------------------------------------------------------------------------
// Enhanced DMA option parsing
// ---------------------------------------------------------------------------

void F018bDmaDevice::parseJobOptions(uint32_t& addr, DmaJob& job) {
    if (!m_bus) return;

    // Parse enhanced DMA options. Limit to 128 to prevent infinite loop
    // if memory has no $00 terminator.
    for (int optCount = 0; optCount < 128; ++optCount) {
        uint8_t option = listRead(addr);
        addr++;

        if (option == 0x00) break;

        if (option & 0x80) {
            // Options $80-$FF: parameterized (consume one argument byte)
            uint8_t arg = listRead(addr);
            addr++;

            switch (option) {
                case 0x80: job.srcMB = arg; job.srcMBset = true; break;
                case 0x81: job.dstMB = arg; job.dstMBset = true; break;
                case 0x82: job.srcSkipRate = (job.srcSkipRate & 0xFF00) | arg; break;
                case 0x83: job.srcSkipRate = (job.srcSkipRate & 0x00FF) | (arg << 8); break;
                case 0x84: job.dstSkipRate = (job.dstSkipRate & 0xFF00) | arg; break;
                case 0x85: job.dstSkipRate = (job.dstSkipRate & 0x00FF) | (arg << 8); break;
                case 0x86: m_transparencyVal = arg; break;
                // Line Drawing Mode — destination
                case 0x87: m_dstLine.xCol = (m_dstLine.xCol & 0xFF0000) | ((uint32_t)arg << 8); break;
                case 0x88: m_dstLine.xCol = (m_dstLine.xCol & 0x00FF00) | ((uint32_t)arg << 16); break;
                case 0x89: m_dstLine.yCol = (m_dstLine.yCol & 0xFF0000) | ((uint32_t)arg << 8); break;
                case 0x8A: m_dstLine.yCol = (m_dstLine.yCol & 0x00FF00) | ((uint32_t)arg << 16); break;
                case 0x8B: m_dstLine.slope = (m_dstLine.slope & 0xFF00) | arg; break;
                case 0x8C: m_dstLine.slope = (m_dstLine.slope & 0x00FF) | ((uint16_t)arg << 8); break;
                case 0x8D: m_dstLine.slopeAccum = (m_dstLine.slopeAccum & 0xFF00) | arg; break;
                case 0x8E: m_dstLine.slopeAccum = (m_dstLine.slopeAccum & 0x00FF) | ((uint16_t)arg << 8); break;
                case 0x8F: m_dstLine.slopeType = arg; break;
                // Line Drawing Mode — source
                case 0x97: m_srcLine.xCol = (m_srcLine.xCol & 0xFF0000) | ((uint32_t)arg << 8); break;
                case 0x98: m_srcLine.xCol = (m_srcLine.xCol & 0x00FF00) | ((uint32_t)arg << 16); break;
                case 0x99: m_srcLine.yCol = (m_srcLine.yCol & 0xFF0000) | ((uint32_t)arg << 8); break;
                case 0x9A: m_srcLine.yCol = (m_srcLine.yCol & 0x00FF00) | ((uint32_t)arg << 16); break;
                case 0x9B: m_srcLine.slope = (m_srcLine.slope & 0xFF00) | arg; break;
                case 0x9C: m_srcLine.slope = (m_srcLine.slope & 0x00FF) | ((uint16_t)arg << 8); break;
                case 0x9D: m_srcLine.slopeAccum = (m_srcLine.slopeAccum & 0xFF00) | arg; break;
                case 0x9E: m_srcLine.slopeAccum = (m_srcLine.slopeAccum & 0x00FF) | ((uint16_t)arg << 8); break;
                case 0x9F: m_srcLine.slopeType = arg; break;
                default:   break;
            }
        } else {
            // Options $01-$7F: single-byte flags (no argument)
            switch (option) {
                case 0x06: m_transparency |= 0x100; break;   // disable transparency
                case 0x07: m_transparency &= 0xFF; break;    // enable transparency
                case 0x0A: m_jobIsF018b = false; break;   // F018A list format (11 bytes)
                case 0x0B: m_jobIsF018b = true; break;    // F018B list format (12 bytes), whatever $D703 says (#447)

                // Floppy raw flux (gs4510.vhdl): $0D write (with COPY), $0E
                // read ignoring long gaps, $0F read (with FILL)
                case 0x0D: m_floppyMode = true; break;
                case 0x0E: m_floppyMode = true; m_floppyIgnoreFF = true; break;
                case 0x0F: m_floppyMode = true; m_floppyIgnoreFF = false; break;
                // SID mode: a FILL records the right SID's samples
                case 0x10: m_sidMode = true; break;

                case 0x53:  // Spiral mode
                    m_spiralMode.enabled = true;
                    m_spiralMode.phase = 0;      // Start at right (phase 0)
                    m_spiralMode.bytesInPhase = 1;  // Start with 1 byte per phase
                    m_spiralMode.bytesPhaseStep = 0;  // Reset step counter
                    break;

                default:   break;
            }
        }
    }
}

// Sync m_dmaListAddr back to the register shadow so ioRead reflects the
// current list pointer position (matching gs4510.vhdl reg_dmagic_addr).
void F018bDmaDevice::syncListAddrToRegs() {
    m_regs[0x00] = m_dmaListAddr & 0xFF;
    m_regs[0x05] = m_dmaListAddr & 0xFF;         // ETRIG mirrors LSB
    m_regs[0x01] = (m_dmaListAddr >> 8) & 0xFF;
    // ADDRBANK holds bits 22:16 plus I/O flag in bit 7; preserve the I/O flag
    m_regs[0x02] = (m_regs[0x02] & 0x80) | ((m_dmaListAddr >> 16) & 0x7F);
    // ADDRMB holds bits 27:20; also sync shared bits with ADDRBANK
    m_regs[0x04] = (m_dmaListAddr >> 20) & 0xFF;
}
