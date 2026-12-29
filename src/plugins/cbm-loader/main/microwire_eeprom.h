#pragma once

#include <cstdint>
#include <vector>

namespace c64cart {

/**
 * GMod2's EEPROM: an ST M93C86 on a Microwire bus, after the Ultimate's
 * fpga/devices/vhdl_source/microwire_eeprom.vhd (Gideon Zweijtzer): 2 KB as
 * 1024 16-bit words, a start bit, two opcode bits and ten address bits;
 * READ streams bytes (high byte first, MSB first) from the address on, WRITE
 * takes 16 data bits and writes when CS falls, ERASE/ERAL/WRALL, WEN/WDS.
 *
 * The VHDL samples the pins every FPGA clock; here the state machine moves
 * on each change of the pins (a CPU write to $DE00), the states that need no
 * clock edge running at once. As in the VHDL, a clock edge that comes with
 * CS going high is lost (idle takes a clock to notice CS), and DO is not
 * gated by CS.
 */
class MicrowireEeprom {
public:
    std::vector<uint8_t> mem = std::vector<uint8_t>(0x800, 0xFF);
    /** Set by any write to the memory (the VHDL's dirty bit). */
    bool dirty = false;

    void reset() {
        m_state = State::Idle;
        m_writeEnable = false;
        m_count = 0;
        settle();
    }

    /** DO (data_out). */
    bool dataOut() const { return m_dout; }

    /** The pins as the cartridge's register drives them. */
    void pins(bool sel, bool clk, bool di) {
        const bool rise = clk && !m_clk;
        m_clk = clk;
        switch (m_state) {
        case State::Idle:
            if (sel) m_state = State::Selected;            // the edge is lost
            break;
        case State::Selected:
            if (!sel) m_state = State::Idle;
            else if (rise) m_state = di ? State::Instruction : State::Error;
            break;
        case State::Instruction:
            if (!sel) m_state = State::Idle;
            else if (rise) {
                m_instr = (uint16_t)(((m_instr << 1) | di) & 0xFFF);
                if (m_count == 0) m_state = State::Decode;
                else m_count--;
            }
            break;
        case State::CollectData:
            if (!sel) m_state = State::Idle;
            else if (rise) {
                m_word = (uint16_t)((m_word << 1) | di);
                if (m_count == 0) m_state = State::WaitDeselect;
                else m_count--;
            }
            break;
        case State::WaitDeselect:
            if (rise) m_state = State::Error;
            else if (!sel) m_state = State::Execute;
            break;
        case State::Error:
            if (!sel) m_state = State::Idle;
            break;
        case State::Reading:
            if (!sel) m_state = State::Idle;
            else if (rise) {
                m_dout = (m_word >> m_count) & 1;
                if (m_count == 0) {
                    m_addr = (m_addr + 1) & 0x7FF;
                    m_word = (uint16_t)((m_word & 0xFF00) | mem[m_addr]);
                    m_count = 7;
                } else {
                    m_count--;
                }
            }
            break;
        default:
            break;
        }
        settle();
    }

private:
    enum class State { Idle, Selected, Instruction, Decode, CollectData, WaitDeselect, Execute, Error, Reading };

    /** Run the states that move without a clock edge. */
    void settle() {
        for (;;) {
            switch (m_state) {
            case State::Idle:
                m_count = 11;
                m_dout = true;                              // ready
                m_word = 0xFFFF;
                return;
            case State::Decode:
                m_count = 15;
                if ((m_instr >> 10) == 1 || (m_instr >> 8) == 1) {
                    m_state = State::CollectData;           // WRITE, WRALL
                } else if ((m_instr >> 10) == 2) {           // READ
                    m_addr = (uint16_t)((m_instr & 0x3FF) << 1);
                    m_word = (uint16_t)((m_word & 0xFF00) | mem[m_addr]);
                    m_count = 7;
                    m_state = State::Reading;
                } else {
                    m_state = State::WaitDeselect;
                }
                break;
            case State::Execute:
                m_dout = false;                             // busy, for a few clocks
                if (m_instr & 0x400) {                      // WRITE or ERASE
                    const uint16_t a = (uint16_t)((m_instr & 0x3FF) << 1);
                    store(a, (uint8_t)(m_word >> 8));
                    store(a | 1, (uint8_t)m_word);
                } else if ((m_instr >> 8) == 3) {
                    m_writeEnable = true;                   // WEN
                } else if ((m_instr >> 8) == 0) {
                    m_writeEnable = false;                  // WDS
                } else if ((m_instr >> 8) == 2 || (m_instr >> 8) == 1) {
                    for (uint16_t a = 0; a < 0x800; a++)    // ERAL, WRALL
                        store(a, (a & 1) ? (uint8_t)m_word : (uint8_t)(m_word >> 8));
                }
                m_state = State::Idle;
                break;
            default:
                return;
            }
        }
    }

    void store(uint16_t a, uint8_t v) {
        if (!m_writeEnable) return;
        mem[a & 0x7FF] = v;
        dirty = true;
    }

    State m_state = State::Idle;
    bool m_clk = false, m_dout = true, m_writeEnable = false;
    int m_count = 0;
    uint16_t m_instr = 0, m_word = 0xFFFF, m_addr = 0;
};

}  // namespace c64cart
