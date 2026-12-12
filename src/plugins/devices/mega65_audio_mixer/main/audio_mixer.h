#pragma once
#include "libdevices/main/io_handler.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

/**
 * The MEGA65's audio cross-bar mixer (audio_mixer.vhdl, sdcardio.vhdl).
 *
 *   $D6F4  register select (a byte of the 128 16-bit coefficients)
 *   $D6F5  the selected byte: odd = high, even = low
 *   $D6F8-$D6FB  the CPU's 16-bit PCM, left then right (passed to the
 *          audio DMA device, which plays them while $D711 bit 7 is clear)
 *   $D6FC/$D6FD  read-back (audio_loopback): $D6F4 < 16 the source,
 *          < 24 output $D6F4 - 16, else $DEAD
 *
 * Output n is master(n) x the sum of source s x coefficient(n*16 + s) for
 * s = 0-14, each product saturating; coefficient n*16 + 15 is the master
 * volume. A product is |v| x (coefficient + 1) >> 16 with v's sign.
 * Sources: 0 left SIDs ($D440/$D460), 1 right SIDs ($D400/$D420), 8/9 the
 * PCM (audio DMA or $D6F8-$D6FB), 15 FM (the OPL2's channel_b, fm_right;
 * its gain is source 14's); the
 * rest (modems, Bluetooth, microphones) are silent here. Outputs 0/1 are
 * the speakers and HDMI, which mmsim plays.
 */
class Mega65AudioMixer : public IOHandler {
public:
    static constexpr int SOURCES = 16, OUTPUTS = 8;

    explicit Mega65AudioMixer(uint32_t baseAddr = 0xD6F4);

    const char* name() const override { return m_name.c_str(); }
    uint32_t    baseAddr() const override { return m_base; }
    uint32_t    addrMask() const override { return 0x0F; }
    void setName(const std::string& n) override { m_name = n; }
    void setBaseAddr(uint32_t a) override { m_base = a; }

    /** The registers stay over a reset (the mixer's RAM is not cleared). */
    void reset() override {}
    void tick(uint64_t) override {}
    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek (IBus* bus, uint32_t addr, uint8_t* val) override { return ioRead(bus, addr, val); }
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void getDeviceInfo(DeviceInfo& out) const override;
    std::vector<std::string> deviceAliases() const override { return {"AUDIOMIX"}; }

    /** $D6F8-$D6FB: read(reg) / write(reg, val), reg 0-3. */
    void setPcmRegs(std::function<uint8_t(int)> read, std::function<void(int, uint8_t)> write) {
        m_pcmRead = std::move(read); m_pcmWrite = std::move(write);
    }
    /** The sources now, for the read-back. */
    void setSources(std::function<void(int16_t*)> now) { m_sourcesNow = std::move(now); }

    uint16_t coefficient(int n) const { return m_coef[n & 0x7F].load(std::memory_order_relaxed); }
    void setCoefficient(int n, uint16_t v) { m_coef[n & 0x7F].store(v, std::memory_order_relaxed); }

    /** Mix SOURCES samples into OUTPUTS (all of them, or the first `count`). */
    void mix(const int16_t* src, int16_t* out, int count = OUTPUTS) const;
    /** One frame: the left and right SID sums (sources 0 and 1, -1..1) and
     *  the PCM L/R; out[0] / out[1] are outputs 0 and 1. */
    void mixFrame(float sidL, float sidR, float pcmL, float pcmR, float* out, float fm = 0.0f) const;

    /** multiply_by_volume_coefficient. */
    static int16_t scale(int16_t v, uint16_t coef);

private:
    std::string m_name = "AudioMixer";
    uint32_t m_base;
    uint8_t  m_reg = 0;
    std::array<std::atomic<uint16_t>, 128> m_coef;
    std::function<uint8_t(int)> m_pcmRead;
    std::function<void(int, uint8_t)> m_pcmWrite;
    std::function<void(int16_t*)> m_sourcesNow;
};
