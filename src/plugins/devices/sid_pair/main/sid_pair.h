#pragma once

#include <cmath>
#include "libdevices/main/io_handler.h"
#include "libdevices/main/iaudio_output.h"
#include "libdevices/main/iaudio_inspect.h"
#include "plugins/devices/sid6581/main/sid6581.h"
#include <array>
#include <atomic>
#include <functional>
#include <string>

/**
 * The MEGA65's SIDs (multisid.vhdl, iomapper.vhdl).
 *
 * Two SIDs by default (SID1 $D400, SID2 $D420, panned 0.75/0.25), or with
 * setQuad(true) the MEGA65's four:
 *   0  $D400  right SID #1 ("rightsid")   pan L $00 R $FF   $D63C bit 1
 *   1  $D420  right SID #2 ("backsid")    pan L $00 R $FF   $D63C bit 3
 *   2  $D440  left SID #1  ("leftsid")    pan L $FF R $00   $D63C bit 0
 *   3  $D460  left SID #2  ("frontsid")   pan L $FF R $00   $D63C bit 2
 * $D480-$D4FF repeat them; in C64 I/O $D500-$D5FF too, in the order
 * 3, 4, 1, 2. $D63C bits 0-3 make a SID an 8580 (else a 6581), and bit 4
 * (SID!EX!ENA) maps each SID's pan registers at +$1D (left) / +$1E
 * (right). The left and right sums are each SID times its pan
 * (|v| x (pan + 1) >> 8, 0 for pan 0), added with saturation: the audio
 * mixer's sources 0 and 1, given to the Mixer with the PCM.
 *
 * IAudioInspect exposes the SIDs as chips 0 to count - 1.
 */
class SidPair : public IOHandler, public IAudioOutput, public IAudioInspect {
public:
    static constexpr int MAX_SIDS = 4;

    SidPair();
    ~SidPair() override = default;

    void setName(const std::string& n) override { m_name = n; }
    void setBaseAddr(uint32_t addr) override;
    void setClockHz(uint32_t hz) override;
    void setSampleRate(int hz);
    void setPan(float sid1Right, float sid2Right);
    /** The MEGA65's four SIDs, $D63C and the pan registers. */
    void setQuad(bool quad);
    bool quad() const { return m_count == 4; }
    /** Whether the I/O is the C64's now (the $D5xx mirror). */
    void setC64Io(std::function<bool()> c64) { m_c64Io = std::move(c64); }
    /** Both SIDs' tick batching (SID6581::setTickBatch). */
    void setTickBatch(uint32_t cycles) {
        catchUpTicks();
        m_batch = cycles;
        for (int i = 0; i < m_count; i++) m_sids[i].setTickBatch(cycles);
    }
    /** SID n's output now, -1..1. */
    float sidOutput(int n) { catchUpTicks(); return m_sids[n].currentOutput(); }
    /** SID n's POTX/POTY source ($D400 + n*$20; nullptr reads $FF). */
    void setPotSource(int n, const class IPotSource* p) { if (n >= 0 && n < MAX_SIDS) m_sids[n].setPotSource(p); }
    /** The left and right sums now (multisid's leftsid/rightsid_combined). */
    void combinedNow(float& left, float& right);
    /** The first SID's ($D400, the MEGA65's right SID) output as the top 8
     *  bits of an 18-bit sample (gs4510.vhdl sid_audio(17 downto 10)). */
    uint8_t rightSidByte() {
        catchUpTicks();
        const float v = m_sids[0].currentOutput() * 128.0f;
        return (uint8_t)(int8_t)(v >= 127.0f ? 127 : v <= -128.0f ? -128 : (int)std::lround(v));
    }
    /** Stereo frames (L, R, -1..1) to add to the output: pull(buffer, frames)
     *  returns how many it gave. */
    void setPcmSource(std::function<int(float*, int)> pull) { m_pcm = std::move(pull); }
    /** A mixer in place of the pan weights: mix(sidL, sidR, pcmL, pcmR,
     *  out) gives out[0] / out[1] (L, R) from one frame of each source. In
     *  quad mode sidL / sidR are the left and right sums; otherwise the
     *  SIDs at $D400 and $D420. */
    using Mixer = std::function<void(float, float, float, float, float*)>;
    void setMixer(Mixer mix) { m_mix = std::move(mix); }

    uint8_t sidMode() const { return m_sidMode; }
    uint8_t panLeft(int n) const { return m_panL[n].load(std::memory_order_relaxed); }
    uint8_t panRight(int n) const { return m_panR[n].load(std::memory_order_relaxed); }
    /** multiply_by_volume_coefficient (multisid.vhdl), on -1..1. */
    static float panScale(float v, uint8_t pan) { return pan ? v * (float)(pan + 1) / 256.0f : 0.0f; }

    // IOHandler
    const char* name()     const override { return m_name.c_str(); }
    uint32_t    baseAddr() const override { return m_baseAddr; }
    uint32_t    addrMask() const override { return m_count == 4 ? 0x00FF : 0x003F; }

    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t  val) override;
    void reset()  override;
    void tick(uint64_t cycles) override;
    void getDeviceInfo(DeviceInfo& out) const override;

    // IAudioOutput (stereo interleaved: L, R, L, R, ...)
    int nativeSampleRate() const override { return m_sids[0].nativeSampleRate(); }
    int channels() const override { return 2; }
    int pullSamples(float* buffer, int maxSamples) override;

    // IAudioInspect (#30): chip n = SID n
    int  chipCount() const override { return m_count; }
    std::string chipName(int chip) const override { return valid(chip) ? m_sids[chip].chipName(0) : ""; }
    int  voiceCount(int chip) const override { return valid(chip) ? m_sids[chip].voiceCount(0) : 0; }
    bool voiceInfo(int chip, int voice, VoiceInfo& out) const override {
        return valid(chip) && m_sids[chip].voiceInfo(0, voice, out);
    }
    bool filterInfo(int chip, FilterInfo& out) const override {
        return valid(chip) && m_sids[chip].filterInfo(0, out);
    }
    int  scopeSampleRate() const override { return m_sids[0].scopeSampleRate(); }
    int  scopeCapacity() const override { return m_sids[0].scopeCapacity(); }
    int  scopeSamples(int chip, int channel, float* out, int n) const override {
        return valid(chip) ? m_sids[chip].scopeSamples(0, channel, out, n) : 0;
    }
    uint64_t scopeTotal(int chip) const override { return valid(chip) ? m_sids[chip].scopeTotal(0) : 0; }

private:
    bool valid(int chip) const { return chip >= 0 && chip < m_count; }
    /** The SID an address selects (-1 none) and its register. */
    int decode(uint32_t addr, uint32_t& reg) const;
    void resetPans();

    std::string m_name{"Dual SID"};
    uint32_t    m_baseAddr = 0xD400;
    int         m_count = 2;
    static constexpr uint32_t PARK_CYCLES = 1024;
    uint32_t    m_batch = 0;   // the SIDs' tick batch: ticked from the registry no more often (#490)

    std::array<SID6581, MAX_SIDS> m_sids;
    std::array<std::atomic<uint8_t>, MAX_SIDS> m_panL, m_panR;
    uint8_t m_sidMode = 0;              // $D63C bits 0-4
    std::function<bool()> m_c64Io;
    Mixer m_mix;
    std::function<int(float*, int)> m_pcm;

    // Pan weights (two SIDs, no mixer): sid1Left + sid1Right = 1.0 ...
    float m_sid1Right = 0.75f; // SID1 biased right
    float m_sid1Left  = 0.25f;
    float m_sid2Right = 0.25f; // SID2 biased left
    float m_sid2Left  = 0.75f;
};
