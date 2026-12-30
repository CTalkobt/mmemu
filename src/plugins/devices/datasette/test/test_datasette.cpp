#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>
#include "test_harness.h"
#include "plugins/devices/datasette/main/datasette.h"
#include "libdevices/main/isignal_line.h"
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace {

class MockSignalLine : public ISignalLine {
public:
    bool get() const override { return m_level; }
    void set(bool v) override { m_level = v; m_setCount++; }
    void pulse() override { set(!m_level); set(!m_level); }
    bool m_level = true;
    int  m_setCount = 0;
};

// Write a minimal valid TAP file
fs::path writeTapFile(const std::vector<uint8_t>& pulseData) {
    fs::path p = fs::temp_directory_path() / "mmemu_test_datasette.tap";
    std::ofstream f(p, std::ios::binary);
    f.write("C64-TAPE-RAW", 12);
    uint8_t ver = 1;
    f.write((const char*)&ver, 1);
    uint8_t reserved[3] = {};
    f.write((const char*)reserved, 3);
    uint32_t sz = (uint32_t)pulseData.size();
    uint8_t sizeBytes[4] = {
        (uint8_t)(sz & 0xFF), (uint8_t)((sz >> 8) & 0xFF),
        (uint8_t)((sz >> 16) & 0xFF), (uint8_t)((sz >> 24) & 0xFF)
    };
    f.write((const char*)sizeBytes, 4);
    if (!pulseData.empty())
        f.write((const char*)pulseData.data(), pulseData.size());
    return p;
}

} // namespace

TEST_CASE(datasette_initial_state) {
    Datasette ds;
    DeviceInfo info;
    ds.getDeviceInfo(info);
    ASSERT(info.name == "Datasette");

    // Check state entries
    bool foundPlaying = false;
    for (auto& kv : info.state) {
        if (kv.first == "Playing") {
            ASSERT(kv.second == "no");
            foundPlaying = true;
        }
    }
    ASSERT(foundPlaying);
}

TEST_CASE(datasette_mount_and_play) {
    auto path = writeTapFile({0x30, 0x40, 0x50});

    MockSignalLine sense, motor, readPulse;
    motor.m_level = false; // motor on (active low)

    Datasette ds;
    ds.setSenseLine(&sense);
    ds.setMotorLine(&motor);
    ds.setReadPulseLine(&readPulse);

    ASSERT(ds.mount(path.string()));
    ds.setWobble(0, 0);                                      // exact timing
    ds.tick(Datasette::MOTOR_DELAY);                         // the motor up to speed
    // Sense should go low (button pressed)
    ASSERT(!sense.m_level);

    // Tick enough cycles to generate pulses
    // First pulse: 0x30 * 8 = 384 cycles
    for (int i = 0; i < 400; i++) ds.tick(1);
    ASSERT(readPulse.m_setCount > 0);

    fs::remove(path);
}

TEST_CASE(datasette_mount_invalid) {
    Datasette ds;
    ASSERT(!ds.mount("/tmp/mmemu_nonexistent.tap"));
}

TEST_CASE(datasette_stop_and_rewind) {
    auto path = writeTapFile({0x10, 0x20});

    Datasette ds;
    ASSERT(ds.mount(path.string()));

    ds.stop();
    DeviceInfo info;
    ds.getDeviceInfo(info);
    bool playing = true;
    for (auto& kv : info.state) {
        if (kv.first == "Playing") playing = (kv.second == "yes");
    }
    ASSERT(!playing);

    ds.rewind();
    ds.play();
    ds.getDeviceInfo(info);
    for (auto& kv : info.state) {
        if (kv.first == "Playing") playing = (kv.second == "yes");
    }
    ASSERT(playing);

    fs::remove(path);
}

TEST_CASE(datasette_reset) {
    auto path = writeTapFile({0x10});
    Datasette ds;
    ds.mount(path.string());
    ds.reset();

    DeviceInfo info;
    ds.getDeviceInfo(info);
    for (auto& kv : info.state) {
        if (kv.first == "Playing") ASSERT(kv.second == "no");
        if (kv.first == "Motor On") ASSERT(kv.second == "no");
    }
    fs::remove(path);
}

TEST_CASE(datasette_recording) {
    MockSignalLine sense, motor, write, readPulse;
    motor.m_level = false; // motor on
    write.m_level = true;

    Datasette ds;
    ds.setSenseLine(&sense);
    ds.setMotorLine(&motor);
    ds.setWriteLine(&write);
    ds.setReadPulseLine(&readPulse);

    ASSERT(ds.startRecord());
    ASSERT(ds.isTapeRecording());

    // Two full cycles of the write line, 400 and 240 cycles long: one pulse
    // each, from one 0->1 edge of the write line to the next. The datasette
    // sees a level at the end of a tick, so each edge is followed by a
    // 1-cycle tick.
    auto edge = [&](bool level, int gap) { ds.tick(gap - 1); write.m_level = level; ds.tick(1); };
    edge(false, 100);
    edge(true, 50);             // first 0->1: starts the first pulse
    edge(false, 200);
    edge(true, 200);            // pulse of 400
    edge(false, 120);
    edge(true, 120);            // pulse of 240

    ds.stopTapeRecord();
    ASSERT(!ds.isTapeRecording());

    // Save the recording: TAP v1 stores pulse length / 8
    fs::path p = fs::temp_directory_path() / "mmemu_test_datasette_rec.tap";
    ASSERT(ds.saveTapeRecording(p.string()));
    std::ifstream f(p, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    ASSERT_EQ((int)bytes.size(), 22);
    ASSERT_EQ((int)bytes[20], 400 / 8);
    ASSERT_EQ((int)bytes[21], 240 / 8);

    fs::remove(p);
}

TEST_CASE(datasette_record_no_write_line) {
    Datasette ds;
    // No write line set — startRecord should fail
    ASSERT(!ds.startRecord());
}

TEST_CASE(datasette_control_tape) {
    auto path = writeTapFile({0x10});
    Datasette ds;
    ds.mount(path.string());

    ds.controlTape("stop");
    ds.controlTape("rewind");
    ds.controlTape("play");

    DeviceInfo info;
    ds.getDeviceInfo(info);
    for (auto& kv : info.state) {
        if (kv.first == "Playing") ASSERT(kv.second == "yes");
    }
    fs::remove(path);
}

TEST_CASE(datasette_set_signal_line) {
    MockSignalLine sense, motor, write, readPulse;
    Datasette ds;

    ds.setSignalLine("sense", &sense);
    ds.setSignalLine("motor", &motor);
    ds.setSignalLine("write", &write);
    ds.setSignalLine("readPulse", &readPulse);

    DeviceInfo info;
    ds.getDeviceInfo(info);
    for (auto& kv : info.dependencies) {
        if (kv.first == "Sense Line") ASSERT(kv.second == "connected");
        if (kv.first == "Motor Line") ASSERT(kv.second == "connected");
    }
}

TEST_CASE(datasette_end_of_tape) {
    // Single short pulse — tape should end quickly
    auto path = writeTapFile({0x01});

    MockSignalLine sense, motor, readPulse;
    motor.m_level = false; // motor on
    sense.m_level = false;

    Datasette ds;
    ds.setSenseLine(&sense);
    ds.setMotorLine(&motor);
    ds.setReadPulseLine(&readPulse);
    ds.mount(path.string());
    ds.setWobble(0, 0);                                      // exact timing
    ds.tick(Datasette::MOTOR_DELAY);                         // the motor up to speed

    // Tick past the pulse
    for (int i = 0; i < 100; i++) ds.tick(1);

    // Sense should go high (tape ended, button released)
    ASSERT(sense.m_level);

    fs::remove(path);
}

// Plus/4 / C16 mode: a version 2 C16 TAP gives one half-wave per value
// (value x 16 cycles) and the read line is a level that flips on each,
// starting low (as VICE's datasette)
TEST_CASE(datasette_halfwave_v2_playback) {
    fs::path p = fs::temp_directory_path() / "mmemu_test_c16.tap";
    {
        std::ofstream f(p, std::ios::binary);
        f.write("C16-TAPE-RAW", 12);
        uint8_t hdr[8] = {2, 2, 0, 0, 3, 0, 0, 0};          // v2, C16, PAL; 3 bytes
        f.write((const char*)hdr, 8);
        uint8_t data[3] = {10, 20, 10};
        f.write((const char*)data, 3);
    }
    MockSignalLine sense, motor, read;
    motor.m_level = false;
    Datasette ds;
    ds.setHalfWaveMode(true);
    ds.setSenseLine(&sense);
    ds.setMotorLine(&motor);
    ds.setReadPulseLine(&read);
    ASSERT(ds.mount(p.string()));
    ds.setWobble(0, 0);                                      // exact timing
    ds.tick(Datasette::MOTOR_DELAY);                         // the motor up to speed
    ds.tick(1);
    ASSERT(!read.m_level);                                   // first edge: low
    for (int i = 0; i < 158; ++i) ds.tick(1);               // 10 x 16 = 160 cycles
    ASSERT(!read.m_level);
    ds.tick(2);
    ASSERT(read.m_level);                                    // second half-wave: high
    for (int i = 0; i < 318; ++i) ds.tick(1);               // 20 x 16 = 320
    ASSERT(read.m_level);
    ds.tick(2);
    ASSERT(!read.m_level);
    fs::remove(p);
}

// Version 1 TAPs on a Plus/4: each value is a full wave, two equal halves
TEST_CASE(datasette_halfwave_v1_fullwaves) {
    auto p = writeTapFile({10, 20});
    MockSignalLine sense, motor, read;
    motor.m_level = false;
    Datasette ds;
    ds.setHalfWaveMode(true);
    ds.setSenseLine(&sense);
    ds.setMotorLine(&motor);
    ds.setReadPulseLine(&read);
    ASSERT(ds.mount(p.string()));
    ds.setWobble(0, 0);                                      // exact timing
    ds.tick(Datasette::MOTOR_DELAY);                         // the motor up to speed
    bool last = read.m_level;
    std::vector<int> at;
    for (int t = 0; t < 400; ++t) {
        ds.tick(1);
        if (read.m_level != last) { last = read.m_level; at.push_back(t); }
    }
    // Edges at 0, 80, 160 (wave 1: 2 x 80), 320 (wave 2: 2 x 160)
    // (the first edge comes on the first tick, one cycle early)
    ASSERT(at.size() >= 4);
    ASSERT(at[2] - at[1] == 80 && at[3] - at[2] == 160);
    ASSERT(at[1] - at[0] >= 79 && at[1] - at[0] <= 80);
    fs::remove(p);
}

// Recording in Plus/4 mode: every edge of the write line ends a half-wave,
// the first counted from a falling edge, saved as a C16 version 2 TAP
TEST_CASE(datasette_halfwave_record) {
    MockSignalLine sense, motor, write;
    motor.m_level = false;
    write.m_level = false;
    Datasette ds;
    ds.setHalfWaveMode(true);
    ds.setSenseLine(&sense);
    ds.setMotorLine(&motor);
    ds.setWriteLine(&write);
    ASSERT(ds.startRecord());
    auto run = [&](int n) { for (int i = 0; i < n; ++i) ds.tick(1); };
    run(100); write.m_level = true;                          // rising first: not a wave start
    run(500); write.m_level = false;                         // falling: waves start here
    run(320); write.m_level = true;                          // 320 / 16 = 20
    run(320); write.m_level = false;
    run(640); write.m_level = true;                          // 40
    run(10);
    ds.stopRecord();
    fs::path p = fs::temp_directory_path() / "mmemu_test_c16_rec.tap";
    ASSERT(ds.saveRecording(p.string()));
    std::ifstream f(p, std::ios::binary);
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    ASSERT(b.size() == 23);
    ASSERT(std::string(b.begin(), b.begin() + 12) == "C16-TAPE-RAW");
    ASSERT(b[12] == 2 && b[13] == 2);                        // version 2, C16
    ASSERT(b[20] == 20 && b[21] == 20 && b[22] == 40);
    fs::remove(p);
}

// The motor (#549, VICE datasette.c MOTOR_DELAY): the tape starts moving
// 32000 cycles after the motor line turns on and runs down for 32000
// cycles after it turns off
TEST_CASE(datasette_motor_start_up_and_run_down) {
    auto path = writeTapFile(std::vector<uint8_t>(2000, 0x10));   // 128-cycle waves
    MockSignalLine sense, motor, readPulse;
    motor.m_level = false;
    Datasette ds;
    ds.setSenseLine(&sense);
    ds.setMotorLine(&motor);
    ds.setReadPulseLine(&readPulse);
    ASSERT(ds.mount(path.string()));
    for (int i = 0; i < 31900; i += 100) ds.tick(100);
    EXPECT_EQ(readPulse.m_setCount, 0);                          // not up to speed yet
    ASSERT(!ds.tapeMoving());
    for (int i = 0; i < 1000; i += 100) ds.tick(100);
    ASSERT(ds.tapeMoving());
    ASSERT(readPulse.m_setCount > 0);
    motor.m_level = true;                                        // motor off: runs down
    int before = readPulse.m_setCount;
    for (int i = 0; i < 30000; i += 100) ds.tick(100);
    ASSERT(readPulse.m_setCount > before + 400);                 // ~234 more waves
    for (int i = 0; i < 3000; i += 100) ds.tick(100);
    ASSERT(!ds.tapeMoving());
    before = readPulse.m_setCount;
    for (int i = 0; i < 10000; i += 100) ds.tick(100);
    EXPECT_EQ(readPulse.m_setCount, before);                     // stopped
    fs::remove(path);
}

// Rewind and fast forward wind at the reels' speed (VICE datasette_read_bit:
// 4 turns a second through a 0.525 gear, the hub's radius growing with the
// tape on it): 11 to 21 times playing speed, stopping at the end
TEST_CASE(datasette_rewind_and_fast_forward_take_time) {
    auto path = writeTapFile(std::vector<uint8_t>(2000, 0xFF));   // 2040-cycle waves: ~4.1M cycles
    MockSignalLine sense, motor, readPulse;
    motor.m_level = false;
    Datasette ds;
    ds.setSenseLine(&sense);
    ds.setMotorLine(&motor);
    ds.setReadPulseLine(&readPulse);
    ASSERT(ds.mount(path.string()));
    ds.setWobble(0, 0);
    ds.tick(Datasette::MOTOR_DELAY);
    for (int i = 0; i < 1000000; i += 500) ds.tick(500);        // play ~1M cycles
    const double played = ds.tapePosition();
    ASSERT(played > 990000 && played < 1010000);
    ds.rewind();
    ASSERT(!sense.m_level);                                      // the button is down
    for (int i = 0; i < 40000; i += 1000) ds.tick(1000);
    EXPECT_EQ(ds.winding(), -1);                                 // still winding
    ASSERT(ds.tapePosition() < played && ds.tapePosition() > 0);
    int t = 40000;
    while (ds.winding() && t < 200000) { ds.tick(1000); t += 1000; }
    EXPECT_EQ(ds.winding(), 0);
    ASSERT(t > (int)(played / 22) && t < (int)(played / 10));    // ~90000 cycles
    EXPECT_EQ(ds.tapePosition(), 0.0);
    ASSERT(sense.m_level);                                       // released at the start
    // Fast forward to the end: the whole tape at 11-21 times
    const double length = 2000.0 * 0xFF * 8;
    ds.fastForward();
    t = 0;
    while (ds.winding() && t < 1000000) { ds.tick(1000); t += 1000; }
    EXPECT_EQ(ds.winding(), 0);
    ASSERT(t > (int)(length / 22) && t < (int)(length / 10));
    ASSERT(ds.tapePosition() > length - 2100);
    // Rewinding part way, then play: playing goes on from there
    ds.rewind();
    for (int i = 0; i < 20000; i += 1000) ds.tick(1000);
    const double at = ds.tapePosition();
    ds.play();
    ASSERT(std::abs(ds.tapePosition() - at) <= 2040);
    // "start" goes back at once
    ds.toStart();
    EXPECT_EQ(ds.tapePosition(), 0.0);
    fs::remove(path);
}

// Speed wobble (VICE's default +/- 0.5% at 3 Hz): wave lengths vary about
// their recorded length; off, they are exact (the first wave, one cycle
// early, left out)
TEST_CASE(datasette_wobble) {
    auto path = writeTapFile(std::vector<uint8_t>(400, 0xFF));    // 2040 cycles each
    for (int pass = 0; pass < 2; ++pass) {
        MockSignalLine sense, motor, readPulse;
        motor.m_level = false;
        Datasette ds;
        ds.setSenseLine(&sense);
        ds.setMotorLine(&motor);
        ds.setReadPulseLine(&readPulse);
        ASSERT(ds.mount(path.string()));
        if (pass) ds.setWobble(0, 0);
        ds.tick(Datasette::MOTOR_DELAY);
        int last = -1, count = readPulse.m_setCount, lo = 1 << 30, hi = 0;
        long sum = 0, n = 0;
        for (int t = 0; t < 400 * 2040; ++t) {
            ds.tick(1);
            if (readPulse.m_setCount != count) {
                count = readPulse.m_setCount;
                if (last >= 0 && n++ > 0) { const int d = t - last; lo = std::min(lo, d); hi = std::max(hi, d); sum += d; }
                last = t;
            }
        }
        ASSERT(n > 300);
        if (pass == 0) {
            ASSERT(lo < 2035 && hi > 2045);                      // +/- ~10 cycles
            ASSERT(lo > 2025 && hi < 2055);
            ASSERT(std::abs((double)sum / (n - 1) - 2040) < 3);
        } else {
            EXPECT_EQ(lo, 2040);
            EXPECT_EQ(hi, 2040);
        }
    }
    fs::remove(path);
}
