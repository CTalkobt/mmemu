#include "ieee488_bus.h"
#include "libdevices/main/device_info.h"
#include <sys/stat.h>
#include <cstdio>

Ieee488Bus::Ieee488Bus()
    : m_ndacOut(this, &Lines::ndac), m_davOut(this, &Lines::dav), m_eoiOut(this, &Lines::eoi),
      m_atnLine(this), m_dataIn(this), m_dataOut(this), m_via(this), m_eoiIn(this) {
    m_units[0] = makeDrive(8);
}

std::unique_ptr<Ieee488Bus::Drive> Ieee488Bus::makeDrive(int unit) {
    auto d = std::make_unique<Drive>();
    d->host.setUnit(unit);
    d->host.setDirectoryLoadAddress(0x0401);    // a Commodore drive's directory (PET BASIC start)
    d->host.setCbmTypes(true);                  // .seq/.usr, x00 containers, REL
    d->image.setUnit(unit);
    return d;
}

bool Ieee488Bus::anyListener() const {
    for (const auto& d : m_units) if (d && d->listener) return true;
    return false;
}

void Ieee488Bus::reset() {
    m_ctl = Lines{};
    m_drv = Lines{};
    m_talker = m_lastListen = m_lastTalk = nullptr;
    m_prevAtn = true;
    m_byteTaken = m_byteOnBus = m_talkEnded = m_hasPending = m_tentative = false;
    for (auto& d : m_units) {
        if (!d) continue;
        d->listener = false;
        d->dos->reset();
    }
}

ISignalLine* Ieee488Bus::getSignalLine(const char* name) {
    std::string n(name);
    if (n == "ndacOut") return &m_ndacOut;
    if (n == "davOut")  return &m_davOut;
    if (n == "eoiOut")  return &m_eoiOut;
    if (n == "atn")     return &m_atnLine;
    return nullptr;
}

IPortDevice* Ieee488Bus::namedPort(const std::string& n) {
    if (n == "dataIn")  return &m_dataIn;
    if (n == "dataOut") return &m_dataOut;
    if (n == "via")     return &m_via;
    if (n == "eoiIn")   return &m_eoiIn;
    return nullptr;
}

// ---------------------------------------------------------------------------
// The computer's side
// ---------------------------------------------------------------------------

void Ieee488Bus::DataOutPort::update() {
    // Input bits do not drive the bus (VICE: all lines high in input mode)
    m_bus->setCtlData((uint8_t)(m_val | ~m_ddr));
}

uint8_t Ieee488Bus::ViaPort::readPort() {
    uint8_t v = 0xFF;
    if (!m_bus->ndac()) v &= (uint8_t)~0x01;
    if (!m_bus->nrfd()) v &= (uint8_t)~0x40;
    if (!m_bus->dav())  v &= (uint8_t)~0x80;
    return v;
}

void Ieee488Bus::ViaPort::update() {
    // PB1 NRFD out, PB2 ATN out (an input bit leaves the line released)
    m_bus->setCtl(&Lines::nrfd, !(m_ddr & 0x02) || (m_val & 0x02));
    m_bus->setCtl(&Lines::atn,  !(m_ddr & 0x04) || (m_val & 0x04));
}

void Ieee488Bus::setCtl(bool Lines::*line, bool level) {
    if (m_ctl.*line == level) return;
    m_ctl.*line = level;
    step();
}

void Ieee488Bus::setCtlData(uint8_t v) {
    if (m_ctl.data == v) return;
    m_ctl.data = v;
    step();
}

// ---------------------------------------------------------------------------
// The drive
// ---------------------------------------------------------------------------

void Ieee488Bus::releaseAll() {
    // A byte on the bus or only tentatively taken is sent again (m_hasPending)
    if (m_byteOnBus || m_tentative) m_talkEnded = false;
    m_tentative = false;
    m_drv = Lines{};
    m_byteTaken = m_byteOnBus = false;
}

void Ieee488Bus::step() {
    if (m_stepping) return;                     // a change made while stepping
    m_stepping = true;
    for (int i = 0; i < 16; ++i) {
        Lines before = m_drv;
        bool atnNow = atn();
        if (atnNow != m_prevAtn) {
            m_prevAtn = atnNow;
            if (!atnNow) {
                // ATN asserted: every device listens to the command bytes
                releaseAll();
                m_drv.ndac = false;
            } else {
                // ATN released: listen for data, talk, or stay off the bus
                releaseAll();
                if (anyListener()) m_drv.ndac = false;
            }
        }
        if (!atnNow || anyListener()) listenerStep();
        else if (m_talker) talkerStep();
        if (before.atn == m_drv.atn && before.dav == m_drv.dav && before.eoi == m_drv.eoi &&
            before.nrfd == m_drv.nrfd && before.ndac == m_drv.ndac && before.data == m_drv.data)
            break;
    }
    m_stepping = false;
}

void Ieee488Bus::listenerStep() {
    if (!m_byteTaken) {
        m_drv.nrfd = true;                      // ready for a byte
        m_drv.ndac = false;
        if (!dav()) {
            // The talker presents a byte (the lines are inverted)
            uint8_t b = (uint8_t)~data();
            m_drv.nrfd = false;                 // busy
            if (!atn()) command(b);
            else for (auto& d : m_units) if (d && d->listener) (void)d->dos->ciout(b);
            m_byteTaken = true;
            m_drv.ndac = true;                  // accepted
        }
    } else if (dav()) {
        // The talker took DAV away: get ready for the next byte
        m_byteTaken = false;
        m_drv.ndac = false;
        m_drv.nrfd = true;
    }
}

void Ieee488Bus::talkerStep() {
    m_drv.nrfd = m_drv.ndac = true;             // the computer listens
    if (m_byteOnBus) {
        if (!ndac()) return;
        // NDAC released: take the byte away. A busy listener (NRFD low) took
        // it. NDAC released while NRFD is high is how the PET lets go of the
        // bus before UNTALK: the byte only counts if the listener goes on to
        // the next one; if ATN comes first it is sent again at the next TALK,
        // as Commodore's drives do.
        m_drv.dav = true;
        m_drv.eoi = true;
        m_drv.data = 0xFF;
        m_byteOnBus = false;
        if (!nrfd()) m_hasPending = false;
        else         m_tentative = true;
        return;
    }
    if (m_talkEnded || !nrfd() || ndac()) return;   // the listener is not ready
    if (m_tentative) {                          // it went on: the last byte arrived
        m_tentative = false;
        m_hasPending = false;
    }
    uint8_t b = 0;
    int s;
    if (m_hasPending) { b = m_pendingByte; s = m_pendingStatus; }   // not taken last time
    else              s = m_talker->dos->acptr(&b);
    if (s == -2 || s == 0x42) {
        // Nothing to send (no file): stay silent, as Commodore's drives do;
        // the computer's read times out and it reports FILE NOT FOUND
        m_talkEnded = true;
        return;
    }
    m_drv.data = (uint8_t)~b;
    m_drv.eoi = !(s & 0x40);                    // EOI with the last byte
    m_drv.dav = false;
    m_byteOnBus = true;
    m_hasPending = true;                        // until accepted
    m_pendingByte = b;
    m_pendingStatus = s;
    if (s & 0x40) m_talkEnded = true;
}

void Ieee488Bus::command(uint8_t b) {
    Drive* d = drive(b & 0x1F);                 // the unit a LISTEN or TALK names, if on the bus
    if (b >= 0x20 && b <= 0x3E) {               // LISTEN
        m_lastListen = d;
        m_lastTalk = nullptr;
        if (d) {
            d->dos->ensureInit();               // resolve the folder at first use
            if (d->dos->listen(b) != -2) d->listener = true;
        }
    } else if (b == 0x3F) {                     // UNLISTEN
        for (auto& u : m_units)
            if (u && u->listener) { u->dos->unlsn(); u->listener = false; }
        m_lastListen = m_lastTalk = nullptr;
    } else if (b >= 0x40 && b <= 0x5E) {        // TALK (another talker untalks the last)
        if (m_talker && m_talker != d) {
            m_talker->dos->untlk();
            m_talker = nullptr;
            m_hasPending = false;
        }
        if (d) {
            d->dos->ensureInit();
            if (d->dos->talk(b) != -2) { m_talker = d; m_talkEnded = false; }
        }
        m_lastTalk = d;
        m_lastListen = nullptr;
    } else if (b == 0x5F) {                     // UNTALK
        if (m_talker) { m_talker->dos->untlk(); m_talker = nullptr; }
        m_lastListen = m_lastTalk = nullptr;
    } else if (b >= 0x60) {                     // secondary: $6x data, $Ex close, $Fx open
        if (m_lastListen) {
            m_lastListen->dos->second(b);
            m_hasPending = false;               // a new open, close or write: the old byte is gone
        } else if (m_lastTalk) {
            if ((b & 0x0F) != m_pendingChannel) m_hasPending = false;
            m_pendingChannel = b & 0x0F;
            m_lastTalk->dos->tksa(b);
        }
    }
}

// ---------------------------------------------------------------------------
// Drive management
// ---------------------------------------------------------------------------

int Ieee488Bus::defaultDiskUnit() const { return FIRST_UNIT; }

bool Ieee488Bus::mountDisk(int unit, const std::string& path) {
    if (unit < FIRST_UNIT || unit >= FIRST_UNIT + UNITS) return false;
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    auto& slot = m_units[unit - FIRST_UNIT];
    std::unique_ptr<Drive> fresh = slot ? nullptr : makeDrive(unit);
    Drive* d = slot ? slot.get() : fresh.get();
    if (S_ISDIR(st.st_mode)) {                  // a host folder
        d->host.setRoot(path);
        d->dos = &d->host;
        d->imageMounted = false;
    } else {                                    // a disk image
        if (!d->image.open(path)) return false;
        d->dos = &d->image;
        d->imageMounted = true;
    }
    if (fresh) slot = std::move(fresh);         // the unit is on the bus now
    d->listener = false;
    if (m_talker == d) m_talker = nullptr;
    m_lastListen = m_lastTalk = nullptr;
    m_hasPending = m_tentative = m_talkEnded = false;
    return true;
}

void Ieee488Bus::ejectDisk(int unit) {
    Drive* d = drive(unit);
    if (!d) return;
    if (m_talker == d) { m_talker = nullptr; m_hasPending = false; }
    if (m_lastListen == d || m_lastTalk == d) m_lastListen = m_lastTalk = nullptr;
    if (unit != FIRST_UNIT) {                   // off the bus
        m_units[unit - FIRST_UNIT].reset();
        return;
    }
    // Unit 8 with no image: back to the host folder (the directory mmemu runs in)
    d->dos = &d->host;
    d->imageMounted = false;
    d->listener = false;
    d->host.setRoot(".");
}

bool Ieee488Bus::getDiskStatus(int unit, int& track, int& sector, bool& led) {
    Drive* d = drive(unit);
    if (!d) return false;
    track = sector = 0;
    led = d->dos->active();
    return true;
}

std::string Ieee488Bus::getMountedDiskPath(int unit) {
    Drive* d = drive(unit);
    if (!d) return std::string();
    return d->imageMounted ? d->image.path() : d->host.rootPath();
}

void Ieee488Bus::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.baseAddr = 0;
    out.addrMask = 0;
    auto lvl = [](bool high) { return std::string(high ? "high" : "LOW"); };
    out.state.push_back({"ATN", lvl(atn())});
    out.state.push_back({"DAV", lvl(dav())});
    out.state.push_back({"NRFD", lvl(nrfd())});
    out.state.push_back({"NDAC", lvl(ndac())});
    out.state.push_back({"EOI", lvl(eoi())});
    char buf[8];
    std::snprintf(buf, sizeof buf, "$%02X", data());
    out.state.push_back({"Data lines", buf});
    for (int i = 0; i < UNITS; ++i) {
        const Drive* d = m_units[i].get();
        if (!d) continue;
        const char* role = m_talker == d ? ", talker" : d->listener ? ", listener" : "";
        out.state.push_back({"Unit " + std::to_string(FIRST_UNIT + i),
                             (d->imageMounted ? "disk image " + d->image.path()
                                              : "host folder " + d->host.rootPath()) + role});
    }
}
