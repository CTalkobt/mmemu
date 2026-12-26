#include "c64_bank_controller.h"
#include "map_mmu.h"
#include "libmem/main/sparse_memory_bus.h"

C64BankController::C64BankController(SparseMemoryBus* physBus)
    : m_physBus(physBus)
{
}

void C64BankController::setBasicRom(const uint8_t* data, uint32_t size) {
    m_basicRom  = data;
    m_basicSize = size;
    updateOverlays();
}

void C64BankController::setKernalRom(const uint8_t* data, uint32_t size) {
    m_kernalRom  = data;
    m_kernalSize = size;
    updateOverlays();
}

void C64BankController::setCharRom(const uint8_t* data, uint32_t size) {
    m_charRom  = data;
    m_charSize = size;
    // Char ROM overlay at $D000 is handled via ioRead, not SparseMemoryBus overlays,
    // because it conflicts with I/O device handlers in the same region.
}

void C64BankController::reset() {
    m_portDDR = 0x2F;
    m_portOut = 0x37;  // LORAM=1, HIRAM=1, CHAREN=1 — KERNAL+BASIC visible, I/O active
    m_forceFast = false;
    updateOverlays();
}

bool C64BankController::isBlockMapped(int block) const {
    if (!m_mapMmu) return false;
    return m_mapMmu->getMapState().enables & (1 << block);
}

int C64BankController::pageSource(int page, const uint8_t** rom) const {
    const uint32_t addr = (uint32_t)page << 8;
    // a whole page of ROM at `off`, or "can't say" if the ROM is too short
    auto from = [&](const uint8_t* data, uint32_t size, uint32_t off) {
        if (!data || off + 0x100 > size) return -1;
        *rom = data + off;
        return 1;
    };
    if (addr < 0x8000) return 0;
    if (addr >= 0xD000 && addr <= 0xDFFF) return -1;      // character ROM / I/O
    if (inHypervisor() && addr < 0xE000) return 0;
    const uint8_t d030val = d030();
    if (addr <= 0x9FFF) {
        if (isBlockMapped(4) || !(d030val & 0x08)) return 0;
        if (!m_fullRom) return 0;
        return from(m_fullRom, m_fullRomSize, addr);
    }
    if (addr <= 0xBFFF) {
        if (isBlockMapped(5) || !((d030val & 0x10) || (hiram() && loram()))) return 0;
        if (m_fullRom) return from(m_fullRom, m_fullRomSize, addr);
        if (m_basicRom) return from(m_basicRom, m_basicSize, addr - 0xA000);
        return 0;
    }
    if (addr <= 0xCFFF) {
        if (isBlockMapped(6) || !(d030val & 0x20)) return 0;
        if (!m_fullRom) return 0;
        return from(m_fullRom, m_fullRomSize, addr);
    }
    // $E000-$FFFF
    if (isBlockMapped(7) || !((d030val & 0x80) || hiram())) return 0;
    if (m_fullRom) return from(m_fullRom, m_fullRomSize, addr);
    if (m_kernalRom) return from(m_kernalRom, m_kernalSize, addr - 0xE000);
    return 0;
}

void C64BankController::updateOverlays() {
    if (m_onChange) m_onChange();
    // BASIC ROM overlay handled via ioRead() — see above.

    // KERNAL and BASIC ROM overlays are now handled via ioRead() interception,
    // not SparseMemoryBus overlays.  This ensures bank switching (changing $01)
    // doesn't destroy ROM data — reads dynamically select ROM vs RAM.

    // Note: Char ROM at $D000 is NOT managed via overlays because it conflicts
    // with I/O handlers. It's served via ioRead() when CHAREN=0.
}

bool C64BankController::ioRead(IBus* /*bus*/, uint32_t addr, uint8_t* val) {
    // CPU I/O port: $00 (DDR), $01 (port), only while block 0 is not MAP'd
    // (gs4510.vhdl: long_address $0000000/$0000001 and reg_map_low(0)='0').
    // The C65 DOS maps its own RAM there and keeps a pointer at $00/$01.
    if (addr <= 0x0001 && isBlockMapped(0)) return false;
    if (addr == 0x0000) {
        *val = m_portDDR;
        return true;
    }
    if (addr == 0x0001) {
        // Output bits come from latch, input bits float high
        *val = effectivePort();
        return true;
    }

    if (const uint8_t* rom = romAt(addr)) {
        *val = *rom;
        return true;
    }
    return false;
}

const uint8_t* C64BankController::romAt(uint32_t addr) const {
    // In hypervisor mode, ROM banking is disabled except for block 7 ($E000-$FFFF)
    // which KERNAL uses via the trampoline to fetch boot vectors.
    if (inHypervisor() && addr < 0xE000) return nullptr;
    // No ROM below $8000: return before the $D030 query (every RAM read
    // while the bus is observed comes here)
    if (addr < 0x8000) return nullptr;

    // Character ROM: $D000-$DFFF when HIRAM=1 && CHAREN=0 && block 6 not MAP'd
    if (addr >= 0xD000 && addr <= 0xDFFF) {
        if (!m_ioForced && hiram() && !charen() && m_charRom && !isBlockMapped(6)) {
            uint32_t off = (addr - 0xD000) & (m_charSize - 1);
            return &m_charRom[off];
        }
        return nullptr;
    }

    // C65 ROM banking via $D030 (VIC-III) and C64 $01 port.
    // MAP block mapping overrides both — if block is MAP'd, ROM is not visible.
    // The C65 ROM is a flat 128KB image; CPU address maps 1:1 to file offset.
    uint8_t d030val = d030();

    // $D030 ROM banking regions (C65/MEGA65):
    //   ROM8  (bit 3): $8000-$9FFF → rom offset $8000
    //   ROMA  (bit 4): $A000-$BFFF → rom offset $A000
    //   ROMC  (bit 5): $C000-$CFFF → rom offset $C000
    //   ROME  (bit 7): $E000-$FFFF → rom offset $E000

    // ROM8: $8000-$9FFF (block 4)
    if (addr >= 0x8000 && addr <= 0x9FFF && !isBlockMapped(4)) {
        if (d030val & 0x08) {
            uint32_t off = addr - 0x8000;
            if (m_fullRom && off + 0x8000 < m_fullRomSize)
                { return &m_fullRom[off + 0x8000]; }
        }
    }

    // BASIC / ROMA: $A000-$BFFF (block 5)
    if (addr >= 0xA000 && addr <= 0xBFFF && !isBlockMapped(5)) {
        if ((d030val & 0x10) || (hiram() && loram())) {
            uint32_t off = addr - 0xA000;
            if (m_fullRom && off + 0xA000 < m_fullRomSize)
                { return &m_fullRom[off + 0xA000]; }
            if (m_basicRom && off < m_basicSize)
                { return &m_basicRom[off]; }
        }
    }

    // ROMC: $C000-$CFFF (block 6, lower half)
    if (addr >= 0xC000 && addr <= 0xCFFF && !isBlockMapped(6)) {
        if (d030val & 0x20) {
            uint32_t off = addr - 0xC000;
            if (m_fullRom && off + 0xC000 < m_fullRomSize)
                { return &m_fullRom[off + 0xC000]; }
        }
    }

    // KERNAL / ROME: $E000-$FFFF (block 7)
    if (addr >= 0xE000 && addr <= 0xFFFF && !isBlockMapped(7)) {
        if ((d030val & 0x80) || hiram()) {
            // Both $01 HIRAM and $D030 ROME select the C64 KERNAL at ROM offset
            // $E000 (phys $2E000), per gs4510.vhdl. The C65 KERNAL at $3E000 is
            // only reachable via MAP.
            if (m_fullRom && addr < m_fullRomSize)
                { return &m_fullRom[addr]; }
            uint32_t off = addr - 0xE000;
            if (m_kernalRom && off < m_kernalSize)
                { return &m_kernalRom[off]; }
        }
    }

    return nullptr;
}

bool C64BankController::romPhysical(uint32_t addr, uint32_t* phys) const {
    if (!m_romPhysKnown || !m_fullRom) return false;
    const uint8_t* rom = romAt(addr & 0xFFFF);
    if (!rom || rom < m_fullRom || rom >= m_fullRom + m_fullRomSize) return false;
    *phys = m_romPhys + (uint32_t)(rom - m_fullRom);
    return true;
}

bool C64BankController::ioWrite(IBus* /*bus*/, uint32_t addr, uint8_t val) {
    // CPU I/O port: $00 (DDR), $01 (port), only while block 0 is not MAP'd
    if (addr <= 0x0001 && isBlockMapped(0)) return false;
    if (addr == 0x0000) {
        // gs4510.vhdl: writing $40/$41 to $00 clears/sets force_fast (full CPU
        // speed, "POKE 0,65") instead of changing the DDR
        if (val == 0x40)      m_forceFast = false;
        else if (val == 0x41) m_forceFast = true;
        else {
            m_portDDR = val;
            updateOverlays();
        }
        return true;
    }
    if (addr == 0x0001) {
        m_portOut = val;
        updateOverlays();
        return true;
    }

    // All other writes fall through (ROM writes go to underlying RAM,
    // I/O writes go to device handlers)
    return false;
}
