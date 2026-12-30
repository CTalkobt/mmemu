#include "sid_file.h"
#include "libmem/main/ibus.h"
#include "libcore/main/icore.h"
#include "libcore/main/machine_desc.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/io_handler.h"
#include <sstream>
#include <iomanip>
#include <algorithm>

namespace psid {

namespace {

uint16_t be16(const std::vector<uint8_t>& d, size_t off) {
    return (uint16_t)((d[off] << 8) | d[off + 1]);
}

std::string str32(const std::vector<uint8_t>& d, size_t off) {
    std::string s;
    for (size_t i = 0; i < 32 && d[off + i]; ++i) s += (char)d[off + i];
    return s;
}

std::string hex4(uint16_t v) {
    std::ostringstream o;
    o << '$' << std::uppercase << std::hex << std::setw(4) << std::setfill('0') << v;
    return o.str();
}

constexpr int DRIVER_SIZE = 160;

// A header's extra SID address byte: $D000 | byte << 4, even, $D420-$D7E0
// or $DE00-$DFE0 (the PSID format's rule; anything else is none)
uint16_t sidAddrOf(uint8_t b) {
    if (b & 1) return 0;
    if ((b >= 0x42 && b <= 0x7E) || b >= 0xE0) return (uint16_t)(0xD000 | (b << 4));
    return 0;
}

bool overlaps(uint32_t a, uint32_t aLen, uint32_t b, uint32_t bLen) {
    return a < b + bLen && b < a + aLen;
}

}  // namespace

uint8_t bankFor(uint16_t addr) {
    if (addr < 0xA000) return 0x37;   // BASIC, KERNAL and I/O
    if (addr < 0xD000) return 0x36;   // KERNAL and I/O
    if (addr >= 0xE000) return 0x35;  // I/O only
    return 0x34;                      // RAM only
}

bool parse(const std::vector<uint8_t>& file, Info& info, std::string& err) {
    if (file.size() < 0x76) { err = "File too small for a PSID header."; return false; }
    info.magic.assign(reinterpret_cast<const char*>(file.data()), 4);
    if (info.magic != "PSID" && info.magic != "RSID") { err = "Not a PSID/RSID file."; return false; }
    info.version = be16(file, 0x04);
    info.sidAddr2 = info.sidAddr3 = 0;
    info.basic = false;
    info.clock = info.sidModel = 0;
    uint16_t dataOffset = be16(file, 0x06);
    info.loadAddr  = be16(file, 0x08);
    info.initAddr  = be16(file, 0x0A);
    info.playAddr  = be16(file, 0x0C);
    info.songs     = std::max(1, (int)be16(file, 0x0E));
    info.startSong = std::max(1, (int)be16(file, 0x10));
    uint32_t speed = ((uint32_t)be16(file, 0x12) << 16) | be16(file, 0x14);
    info.title    = str32(file, 0x16);
    info.author   = str32(file, 0x36);
    info.released = str32(file, 0x56);
    if (info.version >= 2 && file.size() >= 0x78) {
        uint16_t flags = be16(file, 0x76);
        info.clock    = (flags >> 2) & 3;
        info.sidModel = (flags >> 4) & 3;
        info.basic    = info.magic == "RSID" && (flags & 0x02);
    }
    if (info.version >= 3 && file.size() >= 0x7C) info.sidAddr2 = sidAddrOf(file[0x7A]);
    if (info.version >= 4 && file.size() >= 0x7C) info.sidAddr3 = sidAddrOf(file[0x7B]);
    if (info.sidAddr3 == info.sidAddr2) info.sidAddr3 = 0;
    if (dataOffset >= file.size()) { err = "No data after the header."; return false; }
    size_t data = dataOffset, len = file.size() - dataOffset;
    if (info.loadAddr == 0) {        // load address in the first two data bytes
        if (len < 2) { err = "No load address."; return false; }
        info.loadAddr = (uint16_t)(file[data] | (file[data + 1] << 8));
        len -= 2;
    }
    if ((uint32_t)info.loadAddr + len > 0x10000) { err = "Data runs past $FFFF."; return false; }
    info.dataLen = (uint32_t)len;
    if (info.initAddr == 0) info.initAddr = info.loadAddr;
    // Speed bit per song (songs past 32 use bit 31); RSID tunes time themselves
    info.ciaSpeed = info.magic == "RSID" || ((speed >> std::min(info.startSong - 1, 31)) & 1);
    return true;
}

bool load(const std::vector<uint8_t>& file, int subtune, IBus* bus, ICore* cpu,
          Info& info, std::string& err) {
    if (!parse(file, info, err)) return false;
    if (!bus || !cpu) { err = "No machine."; return false; }
    info.subtune = subtune < 1 ? info.startSong : std::min(subtune, info.songs);
    uint32_t speed = ((uint32_t)be16(file, 0x12) << 16) | be16(file, 0x14);
    info.ciaSpeed = info.magic == "RSID" || ((speed >> std::min(info.subtune - 1, 31)) & 1);

    // The data, into RAM wherever it goes: $01 = $34 (all RAM) through the
    // CPU's port while it is copied
    IBus* port = cpu->getDataBus() ? cpu->getDataBus() : bus;
    const uint8_t ddr = port->read8(0), bank = port->read8(1);
    port->write8(0, 0x2F);
    port->write8(1, 0x34);
    size_t data = be16(file, 0x06) + (be16(file, 0x08) == 0 ? 2 : 0);
    for (uint32_t i = 0; i < info.dataLen; ++i)
        port->write8(info.loadAddr + i, file[data + i]);
    port->write8(1, bank);
    port->write8(0, ddr);
    const uint8_t song = (uint8_t)(info.subtune - 1);
    for (uint16_t a : {780, 781, 782}) bus->write8(a, song);     // A, X, Y for BASIC (VICE)
    bus->write8(0x02A6, 1);                                      // PAL

    // Free RAM for the driver, always visible whatever $01 is
    uint16_t at = 0;
    for (uint16_t cand : {0x0334, 0x0200})
        if (!overlaps(cand, DRIVER_SIZE, info.loadAddr, info.dataLen)) { at = cand; break; }
    for (uint32_t cand = 0xC000; !at && cand < 0xD000; cand += DRIVER_SIZE)
        if (!overlaps(cand, DRIVER_SIZE, info.loadAddr, info.dataLen)) at = (uint16_t)cand;
    for (uint32_t cand = 0x1000; !at && cand < 0xA000; cand += DRIVER_SIZE)
        if (!overlaps(cand, DRIVER_SIZE, info.loadAddr, info.dataLen)) at = (uint16_t)cand;
    if (!at) { err = "No free memory for the play driver."; return false; }
    info.driverAddr = at;

    std::vector<uint8_t> d;
    auto emit = [&](std::initializer_list<int> bytes) { for (int b : bytes) d.push_back((uint8_t)b); };

    auto setTimer = [&](uint16_t latch) {
        emit({0xA9, latch & 0xFF, 0x8D, 0x04, 0xDC,      // LDA #lo  STA $DC04
              0xA9, latch >> 8,   0x8D, 0x05, 0xDC});    // LDA #hi  STA $DC05
    };
    if (info.magic == "RSID") {
        // VICE psiddrv.a65 (cold, ciainit, doinit) for a tune with no play
        // address, as every RSID is
        const uint16_t end = (uint16_t)(info.loadAddr + info.dataLen - 1);
        const uint8_t map = (info.initAddr >> 8) >= 0xE0 ? 0x35 : (info.initAddr >> 8) >= 0xD0 ? 0x34
                          : (end >> 8) >= 0xA0 ? 0x36 : 0x37;
        emit({0x78,                                      // SEI
              0xA9, 0x00, 0x8D, 0x1A, 0xD0,              // LDA #0   STA $D01A: VIC IRQs off
              0xAD, 0x19, 0xD0, 0x8D, 0x19, 0xD0,        // LDA $D019 STA $D019
              0xA9, 0x7F, 0x8D, 0x0D, 0xDC, 0x8D, 0x0D, 0xDD,   // LDA #$7F STA $DC0D STA $DD0D
              0xAD, 0x0D, 0xDC, 0xAD, 0x0D, 0xDD});      // LDA $DC0D LDA $DD0D
        const uint16_t vectors = (uint16_t)(at + DRIVER_SIZE - 19);  // the handlers, at the driver's end
        if (info.loadAddr >= 0x031A) {
            // $0314 IRQ, $0316 BRK, $0318 NMI: acknowledge and return (irqjob, irqexit, nmijob)
            const uint16_t irq = vectors, brk = (uint16_t)(vectors + 9), nmi = (uint16_t)(vectors + 15);
            emit({0xA9, irq & 0xFF, 0x8D, 0x14, 0x03, 0xA9, irq >> 8, 0x8D, 0x15, 0x03,
                  0xA9, brk & 0xFF, 0x8D, 0x16, 0x03, 0xA9, brk >> 8, 0x8D, 0x17, 0x03,
                  0xA9, nmi & 0xFF, 0x8D, 0x18, 0x03, 0xA9, nmi >> 8, 0x8D, 0x19, 0x03});
        }
        emit({0xA9, 0x1B, 0x8D, 0x11, 0xD0,              // LDA #$1B STA $D011
              0xA9, 0x00, 0x8D, 0x12, 0xD0});            // LDA #0   STA $D012
        setTimer(CIA_DEFAULT_LATCH);                     // 60 Hz (PAL)
        emit({0xA9, 0x81, 0x8D, 0x0D, 0xDC,              // LDA #$81 STA $DC0D: timer A IRQ on
              0xA9, 0x01, 0x8D, 0x0E, 0xDC,              // LDA #$01 STA $DC0E: run
              0xA9, 0x2F, 0x85, 0x00,                    // LDA #$2F STA $00
              0xA9, map, 0x85, 0x01,                     // LDA #map STA $01
              0xA9, song, 0xAA, 0xA8,                    // LDA #song TAX TAY
              0x20, info.initAddr & 0xFF, info.initAddr >> 8});   // JSR init
        uint16_t self = (uint16_t)(at + d.size() + 1);
        emit({0x58, 0x4C, self & 0xFF, self >> 8});      // CLI; JMP *
        if (d.size() > (size_t)DRIVER_SIZE - 19) { err = "RSID driver too long."; return false; }
        d.resize((size_t)DRIVER_SIZE - 19, 0xEA);
        emit({0xAD, 0x19, 0xD0, 0x8D, 0x19, 0xD0,        // irq: LDA $D019 STA $D019
              0xAD, 0x0D, 0xDC,                          //      LDA $DC0D
              0x68, 0xA8, 0x68, 0xAA, 0x68, 0x40,        // brk: PLA TAY PLA TAX PLA RTI
              0x2C, 0x0D, 0xDD, 0x40});                  // nmi: BIT $DD0D RTI
        // (the irq handler runs on into the brk exit)
        for (size_t i = 0; i < d.size(); ++i) bus->write8(at + (uint32_t)i, d[i]);
        cpu->setPc(at);
        return true;
    }
    emit({0x78,                                          // SEI
          0xA9, 0x7F, 0x8D, 0x0D, 0xDC,                  // LDA #$7F STA $DC0D: CIA 1 IRQs off
          0xAD, 0x0D, 0xDC});                            // LDA $DC0D (acknowledge)
    if (info.ciaSpeed) setTimer(CIA_DEFAULT_LATCH);      // init may set its own
    emit({0xA9, bankFor(info.initAddr), 0x85, 0x01,      // LDA #bank STA $01
          0xA9, info.subtune - 1,                        // LDA #song
          0x20, info.initAddr & 0xFF, info.initAddr >> 8});  // JSR init
    if (info.playAddr == 0) {
        // The tune drives itself from its own interrupt handler
        uint16_t self = (uint16_t)(at + d.size() + 1);
        emit({0x58, 0x4C, self & 0xFF, self >> 8});      // CLI; JMP *
    } else {
        if (!info.ciaSpeed) setTimer(PAL_FRAME_LATCH);   // one frame, whatever init did
        emit({0xA9, 0x11, 0x8D, 0x0E, 0xDC});            // LDA #$11 STA $DC0E: run, continuous
        uint16_t loop = (uint16_t)(at + d.size());
        emit({0xAD, 0x0D, 0xDC,                          // loop: LDA $DC0D
              0x29, 0x01,                                //       AND #$01 (timer A underflow)
              0xF0, 0xF9,                                //       BEQ loop
              0xA9, bankFor(info.playAddr), 0x85, 0x01,  //       LDA #bank STA $01
              0x20, info.playAddr & 0xFF, info.playAddr >> 8,   // JSR play
              0x4C, loop & 0xFF, loop >> 8});            //       JMP loop
    }
    for (size_t i = 0; i < d.size(); ++i) bus->write8(at + (uint32_t)i, d[i]);
    cpu->setPc(at);
    return true;
}

std::string fitSids(MachineDescriptor& m, const Info& info) {
    if (!info.sidAddr2) return "";
    std::string notes;
    const uint16_t want[2] = {info.sidAddr2, info.sidAddr3};
    auto addr = [](uint16_t a) { return hex4(a); };
    if (auto* slot2 = m.expansionSlot("sid2")) {
        // The C64: a second (and third) 6581 at the tune's addresses
        const char* names[2] = {"sid2", "sid3"};
        for (int i = 0; i < 2; ++i) {
            if (!want[i]) continue;
            auto* slot = i == 0 ? slot2 : m.expansionSlot(names[i]);
            std::string err;
            if (!slot) notes += std::string("No ") + names[i] + " slot: the SID at " + addr(want[i]) + " plays nowhere.\n";
            else if (!slot->install("sid", addr(want[i]), err))
                notes += std::string(names[i]) + ": " + err + "\n";
            else notes += std::string("Fitted ") + names[i] + " at " + addr(want[i]) + ".\n";
        }
        return notes;
    }
    IOHandler* sid = m.ioRegistry ? m.ioRegistry->findHandler("SID") : nullptr;
    std::string err;
    if (sid && sid->setOption("ultisid2Addr", addr(want[0]), err)) {
        // The C64 Ultimate: UltiSID 2 for the second, socket 1 for the third
        notes += "UltiSID 2 at " + addr(want[0]) + ".\n";
        if (want[1]) {
            const std::string model = info.sidModel == 2 ? "8580" : "6581";
            if (sid->setOption("socket1", model, err) && sid->setOption("socket1Addr", addr(want[1]), err))
                notes += "Socket 1 (" + model + ") at " + addr(want[1]) + ".\n";
            else notes += "Socket 1: " + err + "\n";
        }
        return notes;
    }
    return "This machine has one SID: the tune's SIDs at " + addr(want[0]) +
           (want[1] ? " and " + addr(want[1]) : std::string()) + " play nowhere.\n";
}

bool start(const std::vector<uint8_t>& file, int subtune, MachineDescriptor& m, IBus* bus, ICore* cpu,
           Info& info, std::string& notes, std::string& err) {
    if (!parse(file, info, err)) return false;
    if (!bus || !cpu) { err = "No machine."; return false; }
    notes = fitSids(m, info);
    if (info.magic == "RSID" && m.atReadyPrompt) {
        // The KERNAL's environment: reset and boot to READY (as VICE resets
        // for a tune; READY may still be on the screen under another tune)
        if (m.onReset) m.onReset(m);
        uint64_t steps = 0;
        auto run = [&]() {
            for (int i = 0; i < 1024; ++i, ++steps) {
                if (m.schedulerStep) m.schedulerStep(m);
                else cpu->step();
            }
        };
        // The old READY stays in RAM until the KERNAL clears the screen
        while (m.atReadyPrompt() && steps < 20000000) run();
        while (!m.atReadyPrompt() && steps < 50000000) run();
        if (!m.atReadyPrompt()) { err = "The machine didn't reach READY for the RSID."; return false; }
        notes += "Booted to READY for the RSID.\n";
    }
    if (!info.basic) return load(file, subtune, bus, cpu, info, err);
    // A BASIC RSID: in as LOAD would put it, the song at 780, then RUN
    // (VICE psid_basic_rsid_to_autostart)
    info.subtune = subtune < 1 ? info.startSong : std::min(subtune, info.songs);
    if (!m.injectPrg) { err = "This machine can't take a BASIC program."; return false; }
    const size_t data = be16(file, 0x06) + (be16(file, 0x08) == 0 ? 2 : 0);
    std::vector<uint8_t> prg = {(uint8_t)info.loadAddr, (uint8_t)(info.loadAddr >> 8)};
    prg.insert(prg.end(), file.begin() + (long)data, file.begin() + (long)(data + info.dataLen));
    bool basicProgram = false;
    if (!m.injectPrg(prg, &basicProgram, err)) return false;
    const uint8_t song = (uint8_t)(info.subtune - 1);
    for (uint16_t a : {780, 781, 782}) bus->write8(a, song);
    bus->write8(0x02A6, 1);
    static const uint8_t RUN[] = {'R', 'U', 'N', 13};
    for (int i = 0; i < 4; ++i) bus->write8(0x0277 + (uint32_t)i, RUN[i]);   // the keyboard buffer
    bus->write8(0xC6, 4);
    info.driverAddr = 0;
    notes += "BASIC tune: typed RUN.\n";
    return true;
}

std::string describe(const Info& info) {
    std::ostringstream o;
    o << info.magic << " v" << info.version << ": " << info.title << " by " << info.author;
    if (!info.released.empty()) o << " (" << info.released << ")";
    o << "\nSongs: " << info.songs << ", playing subtune " << info.subtune
      << "\nLoad: " << hex4(info.loadAddr) << "-" << hex4((uint16_t)(info.loadAddr + info.dataLen - 1))
      << ", Init: " << hex4(info.initAddr) << ", Play: " << hex4(info.playAddr)
      << "\nTiming: " << (info.playAddr == 0 ? "the tune's own interrupt handler"
                          : info.ciaSpeed ? "CIA 1 timer (the tune's rate, 60 Hz default)"
                                          : "50 Hz (one PAL frame)");
    if (info.sidModel == 1) o << ", SID 6581";
    else if (info.sidModel == 2) o << ", SID 8580";
    if (info.sidAddr2) o << "\nSIDs: $D400, " << hex4(info.sidAddr2) << (info.sidAddr3 ? ", " + hex4(info.sidAddr3) : std::string());
    if (info.basic) o << "\nA BASIC program, RUN; run the machine to play.";
    else o << "\nPlay driver installed at " << hex4(info.driverAddr) << "; run the machine to play.";
    return o.str();
}

}  // namespace psid
