#pragma once

#include "libdevices/main/io_handler.h"
#include "libdevices/main/iaudio_output.h"
#include "libdevices/main/iaudio_inspect.h"
#include "plugins/devices/sid6581/main/sid6581.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

/**
 * The C64 Ultimate's SIDs: two sockets and two UltiSIDs, each at an
 * address of its own, as the Ultimate firmware decodes them
 * (1541ultimate software/u64/u64_config.cc: get_sid_addresses,
 * fix_splits, auto_mirror; 1541u-documentation config/multi_sid.rst).
 *
 * A decode compares A11-A4 of an address in $D400-$D7FF or $DE00-$DFFF
 * ((addr >> 4) & $FF: $D400 = $40, $DE00 = $E0) with its base under its
 * mask ($FE: a SID is 32 bytes). Unmapped is base $01, which never matches.
 * A range split takes address bits out of the mask and picks one of up to
 * four SID engines with them (UltiSID: A5, A6, A7, A8, A5+A6, A5+A8 or
 * A7+A8; the sockets: one of A5-A9, a dual-SID chip in the socket). Auto
 * mirroring makes A5-A9 don't care wherever every decode in $D400-$D7FF
 * agrees on them, filling that range with mirrors.
 *
 * Every decode that matches takes a write; a read comes from the first:
 * socket 1, socket 2, UltiSID 1, UltiSID 2 (the C64 core isn't public; the
 * order is a guess). The sockets play only when enabled ("socket1": 6581
 * or 8580), as a real chip would; mmsim models them with its SID.
 *
 * The audio is the mixer's stereo pair (U64Config::setMixer): each source
 * at its volume (off, -42 to +6 dB) and pan (left 5 .. center .. right 5,
 * pan_ctrl: left gets pan_ctrl[10 - pan] / 256, right pan_ctrl[pan] / 256),
 * halved, and scaled so that a centred source keeps its level (pan_ctrl[5]
 * = 181, -3 dB): the firmware's default (both UltiSIDs centred at $D400)
 * plays as loud as one SID on each side. Pan defaults: UltiSIDs centre,
 * socket 1 left 3, socket 2 right 3.
 *
 * Defaults are the firmware's: sockets off, all four at $D400, no split,
 * mirroring on, UltiSID filters "8580 Lo".
 */
class U64Sids : public IOHandler, public IAudioOutput, public IAudioInspect {
public:
    static constexpr int DECODES = 4;   // socket 1, socket 2, UltiSID 1, UltiSID 2
    static constexpr int ENGINES = 4;   // per decode (a 1/4 split)

    U64Sids();

    /** Recompute the address map from the settings (the firmware's
     *  effectuate_settings); the options call it. */
    void applyMap();
    /** The decode's base and mask after splits and mirroring. */
    uint8_t decodeBase(int d) const { return m_base[d]; }
    uint8_t decodeMask(int d) const { return m_mask[d]; }
    /** The engine an address reaches through decode d, or -1. */
    int engineAt(int d, uint32_t addr) const;
    /** An engine's SID (for tests and inspection). */
    SID6581& engine(int d, int e) { return m_sids[d][e]; }
    /** Whether engine e of decode d is mapped and playing. */
    bool active(int d, int e) const;

    // IOHandler: $D400-$DFFF (it answers only its decodes)
    void setName(const std::string& n) override { m_name = n; }
    const char* name() const override { return m_name.c_str(); }
    uint32_t baseAddr() const override { return 0xD400; }
    uint32_t addrMask() const override { return 0x0BFF; }
    bool ioRead(IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek(IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void reset() override;
    void tick(uint64_t cycles) override;
    void setClockHz(uint32_t hz) override;
    void setLinkedDevice(const char* role, IOHandler* dev) override;
    bool setOption(const std::string& key, const std::string& value, std::string& err) override;
    bool deviceCommand(const std::string& verb, const std::vector<std::string>& args, std::string& out) override;
    void getDeviceInfo(DeviceInfo& out) const override;

    // IAudioOutput: mono
    int nativeSampleRate() const override { return m_sids[0][0].nativeSampleRate(); }
    int channels() const override { return 2; }
    /** The pan of a decode: 0 (left 5) .. 5 (centre) .. 10 (right 5). */
    int pan(int d) const { return m_pan[d]; }
    int pullSamples(float* buffer, int maxSamples) override;

    // IAudioInspect: the active engines, in decode order
    std::string chipName(int chip) const override;
    int  voiceCount(int) const override { return 3; }
    bool voiceInfo(int chip, int voice, VoiceInfo& out) const override;
    bool filterInfo(int chip, FilterInfo& out) const override;
    int  scopeSampleRate() const override { return m_sids[0][0].scopeSampleRate(); }
    int  scopeCapacity() const override { return m_sids[0][0].scopeCapacity(); }
    int  scopeSamples(int chip, int channel, float* out, int n) const override;
    uint64_t scopeTotal(int chip) const override;

private:
    struct Ref { int d, e; };
    bool chipRef(int chip, Ref& r) const;
    std::string summary() const;

    std::string m_name = "SIDs";
    std::array<std::array<SID6581, ENGINES>, DECODES> m_sids;
    // Settings (the firmware's menu)
    int  m_addrIndex[DECODES] = {1, 1, 1, 1};   // u64_sid_base: 0 unmapped, 1 = $D400 ...
    int  m_socketChip[2] = {0, 0};              // 0 off, 1 6581, 2 8580
    int  m_socketSplit = 0;                     // stereo_addr: off, A5..A9
    int  m_ultiSplit = 0;                       // sid_split
    bool m_mirroring = true;
    int  m_ultiFilter[2] = {0, 0};              // filter_sel
    float m_gain[DECODES] = {1.0f, 1.0f, 1.0f, 1.0f};
    std::string m_vol[DECODES] = {"0", "0", "0", "0"};
    int m_pan[DECODES] = {2, 8, 5, 5};     // u64_config.cc's defaults
    // The map
    uint8_t m_base[DECODES] = {}, m_mask[DECODES] = {}, m_split[DECODES] = {};
    std::vector<Ref> m_active;
};
