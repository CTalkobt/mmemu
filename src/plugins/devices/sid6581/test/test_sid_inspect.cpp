#include "test_harness.h"
#include "plugins/devices/sid6581/main/sid6581.h"
#include "plugins/devices/sid_pair/main/sid_pair.h"
#include "libdebug/main/audio_scope.h"
#include <cmath>
#include <vector>

// IAudioInspect (#30): voice state and scope history for the SID Scope pane.

namespace {

constexpr uint32_t BASE = 0xD400;

void w(IOHandler& h, uint32_t reg, uint8_t v) { h.ioWrite(nullptr, BASE + reg, v); }

// Run like a CPU does: many short ticks.
void run(IOHandler& h, uint64_t cycles) {
    for (uint64_t done = 0; done < cycles; done += 20) h.tick(20);
}

} // namespace

TEST_CASE(sid_inspect_voice_info) {
    SID6581 sid("SID", BASE);
    sid.setClockHz(985248);
    sid.setSampleRate(44100);
    run(sid, 10000);   // the envelopes power up at $AA and fall to 0
    IAudioInspect* insp = &sid;

    ASSERT(insp->chipCount() == 1);
    ASSERT(insp->chipName(0) == "SID $D400");
    ASSERT(insp->voiceCount(0) == 3);

    // Voice 1: 440 Hz pulse, PW 50%, A=0 D=9 S=10 R=5, gate on
    w(sid, SID6581::V1_FREQ_LO, 0x45); w(sid, SID6581::V1_FREQ_HI, 0x1D);   // $1D45
    w(sid, SID6581::V1_PW_LO, 0x00);   w(sid, SID6581::V1_PW_HI, 0x08);
    w(sid, SID6581::V1_AD, 0x09);      w(sid, SID6581::V1_SR, 0xA5);
    w(sid, SID6581::V1_CR, SID6581::CR_PULSE | SID6581::CR_GATE);
    w(sid, SID6581::RES_FILT, 0x02);     // voice 2 through the filter
    w(sid, SID6581::MODE_VOL, 0x8F);     // voice 3 off, volume 15

    IAudioInspect::VoiceInfo vi;
    ASSERT(insp->voiceInfo(0, 0, vi));
    ASSERT(vi.freq == 0x1D45);
    ASSERT(std::fabs(vi.freqHz - 440.0) < 0.1);
    ASSERT(vi.pulseWidth == 0x800);
    ASSERT(vi.control == (SID6581::CR_PULSE | SID6581::CR_GATE));
    ASSERT(vi.attack == 0 && vi.decay == 9 && vi.sustain == 10 && vi.release == 5);
    ASSERT(!vi.filtered && !vi.muted);

    run(sid, 5000);   // attack 0 (2 ms) is over after ~5 ms
    ASSERT(insp->voiceInfo(0, 0, vi));
    ASSERT(vi.envPhase == IAudioInspect::EnvPhase::Decay);
    ASSERT(vi.envLevel > 0xA0);

    ASSERT(insp->voiceInfo(0, 1, vi) && vi.filtered && vi.envPhase == IAudioInspect::EnvPhase::Idle);
    ASSERT(insp->voiceInfo(0, 2, vi) && vi.muted);
    ASSERT(!insp->voiceInfo(0, 3, vi));
    ASSERT(!insp->voiceInfo(1, 0, vi));
}

TEST_CASE(sid_inspect_filter_info) {
    SID6581 sid("SID", BASE);
    IAudioInspect* insp = &sid;
    w(sid, SID6581::FC_LO, 0x05);
    w(sid, SID6581::FC_HI, 0x80);          // cutoff $405
    w(sid, SID6581::RES_FILT, 0xC9);       // resonance 12, voices 1 and the external input
    w(sid, SID6581::MODE_VOL, 0x5A);       // low and high pass (notch), volume 10
    IAudioInspect::FilterInfo f;
    ASSERT(insp->filterInfo(0, f));
    ASSERT(f.cutoff == 0x405);
    ASSERT(f.resonance == 12 && f.routing == 0x09);
    ASSERT(f.lowPass && !f.bandPass && f.highPass);
    ASSERT(f.volume == 10 && !f.voice3Off);
    ASSERT(f.model == 6581);
    sid.setFilterVariant(1);
    ASSERT(insp->filterInfo(0, f) && f.model == 8580);
    ASSERT(!insp->filterInfo(1, f));
}

TEST_CASE(sid_inspect_scope_records_voices_and_output) {
    SID6581 sid("SID", BASE);
    sid.setClockHz(985248);
    sid.setSampleRate(44100);
    IAudioInspect* insp = &sid;

    std::vector<float> buf(insp->scopeCapacity());
    ASSERT(insp->scopeSamples(0, 0, buf.data(), 100) == 0);   // nothing recorded yet

    // Voice 1: ~1 kHz sawtooth, instant attack, full sustain
    w(sid, SID6581::V1_FREQ_LO, 0x00); w(sid, SID6581::V1_FREQ_HI, 0x43);
    w(sid, SID6581::V1_AD, 0x00);      w(sid, SID6581::V1_SR, 0xF0);
    w(sid, SID6581::V1_CR, SID6581::CR_SAW | SID6581::CR_GATE);
    w(sid, SID6581::MODE_VOL, 0x0F);

    run(sid, 22340);   // ~1000 samples at 44.1 kHz
    int n = insp->scopeSamples(0, 0, buf.data(), 2000);
    ASSERT(n >= 995 && n <= 1001);

    // A sawtooth: spans most of [-1, 1], rises between a few sharp drops
    float lo = 1, hi = -1;
    int rises = 0, drops = 0;
    for (int i = 500; i < n; ++i) {   // after the attack
        lo = std::min(lo, buf[i]); hi = std::max(hi, buf[i]);
        if (buf[i] > buf[i - 1]) ++rises;
        else if (buf[i] < buf[i - 1] - 0.5f) ++drops;
    }
    ASSERT(lo < -0.8f && hi > 0.8f);
    ASSERT(drops >= 8 && drops <= 14);        // ~1 kHz over ~11 ms
    ASSERT(rises > (n - 500) * 8 / 10);

    // Silent voice 2 is flat; the output carries voice 1
    ASSERT(insp->scopeSamples(0, 1, buf.data(), 500) == 500);
    for (int i = 0; i < 500; ++i) ASSERT(buf[i] == 0.0f);
    ASSERT(insp->scopeSamples(0, 3, buf.data(), 500) == 500);
    float peak = 0;
    for (int i = 0; i < 500; ++i) peak = std::max(peak, std::fabs(buf[i]));
    ASSERT(peak > 0.2f);

    ASSERT(insp->scopeSamples(0, 4, buf.data(), 10) == 0);   // no such channel
}

TEST_CASE(sid_inspect_scope_voice3_off_and_wrap) {
    SID6581 sid("SID", BASE);
    sid.setClockHz(985248);
    sid.setSampleRate(44100);
    IAudioInspect* insp = &sid;

    // Only voice 3 plays, disconnected from the output ($D418 bit 7)
    w(sid, SID6581::V3_FREQ_LO, 0x00); w(sid, SID6581::V3_FREQ_HI, 0x20);
    w(sid, SID6581::V3_AD, 0x00);      w(sid, SID6581::V3_SR, 0xF0);
    w(sid, SID6581::V3_CR, SID6581::CR_TRI | SID6581::CR_GATE);
    w(sid, SID6581::MODE_VOL, 0x8F);

    run(sid, 200000);   // ~9000 samples: the history wraps
    int cap = insp->scopeCapacity();
    std::vector<float> all(cap + 100), last(1);
    ASSERT(insp->scopeSamples(0, 2, all.data(), cap + 100) == cap);
    ASSERT(insp->scopeSamples(0, 2, last.data(), 1) == 1);
    ASSERT(last[0] == all[cap - 1]);   // oldest first, newest last

    float peak = 0;
    for (int i = 0; i < cap; ++i) peak = std::max(peak, std::fabs(all[i]));
    ASSERT(peak > 0.8f);              // the scope shows voice 3...
    ASSERT(insp->scopeSamples(0, 3, all.data(), cap) == cap);
    // ...but it is not heard. (The output is not exactly 0: setting the volume
    // steps the 6581's DC level, which the output high-pass drains in ~10 ms.)
    for (int i = 0; i < cap; ++i) ASSERT(std::fabs(all[i]) < 1e-3f);

    sid.reset();
    ASSERT(insp->scopeSamples(0, 2, all.data(), 10) == 0);
}

TEST_CASE(sid_pair_inspect_two_chips) {
    SidPair pair;
    IAudioInspect* insp = &pair;
    ASSERT(insp->chipCount() == 2);
    ASSERT(insp->chipName(0) == "SID1 $D400");
    ASSERT(insp->chipName(1) == "SID2 $D420");
    ASSERT(insp->voiceCount(1) == 3);

    pair.ioWrite(nullptr, 0xD420 + SID6581::V2_FREQ_LO, 0x34);   // SID2 voice 2
    pair.ioWrite(nullptr, 0xD420 + SID6581::V2_FREQ_HI, 0x12);
    IAudioInspect::VoiceInfo vi;
    ASSERT(insp->voiceInfo(1, 1, vi) && vi.freq == 0x1234);
    ASSERT(insp->voiceInfo(0, 1, vi) && vi.freq == 0);
    ASSERT(!insp->voiceInfo(2, 0, vi));
}

// The MEGA65's four SIDs (iomapper.vhdl): $D400 $D420 $D440 $D460, repeated
// at $D480-$D4FF and, in C64 I/O, at $D500-$D5FF in the order 3, 4, 1, 2
TEST_CASE(sid_quad_decode) {
    SidPair p;
    p.setQuad(true);
    bool c64 = true;
    p.setC64Io([&]() { return c64; });
    IAudioInspect* insp = &p;
    ASSERT(insp->chipCount() == 4);
    IAudioInspect::VoiceInfo vi;
    p.ioWrite(nullptr, 0xD440 + SID6581::V1_FREQ_LO, 0x11);          // SID3
    p.ioWrite(nullptr, 0xD4E0 + SID6581::V1_FREQ_LO, 0x22);          // repeat of SID4
    p.ioWrite(nullptr, 0xD540 + SID6581::V1_FREQ_LO, 0x33);          // $D5xx: SID1
    ASSERT(insp->voiceInfo(2, 0, vi) && vi.freq == 0x11);
    ASSERT(insp->voiceInfo(3, 0, vi) && vi.freq == 0x22);
    ASSERT(insp->voiceInfo(0, 0, vi) && vi.freq == 0x33);
    p.ioWrite(nullptr, 0xD500 + SID6581::V1_FREQ_LO, 0x44);          // $D5xx: SID3
    ASSERT(insp->voiceInfo(2, 0, vi) && vi.freq == 0x44);
    c64 = false;                                                     // not in C65 / MEGA65 I/O
    ASSERT(!p.ioWrite(nullptr, 0xD500 + SID6581::V1_FREQ_LO, 0x55));
}

// $D63C bit 4 maps the pan registers (+$1D left, +$1E right); they reset to
// $00/$FF for the right SIDs and $FF/$00 for the left ones
TEST_CASE(sid_quad_pans) {
    SidPair p;
    p.setQuad(true);
    uint8_t v = 0;
    ASSERT(p.panLeft(0) == 0x00 && p.panRight(0) == 0xFF);
    ASSERT(p.panLeft(2) == 0xFF && p.panRight(2) == 0x00);
    p.ioWrite(nullptr, 0xD41D, 0x80);                                // not mapped yet
    ASSERT(p.panLeft(0) == 0x00);
    p.ioWrite(nullptr, 0xD63C, 0x10);
    p.ioRead(nullptr, 0xD63C, &v);
    ASSERT(v == 0x10);
    p.ioWrite(nullptr, 0xD41D, 0x80);
    p.ioWrite(nullptr, 0xD47E, 0x40);                                // SID4 right
    ASSERT(p.panLeft(0) == 0x80 && p.panRight(3) == 0x40);
    p.ioRead(nullptr, 0xD41D, &v);
    ASSERT(v == 0x80);
    p.reset();
    ASSERT(p.panLeft(0) == 0x00 && p.panRight(3) == 0x00);
    // multiply_by_volume_coefficient: x (pan + 1) / 256, 0 for pan 0
    ASSERT(SidPair::panScale(0.5f, 0xFF) == 0.5f);
    ASSERT(SidPair::panScale(0.5f, 0x7F) == 0.25f);
    ASSERT(SidPair::panScale(0.5f, 0x00) == 0.0f);
}

// --- Scope helpers (libdebug/main/audio_scope) ---

TEST_CASE(scope_note_name) {
    int cents = 99;
    ASSERT(scope::noteName(440.0, &cents) == "A4" && cents == 0);
    ASSERT(scope::noteName(261.63) == "C4");
    ASSERT(scope::noteName(277.18) == "C#4");
    ASSERT(scope::noteName(32.70) == "C1");
    ASSERT(scope::noteName(452.0, &cents) == "A4" && cents == 47);
    ASSERT(scope::noteName(454.0, &cents) == "A#4" && cents == -46);
    ASSERT(scope::noteName(4.0, &cents).empty() && cents == 0);
    ASSERT(scope::noteName(0.0).empty());
}

TEST_CASE(scope_control_text) {
    ASSERT(scope::controlText(0x00) == "-");
    ASSERT(scope::controlText(0x41) == "Pulse Gate");
    ASSERT(scope::controlText(0x15) == "Tri Ring Gate");
    ASSERT(scope::controlText(0x62) == "Saw+Pulse Sync");
    ASSERT(scope::controlText(0x88) == "Noise Test");
}

TEST_CASE(scope_find_trigger) {
    // A 100-sample-period sine over 1000 samples
    std::vector<float> s(1000);
    for (int i = 0; i < 1000; ++i) s[i] = (float)std::sin(2 * 3.14159265 * (i + 30) / 100.0);
    // Rising crossings are at i = 70, 170, ... 970. With a 250-sample window
    // the latest start that fits is 750; the latest crossing at or before it is 670.
    int t = scope::findTrigger(s.data(), 1000, 250);
    ASSERT(t == 670 || t == 671);
    ASSERT(s[t - 1] < 0 && s[t] >= 0);

    // Too short for the window, flat, or only noise near zero: no trigger
    ASSERT(scope::findTrigger(s.data(), 200, 250) == -1);
    std::vector<float> flat(1000, 0.0f);
    ASSERT(scope::findTrigger(flat.data(), 1000, 250) == -1);
    std::vector<float> hum(1000);
    for (int i = 0; i < 1000; ++i) hum[i] = (i & 1) ? 0.005f : -0.005f;
    ASSERT(scope::findTrigger(hum.data(), 1000, 250) == -1);
}

TEST_CASE(scope_envelope_times) {
    ASSERT(scope::attackMs(0) == 2 && scope::attackMs(15) == 8000);
    ASSERT(scope::decayReleaseMs(0) == 6 && scope::decayReleaseMs(9) == 750);
}

TEST_CASE(scope_render_image) {
    SID6581 sid("SID", BASE);
    sid.setClockHz(985248);
    sid.setSampleRate(44100);
    scope::RenderOptions opt;
    opt.width = 400;
    opt.rowHeight = 80;
    ASSERT(scope::renderScope(nullptr, opt).argb.empty());
    opt.chip = 1;
    ASSERT(scope::renderScope(&sid, opt).argb.empty());   // no such chip
    opt.chip = 0;

    // Voice 1 plays a sawtooth; voices 2 and 3 are silent
    w(sid, SID6581::V1_FREQ_LO, 0x00); w(sid, SID6581::V1_FREQ_HI, 0x43);
    w(sid, SID6581::V1_AD, 0x00);      w(sid, SID6581::V1_SR, 0xF0);
    w(sid, SID6581::V1_CR, SID6581::CR_SAW | SID6581::CR_GATE);
    w(sid, SID6581::MODE_VOL, 0x0F);
    run(sid, 30000);

    scope::Image img = scope::renderScope(&sid, opt);
    ASSERT(img.width == 400 && img.height == 4 * 80);
    ASSERT(img.argb.size() == (size_t)400 * 320);
    auto count = [&](int row, uint32_t colour, int xMax) {
        int n = 0;
        for (int y = row * 80; y < (row + 1) * 80; ++y)
            for (int x = 0; x < xMax; ++x) n += img.argb[(size_t)y * 400 + x] == colour;
        return n;
    };
    // Voice 1's trace spans many rows; voice 2's is a flat line plus its label
    int traceW = 400 - 12 - 90 - 8;   // left of the envelope diagram
    ASSERT(count(0, scope::traceColour(0), traceW) > 300);
    ASSERT(count(1, scope::traceColour(1), traceW) < traceW + 100);
    ASSERT(count(3, scope::traceColour(3), 400) > 300);   // the output follows voice 1
    // Labels are drawn: text pixels in the voice 1 header
    int text = 0;
    for (int y = 0; y < 24; ++y) for (int x = 0; x < 400; ++x) text += img.argb[(size_t)y * 400 + x] == scope::COLOUR_TEXT;
    ASSERT(text > 50);
}
