#include "datasette.h"
#include <cmath>
#include <iostream>

namespace {
// VICE datasette.h: the tape's thickness, the empty hub's radius, playing
// speed (m/s), the gear ratio and the reel's turns a second winding
constexpr double DS_D = 1.27e-5, DS_R = 1.07e-2, DS_V_PLAY = 4.76e-2, DS_G = 0.525, DS_RPS_FAST = 4.0;
constexpr double PI = 3.14159265358979;
}

Datasette::Datasette() {
    Datasette::reset();
}

void Datasette::reset() {
    m_offset = 0;
    m_pulseRemaining = 0;
    m_pulseLevel = true;
    m_playing = false;
    m_motorOn = false;
    m_buttonPressed = false;
    if (m_senseLine) m_senseLine->set(true);  // no button down
    m_recording = false;
    m_lastWriteLevel = true;
    m_writePulseStart = 0;
    m_totalCycles = 0;
    m_readLevel = true;
    m_secondHalf = false;
    m_fullGap = 0;
    m_running = false;
    m_motorCount = 0;
    m_wind = 0;
    m_windPos = m_playPos = 0;
    m_wobblePhase = m_wobbleRest = 0;
}

bool Datasette::mount(const std::string& path) {
    bool ok = m_tape.load(path);
    if (ok) {
        m_offset = 0;
        m_pulseRemaining = 0;
        m_secondHalf = false;
        m_playPos = 0;
        m_wind = 0;
        m_tapeLength = 0;                       // its length, as playing counts it
        for (uint32_t o = 0, p; (p = m_tape.nextPulse(o)) != 0;) m_tapeLength += p * (m_halfWave ? 2.0 : 1.0);
        m_playing = true;
        m_buttonPressed = true;
        if (m_senseLine) m_senseLine->set(false); // Sense low = button pressed
    }
    return ok;
}

void Datasette::play() {
    if (m_wind) seekTo(m_windPos);
    m_wind = 0;
    m_playing = true;
    m_buttonPressed = true;
    if (m_senseLine) m_senseLine->set(false);
}

void Datasette::stop() {
    if (m_wind) seekTo(m_windPos);
    m_wind = 0;
    m_playing = false;
}

double Datasette::tapePosition() const {
    if (m_wind) return m_windPos;
    return m_playPos - (m_pulseRemaining > 0 ? m_pulseRemaining : 0);
}

void Datasette::rewind() {
    const double pos = tapePosition();
    m_playing = false;
    m_wind = -1;
    m_windPos = pos;
    m_buttonPressed = true;                     // the sense switch is down
    if (m_senseLine) m_senseLine->set(false);
}

void Datasette::fastForward() {
    const double pos = tapePosition();
    m_playing = false;
    m_wind = 1;
    m_windPos = pos;
    m_buttonPressed = true;
    if (m_senseLine) m_senseLine->set(false);
}

void Datasette::toStart() {
    m_wind = 0;
    m_offset = 0;
    m_pulseRemaining = 0;
    m_secondHalf = false;
    m_playPos = 0;
}

void Datasette::releaseButton() {
    m_playing = false;
    m_wind = 0;
    m_buttonPressed = false;
    if (m_senseLine) m_senseLine->set(true);
}

// Move to a position (cycles of playing): to the start of the pulse it falls in
void Datasette::seekTo(double pos) {
    m_offset = 0;
    m_pulseRemaining = 0;
    m_secondHalf = false;
    m_playPos = 0;
    const double k = m_halfWave ? 2.0 : 1.0;
    for (uint32_t o = 0, p; (p = m_tape.nextPulse(o)) != 0;) {
        if (m_playPos + p * k > pos) break;
        m_playPos += p * k;
        m_offset = o;
    }
}

// Tape speed winding over playing speed (VICE datasette_read_bit): the
// driven reel turns DS_RPS_FAST times a second through the gear, its radius
// growing with the tape wound on it (reelCycles of playing)
double Datasette::windRatio(double reelCycles) const {
    const double metres = DS_V_PLAY * reelCycles / m_clockHz;
    return DS_RPS_FAST / DS_G * std::sqrt(4 * PI * DS_D * metres + 4 * PI * PI * DS_R * DS_R) / DS_V_PLAY;
}

void Datasette::wind(uint64_t cycles) {
    while (cycles && m_wind) {
        const uint64_t n = cycles < 4096 ? cycles : 4096;
        cycles -= n;
        if (m_wind > 0) {
            m_windPos += (double)n * windRatio(m_windPos);          // the take-up reel fills
            if (m_windPos >= m_tapeLength) { m_windPos = m_tapeLength; seekTo(m_tapeLength); releaseButton(); }
        } else {
            m_windPos -= (double)n * windRatio(m_tapeLength - m_windPos);   // the supply reel fills
            if (m_windPos <= 0) { m_windPos = 0; toStart(); releaseButton(); }
        }
    }
}

// The motor's start-up and run-down: returns the cycles of this tick that
// the tape moves
uint64_t Datasette::moveMotor(uint64_t cycles) {
    if (m_motorOn == m_running) { m_motorCount = 0; return m_running ? cycles : 0; }
    m_motorCount += cycles;
    if (m_motorCount < MOTOR_DELAY) return m_running ? cycles : 0;
    const uint64_t after = m_motorCount - MOTOR_DELAY;     // cycles of this tick past the change
    m_running = m_motorOn;
    m_motorCount = 0;
    return m_running ? after : cycles - after;
}

// The next pulse played, with the speed's wobble (VICE tape_do_wobble: the
// rounding's remainder carried to the next)
uint32_t Datasette::nextPlayPulse() {
    uint32_t pulse = m_halfWave ? nextHalfWave() : m_tape.nextPulse(m_offset);
    if (!pulse) return 0;
    m_playPos += pulse;
    if (m_wobbleAmp == 0 || m_wobbleHz == 0) return pulse;
    m_wobblePhase += 2 * PI * m_wobbleHz * pulse / m_clockHz;
    if (m_wobblePhase > 2 * PI) m_wobblePhase -= 2 * PI;
    const double f = m_wobbleRest + pulse * (1.0 + std::sin(m_wobblePhase) * m_wobbleAmp);
    long n = std::lround(f);
    if (n < 1) n = 1;
    m_wobbleRest = f - (double)n;
    return (uint32_t)n;
}

uint32_t Datasette::nextHalfWave() {
    if (m_tape.version() >= 2) return m_tape.nextPulse(m_offset) * 2;   // one half-wave per value
    if (!m_secondHalf) {                        // a full wave: two equal halves
        m_fullGap = m_tape.nextPulse(m_offset);
        if (m_fullGap == 0) return 0;
    }
    m_secondHalf = !m_secondHalf;
    return m_fullGap;
}

bool Datasette::startRecord() {
    if (!m_writeLine) return false;
    m_playing = false;
    m_tape.startRecording();
    m_recording = true;
    m_buttonPressed = true;
    m_lastWriteLevel = m_writeLine->get();
    m_writePulseStart = m_totalCycles;
    m_haveWriteEdge = false;
    if (m_senseLine) m_senseLine->set(false);
    return true;
}

void Datasette::stopRecord() {
    if (!m_recording) return;
    m_tape.stopRecording();
    m_recording = false;
    m_buttonPressed = false;
    if (m_senseLine) m_senseLine->set(true);
}

bool Datasette::saveRecording(const std::string& path) {
    return m_tape.saveRecording(path);
}

void Datasette::tick(uint64_t cycles) {
    m_totalCycles += cycles;

    if (m_motorLine) {
        // Motor control line is active-low (LOW = motor on).
        m_motorOn = !m_motorLine->get();
    }

    // Recording: one pulse per cycle of the write line, from one 0->1
    // transition to the next, as VICE records it (datasette.c; the write
    // signal is inverted on its way to the tape, so this is a falling edge
    // there). A TAP file stores these; playback gives one read edge each.
    if (m_recording && m_motorOn && m_writeLine) {
        bool level = m_writeLine->get();
        if (level != m_lastWriteLevel && m_halfWave) {
            // C16 TAP v2: every edge ends a half-wave (stored as cycles / 2:
            // the value is cycles / 16, a long one cycles / 2 in 24 bits)
            // A wave starts on a falling edge of the write line (VICE also
            // measures waves from one to the next); playback begins with the
            // read line going low, so the first half-wave stored is the one
            // after a falling edge
            if (m_haveWriteEdge)
                m_tape.appendPulse((uint32_t)(m_totalCycles - m_writePulseStart) / 2);
            m_writePulseStart = m_totalCycles;
            m_haveWriteEdge = m_haveWriteEdge || !level;
            m_lastWriteLevel = level;
        } else if (level != m_lastWriteLevel) {
            if (level) {
                if (m_haveWriteEdge)
                    m_tape.appendPulse((uint32_t)(m_totalCycles - m_writePulseStart));
                m_writePulseStart = m_totalCycles;
                m_haveWriteEdge = true;
            }
            m_lastWriteLevel = level;
        }
    }

    const uint64_t moving = moveMotor(cycles);
    if (!moving) return;
    if (m_wind) { wind(moving); return; }
    if (!m_playing) return;

    m_pulseRemaining -= (int32_t)moving;

    if (m_pulseRemaining <= 0) {
        uint32_t pulse = nextPlayPulse();
        if (pulse == 0) {
            releaseButton();
            return;
        }
        m_pulseRemaining += (int32_t)pulse;

        if (m_halfWave) {                       // Plus/4: the read level flips
            m_readLevel = !m_readLevel;
            if (m_readPulseLine) m_readPulseLine->set(m_readLevel);
        } else if (m_readPulseLine) {           // a negative edge on the CIA's FLAG pin
            m_readPulseLine->set(false);
            m_readPulseLine->set(true);
        }
    }
}

void Datasette::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = 0;
    out.addrMask = 0;

    out.state.push_back({"Button Pressed", m_buttonPressed ? "yes" : "no"});
    out.state.push_back({"Motor On", m_motorOn ? "yes" : "no"});
    out.state.push_back({"Tape Moving", m_running ? "yes" : "no"});
    out.state.push_back({"Playing", m_playing ? "yes" : "no"});
    if (m_wind) out.state.push_back({"Winding", m_wind > 0 ? "fast forward" : "rewind"});
    out.state.push_back({"Recording", m_recording ? "yes" : "no"});
    
    if (m_buttonPressed) {
        std::string pos = std::to_string(m_offset) + " / " + std::to_string(m_tape.data().size()) + " pulses";
        out.state.push_back({"Tape Position", pos});
    }

    out.dependencies.push_back({"Sense Line", m_senseLine ? "connected" : "none"});
    out.dependencies.push_back({"Motor Line", m_motorLine ? "connected" : "none"});
    out.dependencies.push_back({"Write Line", m_writeLine ? "connected" : "none"});
    out.dependencies.push_back({"Read Pulse Line", m_readPulseLine ? "connected" : "none"});
    
    if (m_motorLine) {
        out.state.push_back({"Motor Line Level", m_motorLine->get() ? "HI" : "LO (active)"});
    }
    if (m_senseLine) {
        out.state.push_back({"Sense Line Level", m_senseLine->get() ? "HI" : "LO (active)"});
    }
}
