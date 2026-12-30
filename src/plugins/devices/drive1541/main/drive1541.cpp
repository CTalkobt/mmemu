#include "drive1541.h"
#include <sys/stat.h>
#include "gcr.h"
#include "plugins/devices/ieee488/main/imd_disk.h"
#include "p64.h"
#include "plugins/6502/main/cpu6502.h"
#include "plugins/devices/via6522/main/via6522.h"
#include "plugins/devices/cia6526/main/cia6526.h"
#include "plugins/devices/wd17xx/main/wd17xx.h"
#include "libdevices/main/shared_irq_manager.h"
#include "libdevices/main/disk_file.h"
#include <algorithm>
#include <cstring>
#include <fstream>

// ---------------------------------------------------------------------------
// The drive's bus
//  - 1541 (VICE testprogs drive/openbus): below $8000, A11 and A12 low select
//    the RAM ($0000-$07FF, again at $2000, $4000, $6000), both high a VIA
//    (A10: VIA1 $1800, VIA2 $1C00, 16 registers mirrored, again at $3800,
//    $5800, $7800); the rest is open, reading the bus's last byte. The ROM
//    is $C000-$FFFF, mirrored at $8000.
//  - 1571 (cpu_part_1571.vhd): RAM $0000-$07FF, VIA1 $1800-$1BFF, VIA2
//    $1C00-$1FFF, the WD1770 $2000-$3FFF, the CIA $4000-$7FFF, the ROM
//    $8000-$FFFF; $0800-$17FF read $FF.
//  - 1581 (cpu_part_1581.vhd): RAM $0000-$1FFF, the CIA $4000-$5FFF, the
//    WD1772 $6000-$7FFF, the ROM $8000-$FFFF; $2000-$3FFF read $FF.
// ---------------------------------------------------------------------------

class Drive1541::Bus : public IBus {
public:
    explicit Bus(Drive1541* d) : m_d(d) {
        m_cfg.addrBits = 16; m_cfg.dataBits = 8; m_cfg.littleEndian = true; m_cfg.addrMask = 0xFFFF;
    }
    // No snapshots or write log of its own
    size_t stateSize() const override { return 0; }
    void saveState(uint8_t*) const override {}
    void loadState(const uint8_t*) override {}
    int  writeCount() const override { return 0; }
    void getWrites(uint32_t*, uint8_t*, uint8_t*, int) const override {}
    void clearWriteLog() override {}
    const BusConfig& config() const override { return m_cfg; }
    const char* name() const override { return "drive"; }
    uint8_t read8(uint32_t a) override { return m_last = access(a & 0xFFFF, false); }
    uint8_t peek8(uint32_t a) override { return access(a & 0xFFFF, true); }
    void write8(uint32_t a, uint8_t v) override {
        a &= 0xFFFF;
        m_last = v;
        if (a >= 0x8000) return;
        switch (m_d->m_model) {
        case 1581:
            if (a < 0x2000) m_d->m_ram[a] = v;
            else if (a >= 0x6000) wdWrite(a, v);
            else if (a >= 0x4000) m_d->m_cia->ioWrite(this, 0x4000 | (a & 0xF), v);
            return;
        case 1571:
            if (a >= 0x4000) m_d->m_cia->ioWrite(this, 0x4000 | (a & 0xF), v);
            else if (a >= 0x2000) wdWrite(a, v);
            else if (a >= 0x1800) via(a)->ioWrite(this, viaReg(a), v);
            else if (a < 0x0800) m_d->m_ram[a] = v;
            return;
        default:
            if ((a & 0x1800) == 0) { m_d->m_ram[a & 0x7FF] = v; return; }
            if ((a & 0x1800) != 0x1800) return;
            via(a)->ioWrite(this, viaReg(a), v);
        }
    }
    // Only the ROM: the CPU's dummy reads of RAM put its bytes on the bus,
    // and an open read gets them (testprogs drive/openbus: LDA $07FF,X)
    bool isPlainMemory(uint32_t a) const override { return (a & 0xFFFF) >= 0x8000; }
private:
    VIA6522* via(uint32_t a) const { return (a & 0x0400) ? m_d->m_via2.get() : m_d->m_via1.get(); }
    static uint32_t viaReg(uint32_t a) { return ((a & 0x0400) ? 0x1C00 : 0x1800) | (a & 0xF); }
    uint8_t viaRead(uint32_t a, bool peek, uint8_t v) {
        if (peek) via(a)->ioPeek(this, viaReg(a), &v);
        else      via(a)->ioRead(this, viaReg(a), &v);
        return v;
    }
    uint8_t ciaRead(uint32_t a, bool peek) {
        uint8_t v = 0xFF;
        if (peek) m_d->m_cia->ioPeek(this, 0x4000 | (a & 0xF), &v);
        else      m_d->m_cia->ioRead(this, 0x4000 | (a & 0xF), &v);
        return v;
    }
    uint8_t wdRead(uint32_t a, bool peek) {
        return peek ? m_d->m_wd->peekRegister((int)(a & 3)) : m_d->m_wd->readRegister((int)(a & 3));
    }
    void wdWrite(uint32_t a, uint8_t v) {
        // 1581: a step with a disk in clears the disk change line
        if ((a & 3) == 0 && !(v & 0x80) && m_d->m_wd->disk(0)) m_d->m_diskChanged = false;
        m_d->m_wd->writeRegister((int)(a & 3), v);
    }
    uint8_t access(uint32_t a, bool peek) {
        if (a >= 0x8000) return m_d->m_rom[a & 0x7FFF];
        switch (m_d->m_model) {
        case 1581:
            if (a < 0x2000) return m_d->m_ram[a];
            if (a >= 0x6000) return wdRead(a, peek);
            if (a >= 0x4000) return ciaRead(a, peek);
            return 0xFF;
        case 1571:
            if (a >= 0x4000) return ciaRead(a, peek);
            if (a >= 0x2000) return wdRead(a, peek);
            if (a >= 0x1800) return viaRead(a, peek, 0xFF);
            if (a < 0x0800) return m_d->m_ram[a];
            return 0xFF;
        default:
            if ((a & 0x1800) == 0) return m_d->m_ram[a & 0x7FF];
            if ((a & 0x1800) == 0x1800) return viaRead(a, peek, m_last);
            return m_last;                              // open bus: the last byte on it
        }
    }
    Drive1541* m_d;
    BusConfig m_cfg{};
    uint8_t m_last = 0xFF;          // the data bus's last value (open bus)
};

IBus* Drive1541::bus() const { return m_bus.get(); }

// VIA1 port B: the serial bus
class Drive1541::Via1Port : public IPortDevice {
public:
    explicit Via1Port(Drive1541* d) : m_d(d) {}
    uint8_t readPort() override { return m_d->via1Pins(); }
    void writePort(uint8_t v) override { m_orb = v; update(); }
    void setDdr(uint8_t v) override { m_ddr = v; update(); }
private:
    void update() {
        // An input bit floats high, so its 7406 pulls the line (as a 1 does)
        const uint8_t out = (uint8_t)((m_orb & m_ddr) | ~m_ddr);
        m_d->driveLines(out & 0x08, out & 0x02, out & 0x10);
    }
    Drive1541* m_d;
    uint8_t m_orb = 0, m_ddr = 0;
};

// VIA1 port A: the 1541's parallel port (nothing here); the 1571's track 0
// sensor, fast serial direction, side, 2 MHz and byte ready
class Drive1541::Via1PortA : public IPortDevice {
public:
    explicit Via1PortA(Drive1541* d) : m_d(d) {}
    uint8_t readPort() override {
        uint8_t v = effective();
        if (m_d->m_model != 1571) return m_d->m_parallel ? (uint8_t)(v & m_d->m_hostSeen.par) : v;
        if (m_d->m_byteReady && m_d->m_soe.level) v &= 0x7F;    // byte ready (gated by SO enable)
        if (m_d->m_halfTrack == 0) v &= 0xFE;                    // the head on track 1
        return v;
    }
    void writePort(uint8_t v) override { ora = v; update(); }
    void setDdr(uint8_t v) override { ddr = v; update(); }
    uint8_t effective() const { return (uint8_t)((ora & ddr) | ~ddr); }
    void reset() { ora = ddr = 0; }
    uint8_t ora = 0, ddr = 0;
private:
    void update() { if (m_d->m_model == 1571) m_d->setSide((effective() >> 2) & 1); }
    Drive1541* m_d;
};

// VIA2 port A: the byte the head read; reading or writing it clears the
// 1571's byte ready latch ("clear pa1 in the gate array")
class Drive1541::Via2PortA : public IPortDevice {
public:
    explicit Via2PortA(Drive1541* d) : m_d(d) {}
    uint8_t readPort() override { m_d->m_byteReady = false; return m_d->m_readByte; }
    uint8_t peekPort() override { return m_d->m_readByte; }
    void writePort(uint8_t v) override { out = v; m_d->m_byteReady = false; }
    void setDdr(uint8_t) override {}
    uint8_t out = 0x55;            // what a write puts on the disk
private:
    Drive1541* m_d;
};

// VIA2 port B: stepper, motor, LED, zone out; write protect, SYNC in
class Drive1541::Via2PortB : public IPortDevice {
public:
    explicit Via2PortB(Drive1541* d) : m_d(d) {}
    uint8_t readPort() override {
        uint8_t v = 0x6F;
        if (!m_d->m_writeProtect) v |= 0x10;
        if (!m_d->m_sync) v |= 0x80;
        return v;
    }
    void writePort(uint8_t v) override { orb = v; m_d->stepper((uint8_t)(effective() & 3)); }
    void setDdr(uint8_t v) override { ddr = v; m_d->stepper((uint8_t)(effective() & 3)); }
    uint8_t effective() const { return (uint8_t)((orb & ddr) | ~ddr); }
    uint8_t orb = 0, ddr = 0;
private:
    Drive1541* m_d;
};

// 1581 CIA port A: side, ready, motor, the device number, LEDs, disk change
class Drive1541::CiaPortA : public IPortDevice {
public:
    explicit CiaPortA(Drive1541* d) : m_d(d) {}
    uint8_t readPort() override { return m_d->ciaPaPins(); }
    void writePort(uint8_t v) override { pra = v; update(); }
    void setDdr(uint8_t v) override { ddr = v; update(); }
    uint8_t effective() const { return (uint8_t)((pra & ddr) | ~ddr); }
    bool motorOn() const { return !(effective() & 0x04); }
    uint8_t pra = 0, ddr = 0;
private:
    void update() {
        if (m_d->m_model != 1581) return;
        // PA0 low: side 0 (the D81's sectors 0-19, IDs with side 0), which
        // the real drive keeps on its head 1
        m_d->m_wd->setSide(effective() & 0x01);
        m_d->m_wd->setMotor(motorOn());
    }
    Drive1541* m_d;
};

// 1581 CIA port B: the serial bus, fast serial direction, write protect
class Drive1541::CiaPortB : public IPortDevice {
public:
    explicit CiaPortB(Drive1541* d) : m_d(d) {}
    uint8_t readPort() override { return m_d->ciaPbPins(); }
    void writePort(uint8_t v) override { prb = v; update(); }
    void setDdr(uint8_t v) override { ddr = v; update(); }
    uint8_t effective() const { return (uint8_t)((prb & ddr) | ~ddr); }
    uint8_t prb = 0, ddr = 0;
private:
    void update() {
        if (m_d->m_model != 1581) return;
        const uint8_t out = effective();
        m_d->driveLines(out & 0x08, out & 0x02, out & 0x10);
    }
    Drive1541* m_d;
};

// ---------------------------------------------------------------------------

Drive1541::Drive1541(int unit, int model) : m_unit(unit) {
    m_name = "Drive" + std::to_string(unit);
    m_cpu = std::make_unique<MOS6502>();
    m_bus = std::make_unique<Bus>(this);
    m_via1 = std::make_unique<VIA6522>("VIA1", 0x1800);
    m_via2 = std::make_unique<VIA6522>("VIA2", 0x1C00);
    m_cia = std::make_unique<CIA6526>("CIA", 0x4000);
    m_wd = std::make_unique<Wd17xx>(Wd17xx::Variant::WD1770, 0x2000);
    m_irq = std::make_unique<SharedIrqManager>(m_cpu.get());
    m_via1Port = std::make_unique<Via1Port>(this);
    m_via1A = std::make_unique<Via1PortA>(this);
    m_via2A = std::make_unique<Via2PortA>(this);
    m_via2B = std::make_unique<Via2PortB>(this);
    m_ciaA = std::make_unique<CiaPortA>(this);
    m_ciaB = std::make_unique<CiaPortB>(this);
    m_cpu->setDataBus(m_bus.get());
    m_cpu->setCodeBus(m_bus.get());
    m_via1->setPortADevice(m_via1A.get());
    m_via1->setPortBDevice(m_via1Port.get());
    m_via1Ca2.d = this;
    m_via1->setCA2Line(&m_via1Ca2);
    m_via2->setPortADevice(m_via2A.get());
    m_via2->setPortBDevice(m_via2B.get());
    m_via2->setCA2Line(&m_soe);
    m_via2->setCB2Line(&m_mode);
    m_via1->setIrqLine(m_irq->createLine());
    m_via2->setIrqLine(m_irq->createLine());
    m_cia->setPortADevice(m_ciaA.get());
    m_cia->setPortBDevice(m_ciaB.get());
    m_cia->setIrqLine(m_irq->createLine());
    m_cia->setSerialOut([this](uint8_t b) { if (fastDirOut() && m_fastOut) m_fastOut(b); });
    m_wd->setClockHz(2000000);                 // ticked in half microseconds
    m_wd->setDriveGeometry(0, 80, 2);
    // Each access brings the chips and the head to its cycle
    m_cpu->setAccessSync([this](int k) -> uint32_t {
        if (k >= 0) runDevicesTo(m_instrStart + (uint64_t)(k + 1) * m_instrUnits);
        return 0;
    });
    m_tracks.assign(168, {});
    m_dirty.assign(168, false);
    if (!setModel(model)) m_model = model;     // no ROM: romLoaded() is false
}

Drive1541::~Drive1541() { flushTrack(); flushD81(); }

std::string Drive1541::romPath(int model) {
    return model == 1571 ? "roms/c64/dos1571.bin" : model == 1581 ? "roms/c64/dos1581.bin"
         : model == MODEL_1541II ? "roms/c64/dos1541ii.bin" : "roms/c64/dos1541.bin";
}

int Drive1541::parseModel(const std::string& s) {
    std::string l;
    for (char c : s) if (c != '-' && c != ' ') l += (char)tolower((unsigned char)c);
    if (l == "1541") return 1541;
    if (l == "1541ii" || l == "15412") return MODEL_1541II;
    if (l == "1571") return 1571;
    if (l == "1581") return 1581;
    return 0;
}

bool Drive1541::takesImage(int model, const std::string& ext) {
    if (model == 1581) return ext == "d81" || ext == "dmk";   // DMK: raw MFM tracks
    if (ext == "d64" || ext == "g64" || ext == "p64") return true;
    return model == 1571 && (ext == "d71" || ext == "g71" || ext == "img" || ext == "dmk" || ext == "imd");
}

bool Drive1541::loadRom(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    uint8_t buf[0x8000];
    f.read((char*)buf, sizeof buf);
    const std::streamsize n = f.gcount();
    if (n == 0x4000) {                          // 16K: $C000, mirrored at $8000
        std::memcpy(m_rom, buf, 0x4000);
        std::memcpy(m_rom + 0x4000, buf, 0x4000);
    } else if (n == 0x8000) {
        std::memcpy(m_rom, buf, 0x8000);
    } else {
        return false;
    }
    m_romLoaded = true;
    return true;
}

bool Drive1541::setModel(int model) {
    if (!validModel(model)) return false;
    if (model == m_model && m_romLoaded) return true;
    std::vector<uint8_t> saved(m_rom, m_rom + sizeof m_rom);
    const bool had = m_romLoaded;
    if (!loadRom(romPath(model))) {
        std::memcpy(m_rom, saved.data(), saved.size());
        m_romLoaded = had;
        return false;
    }
    ejectDisk(m_unit);
    m_model = model;
    m_wd->setVariant(model == 1581 ? Wd17xx::Variant::WD1772 : Wd17xx::Variant::WD1770);
    m_wd->setBaseAddr(model == 1581 ? 0x6000 : 0x2000);
    m_cia->setClockHz(model == 1581 ? 2000000 : 1000000);
    m_side = 0;
    reset();
    return true;
}

void Drive1541::reset() {
    std::memset(m_ram, 0, sizeof m_ram);
    m_via1A->reset();
    m_via1->reset();
    m_via2->reset();
    m_cia->reset();
    m_wd->reset();
    m_wdCyl = -1;                              // the 1571 puts the WD1770's head where its own is
    m_wdMotor = false;
    if (m_model == 1571) m_wd->setSide(m_side);
    m_wd->setMotor(m_model == 1581 && m_ciaA->motorOn());
    m_cpu->reset();
    m_clock = m_devClock = m_target = 0;
    m_cycles = 0;
    m_hostCycles = 0;
    m_frac = 0;
    m_instrUnits = (uint32_t)cpuUnits();
    m_byteReady = false;
    m_d81FlushAt = 0;
    m_hostEvents.clear();
    m_driveEvents.clear();
    m_hostSeen = m_host;
    m_strobesSeen = m_host.strobes;
    m_driveSeen = m_drive;
    // ATN as it is now, through the 7406 to VIA1 CA1 (asserted = high) and
    // the 1571/1581's CIA FLAG: without an edge, so the first ATN after
    // power-on is one even if the computer never asserted it before
    m_atnSeen = m_hostSeen.atn;
    m_via1->setCa1Level(m_atnSeen);
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------

int Drive1541::cpuUnits() const {
    if (m_model == 1581) return 1;
    if (m_model == 1571 && (m_via1A->effective() & 0x20)) return 1;   // PA5: 2 MHz
    return 2;
}

void Drive1541::stepCpu() {
    m_instrStart = m_clock;
    m_instrUnits = (uint32_t)cpuUnits();
    const int n = m_cpu->step();
    const uint64_t c = (uint64_t)(n > 0 ? n : 1);
    m_cycles += c;
    m_clock = m_instrStart + c * m_instrUnits;
    runDevicesTo(m_clock);
}

void Drive1541::tick(uint64_t cycles) {
    if (!m_romLoaded) return;
    m_hostCycles += cycles;
    m_frac += cycles * 2000000ULL;
    m_target += m_frac / m_hostHz;
    m_frac %= m_hostHz;
    // The drive stays up to an instruction behind; the computer's accesses
    // to the port bring it up to their time
    while (m_clock + 16 <= m_target) stepCpu();
    // A D81 (or a 1571's MFM disk) the controller wrote goes back half a
    // second after it settles
    if (m_model == 1581 || m_kind == Image::Mfm) {
        FloppyDisk* d = m_wd->disk(0);
        if (!d || !d->dirty() || m_wd->busy()) m_d81FlushAt = 0;
        else if (!m_d81FlushAt) m_d81FlushAt = m_devClock + 1000000;
        else if (m_devClock >= m_d81FlushAt) flushD81();
    }
}

void Drive1541::catchUp() {
    while (m_clock < m_target) stepCpu();
}

void Drive1541::runDevicesTo(uint64_t t) {
    const uint32_t u = m_instrUnits;
    while (m_devClock < t) {
        // The computer's line changes up to this cycle; ATN to VIA1 CA1 and
        // the CIA's FLAG (seen by this cycle's access if they came before the
        // cycle began: the chips sample their ports early in the cycle)
        while (!m_hostEvents.empty() && m_hostEvents.front().first <= driveAt(m_devClock)) {
            m_hostSeen = m_hostEvents.front().second;
            m_hostEvents.pop_front();
        }
        if (m_hostSeen.strobes != m_strobesSeen) {          // the computer's PC2: VIA1 CB1, one a cycle
            ++m_strobesSeen;
            if (m_parallel && m_model != 1571 && m_model != 1581)
                if (ISignalLine* cb1 = m_via1->getSignalLine("cb1")) { cb1->set(false); cb1->set(true); }
        }
        if (m_hostSeen.atn != m_atnSeen) {
            m_atnSeen = m_hostSeen.atn;
            if (m_model != 1581)
                if (ISignalLine* ca1 = m_via1->getSignalLine("ca1")) ca1->set(m_atnSeen);
            if (m_model == 1571 || m_model == 1581) m_cia->signalFlag()->set(!m_atnSeen);   // FLAG: ATN in, low when asserted
        }
        if (m_model == 1581) {
            m_cia->tick(1);
            m_wd->tick(u);
        } else {
            m_via1->tick(1);
            m_via2->tick(1);
            if (m_model == 1571) {
                // The WD1770 shares the head: the 6522's stepper moves it
                // (the WD's step outputs aren't wired) and VIA2 PB2 turns
                // the motor
                const int cyl = m_halfTrack / 2;
                if (cyl != m_wdCyl) { m_wd->setDriveCylinder(0, cyl); m_wdCyl = cyl; }
                const bool mo = (m_via2B->effective() & 0x04) != 0;
                if (mo != m_wdMotor) { m_wd->setMotor(mo); m_wdMotor = mo; }
                m_cia->tick(1);
                m_wd->tick(u);
            }
            diskStep(u);
        }
        m_devClock += u;
    }
}

// ---------------------------------------------------------------------------
// The serial bus
// ---------------------------------------------------------------------------

void Drive1541::hostLines() {
    // Bits 3-5 drive ATN, CLK and DATA through 7406s; an input bit floats
    // high and so pulls its line too
    const uint8_t out = (uint8_t)((m_hostPra & m_hostDdr) | ~m_hostDdr);
    HostLines h = m_host;
    h.atn = out & 0x08;
    h.clk = out & 0x10;
    h.data = out & 0x20;
    pushHost(h);
}

// The computer's lines change: the drive sees them from now (at once if it
// is already past)
void Drive1541::pushHost(const HostLines& h) {
    m_host = h;
    if (driveAt(m_devClock) >= hostNow()) {
        m_hostEvents.clear();
        m_hostSeen = h;
    } else {
        m_hostEvents.emplace_back(hostNow(), h);
    }
    catchUp();
}

void Drive1541::parallelWrite(uint8_t out) {
    if (out == m_host.par) return;
    HostLines h = m_host;
    h.par = out;
    pushHost(h);
}

void Drive1541::parallelStrobe() {
    HostLines h = m_host;
    ++h.strobes;
    pushHost(h);
}

// The cable as the computer reads it: its own output ANDed with VIA1 port
// A's (the drive runs behind, so what it drives is already there)
uint8_t Drive1541::parallelRead() {
    catchUp();
    return parallelPeek();
}

uint8_t Drive1541::parallelPeek() const {
    if (!m_parallel || m_model == 1571 || m_model == 1581) return m_host.par;
    return (uint8_t)(m_host.par & m_via1A->effective());
}

void Drive1541::driveLines(bool clk, bool data, bool atna) {
    DriveLines d;
    d.clk = clk; d.data = data; d.atna = atna;
    m_drive = d;
    // The computer sees it from this cycle on
    // (the access is in the cycle the devices were brought through)
    if (driveAt(m_devClock) <= hostNow()) { m_driveEvents.clear(); m_driveSeen = d; }
    else m_driveEvents.emplace_back(driveAt(m_devClock), d);
}

uint8_t Drive1541::via1Pins() const {
    // The bus as the drive sees it now: the computer's lines as they were at
    // this cycle, its own as they are. DATA is also held low while ATN and
    // ATNA differ (the ATN acknowledge)
    const bool atn = m_hostSeen.atn;
    const bool clk = m_hostSeen.clk || m_drive.clk;
    const bool data = m_hostSeen.data || m_drive.data || ackPulls(atn, m_drive.atna);
    uint8_t v = 0;
    if (data) v |= 0x01;
    if (clk) v |= 0x04;
    v |= (uint8_t)(((m_unit - 8) & 3) << 5);
    if (atn) v |= 0x80;
    return (uint8_t)(v | 0x1A);   // the output bits read back from ORB
}

uint8_t Drive1541::ciaPbPins() const {
    // 1581: PB0 DATA, PB2 CLK, PB7 ATN (1 = low), PB6 write protect (0 =
    // protected); the outputs read back
    const bool atn = m_hostSeen.atn;
    const bool clk = m_hostSeen.clk || m_drive.clk;
    const bool data = m_hostSeen.data || m_drive.data || ackPulls(atn, m_drive.atna);
    uint8_t v = 0x3A;
    if (data) v |= 0x01;
    if (clk) v |= 0x04;
    if (!m_writeProtect) v |= 0x40;
    if (atn) v |= 0x80;
    return v;
}

uint8_t Drive1541::ciaPaPins() const {
    // 1581: the outputs read back, the device number jumpers ANDed into
    // PA3-4, ready (0 = motor on and a disk in) into PA1, disk change on PA7
    const uint8_t eff = m_ciaA->effective();
    uint8_t v = (uint8_t)(eff & 0x7F);
    v &= (uint8_t)(~0x18 | (((m_unit - 8) & 3) << 3));
    if (m_ciaA->motorOn() && m_wd->disk(0)) v &= (uint8_t)~0x02;
    if (!m_diskChanged) v |= 0x80;
    return v;
}

uint8_t Drive1541::hostView() const {
    const bool clk = m_host.clk || m_driveSeen.clk;
    const bool data = m_host.data || m_driveSeen.data || ackPulls(m_host.atn, m_driveSeen.atna);
    uint8_t v = 0x3F;
    if (!clk) v |= 0x40;
    if (!data) v |= 0x80;
    return v;
}

uint8_t Drive1541::readPort() {
    // The drive up to now, and its changes up to now
    catchUp();
    while (!m_driveEvents.empty() && m_driveEvents.front().first <= hostNow()) {
        m_driveSeen = m_driveEvents.front().second;
        m_driveEvents.pop_front();
    }
    return hostView();
}

bool Drive1541::fastDirOut() const {
    if (m_model == 1571) return m_via1A->effective() & 0x02;
    if (m_model == 1581) return m_ciaB->effective() & 0x20;
    return false;
}

void Drive1541::fastByteFromHost(uint8_t b) {
    if ((m_model != 1571 && m_model != 1581) || !m_romLoaded) return;
    catchUp();
    if (!fastDirOut()) m_cia->receiveSerialByte(b);
}

// ---------------------------------------------------------------------------
// The disk (1541, 1571)
// ---------------------------------------------------------------------------

void Drive1541::stepper(uint8_t phase) {
    // The coil's phase; the head follows it once it has been on long enough
    if (phase == m_coil) return;
    m_coil = phase;
    m_coilSince = m_devClock;
}

void Drive1541::headMotion() {
    // The head has inertia (VICE testprogs drive/inertia): it moves a half
    // track toward the coil only once the coil's phase has held for 1 ms,
    // so a phase held for less (a step and back, or round all four phases)
    // leaves it where it was. A coil two phases away doesn't pull it either
    // way.
    if (m_coil == m_phase || m_devClock - m_coilSince < STEP_UNITS) return;
    const uint8_t d = (uint8_t)((m_coil - m_phase) & 3);
    if (d == 2) return;
    m_phase = (uint8_t)((m_phase + (d == 1 ? 1 : 3)) & 3);
    m_coilSince = m_devClock;                              // the next half track takes as long
    const int ht = std::clamp(m_halfTrack + (d == 1 ? 1 : -1), 0, 83);
    if (ht == m_halfTrack) return;
    flushTrack();
    const size_t from = trackSize(m_halfTrack);
    m_halfTrack = ht;
    if (m_model == 1571 && ht / 2 != m_wdCyl) { m_wdCyl = ht / 2; m_wd->setDriveCylinder(0, m_wdCyl); }
    // The disk turns on under the head: the same angle on the new track
    m_pos = m_pos * trackSize(ht) / from;
    loadTrack();
}

void Drive1541::setSide(int side) {
    if (side == m_side) return;
    flushTrack();
    const size_t from = trackSize(m_halfTrack);
    m_side = side;
    if (m_model == 1571) m_wd->setSide(side);              // the WD1770's head too, at once
    m_pos = m_pos * trackSize(m_halfTrack) / from;
    loadTrack();
}

size_t Drive1541::trackSize(int halfTrack) const {
    const auto& t = track(halfTrack);
    return t.empty() ? (size_t)gcr::trackBytes(halfTrack / 2 + 1) : t.size();
}

void Drive1541::loadTrack() {
    m_pos %= trackSize(m_halfTrack) * 8;
}

void Drive1541::diskStep(uint32_t units) {
    headMotion();
    const uint8_t pb = m_via2B->effective();
    if (!(pb & 0x04)) return;                              // motor off
    // The disk turns at 300 rpm, a turn every 200 ms, whatever the speed
    // zone: the head passes the track's 8 * size bit cells in that time, at
    // the density they were written with
    const uint32_t bits = (uint32_t)trackSize(m_halfTrack) * 8;
    const bool writing = !m_mode.level;
    // Each 1 cell is a flux reversal; the read circuit's clock, set by the
    // speed zone, decides what bits they make (in the right zone, the
    // cells; two zones off, garbage). Writing, the same clock takes the
    // bits of the byte from PA, and each cell that passes takes the last.
    const int zone = (pb >> 5) & 3;
    // Written in about the track's own density (within 2 %), each bit takes
    // the next cell, as VICE writes: a real disk has no cell grid for the
    // bits to slip against. Written further off, the cells take what passes.
    const uint64_t bitRefs = 4ull * (uint64_t)(16 - zone) * bits;
    const bool locked = writing && (bitRefs > REF_PER_REV ? bitRefs - REF_PER_REV : REF_PER_REV - bitRefs) * 50 < REF_PER_REV;
    uint32_t ref = units * 8;                              // 16 MHz clocks
    while (ref) {
        // The next event: a cell boundary, UE7's carry or a noise reversal
        uint32_t step = (REF_PER_REV - m_rot + bits - 1) / bits;
        step = std::min(step, (uint32_t)(16 - m_ue7));
        if (!writing) step = std::min(step, m_noiseIn);
        step = std::min(step, ref);
        if (step == 0) step = 1;
        ref -= step;
        m_rot += bits * step;
        m_ue7 += (int)step;
        bool flux = false;
        if (m_rot >= REF_PER_REV) {
            m_rot -= REF_PER_REV;
            auto& t = track(m_halfTrack);
            if (!locked) m_pos = (m_pos + 1) % bits;
            if (t.empty() || locked) {
            } else if (writing) {
                writeCell(t);
            } else {
                flux = t[m_pos >> 3] & (0x80 >> (m_pos & 7));
            }
        }
        if (writing) {
            m_noiseIn = 300;
        } else if (flux) {
            m_noiseIn = noise(31, 289);                    // 18-20 us
        } else if ((m_noiseIn -= std::min(m_noiseIn, step)) == 0) {
            flux = true;                                   // the amplifier's noise
            m_noiseIn = noise(367, 33);
        }
        if (flux) { m_ue7 = zone; m_uf4 = 0; continue; }
        if (m_ue7 < 16) continue;
        m_ue7 = zone;
        m_uf4 = (m_uf4 + 1) & 15;
        if ((m_uf4 & 3) != 2) continue;
        if (!writing) { readBit(m_uf4 == 2 ? 1 : 0); continue; }
        // A bit of the byte from PA onto the head; the next byte at each byte
        m_writeFlux = (m_writeShift & 0x80) != 0;
        m_writeShift = (uint8_t)(m_writeShift << 1);
        if (locked) {
            m_pos = (m_pos + 1) % bits;
            auto& t = track(m_halfTrack);
            if (!t.empty()) writeCell(t);
        }
        m_readShift = 0;
        m_sync = false;
        if (++m_bitCount < 8) continue;
        m_bitCount = 0;
        m_writeShift = m_via2A->out;
        byteReady();
    }
}

// The head puts the bit it writes into the cell under it
void Drive1541::writeCell(std::vector<uint8_t>& t) {
    if (m_writeProtect) return;
    uint8_t& cell = t[m_pos >> 3];
    const uint8_t mask = (uint8_t)(0x80 >> (m_pos & 7));
    cell = m_writeFlux ? (uint8_t)(cell | mask) : (uint8_t)(cell & ~mask);
    m_dirty[(size_t)(m_side * 84 + m_halfTrack)] = true;
}

// Ten 1 bits in a row are a SYNC, and restart the byte; a byte is ready
// every 8 bits after one
void Drive1541::readBit(int bit) {
    m_readShift = (uint16_t)(((m_readShift << 1) | bit) & 0x3FF);
    if (m_readShift == 0x3FF) { m_sync = true; m_bitCount = 0; return; }
    m_sync = false;
    if (++m_bitCount < 8) return;
    m_bitCount = 0;
    m_readByte = (uint8_t)m_readShift;
    byteReady();
}

// Byte ready: VIA2 CA1, the 1571's latch, and V through SO while CA2 enables it
void Drive1541::byteReady() {
    if (ISignalLine* ca1 = m_via2->getSignalLine("ca1")) { ca1->set(false); ca1->set(true); }
    m_byteReady = true;
    if (m_soe.level) m_cpu->setOverflow();
}

// ---------------------------------------------------------------------------
// Images
// ---------------------------------------------------------------------------

bool Drive1541::mountDisk(int unit, const std::string& path) {
    if (unit != m_unit) return false;
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;   // images only, no folders
    const std::string ext = diskfile::imageExt(path);
    if (!takesImage(m_model, ext)) return false;
    std::vector<uint8_t> data;
    if (!diskfile::read(path, data)) return false;
    ejectDisk(unit);
    bool protect = false;
    const bool mfm = ext == "img" || ext == "dmk";
    if (ext == "d81" ? !mountD81(data) : ext == "imd" ? !mountImd(path) : mfm ? !mountMfm(ext, data)
                     : !mountGcr(ext, data, protect)) {
        m_tracks.assign(168, {});
        m_kind = Image::None;
        return false;
    }
    m_path = path;
    m_writeProtect = protect || !diskfile::writable(path);
    m_wd->setWriteProtect(0, m_writeProtect);
    m_diskChanged = true;
    loadTrack();
    return true;
}

bool Drive1541::mountD81(std::vector<uint8_t>& data) {
    std::string err;
    auto disk = FloppyDisk::fromBytes(data, FloppyFormat::D81, &err);
    if (!disk) return false;
    m_wd->insertDisk(0, std::move(disk));
    m_kind = Image::D81;
    return true;
}

// A 1571's MFM disk (#552): the WD1770 reads it; the GCR circuit sees no
// tracks (noise)
bool Drive1541::mountMfm(const std::string& ext, std::vector<uint8_t>& data) {
    std::string err;
    auto disk = FloppyDisk::fromBytes(data, ext == "dmk" ? FloppyFormat::DMK : FloppyFormat::IMG, &err);
    if (!disk) return false;
    m_tracks.assign(168, {});
    m_dirty.assign(168, false);
    m_wd->insertDisk(0, std::move(disk));
    m_wdCyl = -1;
    m_kind = Image::Mfm;
    return true;
}

// A 1571's IMD (ImageDisk): its tracks as written, sector IDs, sizes,
// density, deleted data marks and data errors kept; sectors the WD1770
// writes go back into it (a track it reformats keeps the IMD's layout)
bool Drive1541::mountImd(const std::string& path) {
    auto imd = std::make_unique<ImdDisk>();
    if (!imd->open(path)) return false;
    int cyls = 1, heads = 1;
    for (const auto& t : imd->tracks()) { cyls = std::max(cyls, t.cyl + 1); heads = std::max(heads, (t.head & 1) + 1); }
    if (cyls > FloppyDisk::MAX_CYLINDERS) return false;
    auto disk = std::make_unique<FloppyDisk>(std::max(cyls, 40), 2);
    for (const auto& t : imd->tracks()) {
        std::vector<FloppySectorSpec> specs;
        for (const auto& s : t.sectors) {
            FloppySectorSpec sp;
            sp.track = s.cyl; sp.side = s.head; sp.sector = s.id;
            int code = 0;
            while (code < 3 && (128 << code) < s.size) ++code;
            sp.sizeCode = (uint8_t)code;
            sp.dd = t.mode >= 3;
            sp.dam = (s.type == 3 || s.type == 4 || s.type == 7 || s.type == 8) ? 0xF8 : 0xFB;
            sp.badCrc = s.type == 0 || s.type >= 5;
            sp.data = s.data;
            specs.push_back(std::move(sp));
        }
        disk->formatTrack(t.cyl, t.head & 1, specs);
    }
    disk->clearDirty();
    m_tracks.assign(168, {});
    m_dirty.assign(168, false);
    m_wd->insertDisk(0, std::move(disk));
    m_imd = std::move(imd);
    m_wdCyl = -1;
    m_kind = Image::Mfm;
    return true;
}

bool Drive1541::mountGcr(const std::string& ext, std::vector<uint8_t>& data, bool& protect) {
    m_tracks.assign(168, {});
    m_dirty.assign(168, false);
    if (ext == "g64" || ext == "g71") {
        // "GCR-1541" (or "GCR-1571": side 0's 84 half-tracks, then side 1's),
        // version, half-track count, max track size, then the offset and
        // speed tables
        if (data.size() < 12) return false;
        const bool g71 = std::memcmp(data.data(), "GCR-1571", 8) == 0;
        if (!g71 && std::memcmp(data.data(), "GCR-1541", 8) != 0) return false;
        const int halves = std::min<int>(data[9], g71 ? 168 : 84);
        for (int h = 0; h < halves; ++h) {
            const size_t o = 12 + (size_t)h * 4;
            if (o + 4 > data.size()) break;
            const uint32_t off = data[o] | (data[o + 1] << 8) | (data[o + 2] << 16) | ((uint32_t)data[o + 3] << 24);
            if (!off || off + 2 > data.size()) continue;
            const size_t len = data[off] | (data[off + 1] << 8);
            if (off + 2 + len > data.size()) continue;
            m_tracks[(size_t)h].assign(data.begin() + off + 2, data.begin() + off + 2 + len);
        }
        m_kind = Image::Gcr;
    } else if (ext == "p64") {
        // Flux pulses, as bit cells at the track's density
        std::vector<std::vector<uint32_t>> pulses;
        if (!p64::readPulses(data, pulses, &protect)) return false;
        for (int h = 0; h < 84; ++h)
            if (!pulses[(size_t)h].empty())
                m_tracks[(size_t)h] = p64::toGcr(pulses[(size_t)h], (uint32_t)gcr::trackBytes(h / 2 + 1) * 8);
        m_kind = Image::Gcr;
    } else {
        // D64: 35 or 40 (or 42) tracks; D71: 35 on each side (side 1's
        // headers numbered 36-70); error bytes after the sectors if there
        int tracks = 0, sides = 1;
        size_t sectors = 0;
        if (ext == "d71") {
            sectors = 2 * 683;
            if (data.size() != sectors * 256 && data.size() != sectors * 257) return false;
            tracks = 35;
            sides = 2;
        } else {
            for (int t = 35; t <= 42; ++t) {
                size_t s = 0;
                for (int k = 1; k <= t; ++k) s += (size_t)gcr::sectorsOnTrack(k);
                if (data.size() == s * 256 || data.size() == s * 257) { tracks = t; sectors = s; break; }
            }
            if (!tracks) return false;
        }
        m_d64Tracks = tracks;
        m_d64Errors = data.size() == sectors * 257;
        const size_t bam = 357 * 256;                       // track 18 sector 0
        const uint8_t id1 = data[bam + 0xA2], id2 = data[bam + 0xA3];
        size_t at = 0, skew = 0;
        for (int side = 0; side < sides; ++side) {
            for (int t = 1; t <= tracks; ++t) {
                const int n = gcr::sectorsOnTrack(t);
                const uint8_t* err = m_d64Errors ? &data[sectors * 256 + at / 256] : nullptr;
                skew = gcr::trackSkew(t, skew);
                m_tracks[(size_t)(side * 84 + (t - 1) * 2)] =
                    gcr::encodeTrack(t, &data[at], id1, id2, err, skew, side * 35 + t);
                at += (size_t)n * 256;
            }
            // Tracks past the image's are unformatted ($55, as VICE's)
            for (int t = tracks + 1; t <= 42; ++t)
                m_tracks[(size_t)(side * 84 + (t - 1) * 2)].assign((size_t)gcr::trackBytes(t), 0x55);
        }
        m_image = std::move(data);
        m_kind = sides == 2 ? Image::D71 : Image::D64;
    }
    // Half-tracks with nothing on them have no flux: zeros (they can be written)
    for (int h = 0; h < 168; ++h)
        if (m_tracks[(size_t)h].empty()) m_tracks[(size_t)h].assign((size_t)gcr::trackBytes(h % 84 / 2 + 1), 0x00);
    return true;
}

void Drive1541::flushTrack() {
    // A changed track of a D64 or D71 decoded back into its sectors and the file
    if ((m_kind != Image::D64 && m_kind != Image::D71) || m_path.empty()) return;
    const int h = m_halfTrack;
    const size_t idx = (size_t)(m_side * 84 + h);
    if (!m_dirty[idx] || (h & 1)) return;
    m_dirty[idx] = false;
    const int track = h / 2 + 1;
    if (track > m_d64Tracks || (m_kind == Image::D64 && m_side)) return;
    const int logical = m_side * 35 + track;
    std::vector<uint8_t> out;
    std::vector<bool> found;
    gcr::decodeTrack(track, m_tracks[idx], out, found, logical);
    size_t at = 0;
    for (int k = 1; k < logical; ++k)
        at += (size_t)gcr::sectorsOnTrack(m_kind == Image::D71 ? (k - 1) % 35 + 1 : k) * 256;
    for (size_t s = 0; s < found.size(); ++s)
        if (found[s]) std::memcpy(&m_image[at + s * 256], &out[s * 256], 256);
    diskfile::patch(m_path, m_image, at, found.size() * 256);
}

void Drive1541::flushD81() {
    FloppyDisk* d = m_wd->disk(0);
    m_d81FlushAt = 0;
    if ((m_kind != Image::D81 && m_kind != Image::Mfm) || !d || !d->dirty() || m_path.empty()) return;
    if (m_imd) {
        // The sectors' data back into the IMD's, and the IMD to its file
        for (int c = 0; c < d->cylinders(); ++c)
            for (int h = 0; h < d->heads(); ++h)
                for (const FloppySector& s : d->scanTrack(c, h)) {
                    ImdDisk::Sector* is = m_imd->sector(c, h, s.sector);
                    if (!is || !s.hasData || !s.dataCrcOk) continue;
                    is->data.assign(s.data.begin(), s.data.begin() + std::min<size_t>(s.data.size(), is->size));
                    is->data.resize(is->size, 0);
                    if (is->type == 0 || is->type == 2) is->type = 1;
                }
        if (m_imd->save()) d->clearDirty();
        return;
    }
    const std::vector<uint8_t> bytes = d->toBytes(FloppyFormat::Auto);
    if (diskfile::patch(m_path, bytes, 0, bytes.size())) d->clearDirty();
}

void Drive1541::ejectDisk(int unit) {
    if (unit != m_unit) return;
    flushTrack();
    flushD81();
    if (FloppyDisk* d = m_wd->disk(0)) d->clearDirty();    // written above (or can't be)
    m_wd->removeDisk(0);
    m_tracks.assign(168, {});
    m_dirty.assign(168, false);
    m_image.clear();
    m_path.clear();
    m_imd.reset();
    m_kind = Image::None;
    m_diskChanged = true;
}

bool Drive1541::getDiskStatus(int unit, int& track, int& sector, bool& led) {
    if (unit != m_unit) return false;
    if (m_model == 1581) {
        track = m_wd->driveCylinder(0) + 1;
        sector = m_wd->sectorRegister();
        led = (m_ciaA->effective() & 0x40) != 0;
        return true;
    }
    track = m_side * 35 + m_halfTrack / 2 + 1;
    sector = 0;
    led = (m_via2B->effective() & 0x08) != 0;
    return true;
}

void Drive1541::getDeviceInfo(DeviceInfo& out) const {
    out.name = m_name;
    out.state.push_back({"Type", modelName(m_model) + " (true drive)"});
    out.state.push_back({"PC", std::to_string(m_cpu->pc())});
    out.state.push_back({"Clock", std::to_string(cpuMhz()) + " MHz"});
    if (m_model == 1581) {
        out.state.push_back({"Track", std::to_string(m_wd->driveCylinder(0) + 1)});
    } else {
        out.state.push_back({"Track", std::to_string(m_halfTrack / 2 + 1) + ((m_halfTrack & 1) ? ".5" : "")});
        if (m_model == 1571) out.state.push_back({"Side", std::to_string(m_side)});
    }
    out.state.push_back({"Disk", m_path.empty() ? "none" : m_path});
}
