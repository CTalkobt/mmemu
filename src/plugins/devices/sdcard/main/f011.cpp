#include "f011.h"
#include "sdcard.h"
#include <algorithm>
#include <cstring>

// Status A bits
static constexpr uint8_t SA_BUSY = 0x80, SA_DRQ = 0x40, SA_EQ = 0x20, SA_RNF = 0x10,
                         SA_CRC = 0x08, SA_LOST = 0x04, SA_PROT = 0x02, SA_TK0 = 0x01;
// Status B bits
static constexpr uint8_t SB_RDREQ = 0x80, SB_WTREQ = 0x40, SB_RUN = 0x20,
                         SB_DSKIN = 0x08, SB_IRQ = 0x02, SB_DSKCHG = 0x01;

F011Fdc::F011Fdc(SdCardDevice* sd) : m_sd(sd) {
    reset();
}

uint8_t* F011Fdc::buffer() const { return m_sd->fdcBuffer(); }

void F011Fdc::reset() {
    m_control = m_cmd = m_track = m_sector = m_side = 0;
    m_clock = m_step = 0xFF;
    m_motorOn = false;
    m_headSide = 0;
    m_lines = 0xFF;
    m_written.clear();
    m_fmt = Format{};
    m_busyHold = false;
    m_latchedClock = 0xFF;
    m_curCmd = -1;
    m_ptrCpu = m_ptrFdc = 0;
    m_swapMask = 0;
    m_drive = 0;
    for (auto& d : m_drv) {
        d.statA = d.statB = 0;
        d.headTrack = 0;
        d.haveDisk = d.canWrite = false;
    }
    refreshMedia();
    for (auto& d : m_drv) d.statB &= ~SB_DSKCHG;   // no disk-changed signal at power-on
}

// Media present / writable from a host file or the SD card's mount registers;
// a change sets the disk-changed signal, as inserting a disk does.
void F011Fdc::refreshMedia() {
    for (int d = 0; d < 2; d++) {
        bool have = false, canWrite = false;
        uint64_t source = 0;
        if (m_drv[d].attached) {
            have = true;
            canWrite = !m_drv[d].fileReadOnly;
            source = m_drv[d].fileSerial;
        } else if (m_sd && m_sd->isMounted()) {
            uint8_t m = m_sd->mountFlags();
            uint8_t imgP = d ? 0x18 : 0x03;      // DxIMG + DxP
            // Bit 2 / 5 reads "not write protected" (sdcardio.vhdl $D68B;
            // HYPPO's dos_d81write_en sets it to allow writes)
            uint8_t we   = d ? 0x20 : 0x04;
            have = (m & imgP) == imgP;
            canWrite = have && (m & we) && m_sd->isWritable();
            if (have) source = 1 + (uint64_t)m_sd->mountStartSector(d);
        }
        // A different disk (not only a change of present / writable) is a disk change
        if (have != m_drv[d].haveDisk || canWrite != m_drv[d].canWrite || source != m_drv[d].source) {
            m_drv[d].source = source;
            setDisk(d, have, canWrite);
        }
    }
}

void F011Fdc::setDisk(int d, bool haveDisk, bool canWrite) {
    Drive& v = m_drv[d];
    v.haveDisk = haveDisk;
    v.canWrite = canWrite;
    v.statB |= SB_DSKCHG;
    if (haveDisk) { v.statA |= SA_TK0;  v.statB |= SB_DSKIN; }
    else          { v.statA &= ~SA_TK0; v.statB &= ~SB_DSKIN; }
    if (canWrite) v.statA &= ~SA_PROT;
    else          v.statA |= SA_PROT;
}

bool F011Fdc::diskOffset(uint32_t& off) const {
    if (m_sector == 0) return false;
    off = (uint32_t)m_track * 10240u + (uint32_t)(m_side & 1) * 5120u + (uint32_t)(m_sector - 1) * 512u;
    return off + 512 <= D81_SIZE;
}

bool F011Fdc::readDisk(int d, uint32_t off, uint8_t* buf) {
    Drive& v = m_drv[d];
    if (v.attached) {
        if (off + 512 > v.image.size()) return false;
        std::copy(v.image.begin() + off, v.image.begin() + off + 512, buf);
        return true;
    }
    uint64_t start = (uint64_t)m_sd->mountStartSector(d) * 512;
    return m_sd->readImage(start + off, buf, 512);
}

bool F011Fdc::writeDisk(int d, uint32_t off, const uint8_t* buf) {
    Drive& v = m_drv[d];
    ++m_writes;                         // the flux track is made again
    if (v.attached) {
        if (off + 512 > v.image.size()) return false;
        std::copy(buf, buf + 512, v.image.begin() + off);
        if (diskfile::isArchive(v.path)) { v.writeBack.touched(); return true; }
        return diskfile::patch(v.path, v.image, off, 512);
    }
    uint64_t start = (uint64_t)m_sd->mountStartSector(d) * 512;
    return m_sd->writeImage(start + off, buf, 512);
}

void F011Fdc::readSector() {
    Drive& v = m_drv[m_drive & 1];
    uint8_t tmp[512];
    uint32_t off = 0;
    bool ok = m_drive < 2 && v.haveDisk && diskOffset(off) && readDisk(m_drive, off, tmp);
    if (ok) {
        uint8_t* buf = buffer();
        for (int n = 0; n < 512; n++) {
            buf[m_ptrFdc] = tmp[n];
            m_ptrFdc = (m_ptrFdc + 1) & 511;
        }
        v.statA |= SA_DRQ;
        v.statB |= SB_RDREQ | SB_RUN;
        v.statA &= ~SA_EQ;
    } else {
        v.statA |= SA_RNF;
        v.statB &= 0x0F;           // RDREQ/WTREQ/RUN/GATE off
    }
}

void F011Fdc::writeSector() {
    Drive& v = m_drv[m_drive & 1];
    uint8_t tmp[512];
    uint8_t* buf = buffer();
    for (int n = 0; n < 512; n++) {
        tmp[n] = buf[m_ptrFdc];
        m_ptrFdc = (m_ptrFdc + 1) & 511;
    }
    uint32_t off = 0;
    bool ok = m_drive < 2 && v.haveDisk && v.canWrite && diskOffset(off) && writeDisk(m_drive, off, tmp);
    if (ok) {
        v.statA |= SA_DRQ;
        v.statB |= SB_WTREQ | SB_RUN;
        v.statA &= ~SA_EQ;
    } else {
        v.statA |= SA_RNF;
        v.statB &= 0x0F;
    }
}

void F011Fdc::executeCommand() {
    Drive& v = m_drv[m_drive & 1];
    v.statA &= ~SA_BUSY;
    v.statB |= SB_IRQ;
    if (m_curCmd < 0 || m_curCmd > 0xFF) { m_curCmd = -1; return; }   // control write only
    switch (m_cmd & 0xF8) {
        case 0x40:                       // read sector
            v.statB |= SB_RDREQ;
            v.statA |= SA_DRQ;
            v.statA &= ~SA_EQ;
            readSector();
            break;
        case 0x80:                       // write sector
            if (!(v.statA & SA_PROT)) {
                v.statA |= SA_DRQ;
                v.statA &= ~SA_EQ;
                writeSector();
            }
            break;
        case 0x10:                       // step out (or, with bit 2, wait without stepping)
            if (!(m_cmd & 4)) {
                if (v.headTrack) v.headTrack--;
                if (!v.headTrack) v.statA |= SA_TK0;
            }
            break;
        case 0x18:                       // step in
            if (v.headTrack < 128) v.headTrack++;
            v.statA &= ~SA_TK0;
            break;
        case 0x20:                       // spin up
            m_control |= 0x20;
            v.statA |= SA_RNF;
            break;
        case 0x00:                       // cancel; bit 0: reset the buffer pointers
            if (m_cmd & 1) {
                m_ptrCpu = m_ptrFdc = 0;
                v.statA &= ~SA_DRQ;
                v.statB &= ~SB_RDREQ;
            }
            break;
        default:
            break;
    }
    m_curCmd = -1;
}

bool F011Fdc::ioRead(IBus*, uint32_t addr, uint8_t* val) {
    if (addr < 0xD080 || addr > 0xD09F) return false;
    refreshMedia();
    if (m_fmt.phase) advanceFormat(now());
    Drive& v = m_drv[m_drive & 1];
    if ((v.statA & SA_BUSY) && !holding()) executeCommand();
    switch (addr & 0x1F) {
        case 0x00: *val = m_control; break;
        case 0x01: *val = m_cmd; break;
        case 0x02: *val = v.statA; break;
        case 0x03: *val = v.statB; v.statB &= ~SB_WTREQ; break;
        case 0x04: *val = m_track; break;
        case 0x05: *val = m_sector; break;
        case 0x06: *val = m_side; break;
        case 0x07: {
            v.statA &= ~SA_DRQ;
            v.statB &= ~SB_RDREQ;
            if (v.statA & SA_EQ) v.statA |= SA_LOST;
            *val = buffer()[m_ptrCpu ^ m_swapMask];
            m_ptrCpu = (m_ptrCpu + 1) & 511;
            if (m_ptrCpu == m_ptrFdc) v.statA |= SA_EQ; else v.statA &= ~SA_EQ;
            break;
        }
        case 0x08: *val = m_clock; break;
        case 0x09: *val = m_step; break;
        case 0x0A: *val = 0; break;      // P CODE: no protection code
        default:   *val = 0xFF; break;
    }
    return true;
}

bool F011Fdc::ioPeek(IBus*, uint32_t addr, uint8_t* val) {
    if (addr < 0xD080 || addr > 0xD09F) return false;
    const Drive& v = m_drv[m_drive & 1];
    switch (addr & 0x1F) {
        case 0x00: *val = m_control; break;
        case 0x01: *val = m_cmd; break;
        case 0x02: *val = v.statA; break;
        case 0x03: *val = v.statB; break;
        case 0x04: *val = m_track; break;
        case 0x05: *val = m_sector; break;
        case 0x06: *val = m_side; break;
        case 0x07: *val = buffer()[m_ptrCpu ^ m_swapMask]; break;
        case 0x08: *val = m_clock; break;
        case 0x09: *val = m_step; break;
        case 0x0A: *val = 0; break;
        default:   *val = 0xFF; break;
    }
    return true;
}

bool F011Fdc::ioWrite(IBus*, uint32_t addr, uint8_t val) {
    if (addr < 0xD080 || addr > 0xD09F) return false;
    refreshMedia();
    if (m_fmt.phase) advanceFormat(now());
    switch (addr & 0x1F) {
        case 0x00: {
            m_control = val;
            // the drive's motor and side lines (f_motora, f_side1)
            if (m_motorOn != ((val & 0x20) != 0) || m_headSide != ((val >> 3) & 1)) commitWrite();
            m_motorOn = val & 0x20;
            m_headSide = (val >> 3) & 1;
            if (m_curCmd == -1) m_curCmd = 0x100;
            int drive = val & 7;
            if (drive != m_drive) {
                m_drive = drive;
                m_drv[m_drive & 1].statB &= ~SB_DSKCHG;   // selecting a drive clears its disk-changed signal
            }
            // Motor off clears the disk change event (sdcardio.vhdl: "De-selecting
            // drive cancelled disk change event", one latch for both drives)
            if (!(val & 0x20)) for (auto& d : m_drv) d.statB &= ~SB_DSKCHG;
            m_drv[m_drive & 1].statA |= SA_BUSY;
            m_swapMask = (val & 0x10) ? 0x100 : 0;
            break;
        }
        case 0x01: {
            Drive& v = m_drv[m_drive & 1];
            if ((v.statA & SA_BUSY) && (val & 0xF8) && !holding()) return true;   // busy: only cancel is taken
            if (holding()) {                    // a new command ends a format (what it wrote stays)
                endFormat(now());
                m_busyHold = false;
            }
            m_cmd = val;
            m_curCmd = val;
            v.statA |= SA_BUSY;
            v.statB &= ~SB_IRQ;
            v.statA &= ~(SA_CRC | SA_LOST | SA_RNF);
            v.statB &= ~(SB_RDREQ | SB_WTREQ);
            if ((val & 0xF0) == 0xA0) startFormat(val);
            break;
        }
        case 0x04: m_track = val; break;
        case 0x05: m_sector = val; break;
        case 0x06: m_side = val; break;
        case 0x07: {
            Drive& v = m_drv[m_drive & 1];
            v.statA &= ~SA_DRQ;
            if (m_fmt.phase == 2 && !m_fmt.automatic) {
                // the byte goes to the MFM encoder (as every $D087 write does)
                fmtIngest(now(), val);
                fmtFeed(now());
            } else {
                if (v.statA & SA_EQ) v.statA |= SA_LOST;
                m_latchedClock = m_clock;
            }
            buffer()[m_ptrCpu ^ m_swapMask] = val;
            m_ptrCpu = (m_ptrCpu + 1) & 511;
            if (m_ptrCpu == m_ptrFdc) v.statA |= SA_EQ; else v.statA &= ~SA_EQ;
            break;
        }
        case 0x08: setClockReg(now(), val); break;
        case 0x09: m_step = val; break;
        default: break;
    }
    if ((m_drv[m_drive & 1].statA & SA_BUSY) && !holding()) executeCommand();
    return true;
}

bool F011Fdc::mountDisk(int unit, const std::string& path) {
    if (unit != 8 && unit != 9) return false;
    Drive& v = m_drv[unit - 8];
    std::vector<uint8_t> image;
    if (!diskfile::read(path, image)) return false;           // plain, .gz or .zip
    if (image.size() < D81_SIZE) return false;                // only 800 KB D81 images
    saveImage(v);                                             // the disk it replaces
    v.image = std::move(image);
    v.attached = true;
    v.fileSerial = m_nextSerial++;
    v.path = path;
    v.fileReadOnly = !diskfile::writable(path);
    refreshMedia();
    return true;
}

void F011Fdc::ejectDisk(int unit) {
    if (unit != 8 && unit != 9) return;
    Drive& v = m_drv[unit - 8];
    saveImage(v);
    v.attached = false;
    v.image.clear();
    v.path.clear();
    refreshMedia();
}

// An archive's pending writes go back to the file
void F011Fdc::saveImage(Drive& v) {
    if (v.attached && v.writeBack.dirty()) diskfile::save(v.path, v.image);
    v.writeBack.clear();
}

F011Fdc::~F011Fdc() {
    for (Drive& v : m_drv) saveImage(v);
}

void F011Fdc::tick(uint64_t) {
    if (m_fmt.phase) advanceFormat(now());
    for (Drive& v : m_drv)
        if (v.writeBack.due()) saveImage(v);
}

bool F011Fdc::getDiskStatus(int unit, int& track, int& sector, bool& led) {
    if (unit != 8 && unit != 9) return false;
    track  = m_drv[unit - 8].headTrack;
    sector = m_sector;
    led    = (m_drive == unit - 8) && (m_control & 0x60);   // motor or LED on
    return true;
}

std::string F011Fdc::getMountedDiskPath(int unit) {
    if (unit != 8 && unit != 9) return "";
    const Drive& v = m_drv[unit - 8];
    if (v.attached) return v.path;
    if (v.haveDisk) return "<D81 on SD card @ sector " + std::to_string(m_sd->mountStartSector(unit - 8)) + ">";
    return "";
}

void F011Fdc::getDeviceInfo(DeviceInfo& out) const {
    const Drive& v = m_drv[m_drive & 1];
    out.name = m_name;
    out.baseAddr = 0xD080;
    out.addrMask = 0x1F;
    out.registers.push_back({"CONTROL", 0x00, m_control, "Drive select, side, motor, LED"});
    out.registers.push_back({"COMMAND", 0x01, m_cmd, "Last command"});
    out.registers.push_back({"STATA", 0x02, v.statA, "BUSY DRQ EQ RNF CRC LOST PROT TK0"});
    out.registers.push_back({"STATB", 0x03, v.statB, "RDREQ WTREQ RUN NGATE DSKIN INDEX IRQ DSKCHG"});
    out.registers.push_back({"TRACK", 0x04, m_track, "Track"});
    out.registers.push_back({"SECTOR", 0x05, m_sector, "Sector"});
    out.registers.push_back({"SIDE", 0x06, m_side, "Side"});
    for (int d = 0; d < 2; d++) {
        const Drive& x = m_drv[d];
        std::string src = x.attached ? x.path
                        : x.haveDisk ? "SD card D81" : "no disk";
        out.state.push_back({"Drive " + std::to_string(d), src + (x.haveDisk && !x.canWrite ? " (read-only)" : "")});
    }
    out.state.push_back({"Buffer pointers", "CPU " + std::to_string(m_ptrCpu) + ", FDC " + std::to_string(m_ptrFdc)});
}

// ---------------------------------------------------------------------------
// Flux for the DMA's floppy modes
// ---------------------------------------------------------------------------

namespace {
uint16_t crc16(uint16_t crc, uint8_t b) {
    crc ^= (uint16_t)(b << 8);
    for (int i = 0; i < 8; i++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    return crc;
}
}

void F011Fdc::buildFlux(int d, int track, int head) {
    m_flux.clear();
    uint32_t cell = 0;
    bool prevData = false;
    auto put = [&](bool flux) { if (flux) m_flux.push_back(cell); ++cell; };
    auto putByte = [&](uint8_t b) {
        for (int i = 7; i >= 0; i--) {
            const bool data = (b >> i) & 1;
            put(!prevData && !data);       // the clock cell
            put(data);
            prevData = data;
        }
    };
    auto putSync = [&]() {                 // $A1 with a missing clock: $4489
        for (int i = 15; i >= 0; i--) put((0x4489 >> i) & 1);
        prevData = true;
    };
    auto fill = [&](uint8_t b, int n) { for (int i = 0; i < n; i++) putByte(b); };

    // The 1581 format's sides are swapped: head 1 holds side 0's sectors
    const int side = head ^ 1;
    fill(0x4E, 80);                        // gap 4a
    fill(0x00, 12);
    fill(0x4E, 50);                        // gap 1
    uint8_t data[512];
    for (int sec = 1; sec <= 10; sec++) {
        fill(0x00, 12);
        uint16_t crc = 0xFFFF;
        for (int i = 0; i < 3; i++) { putSync(); crc = crc16(crc, 0xA1); }
        for (uint8_t b : {(uint8_t)0xFE, (uint8_t)track, (uint8_t)side, (uint8_t)sec, (uint8_t)2}) {
            putByte(b); crc = crc16(crc, b);
        }
        putByte((uint8_t)(crc >> 8)); putByte((uint8_t)crc);
        fill(0x4E, 22);                    // gap 2
        fill(0x00, 12);
        crc = 0xFFFF;
        for (int i = 0; i < 3; i++) { putSync(); crc = crc16(crc, 0xA1); }
        putByte(0xFB); crc = crc16(crc, 0xFB);
        if (!readDisk(d, (uint32_t)track * 10240 + (uint32_t)side * 5120 + (uint32_t)(sec - 1) * 512, data))
            std::fill(data, data + 512, 0);
        for (uint8_t b : data) { putByte(b); crc = crc16(crc, b); }
        putByte((uint8_t)(crc >> 8)); putByte((uint8_t)crc);
        fill(0x4E, 35);                    // gap 3
    }
    while (cell + 16 <= FLUX_CELLS) putByte(0x4E);   // gap 4b to the index
}

bool F011Fdc::ensureFlux() {
    const int d = m_drive;
    if (d > 1 || !m_motorOn) return false;
    Drive& v = m_drv[d];
    if (!v.haveDisk || v.headTrack >= 80) return false;
    const int head = m_headSide;
    if (d != m_fluxDrive || v.headTrack != m_fluxTrack || head != m_fluxHead ||
        v.source != m_fluxSource || m_writes != m_fluxWrites) {
        buildFlux(d, v.headTrack, head);
        m_fluxDrive = d; m_fluxTrack = v.headTrack; m_fluxHead = head;
        m_fluxSource = v.source; m_fluxWrites = m_writes;
    }
    return !m_flux.empty();
}

bool F011Fdc::nextFlux(uint64_t now, uint64_t& at, uint16_t& gap) {
    if (!ensureFlux()) return false;
    const uint64_t turn = (uint64_t)FLUX_CELLS * FLUX_CELL_CLOCKS;
    const uint64_t pos = now % turn, base = now - pos;
    const uint32_t cellNow = (uint32_t)(pos / FLUX_CELL_CLOCKS);
    auto it = std::upper_bound(m_flux.begin(), m_flux.end(), cellNow);
    uint64_t t;
    uint32_t prev;
    if (it == m_flux.end()) { t = m_flux.front() + (uint64_t)FLUX_CELLS; prev = m_flux.back(); }
    else { t = *it; prev = it == m_flux.begin() ? m_flux.back() : *(it - 1); }
    // the cells between this edge and the last (round the index if need be)
    const uint64_t tc = t % FLUX_CELLS;
    const uint64_t cells = tc > prev ? tc - prev : tc + FLUX_CELLS - prev;
    at = base + t * FLUX_CELL_CLOCKS;
    const uint64_t g = cells * FLUX_CELL_CLOCKS - 1;
    gap = (uint16_t)(g > 0xFFF ? 0xFFF : g);
    return true;
}

// ---------------------------------------------------------------------------
// $D6A0: the drive's lines, and written flux
// ---------------------------------------------------------------------------

void F011Fdc::writeLines(uint8_t val) {
    refreshMedia();
    const uint8_t old = m_lines;
    m_lines = val;
    const bool motor = !(val & 0x40), side = !(val & 0x01);
    const bool stepping = (old & 0x08) && !(val & 0x08);
    const bool gateClosing = !(old & 0x02) && (val & 0x02);
    // anything that moves the head off what was written stores it first
    if (gateClosing || stepping || motor != m_motorOn || (int)side != m_headSide) commitWrite();
    m_motorOn = motor;
    m_headSide = side;
    if (stepping && m_drive < 2) {
        Drive& v = m_drv[m_drive];
        if (val & 0x10) { if (v.headTrack) v.headTrack--; }   // out
        else if (v.headTrack < 84) v.headTrack++;            // in
        if (v.headTrack) v.statA &= ~SA_TK0; else v.statA |= SA_TK0;
    }
    if ((old & 0x02) && !(val & 0x02)) m_written.clear();    // the gate opens
}

uint8_t F011Fdc::readLines() {
    refreshMedia();
    uint8_t r = 0x18;                       // read data and disk changed high
    if (m_drive > 1) return r | 0xE0;
    const Drive& v = m_drv[m_drive];
    // the index: low for the first 2 ms of each turn
    bool index = false;
    if (m_motorOn && v.haveDisk && m_now) {
        const uint64_t turn = (uint64_t)FLUX_CELLS * FLUX_CELL_CLOCKS;
        index = m_now() % turn < 1000ull * FLUX_CELL_CLOCKS;
    }
    if (!index) r |= 0x80;
    if (v.headTrack) r |= 0x40;
    if (!(v.haveDisk && !v.canWrite)) r |= 0x20;
    return r;
}

void F011Fdc::writePulse(uint64_t at) {
    if (m_lines & 0x02) return;             // the gate is closed
    if (m_drive > 1 || !m_motorOn) return;
    const Drive& v = m_drv[m_drive];
    if (!v.haveDisk || !v.canWrite || v.headTrack >= 80) return;
    m_written.push_back(at);
}

void F011Fdc::commitWrite() {
    std::vector<uint64_t> w;
    w.swap(m_written);
    if (w.size() < 2 || !ensureFlux()) return;
    // The pulses as cells, each interval rounded to whole cells (as the
    // drive's data separator would: odd gaps of 2 x byte + 1 clocks don't
    // drift); the turn's cells they cover lose their old flux
    std::vector<uint64_t> cells;
    cells.push_back((w[0] + FLUX_CELL_CLOCKS / 2) / FLUX_CELL_CLOCKS);
    for (size_t i = 1; i < w.size(); i++) {
        const uint64_t k = (w[i] - w[i - 1] + FLUX_CELL_CLOCKS / 2) / FLUX_CELL_CLOCKS;
        cells.push_back(cells.back() + (k ? k : 1));
    }
    storeWritten(cells, cells.front(), cells.back());
}

void F011Fdc::storeWritten(const std::vector<uint64_t>& cells, uint64_t first, uint64_t last) {
    if (!ensureFlux()) return;
    const int d = m_drive;
    const bool wholeTurn = last - first >= FLUX_CELLS;
    const uint32_t a = (uint32_t)(first % FLUX_CELLS);
    const uint32_t span = (uint32_t)(last - first);
    auto written = [&](uint32_t c) { return wholeTurn || (c + FLUX_CELLS - a) % FLUX_CELLS <= span; };
    std::vector<uint32_t> flux;
    if (!wholeTurn) {
        for (uint32_t c : m_flux)
            if ((c + FLUX_CELLS - a) % FLUX_CELLS > span) flux.push_back(c);
    }
    for (uint64_t c : cells)
        if (last - c < FLUX_CELLS) flux.push_back((uint32_t)(c % FLUX_CELLS));
    std::sort(flux.begin(), flux.end());
    flux.erase(std::unique(flux.begin(), flux.end()), flux.end());
    // The sectors whose data field was written (a sector write keeps the
    // old ID field), for this track and side, go to the disk
    // (head 1 holds side 0's sectors)
    const int track = m_drv[d].headTrack, side = m_headSide ^ 1;
    for (const FluxSector& s : decodeFlux(flux)) {
        if (!written(s.at)) continue;
        if (s.track != track || s.side != side || s.sector < 1 || s.sector > 10) continue;
        const uint32_t off = (uint32_t)track * 10240 + (uint32_t)side * 5120 + (uint32_t)(s.sector - 1) * 512;
        uint8_t old[512];
        if (readDisk(d, off, old) && std::memcmp(old, s.data, 512) == 0) continue;
        writeDisk(d, off, s.data);
    }
    // what was written stays under the head
    m_flux.swap(flux);
    m_fluxWrites = m_writes;
}

std::vector<F011Fdc::FluxSector> F011Fdc::decodeFlux(const std::vector<uint32_t>& flux) {
    std::vector<FluxSector> out;
    if (flux.empty()) return out;
    // Two turns of cells, so a field across the index decodes
    std::vector<uint8_t> bits(2 * FLUX_CELLS, 0);
    for (uint32_t c : flux) { bits[c] = 1; bits[c + FLUX_CELLS] = 1; }
    const size_t n = bits.size();
    auto word = [&](size_t p) {
        uint16_t w = 0;
        for (int i = 0; i < 16; i++) w = (uint16_t)((w << 1) | bits[p + i]);
        return w;
    };
    auto byteAt = [&](size_t p) {          // the data cells of 16
        uint8_t b = 0;
        for (int i = 0; i < 8; i++) b = (uint8_t)((b << 1) | bits[p + 2 * i + 1]);
        return b;
    };
    struct Id { int track, side, sector; size_t at; bool valid = false; } id{};
    uint32_t window = 0;
    for (size_t p = 0; p + 16 <= n; p++) {
        window = (window << 1) | bits[p];
        if ((window & 0xFFFF) != 0x4489 || p < 47) continue;
        // three syncs end at p: the mark and its field follow
        const size_t s0 = p - 47;
        if (word(s0) != 0x4489 || word(s0 + 16) != 0x4489) continue;
        size_t q = p + 1;
        auto next = [&]() { uint8_t b = q + 16 <= n ? byteAt(q) : 0; q += 16; return b; };
        if (q + 16 * 8 > n) break;
        uint16_t crc = 0xFFFF;
        for (int i = 0; i < 3; i++) crc = crc16(crc, 0xA1);
        const uint8_t mark = next();
        crc = crc16(crc, mark);
        if (mark == 0xFE) {
            uint8_t f[4];
            for (auto& b : f) { b = next(); crc = crc16(crc, b); }
            const uint16_t got = (uint16_t)((next() << 8) | next());
            id.valid = got == crc && f[3] == 2;
            if (id.valid) { id.track = f[0]; id.side = f[1]; id.sector = f[2]; id.at = q; }
        } else if (mark == 0xFB && id.valid && q - id.at < 16 * 64 && q + 16 * 514 <= n) {
            FluxSector s{id.track, id.side, id.sector, (uint32_t)((p + 1) % FLUX_CELLS), {}};
            for (auto& b : s.data) { b = next(); crc = crc16(crc, b); }
            const uint16_t got = (uint16_t)((next() << 8) | next());
            if (got == crc) {
                // (the second turn repeats the first)
                auto same = std::find_if(out.begin(), out.end(), [&](const FluxSector& o) { return o.at == s.at; });
                if (same == out.end()) out.push_back(s);
            }
            id.valid = false;
        }
        // (scanning goes on cell by cell: $4489 never occurs in MFM data,
        // and a field read past the end of old flux must not hide the
        // syncs of what was written after it)
    }
    return out;
}

// ---------------------------------------------------------------------------
// Track format (sdcardio.vhdl $A0-$AF; the MFM writer mfm_bits_to_gaps.vhdl)
// ---------------------------------------------------------------------------

bool F011Fdc::realDrive(int d) const {
    return m_sd && m_sd->useRealFloppy(d);
}

void F011Fdc::startFormat(uint8_t cmd) {
    Drive& v = m_drv[m_drive & 1];
    v.statA |= SA_BUSY;
    m_curCmd = -1;
    if (m_drive < 2 && !realDrive(m_drive) && m_instantFormat) {
        // Not the hardware: done at once. An automatic format leaves the
        // sectors its ID fields name ($D084, $D086, 1-10), when they are
        // the track and side under the head, filled as the VHDL fills them
        if (!(cmd & 1) && m_track == m_drv[m_drive].headTrack && m_side == (m_headSide ^ 1)) {
            uint8_t data[512];
            for (int i = 0; i < 512; i++) data[i] = m_track != 0x27 ? (uint8_t)(62 + i) : 0;
            for (int sec = 1; sec <= 10; sec++)
                writeDisk(m_drive, (uint32_t)m_track * 10240 + (uint32_t)m_side * 5120 + (uint32_t)(sec - 1) * 512, data);
        }
        v.statA &= ~SA_BUSY;
        return;
    }
    if (m_drive > 1 || !realDrive(m_drive)) {
        m_fmt = Format{};
        m_fmt.drive = m_drive & 1;          // (whose BUSY the next command clears)
        m_busyHold = true;                  // "Ignoring track format, due to using D81 image"
        return;
    }
    m_fmt = Format{};
    m_fmt.phase = 1;
    m_fmt.automatic = !(cmd & 1);
    m_fmt.noGaps = cmd & 8;
    m_fmt.drive = m_drive;
    m_fmt.waitFrom = now();
    m_fmt.clockLog.push_back({now(), m_clock});
    if (!m_fmt.automatic) v.statA &= ~(SA_LOST | SA_DRQ);
}

uint8_t F011Fdc::clockAt(uint64_t t) const {
    for (auto it = m_fmt.clockLog.rbegin(); it != m_fmt.clockLog.rend(); ++it)
        if (it->first <= t) return it->second;
    return m_fmt.clockLog.empty() ? m_clock : m_fmt.clockLog.front().second;
}

void F011Fdc::setClockReg(uint64_t t, uint8_t v) {
    m_clock = v;
    if (!m_fmt.phase) return;
    auto& log = m_fmt.clockLog;
    log.push_back({t, v});
    // (latches are at most 62 clocks behind, and advanceFormat ran first)
    while (log.size() > 2 && log[1].first + 1000 < t) log.erase(log.begin());
}

// The encoder takes a byte (byte_valid): into its buffer if there is room
void F011Fdc::fmtIngest(uint64_t t, uint8_t b) {
    Format& f = m_fmt;
    if (f.slots >= 2) return;
    const int k = f.slots;
    f.slot[k] = b;
    f.slots = k + 1;
    f.latches.push_back({t + 62, k});      // clock_latch_timer: $D088 then
    f.noData = false;
    if (k == 0) {
        if (f.queued == 0) fmtLoad();       // straight into the shift register
        else f.rises++;
    }
}

// The next byte goes to the shift register as 16 cells: its clock bits
// follow MFM (set between two zero data bits), inverted where the latched
// clock pattern has a 0 ($FB on $A1 gives the sync $4489)
void F011Fdc::fmtLoad() {
    Format& f = m_fmt;
    const uint8_t b = f.slot[0], c = f.latched[0];
    uint16_t q = 0;
    bool prev = f.lastBit0;
    for (int i = 7; i >= 0; i--) {
        const bool d = (b >> i) & 1;
        const bool ck = (!(prev || d)) != !((c >> i) & 1);
        q = (uint16_t)((q << 2) | (ck ? 2 : 0) | (d ? 1 : 0));
        prev = d;
    }
    f.queue = q;
    f.queued = 16;
    f.lastBit0 = b & 1;
    if (f.slots == 2) { f.slot[0] = f.slot[1]; f.latched[0] = f.latched[1]; f.slots = 1; }
    else f.slots = 0;
    f.rises++;                              // ready_for_next rises
}

// ready_for_next rose: an unbuffered format asks the CPU (DRQ); the
// automatic one hands the encoder its next byte
void F011Fdc::fmtFeed(uint64_t t) {
    Format& f = m_fmt;
    while (f.rises > 0) {
        f.rises--;
        if (!f.automatic) { m_drv[f.drive].statA |= SA_DRQ; continue; }
        const int st = f.state;
        f.state = st + 1;
        int out = -1;
        bool crcFeed = false;
        auto clk = [&](uint8_t c) { setClockReg(t, c); };
        if (st <= 12) {                                 // start of track gap
            out = 0x00; clk(0xFF); f.crc = 0xFFFF;
            if (st == 12) f.state = 1000;
        } else if (st <= 15) {                          // ID field syncs
            out = 0xA1; clk(0xFB); crcFeed = true;
            if (st == 13) f.sectorNo++;
        } else if (st == 16) { out = 0xFE; clk(0xFF); crcFeed = true; }
        else if (st == 17) { out = m_track; crcFeed = true; }
        else if (st == 18) { out = m_side; crcFeed = true; }
        else if (st == 19) { out = f.sectorNo & 0xFF; crcFeed = true; }
        else if (st == 20) { out = 0x02; clk(0xFF); crcFeed = true; }
        else if (st == 21) { out = f.crc >> 8; }
        else if (st == 22) {
            out = f.crc & 0xFF;
            if (f.noGaps) { f.state = 58; f.crc = 0xFFFF; }
        } else if (st <= 45) { out = 0x4E; clk(0xFF); }
        else if (st <= 57) { out = 0x00; clk(0xFF); f.crc = 0xFFFF; }
        else if (st <= 60) { out = 0xA1; clk(0xFB); crcFeed = true; }   // data field syncs
        else if (st == 61) { out = 0xFB; clk(0xFF); crcFeed = true; }
        else if (st <= 573) {                           // the VHDL's fill: zeros on track 39
            out = m_track != 0x27 ? (st & 0xFF) : 0; crcFeed = true;
        } else if (st == 574) { out = f.crc >> 8; }
        else if (st == 575) {
            out = f.crc & 0xFF;
            if (f.noGaps) f.state = 599;
        } else if (st <= 598) { out = 0x4E; clk(0xFF); }
        else if (st == 599) { out = 0x4E; clk(0xFF); f.state = 13; f.crc = 0xFFFF; }
        else if (st >= 1000 && st <= 1002) { out = 0xA1; clk(0xFB); crcFeed = true; }   // track info block
        else if (st == 1003) { out = 0x65; clk(0xFF); crcFeed = true; }
        else if (st == 1004) { out = m_track; crcFeed = true; }
        else if (st == 1005) { out = 0x51; crcFeed = true; }             // $D6A2: 81 clocks a cell
        else if (st == 1006) { out = f.noGaps ? 0x00 : 0x40; crcFeed = true; }   // MFM; gaps
        else if (st == 1007) { out = m_sector; crcFeed = true; }
        else if (st == 1008) { out = f.crc >> 8; }
        else if (st == 1009) { out = f.crc & 0xFF; f.crc = 0xFFFF; }
        else if (st <= 1013) { out = 0x00; }
        else if (st == 1014) { f.state = 598; }                          // (no byte)
        if (out < 0) continue;
        if (crcFeed) f.crc = crc16(f.crc, (uint8_t)out);
        fmtIngest(t, (uint8_t)out);
    }
}

void F011Fdc::advanceFormat(uint64_t t) {
    Format& f = m_fmt;
    if (f.phase == 1) {
        // wait for the end of an index pulse (the index needs the motor and a disk)
        if (!(m_motorOn && m_drv[f.drive].haveDisk)) { f.waitFrom = t; return; }
        const uint64_t turn = (uint64_t)FLUX_CELLS * FLUX_CELL_CLOCKS, idx = 1000ull * FLUX_CELL_CLOCKS;
        const uint64_t pos = f.waitFrom % turn, base = f.waitFrom - pos;
        const uint64_t rise = base + (pos < idx ? idx : turn + idx);
        if (rise > t) return;
        f.phase = 2;
        f.start = f.nextShift = rise;
        f.end = rise + turn;
        f.latched[0] = f.latched[1] = m_latchedClock;
        if (f.automatic) {
            setClockReg(rise, 0xFF);
            fmtIngest(rise, 0x00);
            fmtFeed(rise);
        } else {
            Drive& v = m_drv[f.drive];
            if (v.statA & SA_DRQ) v.statA |= SA_LOST;
            v.statA |= SA_DRQ;
        }
    }
    if (f.phase != 2) return;
    for (;;) {
        uint64_t next = std::min(f.nextShift, f.end);
        size_t li = f.latches.size();
        for (size_t i = 0; i < f.latches.size(); i++)
            if (f.latches[i].at <= next && (li == f.latches.size() || f.latches[i].at < f.latches[li].at)) li = i;
        if (li < f.latches.size()) next = f.latches[li].at;
        if (next > t) break;
        if (li < f.latches.size()) {
            f.latched[f.latches[li].target] = clockAt(next);
            f.latches.erase(f.latches.begin() + (long)li);
            continue;
        }
        if (next == f.end) { endFormat(f.end); return; }     // the next index: the gate closes
        // a cell: its bit goes to the disk (a 1 is a flux transition)
        if (f.queue & 0x8000) f.cells.push_back(f.cell);
        f.queue = (uint16_t)((f.queue << 1) | (f.queue & 1));   // (bit 0 stays: an idle encoder repeats it)
        f.cell++;
        f.nextShift += FLUX_CELL_CLOCKS;
        if (f.queued && --f.queued == 0) {
            if (f.slots) fmtLoad();
            else if (!f.noData) {
                f.noData = true;
                if (!f.automatic) m_drv[f.drive].statA |= SA_LOST;   // the CPU was too late
            }
        }
        fmtFeed(next);
    }
}

void F011Fdc::endFormat(uint64_t t) {
    Format& f = m_fmt;
    if (f.phase == 2) {
        advanceFormat(t < f.end ? t : f.end - 1);
        if (f.phase != 2) return;                            // (it reached the index)
        const uint64_t c0 = f.start / FLUX_CELL_CLOCKS;
        std::vector<uint64_t> cells;
        cells.reserve(f.cells.size());
        for (uint64_t c : f.cells) cells.push_back(c0 + c);
        if (f.cell && f.drive == m_drive && m_drv[f.drive].canWrite)
            storeWritten(cells, c0, c0 + f.cell - 1);
        m_latchedClock = f.latched[0];
    }
    m_drv[f.drive].statA &= ~SA_BUSY;
    m_curCmd = -1;
    f = Format{};
}

bool F011Fdc::deviceCommand(const std::string& verb, const std::vector<std::string>& args, std::string& out) {
    if (verb != "disk" || args.empty() || args[0] != "instant-format") return false;
    if (args.size() > 1) {
        if (args[1] == "on") m_instantFormat = true;
        else if (args[1] == "off") m_instantFormat = false;
        else { out = "Usage: disk instant-format [on|off]\n"; return true; }
    }
    out = std::string("Instant format on D81 images: ") + (m_instantFormat ? "on (as xemu)" : "off (as the VHDL: BUSY stays set)") + "\n";
    return true;
}
