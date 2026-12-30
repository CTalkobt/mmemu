#pragma once

#include "libdevices/main/io_handler.h"
#include "libdevices/main/isignal_line.h"
#include "plugins/cbm-loader/main/tap_parser.h"
#include <cstdio>
#include <vector>
#include <string>

class Datasette : public IOHandler {
public:
    Datasette();
    ~Datasette() override = default;

    // IOHandler interface
    const char* name() const override { return m_name.c_str(); }
    void setName(const std::string& name) override { m_name = name; }
    uint32_t baseAddr() const override { return 0; }
    uint32_t addrMask() const override { return 0; }
    bool ioRead(IBus* bus, uint32_t addr, uint8_t* val) override { return false; }
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override { return false; }
    void reset() override;
    void tick(uint64_t cycles) override;
    void getDeviceInfo(DeviceInfo& out) const override;

    // Tape controls (the deck's buttons). Like a real deck (and VICE's
    // datasette.c), the tape moves only while the computer's motor line
    // drives it: it starts 32000 cycles after the line turns on and runs
    // down for 32000 cycles after it turns off. Fast forward and rewind
    // wind at the reels' speed (4 turns a second, the hub growing with the
    // tape on it: about 11 to 21 times playing speed) and stop at the end.
    bool mount(const std::string& path);
    void play();
    void stop();
    void rewind();
    void fastForward();
    /** Back to the start of the tape at once (no winding). */
    void toStart();
    /**
     * Speed wobble: the playing speed varies by +/- `amplitude` (a fraction,
     * VICE's default 0.005) at `hz` (default 3). 0 turns it off.
     */
    void setWobble(double amplitude, double hz) { m_wobbleAmp = amplitude; m_wobbleHz = hz; }
    /** The clock `tick` counts (985248 Hz, a PAL C64, unless set). */
    void setClockHz(double hz) { if (hz > 0) m_clockHz = hz; }
    /** Where the tape is, in cycles of playing from its start. */
    double tapePosition() const;
    /** -1 rewinding, +1 fast forwarding, 0 otherwise. */
    int winding() const { return m_wind; }
    /** The tape is moving (the motor up to speed and not yet run down). */
    bool tapeMoving() const { return m_running; }

    // Recording controls
    bool startRecord();
    void stopRecord();
    bool saveRecording(const std::string& path);

    /**
     * Plus/4 and C16 behaviour (VICE's TAPE_BEHAVIOUR_C16): the read line is
     * a level that flips every half-wave (the 7501 port's cassette input),
     * not a pulse per wave. A version 2 TAP gives one half-wave per value
     * (value x 16 cycles of the TED clock), version 0/1 a full wave as two
     * equal halves (value x 8 each). Recordings are C16 version 2 TAPs of
     * the write line's half-waves. Cycles are those `tick` counts (the TED's
     * 1,773,447 Hz on a PAL Plus/4, as in VICE).
     */
    void setHalfWaveMode(bool on, bool ntsc = false) {
        m_halfWave = on;
        m_tape.setRecordC16(on, ntsc);
        if (on) m_clockHz = ntsc ? 1789772.0 : 1773447.0;   // the TED's clock (VICE)
    }

    // Wiring
    void setSenseLine(ISignalLine* line) { m_senseLine = line; }
    void setMotorLine(ISignalLine* line) { m_motorLine = line; }
    void setWriteLine(ISignalLine* line) { m_writeLine = line; }
    void setReadPulseLine(ISignalLine* line) { m_readPulseLine = line; }

    bool mountTape(const std::string& path) override { return mount(path); }
    void controlTape(const std::string& op) override {
        if      (op == "play")       play();
        else if (op == "stop")       stop();
        else if (op == "rewind")     rewind();
        else if (op == "ff" || op == "forward") fastForward();
        else if (op == "start")      toStart();
        else if (op.rfind("wobble", 0) == 0) {
            double a = 0, f = 3;                // "wobble <percent> [hz]", "wobble off"
            if (std::sscanf(op.c_str(), "wobble %lf %lf", &a, &f) < 1) a = 0;
            setWobble(a / 100.0, f);
        }
        else if (op == "record")     startRecord();
        else if (op == "stoprecord") stopRecord();
    }

    bool startTapeRecord()                          override { return startRecord(); }
    void stopTapeRecord()                           override { stopRecord(); }
    bool saveTapeRecording(const std::string& path) override { return saveRecording(path); }
    bool isTapeRecording() const                    override { return m_recording; }

    void setSignalLine(const char* name, ISignalLine* line) override {
        std::string n(name);
        if (n == "sense")     m_senseLine     = line;
        if (n == "motor")     m_motorLine     = line;
        if (n == "write")     m_writeLine     = line;
        if (n == "readPulse") m_readPulseLine = line;
    }

    static constexpr uint64_t MOTOR_DELAY = 32000;   // VICE: start-up and run-down

private:
    uint32_t nextHalfWave();
    uint32_t nextPlayPulse();
    uint64_t moveMotor(uint64_t cycles);
    void wind(uint64_t cycles);
    void seekTo(double pos);
    void releaseButton();
    double windRatio(double reelCycles) const;

    TapArchive m_tape;
    uint32_t   m_offset = 0;
    int32_t    m_pulseRemaining = 0;
    bool       m_pulseLevel = true;
    bool       m_playing = false;
    bool       m_motorOn = false;
    bool       m_buttonPressed = false;
    bool       m_halfWave = false;        // Plus/4 / C16 read and record
    bool       m_readLevel = true;
    bool       m_secondHalf = false;      // v0/v1 TAP in half-wave mode: the wave's second half
    uint32_t   m_fullGap = 0;

    bool       m_recording = false;
    bool       m_lastWriteLevel = true;
    uint64_t   m_writePulseStart = 0;
    bool       m_haveWriteEdge = false;   // a 0->1 edge seen since recording began
    uint64_t   m_totalCycles = 0;

    bool       m_running = false;         // the tape moving
    uint64_t   m_motorCount = 0;          // cycles since the line changed (start-up / run-down)
    int        m_wind = 0;                // +1 fast forward, -1 rewind
    double     m_windPos = 0;             // the position while winding, cycles of playing
    double     m_playPos = 0;             // cycles of playing from the start to m_offset
    double     m_tapeLength = 0;          // all of the tape, cycles of playing
    double     m_clockHz = 985248.0;
    double     m_wobbleAmp = 0.005, m_wobbleHz = 3.0;
    double     m_wobblePhase = 0, m_wobbleRest = 0;

    ISignalLine* m_senseLine     = nullptr;
    ISignalLine* m_motorLine     = nullptr;
    ISignalLine* m_writeLine     = nullptr;
    ISignalLine* m_readPulseLine = nullptr;
    std::string  m_name = "Datasette";
};
