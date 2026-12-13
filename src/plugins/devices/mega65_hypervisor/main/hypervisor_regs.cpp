#include "hypervisor_regs.h"

HypervisorRegs::HypervisorRegs(MOS45GS02* cpu) : m_cpu(cpu) {}

void HypervisorRegs::reset() {
    m_features = FEATURES_RESET;
    m_cpu->flat32().enabled = (m_features & 0x02) != 0;
    m_deferRequest = m_deferHeld = false;
    m_deferUntil = 0;
}

bool HypervisorRegs::interruptsDeferred() const {
    // gs4510.vhdl: while irq_defer_request is 1 the counter is held at 65535
    // and irq_defer_active keeps its value; once it is 0, active until the
    // counter runs out
    if (m_deferRequest) return m_deferHeld;
    return m_hooks.now && m_hooks.now() < m_deferUntil;
}

bool HypervisorRegs::ioRead(IBus* /*bus*/, uint32_t addr, uint8_t* val) {
    if ((addr & ~(uint32_t)0x3F) != 0xD640) return false;
    uint8_t off = addr & 0x3F;

    // In user mode the hypervisor registers are not decoded (gs4510.vhdl
    // reads them only with hypervisor_mode = 1): a real MEGA65 reads $00
    if (!m_cpu->isHypervisor()) {
        *val = 0x00;
        return true;
    }

    auto& h = m_cpu->hyperState();
    switch (off) {
        case 0x00: *val = h.regA;   break; // $D640
        case 0x01: *val = h.regX;   break; // $D641
        case 0x02: *val = h.regY;   break; // $D642
        case 0x03: *val = h.regZ;   break; // $D643
        case 0x04: *val = h.regB;   break; // $D644
        case 0x05: *val = h.spl;    break; // $D645
        case 0x06: *val = h.sph;    break; // $D646
        case 0x07: *val = h.pflags; break; // $D647
        case 0x08: *val = h.pc & 0xFF; break; // $D648 PCL
        case 0x09: *val = (h.pc >> 8) & 0xFF; break; // $D649 PCH
        // $D64A-$D64F use the MAP instruction's A/X/Y/Z encoding (gs4510.vhdl)
        case 0x0A: *val = ((h.mapOffsetLow >> 16) & 0x0F) | ((h.mapEnables & 0x0F) << 4); break; // $D64A MAPLO0
        case 0x0B: *val = (h.mapOffsetLow >> 8) & 0xFF;  break; // $D64B MAPLO1
        case 0x0C: *val = ((h.mapOffsetHigh >> 16) & 0x0F) | (h.mapEnables & 0xF0); break; // $D64C MAPHI0
        case 0x0D: *val = (h.mapOffsetHigh >> 8) & 0xFF; break; // $D64D MAPHI1
        case 0x0E: *val = (h.megabyteLow >> 20) & 0xFF;  break; // $D64E MAPLOMB
        case 0x0F: *val = (h.megabyteHigh >> 20) & 0xFF; break; // $D64F MAPHIMB
        case 0x10: *val = h.port00;  break; // $D650
        case 0x11: *val = h.port01;  break; // $D651
        case 0x12: *val = h.vicMode; break; // $D652
        // $D653-$D659: DMAgic state (saved DMA registers)
        case 0x13: *val = h.dmaSrcMB;          break; // $D653 — Source megabyte
        case 0x14: *val = h.dmaDstMB;          break; // $D654 — Destination megabyte
        case 0x15: *val = (h.dmaListAddr & 0xFF);           break; // $D655 — DMA list addr LSB (bits 7:0)
        case 0x16: *val = ((h.dmaListAddr >> 8) & 0xFF);    break; // $D656 — DMA list addr (bits 15:8)
        case 0x17: *val = ((h.dmaListAddr >> 16) & 0xFF);   break; // $D657 — DMA list addr (bits 23:16)
        case 0x18: *val = ((h.dmaListAddr >> 24) & 0x0F);   break; // $D658 — DMA list addr bits 27:24 (upper nibble only, 4 bits)
        case 0x19: *val = 0;  break; // $D659 — SD virtualization (not yet implemented)
        // $D65D-$D66F: virtual memory pages of the flat 32-bit JMP/JSR/RTS
        case 0x1D: {
            const auto& f = m_cpu->flat32();
            *val = (uint8_t)(((f.pageNumber & 3) << 6) | (f.pageActive ? 0x10 : 0) | (f.pagesDirty & 0x0F));
            break;
        }
        case 0x1E: *val = (uint8_t)(m_cpu->flat32().pageNumber >> 2);  break;
        case 0x1F: *val = (uint8_t)(m_cpu->flat32().pageNumber >> 10); break;
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
        case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F: {
            const auto& f = m_cpu->flat32();
            int page = (off - 0x20) >> 2, reg = off & 3;
            uint16_t v = (reg < 2) ? f.logical[page] : f.physical[page];
            *val = (uint8_t)((reg & 1) ? (v >> 8) : v);
            break;
        }
        // $D67D: NMI pending (7), IEC bus active (6, 0 here), force 4502 (5),
        // force fast (4), speed gate (3), ROMPROT (2), JMP32EN (1), cartridge (0, 0 here)
        case 0x3D: {
            uint8_t v = m_features & 0x2E;
            if (m_hooks.forceFast && m_hooks.forceFast()) v |= 0x10;
            if (m_cpu->nmiPending()) v |= 0x80;
            *val = v;
            break;
        }
        // $D670 GEORAMBASE reads georam_page(19..12): bits 13..12 are the
        // masked block's bits 7..6, rebuilt every clock
        case 0x30: *val = (uint8_t)(georamPage() >> 12); break;
        case 0x31: *val = m_georamMask; break;            // $D671 GEORAMMASK
        default:   *val = 0; break;
    }
    return true;
}

void HypervisorRegs::georamWrite(uint8_t offset, uint8_t val) {
    if (offset == 0xFF) m_georamBlock = val;
    else if (offset == 0xFE) m_georamBlockPage = val;
}

uint32_t HypervisorRegs::georamPage() const {
    return ((uint32_t)(m_georamBase & 0xFC) << 12)
         | ((uint32_t)(m_georamBlock & m_georamMask) << 6)
         | (m_georamBlockPage & 0x3F);
}

bool HypervisorRegs::ioWrite(IBus* /*bus*/, uint32_t addr, uint8_t val) {
    if ((addr & ~(uint32_t)0x3F) != 0xD640) return false;
    uint8_t off = addr & 0x3F;

    if (!m_cpu->isHypervisor()) {
        // User mode: write to $D640-$D67F triggers SYSCALL trap.
        // Validate that the opcode at current PC is NOP ($EA) or CLV ($B8).
        // This matches real MEGA65 hardware behavior — the STA $D640+n
        // instruction must be followed by NOP or CLV for the trap to fire.
        IBus* cpuBus = m_cpu->getDataBus();
        if (cpuBus) {
            uint8_t nextOp = cpuBus->peek8(m_cpu->pc());
            if (nextOp != 0xEA && nextOp != 0xB8) {
                return true;  // Silently ignore invalid trap sequence
            }
        }

        // SYSCALL number = offset (0-63), entry point = $8000 + off*4.
        // Enter the hypervisor (saving the caller's state), then let the
        // machine's call intercepts service it before HYPPO runs.
        uint8_t a = (uint8_t)m_cpu->regRead(0);
        uint8_t function = off == 0x00 ? (uint8_t)(a & 0x7E) : a;
        uint16_t trapAddr = 0x8000 + (uint16_t)off * 4;
        m_cpu->enterHypervisor(trapAddr);
        if (m_callIntercept && m_callIntercept(off, function))
            m_cpu->exitHypervisor();
        return true;
    }

    // Hypervisor mode: write to virtualisation control registers
    auto& h = m_cpu->hyperState();
    switch (off) {
        case 0x00: h.regA   = val; break;
        case 0x01: h.regX   = val; break;
        case 0x02: h.regY   = val; break;  // $D642
        case 0x03: h.regZ   = val; break;
        case 0x04: h.regB   = val; break;
        case 0x05: h.spl    = val; break;
        case 0x06: h.sph    = val; break;
        case 0x07: h.pflags = val; break;
        case 0x08: h.pc = (h.pc & 0xFF00) | val; break;
        case 0x09: h.pc = (h.pc & 0x00FF) | ((uint16_t)val << 8); break;
        case 0x0A: // $D64A MAPLO0: enables 0-3 (bits 7:4), offset bits 19:16 (bits 3:0)
            h.mapEnables   = (h.mapEnables & 0xF0) | (val >> 4);
            h.mapOffsetLow = (h.mapOffsetLow & 0x0FF00) | ((uint32_t)(val & 0x0F) << 16);
            break;
        case 0x0B: h.mapOffsetLow = (h.mapOffsetLow & 0xF0000) | ((uint32_t)val << 8); break; // $D64B MAPLO1
        case 0x0C: // $D64C MAPHI0: enables 4-7 (bits 7:4), offset bits 19:16 (bits 3:0)
            h.mapEnables    = (h.mapEnables & 0x0F) | (val & 0xF0);
            h.mapOffsetHigh = (h.mapOffsetHigh & 0x0FF00) | ((uint32_t)(val & 0x0F) << 16);
            break;
        case 0x0D: h.mapOffsetHigh = (h.mapOffsetHigh & 0xF0000) | ((uint32_t)val << 8); break; // $D64D MAPHI1
        case 0x0E: h.megabyteLow  = (uint32_t)val << 20; break; // $D64E MAPLOMB
        case 0x0F: h.megabyteHigh = (uint32_t)val << 20; break; // $D64F MAPHIMB
        case 0x10: h.port00  = val; break;
        case 0x11: h.port01  = val; break;
        case 0x12: h.vicMode = val; break;
        // $D653-$D659: DMAgic state (saved DMA registers for hypervisor)
        case 0x13: h.dmaSrcMB = val; break;  // $D653 — Source megabyte (bits 27:20)
        case 0x14: h.dmaDstMB = val; break;  // $D654 — Destination megabyte (bits 27:20)
        case 0x15:  // $D655 — DMA list address LSB (bits 7:0)
            h.dmaListAddr = (h.dmaListAddr & 0x0FFFFF00u) | val;
            break;
        case 0x16:  // $D656 — DMA list address (bits 15:8)
            h.dmaListAddr = (h.dmaListAddr & 0x0FFF00FFu) | ((uint32_t)val << 8);
            break;
        case 0x17:  // $D657 — DMA list address (bits 23:16)
            h.dmaListAddr = (h.dmaListAddr & 0x0F00FFFFu) | ((uint32_t)val << 16);
            break;
        case 0x18:  // $D658 — DMA list address bits 27:24 (upper 4 bits only)
            h.dmaListAddr = (h.dmaListAddr & 0x00FFFFFFu) | ((uint32_t)(val & 0x0F) << 24);
            break;
        case 0x19:  // $D659 — SD virtualization (not yet implemented)
            break;

        // $D65D-$D66F: virtual memory pages of the flat 32-bit JMP/JSR/RTS
        case 0x1D: {
            auto& f = m_cpu->flat32();
            f.pageNumber = (f.pageNumber & ~3u) | ((val >> 6) & 3);
            f.pageActive = (val & 0x10) != 0;
            f.pagesDirty = val & 0x0F;
            break;
        }
        case 0x1E: { auto& f = m_cpu->flat32(); f.pageNumber = (f.pageNumber & ~0x3FCu)    | ((uint32_t)val << 2);  break; }
        case 0x1F: { auto& f = m_cpu->flat32(); f.pageNumber = (f.pageNumber & ~0x3FC00u)  | ((uint32_t)val << 10); break; }
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
        case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F: {
            auto& f = m_cpu->flat32();
            int page = (off - 0x20) >> 2, reg = off & 3;
            uint16_t& v = (reg < 2) ? f.logical[page] : f.physical[page];
            v = (reg & 1) ? (uint16_t)((v & 0x00FF) | (val << 8)) : (uint16_t)((v & 0xFF00) | val);
            break;
        }
        case 0x3D: { // $D67D — hypervisor feature enables
            m_features = val;
            m_cpu->flat32().enabled = (val & 0x02) != 0;
            if (m_hooks.setForceFast) m_hooks.setForceFast((val & 0x10) != 0);
            bool request = (val & 0x40) != 0;
            if (request && !m_deferRequest) {
                m_deferHeld = interruptsDeferred();
            } else if (!request && m_deferRequest) {
                m_deferUntil = (m_hooks.now ? m_hooks.now() : 0) + DEFER_CLOCKS;
            }
            m_deferRequest = request;
            m_cpu->setNmiPending((val & 0x80) != 0);
            break;
        }
        case 0x30: m_georamBase = val; break;   // $D670 GEORAMBASE
        case 0x31: m_georamMask = val; break;   // $D671 GEORAMMASK
        case 0x3F: // $D67F — ENTEREXIT: exit hypervisor mode
            m_cpu->exitHypervisor();
            break;

        default: break;
    }
    return true;
}
