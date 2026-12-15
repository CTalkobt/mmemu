#include "sdcard.h"
#include <cstring>
#include <cstdio>

// Status flag bits
static constexpr uint8_t SD_ST_BUSY0     = 0x01;
static constexpr uint8_t SD_ST_BUSY1     = 0x02;
static constexpr uint8_t SD_ST_RESET     = 0x04;
static constexpr uint8_t SD_ST_MAPPED    = 0x08;
static constexpr uint8_t SD_ST_SDHC      = 0x10;
static constexpr uint8_t SD_ST_FSM_ERROR = 0x20;
static constexpr uint8_t SD_ST_ERROR     = 0x40;
static constexpr uint8_t SD_ST_EXT_BUS   = 0x80;

SdCardDevice::SdCardDevice(uint32_t base)
    : m_base(base), m_status(0), m_bufferMapped(false),
      m_sdhcMode(true), m_imageSize(0) {
    std::memset(m_regs, 0, sizeof(m_regs));
    std::memset(m_diskBuf, 0, sizeof(m_diskBuf));
}

void SdCardDevice::reset() {
    std::memset(m_regs, 0, sizeof(m_regs));
    std::memset(m_diskBuf, 0, sizeof(m_diskBuf));
    m_status = SD_ST_SDHC;  // SDHC mode enabled by default
    m_bufferMapped = false;
    m_sdhcMode = true;
    m_fdcSelect = 0x04;     // use_real_floppy0 = 0, use_real_floppy2 = 1
}

bool SdCardDevice::ioRead(IBus* /*bus*/, uint32_t addr, uint8_t* val) {
    uint32_t offset = addr - m_base;

    // Sector buffer at $DE00-$DFFF, while mapped there; otherwise that's the
    // expansion port's I/O1/I/O2 (a cartridge, a SwiftLink)
    if (addr >= 0xDE00 && addr <= 0xDFFF) {
        if (!m_bufferMapped) return false;
        return bufferRead(addr, val);
    }

    if (offset == 0x20) {                   // $D6A0: the floppy drive's lines
        *val = m_floppyLinesRead ? m_floppyLinesRead() : 0xFF;
        return true;
    }
    if (offset == 0x21) {                   // $D6A1: real drives, TARGANY, SILENT
        *val = m_fdcSelect;
        return true;
    }
    if (offset >= 20) return false;

    if (offset == 0x00) {
        // Status register
        *val = m_status;
    } else if (offset == 0x08) {
        // F011 buffer pointer (disk side), low byte
        *val = m_fdcStatus ? (uint8_t)(m_fdcStatus() & 0xFF) : 0;
    } else if (offset == 0x09) {
        // bit 7 BUFSEL; bit 1 F011 sector read but not yet read by the CPU;
        // bit 0 F011 buffer pointer bit 8
        uint16_t f = m_fdcStatus ? m_fdcStatus() : 0;
        *val = (m_regs[0x09] & 0x80) | ((f >> 8) & 0x01) | ((f >> 8) & 0x02);
    } else {
        *val = m_regs[offset];
    }
    return true;
}

bool SdCardDevice::ioWrite(IBus* /*bus*/, uint32_t addr, uint8_t val) {
    uint32_t offset = addr - m_base;

    // Sector buffer at $DE00-$DFFF, while mapped there
    if (addr >= 0xDE00 && addr <= 0xDFFF) {
        if (!m_bufferMapped) return false;
        return bufferWrite(addr, val);
    }

    if (offset == 0x20) {                   // $D6A0: the floppy drive's lines
        if (m_floppyLinesWrite) m_floppyLinesWrite(val);
        return true;
    }
    if (offset == 0x21) {                   // $D6A1
        // a real-drive bit is set at will; cleared only by the hypervisor
        const bool hyp = inHypervisor();
        for (uint8_t bit : {(uint8_t)0x01, (uint8_t)0x04})
            if ((val & bit) || hyp) m_fdcSelect = (uint8_t)((m_fdcSelect & ~bit) | (val & bit));
        m_fdcSelect = (uint8_t)((m_fdcSelect & 0x05) | (val & 0x0A));
        return true;
    }
    if (offset >= 20) return false;

    // Disk image mount flags and start sectors: hypervisor only
    if (offset >= 0x0A && offset <= 0x13 && !inHypervisor()) return true;

    m_regs[offset] = val;

    if (offset == 0x00) {
        // Command register — execute command
        executeCommand(val);
    }

    return true;
}

void SdCardDevice::executeCommand(uint8_t cmd) {
    // Clear error flags on any command
    m_status &= ~(SD_ST_ERROR | SD_ST_FSM_ERROR);

    switch (cmd) {
        case 0x00: // Reset
        case 0x10:
            m_status = SD_ST_RESET | SD_ST_SDHC;
            m_sdhcMode = true;
            // Clear sector address
            m_regs[0x01] = m_regs[0x02] = m_regs[0x03] = m_regs[0x04] = 0;
            break;

        case 0x01: // End reset
        case 0x11:
            m_status = SD_ST_SDHC;  // Clear reset flag, keep SDHC
            break;

        case 0x02: { // Read sector
            uint32_t sector = m_regs[0x01] | (m_regs[0x02] << 8) |
                              (m_regs[0x03] << 16) | (m_regs[0x04] << 24);
            if (!readSector(sector)) {
                m_status |= SD_ST_ERROR;
            }
            break;
        }

        case 0x03: { // Write sector
            uint32_t sector = m_regs[0x01] | (m_regs[0x02] << 8) |
                              (m_regs[0x03] << 16) | (m_regs[0x04] << 24);
            if (!writeSector(sector)) {
                m_status |= SD_ST_ERROR;
            }
            break;
        }

        case 0x40: // Reset bus
            m_status &= ~SD_ST_EXT_BUS;
            break;

        case 0x81: // Map buffer
            m_bufferMapped = true;
            m_status |= SD_ST_MAPPED;
            break;

        case 0x82: // Unmap buffer
            m_bufferMapped = false;
            m_status &= ~SD_ST_MAPPED;
            break;

        case 0xC0: // Select internal SD bus
            m_status &= ~SD_ST_EXT_BUS;
            break;

        case 0xC1: // Select external SD bus
            m_status |= SD_ST_EXT_BUS;
            break;

        case 0x53: { // Flash read — QSPI flash emulation
            // Real MEGA65 reads from QSPI flash (bitstream, ROMs, chargen).
            // We don't emulate flash storage; ROMs are loaded from files at init.
            // Sector 0: return flash ID with card presence flag at $DE71.
            // All other sectors: return $FF (default flash state), matching xemu.
            uint32_t sector = m_regs[0x01] | (m_regs[0x02] << 8) |
                              (m_regs[0x03] << 16) | (m_regs[0x04] << 24);
            if (sector == 0) {
                std::memset(sectorBuffer(), 0, 512);
                sectorBuffer()[0x71] = 0x01; // Card type: SDHC
            } else {
                std::memset(sectorBuffer(), 0xFF, 512);
            }
            break;
        }

        case 0x57: // Write SD card config (ignored in emulation)
            break;

        default:
            // Unknown command — not an error, just ignored
            break;
    }
}

bool SdCardDevice::readSector(uint32_t sector) {
    if (!m_imageFile.is_open()) {
        // No image mounted — return zeros (emulates empty card)
        std::memset(sectorBuffer(), 0, 512);
        return true;
    }

    uint64_t byteOffset = (uint64_t)sector * 512;
    if (byteOffset + 512 > m_imageSize) {
        std::memset(sectorBuffer(), 0, 512);
        return false;
    }

    m_imageFile.seekg(byteOffset);
    m_imageFile.read((char*)sectorBuffer(), 512);
    return m_imageFile.good();
}

bool SdCardDevice::writeSector(uint32_t sector) {
    if (!m_imageFile.is_open()) return false;

    uint64_t byteOffset = (uint64_t)sector * 512;
    if (byteOffset + 512 > m_imageSize) return false;

    m_imageFile.seekp(byteOffset);
    m_imageFile.write((char*)sectorBuffer(), 512);
    m_imageFile.flush();
    return m_imageFile.good();
}

bool SdCardDevice::bufferRead(uint32_t addr, uint8_t* val) const {
    if (!m_bufferMapped) { *val = 0xFF; return true; }
    uint32_t off = addr - 0xDE00;
    if (off < 512) {
        bool sd = inHypervisor() || (m_regs[0x09] & 0x80);
        *val = m_diskBuf[(sd ? 0xE00 : 0xC00) + off];
        return true;
    }
    *val = 0xFF;
    return true;
}

bool SdCardDevice::bufferWrite(uint32_t addr, uint8_t val) {
    if (!m_bufferMapped) return true;
    uint32_t off = addr - 0xDE00;
    if (off < 512) {
        bool sd = inHypervisor() || (m_regs[0x09] & 0x80);
        m_diskBuf[(sd ? 0xE00 : 0xC00) + off] = val;
    }
    return true;
}

bool SdCardDevice::mountImage(const std::string& path) {
    unmount();
    m_imageFile.open(path, std::ios::in | std::ios::out | std::ios::binary);
    m_writable = m_imageFile.is_open();
    if (!m_imageFile.is_open()) {
        // Try read-only
        m_imageFile.open(path, std::ios::in | std::ios::binary);
    }
    if (!m_imageFile.is_open()) return false;

    m_imageFile.seekg(0, std::ios::end);
    m_imageSize = m_imageFile.tellg();
    m_imageFile.seekg(0);
    return true;
}

uint32_t SdCardDevice::mountStartSector(int drive) const {
    const uint8_t* r = m_regs + (drive ? 0x10 : 0x0C);
    return (uint32_t)r[0] | ((uint32_t)r[1] << 8) | ((uint32_t)r[2] << 16) | ((uint32_t)r[3] << 24);
}

bool SdCardDevice::readImage(uint64_t offset, uint8_t* buf, size_t n) {
    if (!m_imageFile.is_open() || offset + n > m_imageSize) return false;
    m_imageFile.clear();
    m_imageFile.seekg(offset);
    m_imageFile.read((char*)buf, n);
    return (size_t)m_imageFile.gcount() == n;
}

bool SdCardDevice::writeImage(uint64_t offset, const uint8_t* buf, size_t n) {
    if (!m_imageFile.is_open() || !m_writable || offset + n > m_imageSize) return false;
    m_imageFile.clear();
    m_imageFile.seekp(offset);
    m_imageFile.write((const char*)buf, n);
    m_imageFile.flush();
    return m_imageFile.good();
}

void SdCardDevice::unmount() {
    if (m_imageFile.is_open()) m_imageFile.close();
    m_imageSize = 0;
    m_writable = false;
}

void SdCardDevice::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = m_base;
    out.addrMask = addrMask();

    out.registers.push_back({"CMD/STATUS", 0x00, m_status, "Status flags / command"});
    out.registers.push_back({"ADDR0", 0x01, m_regs[0x01], "Sector addr byte 0"});
    out.registers.push_back({"ADDR1", 0x02, m_regs[0x02], "Sector addr byte 1"});
    out.registers.push_back({"ADDR2", 0x03, m_regs[0x03], "Sector addr byte 2"});
    out.registers.push_back({"ADDR3", 0x04, m_regs[0x04], "Sector addr byte 3"});

    out.state.push_back({"Mounted", m_imageFile.is_open() ? "yes" : "no"});
    out.state.push_back({"Image Size", std::to_string(m_imageSize) + " bytes"});
    out.state.push_back({"Buffer Mapped", m_bufferMapped ? "yes" : "no"});
    out.state.push_back({"SDHC Mode", m_sdhcMode ? "yes" : "no"});
}
