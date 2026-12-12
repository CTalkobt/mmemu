#include "vdc_sim.h"
#include "libmem/main/ibus.h"
#include <cstdio>

uint16_t Mega65VdcSim::mapAddress(uint16_t a) {
    // gs4510.vhdl resolve_vdc_to_viciv_address
    const uint32_t line = a / 80u, col = a % 80u;
    return (uint16_t)((line / 8u) * 640u + (line % 8u) + col * 8u);
}

void Mega65VdcSim::reset() {
    m_reg = m_count = 0;
    m_dst = m_src = 0;
}

uint8_t Mega65VdcSim::readRam(uint16_t vdcAddr) const {
    return m_mem ? m_mem->read8(VDC_RAM + mapAddress(vdcAddr)) : 0xFF;
}

void Mega65VdcSim::writeRam(uint16_t vdcAddr, uint8_t v) {
    if (m_mem) m_mem->write8(VDC_RAM + mapAddress(vdcAddr), v);
}

bool Mega65VdcSim::ioPeek(IBus*, uint32_t addr, uint8_t* val) {
    if ((addr & ~1u) != m_base || !active()) return false;
    if (addr == m_base) *val = 0x80;                      // vdc_status
    else *val = m_reg == 0x1F ? readRam(m_dst) : 0xFF;
    return true;
}

bool Mega65VdcSim::ioRead(IBus* bus, uint32_t addr, uint8_t* val) {
    if (!ioPeek(bus, addr, val)) return false;
    // gs4510.vhdl: a reg $1F read takes the shadow byte at the update
    // address and moves the update address on
    if (addr != m_base && m_reg == 0x1F) m_dst++;
    return true;
}

bool Mega65VdcSim::ioWrite(IBus*, uint32_t addr, uint8_t val) {
    if ((addr & ~1u) != m_base || !active()) return false;
    if (addr == m_base) { m_reg = val; return true; }
    switch (m_reg) {
        case 0x12: m_dst = (uint16_t)((m_dst & 0x00FF) | (val << 8)); break;
        case 0x13: m_dst = (uint16_t)((m_dst & 0xFF00) | val); break;
        case 0x20: m_src = (uint16_t)((m_src & 0x00FF) | (val << 8)); break;
        case 0x21: m_src = (uint16_t)((m_src & 0xFF00) | val); break;
        case 0x1F:
            writeRam(m_dst, val);
            m_dst++;
            break;
        case 0x1E:
            // VDCRead (count - 1, source + 1), VDCWrite (destination + 1),
            // until the count is 0
            m_count = val;
            do {
                const uint8_t b = readRam(m_src);
                m_count--;
                m_src++;
                writeRam(m_dst, b);
                m_dst++;
            } while (m_count != 0);
            break;
        default: break;
    }
    return true;
}

void Mega65VdcSim::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = m_base;
    out.addrMask = 0x01;
    char buf[64];
    out.state.push_back({"Active", active() ? "yes ($D710 bit 2)" : "no"});
    std::snprintf(buf, sizeof buf, "$%02X", m_reg);
    out.state.push_back({"Register", buf});
    std::snprintf(buf, sizeof buf, "$%04X -> $%05X", m_dst, VDC_RAM + mapAddress(m_dst));
    out.state.push_back({"Destination", buf});
    std::snprintf(buf, sizeof buf, "$%04X -> $%05X", m_src, VDC_RAM + mapAddress(m_src));
    out.state.push_back({"Source", buf});
}
