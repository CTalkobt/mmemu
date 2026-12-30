#include "iec_drive.h"
#include "plugins/devices/drive1541/main/drive1541.h"
#include <cctype>
#include <cstdlib>
#include "libdevices/main/device_info.h"
#include "libdevices/main/disk_file.h"
#include <sys/stat.h>
#include <algorithm>
#include <vector>

// Bit phases the drive holds as talker. The Plus/4 KERNAL polls CLK every
// 10-15 us and a TED bad line can stall it ~45 us more, so each phase is
// held longer than that (a 1541 holds its bits for 60-80 us).
static constexpr double BIT_SETUP_US = 80.0;   // CLK low, the bit on DATA
static constexpr double BIT_VALID_US = 80.0;   // CLK high, the bit valid
static constexpr double TBB_US = 100.0;        // between bytes / after turnaround
static constexpr double EOI_US = 200.0;        // talker ready but silent: EOI
static constexpr double EOI_ACK_US = 60.0;     // the listener's EOI acknowledge pulse
static constexpr double FRAME_US = 1000.0;     // a byte must be acknowledged within 1 ms

IecDrive::IecDrive(int unit) {
    m_userPort.d = this;
    m_pc2.d = this;
    m_host.setUnit(unit);
    m_image.setUnit(unit);
    m_host.setDirectoryLoadAddress(0x0401);     // as Commodore's drives send it
    m_host.setPrgFallback(true);                 // LOAD"NAME" finds name.prg
    m_host.setCbmTypes(true);                    // .seq/.usr, x00 containers, REL
    m_name = "Drive" + std::to_string(unit);
}

void IecDrive::reset() {
    m_st = St::Idle;
    m_dClk = m_dData = false;
    m_cAtn = m_cClk = m_cData = false;
    m_prevAtn = m_prevClk = false;
    m_listener = m_talker = false;
    m_lastWasOurListen = m_lastWasOurTalk = false;
    m_hasPending = false;
    m_pendingChannel = -1;
    m_dos->reset();
}

void IecDrive::setComputerLines(bool atn, bool clk, bool data) {
    m_cAtn = atn;
    m_cClk = clk;
    m_cData = data;
    step();                                     // follow edges as they happen
}

IecDrive::~IecDrive() = default;

void IecDrive::tick(uint64_t cycles) {
    m_now += cycles;
    if (m_trueOn) {
        if (m_powered) m_true->tick(cycles);
        return;
    }
    step();
}

void IecDrive::setClockHz(uint32_t hz) {
    m_cyclesPerUs = hz / 1e6;
    m_hostHz = hz ? hz : 985248;
    if (m_true) m_true->setClockHz(m_hostHz);
}

// The computer's port: the true drive's when it answers (off, it pulls
// nothing); both hear what the computer drives
uint8_t IecDrive::readPort() {
    if (!m_trueOn) return dosReadPort();
    if (!m_powered) {
        uint8_t v = 0x3F;
        if (!m_cClk) v |= 0x40;
        if (!m_cData) v |= 0x80;
        return v;
    }
    return m_true->readPort();
}

uint8_t IecDrive::peekPort() {
    if (m_trueOn && m_powered) return m_true->peekPort();
    return readPort();
}

void IecDrive::writePort(uint8_t v) {
    m_pra = v;
    portLines();
    if (m_true) m_true->writePort(v);
}

void IecDrive::setDdr(uint8_t d) {
    m_ddr = d;
    portLines();
    if (m_true) m_true->setDdr(d);
}

bool IecDrive::imageMounted() const {
    return m_trueOn ? !m_true->getMountedDiskPath(m_true->unit()).empty() : m_imageMounted;
}

// The DOS-level drive starts again as if just powered, keeping the lines
// the computer drives
void IecDrive::restartDos() {
    const bool atn = m_cAtn, clk = m_cClk, data = m_cData;
    reset();
    m_cAtn = atn; m_cClk = clk; m_cData = data;
    m_prevAtn = m_cAtn;
    m_prevClk = busClk();
}

bool IecDrive::setMode(bool on, std::string& err) {
    if (on == m_trueOn) return true;
    if (on && m_dos->unit() > 11) { err = "a true drive's unit is 8-11"; return false; }
    if (on) {
        if (!m_true) {
            auto d = std::make_unique<Drive1541>(m_dos->unit(), m_type);
            if (!d->romLoaded()) { err = "the true " + Drive1541::modelName(m_type) + " needs its DOS ROM (" + Drive1541::romPath(m_type) + ")"; return false; }
            d->setName(m_name);
            d->setClockHz(m_hostHz);
            d->setDdr(m_ddr);
            d->writePort(m_pra);
            d->setFastSerialOut(m_fastToHost);
            m_true = std::move(d);
        } else if (!m_true->setModel(m_type)) {
            err = "the true " + Drive1541::modelName(m_type) + " needs its DOS ROM (" + Drive1541::romPath(m_type) + ")";
            return false;
        }
        m_true->setUnit(m_dos->unit());
        m_true->reset();
        wireCable();
        // An image the DOS-level drive had goes in the true drive if it takes it
        const std::string img = m_imageMounted ? m_image.path() : "";
        if (!img.empty()) m_true->mountDisk(m_true->unit(), img);
        m_dClk = m_dData = false;
        m_trueOn = true;
    } else {
        const std::string img = m_true->getMountedDiskPath(m_true->unit());
        m_true->ejectDisk(m_true->unit());     // writes a changed D64/D71/D81 back
        m_trueOn = false;
        restartDos();
        if (!img.empty() && !mountDisk(m_dos->unit(), img)) ejectDisk(m_dos->unit());
    }
    return true;
}

// The true drive becomes another model: the image goes with it if the new
// model takes it
bool IecDrive::setTrueModel(int model, std::string& err) {
    if (model == m_true->model()) { m_type = model; return true; }
    const std::string img = m_true->getMountedDiskPath(m_true->unit());
    if (!m_true->setModel(model)) {
        err = "the true " + Drive1541::modelName(model) + " needs its DOS ROM (" + Drive1541::romPath(model) + ")";
        return false;
    }
    m_type = model;
    if (!img.empty()) m_true->mountDisk(m_true->unit(), img);
    wireCable();
    return true;
}

uint8_t IecDrive::UserPort::readPort() { return d->cableLive() ? d->m_true->parallelRead() : 0xFF; }
uint8_t IecDrive::UserPort::peekPort() { return d->cableLive() ? d->m_true->parallelPeek() : 0xFF; }
void IecDrive::UserPort::writePort(uint8_t v) { pr = v; if (d->cableLive()) d->m_true->parallelWrite(out()); }
void IecDrive::UserPort::setDdr(uint8_t v) { ddr = v; if (d->cableLive()) d->m_true->parallelWrite(out()); }
void IecDrive::Pc2::set(bool l) { if (level && !l && d->cableLive()) d->m_true->parallelStrobe(); level = l; }

// The cable reaches a true 1541 or 1541-II: the user port's output now, and
// its handshake to the computer's FLAG
void IecDrive::wireCable() {
    if (!m_true) return;
    const bool on = m_parallel && (m_type == 1541 || m_type == Drive1541::MODEL_1541II);
    m_true->setParallelCable(on);
    ISignalLine* flag = m_hostFlag;
    m_true->setParallelFlag([flag] { if (flag) { flag->set(false); flag->set(true); } });
    if (on) m_true->parallelWrite(m_userPort.out());
}

void IecDrive::setFastSerial(std::function<void(uint8_t)> toHost) {
    m_fastToHost = std::move(toHost);
    if (m_true) m_true->setFastSerialOut(m_fastToHost);
}

// ---------------------------------------------------------------------------
// The protocol
// ---------------------------------------------------------------------------

void IecDrive::atnStart() {
    // A fast computer shifted a byte out just before ATN; a burst stops
    m_hostFast = m_fastToHost && m_fastAnnounce;
    m_fastAnnounce = false;
    m_dos->burstCancel();
    // Every device listens under ATN: release CLK, pull DATA (present)
    m_dClk = false;
    m_dData = true;
    m_underAtn = true;
    m_prevClk = busClk();
    enter(St::RxWaitReady);
}

void IecDrive::atnEnd() {
    m_underAtn = false;
    // A burst command (run at UNLISTEN): sectors and status on fast serial
    std::string name;
    if (m_fastToHost && m_dos->takeFastload(name)) fastload(name);
    if (m_fastToHost && (!m_dos->burstOut().empty() || m_dos->burstWriting())) {
        m_dClk = m_dData = false;
        enter(St::BurstArm);
        return;
    }
    if (m_talker) {
        enter(St::Turnaround);                  // still holding DATA (the last ack)
    } else if (m_listener) {
        m_dData = true;
        enter(St::RxWaitReady);
    } else {
        m_dClk = m_dData = false;
        enter(St::Idle);
    }
}

void IecDrive::step() {
    if (!m_powered) {                           // off: nothing pulled, nothing heard
        m_dClk = m_dData = false;
        m_prevAtn = m_cAtn;
        m_prevClk = busClk();
        return;
    }
    if (m_cAtn != m_prevAtn) {
        m_prevAtn = m_cAtn;
        if (m_cAtn) atnStart(); else atnEnd();
    }
    bool clk = busClk();
    bool clkRose = m_prevClk && !clk;           // released: a bit is valid
    m_prevClk = clk;

    switch (m_st) {
    case St::Idle:
    case St::Silent:
        m_dClk = m_dData = false;
        break;

    // --- Listener -----------------------------------------------------------
    case St::RxWaitReady:
        // Hold DATA until the talker, having pulled CLK, lets it go (an
        // edge: right after ATN the computer may not have pulled CLK yet)
        m_dData = true;
        if (clkRose) {
            m_dData = false;                    // ready for data
            m_eoi = false;
            enter(St::RxWaitStart);
            if (fast()) m_fastToHost(0x00);     // 1571: tell the C128 we are fast
        }
        break;
    case St::RxWaitStart:
        if (clk) {
            m_bits = 0;
            m_byte = 0;
            enter(St::RxBits);
        } else if (!m_eoi && us() > EOI_US) {
            m_eoi = true;                       // the talker signals the last byte
            m_dData = true;
            enter(St::RxEoiAck);
        }
        break;
    case St::RxEoiAck:
        if (us() >= EOI_ACK_US) {
            m_dData = false;
            enter(St::RxWaitStart);
        }
        break;
    case St::RxBits:
        if (clkRose) {                          // LSB first; DATA high = 1
            m_byte = (uint8_t)((m_byte >> 1) | (busData() ? 0x00 : 0x80));
            if (++m_bits == 8) enter(St::RxFrameEnd);
        }
        break;
    case St::RxFrameEnd:
        if (clk) {
            m_dData = true;                     // acknowledge the byte
            uint8_t b = m_byte;
            enter(St::RxWaitReady);
            if (m_underAtn) command(b); else received(b);
        }
        break;

    // --- Burst (1571) --------------------------------------------------------
    case St::BurstArm:
        m_dClk = m_dData = false;
        if (!m_cClk) {                          // the computer has let CLK go
            m_burstClk = false;
            if (m_dos->burstWriting()) startBurstSector();
            else enter(St::BurstOut);
        }
        break;
    case St::BurstOut:
        if (m_cClk != m_burstClk) {             // a toggle: the next byte
            m_burstClk = m_cClk;
            auto& q = m_dos->burstOut();
            if (!q.empty()) { m_fastToHost(q.front()); q.pop_front(); }
        }
        break;
    case St::BurstIn:
        break;                                  // bytes arrive in fastByteFromHost
    case St::BurstStatus:
        if (m_cClk) {                           // the computer wants the status
            m_dos->burstFinishSector();
            auto& q = m_dos->burstOut();
            if (!q.empty()) { m_fastToHost(q.front()); q.pop_front(); }
            enter(St::BurstDone);
        }
        break;
    case St::BurstDone:
        m_dClk = false;
        if (!m_cClk) {
            if (m_dos->burstWriting()) startBurstSector();   // the next sector
            else enter(St::Silent);
        }
        break;

    // --- Talker -------------------------------------------------------------
    case St::Turnaround:
        // The computer pulls DATA and lets CLK go; the drive takes CLK
        if (!m_cClk) {
            m_dClk = true;
            m_dData = false;
            enter(St::TxStart);
        }
        break;
    case St::TxStart:
        m_dClk = true;
        m_dData = false;
        if (busData() && us() >= TBB_US) {      // the listener is there
            uint8_t b = 0;
            int s;
            if (m_hasPending) { b = m_pendingByte; s = m_pendingStatus; }
            else              s = m_dos->acptr(&b);
            if (s == -2 || s == 0x42) {
                // Nothing to send (no file): ready, then never a byte; the
                // computer's read times out (FILE NOT FOUND)
                m_hasPending = false;
                enter(St::Silent);
                break;
            }
            m_hasPending = true;                // until acknowledged
            m_pendingByte = b;
            m_pendingStatus = s;
            m_txByte = b;
            m_txLast = (s & 0x40) != 0;
            m_dClk = false;                     // ready to send
            enter(St::TxWaitListener);
        }
        break;
    case St::TxWaitListener:
        if (!busData()) {                       // the listener is ready
            m_bits = 0;
            if (m_txLast) enter(St::TxEoiWait);
            else if (fast()) { m_dClk = true; m_fastToHost(m_txByte); enter(St::TxFrame); }
            else enter(St::TxBitSetup);
        }
        break;
    case St::TxEoiWait:
        if (busData()) enter(St::TxEoiRelease); // EOI acknowledged
        break;
    case St::TxEoiRelease:
        if (!busData()) {
            m_bits = 0;
            if (fast()) { m_dClk = true; m_dData = false; m_fastToHost(m_txByte); enter(St::TxFrame); }
            else enter(St::TxBitSetup);
        }
        break;
    case St::TxBitSetup:
        m_dClk = true;
        m_dData = !((m_txByte >> m_bits) & 1);  // pull DATA for a 0
        if (us() >= BIT_SETUP_US) {
            m_dClk = false;
            enter(St::TxBitValid);
        }
        break;
    case St::TxBitValid:
        if (us() >= BIT_VALID_US) {
            if (++m_bits == 8) {
                m_dClk = true;
                m_dData = false;
                enter(St::TxFrame);
            } else {
                enter(St::TxBitSetup);
                m_dClk = true;
                m_dData = !((m_txByte >> m_bits) & 1);
            }
        }
        break;
    case St::TxFrame:
        if (busData()) {                        // acknowledged
            m_hasPending = false;
            if (m_txLast) {
                m_dClk = m_dData = false;
                enter(St::Silent);
            } else {
                enter(St::TxStart);
            }
        } else if (us() > FRAME_US) {
            m_dClk = m_dData = false;           // not taken: keep it for next time
            enter(St::Silent);
        }
        break;
    }
}

// ---------------------------------------------------------------------------
// Fast serial (1571)
// ---------------------------------------------------------------------------

void IecDrive::fastByteFromHost(uint8_t b) {
    if (!m_fastToHost) return;
    if (m_trueOn) { if (m_powered) m_true->fastByteFromHost(b); return; }
    if (m_st == St::BurstIn) {                  // burst write data
        if (m_dos->burstWriteByte(b)) enter(St::BurstStatus);
        else m_dClk = !m_dClk;                  // ask for the next byte
        return;
    }
    if (m_hostFast && !m_cAtn && m_listener && (m_st == St::RxWaitStart || m_st == St::RxBits)) {
        m_dData = true;                         // a data byte: acknowledge it
        enter(St::RxWaitReady);
        received(b);
        return;
    }
    m_fastAnnounce = true;                      // the C128 says it is fast (before ATN)
}

// Burst fastload (the C128 KERNAL's LOAD from a 1571, $F3A1): the file read
// through the DOS, then for each 254-byte block status 0 and the bytes; the
// last block status $1F, a count and the bytes (in a one-block file the
// count leaves out the load address, which comes first); no file: status 2
void IecDrive::fastload(const std::string& name) {
    const int u = m_dos->unit();
    std::vector<uint8_t> data;
    m_dos->listen((uint8_t)(0x20 | u));
    m_dos->second(0xF0);                        // OPEN on channel 0
    for (char c : name) m_dos->ciout((uint8_t)c);
    m_dos->unlsn();
    m_dos->talk((uint8_t)(0x40 | u));
    m_dos->tksa(0x60);
    for (size_t guard = 0; guard < (1u << 24); ++guard) {
        uint8_t b = 0;
        int st = m_dos->acptr(&b);
        if (st < 0 || (st & 0x02)) break;       // nothing there
        data.push_back(b);
        if (st & 0x40) break;                   // EOI: the last byte
    }
    m_dos->untlk();
    m_dos->listen((uint8_t)(0x20 | u));
    m_dos->second(0xE0);                        // CLOSE
    m_dos->unlsn();
    auto& q = m_dos->burstOut();
    q.clear();
    if (data.size() < 2) { q.push_back(0x02); return; }   // file not found
    for (size_t at = 0; at < data.size(); at += 254) {
        size_t n = std::min<size_t>(254, data.size() - at);
        if (at + n >= data.size()) {            // the last block
            q.push_back(0x1F);
            q.push_back((uint8_t)(at == 0 ? n - 2 : n));
        } else {
            q.push_back(0x00);
        }
        q.insert(q.end(), data.begin() + (long)at, data.begin() + (long)(at + n));
    }
}

void IecDrive::startBurstSector() {
    m_dClk = true;                              // ask for the first byte
    enter(St::BurstIn);
}

void IecDrive::command(uint8_t b) {
    int unit = m_dos->unit();
    if (((b >= 0x20 && b <= 0x3E) || (b >= 0x40 && b <= 0x5E)) && (b & 0x1F) == unit)
        m_dos->ensureInit();                    // resolve the folder at first use
    if (b >= 0x20 && b <= 0x3E) {               // LISTEN
        m_lastWasOurListen = (b & 0x1F) == unit;
        m_lastWasOurTalk = false;
        if (m_lastWasOurListen && m_dos->listen(b) != -2) m_listener = true;
        if (m_talker && m_lastWasOurListen) { m_dos->untlk(); m_talker = false; }
    } else if (b == 0x3F) {                     // UNLISTEN
        if (m_listener) { m_dos->unlsn(); m_listener = false; }
        m_lastWasOurListen = m_lastWasOurTalk = false;
    } else if (b >= 0x40 && b <= 0x5E) {        // TALK (another talker untalks us)
        bool ours = (b & 0x1F) == unit;
        if (ours) {
            if (m_dos->talk(b) != -2) m_talker = true;
        } else if (m_talker) {
            m_dos->untlk();
            m_talker = false;
        }
        m_lastWasOurTalk = ours;
        m_lastWasOurListen = false;
    } else if (b == 0x5F) {                     // UNTALK
        if (m_talker) { m_dos->untlk(); m_talker = false; }
        m_lastWasOurListen = m_lastWasOurTalk = false;
    } else if (b >= 0x60) {                     // secondary: $6x data, $Ex close, $Fx open
        if (m_lastWasOurListen) {
            m_dos->second(b);
            m_hasPending = false;               // a new open, close or write: the old byte is gone
        } else if (m_lastWasOurTalk) {
            if ((b & 0x0F) != m_pendingChannel) m_hasPending = false;
            m_pendingChannel = b & 0x0F;
            m_dos->tksa(b);
        }
    }
}

void IecDrive::received(uint8_t b) {
    if (m_listener) m_dos->ciout(b);
}

// ---------------------------------------------------------------------------
// Drive management
// ---------------------------------------------------------------------------

int IecDrive::defaultDiskUnit() const { return m_powered ? m_dos->unit() : -1; }

bool IecDrive::mountDisk(int unit, const std::string& path) {
    if (unit != m_dos->unit()) return false;
    if (m_trueOn) {
        // The image picks the model, as the Ultimate's drives do: a D81 makes
        // a 1581, a D71 or G71 a 1571, a D64, G64 or P64 a 1541 unless the
        // drive is a 1571
        const std::string ext = diskfile::imageExt(path);
        int model = m_true->model();
        if (ext == "d81") model = 1581;
        else if (ext == "d71" || ext == "g71" || ext == "img" || ext == "imd" || (ext == "dmk" && model != 1581)) model = 1571;   // MFM: the 1571's WD1770
        else if ((ext == "d64" || ext == "g64" || ext == "p64") && model == 1581) model = 1541;
        if (!Drive1541::takesImage(model, ext)) return false;
        std::string err;
        if (model != m_true->model() && !setTrueModel(model, err)) return false;
        return m_true->mountDisk(unit, path);
    }
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    if (S_ISDIR(st.st_mode)) {                  // a host folder
        m_host.setRoot(path);
        m_dos = &m_host;
        m_imageMounted = false;
    } else {                                    // a disk image
        if (!m_image.open(path)) return false;
        m_dos = &m_image;
        m_imageMounted = true;
        // The C64 Ultimate's drives take the image's type (c1541.cc
        // MENU_1541_MOUNT_D64); a D64 suits a 1571 too
        std::string ext = path.size() > 4 ? path.substr(path.size() - 4) : "";
        for (auto& ch : ext) ch = (char)tolower((unsigned char)ch);
        if (ext == ".d71") m_type = 1571;
        else if (ext == ".d81") m_type = 1581;
        else if (ext == ".d64" && m_type == 1581) m_type = 1541;
    }
    m_listener = m_talker = false;
    m_hasPending = false;
    return true;
}

void IecDrive::ejectDisk(int unit) {
    if (unit != m_dos->unit()) return;
    if (m_trueOn) { m_true->ejectDisk(unit); return; }
    m_dos = &m_host;                            // back to the folder mmemu runs in
    m_imageMounted = false;
    m_host.setRoot(".");
}

bool IecDrive::getDiskStatus(int unit, int& track, int& sector, bool& led) {
    if (unit != m_dos->unit()) return false;
    if (m_trueOn) return m_true->getDiskStatus(unit, track, sector, led);
    track = sector = 0;
    led = m_dos->active();
    return true;
}

std::string IecDrive::getMountedDiskPath(int unit) {
    if (unit != m_dos->unit()) return std::string();
    if (m_trueOn) return m_true->getMountedDiskPath(unit);
    return m_imageMounted ? m_image.path() : m_host.rootPath();
}

bool IecDrive::setOption(const std::string& key, const std::string& value, std::string& err) {
    if (key == "unit" || key == "id") {
        const int u = atoi(value.c_str());
        // 8-11 on a real drive's jumpers; the DOS serves up to 30 (the
        // C64 Ultimate's Software IEC drive: "Soft Drive Bus ID" 8-30)
        if (u < 8 || u > 30 || (u > 11 && m_trueOn)) { err = m_trueOn ? "a true drive's unit is 8-11" : "a drive's unit is 8-30"; return false; }
        m_host.setUnit(u);
        m_image.setUnit(u);
        if (m_true && u <= 11) { m_true->setUnit(u); if (m_trueOn) m_true->reset(); }   // jumpers: read at reset
        return true;
    }
    if (key == "power") {
        bool on;
        if (value == "on" || value == "1") on = true;
        else if (value == "off" || value == "0") on = false;
        else { err = "a drive's power is on or off"; return false; }
        if (on && !m_powered) {
            m_powered = true;
            restartDos();
            if (m_true) m_true->reset();
        }
        m_powered = on;
        if (!on) m_dClk = m_dData = false;
        return true;
    }
    if (key == "type") {
        const int t = Drive1541::parseModel(value);
        if (!t) { err = "a drive's type is 1541, 1541-II, 1571 or 1581"; return false; }
        if (m_trueOn) return setTrueModel(t, err);
        m_type = t;
        return true;
    }
    if (key == "parallel") {
        if (value == "on" || value == "standard") m_parallel = true;
        else if (value == "off" || value == "none") m_parallel = false;
        else { err = "a drive's parallel cable is on (standard) or off"; return false; }
        if (m_parallel && !m_hostFlag) { m_parallel = false; err = "this machine has no user port for a parallel cable"; return false; }
        wireCable();
        return true;
    }
    if (key == "mode") {
        if (value == "true") return setMode(true, err);
        if (value == "dos") return setMode(false, err);
        err = "a drive's mode is dos (mmsim's own) or true (a true 1541, 1541-II, 1571 or 1581)";
        return false;
    }
    err = "a drive's options are unit (8-11), power (on, off), type (1541, 1541-II, 1571, 1581), mode (dos, true) and parallel (on, off)";
    return false;
}

std::string IecDrive::statusLine() const {
    std::string what;
    if (m_trueOn) {
        const std::string img = m_true->getMountedDiskPath(m_true->unit());
        what = "true drive, " + (img.empty() ? std::string("no disk") : "disk " + img);
    } else {
        what = m_imageMounted ? "disk " + m_image.path() : "host folder " + m_host.rootPath();
    }
    return m_name + ": " + (m_powered ? "on" : "off") + ", unit " + std::to_string(m_dos->unit()) + ", " +
           Drive1541::modelName(m_type) + (m_parallel ? ", parallel cable" : "") + ", " + what + "\n";
}

bool IecDrive::deviceCommand(const std::string& verb, const std::vector<std::string>& args, std::string& out) {
    if (verb != "drives") return false;
    if (args.empty()) { out += statusLine(); return true; }
    // "drives <name> <option> <value>": the name in full or without "Drive"
    auto lower = [](std::string s) { for (auto& ch : s) ch = (char)tolower((unsigned char)ch); return s; };
    const std::string n = lower(m_name), a = lower(args[0]);
    if (a != n && !(n.rfind("drive", 0) == 0 && a == n.substr(5))) return false;
    if (args.size() != 3) { out += "Usage: drives <drive> unit 8-11 | power on|off | type 1541|1541-II|1571|1581 | mode dos|true | parallel on|off\n"; return true; }
    std::string key = lower(args[1]) == "id" ? "unit" : lower(args[1]), err;
    if (setOption(key, args[2], err)) out += statusLine();
    else out += "Error: " + err + "\n";
    return true;
}

void IecDrive::getDeviceInfo(DeviceInfo& out) const {
    if (m_trueOn) {
        m_true->getDeviceInfo(out);
        out.name = m_name;
        out.state.push_back({"Power", m_powered ? "on" : "off"});
        return;
    }
    out.name = m_name;
    out.baseAddr = 0;
    out.addrMask = 0;
    auto lvl = [](bool high) { return std::string(high ? "high" : "LOW"); };
    out.state.push_back({"ATN", lvl(atnLine())});
    out.state.push_back({"CLK", lvl(clkLine())});
    out.state.push_back({"DATA", lvl(dataLine())});
    out.state.push_back({"Drive", "unit " + std::to_string(m_dos->unit()) +
                                  (m_imageMounted ? ": disk image " + m_image.path()
                                                  : ": host folder " + m_host.rootPath())});
    out.state.push_back({"Power", m_powered ? "on" : "off"});
    out.state.push_back({"Type", Drive1541::modelName(m_type)});
    out.state.push_back({"Drive role", m_talker ? "talker" : m_listener ? "listener" : "idle"});
}
