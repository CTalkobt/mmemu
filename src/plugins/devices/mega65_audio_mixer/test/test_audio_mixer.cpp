// The MEGA65 audio mixer against audio_mixer.vhdl / sdcardio.vhdl
#include "test_harness.h"
#include "plugins/devices/mega65_audio_mixer/main/audio_mixer.h"
#include "plugins/devices/audio_dma/main/audio_dma.h"

namespace {
uint8_t rd(Mega65AudioMixer& m, uint32_t a) { uint8_t v = 0; m.ioRead(nullptr, a, &v); return v; }
void wr(Mega65AudioMixer& m, uint32_t a, uint8_t v) { m.ioWrite(nullptr, a, v); }
}

// A coefficient byte: $D6F4 picks it (odd = the high half), $D6F5 writes it
// and keeps the other half
TEST_CASE(m65mix_coefficient_bytes) {
    Mega65AudioMixer m;
    wr(m, 0xD6F4, 0x05);
    ASSERT_EQ((int)rd(m, 0xD6F4), 0x05);
    wr(m, 0xD6F5, 0x12);
    ASSERT_EQ((int)m.coefficient(2), 0x1200 | (m.coefficient(2) & 0xFF));
    wr(m, 0xD6F4, 0x04);
    wr(m, 0xD6F5, 0x34);
    ASSERT_EQ((int)m.coefficient(2), 0x1234);
    ASSERT_EQ((int)rd(m, 0xD6F5), 0x34);
    wr(m, 0xD6F4, 0x05);
    ASSERT_EQ((int)rd(m, 0xD6F5), 0x12);
}

// What HYPPO's audiomix_setup and the default stereo configuration leave:
// right SIDs (source 1) $4040 left, $BEBE right; PCM likewise; masters $FFFF
TEST_CASE(m65mix_hyppo_defaults) {
    Mega65AudioMixer m;
    ASSERT_EQ((int)m.coefficient(0 * 16 + 0), 0xBEBE);     // left SIDs -> left
    ASSERT_EQ((int)m.coefficient(0 * 16 + 1), 0x4040);     // right SIDs -> left
    ASSERT_EQ((int)m.coefficient(1 * 16 + 1), 0xBEBE);     // right SIDs -> right
    ASSERT_EQ((int)m.coefficient(0 * 16 + 8), 0xBEBE);     // PCM L -> left
    ASSERT_EQ((int)m.coefficient(1 * 16 + 9), 0xBEBE);     // PCM R -> right
    ASSERT_EQ((int)m.coefficient(15), 0xFFFF);             // master left
    ASSERT_EQ((int)m.coefficient(31), 0xFFFF);             // master right
    ASSERT_EQ((int)m.coefficient(0 * 16 + 2), 0);          // modem: silent
}

// multiply_by_volume_coefficient: |v| x (c + 1) >> 16, with v's sign; the
// sum saturates
TEST_CASE(m65mix_scale_and_saturate) {
    ASSERT_EQ((int)Mega65AudioMixer::scale(0x4000, 0xFFFF), 0x4000);
    ASSERT_EQ((int)Mega65AudioMixer::scale(-0x4000, 0x7FFF), -0x2000);
    ASSERT_EQ((int)Mega65AudioMixer::scale(1000, 0), 0);
    Mega65AudioMixer m;
    for (int i = 0; i < 16; i++) m.setCoefficient(i, 0xFFFF);
    int16_t src[16] = {};
    src[1] = 30000;
    src[8] = 30000;
    int16_t out[8];
    m.mix(src, out);
    ASSERT_EQ((int)out[0], 32767);
    src[1] = -30000; src[8] = -30000;
    m.mix(src, out);
    ASSERT_EQ((int)out[0], -32768);
}

// $D6F8-$D6FB reach the audio DMA, whose output is them while $D711 bit 7
// is clear; $D6FC/$D6FD read back the source $D6F4 picks, or an output
TEST_CASE(m65mix_pcm_registers_and_readback) {
    Mega65AudioMixer m;
    AudioDmaDevice a(0xD710);
    m.setPcmRegs([&](int r) { return a.readPcm(r); }, [&](int r, uint8_t v) { a.writePcm(r, v); });
    m.setSources([&](int16_t* s) { s[8] = a.pcmSelectedLeft(); s[9] = a.pcmSelectedRight(); });
    wr(m, 0xD6F8, 0x00); wr(m, 0xD6F9, 0x40);   // left $4000
    wr(m, 0xD6FA, 0x00); wr(m, 0xD6FB, 0xC0);   // right -$4000
    ASSERT_EQ((int)rd(m, 0xD6F9), 0x40);
    ASSERT_EQ((int)a.pcmSelectedLeft(), 0x4000);
    wr(m, 0xD6F4, 8);
    ASSERT_EQ((int)rd(m, 0xD6FD), 0x40);
    wr(m, 0xD6F4, 9);
    ASSERT_EQ((int)rd(m, 0xD6FD), 0xC0);
    // output 0 (left): $4000 x $BEBE + -$4000 x $4040
    wr(m, 0xD6F4, 16);
    const int expect = Mega65AudioMixer::scale(Mega65AudioMixer::scale(0x4000, 0xBEBE)
                                               + Mega65AudioMixer::scale(-0x4000, 0x4040), 0xFFFF);
    ASSERT_EQ((int)(int16_t)(rd(m, 0xD6FC) | (rd(m, 0xD6FD) << 8)), expect);
    wr(m, 0xD6F4, 0x30);
    ASSERT_EQ((int)rd(m, 0xD6FC), 0xAD);
    ASSERT_EQ((int)rd(m, 0xD6FD), 0xDE);
    // the PCM registers play through the audio DMA's output
    a.setSampleRate(44100);
    a.advance(40500000 / 100);
    float buf[8];
    ASSERT(a.pullStereo(buf, 4) == 4);
    ASSERT(buf[0] > 0.49f && buf[0] < 0.51f);
    ASSERT(buf[1] < -0.49f && buf[1] > -0.51f);
}

// The SID pair's frame: the two SIDs are the right SIDs (source 1)
TEST_CASE(m65mix_frame_routes_sids_right) {
    Mega65AudioMixer m;
    float out[2];
    m.mixFrame(0.5f, 0.0f, 0.0f, 0.0f, out);
    ASSERT(out[1] > out[0] * 2.9f && out[1] < out[0] * 3.0f);   // $BEBE vs $4040
    ASSERT(out[1] > 0.37f && out[1] < 0.375f);
}
