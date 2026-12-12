#pragma once
#include "libdevices/main/io_handler.h"
#include "libdevices/main/device_info.h"
#include "libdevices/main/sample_queue.h"
#include <array>
#include <cstdint>
#include <functional>
#include <string>

class IBus;

/**
 * The MEGA65's OPL2 FM synthesiser (mega65-core src/verilog/opl2.v, Greg
 * Taylor's OPL3 FPGA reduced to the OPL2), clocked at 40.5 MHz: a sample
 * every 814 clocks (49754 Hz). 18 operators, 9 channels, rhythm mode.
 *
 * Access (slow_devices.vhdl):
 *   $7FEFFFF       bit 0 SFX cartridge emulation (r/w); read bit 1 the
 *                  sample clock (~cntr bit 9), bit 2 ~cntr bit 0
 *   $7FFDF40       (I/O $DF40, with SFX emulation) the register address
 *                  (an access of either kind stores the bus's write data;
 *                  a read gives the old address)
 *   $7FFDF50       ($DF50) data: writes the register at that address
 *   $7FFDF60       ($DF60) read: the key-on bits of channels 0-7
 *   $FE000xx       direct: a write sets register xx; a read gives the
 *                  key-on bits, channels 0-7 at an even address, channel 8
 *                  in bit 0 (bits 7-1 set) at an odd one
 * $DExx/$DFxx reach the expansion port ($7FFDxxx) only without the SD
 * card's sector buffer or the second KB of colour RAM there and outside
 * the Ethernet I/O personality; the handlers ahead of this one take them
 * then, and setIoActive() says whether the personality allows it.
 *
 * Output: channel_a and channel_b (the channels' $C0 bits 4/5); the
 * MEGA65 mixes channel_b (fm_right) as source 15. The operator pipeline
 * is modelled at the clock its registers change within the 7-clock slot,
 * so the key-on edges, the rate counters and the phase see what the
 * Verilog's do. (The vibrato LFO advances every operator slot, as the
 * Verilog's does, not once a sample.)
 */
class Opl2 : public IOHandler {
public:
    static constexpr uint32_t CLOCK_HZ = 40500000;
    static constexpr uint32_t SAMPLE_CLOCKS = 814;
    static constexpr int OPERATORS = 18, CHANNELS = 9;

    explicit Opl2(uint32_t baseAddr = 0xDF40);

    const char* name() const override { return m_name.c_str(); }
    uint32_t    baseAddr() const override { return m_base; }
    uint32_t    addrMask() const override { return 0x3F; }
    void setName(const std::string& n) override { m_name = n; }
    void setBaseAddr(uint32_t a) override { m_base = a; }

    void reset() override;
    /** $DF40/$DF50/$DF60: the SFX emulation's registers ($7FFDF40-60). */
    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void tick(uint64_t) override {}
    void getDeviceInfo(DeviceInfo& out) const override;

    /** A slow-device access at a 28-bit address: false if not the OPL's. */
    bool slowRead (uint32_t addr, uint8_t* val);
    bool slowPeek (uint32_t addr, uint8_t* val) const;
    bool slowWrite(uint32_t addr, uint8_t val);

    /** The 40.5 MHz clock count (the machine's); without one, advance(). */
    void setClockSource(const uint64_t* clocks) { m_clockSrc = clocks; }
    /** Whether $DExx/$DFxx reach the expansion port (not Ethernet I/O). */
    void setIoActive(std::function<bool()> fn) { m_ioActive = std::move(fn); }
    /** Output sample rate of pull(). */
    void setSampleRate(int hz);

    /** Run up to the clock source's count. */
    void sync();
    /** The clock count at which sync() next has work. */
    uint64_t nextEvent() const { return m_nextSample < m_nextOut ? m_nextSample : m_nextOut; }
    /** Without a clock source: run `clocks` 40.5 MHz clocks. */
    void advance(uint64_t clocks);

    /** channel_b (fm_right) samples at the output rate, as floats. */
    int pull(float* buffer, int frames) { return m_out.pull(buffer, frames); }

    /** Register write as opl2_we does it. */
    void writeReg(uint8_t adr, uint8_t v);
    uint8_t reg(uint8_t adr) const { return m_reg[adr]; }
    uint16_t keyOn() const { return m_kon; }
    int16_t channelA() const { return m_channelA; }
    int16_t channelB() const { return m_channelB; }
    bool sfxEmulation() const { return m_sfx; }
    /** One sample (sample_clk_en), for tests. */
    void step();
    int16_t operatorOut(int op) const { return m_opOut[op]; }
    uint16_t envelope(int op) const { return m_envInt[op]; }

private:
    enum EnvState : uint8_t { RELEASE = 0, ATTACK = 1, DECAY = 2, SUSTAIN = 3 };
    enum OpType : uint8_t { OP_NORMAL, OP_BASS_DRUM, OP_HI_HAT, OP_TOM_TOM, OP_SNARE_DRUM, OP_TOP_CYMBAL };
    // edge_detector.v with CLK_DLY 1: key on is a rising edge, key off a falling one
    struct Edge {
        bool r0 = false, r1 = false;
        bool pulse() const { return r0 && !r1; }
        bool fall() const { return !r0 && r1; }
    };

    void latch();
    void runOperator(int op);
    uint64_t now() const;
    uint8_t requestedRate(int op) const;
    uint32_t rateIncrement(int op, uint8_t rate) const;
    uint16_t kslAdd(int op) const;

    std::string m_name{"OPL2"};
    uint32_t m_base;
    const uint64_t* m_clockSrc = nullptr;
    uint64_t m_ownClock = 0;
    std::function<bool()> m_ioActive;

    // slow_devices.vhdl
    bool    m_sfx = false;
    uint8_t m_sfxAdr = 0, m_rdata = 0, m_wdata = 0;

    // timing
    uint64_t m_epoch = 0;              // clock of cntr = 0
    uint64_t m_nextSample = 1, m_nextOut = 0;
    double   m_clocksPerOut = CLOCK_HZ / 48000.0, m_outFrac = 0;
    int      m_sampleRate = 48000;
    SampleQueue m_out;

    std::array<uint8_t, 256> m_reg{};

    // latched at sample_clk_en
    struct OpParams {
        bool am, vib, egt, ksr;
        uint8_t mult, ksl, tl, ar, dr, sl, rr, ws;
    };
    std::array<OpParams, OPERATORS> m_op{};
    uint16_t m_fnum[CHANNELS]{};
    uint8_t  m_block[CHANNELS]{}, m_fb[CHANNELS]{};
    uint16_t m_kon = 0;
    bool m_cha[CHANNELS]{}, m_chb[CHANNELS]{}, m_cnt[CHANNELS]{};
    bool m_nts = false, m_dam = false, m_dvb = false, m_ryt = false;
    bool m_bd = false, m_sd = false, m_tom = false, m_tc = false, m_hh = false;

    // per operator (the operator's replicated registers)
    uint8_t  m_state[OPERATORS]{};
    uint16_t m_envInt[OPERATORS]{};
    uint16_t m_counter[OPERATORS]{};   // 15 bits
    uint32_t m_phaseAcc[OPERATORS]{};  // 20 bits
    int16_t  m_fb1[OPERATORS]{}, m_fb2[OPERATORS]{};
    int16_t  m_opOut[OPERATORS]{};
    Edge     m_konEdge[OPERATORS], m_koffEdge[OPERATORS];
    Edge     m_bdEdge, m_sdEdge, m_tomEdge, m_tcEdge, m_hhEdge;

    uint16_t m_vibIndex = 0;           // 13 bits
    uint16_t m_tremIndex = 0;          // 0 .. 13*1024-1
    uint32_t m_rand = 1;               // 24 bits

    int32_t m_accA = 0, m_accB = 0;
    int16_t m_channelA = 0, m_channelB = 0;
};
