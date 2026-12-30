#include "plugins/devices/iec_drive/main/iec_drive.h"
#include "plugins/devices/drive1541/main/drive1541.h"
#include "plugins/devices/wd17xx/main/floppy_disk.h"
#include "test_harness.h"
#include "libcore/main/machine_desc.h"
#include "libcore/main/machines/machine_registry.h"
#include "libcore/main/core_registry.h"
#include "libcore/main/json_machine_loader.h"
#include "libcore/main/image_loader.h"
#include "plugins/cbm-loader/main/cbm_cart_handler.h"
#include "plugins/cbm-loader/main/crt_parser.h"
#include "libdebug/main/gfx_view.h"
#include "libdebug/main/sid_file.h"
#include "libdevices/main/device_registry.h"
#include "libdevices/main/ivideo_output.h"
#include "libmem/main/memory_bus.h"
#include "libdevices/main/ieee488.h"
#include "cpu6502.h"
#include "cpu6510.h"
#include "pia6520.h"
#include "via6522.h"
#include "crtc6545.h"
#include "pet_video.h"
#include "vic2.h"
#include "vic6560.h"
#include "c64_pla.h"
#include "cia6526.h"
#include "sid6581.h"
#include "kbd_c64.h"
#include "kbd_vic20.h"
#include "keyboard_matrix_pet.h"
#include "plugins/devices/datasette/main/datasette.h"
#include "plugins/devices/reu/main/reu.h"
#include "plugins/devices/georam/main/georam.h"
#include "plugins/devices/u64_turbo/main/u64_turbo.h"
#include "plugins/devices/u64_cmdif/main/u64_cmdif.h"
#include "plugins/devices/u64_sids/main/u64_sids.h"
#include "plugins/devices/acia6551/main/acia6551.h"
#include "plugins/devices/mouse1351/main/mouse1351.h"
#include "plugins/devices/paddles/main/paddles.h"
#include "libdevices/main/debug_cart.h"
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cerrno>
#include <unistd.h>
#include <sys/stat.h>
#include <string>
#include <cstring>

// Minimal keyboard wrapper for PET tests
struct KbdPetBootTestWrapper : public IOHandler, public IKeyboardMatrix {
    explicit KbdPetBootTestWrapper(PetKeyboardMatrix::Layout l) : m_kbd(l) {}
    const char* name()     const override { return "kbd_pet"; }
    uint32_t    baseAddr() const override { return 0; }
    uint32_t    addrMask() const override { return 0; }
    bool ioRead(IBus*, uint32_t, uint8_t*) override { return false; }
    bool ioWrite(IBus*, uint32_t, uint8_t)  override { return false; }
    void reset() override {}
    void tick(uint64_t) override {}
    void keyDown(int, int) override {}
    void keyUp(int, int)   override {}
    void clearKeys() override {}
    bool pressKeyByName(const std::string& n, bool d) override {
        if (!m_kbd.hasKey(n)) return false;
        if (d) m_kbd.keyDown(n); else m_kbd.keyUp(n); return true;
    }
    void enqueueText(const std::string&) override {}
    IPortDevice* getPort(int i) override { (void)i; return &m_kbd; }
    PetKeyboardMatrix m_kbd;
};

static bool s_bootTestRegistriesReady = false;
static void ensureBootTestRegistriesReady() {
    if (s_bootTestRegistriesReady) return;
    s_bootTestRegistriesReady = true;

    // Cores
    CoreRegistry::instance().registerCore("6502", "NMOS", "open",
        []() -> ICore* { return new MOS6502(); });
    CoreRegistry::instance().registerCore("6510", "MOS6510", "open",
        []() -> ICore* { return new MOS6510(); });

    // PET Devices
    DeviceRegistry::instance().registerDevice("6520",
        []() -> IOHandler* { return new PIA6520(); });
    DeviceRegistry::instance().registerDevice("6522",
        []() -> IOHandler* { return new VIA6522("VIA", 0); });
    DeviceRegistry::instance().registerDevice("6545",
        []() -> IOHandler* { return new CRTC6545(); });
    DeviceRegistry::instance().registerDevice("pet_video_2001",
        []() -> IOHandler* { return new PetVideo(PetVideo::Model::PET_2001); });
    DeviceRegistry::instance().registerDevice("pet_video_4000",
        []() -> IOHandler* { return new PetVideo(PetVideo::Model::PET_4000); });
    DeviceRegistry::instance().registerDevice("pet_video_8000",
        []() -> IOHandler* { return new PetVideo(PetVideo::Model::PET_8000); });
    DeviceRegistry::instance().registerDevice("kbd_pet_graphics",
        []() -> IOHandler* {
            return new KbdPetBootTestWrapper(PetKeyboardMatrix::Layout::GRAPHICS);
        });
    DeviceRegistry::instance().registerDevice("kbd_pet_business",
        []() -> IOHandler* {
            return new KbdPetBootTestWrapper(PetKeyboardMatrix::Layout::BUSINESS);
        });
    DeviceRegistry::instance().registerDevice("ieee488",
        []() -> IOHandler* { return new SimpleIEEE488Bus(); });

    // C64 Devices
    DeviceRegistry::instance().registerDevice("c64_pla",
        []() -> IOHandler* { return new C64PLA(); });
    DeviceRegistry::instance().registerDevice("6567",
        []() -> IOHandler* { return new VIC2("VIC-II", 0xD000); });
    DeviceRegistry::instance().registerDevice("6581",
        []() -> IOHandler* { return new SID6581("SID", 0xD400); });
    DeviceRegistry::instance().registerDevice("6526",
        []() -> IOHandler* { return new CIA6526("CIA", 0); });
    DeviceRegistry::instance().registerDevice("kbd_c64",
        []() -> IOHandler* { return new KbdC64(); });

    DeviceRegistry::instance().registerDevice("swiftlink", []() -> IOHandler* {
        auto* a = new Acia6551(0xDE00); a->setMode(Acia6551::Mode::SwiftLink); return a; });
    DeviceRegistry::instance().registerDevice("turbo232", []() -> IOHandler* {
        auto* a = new Acia6551(0xDE00); a->setMode(Acia6551::Mode::Turbo232); return a; });
    DeviceRegistry::instance().registerDevice("mouse1351", []() -> IOHandler* { return new Mouse1351(); });
    DeviceRegistry::instance().registerDevice("paddles", []() -> IOHandler* { return new PaddlesDevice(); });
    DeviceRegistry::instance().registerDevice("georam",
        []() -> IOHandler* { return new GeoRam(); });
    DeviceRegistry::instance().registerDevice("u64_turbo",
        []() -> IOHandler* { return new U64Turbo(); });
    DeviceRegistry::instance().registerDevice("u64_sids",
        []() -> IOHandler* { return new U64Sids(); });
    DeviceRegistry::instance().registerDevice("u64_cmdif",
        []() -> IOHandler* { return new U64CommandInterface(); });
    DeviceRegistry::instance().registerDevice("reu",
        []() -> IOHandler* { return new Reu(); });
    DeviceRegistry::instance().registerDevice("datasette",
        []() -> IOHandler* { return new Datasette(); });
    DeviceRegistry::instance().registerDevice("iec_drive",        // the C64's drive 8
        []() -> IOHandler* { return new IecDrive(8); });

    // VIC-20 Devices
    DeviceRegistry::instance().registerDevice("6560",
        []() -> IOHandler* { return new VIC6560("VIC-I", 0x9000); });
    DeviceRegistry::instance().registerDevice("kbd_vic20",
        []() -> IOHandler* {
            class KbdVic20Wrapper : public IOHandler, public IKeyboardMatrix {
            public:
                KbdVic20Wrapper() { m_kbd = new KbdVic20(); }
                ~KbdVic20Wrapper() { delete m_kbd; }
                const char* name() const override { return "kbd_vic20"; }
                uint32_t baseAddr() const override { return 0; }
                uint32_t addrMask() const override { return 0; }
                bool ioRead(IBus*, uint32_t, uint8_t*) override { return false; }
                bool ioWrite(IBus*, uint32_t, uint8_t) override { return false; }
                void reset() override {}
                void tick(uint64_t) override {}
                void keyDown(int r, int c) override { m_kbd->keyDown(r, c); }
                void keyUp(int r, int c) override { m_kbd->keyUp(r, c); }
                void clearKeys() override { m_kbd->clearKeys(); }
                bool pressKeyByName(const std::string& n, bool d) override { return m_kbd->pressKeyByName(n, d); }
                void enqueueText(const std::string& text) override { m_kbd->enqueueText(text); }
                IPortDevice* getPort(int i) override { return m_kbd->getPort(i); }
            private:
                KbdVic20* m_kbd;
            };
            return new KbdVic20Wrapper();
        });

    // Load JSONs
    JsonMachineLoader().loadFile("machines/pet.json");
    JsonMachineLoader().loadFile("machines/c64.json");
    JsonMachineLoader().loadFile("machines/vic20.json");
}

static void ensureRegistriesAndLoad() {
    ensureBootTestRegistriesReady();
}

/**
 * Generic machine boot verification.
 * Replicates the logic of loading a machine, resetting it, and running
 * for a specific number of cycles, then checking for video output.
 */
static void verifyMachineBoot(const std::string& machineId, uint64_t cyclesToRun) {
    ensureRegistriesAndLoad();
    
    auto* desc = MachineRegistry::instance().createMachine(machineId);
    ASSERT(desc != nullptr);
    ASSERT(desc->ioRegistry != nullptr);
    ASSERT(desc->schedulerStep != nullptr);
    ASSERT(desc->onReset != nullptr);

    // Initial reset
    desc->onReset(*desc);

    // Run scheduler
    uint64_t cyclesDone = 0;
    while (cyclesDone < cyclesToRun) {
        cyclesDone += desc->schedulerStep(*desc);
    }

    // Find Video Output
    IVideoOutput* video = nullptr;
    IOHandler* videoHandler = nullptr;
    std::vector<IOHandler*> handlers;
    desc->ioRegistry->enumerate(handlers);
    for (auto* h : handlers) {
        if (dynamic_cast<IVideoOutput*>(h)) {
            video = dynamic_cast<IVideoOutput*>(h);
            videoHandler = h;
            break;
        }
    }
    
    ASSERT(video != nullptr);

    // Diagnostic: check if Char ROM is null (using peek8 won't work, we need internal access or rely on rendering)
    // We can't easily check m_charRom from here without making it public or adding an accessor.
    // However, if we suspect it's null, we'll see it in the behavior.
    
    auto dims = video->getDimensions();
    ASSERT(dims.width > 0 && dims.height > 0);
    
    std::vector<uint32_t> frame(dims.width * dims.height);
    video->renderFrame(frame.data());
    
    // Verify frame is not just border + background (requires at least 3 unique colors if border exists)
    // or not just a solid block (requires 2 unique colors if no border).
    std::vector<uint32_t> uniqueColors;
    for (uint32_t p : frame) {
        bool found = false;
        for (uint32_t c : uniqueColors) {
            if (c == p) { found = true; break; }
        }
        if (!found) {
            uniqueColors.push_back(p);
            if (uniqueColors.size() > 3) break; // Optimization: we found enough
        }
    }
    
    bool hasBorder = (dims.displayWidth < dims.width) || (dims.displayHeight < dims.height);
    bool foundContent = false;
    
    // Check interior display area for unique colors
    std::vector<uint32_t> interiorColors;
    int yStart = 40; // Start near top of display area
    int yEnd   = dims.height - 40;
    for (int y = yStart; y < yEnd; y += 2) {
        for (int x = 40; x < (int)dims.width - 40; x += 2) {
            uint32_t p = frame[y * dims.width + x];
            bool found = false;
            for (uint32_t c : interiorColors) { if (c == p) { found = true; break; } }
            if (!found) {
                interiorColors.push_back(p);
                if (interiorColors.size() >= 2) break;
            }
        }
        if (interiorColors.size() >= 2) break;
    }

    if (hasBorder) {
        // C64: Interior should have at least 2 colors (BG + Text)
        foundContent = (interiorColors.size() >= 2);
    } else {
        // PET: Full frame should have at least 2 colors (BG + Text)
        foundContent = (uniqueColors.size() >= 2);
    }
    
    if (!foundContent) {
        fprintf(stderr, "Boot verification failed for %s: unique colors in center: ", machineId.c_str());
        for (uint32_t c : interiorColors) fprintf(stderr, "%08X ", c);
        fprintf(stderr, " (total unique in frame %zu) after %lu cycles.\n", uniqueColors.size(), cyclesDone);
        
        // Dump some CPU state
        if (!desc->cpus.empty()) {
            ICore* cpu = desc->cpus[0].cpu;
            fprintf(stderr, "CPU PC: $%04X, Cycles: %lu\n", cpu->pc(), cpu->cycles());
        }
        // Dump VRAM snippet
        if (machineId == "c64") {
            fprintf(stderr, "VRAM at $0400: \n");
            for (int r=0; r<4; ++r) {
                fprintf(stderr, "  %04X: ", 0x0400 + r*32);
                for (int i=0; i<32; ++i) fprintf(stderr, "%02X ", desc->buses[0].bus->peek8(0x0400 + r*32 + i));
                fprintf(stderr, "\n");
            }
            fprintf(stderr, "Color RAM at $D800: \n");
            for (int r=0; r<2; ++r) {
                fprintf(stderr, "  %04X: ", 0xD800 + r*32);
                for (int i=0; i<32; ++i) fprintf(stderr, "%02X ", desc->buses[0].bus->peek8(0xD800 + r*32 + i));
                fprintf(stderr, "\n");
            }
        } else if (machineId.find("vic20") != std::string::npos) {
            fprintf(stderr, "VRAM at $1E00: \n");
            for (int r=0; r<4; ++r) {
                fprintf(stderr, "  %04X: ", 0x1E00 + r*22);
                for (int i=0; i<22; ++i) fprintf(stderr, "%02X ", desc->buses[0].bus->peek8(0x1E00 + r*22 + i));
                fprintf(stderr, "\n");
            }
        } else {
            fprintf(stderr, "VRAM at $8000: ");
            for (int i=0; i<16; ++i) fprintf(stderr, "%02X ", desc->buses[0].bus->peek8(0x8000+i));
            fprintf(stderr, "\n");
        }
    }
    ASSERT(foundContent);

    delete desc;
}

TEST_CASE(pet2001_boot_screen) {
    // 5 seconds @ 1MHz should be more than enough for PET boot
    verifyMachineBoot("pet2001", 5000000);
}

TEST_CASE(vic20_boot_screen) {
    // 5 seconds is ample for VIC-20 boot
    verifyMachineBoot("vic20", 5000000);
}

TEST_CASE(c64_boot_screen) {
    // 10 seconds is ample for C64 Kernal to initialize and display message
    verifyMachineBoot("c64", 10000000);
}

TEST_CASE(c64u_boot_screen) {
    verifyMachineBoot("c64u", 10000000);
}

// The C64U's SIDs (#425): its SID device answers $D400-$D7FF; a CPU write
// reaches both UltiSIDs, and an UltiSID moved to $DE00 is reached there
TEST_CASE(c64u_sids_on_the_bus) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64u");
    ASSERT(desc != nullptr);
    U64Sids* sids = nullptr;
    std::vector<IOHandler*> hs;
    desc->ioRegistry->enumerate(hs);
    for (auto* h : hs) if ((sids = dynamic_cast<U64Sids*>(h))) break;
    ASSERT(sids != nullptr);
    desc->onReset(*desc);
    for (int i = 0; i < 200000; ++i) desc->schedulerStep(*desc);
    IBus* bus = desc->buses[0].bus;
    auto vol = [](SID6581& s) {
        DeviceInfo i; s.getDeviceInfo(i);
        for (auto& r : i.registers) if (r.offset == 0x18) return (int)r.value;
        return -1;
    };
    bus->write8(0xD718, 0x07);                      // a mirror of $D418
    EXPECT_EQ(vol(sids->engine(2, 0)), 0x07);
    EXPECT_EQ(vol(sids->engine(3, 0)), 0x07);
    std::string err;
    EXPECT_TRUE(sids->setOption("ultisid2Addr", "$DE00", err));
    bus->write8(0xDE18, 0x0A);
    EXPECT_EQ(vol(sids->engine(3, 0)), 0x0A);
    EXPECT_EQ(vol(sids->engine(2, 0)), 0x07);
    bus->write8(0xD418, 0x05);
    EXPECT_EQ(vol(sids->engine(3, 0)), 0x0A);
    // The CIAs and colour RAM behind it still answer
    bus->write8(0xD800, 0x03);
    EXPECT_EQ(bus->read8(0xD800) & 0x0F, 0x03);
    delete desc;
}

// The C64U's RAM Expansion Unit setting (#425): the REU and GeoRAM fitted
// as the Ultimate's (registers at $DF00-$DF1F only; GeoRAM from 128K to 16M)
TEST_CASE(c64u_ram_expansion) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64u");
    ASSERT(desc != nullptr);
    auto* slot = desc->expansionSlot("port");
    ASSERT(slot != nullptr);
    std::string err;
    ASSERT(slot->install("reu", "", err));
    EXPECT_TRUE(slot->info().find("2 MB") != std::string::npos);
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    bus->write8(0xDF02, 0x34);
    bus->write8(0xDF22, 0x77);                      // a Commodore REU's mirror; not the Ultimate's
    EXPECT_EQ(bus->read8(0xDF02), 0x34);
    ASSERT(slot->install("georam", "16M", err));
    EXPECT_TRUE(slot->info().find("16 MB") != std::string::npos);
    ASSERT(slot->install("georam", "128K", err));
    delete desc;
    // The C64's own slot keeps the Commodore units
    desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    EXPECT_TRUE(!desc->expansionSlot("port")->install("georam", "128K", err));
    ASSERT(desc->expansionSlot("port")->install("reu", "512K", err));
    desc->onReset(*desc);
    bus = desc->buses[0].bus;
    bus->write8(0xDF22, 0x77);
    EXPECT_EQ(bus->read8(0xDF02), 0x77);
    delete desc;
}

// The C64U's command interface (#425): off as the firmware starts it; on,
// it answers on the CPU's bus beside a fitted REU, and the DOS reaches it
TEST_CASE(c64u_command_interface) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64u");
    ASSERT(desc != nullptr);
    U64CommandInterface* uci = nullptr;
    std::vector<IOHandler*> hs;
    desc->ioRegistry->enumerate(hs);
    for (auto* h : hs) if ((uci = dynamic_cast<U64CommandInterface*>(h))) break;
    ASSERT(uci != nullptr);
    EXPECT_TRUE(!uci->enabled());
    std::string err;
    ASSERT(desc->expansionSlot("port")->install("reu", "1M", err));
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    EXPECT_TRUE(uci->setOption("enabled", "on", err));
    EXPECT_EQ(bus->read8(0xDF1D), 0xC9);
    for (uint8_t b : {0x01, 0x01}) bus->write8(0xDF1D, b);     // DOS identify
    bus->write8(0xDF1C, 0x01);
    std::string reply;
    while (bus->read8(0xDF1C) & 0x80) reply += (char)bus->read8(0xDF1E);
    EXPECT_EQ(reply, std::string("ULTIMATE-II DOS V1.2"));
    bus->write8(0xDF1C, 0x02);
    EXPECT_EQ(bus->read8(0xDF1C), 0x00);
    EXPECT_EQ(bus->read8(0xDF02), 0x00);                        // the REU still answers below
    EXPECT_TRUE(uci->host().reuRam && uci->host().reuRam() && uci->host().reuRam()->size() == (1u << 20));
    ASSERT(desc->expansionSlot("port")->install("", "", err));
    EXPECT_TRUE(uci->host().reuRam() == nullptr);               // removed: unlinked
    delete desc;
}

// The C64 Ultimate's turbo (#425): the CPU runs N cycles per phi cycle, the
// devices (and pacing) keep the phi clock; bad lines stall it only when on
TEST_CASE(c64u_turbo_runs_the_cpu_faster) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64u");
    ASSERT(desc != nullptr);
    U64Turbo* turbo = nullptr;
    std::vector<IOHandler*> hs;
    desc->ioRegistry->enumerate(hs);
    for (auto* h : hs) if ((turbo = dynamic_cast<U64Turbo*>(h))) break;
    ASSERT(turbo != nullptr);
    ASSERT(desc->deviceCycles != nullptr);
    desc->onReset(*desc);
    ICore* cpu = desc->cpus[0].cpu;
    auto run = [&](uint64_t phi) {         // CPU cycles over `phi` bus cycles
        const uint64_t c0 = cpu->cycles(), p0 = desc->deviceCycles();
        while (desc->deviceCycles() - p0 < phi) desc->schedulerStep(*desc);
        return cpu->cycles() - c0;
    };
    run(3000000);                           // to READY (the screen on: bad lines)
    const uint64_t n = 200000;
    const uint64_t stock = run(n);
    EXPECT_TRUE(stock < n && stock > n * 9 / 10);   // a C64: BA steals ~5%
    std::string err;
    EXPECT_TRUE(turbo->setOption("control", "manual", err));
    EXPECT_TRUE(turbo->setOption("speed", "8", err));
    const uint64_t eight = run(n);
    EXPECT_TRUE(eight > stock * 7 && eight < n * 8);
    EXPECT_TRUE(turbo->setOption("badlines", "off", err));
    const uint64_t free8 = run(n);
    EXPECT_TRUE(free8 > eight && free8 >= n * 8 - 16 && free8 <= n * 8 + 16);
    // Through the registers, as a program sets it
    EXPECT_TRUE(turbo->setOption("control", "registers", err));
    IBus* bus = desc->buses[0].bus;
    bus->write8(0xD031, 0x80 | 2);          // 3 MHz, bad lines off
    EXPECT_EQ(bus->read8(0xD031), 0xF2);
    const uint64_t three = run(n);
    EXPECT_TRUE(three >= n * 3 - 16 && three <= n * 3 + 16);
    EXPECT_TRUE(turbo->setOption("control", "off", err));
    EXPECT_EQ(bus->read8(0xD031), 0xFF);    // the VIC-II's unused register
    delete desc;
}

// The Commodore KERNALs' READY check (CbmReadyPrompt, machine JSON
// "readyPrompt"): false through the boot, true once BASIC shows READY with the
// cursor under it (#455 follow-up).
TEST_CASE(cbm_ready_prompt_json_machines) {
    ensureRegistriesAndLoad();
    for (const char* id : {"c64", "vic20", "vic20+8k", "pet2001", "pet4032", "pet8032"}) {
        auto* desc = MachineRegistry::instance().createMachine(id);
        if (!desc) { printf("  (skipped %s: no ROMs)\n", id); continue; }
        ASSERT(desc->atReadyPrompt != nullptr);
        desc->onReset(*desc);
        ASSERT(!desc->atReadyPrompt());
        uint64_t c = 0, readyAt = 0;
        while (c < 8000000 && !readyAt) {
            for (uint64_t n = 0; n < 20000;) n += desc->schedulerStep(*desc);
            c += 20000;
            if (desc->atReadyPrompt()) readyAt = c;
        }
        printf("  %s: READY after ~%llu cycles\n", id, (unsigned long long)readyAt);
        ASSERT(readyAt > 0);

        // injectPrg: a program at BASIC's start (TXTTAB, $2B or the PET's
        // $28) sets VARTAB ($2D, PET $2A) to its end; elsewhere it doesn't
        ASSERT(desc->injectPrg != nullptr);
        IBus* bus = desc->cpus[0].dataBus;
        const bool pet = std::string(id).rfind("pet", 0) == 0;
        const uint32_t txt = pet ? 0x28 : 0x2B, var = pet ? 0x2A : 0x2D;
        const uint16_t start = bus->peek8(txt) | (bus->peek8(txt + 1) << 8);
        std::vector<uint8_t> prg = {(uint8_t)(start & 0xFF), (uint8_t)(start >> 8),
                                    0x07, (uint8_t)((start + 6) >> 8), 0x0A, 0x00, 0x80, 0x00, 0x00, 0x00};
        prg[2] = (uint8_t)((start + 6) & 0xFF);                 // 10 END
        bool basic = false;
        std::string err;
        ASSERT(desc->injectPrg(prg, &basic, err));
        ASSERT(basic);
        ASSERT_EQ((unsigned)(bus->peek8(var) | (bus->peek8(var + 1) << 8)), (unsigned)(start + 8));
        ASSERT_EQ(bus->peek8(start + 4), 0x80);
        std::vector<uint8_t> code = {0x00, 0x03, 0xEA};         // not BASIC: $0300
        ASSERT(desc->injectPrg(code, &basic, err));
        ASSERT(!basic);
        ASSERT_EQ(bus->peek8(0x0300), 0xEA);
        ASSERT_EQ((unsigned)(bus->peek8(var) | (bus->peek8(var + 1) << 8)), (unsigned)(start + 8));
        delete desc;
    }
}

// The C64's joysticks on CIA1 (control port 1 on port B with the keyboard
// rows, control port 2 on port A with the columns): a joystick pulls lines
// low, also the column lines the CIA drives as outputs.
TEST_CASE(c64_joysticks_on_cia1) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    ASSERT(desc->onJoystick != nullptr);
    ASSERT_EQ(desc->joystickPorts, 2);
    ASSERT_EQ(desc->primaryJoystickPort, 1);
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 3000000;) c += desc->schedulerStep(*desc);

    CIA6526* cia1 = nullptr;
    std::vector<IOHandler*> handlers;
    desc->ioRegistry->enumerate(handlers);
    for (auto* h : handlers) {
        auto* c = dynamic_cast<CIA6526*>(h);
        if (c && c->baseAddr() == 0xDC00) cia1 = c;
    }
    ASSERT(cia1 != nullptr);
    auto rd = [cia1](uint32_t a) { uint8_t v = 0; cia1->ioPeek(nullptr, a, &v); return (int)v; };
    ASSERT_EQ(rd(0xDC02), 0xFF);                    // KERNAL: port A all outputs
    int idleA = rd(0xDC00), idleB = rd(0xDC01);
    ASSERT_EQ(idleB, 0xFF);                         // no key, no joystick

    desc->onJoystick(1, (uint8_t)~(0x01 | 0x10) & 0x1F);   // port 2: up + fire
    ASSERT_EQ(rd(0xDC00), idleA & ~0x11);
    ASSERT_EQ(rd(0xDC01), 0xFF);
    desc->onJoystick(1, 0x1F);
    desc->onJoystick(0, (uint8_t)~0x04 & 0x1F);     // port 1: left
    ASSERT_EQ(rd(0xDC00), idleA);
    ASSERT_EQ(rd(0xDC01), 0xFB);
    delete desc;
}

// A joystick in port 2 holding a column line low selects that column
// (#554): with no column driven, a key held in it shows on port B
TEST_CASE(c64_joystick_port2_selects_keyboard_columns) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    bus->write8(0xDC02, 0xFF);
    bus->write8(0xDC03, 0x00);
    bus->write8(0xDC00, 0xFF);                      // no column selected
    ASSERT(desc->onKey("return", true));            // column 0, row 1
    EXPECT_EQ(bus->read8(0xDC01), 0xFF);
    desc->onJoystick(1, 0x1E);                      // port 2 up: PA0 low
    EXPECT_EQ(bus->read8(0xDC01), 0xFD);            // RETURN appears
    desc->onJoystick(1, 0x1F);
    EXPECT_EQ(bus->read8(0xDC01), 0xFF);
    desc->onKey("return", false);
    delete desc;
}

// The VIC-20's joystick right shares PB7, keyboard column 7 (#554): held,
// keys in that column show though the program selects none
TEST_CASE(vic20_joystick_right_selects_column_7) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("vic20");
    ASSERT(desc != nullptr);
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    bus->write8(0x9122, 0xFF);                      // VIA2 PB: columns, outputs
    bus->write8(0x9123, 0x00);                      // PA: rows, inputs
    bus->write8(0x9120, 0xFF);                      // no column selected
    ASSERT(desc->onKey("f7", true));                // column 7, row 7
    EXPECT_EQ(bus->read8(0x9121), 0xFF);
    desc->onJoystick(0, 0x17);                      // right
    EXPECT_EQ(bus->read8(0x9121), 0x7F);
    desc->onJoystick(0, 0x1F);
    EXPECT_EQ(bus->read8(0x9121), 0xFF);
    delete desc;
}

// The VIC-20's one joystick, as in VICE: up, down, left and fire on VIA1 port
// A (PA2-PA5), right on VIA2 PB7, which it shares with keyboard column 7.
TEST_CASE(vic20_joystick_on_via1_and_via2) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("vic20");
    ASSERT(desc != nullptr);
    ASSERT_EQ(desc->joystickPorts, 1);
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 3000000;) c += desc->schedulerStep(*desc);

    VIA6522* via1 = nullptr;
    VIA6522* via2 = nullptr;
    std::vector<IOHandler*> handlers;
    desc->ioRegistry->enumerate(handlers);
    for (auto* h : handlers) {
        auto* v = dynamic_cast<VIA6522*>(h);
        if (v && v->baseAddr() == 0x9110) via1 = v;
        if (v && v->baseAddr() == 0x9120) via2 = v;
    }
    ASSERT(via1 && via2);
    auto rd = [](VIA6522* v, uint32_t a) { uint8_t x = 0; v->ioPeek(nullptr, a, &x); return (int)x; };
    ASSERT_EQ(rd(via1, 0x9113) & 0x3C, 0);          // KERNAL: PA2-PA5 are inputs
    via2->ioWrite(nullptr, 0x9122, 0x7F);           // as games do: POKE 37154,127
    ASSERT_EQ(rd(via1, 0x911F) & 0x3C, 0x3C);       // idle
    ASSERT_EQ(rd(via2, 0x9120) & 0x80, 0x80);

    desc->onJoystick(0, (uint8_t)~(0x01 | 0x10) & 0x1F);   // up + fire
    ASSERT_EQ(rd(via1, 0x911F) & 0x3C, 0x3C & ~0x04 & ~0x20);
    ASSERT_EQ(rd(via2, 0x9120) & 0x80, 0x80);
    desc->onJoystick(0, (uint8_t)~(0x02 | 0x04 | 0x08) & 0x1F);   // down + left + right
    ASSERT_EQ(rd(via1, 0x911F) & 0x3C, 0x3C & ~0x08 & ~0x10);
    ASSERT_EQ(rd(via2, 0x9120) & 0x80, 0);
    desc->onJoystick(0, 0x1F);
    ASSERT_EQ(rd(via2, 0x9120) & 0x80, 0x80);
    via2->ioWrite(nullptr, 0x9122, 0xFF);
    delete desc;
}

// The VIC-20's tape lines, as in VICE and the KERNAL: sense on VIA1 PA6
// ($911F bit 6), motor on VIA1 CA2 (PCR $911C), write on VIA2 PB3, read
// pulses on VIA2 CA1 (IFR $912D bit 1).
TEST_CASE(vic20_tape_lines) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("vic20");
    ASSERT(desc != nullptr);
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2000000;) c += desc->schedulerStep(*desc);

    VIA6522* via1 = nullptr;
    VIA6522* via2 = nullptr;
    IOHandler* tape = nullptr;
    std::vector<IOHandler*> handlers;
    desc->ioRegistry->enumerate(handlers);
    for (auto* h : handlers) {
        auto* v = dynamic_cast<VIA6522*>(h);
        if (v && v->baseAddr() == 0x9110) via1 = v;
        if (v && v->baseAddr() == 0x9120) via2 = v;
        if (std::string(h->name()) == "Tape") tape = h;
    }
    ASSERT(via1 && via2 && tape);
    auto rd = [](VIA6522* v, uint32_t a) { uint8_t x = 0; v->ioPeek(nullptr, a, &x); return (int)x; };
    auto state = [tape](const std::string& key) {
        DeviceInfo info; tape->getDeviceInfo(info);
        for (auto& s : info.state) if (s.first == key) return s.second;
        return std::string();
    };

    ASSERT_EQ(rd(via1, 0x911F) & 0x40, 0x40);       // no button pressed
    tape->controlTape("record");                    // RECORD + PLAY
    ASSERT_EQ(rd(via1, 0x911F) & 0x40, 0);          // sense low
    // The KERNAL's IRQ starts the motor while a button is held: CA2 low
    for (uint64_t c = 0; c < 100000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ(rd(via1, 0x911C) & 0x0E, 0x0C);
    ASSERT_EQ(state("Motor On"), std::string("yes"));
    tape->controlTape("stoprecord");
    ASSERT_EQ(rd(via1, 0x911F) & 0x40, 0x40);
    for (uint64_t c = 0; c < 100000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ(state("Motor On"), std::string("no"));

    // Read pulses arrive on VIA2 CA1
    ISignalLine* ca1 = via2->getSignalLine("ca1");
    ASSERT(ca1 != nullptr);
    via2->ioWrite(nullptr, 0x912C, rd(via2, 0x912C) & ~0x01);  // negative edge
    uint8_t dummy; via2->ioRead(nullptr, 0x9121, &dummy);      // clear CA1
    ASSERT_EQ(rd(via2, 0x912D) & 0x02, 0);
    ca1->set(false); ca1->set(true);
    ASSERT_EQ(rd(via2, 0x912D) & 0x02, 0x02);
    delete desc;
}

// RESTORE reaches the CPU's NMI: on the VIC-20 through VIA1 CA1 (VIA1's
// interrupt output is NMI, VIA2's is IRQ), on the C64 straight to NMI. The
// KERNAL's NMI handler jumps through $0318; point it at a counter.
static void restoreGivesNmi(const std::string& id) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine(id);
    ASSERT(desc != nullptr && !desc->cpus.empty());
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 3000000;) c += desc->schedulerStep(*desc);
    IBus* bus = desc->cpus[0].dataBus;
    // $02A1 (free in both): INC $02A0 ; JMP $FEBC/$FF56 (KERNAL "restore registers, RTI")
    uint16_t exitNmi = id == "c64" ? 0xFEBC : 0xFF56;
    const uint8_t code[] = {0xEE, 0xA0, 0x02, 0x4C, (uint8_t)exitNmi, (uint8_t)(exitNmi >> 8)};
    bus->write8(0x02A0, 0);
    for (size_t i = 0; i < sizeof code; i++) bus->write8(0x02A1 + (uint32_t)i, code[i]);
    bus->write8(0x0318, 0xA1);
    bus->write8(0x0319, 0x02);

    for (uint64_t c = 0; c < 100000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ((int)bus->peek8(0x02A0), 0);          // the jiffy IRQ is not an NMI
    ASSERT(desc->onKey("restore", true));
    for (uint64_t c = 0; c < 20000;) c += desc->schedulerStep(*desc);
    ASSERT(desc->onKey("restore", false));
    for (uint64_t c = 0; c < 100000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ((int)bus->peek8(0x02A0), 1);          // one press, one NMI
    delete desc;
}

TEST_CASE(vic20_restore_is_nmi) { restoreGivesNmi("vic20"); }
TEST_CASE(c64_restore_is_nmi)   { restoreGivesNmi("c64"); }

// The PET had no RESTORE key; its NMI line is reachable only through an
// added button, modelled as the "nmi" key. The ROM's NMI handler jumps
// through $0094 (BASIC's warm start by default); point it at a counter.
TEST_CASE(pet_nmi_button) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("pet4032");
    ASSERT(desc != nullptr && !desc->cpus.empty());
    ASSERT_EQ((int)desc->screenButtons.size(), 1);  // "Trigger NMI", not a RESTORE key
    ASSERT_EQ(desc->screenButtons[0].label, std::string("Trigger NMI"));
    ASSERT(desc->screenButtons[0].keys == std::vector<std::string>{"nmi"});
    ASSERT(!desc->onKey("restore", true));          // no RESTORE key on a PET
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 3000000;) c += desc->schedulerStep(*desc);
    IBus* bus = desc->cpus[0].dataBus;
    const uint8_t code[] = {0xEE, 0x3A, 0x03, 0x40};       // $033B: INC $033A ; RTI
    bus->write8(0x033A, 0);
    for (size_t i = 0; i < sizeof code; i++) bus->write8(0x033B + (uint32_t)i, code[i]);
    bus->write8(0x0094, 0x3B);
    bus->write8(0x0095, 0x03);
    for (uint64_t c = 0; c < 100000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ((int)bus->peek8(0x033A), 0);
    ASSERT(desc->onKey("nmi", true));
    for (uint64_t c = 0; c < 20000;) c += desc->schedulerStep(*desc);
    ASSERT(desc->onKey("nmi", false));
    for (uint64_t c = 0; c < 100000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ((int)bus->peek8(0x033A), 1);          // one press, one NMI
    delete desc;

}

// The C64 and VIC-20 screen buttons: RUN/STOP + RESTORE and RESTORE. Holding
// the first button's keys gives the KERNAL's warm start, which clears the
// screen (a character poked at the top left goes).
static void runStopRestoreButton(const std::string& id, uint16_t screen) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine(id);
    ASSERT(desc != nullptr && !desc->cpus.empty());
    ASSERT_EQ((int)desc->screenButtons.size(), 2);
    const auto& rsr = desc->screenButtons[0];
    ASSERT_EQ(rsr.label, std::string("RUN/STOP + RESTORE"));
    ASSERT(rsr.keys == (std::vector<std::string>{"run_stop", "restore"}));
    ASSERT_EQ(desc->screenButtons[1].label, std::string("RESTORE"));
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 3000000;) c += desc->schedulerStep(*desc);
    IBus* bus = desc->cpus[0].dataBus;
    bus->write8(screen, 0x18);                      // 'X' at the top left
    for (uint64_t c = 0; c < 50000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ((int)bus->peek8(screen), 0x18);
    for (const auto& k : rsr.keys) ASSERT(desc->onKey(k, true));     // as the button does
    for (uint64_t c = 0; c < 150000;) c += desc->schedulerStep(*desc);
    for (auto it = rsr.keys.rbegin(); it != rsr.keys.rend(); ++it) ASSERT(desc->onKey(*it, false));
    for (uint64_t c = 0; c < 500000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ((int)bus->peek8(screen), 0x20);       // warm start: screen cleared
    delete desc;
}

TEST_CASE(c64_run_stop_restore_button)   { runStopRestoreButton("c64", 0x0400); }
TEST_CASE(vic20_run_stop_restore_button) { runStopRestoreButton("vic20", 0x1E00); }

// Each machine declares its hardware panes and VIC graphics formats
// ("ui" in the machine JSON); gfx::machineFormats follows them.
TEST_CASE(machine_ui_capabilities) {
    ensureRegistriesAndLoad();
    auto ids = [](const MachineDescriptor* m) {
        std::string s;
        for (const auto* f : gfx::machineFormats(m)) s += std::string(s.empty() ? "" : ",") + f->id;
        return s;
    };
    auto* pet = MachineRegistry::instance().createMachine("pet4032");
    ASSERT(pet && pet->uiPanesSet);
    ASSERT(pet->hasPane("tape") && pet->hasPane("drive"));         // the IEEE-488 drive
    ASSERT(!pet->hasPane("graphics-vic") && !pet->hasPane("cartridge") && !pet->hasPane("sidscope"));
    ASSERT_EQ(ids(pet), std::string(""));           // no VIC graphics at all
    delete pet;

    auto* vic = MachineRegistry::instance().createMachine("vic20+8k");
    ASSERT(vic && vic->hasPane("graphics-vic") && vic->hasPane("cartridge") && !vic->hasPane("sidscope"));
    ASSERT_EQ(ids(vic), std::string("char,char-mc,char16,char16-mc"));   // VIC-I: no sprites
    ASSERT(!gfx::machineHasFormat(vic, gfx::Format::SpriteHires));
    delete vic;

    auto* c64 = MachineRegistry::instance().createMachine("c64");
    ASSERT(c64 && c64->hasPane("sidscope") && c64->hasPane("drive") && !c64->hasPane("mega65"));
    ASSERT_EQ(ids(c64), std::string("sprite,sprite-mc,char,char-mc"));    // VIC-II
    delete c64;

    MachineDescriptor undeclared;                   // a machine that says nothing: every pane,
    ASSERT(undeclared.hasPane("sidscope"));         // and the VIC formats
    int vicFormats = 0;
    for (const auto& f : gfx::formats()) vicFormats += std::string(f.family) == "vic";
    ASSERT(vicFormats > 0 && vicFormats < (int)gfx::formats().size());
    ASSERT_EQ((int)gfx::machineFormats(&undeclared).size(), vicFormats);
    ASSERT_EQ((int)gfx::machineFormats(nullptr).size(), vicFormats);
    ASSERT_EQ((int)gfx::machineFormats(nullptr, "antic").size(), 0);
}

// The PET's cassette #1, as VICE wires it (petpia1.c, petvia.c): sense on
// PIA1 PA4, motor on PIA1 CB2 (low = on), write on VIA PB3, read on PIA1 CA1
TEST_CASE(pet_tape_lines) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("pet4032");
    ASSERT(desc != nullptr);
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2000000;) c += desc->schedulerStep(*desc);
    IOHandler* pia1 = nullptr;
    IOHandler* tape = nullptr;
    std::vector<IOHandler*> handlers;
    desc->ioRegistry->enumerate(handlers);
    for (auto* h : handlers) {
        if (h->baseAddr() == 0xE810 && dynamic_cast<PIA6520*>(h)) pia1 = h;
        if (std::string(h->name()) == "Tape") tape = h;
    }
    ASSERT(pia1 && tape);
    auto rd = [pia1](uint32_t a) { uint8_t x = 0; pia1->ioPeek(nullptr, a, &x); return (int)x; };
    auto state = [tape](const std::string& key) {
        DeviceInfo info; tape->getDeviceInfo(info);
        for (auto& s : info.state) if (s.first == key) return s.second;
        return std::string();
    };
    ASSERT_EQ(rd(0xE810) & 0x10, 0x10);            // no button
    tape->controlTape("record");
    ASSERT_EQ(rd(0xE810) & 0x10, 0);                // sense low
    uint8_t crb = (uint8_t)rd(0xE813);
    pia1->ioWrite(nullptr, 0xE813, (uint8_t)((crb & ~0x38) | 0x30));   // CB2 output low
    for (uint64_t c = 0; c < 1000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ(state("Motor On"), std::string("yes"));
    pia1->ioWrite(nullptr, 0xE813, (uint8_t)((crb & ~0x38) | 0x38));   // CB2 output high
    for (uint64_t c = 0; c < 1000;) c += desc->schedulerStep(*desc);
    ASSERT_EQ(state("Motor On"), std::string("no"));
    tape->controlTape("stoprecord");
    ASSERT_EQ(rd(0xE810) & 0x10, 0x10);
    delete desc;
}

// An REU in the C64's expansion port, fitted at run time: the CPU waits
// while it holds the bus; it copies the screen to its bank 3 and back to
// $C400 on the $FF00 trigger (a write under the KERNAL); a fixed C64
// address reaches the VIC-II's border register; then it comes out again
TEST_CASE(c64_reu_expansion) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    auto* slot = desc->expansionSlot("port");
    ASSERT(slot != nullptr);
    EXPECT_EQ(slot->info(), std::string(""));
    std::string err;
    EXPECT_TRUE(!slot->install("reu", "3M", err));
    EXPECT_TRUE(!slot->install("no-such-device", "", err));
    ASSERT(slot->install("reu", "1M", err));
    EXPECT_EQ(slot->info(), std::string("reu (REU, 1 MB)"));
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    auto* reu = dynamic_cast<Reu*>(desc->ioRegistry->findHandler("REU"));
    ASSERT(reu != nullptr);
    IBus* bus = desc->buses[0].bus;
    ICore* cpu = desc->cpus[0].cpu;
    auto regs = [&](uint16_t host, uint32_t reuAddr, uint16_t len) {
        bus->write8(0xDF02, (uint8_t)host); bus->write8(0xDF03, (uint8_t)(host >> 8));
        bus->write8(0xDF04, (uint8_t)reuAddr); bus->write8(0xDF05, (uint8_t)(reuAddr >> 8));
        bus->write8(0xDF06, (uint8_t)(reuAddr >> 16));
        bus->write8(0xDF07, (uint8_t)len); bus->write8(0xDF08, (uint8_t)(len >> 8));
    };
    // The screen to bank 3: 1000 cycles with the CPU stopped, more when the
    // VIC-II's badlines take the bus from the REU too (#266)
    regs(0x0400, 0x030000, 1000);
    bus->write8(0xDF01, 0x90);
    const uint32_t pc = cpu->pc();
    bool held = true;
    int steps = 0;
    for (; steps < 3000 && reu->dmaActive(); ++steps) held = held && desc->schedulerStep(*desc) == 1 && cpu->pc() == pc;
    EXPECT_TRUE(held);
    EXPECT_TRUE(steps >= 1000);
    EXPECT_TRUE(!reu->dmaActive());
    bool same = true;
    for (int i = 0; i < 1000; ++i) same = same && reu->ram()[0x30000 + (size_t)i] == bus->peek8(0x0400 + (uint32_t)i);
    EXPECT_TRUE(same);
    EXPECT_EQ(bus->peek8(0xDF00) & 0x40, 0x40);     // end of block
    // Back to $C400, armed for $FF00: nothing until that write
    regs(0xC400, 0x030000, 1000);
    bus->write8(0xDF01, 0x81);
    desc->schedulerStep(*desc);
    EXPECT_TRUE(!reu->dmaActive());
    bus->write8(0xFF00, 0x00);                      // RAM under the KERNAL; the REU sees it
    EXPECT_TRUE(reu->dmaActive());
    for (int i = 0; i < 2000 && reu->dmaActive(); ++i) desc->schedulerStep(*desc);
    same = true;
    for (int i = 0; i < 1000; ++i) same = same && bus->peek8(0xC400 + (uint32_t)i) == reu->ram()[0x30000 + (size_t)i];
    EXPECT_TRUE(same);
    // DMA sees I/O: a fixed C64 address on the border colour
    reu->ram()[0x10] = 0x05;
    regs(0xD020, 0x000010, 1);
    bus->write8(0xDF0A, 0x80);
    bus->write8(0xDF01, 0x91);
    desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0xD020) & 0x0F, 0x05);
    // Out again: $DF00 is no longer the REU's
    ASSERT(slot->install("", "", err));
    EXPECT_EQ(slot->info(), std::string(""));
    EXPECT_TRUE(desc->ioRegistry->findHandler("REU") == nullptr);
    EXPECT_TRUE(!desc->busMasterStep);
    delete desc;
}

// The CPU drives the REU: a program copies 40 bytes of the screen with the
// end-of-block IRQ on; the KERNAL's IRQ vector reaches its handler, which
// reads (and so acknowledges) the status
TEST_CASE(c64_reu_irq_program) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    std::string err;
    ASSERT(desc->expansionSlot("port")->install("reu", "256K", err));
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    IBus* bus = desc->buses[0].bus;
    static const uint8_t PROGRAM[] = {0x78, 0xA9, 0x7F, 0x8D, 0x0D, 0xDC, 0xAD, 0x0D, 0xDC, 0xA9, 0x00, 0x8D, 0x1A, 0xD0, 0x85, 0x02, 0xA9, 0x60, 0x8D, 0x14, 0x03, 0xA9, 0xC0, 0x8D, 0x15, 0x03, 0xA9, 0x00, 0x8D, 0x02, 0xDF, 0xA9, 0x04, 0x8D, 0x03, 0xDF, 0xA9, 0x00, 0x8D, 0x04, 0xDF, 0x8D, 0x05, 0xDF, 0x8D, 0x06, 0xDF, 0xA9, 0x28, 0x8D, 0x07, 0xDF, 0xA9, 0x00, 0x8D, 0x08, 0xDF, 0xA9, 0xC0, 0x8D, 0x09, 0xDF, 0xA9, 0x90, 0x8D, 0x01, 0xDF, 0x58, 0xA5, 0x02, 0xF0, 0xFC, 0x4C, 0x48, 0xC0, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xAD, 0x00, 0xDF, 0x85, 0x03, 0xE6, 0x02, 0x4C, 0x81, 0xEA};
    for (size_t i = 0; i < sizeof PROGRAM; ++i) bus->write8(0xC000 + (uint32_t)i, PROGRAM[i]);
    desc->cpus[0].cpu->setPc(0xC000);
    for (uint64_t c = 0; c < 20000;) c += desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0x02), 1);                 // the handler ran once
    EXPECT_EQ(bus->peek8(0x03), 0xD0);              // IRQ, end of block, 256K chips
    EXPECT_EQ(bus->peek8(0xDF00), 0x10);            // and that read cleared them
    auto* reu = dynamic_cast<Reu*>(desc->ioRegistry->findHandler("REU"));
    ASSERT(reu != nullptr);
    bool same = true;
    for (int i = 0; i < 40; ++i) same = same && reu->ram()[(size_t)i] == bus->peek8(0x0400 + (uint32_t)i);
    EXPECT_TRUE(same);
    delete desc;
}

// A GeoRAM in the C64's port: the CPU pages it through $DE00 with $DFFE/$DFFF;
// BASIC's RAM and the REU's slot sharing stay out of each other's way
TEST_CASE(c64_georam_expansion) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    auto* slot = desc->expansionSlot("port");
    std::string err;
    EXPECT_TRUE(!slot->install("georam", "128K", err));
    ASSERT(slot->install("georam", "1M", err));
    EXPECT_EQ(slot->info(), std::string("georam (GeoRAM, 1 MB)"));
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    IBus* bus = desc->buses[0].bus;
    bus->write8(0xDFFF, 40);                        // block 40, page 17
    bus->write8(0xDFFE, 17);
    bus->write8(0xDE00, 0x12);
    bus->write8(0xDEFF, 0x34);
    bus->write8(0xDFFE, 18);
    EXPECT_TRUE(bus->read8(0xDE00) != 0x12 || bus->read8(0xDEFF) != 0x34);
    bus->write8(0xDFFE, 17);
    EXPECT_EQ(bus->read8(0xDE00), 0x12);
    EXPECT_EQ(bus->read8(0xDEFF), 0x34);
    auto* g = dynamic_cast<GeoRam*>(desc->ioRegistry->findHandler("GeoRAM"));
    ASSERT(g != nullptr);
    EXPECT_EQ(g->ram()[40 * 16384 + 17 * 256], 0x12);
    EXPECT_TRUE(!desc->busMasterStep);              // no DMA
    // Swapped for an REU: $DE00 is no longer RAM
    ASSERT(slot->install("reu", "512K", err));
    EXPECT_TRUE(desc->ioRegistry->findHandler("GeoRAM") == nullptr);
    EXPECT_TRUE(desc->ioRegistry->findHandler("REU") != nullptr);
    delete desc;
}

// The VIC-20's RAM expansions fitted at run time: BASIC's start-up message
// counts what the KERNAL found (3583 unexpanded, 6655 with 3K, 11775 with
// 8K, 19967 with 16K, 28159 with 24K or more; BLK5 isn't BASIC's)
TEST_CASE(vic20_ram_expansion_slot) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("vic20");
    ASSERT(desc != nullptr);
    auto* slot = desc->expansionSlot("ram");
    ASSERT(slot != nullptr);
    EXPECT_EQ(slot->info(), std::string(""));
    IBus* bus = desc->buses[0].bus;
    // The screen is at $1E00 unexpanded and $1000 with 8K or more: look in both
    auto bytesFree = [&](const char* want) {
        std::string text;
        for (uint32_t a = 0x1000; a < 0x2000; ++a) {
            uint8_t c = bus->peek8(a) & 0x7F;
            text += (char)(c >= 1 && c <= 26 ? 'A' + c - 1 : c);
        }
        return text.find(std::string(want) + " BYTES FREE") != std::string::npos;
    };
    auto boot = [&]() {
        desc->onReset(*desc);
        for (uint64_t c = 0; c < 4000000;) c += desc->schedulerStep(*desc);
    };
    boot();
    EXPECT_TRUE(bytesFree("3583"));
    std::string err;
    const std::pair<const char*, const char*> cases[] = {
        {"3K", "6655"}, {"8K", "11775"}, {"16K", "19967"}, {"24K", "28159"}, {"35K", "28159"}, {"1,2", "19967"}};
    for (const auto& c : cases) {
        ASSERT(slot->install("ram", c.first, err));
        boot();
        if (!bytesFree(c.second)) printf("  %s: no '%s BYTES FREE'\n", c.first, c.second);
        EXPECT_TRUE(bytesFree(c.second));
    }
    EXPECT_EQ(slot->info(), std::string("ram (16K: BLK1, BLK2)"));
    ASSERT(slot->install("ram", "blk5", err));
    EXPECT_EQ(slot->info(), std::string("ram (8K: BLK5)"));
    bus->write8(0xA000, 0x42);
    EXPECT_EQ(bus->read8(0xA000), 0x42);            // RAM at $A000
    EXPECT_TRUE(!slot->install("ram", "64K", err));
    EXPECT_TRUE(!slot->install("ram", "4", err));   // no BLK4
    EXPECT_TRUE(!slot->install("reu", "", err));
    ASSERT(slot->install("", "", err));             // all out again
    EXPECT_EQ(slot->info(), std::string(""));
    EXPECT_EQ(bus->read8(0xA000), 0xFF);            // open bus
    delete desc;
    // A profile starts with its blocks fitted
    auto* v32 = MachineRegistry::instance().createMachine("vic20+32k");
    ASSERT(v32 != nullptr);
    EXPECT_EQ(v32->expansionSlot("ram")->info(), std::string("ram (32K: BLK1, BLK2, BLK3, BLK5)"));
    delete v32;
}

// A SwiftLink on the C64 with the Hayes modem as its far end: the 6510 sends
// "AT" (PETSCII) and its NMI handler collects the echo and "OK", one NMI a
// byte (reading the status releases /NMI for the next edge)
TEST_CASE(c64_swiftlink_modem_nmi) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    auto* slot = desc->expansionSlot("rs232");
    ASSERT(slot != nullptr);
    std::string err;
    EXPECT_TRUE(!slot->install("swiftlink", "DE80", err));
    ASSERT(slot->install("swiftlink", "", err));
    EXPECT_EQ(slot->info(), std::string("swiftlink (SwiftLink, DE00)"));
    ASSERT(desc->expansionSlot("port")->install("reu", "", err));   // beside an REU, as through an expander
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    auto* acia = dynamic_cast<Acia6551*>(desc->ioRegistry->findHandler("SwiftLink"));
    ASSERT(acia != nullptr);
    ASSERT(acia->attachSerial("modem"));
    IBus* bus = desc->buses[0].bus;
    static const uint8_t LOOP[] = {0x4C, 0x00, 0xC0};
    static const uint8_t NMI[] = {0x48, 0xAD, 0x01, 0xDE, 0xAD, 0x00, 0xDE, 0xA6, 0x02, 0x9D, 0x00, 0xC1, 0xE6, 0x02, 0x68, 0x40};
    for (size_t i = 0; i < sizeof LOOP; ++i) bus->write8(0xC000 + (uint32_t)i, LOOP[i]);
    for (size_t i = 0; i < sizeof NMI; ++i) bus->write8(0xC010 + (uint32_t)i, NMI[i]);
    bus->write8(0x02, 0);
    bus->write8(0x0318, 0x10); bus->write8(0x0319, 0xC0);
    desc->cpus[0].cpu->setPc(0xC000);
    bus->write8(0xDE03, 0x1F);                      // 38400 bps on a SwiftLink
    bus->write8(0xDE02, 0x09);                      // DTR, receive IRQs, transmitter on
    auto run = [&](uint64_t n) { for (uint64_t c = 0; c < n;) c += desc->schedulerStep(*desc); };
    for (uint8_t b : {0x41, 0x54, 0x0D}) { bus->write8(0xDE00, b); run(600); }
    run(30000);
    const int n = bus->peek8(0x02);
    std::string got;
    for (int i = 0; i < n; ++i) got += (char)bus->peek8(0xC100 + (uint32_t)i);
    EXPECT_TRUE(n >= 7);
    EXPECT_TRUE(got.find("\x41\x54\x0D") == 0);    // the echo
    EXPECT_TRUE(got.find("\x0D\xCF\xCB\x0D") != std::string::npos);   // "OK" in PETSCII
    delete desc;
}

// A second SID fitted at run time at $D420: a sawtooth on its voice 1 is
// heard through the first SID's output (the frontends play one device);
// the first SID stays silent; taken out, the tone goes
TEST_CASE(c64_second_sid) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    auto* slot = desc->expansionSlot("sid2");
    ASSERT(slot != nullptr);
    std::string err;
    EXPECT_TRUE(!slot->install("sid", "D000", err));   // the VIC's
    EXPECT_TRUE(!slot->install("sid", "D430", err));   // not on a 32-byte boundary
    ASSERT(slot->install("sid", "", err));
    EXPECT_EQ(slot->info(), std::string("sid (SID2, D420)"));
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    IBus* bus = desc->buses[0].bus;
    auto* sid = dynamic_cast<SID6581*>(desc->ioRegistry->findHandler("SID"));
    ASSERT(sid != nullptr);
    auto level = [&](double seconds) {
        std::vector<float> drain(65536);
        while (sid->pullSamples(drain.data(), (int)drain.size()) > 0) {}
        for (uint64_t c = 0; c < (uint64_t)(985248 * seconds);) c += desc->schedulerStep(*desc);
        std::vector<float> buf(16384);
        const int n = sid->pullSamples(buf.data(), (int)buf.size());
        float lo = 1, hi = -1;
        for (int i = 0; i < n; ++i) { lo = std::min(lo, buf[i]); hi = std::max(hi, buf[i]); }
        return n > 0 ? hi - lo : 0.0f;
    };
    const float quiet = level(0.05);
    // SID2 voice 1: 440 Hz-ish sawtooth, full sustain, volume 15
    bus->write8(0xD420, 0x00); bus->write8(0xD421, 0x1D);
    bus->write8(0xD425, 0x00); bus->write8(0xD426, 0xF0);
    bus->write8(0xD438, 0x0F);
    bus->write8(0xD424, 0x21);
    const float loud = level(0.1);
    if (!(loud > quiet + 0.05f)) printf("  quiet %.3f loud %.3f\n", quiet, loud);
    EXPECT_TRUE(loud > quiet + 0.05f);
    ASSERT(slot->install("", "", err));
    EXPECT_TRUE(desc->ioRegistry->findHandler("SID2") == nullptr);
    const float after = level(0.1);
    EXPECT_TRUE(after < loud * 0.5f);
    delete desc;
}

// A 1351 mouse in control port 1, fitted at run time: the host mouse's
// motion shows on the SID's POTX/POTY (position mod 64 in bits 1-6, up
// raising Y), its left button as port 1's fire (CIA1 $DC01 bit 4), the
// right as up (bit 0); taken out, the pots read $FF again
TEST_CASE(c64_1351_mouse) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    auto* slot = desc->expansionSlot("control1");
    ASSERT(slot != nullptr);
    IBus* bus = desc->buses[0].bus;
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    EXPECT_EQ(bus->read8(0xD419), 0xFF);            // nothing on the pots
    EXPECT_TRUE(!desc->onMouse);
    std::string err;
    ASSERT(slot->install("1351", "", err));
    EXPECT_EQ(slot->info(), std::string("1351 (1351 Mouse)"));
    ASSERT(desc->onMouse != nullptr);
    desc->onMouse(10, -3, 0, 0);                    // right 10, up 3
    EXPECT_EQ(bus->read8(0xD419), 10 << 1);
    EXPECT_EQ(bus->read8(0xD41A), 3 << 1);
    desc->onMouse(60, 0, 0, 0);                     // 70: wraps at 64
    EXPECT_EQ(bus->read8(0xD419), 6 << 1);
    // The buttons through CIA1 port B (keyboard columns released: $DC00 = $FF)
    bus->write8(0xDC02, 0xFF); bus->write8(0xDC00, 0xFF); bus->write8(0xDC03, 0x00);
    EXPECT_EQ(bus->read8(0xDC01) & 0x11, 0x11);
    desc->onMouse(0, 0, 1, 0);                      // left
    EXPECT_EQ(bus->read8(0xDC01) & 0x11, 0x01);
    desc->onMouse(0, 0, 2, 0);                      // right
    EXPECT_EQ(bus->read8(0xDC01) & 0x11, 0x10);
    ASSERT(slot->install("", "", err));
    EXPECT_TRUE(!desc->onMouse);
    EXPECT_EQ(bus->read8(0xD419), 0xFF);
    EXPECT_EQ(bus->read8(0xDC01) & 0x11, 0x11);     // buttons let go
    delete desc;
}

// Paddles (#553): CIA1 PA6 connects control port 1's pots to the SID, PA7
// port 2's (the 4066 switches); both: in parallel (the smaller count);
// neither: $FF. Fire buttons are the joystick's left and right
TEST_CASE(c64_paddles_follow_cia1_pa6_pa7) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    IBus* bus = desc->buses[0].bus;
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    std::string err;
    auto* port1 = desc->expansionSlot("control1");
    auto* port2 = desc->expansionSlot("control2");
    ASSERT(port1 && port2);
    ASSERT(port2->install("paddles", "", err));
    desc->onMouse(-28, 0, 0, 0);                    // paddle X 128 - 28
    desc->onMouse(0, 28, 0, 0);                     // down: paddle Y 128 - 28
    bus->write8(0xDC02, 0xFF);
    bus->write8(0xDC00, 0x40);                      // port 1: nothing there
    EXPECT_EQ(bus->read8(0xD419), 0xFF);
    bus->write8(0xDC00, 0x80);                      // port 2
    EXPECT_EQ(bus->read8(0xD419), 100);
    EXPECT_EQ(bus->read8(0xD41A), 100);
    bus->write8(0xDC00, 0x00);                      // neither
    EXPECT_EQ(bus->read8(0xD419), 0xFF);
    bus->write8(0xDC02, 0x3F);                      // PA6/PA7 inputs: pulled up, both
    EXPECT_EQ(bus->read8(0xD419), 100);
    // A 1351 in port 1 as well: both selected, the smaller count
    ASSERT(port1->install("1351", "", err));
    EXPECT_EQ(bus->read8(0xD419), 0);               // the mouse at 0
    bus->write8(0xDC02, 0xFF);
    bus->write8(0xDC00, 0x80);
    EXPECT_EQ(bus->read8(0xD419), 100);             // port 2's paddles only
    // Fire buttons: port 2 is CIA1 port A (bits 2 and 3)
    ASSERT(port1->install("", "", err));
    ASSERT(port2->install("", "", err));
    ASSERT(port2->install("paddles", "", err));
    bus->write8(0xDC02, 0x00);
    bus->write8(0xDC03, 0x00);
    EXPECT_EQ(bus->read8(0xDC00) & 0x0C, 0x0C);
    desc->onMouse(0, 0, 1, 0);
    EXPECT_EQ(bus->read8(0xDC00) & 0x0C, 0x08);     // X's fire: left
    desc->onMouse(0, 0, 2, 0);
    EXPECT_EQ(bus->read8(0xDC00) & 0x0C, 0x04);     // Y's fire: right
    delete desc;
}

// VIC-20 paddles (#553): the VIC's $9008/$9009, $FF with none fitted
TEST_CASE(vic20_paddles_on_the_vic) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("vic20");
    ASSERT(desc != nullptr);
    IBus* bus = desc->buses[0].bus;
    desc->onReset(*desc);
    EXPECT_EQ(bus->read8(0x9008), 0xFF);
    EXPECT_EQ(bus->read8(0x9009), 0xFF);
    auto* slot = desc->expansionSlot("control");
    ASSERT(slot != nullptr);
    std::string err;
    ASSERT(slot->install("paddles", "", err));
    desc->onMouse(40, -20, 0, 0);
    EXPECT_EQ(bus->read8(0x9008), 168);
    EXPECT_EQ(bus->read8(0x9009), 148);
    desc->onMouse(500, 0, 0, 0);                    // clamped
    EXPECT_EQ(bus->read8(0x9008), 255);
    ASSERT(slot->install("", "", err));
    EXPECT_EQ(bus->read8(0x9008), 0xFF);
    delete desc;
}

// ---------------------------------------------------------------------------
// The VIC-II takes the bus (#266): BA after VICE's viciisc cycle tables; the
// 6510's reads wait while it's low, its writes don't
// ---------------------------------------------------------------------------

// BA by cycle: a badline's cycles 12-54; each sprite's from 3 cycles before
// its fetches; eight sprites on a line, 19 cycles (Bauer's article, §3.8)
TEST_CASE(vic2_ba_cycles) {
    VIC2 v;
    v.ioWrite(nullptr, 0xD011, 0x1B);               // DEN, YSCROLL 3
    v.tick((uint64_t)0x31 * 63);                    // past line $30: badlines allowed
    EXPECT_TRUE(v.isBadline(0x33));
    EXPECT_TRUE(!v.isBadline(0x34));
    EXPECT_TRUE(!v.isBadline(0xFB));
    int n = 0;
    for (int c = 0; c < 63; ++c) n += v.baAt(0x33, c);
    EXPECT_EQ(n, 43);
    EXPECT_TRUE(!v.baAt(0x33, 10) && v.baAt(0x33, 11) && v.baAt(0x33, 53) && !v.baAt(0x33, 54));
    // Sprite 0 at Y=100 alone: cycles 55-59 of lines 100-120
    v.ioWrite(nullptr, 0xD001, 100);
    v.ioWrite(nullptr, 0xD015, 0x01);
    EXPECT_TRUE(!v.baAt(99, 54));
    EXPECT_TRUE(v.baAt(100, 54) && v.baAt(100, 58) && !v.baAt(100, 59));
    EXPECT_TRUE(v.baAt(120, 54) && !v.baAt(121, 54));
    v.ioWrite(nullptr, 0xD017, 0x01);               // expanded: 42 lines
    EXPECT_TRUE(v.baAt(141, 54) && !v.baAt(142, 54));
    // All eight on one line: cycles 55-63 and 1-10 of the next
    for (int i = 0; i < 8; ++i) v.ioWrite(nullptr, 0xD001 + 2 * (uint32_t)i, 100);
    v.ioWrite(nullptr, 0xD015, 0xFF);
    v.ioWrite(nullptr, 0xD017, 0x00);
    n = 0;
    for (int c = 54; c < 63; ++c) n += v.baAt(101, c);
    for (int c = 0; c < 11; ++c) n += v.baAt(102, c);
    EXPECT_EQ(n, 19);
    // NTSC: sprite 0's BA on cycles 56-60 of 65
    v.setPal(false);
    EXPECT_TRUE(!v.baAt(101, 54) && v.baAt(101, 55) && v.baAt(101, 59));
}

namespace {
// A C64 running `loop` at $C000 with interrupts off; the cycles the VIC-II
// takes from it over one frame: the scheduler's cycles less the CPU's own
int stolenPerFrame(MachineDescriptor* desc, const std::vector<uint8_t>& loop, uint8_t d011, uint8_t sprites, int spriteY) {
    IBus* bus = desc->buses[0].bus;
    ICore* cpu = desc->cpus[0].cpu;
    auto* vic = dynamic_cast<VIC2*>(desc->ioRegistry->findHandler("VIC-II"));
    if (!vic) return -1;
    static const uint8_t SETUP[] = {0x78, 0xA9, 0x7F, 0x8D, 0x0D, 0xDC, 0x8D, 0x0D, 0xDD, 0xAD, 0x0D, 0xDC,
                                    0xA9, 0x00, 0x8D, 0x1A, 0xD0};    // SEI; CIAs' and the VIC's IRQs off
    uint16_t a = 0xC000;
    for (uint8_t b : SETUP) bus->write8(a++, b);
    const uint16_t loopAt = a;
    for (uint8_t b : loop) bus->write8(a++, b);
    bus->write8(a++, 0x4C); bus->write8(a++, (uint8_t)loopAt); bus->write8(a++, (uint8_t)(loopAt >> 8));
    for (int i = 0; i < 8; ++i) bus->write8(0xD001 + 2 * (uint32_t)i, (uint8_t)spriteY);
    bus->write8(0xD015, sprites);
    bus->write8(0xD017, 0);
    bus->write8(0xD011, d011);
    cpu->setPc(0xC000);
    // A frame to settle, then from line 0 to line 0
    auto toLine0 = [&]() {
        while (vic->rasterLine() == 0) desc->schedulerStep(*desc);
        while (vic->rasterLine() != 0) desc->schedulerStep(*desc);
    };
    toLine0();
    toLine0();
    const uint64_t cpu0 = cpu->cycles();
    uint64_t total = 0;
    while (vic->rasterLine() == 0) total += (uint64_t)desc->schedulerStep(*desc);
    while (vic->rasterLine() != 0) total += (uint64_t)desc->schedulerStep(*desc);
    return (int)(total - (cpu->cycles() - cpu0));
}
}  // namespace

// Badlines on the C64: 25 a frame with the screen on, none with it off; a
// loop of reads loses all 43 BA cycles of each, one that writes at the end
// (INC) between 40 and 43
TEST_CASE(c64_badlines_steal_cycles) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    const std::vector<uint8_t> nops = {0xEA, 0xEA};
    EXPECT_EQ(stolenPerFrame(desc, nops, 0x1B, 0, 0), 25 * 43);
    EXPECT_EQ(stolenPerFrame(desc, nops, 0x0B, 0, 0), 0);          // DEN off
    const int inc = stolenPerFrame(desc, {0xEE, 0x00, 0x03}, 0x1B, 0, 0);   // INC $0300
    EXPECT_TRUE(inc >= 25 * 40 && inc <= 25 * 43);
    EXPECT_TRUE(inc < 25 * 43);
    delete desc;
}

// Sprite DMA on the C64: eight sprites on a line take 19 cycles of each of
// their 21 lines; one alone, 5
TEST_CASE(c64_sprite_dma_steals_cycles) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    const std::vector<uint8_t> nops = {0xEA, 0xEA};
    EXPECT_EQ(stolenPerFrame(desc, nops, 0x0B, 0xFF, 100), 21 * 19);
    EXPECT_EQ(stolenPerFrame(desc, nops, 0x0B, 0x01, 100), 21 * 5);
    delete desc;
}

// An REU transfer across badlines waits for them: the same copy takes 1000
// cycles with the screen off and about 40 more for each badline it meets
TEST_CASE(c64_reu_waits_for_badlines) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    std::string err;
    ASSERT(desc->expansionSlot("port")->install("reu", "512K", err));
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    IBus* bus = desc->buses[0].bus;
    auto* reu = dynamic_cast<Reu*>(desc->ioRegistry->findHandler("REU"));
    auto* vic = dynamic_cast<VIC2*>(desc->ioRegistry->findHandler("VIC-II"));
    ASSERT(reu && vic);
    auto copy = [&](uint8_t d011) {
        bus->write8(0xD011, d011);
        // (DEN counts on line $30: a frame for it to take effect) then from
        // line $40, badlines ahead
        while (vic->rasterLine() != 0) desc->schedulerStep(*desc);
        while (vic->rasterLine() != 0x40) desc->schedulerStep(*desc);
        bus->write8(0xDF02, 0x00); bus->write8(0xDF03, 0x04);
        bus->write8(0xDF04, 0); bus->write8(0xDF05, 0); bus->write8(0xDF06, 0);
        bus->write8(0xDF07, 0xE8); bus->write8(0xDF08, 0x03);   // 1000 bytes
        bus->write8(0xDF01, 0x90);
        int cycles = 0;
        while (reu->dmaActive()) cycles += desc->schedulerStep(*desc);
        return cycles;
    };
    EXPECT_EQ(copy(0x0B), 1000);
    // 1000 cycles span about 16 lines: two badlines, 43 cycles each
    const int on = copy(0x1B);
    EXPECT_TRUE(on >= 1000 + 2 * 40 && on <= 1000 + 3 * 43);
    delete desc;
}

namespace {
// How many times "READY." is on the C64's screen
int readyCount(IBus* bus) {
    static const uint8_t READY[] = {18, 5, 1, 4, 25, 46};   // screen codes
    int n = 0;
    for (uint16_t a = 0x0400; a + 6 <= 0x07E8; ++a) {
        bool m = true;
        for (int i = 0; i < 6 && m; ++i) m = (bus->peek8((uint16_t)(a + i)) & 0x7F) == READY[i];
        n += m;
    }
    return n;
}

// Type `text` through the KERNAL's keyboard buffer, 10 keys at a time
void typeKeys(MachineDescriptor* desc, IBus* bus, const std::string& text, uint64_t& cycles) {
    for (size_t at = 0; at < text.size();) {
        while (bus->peek8(0xC6) != 0) cycles += (uint64_t)desc->schedulerStep(*desc);
        const size_t n = std::min<size_t>(10, text.size() - at);
        for (size_t i = 0; i < n; ++i) bus->write8((uint16_t)(0x0277 + i), (uint8_t)text[at + i]);
        bus->write8(0xC6, (uint8_t)n);
        at += n;
    }
}

// One of VICE's "exitcode" test programs on a PAL C64, as VICE's testbench
// runs it: power on, autostart the PRG (injected, then RUN), and wait for the
// debug cart at $D7FF. The exit code, or -1 if none came within `limit`
// cycles of power on.
// `expansion` is "" or an expansion port device and its size ("reu", "512K").
// `disk` is a disk image for drive 8 (the list's "mountd64:", "mountg64:", "mountp64:") or a folder
// it serves: the PRG is then loaded from it through the KERNAL,
// LOAD"<NAME>",8,1 and RUN, as VICE's disk autostart does. `loadName` is the
// file's name there (default: the PRG's, without its extension, in capitals).
// `trueDrive`: drive 8 is a true 1541 (Drive1541) on CIA2 port A, the list's
// drive/ and vdrive/ programs.
int runViceExitcodeTest(const std::string& prgPath, uint64_t limit,
                        const std::string& expansion = "", const std::string& size = "",
                        bool newCia = false, const std::string& disk = "",
                        const std::string& loadName = "", bool trueDrive = false) {
    std::ifstream f(prgPath, std::ios::binary);
    if (!f) return -2;
    std::vector<uint8_t> prg((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (prg.size() < 3) return -2;
    auto* desc = MachineRegistry::instance().createMachine("c64");
    if (!desc) return -3;
    std::string err;
    const bool reu = expansion == "reu";
    if (!expansion.empty() && !desc->expansionSlot("port")->install(expansion, size, err)) { delete desc; return -3; }
    // REU/reutiming2's references come from a C64C, but for the -m2 programs'
    // (a breadbin); Denise's test runner picks the board the same way
    if (reu && prgPath.find("reutiming2") != std::string::npos && prgPath.find("m2.") == std::string::npos) {
        IOHandler* r = desc->ioRegistry->findHandler("REU");
        if (!r || !r->setOption("glue", "c64c", err)) { delete desc; return -3; }
    }
    if (newCia) {                          // the 6526A (C64C)
        for (const char* n : {"CIA1", "CIA2"}) {
            IOHandler* c = desc->ioRegistry->findHandler(n);
            if (!c || !c->setOption("model", "6526A", err)) { delete desc; return -3; }
        }
    }
    // Programs write to their disks (drive/format formats it): a copy
    std::string diskPath = disk;
    if (!disk.empty() && (disk.find(".d64") != std::string::npos || disk.find(".g64") != std::string::npos ||
                           disk.find(".p64") != std::string::npos)) {
        ::mkdir("/tmp/mmemu_vice_drive8", 0700);
        diskPath = "/tmp/mmemu_vice_drive8/" + std::to_string((long)getpid()) + "-" + disk.substr(disk.find_last_of('/') + 1);
        std::ifstream in(disk, std::ios::binary);
        std::ofstream out(diskPath, std::ios::binary);
        out << in.rdbuf();
    }
    std::unique_ptr<Drive1541> drive;
    if (trueDrive) {
        drive = std::make_unique<Drive1541>(8);
        IOHandler* cia2 = desc->ioRegistry->findHandler("CIA2");
        if (!drive->romLoaded() || !cia2) { delete desc; return -3; }
        drive->setClockHz(985248);
        cia2->setPortADevice(drive.get());
        desc->ioRegistry->registerHandler(drive.get());
        if (!disk.empty() && !drive->mountDisk(8, diskPath)) { delete desc; return -2; }
    } else if (!disk.empty() && !desc->ioRegistry->mountDisk(8, diskPath)) { delete desc; return -2; }
    if (disk.empty() && !trueDrive) {
        // Drive 8 otherwise serves the working directory, and some programs
        // save there (REU/quickreutest's log): give it a scratch folder
        static const std::string scratch = "/tmp/mmemu_vice_drive8";
        ::mkdir(scratch.c_str(), 0700);
        desc->ioRegistry->mountDisk(8, scratch);
    }
    DebugCart cart;
    desc->ioRegistry->registerHandler(&cart);
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    uint64_t cycles = 0;
    while (cycles < 2500000) cycles += (uint64_t)desc->schedulerStep(*desc);   // to READY.
    if (!disk.empty()) {
        std::string name = loadName;
        if (name.empty()) {
            name = prgPath.substr(prgPath.find_last_of('/') + 1);
            name = name.substr(0, name.find_last_of('.'));
            for (char& c : name) c = (char)toupper((unsigned char)c);
        }
        const int ready = readyCount(bus);
        typeKeys(desc, bus, "LOAD\"" + name + "\",8,1\r", cycles);
        while (readyCount(bus) <= ready && cycles < limit) cycles += (uint64_t)desc->schedulerStep(*desc);
        typeKeys(desc, bus, "RUN\r", cycles);
    } else {
    const uint16_t load = (uint16_t)(prg[0] | (prg[1] << 8));
    const uint16_t end = (uint16_t)(load + prg.size() - 2);
    for (size_t i = 2; i < prg.size(); ++i) bus->write8((uint16_t)(load + i - 2), prg[i]);
    for (uint16_t p : {0x2D, 0x2F, 0x31, 0xAE}) {        // VARTAB, ARYTAB, STREND, the load end
        bus->write8(p, (uint8_t)end);
        bus->write8(p + 1, (uint8_t)(end >> 8));
    }
    // VICE's testbench autostarts a PRG from drive 8, which leaves the
    // KERNAL's device number (FA) at 8 (general/fuxxortest/test-fuxxored
    // talks to the drive it was loaded from)
    bus->write8(0xBA, 8);
    const char* run = "RUN\r";
    for (int i = 0; i < 4; ++i) bus->write8(0x0277 + i, (uint8_t)run[i]);
    bus->write8(0xC6, 4);
    }
    while (!cart.written() && cycles < limit) cycles += (uint64_t)desc->schedulerStep(*desc);
    const int code = cart.written() ? cart.code() : -1;
    if (std::getenv("MMEMU_VICE_RUN")) printf("  %llu cycles\n", (unsigned long long)cycles);
    if (code != 0 && std::getenv("MMEMU_VICE_SCREEN")) {      // what a failing program printed
        for (int r = 0; r < 25; ++r) {
            std::string line;
            for (int c = 0; c < 40; ++c) {
                const uint8_t v = bus->peek8((uint16_t)(0x0400 + r * 40 + c)) & 0x7F;
                line += v == 0 ? '@' : v < 27 ? (char)('A' + v - 1) : v >= 32 && v < 64 ? (char)v : '.';
            }
            if (line.find_first_not_of(' ') != std::string::npos) printf("    | %s\n", line.c_str());
        }
    }
    if (code != 0 || std::getenv("MMEMU_VICE_RUN")) {
        if (const char* dump = std::getenv("MMEMU_VICE_DUMP")) {   // the 64K as the CPU sees it, for diffing
            std::ofstream out(dump, std::ios::binary);
            for (uint32_t a = 0; a < 0x10000; ++a) out.put((char)bus->peek8(a));
        }
    }
    desc->ioRegistry->unregisterHandler(&cart);
    if (drive) { drive->ejectDisk(8); desc->ioRegistry->unregisterHandler(drive.get()); }
    delete desc;
    if (diskPath != disk) std::remove(diskPath.c_str());
    return code;
}
}  // namespace

// The C64's drive 8 on CIA2 port A (#348): a bit the DDR leaves as an input
// floats high, so its 7406 pulls the line low; outputs at 0 release them
TEST_CASE(c64_iec_port_undriven_bits_assert_lines) {
    IecDrive d(8);
    d.setClockHz(985248);
    d.setDdr(0x00);
    ASSERT(!d.clkLine() && !d.dataLine() && !d.atnLine());
    d.setDdr(0x3F);
    d.writePort(0x00);
    ASSERT(d.clkLine() && d.dataLine() && d.atnLine());
    d.writePort(0x10);                              // CLK out
    ASSERT(!d.clkLine() && d.dataLine());
    ASSERT_EQ((int)(d.readPort() & 0xC0), 0x80);    // CLK reads low, DATA high
}

// A KERNAL LOAD over the serial bus from drive 8 serving a host folder (#348):
// "NAME" finds name.prg, as VICE's file-system drive does
TEST_CASE(c64_kernal_load_from_drive8_folder) {
    ensureRegistriesAndLoad();
    const std::string dir = "/tmp/mmemu_test_drive8_" + std::to_string((long)getpid());
    ASSERT(::mkdir(dir.c_str(), 0700) == 0 || errno == EEXIST);
    {
        std::ofstream f(dir + "/hello.prg", std::ios::binary);
        const uint8_t prg[] = {0x00, 0xC0, 0xDE, 0xAD, 0xBE, 0xEF};    // $C000: DE AD BE EF
        f.write((const char*)prg, sizeof prg);
    }
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    ASSERT(desc->ioRegistry->mountDisk(8, dir) != nullptr);
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    uint64_t cycles = 0;
    while (cycles < 2500000) cycles += (uint64_t)desc->schedulerStep(*desc);
    const int ready = readyCount(bus);
    typeKeys(desc, bus, "LOAD\"HELLO\",8,1\r", cycles);
    while (readyCount(bus) <= ready && cycles < 20000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0xC000), 0xDE);
    EXPECT_EQ(bus->peek8(0xC003), 0xEF);
    EXPECT_EQ(bus->peek8(0xAE) | (bus->peek8(0xAF) << 8), 0xC004);   // the load's end
    delete desc;
    std::remove((dir + "/hello.prg").c_str());
    ::rmdir(dir.c_str());
}

// The C64U's drives A and B (#425): both on the serial bus; B (off by
// default) at unit 9 loads while A sits at 8; A powered off is not there
TEST_CASE(c64u_drives_a_and_b) {
    ensureRegistriesAndLoad();
    const std::string dir = "/tmp/mmemu_test_c64u_drives_" + std::to_string((long)getpid());
    ASSERT(::mkdir(dir.c_str(), 0700) == 0 || errno == EEXIST);
    {
        std::ofstream f(dir + "/hello.prg", std::ios::binary);
        const uint8_t prg[] = {0x00, 0xC0, 0xDE, 0xAD, 0xBE, 0xEF};
        f.write((const char*)prg, sizeof prg);
    }
    auto* desc = MachineRegistry::instance().createMachine("c64u");
    ASSERT(desc != nullptr);
    IOHandler* a = desc->ioRegistry->findHandler("DriveA");
    IOHandler* b = desc->ioRegistry->findHandler("DriveB");
    ASSERT(a != nullptr && b != nullptr);
    EXPECT_EQ(a->defaultDiskUnit(), 8);
    EXPECT_EQ(b->defaultDiskUnit(), -1);            // off, as the firmware starts it
    std::string err;
    ASSERT(b->setOption("power", "on", err));
    ASSERT(desc->ioRegistry->mountDisk(9, dir) != nullptr);
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    uint64_t cycles = 0;
    while (cycles < 2500000) cycles += (uint64_t)desc->schedulerStep(*desc);
    int ready = readyCount(bus);
    typeKeys(desc, bus, "LOAD\"HELLO\",9,1\r", cycles);
    while (readyCount(bus) <= ready && cycles < 20000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0xC000), 0xDE);
    EXPECT_EQ(bus->peek8(0xC003), 0xEF);
    // Drive A off: nobody answers for unit 8. Drive B acknowledges the ATN
    // bytes, so the LISTEN goes through, but the first byte of the name finds
    // DATA released: ST has $80 (device not present) and nothing is loaded
    // (the KERNAL then waits in the TALK turnaround for a talker)
    bus->write8(0xC000, 0x00);
    ASSERT(desc->ioRegistry->mountDisk(8, dir) != nullptr);
    ASSERT(a->setOption("power", "off", err));
    ready = readyCount(bus);
    typeKeys(desc, bus, "NEW\r", cycles);                // the load,1 left BASIC's pointers at $C004
    while (readyCount(bus) <= ready && cycles < 40000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    typeKeys(desc, bus, "LOAD\"HELLO\",8,1\r", cycles);
    for (uint64_t n = 0; n < 3000000;) n += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0xC000), 0x00);
    EXPECT_TRUE(bus->peek8(0x90) & 0x80);
    delete desc;
    std::remove((dir + "/hello.prg").c_str());
    ::rmdir(dir.c_str());
}

// The C64U's Software IEC drive (#425): UCI only by default (the command
// interface's target 5 reaches it, the bus doesn't), then on the bus too
TEST_CASE(c64u_software_iec) {
    ensureRegistriesAndLoad();
    const std::string dir = "/tmp/mmemu_test_c64u_softiec_" + std::to_string((long)getpid());
    ASSERT(::mkdir(dir.c_str(), 0700) == 0 || errno == EEXIST);
    {
        std::ofstream f(dir + "/hello.prg", std::ios::binary);
        const uint8_t prg[] = {0x00, 0xC0, 0xDE, 0xAD, 0xBE, 0xEF};
        f.write((const char*)prg, sizeof prg);
    }
    auto* desc = MachineRegistry::instance().createMachine("c64u");
    ASSERT(desc != nullptr);
    IOHandler* uci = desc->ioRegistry->findHandler("UCI");
    ASSERT(uci != nullptr);
    std::string err;
    ASSERT(uci->setOption("enabled", "on", err));
    ASSERT(uci->setOption("softiecFolder", dir, err));
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    EXPECT_EQ(bus->peek8(0xDF1B), 11);
    uint64_t cycles = 0;
    while (cycles < 2500000) cycles += (uint64_t)desc->schedulerStep(*desc);
    // Target 5 LOADs into RAM by DMA: LOAD_SU, then LOAD_EX
    auto command = [&](std::initializer_list<uint8_t> head, const std::string& tail) {
        for (uint8_t v : head) bus->write8(0xDF1D, v);
        for (char c : tail) bus->write8(0xDF1D, (uint8_t)c);
        bus->write8(0xDF1C, 0x01);
        std::string st;
        while (bus->read8(0xDF1C) & 0x80) bus->read8(0xDF1E);
        while (bus->read8(0xDF1C) & 0x40) st += (char)bus->read8(0xDF1F);
        bus->write8(0xDF1C, 0x02);
        return st;
    };
    EXPECT_EQ(command({0x05, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00}, "HELLO"), std::string("\x00", 1));
    EXPECT_EQ(command({0x05, 0x11, 0x01, 0x00}, ""), std::string("\x00\x04\xC0", 3));
    EXPECT_EQ(bus->peek8(0xC000), 0xDE);
    EXPECT_EQ(bus->peek8(0xC003), 0xEF);
    // The KERNAL's LOAD from unit 11 once the drive is on the bus too (UCI
    // only, it isn't: a LOAD from it waits as for any absent unit while
    // drive A acknowledges the ATN bytes)
    IOHandler* soft = desc->ioRegistry->findHandler("SoftIEC");
    ASSERT(soft != nullptr);
    EXPECT_EQ(soft->defaultDiskUnit(), -1);                 // powered off: not on the bus
    bus->write8(0xC000, 0x00);
    ASSERT(uci->setOption("softiec", "on", err));
    EXPECT_EQ(soft->defaultDiskUnit(), 11);
    int ready = readyCount(bus);
    typeKeys(desc, bus, "LOAD\"HELLO\",11,1\r", cycles);
    while (readyCount(bus) <= ready && cycles < 40000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0xC000), 0xDE);
    EXPECT_EQ(bus->peek8(0xC003), 0xEF);
    delete desc;
    std::remove((dir + "/hello.prg").c_str());
    ::rmdir(dir.c_str());
}

// A true 1541 (#341): the C64's KERNAL LOADs a file over the serial bus from
// the drive's own DOS ROM, reading GCR sectors off a D64 built here
// A D64: BAM (18/0) with ID "AB", one directory entry (18/1) for "HELLO",
// PRG at 17/0: $C000 DE AD BE EF
static void writeHelloD64(const std::string& path) {
    std::vector<uint8_t> d64(174848, 0);
    auto sector = [&](int t, int s) -> uint8_t* {
        size_t at = 0;
        for (int k = 1; k < t; ++k) at += (size_t)(k <= 17 ? 21 : k <= 24 ? 19 : k <= 30 ? 18 : 17) * 256;
        return &d64[at + (size_t)s * 256];
    };
    uint8_t* bam = sector(18, 0);
    bam[0] = 18; bam[1] = 1; bam[2] = 'A';
    for (int i = 0; i < 16; ++i) bam[0x90 + i] = 0xA0;
    std::memcpy(&bam[0x90], "TEST", 4);
    bam[0xA2] = 'A'; bam[0xA3] = 'B'; bam[0xA4] = 0xA0; bam[0xA5] = '2'; bam[0xA6] = 'A';
    uint8_t* dir = sector(18, 1);
    dir[0] = 0; dir[1] = 0xFF;
    dir[2] = 0x82; dir[3] = 17; dir[4] = 0;                 // PRG at 17/0
    for (int i = 0; i < 16; ++i) dir[5 + i] = 0xA0;
    std::memcpy(&dir[5], "HELLO", 5);
    dir[30] = 1;                                            // 1 block
    uint8_t* f = sector(17, 0);
    const uint8_t prg[] = {0x00, 0xC0, 0xDE, 0xAD, 0xBE, 0xEF};
    f[0] = 0; f[1] = (uint8_t)(1 + sizeof prg);              // the last byte's index
    std::memcpy(&f[2], prg, sizeof prg);
    std::ofstream o(path, std::ios::binary);
    o.write((const char*)d64.data(), (std::streamsize)d64.size());
}

TEST_CASE(c64_true_drive_kernal_load) {
    ensureRegistriesAndLoad();
    const std::string path = "/tmp/mmemu_test_truedrive_" + std::to_string((long)getpid()) + ".d64";
    writeHelloD64(path);
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    Drive1541 drive(8);
    ASSERT(drive.romLoaded());
    drive.setClockHz(985248);
    IOHandler* cia2 = desc->ioRegistry->findHandler("CIA2");
    ASSERT(cia2 != nullptr);
    cia2->setPortADevice(&drive);
    desc->ioRegistry->registerHandler(&drive);
    ASSERT(drive.mountDisk(8, path));
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    uint64_t cycles = 0;
    while (cycles < 2500000) cycles += (uint64_t)desc->schedulerStep(*desc);
    const int ready = readyCount(bus);
    typeKeys(desc, bus, "LOAD\"HELLO\",8,1\r", cycles);
    while (readyCount(bus) <= ready && cycles < 30000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0xC000), 0xDE);
    EXPECT_EQ(bus->peek8(0xC003), 0xEF);
    EXPECT_EQ(bus->peek8(0xAE) | (bus->peek8(0xAF) << 8), 0xC004);
    EXPECT_EQ(bus->peek8(0x90) & 0xBF, 0);                  // ST: no error (EOI only)
    drive.ejectDisk(8);
    desc->ioRegistry->unregisterHandler(&drive);
    delete desc;
    std::remove(path.c_str());
}

// The C64U's drive A as a true 1541 (#425, "mode true"): the KERNAL loads
// from its D64 through the drive's own DOS ROM, while drive B (mmsim's own
// drive, unit 9) shares the bus and loads from a folder
TEST_CASE(c64u_true_drive_mode) {
    ensureRegistriesAndLoad();
    const std::string dir = "/tmp/mmemu_test_c64u_true_" + std::to_string((long)getpid());
    ASSERT(::mkdir(dir.c_str(), 0700) == 0 || errno == EEXIST);
    const std::string path = dir + "/disk.d64";
    writeHelloD64(path);
    {
        std::ofstream f(dir + "/other.prg", std::ios::binary);
        const uint8_t prg[] = {0x00, 0xC1, 0x12, 0x34};    // $C100: 12 34
        f.write((const char*)prg, sizeof prg);
    }
    auto* desc = MachineRegistry::instance().createMachine("c64u");
    ASSERT(desc != nullptr);
    IOHandler* a = desc->ioRegistry->findHandler("DriveA");
    IOHandler* b = desc->ioRegistry->findHandler("DriveB");
    ASSERT(a != nullptr && b != nullptr);
    std::string err;
    if (!a->setOption("mode", "true", err)) {                // no DOS ROM here
        printf("  (skipped: %s)\n", err.c_str());
        delete desc;
        return;
    }
    // The type picks the true drive's model; a D64 makes a 1581 a 1541
    std::string line;
    ASSERT(a->setOption("type", "1581", err));
    a->deviceCommand("drives", {}, line);
    EXPECT_TRUE(line.find(", 1581,") != std::string::npos);
    EXPECT_TRUE(!a->mountDisk(8, dir));                     // no host folders
    ASSERT(a->mountDisk(8, path));
    line.clear();
    a->deviceCommand("drives", {}, line);
    EXPECT_TRUE(line.find(", 1541,") != std::string::npos);
    ASSERT(b->setOption("power", "on", err));
    ASSERT(b->mountDisk(9, dir));
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    uint64_t cycles = 0;
    while (cycles < 2500000) cycles += (uint64_t)desc->schedulerStep(*desc);
    int ready = readyCount(bus);
    typeKeys(desc, bus, "LOAD\"HELLO\",8,1\r", cycles);
    while (readyCount(bus) <= ready && cycles < 30000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0xC000), 0xDE);
    EXPECT_EQ(bus->peek8(0xC003), 0xEF);
    EXPECT_EQ(bus->peek8(0x90) & 0xBF, 0);
    ready = readyCount(bus);
    typeKeys(desc, bus, "NEW\r", cycles);
    while (readyCount(bus) <= ready && cycles < 40000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    ready = readyCount(bus);
    typeKeys(desc, bus, "LOAD\"OTHER\",9,1\r", cycles);
    const uint64_t until = cycles + 20000000;
    while (readyCount(bus) <= ready && cycles < until) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0xC100), 0x12);
    EXPECT_EQ(bus->peek8(0xC101), 0x34);
    // Back to mmsim's own drive: it takes the D64 over
    ASSERT(a->setOption("mode", "dos", err));
    EXPECT_TRUE(a->getMountedDiskPath(8) == path);
    delete desc;
    std::remove(path.c_str());
    std::remove((dir + "/other.prg").c_str());
    ::rmdir(dir.c_str());
}

// A D71 (#425): side 0 as writeHelloD64's but for the double-sided flag
// (BAM byte 3) and HELLO's block on track 53 (side 1's track 18)
static void writeHelloD71(const std::string& path) {
    std::vector<uint8_t> d71(2 * 174848, 0);
    auto sector = [&](int t, int s) -> uint8_t* {
        size_t at = 0;
        for (int k = 1; k < t; ++k) {
            const int z = (k - 1) % 35 + 1;
            at += (size_t)(z <= 17 ? 21 : z <= 24 ? 19 : z <= 30 ? 18 : 17) * 256;
        }
        return &d71[at + (size_t)s * 256];
    };
    uint8_t* bam = sector(18, 0);
    bam[0] = 18; bam[1] = 1; bam[2] = 'A'; bam[3] = 0x80;    // double-sided
    for (int i = 0; i < 16; ++i) bam[0x90 + i] = 0xA0;
    std::memcpy(&bam[0x90], "TEST", 4);
    bam[0xA2] = 'A'; bam[0xA3] = 'B'; bam[0xA4] = 0xA0; bam[0xA5] = '2'; bam[0xA6] = 'A';
    uint8_t* dir = sector(18, 1);
    dir[0] = 0; dir[1] = 0xFF;
    dir[2] = 0x82; dir[3] = 53; dir[4] = 0;                 // PRG at 53/0
    for (int i = 0; i < 16; ++i) dir[5 + i] = 0xA0;
    std::memcpy(&dir[5], "HELLO", 5);
    dir[30] = 1;
    uint8_t* f = sector(53, 0);
    const uint8_t prg[] = {0x00, 0xC0, 0xDE, 0xAD, 0xBE, 0xEF};
    f[0] = 0; f[1] = (uint8_t)(1 + sizeof prg);
    std::memcpy(&f[2], prg, sizeof prg);
    std::ofstream o(path, std::ios::binary);
    o.write((const char*)d71.data(), (std::streamsize)d71.size());
}

// A D81 (#425): header 40/0 ("TEST", ID "AB"), BAM 40/1-2 (all free but the
// directory track's first four sectors and 39/0), directory 40/3 with
// HELLO at 39/0: $C000 DE AD BE EF
static void writeHelloD81(const std::string& path) {
    std::vector<uint8_t> d81(819200, 0);
    auto sector = [&](int t, int s) -> uint8_t* { return &d81[((size_t)(t - 1) * 40 + (size_t)s) * 256]; };
    uint8_t* h = sector(40, 0);
    h[0] = 40; h[1] = 3; h[2] = 'D';
    for (int i = 4; i < 0x1D; ++i) h[i] = 0xA0;
    std::memcpy(&h[4], "TEST", 4);
    h[0x16] = 'A'; h[0x17] = 'B'; h[0x19] = '3'; h[0x1A] = 'D';
    for (int part = 0; part < 2; ++part) {
        uint8_t* b = sector(40, 1 + part);
        b[0] = part ? 0 : 40; b[1] = part ? 0xFF : 2;
        b[2] = 'D'; b[3] = 0xBB; b[4] = 'A'; b[5] = 'B'; b[6] = 0xC0;
        for (int k = 0; k < 40; ++k) {
            const int t = part * 40 + k + 1;
            uint8_t* e = &b[0x10 + k * 6];
            uint64_t bits = (1ull << 40) - 1;
            if (t == 40) bits &= ~0xFull;
            if (t == 39) bits &= ~1ull;
            e[0] = (uint8_t)__builtin_popcountll(bits);
            for (int i = 0; i < 5; ++i) e[1 + i] = (uint8_t)(bits >> (8 * i));
        }
    }
    uint8_t* dir = sector(40, 3);
    dir[0] = 0; dir[1] = 0xFF;
    dir[2] = 0x82; dir[3] = 39; dir[4] = 0;
    for (int i = 0; i < 16; ++i) dir[5 + i] = 0xA0;
    std::memcpy(&dir[5], "HELLO", 5);
    dir[30] = 1;
    uint8_t* f = sector(39, 0);
    const uint8_t prg[] = {0x00, 0xC0, 0xDE, 0xAD, 0xBE, 0xEF};
    f[0] = 0; f[1] = (uint8_t)(1 + sizeof prg);
    std::memcpy(&f[2], prg, sizeof prg);
    std::ofstream o(path, std::ios::binary);
    o.write((const char*)d81.data(), (std::streamsize)d81.size());
}

// A C64 with a true drive of `model` on CIA2 loading HELLO from `path`,
// after typing `before` (a command, or empty), then typing `after`'s
// commands; true if it loaded
static bool trueDriveLoad(int model, const std::string& path, const std::string& before,
                          const std::vector<std::string>& after = {}) {
    auto* desc = MachineRegistry::instance().createMachine("c64");
    if (!desc) return false;
    Drive1541 drive(8, model);
    if (!drive.romLoaded()) { printf("  (skipped: no %s)\n", Drive1541::romPath(model).c_str()); delete desc; return true; }
    drive.setClockHz(985248);
    IOHandler* cia2 = desc->ioRegistry->findHandler("CIA2");
    cia2->setPortADevice(&drive);
    desc->ioRegistry->registerHandler(&drive);
    bool ok = drive.mountDisk(8, path);
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    uint64_t cycles = 0;
    while (cycles < 2500000) cycles += (uint64_t)desc->schedulerStep(*desc);
    int ready = readyCount(bus);
    if (!before.empty()) {
        typeKeys(desc, bus, before + "\r", cycles);
        const uint64_t until = cycles + 30000000;
        while (readyCount(bus) <= ready && cycles < until) cycles += (uint64_t)desc->schedulerStep(*desc);
        ready = readyCount(bus);
    }
    typeKeys(desc, bus, "LOAD\"HELLO\",8,1\r", cycles);
    const uint64_t until = cycles + 40000000;
    while (readyCount(bus) <= ready && cycles < until) cycles += (uint64_t)desc->schedulerStep(*desc);
    ok = ok && bus->peek8(0xC000) == 0xDE && bus->peek8(0xC003) == 0xEF && (bus->peek8(0x90) & 0xBF) == 0;
    for (const std::string& cmd : after) {
        ready = readyCount(bus);
        typeKeys(desc, bus, cmd + "\r", cycles);
        const uint64_t end = cycles + 60000000;
        while (readyCount(bus) <= ready && cycles < end) cycles += (uint64_t)desc->schedulerStep(*desc);
    }
    // A second more for the drive to finish (a D81 goes back half a second
    // after the last write)
    for (const uint64_t end = cycles + 1500000; cycles < end;) cycles += (uint64_t)desc->schedulerStep(*desc);
    drive.ejectDisk(8);
    desc->ioRegistry->unregisterHandler(&drive);
    delete desc;
    return ok;
}

static bool fileHas(const std::string& path, const std::string& what) {
    std::ifstream f(path, std::ios::binary);
    const std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return all.find(what) != std::string::npos;
}

// A true 1571 (#425): from a D64 in 1541 mode, as a C64 starts it; a D71's
// side 1 once "U0>M1" puts it in 1571 mode (in 1541 mode track 53 is out of
// range, so the load fails)
TEST_CASE(c64_true_1571_kernal_load) {
    ensureRegistriesAndLoad();
    const std::string d64 = "/tmp/mmemu_test_true1571_" + std::to_string((long)getpid()) + ".d64";
    const std::string d71 = "/tmp/mmemu_test_true1571_" + std::to_string((long)getpid()) + ".d71";
    writeHelloD64(d64);
    writeHelloD71(d71);
    EXPECT_TRUE(trueDriveLoad(1571, d64, ""));
    EXPECT_TRUE(!trueDriveLoad(1571, d71, ""));
    EXPECT_TRUE(trueDriveLoad(1571, d71, "OPEN1,8,15,\"U0>M1\":CLOSE1", {"NEW", "SAVE\"NEWFILE\",8"}));
    EXPECT_TRUE(fileHas(d71, "NEWFILE\xA0"));            // written back into the D71
    std::remove(d64.c_str());
    std::remove(d71.c_str());
}

// A true 1581 (#425): the KERNAL loads from a D81 through the 1581's DOS,
// its CIA and WD1772
TEST_CASE(c64_true_1581_kernal_load) {
    ensureRegistriesAndLoad();
    const std::string d81 = "/tmp/mmemu_test_true1581_" + std::to_string((long)getpid()) + ".d81";
    writeHelloD81(d81);
    EXPECT_TRUE(trueDriveLoad(1581, d81, "", {"NEW", "SAVE\"NEWFILE\",8"}));
    EXPECT_TRUE(fileHas(d81, "NEWFILE\xA0"));            // the WD1772's writes reach the D81
    std::remove(d81.c_str());
}

// A true 1581 takes a DMK (#552): raw MFM tracks, here the D81's; it loads
// and saves, and the save reaches the DMK
TEST_CASE(c64_true_1581_dmk) {
    ensureRegistriesAndLoad();
    const std::string d81 = "/tmp/mmemu_test_true1581dmk_" + std::to_string((long)getpid()) + ".d81";
    const std::string dmk = "/tmp/mmemu_test_true1581dmk_" + std::to_string((long)getpid()) + ".dmk";
    writeHelloD81(d81);
    auto disk = FloppyDisk::load(d81, nullptr, FloppyFormat::D81);
    ASSERT(disk != nullptr);
    ASSERT(disk->saveAs(dmk, FloppyFormat::DMK));
    EXPECT_TRUE(trueDriveLoad(1581, dmk, "", {"NEW", "SAVE\"NEWFILE\",8"}));
    auto back = FloppyDisk::load(dmk, nullptr, FloppyFormat::DMK);
    ASSERT(back != nullptr);
    bool found = false;
    for (int s = 1; s <= 10 && !found; ++s) {
        std::vector<uint8_t> sec;
        if (back->readSector(39, 1, s, sec))                 // track 40's directory (sectors 3-...: side 1 head)
            found = std::string(sec.begin(), sec.end()).find("NEWFILE\xA0") != std::string::npos;
        if (!found && back->readSector(39, 0, s, sec))
            found = std::string(sec.begin(), sec.end()).find("NEWFILE\xA0") != std::string::npos;
    }
    EXPECT_TRUE(found);
    std::remove(d81.c_str());
    std::remove(dmk.c_str());
}

// The C64U's drive A in true mode (#425): a D81 makes it a true 1581, which
// loads; a D71 a true 1571
TEST_CASE(c64u_true_drive_models) {
    ensureRegistriesAndLoad();
    const std::string d81 = "/tmp/mmemu_test_c64u_1581_" + std::to_string((long)getpid()) + ".d81";
    writeHelloD81(d81);
    auto* desc = MachineRegistry::instance().createMachine("c64u");
    ASSERT(desc != nullptr);
    IOHandler* a = desc->ioRegistry->findHandler("DriveA");
    ASSERT(a != nullptr);
    std::string err, line;
    if (!a->setOption("mode", "true", err)) { printf("  (skipped: %s)\n", err.c_str()); delete desc; return; }
    ASSERT(a->mountDisk(8, d81));
    a->deviceCommand("drives", {}, line);
    EXPECT_TRUE(line.find(", 1581, true drive") != std::string::npos);
    desc->onReset(*desc);
    IBus* bus = desc->buses[0].bus;
    uint64_t cycles = 0;
    while (cycles < 2500000) cycles += (uint64_t)desc->schedulerStep(*desc);
    const int ready = readyCount(bus);
    typeKeys(desc, bus, "LOAD\"HELLO\",8,1\r", cycles);
    while (readyCount(bus) <= ready && cycles < 40000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0xC000), 0xDE);
    EXPECT_EQ(bus->peek8(0xC003), 0xEF);
    EXPECT_EQ(bus->peek8(0x90) & 0xBF, 0);
    // Back to mmsim's own drive: it takes the D81 over, still a 1581
    ASSERT(a->setOption("mode", "dos", err));
    EXPECT_TRUE(a->getMountedDiskPath(8) == d81);
    line.clear();
    a->deviceCommand("drives", {}, line);
    EXPECT_TRUE(line.find(", 1581, disk") != std::string::npos);
    delete desc;
    std::remove(d81.c_str());
}

// Programs mmsim won't change for: each with why it fails here (counted as
// "won't do", not as failures; MMEMU_VICE_RUN still runs them)
struct ViceWontDo { const char* prg; const char* why; };
const ViceWontDo VICE_WONT_DO[] = {
    // #346: reads all 0, as the real C64 does, but its LDA $DC0D poll loop
    // meets the old 6526's timer B bug (an ICR read the cycle before TB
    // underflows drops the flag; cia8 has hardware references for it in
    // cascade mode too) on 8 of its underflows, each another full cascade
    // period: 1.74G cycles against a 1.5G limit that only fits with none.
    // VICE fits because its cascade alarm is computed from TB's last lazy
    // update (the previous ICR read), so rdi == rclk - 1 never matches in
    // this loop; the Ultimate 64 times out as mmsim does.
    {"REU/floatingbus/floating3b.prg",
     "the old CIA's timer B bug, real in cascade mode, costs 8 extra cascade periods; "
     "the 1.5G limit is VICE-calibrated (#346)"},
};

// VICE's exit-code test programs (#304), from VICE's testprogs tree: set
// MMEMU_VICE_TESTPROGS to its root (with testbench/c64-testlist.in) and,
// optionally, MMEMU_VICE_FILTER to a part of the program paths to run. Only
// PAL programs without other hardware than an REU. Skipped without the tree.
TEST_CASE(c64_vice_testprogs) {
    const char* root = std::getenv("MMEMU_VICE_TESTPROGS");
    if (!root) return;
    const char* filter = std::getenv("MMEMU_VICE_FILTER");
    // MMEMU_VICE_SHARD=k/n: only every n-th program from the k-th (0..n-1), to
    // run the list in n processes
    int shard = 0, shards = 1, index = -1;
    if (const char* sh = std::getenv("MMEMU_VICE_SHARD")) {
        if (sscanf(sh, "%d/%d", &shard, &shards) != 2 || shards < 1) shard = 0, shards = 1;
    }
    ensureRegistriesAndLoad();
    // MMEMU_VICE_RUN=<prg>[,<cycles>]: just that program (a path under the
    // root), e.g. a "record" program whose results MMEMU_VICE_DUMP keeps
    if (const char* one = std::getenv("MMEMU_VICE_RUN")) {
        // MMEMU_VICE_RUN=<prg>[,<cycles>[,<option>...]]: options as the list's
        // (reu512k, geo512k, cia-new)
        std::vector<std::string> f;
        std::stringstream ss(one);
        for (std::string t; std::getline(ss, t, ',');) f.push_back(t);
        const std::string prg = f.empty() ? "" : f[0];
        const uint64_t limit = f.size() > 1 ? std::stoull(f[1]) : 100000000;
        std::string expansion, size, disk;
        bool newCia = false;
        for (size_t i = 2; i < f.size(); ++i) {
            const bool isReu = f[i].rfind("reu", 0) == 0, isGeo = f[i].rfind("geo", 0) == 0;
            if ((isReu || isGeo) && f[i].size() > 4 && isdigit((unsigned char)f[i][3])) {
                expansion = isReu ? "reu" : "georam";
                size = f[i].substr(3);
                for (char& c : size) c = (char)toupper((unsigned char)c);
            } else if (f[i] == "cia-new") newCia = true;
            else if (f[i].rfind("mountd64:", 0) == 0 || f[i].rfind("mountg64:", 0) == 0 ||
                     f[i].rfind("mountp64:", 0) == 0)
                disk = std::string(root) + "/" + prg.substr(0, prg.find_last_of('/') + 1) + f[i].substr(9);
        }
        const bool trueDrive = prg.rfind("drive/", 0) == 0 || prg.rfind("vdrive/", 0) == 0 ||
                               prg.find("fuxxortest") != std::string::npos || std::getenv("MMEMU_VICE_TRUEDRIVE");
        const int code = runViceExitcodeTest(std::string(root) + "/" + prg, limit, expansion, size, newCia, disk, "", trueDrive);
        printf("  vice %-60s %s (%d)\n", prg.c_str(), code == 0 ? "pass" : "FAIL", code);
        return;
    }
    std::ifstream list(std::string(root) + "/testbench/c64-testlist.in");
    ASSERT(list.good());
    std::string line;
    int passed = 0, failed = 0, wontDo = 0;
    while (std::getline(list, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::stringstream ss(line);
        for (std::string s; std::getline(ss, s, ',');) f.push_back(s);
        if (f.size() < 4 || f[2] != "exitcode") continue;
        bool ok = true, newCia = false;
        std::string expansion, size, diskFile, loadName;
        for (size_t i = 4; i < f.size(); ++i) {
            // "reu512k", "reu16m", "geo512k": the expansion and its size
            const bool isReu = f[i].rfind("reu", 0) == 0, isGeo = f[i].rfind("geo", 0) == 0;
            if ((isReu || isGeo) && f[i].size() > 4 && isdigit((unsigned char)f[i][3])) {
                expansion = isReu ? "reu" : "georam";
                size = f[i].substr(3);
                for (char& c : size) c = (char)toupper((unsigned char)c);
            }
            else if (f[i] == "cia-new") newCia = true;
            else if (f[i].rfind("mountd64:", 0) == 0 || f[i].rfind("mountg64:", 0) == 0 ||
                     f[i].rfind("mountp64:", 0) == 0) diskFile = f[i].substr(9);
            else if (f[i].rfind("comment:load the test using \"", 0) == 0) {
                // A program that must be LOADed by name (C64/autostart/defaults
                // checks what the KERNAL's load leaves behind): from the disk,
                // or else from its folder on drive 8
                const size_t q = f[i].find('"') + 1;
                loadName = f[i].substr(q, f[i].find('"', q) - q);
            }
            else if (f[i] == "vicii-pal" || f[i] == "cia-old" || f[i] == "sid-old" ||
                     f[i].rfind("warn:", 0) == 0 || f[i].rfind("comment:", 0) == 0) {}
            else ok = false;               // NTSC, other carts, drives, CIA models...
        }
        // The list's directory may lack its "/" ("../general/fuxxortest,...")
        if (!f[0].empty() && f[0].back() != '/') f[0] += '/';
        const std::string path = std::string(root) + "/testbench/" + f[0] + f[1];
        if (!ok || (filter && path.find(filter) == std::string::npos)) continue;
        if (++index % shards != shard) continue;
        const ViceWontDo* skip = nullptr;
        for (const auto& w : VICE_WONT_DO) {
            const std::string p = w.prg;
            if (path.size() >= p.size() && path.compare(path.size() - p.size(), p.size(), p) == 0) skip = &w;
        }
        if (skip) {
            ++wontDo;
            printf("  vice %-60s won't do: %s\n", (f[0] + f[1]).c_str(), skip->why);
            continue;
        }
        const std::string dir = std::string(root) + "/testbench/" + f[0];
        const std::string disk = !diskFile.empty() ? dir + diskFile : !loadName.empty() ? dir : "";
        // VICE runs them all with its true drive; here the ones that talk to it
        const bool trueDrive = f[0].find("/drive/") != std::string::npos || f[0].find("/vdrive/") != std::string::npos ||
                               f[0].find("/fuxxortest") != std::string::npos ||
                               (std::getenv("MMEMU_VICE_TRUEDRIVE") && !disk.empty());
        const int code = runViceExitcodeTest(path, std::stoull(f[3]), expansion, size, newCia, disk, loadName, trueDrive);
        if (code == 0) ++passed; else ++failed;
        printf("  vice %-60s %s (%d)\n", (f[0] + f[1] + (diskFile.empty() ? "" : " +" + diskFile)).c_str(),
               code == 0 ? "pass" : "FAIL", code);
    }
    printf("  vice testprogs: %d passed, %d failed, %d won't do\n", passed, failed, wontDo);
    EXPECT_EQ(failed, 0);
}

// A banked cartridge through `cart` (#425): an Ocean CRT whose bank 0
// autostarts (CBM80), switches to bank 1 with $DE00 and runs on there,
// copying bank 1's mark to the screen
// The cbm-loader plugin's .crt factory (the test binary loads no plugins)
static void registerCrtFactory() {
    static bool registered = false;
    if (registered) return;
    registered = true;
    ImageLoaderRegistry::instance().registerCartridgeHandler("crt", [](const std::string& p) -> std::unique_ptr<ICartridgeHandler> {
        auto h = std::make_unique<CbmCartridgeHandler>(p);
        if (!h->valid()) return nullptr;
        return h;
    });
}

static void oceanCartBoots(const std::string& id) {
    ensureRegistriesAndLoad();
    const std::string path = "/tmp/mmemu_test_ocean_" + id + "_" + std::to_string((long)getpid()) + ".crt";
    {
        std::vector<uint8_t> f(0x40, 0);
        memcpy(f.data(), "C64 CARTRIDGE   ", 16);
        f[0x13] = 0x40; f[0x14] = 1;                         // header length, version 1.0
        f[0x17] = 5;                                         // Ocean type 1
        f[0x18] = 0; f[0x19] = 1;                            // EXROM low
        memcpy(&f[0x20], "OCEAN TEST", 10);
        for (int bank = 0; bank < 2; bank++) {
            std::vector<uint8_t> rom(0x2000, 0xEA);
            if (bank == 0) {
                const uint8_t boot[] = {0x09, 0x80, 0x09, 0x80, 0xC3, 0xC2, 0xCD, 0x38, 0x30,
                                        0x78, 0xA9, 0x01, 0x8D, 0x00, 0xDE};   // SEI; LDA #1; STA $DE00
                memcpy(rom.data(), boot, sizeof boot);
            } else {
                const uint8_t cont[] = {0xAD, 0xF0, 0x9F, 0x8D, 0x00, 0x04,    // LDA $9FF0; STA $0400
                                        0x4C, 0x15, 0x80};                     // JMP $8015
                memcpy(rom.data() + 0x0F, cont, sizeof cont);
                rom[0x1FF0] = 0x42;
            }
            const uint8_t chipHdr[16] = {'C', 'H', 'I', 'P', 0, 0, 0x20, 0x10, 0, 0, 0, (uint8_t)bank, 0x80, 0, 0x20, 0};
            f.insert(f.end(), chipHdr, chipHdr + 16);
            f.insert(f.end(), rom.begin(), rom.end());
        }
        std::ofstream o(path, std::ios::binary);
        o.write((const char*)f.data(), (std::streamsize)f.size());
    }
    registerCrtFactory();
    auto* desc = MachineRegistry::instance().createMachine(id);
    ASSERT(desc != nullptr);
    IBus* bus = desc->buses[0].bus;
    bool supported = false;
    ICartridgeHandler* h = ImageLoaderRegistry::instance().attachCartridge(path, bus, desc, &supported);
    ASSERT(supported && h != nullptr);
    EXPECT_EQ(h->metadata().type, std::string("C64 CRT Type 5, Ocean type 1"));
    desc->onReset(*desc);
    uint64_t cycles = 0;
    while (cycles < 300000 && bus->peek8(0x0400) != 0x42) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0x0400), 0x42);
    EXPECT_EQ(bus->peek8(0x8000), 0xEA);                     // bank 1 mapped
    // Out again: the KERNAL's own reset
    h->eject(bus);
    ImageLoaderRegistry::instance().setActiveCartridge(bus, nullptr);
    desc->onReset(*desc);
    while (cycles < 3000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_TRUE(readyCount(bus) > 0);
    delete desc;
    std::remove(path.c_str());
}

TEST_CASE(c64_ocean_cartridge_boots) { oceanCartBoots("c64"); }
TEST_CASE(c64u_ocean_cartridge_boots) { oceanCartBoots("c64u"); }

// An Action Replay (one 8 KB bank) whose program counts at $0402; the freeze
// button's NMI switches it in as Ultimax, so the vector at $FFFA comes from
// its ROM ($1FFA); the handler marks $0401 and returns with $DE00 = $40
// (unfreeze, 8 KB mode)
static void actionReplayFreezes(const std::string& id) {
    ensureRegistriesAndLoad();
    const std::string path = "/tmp/mmemu_test_ar_" + id + "_" + std::to_string((long)getpid()) + ".crt";
    {
        std::vector<uint8_t> f(0x40, 0);
        memcpy(f.data(), "C64 CARTRIDGE   ", 16);
        f[0x13] = 0x40; f[0x14] = 1;
        f[0x17] = 1;                                         // Action Replay
        f[0x18] = 0; f[0x19] = 1;
        memcpy(&f[0x20], "AR TEST", 7);
        std::vector<uint8_t> rom(0x2000, 0xEA);
        const uint8_t boot[] = {0x09, 0x80, 0x09, 0x80, 0xC3, 0xC2, 0xCD, 0x38, 0x30,
                                0x78,                                    // SEI
                                0xA9, 0x41, 0x8D, 0x00, 0x04,            // LDA #$41; STA $0400
                                0xEE, 0x02, 0x04, 0x4C, 0x0F, 0x80};     // INC $0402; JMP $800F
        memcpy(rom.data(), boot, sizeof boot);
        const uint8_t nmi[] = {0xA9, 0x46, 0x8D, 0x01, 0x04,             // LDA #$46; STA $0401
                               0xA9, 0x40, 0x8D, 0x00, 0xDE, 0x40};      // LDA #$40; STA $DE00; RTI
        memcpy(rom.data() + 0x100, nmi, sizeof nmi);
        rom[0x1FFA] = 0x00; rom[0x1FFB] = 0x81;              // NMI -> $8100
        rom[0x1FFE] = 0x00; rom[0x1FFF] = 0x81;              // IRQ too
        const uint8_t chipHdr[16] = {'C', 'H', 'I', 'P', 0, 0, 0x20, 0x10, 0, 0, 0, 0, 0x80, 0, 0x20, 0};
        f.insert(f.end(), chipHdr, chipHdr + 16);
        f.insert(f.end(), rom.begin(), rom.end());
        std::ofstream o(path, std::ios::binary);
        o.write((const char*)f.data(), (std::streamsize)f.size());
    }
    registerCrtFactory();
    auto* desc = MachineRegistry::instance().createMachine(id);
    ASSERT(desc != nullptr);
    IBus* bus = desc->buses[0].bus;
    bool supported = false;
    ICartridgeHandler* h = ImageLoaderRegistry::instance().attachCartridge(path, bus, desc, &supported);
    ASSERT(supported && h != nullptr);
    desc->onReset(*desc);
    uint64_t cycles = 0;
    bus->write8(0x0401, 0);
    while (cycles < 300000 && bus->peek8(0x0400) != 0x41) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0x0400), 0x41);
    for (int i = 0; i < 100; i++) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0x0401), 0x00);
    ASSERT(h->freeze());
    for (int i = 0; i < 200 && bus->peek8(0x0401) != 0x46; i++) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0x0401), 0x46);
    auto* cart = static_cast<CbmCartridgeHandler*>(h)->cartridge();
    ASSERT(cart != nullptr);
    for (int i = 0; i < 20; i++) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_TRUE(!cart->frozen());
    const uint8_t before = bus->peek8(0x0402);
    for (int i = 0; i < 200; i++) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_TRUE(bus->peek8(0x0402) != before);               // back in its loop
    // Again: the NMI was released, so a second press interrupts once more
    bus->write8(0x0401, 0);
    ASSERT(h->freeze());
    for (int i = 0; i < 200 && bus->peek8(0x0401) != 0x46; i++) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0x0401), 0x46);
    h->eject(bus);
    ImageLoaderRegistry::instance().setActiveCartridge(bus, nullptr);
    delete desc;
    std::remove(path.c_str());
}

TEST_CASE(c64_action_replay_freezes) { actionReplayFreezes("c64"); }
TEST_CASE(c64u_action_replay_freezes) { actionReplayFreezes("c64u"); }

// A .crt of one type from (bank, load, 8 KB) chips
static std::string writeTestCrt(const std::string& tag, uint16_t type,
                                const std::vector<std::tuple<uint16_t, uint16_t, std::vector<uint8_t>>>& chips,
                                uint8_t subtype = 0) {
    const std::string path = "/tmp/mmemu_test_" + tag + "_" + std::to_string((long)getpid()) + ".crt";
    std::vector<uint8_t> f(0x40, 0);
    memcpy(f.data(), "C64 CARTRIDGE   ", 16);
    f[0x13] = 0x40; f[0x14] = 1;
    f[0x16] = (uint8_t)(type >> 8); f[0x17] = (uint8_t)type;
    f[0x18] = 1; f[0x19] = 1;
    f[0x1A] = subtype;
    for (const auto& [bank, load, data] : chips) {
        const uint32_t n = (uint32_t)data.size(), len = n + 0x10;
        const uint8_t h[16] = {'C', 'H', 'I', 'P', 0, (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len,
                               0, 0, (uint8_t)(bank >> 8), (uint8_t)bank,
                               (uint8_t)(load >> 8), (uint8_t)load, (uint8_t)(n >> 8), (uint8_t)n};
        f.insert(f.end(), h, h + 16);
        f.insert(f.end(), data.begin(), data.end());
    }
    std::ofstream o(path, std::ios::binary);
    o.write((const char*)f.data(), (std::streamsize)f.size());
    return path;
}

// Boot a machine with a cartridge and run until $0400 = want (or give up)
static void bootCartUntil(const std::string& id, const std::string& path, uint8_t want,
                          const std::function<void(IBus*, ICartridgeHandler*)>& check) {
    registerCrtFactory();
    auto* desc = MachineRegistry::instance().createMachine(id);
    ASSERT(desc != nullptr);
    IBus* bus = desc->buses[0].bus;
    bool supported = false;
    ICartridgeHandler* h = ImageLoaderRegistry::instance().attachCartridge(path, bus, desc, &supported);
    ASSERT(supported && h != nullptr);
    desc->onReset(*desc);
    uint64_t cycles = 0;
    while (cycles < 300000 && bus->peek8(0x0400) != want) cycles += (uint64_t)desc->schedulerStep(*desc);
    for (int i = 0; i < 100; i++) cycles += (uint64_t)desc->schedulerStep(*desc);
    EXPECT_EQ(bus->peek8(0x0400), want);
    check(bus, h);
    h->eject(bus);
    ImageLoaderRegistry::instance().setActiveCartridge(bus, nullptr);
    delete desc;
    std::remove(path.c_str());
}

// Kingsoft Business Basic starts from its $E000 ROM (Ultimax for $8000-$BFFF
// and $E000-$FFFF only, so $0400 is RAM), jumps to $8000 and switches to
// 16 KB with an IO1 read, where $A000 is its second ROM
static void businessBasicBoots(const std::string& id) {
    ensureRegistriesAndLoad();
    std::vector<uint8_t> roml(0x2000, 0xEA), romA(0x2000, 0x5A), romE(0x2000, 0xEA);
    const uint8_t e[] = {0x78, 0xA9, 0x42, 0x8D, 0x00, 0x04, 0x4C, 0x00, 0x80};   // SEI; LDA #$42; STA $0400; JMP $8000
    memcpy(romE.data(), e, sizeof e);
    romE[0x1FFC] = 0x00; romE[0x1FFD] = 0xE0;
    const uint8_t l[] = {0xAD, 0x00, 0xDE,                    // LDA $DE00: 16 KB
                         0xAD, 0x00, 0xA0, 0x8D, 0x01, 0x04,  // LDA $A000; STA $0401
                         0xAD, 0x00, 0xE0, 0x8D, 0x02, 0x04,  // LDA $E000; STA $0402 (the KERNAL)
                         0x4C, 0x0F, 0x80};
    memcpy(roml.data(), l, sizeof l);
    const auto path = writeTestCrt("bbasic_" + id, 54, {{0, 0x8000, roml}, {1, 0x8000, romA}, {2, 0x8000, romE}});
    bootCartUntil(id, path, 0x42, [](IBus* bus, ICartridgeHandler*) {
        EXPECT_EQ(bus->peek8(0x0401), 0x5A);
        EXPECT_EQ(bus->peek8(0x0402), 0x85);                  // the KERNAL's $E000
    });
}
TEST_CASE(c64_business_basic_boots) { businessBasicBoots("c64"); }
TEST_CASE(c64u_business_basic_boots) { businessBasicBoots("c64u"); }

// EXOS: its ROM is the KERNAL, reset vector and all
static void exosBoots(const std::string& id) {
    ensureRegistriesAndLoad();
    std::vector<uint8_t> rom(0x2000, 0xEA);
    const uint8_t code[] = {0x78, 0xA9, 0x45, 0x8D, 0x00, 0x04,  // SEI; LDA #$45; STA $0400
                            0xAD, 0x00, 0xA0, 0x8D, 0x01, 0x04,  // LDA $A000; STA $0401 (BASIC)
                            0x4C, 0x0C, 0xE0};
    memcpy(rom.data(), code, sizeof code);
    rom[0x1FFC] = 0x00; rom[0x1FFD] = 0xE0;
    const auto path = writeTestCrt("exos_" + id, 44, {{0, 0xE000, rom}});
    bootCartUntil(id, path, 0x45, [](IBus* bus, ICartridgeHandler*) { EXPECT_EQ(bus->peek8(0x0401), 0x94); });
}
TEST_CASE(c64_exos_boots) { exosBoots("c64"); }
TEST_CASE(c64u_exos_boots) { exosBoots("c64u"); }

// A saved .crt's chips, by (bank, load)
static std::map<std::pair<int, int>, std::vector<uint8_t>> savedChips(const std::string& path, size_t* count = nullptr) {
    CrtParser p;
    std::map<std::pair<int, int>, std::vector<uint8_t>> out;
    if (!p.parse(path)) return out;
    for (const auto& c : p.chips()) out[{c.bankNum, c.loadAddr}] = c.data;
    if (count) *count = p.chips().size();
    return out;
}

static std::vector<uint8_t> fileBytes(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// EasyFlash flash saving (#425): the Ultimate's EAPI is laid over the
// image's at $B800; a program writes the flash through it (EAPIInit,
// EAPISetBank, EAPIWriteFlash), and the save has the byte, the image's own
// EAPI back and the banks auto_mirror copied through the 1 MB
static void easyFlashSaves(const std::string& id) {
    ensureRegistriesAndLoad();
    std::vector<uint8_t> romh(0x2000, 0xFF), bank1(0x2000, 0xFF);
    const uint8_t boot[] = {0x78, 0xA2, 0xFF, 0x9A, 0xD8,                 // SEI; LDX #$FF; TXS; CLD
                            0xA2, 0x5F, 0xBD, 0x00, 0xE1, 0x9D, 0x40, 0x03,  // copy $E100.. to $0340..
                            0xCA, 0x10, 0xF7, 0x4C, 0x40, 0x03};          // ...; JMP $0340
    // As EasyFlash programs do: the EAPI copied from $B800 to RAM ($C000) and called there
    const uint8_t ram[] = {0xA9, 0x07, 0x8D, 0x02, 0xDE,                  // 16 KB: the EAPI at $B800
                           0xA2, 0x00,
                           0xBD, 0x00, 0xB8, 0x9D, 0x00, 0xC0,
                           0xBD, 0x00, 0xB9, 0x9D, 0x00, 0xC1,
                           0xBD, 0x00, 0xBA, 0x9D, 0x00, 0xC2,
                           0xE8, 0xD0, 0xEB,                              // to $C000-$C2FF
                           0x20, 0x14, 0xC0, 0xB0, 0x18,                  // JSR EAPIInit; BCS fail
                           0xA9, 0x01, 0x20, 0x86, 0xDF,                  // LDA #1; JSR EAPISetBank
                           0xA9, 0x5A, 0xA2, 0x34, 0xA0, 0x80,            // $5A to $8034
                           0x20, 0x80, 0xDF, 0xB0, 0x08,                  // JSR EAPIWriteFlash; BCS fail
                           0xA9, 0x42, 0x8D, 0x00, 0x04, 0x4C, 0x76, 0x03,
                           0xA9, 0xEE, 0x8D, 0x00, 0x04, 0x4C, 0x7E, 0x03};   // fail: $EE
    memcpy(romh.data(), boot, sizeof boot);
    memcpy(romh.data() + 0x100, ram, sizeof ram);
    const uint8_t eapi[] = {0x65, 0x61, 0x70, 0x69};                    // the image's "eapi"
    memcpy(romh.data() + 0x1800, eapi, 4);
    std::fill(romh.begin() + 0x1804, romh.begin() + 0x1B00, 0xAA);
    romh[0x1FFC] = 0x00; romh[0x1FFD] = 0xE0;
    bank1[0] = 0x01;
    const auto path = writeTestCrt("ef_" + id, 32, {{0, 0xA000, romh}, {1, 0x8000, bank1}});
    const std::string saved = path + ".saved.crt";
    bootCartUntil(id, path, 0x42, [&](IBus*, ICartridgeHandler* h) {
        auto* cart = static_cast<CbmCartridgeHandler*>(h)->cartridge();
        ASSERT(cart != nullptr);
        EXPECT_EQ(cart->rom().size(), (size_t)0x100000);
        EXPECT_EQ(cart->rom()[0x4034], 0x5A);
        EXPECT_EQ(cart->rom()[0xC034], 0xFF);                          // the mirror is a bank of its own
        EXPECT_EQ(cart->rom()[0x3804], (uint8_t)'1');                  // "eapi1541 U2(+)"
        EXPECT_TRUE(h->unsaved());
        std::string err;
        EXPECT_TRUE(h->save(saved, err));
        EXPECT_TRUE(!h->unsaved());
    });
    size_t count = 0;
    auto chips = savedChips(saved, &count);
    EXPECT_EQ(count, (size_t)64);                                       // 32 x bank 0 ROMH, 32 x bank 1 ROML
    EXPECT_EQ(chips[std::make_pair(1, 0x8000)][0x34], 0x5A);
    EXPECT_EQ(chips[std::make_pair(3, 0x8000)][0x34], 0xFF);
    EXPECT_EQ(chips[std::make_pair(0, 0xA000)][0x1804], 0xAA);          // its own EAPI
    EXPECT_TRUE(chips.find(std::make_pair(0, 0x8000)) == chips.end());  // erased: left out
    EXPECT_EQ(fileBytes(saved).size(), (size_t)(0x40 + 64 * 0x2010));
    // It loads again, patched again
    bootCartUntil(id, saved, 0x42, [](IBus*, ICartridgeHandler* h) {
        auto* cart = static_cast<CbmCartridgeHandler*>(h)->cartridge();
        ASSERT(cart != nullptr);
        EXPECT_EQ(cart->rom()[0x4034], 0x5A);
        EXPECT_EQ(cart->originalEapi().size(), (size_t)768);
    });
}
TEST_CASE(c64_easyflash_saves) { easyFlashSaves("c64"); }
TEST_CASE(c64u_easyflash_saves) { easyFlashSaves("c64u"); }

// GMod2 and Magic Desk Plus saving: the EEPROM as a $DE00 chip of the .crt
// (one added if the image had none), the MDP's store as .sram/.eeprom
static void attachAndRun(const std::string& id, const std::string& path,
                         const std::function<void(IBus*, ICartridgeHandler*)>& run) {
    registerCrtFactory();
    auto* desc = MachineRegistry::instance().createMachine(id);
    ASSERT(desc != nullptr);
    IBus* bus = desc->buses[0].bus;
    bool supported = false;
    ICartridgeHandler* h = ImageLoaderRegistry::instance().attachCartridge(path, bus, desc, &supported);
    ASSERT(supported && h != nullptr);
    run(bus, h);
    h->eject(bus);
    ImageLoaderRegistry::instance().setActiveCartridge(bus, nullptr);
    delete desc;
}

TEST_CASE(c64_cart_store_saves) {
    ensureRegistriesAndLoad();
    std::vector<uint8_t> rom(0x2000, 0xEA);
    std::string err;
    // GMod2 without an EEPROM chip: an erased 2 KB one is added
    const auto gmod = writeTestCrt("gmod2_save", 60, {{0, 0x8000, rom}});
    attachAndRun("c64u", gmod, [&](IBus*, ICartridgeHandler* h) {
        auto* cart = static_cast<CbmCartridgeHandler*>(h)->cartridge();
        ASSERT(cart != nullptr);
        EXPECT_TRUE(!h->unsaved());
        cart->eeprom().mem[5] = 0x77;
        cart->eeprom().dirty = true;
        EXPECT_TRUE(h->unsaved());
        EXPECT_TRUE(h->save("", err));                                  // over the file it came from
        EXPECT_TRUE(!h->unsaved());
    });
    auto chips = savedChips(gmod);
    EXPECT_EQ(chips[std::make_pair(0, 0xDE00)].size(), (size_t)0x800);
    EXPECT_EQ(chips[std::make_pair(0, 0xDE00)][5], 0x77);
    EXPECT_EQ(chips[std::make_pair(0, 0x8000)], rom);
    attachAndRun("c64u", gmod, [&](IBus*, ICartridgeHandler* h) {
        EXPECT_EQ(static_cast<CbmCartridgeHandler*>(h)->cartridge()->eeprom().mem[5], 0x77);
    });
    std::remove(gmod.c_str());

    // Magic Desk Plus revision 1: SRAM and an 8 KB EEPROM
    const auto mdp = writeTestCrt("mdp_save", 87, {{0, 0x8000, rom}}, 1);
    const std::string base = mdp.substr(0, mdp.size() - 4);
    std::remove((base + ".sram").c_str());
    std::remove((base + ".eeprom").c_str());
    attachAndRun("c64", mdp, [&](IBus* bus, ICartridgeHandler* h) {
        bus->write8(0xDE03, 0x20);                                      // SRAM
        bus->write8(0xDF01, 0x99);
        bus->write8(0xDE03, 0x00);                                      // EEPROM
        bus->write8(0xDF03, 0x88);
        EXPECT_TRUE(h->unsaved());
        EXPECT_TRUE(h->save("", err));
    });
    const auto sram = fileBytes(base + ".sram"), eeprom = fileBytes(base + ".eeprom");
    EXPECT_EQ(sram.size(), (size_t)0x20000);
    EXPECT_EQ(eeprom.size(), (size_t)0x2000);
    if (sram.size() > 1) EXPECT_EQ(sram[1], 0x99);
    if (eeprom.size() > 3) EXPECT_EQ(eeprom[3], 0x88);
    attachAndRun("c64", mdp, [&](IBus* bus, ICartridgeHandler*) {
        bus->write8(0xDE03, 0x20);
        EXPECT_EQ(bus->read8(0xDF01), 0x99);                            // loaded back
    });
    // No temporary files left behind
    EXPECT_TRUE(!std::ifstream(mdp + ".tmp"));
    EXPECT_TRUE(!std::ifstream(base + ".sram.tmp"));
    std::remove(mdp.c_str());
    std::remove((base + ".sram").c_str());
    std::remove((base + ".eeprom").c_str());
}

// The Ultimate's I/O beside a cartridge (#425, configure_cart): a type
// that has no room for the REU or the command interface switches them off;
// an EasyFlash moves the command interface to $DE18-$DE1F and switches it
// on. Writes to $DE00-$DFFF reach every device, as on the bus, so an REU
// beside a cartridge that leaves it room still sees its registers.
TEST_CASE(c64u_cartridge_io_rules) {
    ensureRegistriesAndLoad();
    registerCrtFactory();
    auto* desc = MachineRegistry::instance().createMachine("c64u");
    ASSERT(desc != nullptr);
    std::string err;
    ASSERT(desc->expansionSlot("port")->install("reu", "1M", err));
    U64CommandInterface* uci = nullptr;
    Reu* reu = nullptr;
    std::vector<IOHandler*> hs;
    desc->ioRegistry->enumerate(hs);
    for (auto* h : hs) {
        if (!uci) uci = dynamic_cast<U64CommandInterface*>(h);
        if (!reu) reu = dynamic_cast<Reu*>(h);
    }
    ASSERT(uci != nullptr && reu != nullptr);
    IBus* bus = desc->buses[0].bus;
    auto attach = [&](const std::string& path) {
        bool supported = false;
        ICartridgeHandler* h = ImageLoaderRegistry::instance().attachCartridge(path, bus, desc, &supported);
        if (h) desc->onReset(*desc);
        return h;
    };
    auto eject = [&](ICartridgeHandler* h) {
        h->eject(bus);
        ImageLoaderRegistry::instance().setActiveCartridge(bus, nullptr);
        desc->onReset(*desc);
    };
    auto identify = [&](uint16_t base) {
        for (uint8_t b : {0x01, 0x01}) bus->write8(base + 5, b);
        bus->write8(base + 4, 0x01);
        std::string reply;
        while ((bus->read8(base + 4) & 0x80) && reply.size() < 64) reply += (char)bus->read8(base + 6);
        bus->write8(base + 4, 0x02);
        return reply;
    };
    std::vector<uint8_t> rom(0x2000, 0xEA);

    // The menu has the command interface off: an EasyFlash needs it, at $DE1C
    const auto ef = writeTestCrt("ef_io", 32, {{0, 0x8000, rom}, {0, 0xA000, rom}});
    ICartridgeHandler* h = attach(ef);
    ASSERT(h != nullptr);
    EXPECT_TRUE(!uci->enabled() && uci->active());
    EXPECT_EQ(uci->baseAddr(), 0xDE18u);
    EXPECT_TRUE(reu->cartridgeOff());
    EXPECT_EQ(bus->read8(0xDE1D), 0xC9);
    EXPECT_EQ(identify(0xDE18), std::string("ULTIMATE-II DOS V1.2"));   // its writes get past the EasyFlash's IO1
    bus->write8(0xDF02, 0x55);                                          // the EasyFlash's RAM, not the REU
    bus->write8(0xDF1D, 0x77);
    EXPECT_EQ(bus->read8(0xDF02), 0x55);
    EXPECT_EQ(bus->read8(0xDF1D), 0x77);
    eject(h);
    EXPECT_TRUE(!uci->active());                                        // the setting again
    EXPECT_EQ(uci->baseAddr(), 0xDF18u);
    EXPECT_TRUE(!reu->cartridgeOff());

    // Ocean has $DExx only: the REU and the command interface stay
    EXPECT_TRUE(uci->setOption("enabled", "on", err));
    const auto ocean = writeTestCrt("ocean_io", 5, {{0, 0x8000, rom}, {1, 0x8000, rom}});
    h = attach(ocean);
    ASSERT(h != nullptr);
    EXPECT_TRUE(uci->active() && !reu->cartridgeOff());
    bus->write8(0xDF02, 0x34);                                          // past the cartridge to the REU
    EXPECT_EQ(bus->read8(0xDF02), 0x34);
    EXPECT_EQ(identify(0xDF18), std::string("ULTIMATE-II DOS V1.2"));
    eject(h);

    // The Action Replay has all of IO1/IO2: both off, back when it goes
    std::vector<std::tuple<uint16_t, uint16_t, std::vector<uint8_t>>> ar;
    for (uint16_t b = 0; b < 4; b++) ar.push_back({b, 0x8000, rom});
    const auto action = writeTestCrt("ar_io", 1, ar);
    h = attach(action);
    ASSERT(h != nullptr);
    EXPECT_TRUE(!uci->active() && reu->cartridgeOff());
    eject(h);
    EXPECT_TRUE(uci->active() && !reu->cartridgeOff());
    EXPECT_EQ(bus->read8(0xDF1D), 0xC9);

    delete desc;
    for (const auto& p : {ef, ocean, action}) std::remove(p.c_str());
}

// On a C64 a cartridge and an REU share the bus: the REU beside an Ocean
// cartridge gets its register writes (the cartridge used to take every
// write to $DE00-$DFFF), and nothing is switched off
TEST_CASE(c64_reu_beside_cartridge) {
    ensureRegistriesAndLoad();
    registerCrtFactory();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    std::string err;
    ASSERT(desc->expansionSlot("port")->install("reu", "512K", err));
    IBus* bus = desc->buses[0].bus;
    std::vector<uint8_t> rom(0x2000, 0xEA);
    const auto ocean = writeTestCrt("ocean_reu", 5, {{0, 0x8000, rom}, {1, 0x8000, rom}});
    bool supported = false;
    ICartridgeHandler* h = ImageLoaderRegistry::instance().attachCartridge(ocean, bus, desc, &supported);
    ASSERT(h != nullptr);
    desc->onReset(*desc);
    bus->write8(0xDF02, 0x12);
    bus->write8(0xDF03, 0x34);
    EXPECT_EQ(bus->read8(0xDF02), 0x12);
    EXPECT_EQ(bus->read8(0xDF03), 0x34);
    bus->write8(0xDE00, 0x01);                                          // the cartridge's bank
    EXPECT_EQ(bus->read8(0x8000), 0xEA);
    h->eject(bus);
    ImageLoaderRegistry::instance().setActiveCartridge(bus, nullptr);
    delete desc;
    std::remove(ocean.c_str());
}

// An REU beside a cartridge that drives I/O2 too (#557): both drive a read
// of $DF02 and the bus has the AND of them (VICE's IO collision default);
// a write reaches both
TEST_CASE(c64_reu_and_cartridge_io2_collide) {
    ensureRegistriesAndLoad();
    registerCrtFactory();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    std::string err;
    ASSERT(desc->expansionSlot("port")->install("reu", "512K", err));
    IBus* bus = desc->buses[0].bus;
    std::vector<uint8_t> rom(0x2000, 0xFF);
    rom[0x1F02] = 0xF0;                                                 // what I/O2 shows at $DF02
    rom[0x1F1F] = 0x5A;
    const auto epyx = writeTestCrt("epyx_reu", 10, {{0, 0x8000, rom}});
    bool supported = false;
    ICartridgeHandler* h = ImageLoaderRegistry::instance().attachCartridge(epyx, bus, desc, &supported);
    ASSERT(h != nullptr);
    desc->onReset(*desc);
    bus->write8(0xDF02, 0x3C);                                          // the REU's C64 address low
    EXPECT_EQ(bus->read8(0xDF02), 0x30);                                // $3C AND $F0
    EXPECT_EQ(bus->read8(0xDF1F), 0x5A);                                // an unused REU register reads $FF
    h->eject(bus);
    ImageLoaderRegistry::instance().setActiveCartridge(bus, nullptr);
    EXPECT_EQ(bus->read8(0xDF02), 0x3C);                                // the REU alone
    delete desc;
    std::remove(epyx.c_str());
}

namespace {
// A PSID/RSID file (v4 header): data at `load` (in the header)
std::vector<uint8_t> makeSidFile(const char* magic, uint16_t load, uint16_t init, uint16_t play,
                                 const std::vector<uint8_t>& data, uint16_t flags = 0x0014,
                                 uint8_t sid2 = 0, uint8_t sid3 = 0, int songs = 3) {
    std::vector<uint8_t> f(0x7C, 0);
    auto be = [&](size_t off, uint16_t v) { f[off] = (uint8_t)(v >> 8); f[off + 1] = (uint8_t)v; };
    for (int i = 0; i < 4; ++i) f[i] = (uint8_t)magic[i];
    be(0x04, 4); be(0x06, 0x7C); be(0x08, load); be(0x0A, init); be(0x0C, play);
    be(0x0E, (uint16_t)songs); be(0x10, 1);
    be(0x76, flags);
    f[0x7A] = sid2; f[0x7B] = sid3;
    f.insert(f.end(), data.begin(), data.end());
    return f;
}
}  // namespace

// #555: a PSID's data under the I/O area goes into the RAM there (not into
// the VIC's registers); its v3/v4 header's extra SIDs are fitted in the C64's
// sid2 and sid3 slots
TEST_CASE(c64_sid_player_ram_under_io_and_multi_sid) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    IBus* bus = desc->buses[0].bus;
    desc->onReset(*desc);
    for (uint64_t c = 0; c < 2500000;) c += desc->schedulerStep(*desc);
    const uint8_t border = bus->read8(0xD020);
    std::vector<uint8_t> data(0x200, 0x60);                // $CF00-$D0FF: RTS ...
    for (int i = 0x100; i < 0x200; ++i) data[(size_t)i] = (uint8_t)(i ^ 0x5A);
    auto file = makeSidFile("PSID", 0xCF00, 0xCF00, 0xCF00, data, 0x0014, 0x50, 0xE0);  // $D500, $DE00
    psid::Info info;
    std::string notes, err;
    ASSERT(psid::start(file, 1, *desc, bus, desc->cpus[0].cpu, info, notes, err));
    EXPECT_EQ(info.sidAddr2, 0xD500);
    EXPECT_EQ(info.sidAddr3, 0xDE00);
    auto* flat = dynamic_cast<FlatMemoryBus*>(bus);
    ASSERT(flat != nullptr);
    EXPECT_EQ(flat->rawData()[0xD020], (uint8_t)(0x120 ^ 0x5A));   // in RAM
    EXPECT_EQ(bus->read8(0xD020), border);                         // not the VIC's
    EXPECT_EQ(desc->cpus[0].cpu->getDataBus()->read8(0x01) & 0x07, 0x07);   // the bank as it was
    IOHandler* sid2 = desc->ioRegistry->findHandler("SID2");
    IOHandler* sid3 = desc->ioRegistry->findHandler("SID3");
    ASSERT(sid2 && sid3);
    EXPECT_EQ(sid2->baseAddr(), 0xD500u);
    EXPECT_EQ(sid3->baseAddr(), 0xDE00u);
    ASSERT(notes.find("sid3 at $DE00") != std::string::npos);
    // A one-SID machine says so
    auto* vic = MachineRegistry::instance().createMachine("c64u");
    ASSERT(vic != nullptr);
    std::string n2 = psid::fitSids(*vic, info);
    ASSERT(n2.find("UltiSID 2 at $D500") != std::string::npos);
    ASSERT(n2.find("Socket 1 (6581) at $DE00") != std::string::npos);
    delete vic;
    delete desc;
}

// #555: an RSID gets the KERNAL's environment: the machine boots to READY,
// then (VICE psiddrv.a65) CIA 1 timer A interrupts at 60 Hz, $01 from init
// and the data's end, the song in A/X/Y; a BASIC RSID is RUN
TEST_CASE(c64_sid_player_rsid_environment) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    IBus* bus = desc->buses[0].bus;
    desc->onReset(*desc);                                  // not booted
    // init ($1000): STA $FB STX $FC LDA $01 STA $FD; $0314 -> $1040; RTS
    // irq ($1040): INC $FE, LDA $DC0D, PLA TAY PLA TAX PLA RTI
    std::vector<uint8_t> code(0x60, 0xEA);
    const uint8_t init[] = {0x85, 0xFB, 0x86, 0xFC, 0xA5, 0x01, 0x85, 0xFD,
                            0xA9, 0x40, 0x8D, 0x14, 0x03, 0xA9, 0x10, 0x8D, 0x15, 0x03, 0x60};
    std::copy(init, init + sizeof init, code.begin());
    const uint8_t irq[] = {0xE6, 0xFE, 0xAD, 0x0D, 0xDC, 0x68, 0xA8, 0x68, 0xAA, 0x68, 0x40};
    std::copy(irq, irq + sizeof irq, code.begin() + 0x40);
    auto file = makeSidFile("RSID", 0x1000, 0x1000, 0, code, 0x0014);
    psid::Info info;
    std::string notes, err;
    ASSERT(psid::start(file, 2, *desc, bus, desc->cpus[0].cpu, info, notes, err));
    ASSERT(notes.find("Booted to READY") != std::string::npos);
    bus->write8(0xFE, 0);
    for (uint64_t c = 0; c < 985248;) c += desc->schedulerStep(*desc);   // one second
    EXPECT_EQ(bus->read8(0xFB), 1);                        // song 2: A = 1
    EXPECT_EQ(bus->read8(0xFC), 1);                        // and X
    EXPECT_EQ(bus->read8(0xFD) & 0x07, 0x07);              // $37
    const int ticks = bus->read8(0xFE);
    ASSERT(ticks >= 55 && ticks <= 65);                    // 60 Hz
    EXPECT_EQ(bus->read8(780), 1);
    EXPECT_EQ(bus->read8(0x02A6), 1);
    // A BASIC RSID: 10 POKE 251,PEEK(780)+7 ... RUN
    const uint8_t prog[] = {0x14, 0x08, 0x0A, 0x00, 0x97, '2', '5', '1', ',', 0xC2, '(', '7', '8', '0', ')',
                            0xAA, '7', 0x00, 0x00, 0x00};
    auto basic = makeSidFile("RSID", 0x0801, 0, 0, std::vector<uint8_t>(prog, prog + sizeof prog), 0x0016);
    psid::Info bi;
    ASSERT(psid::start(basic, 3, *desc, bus, desc->cpus[0].cpu, bi, notes, err));
    ASSERT(bi.basic);
    for (uint64_t c = 0; c < 1000000;) c += desc->schedulerStep(*desc);
    EXPECT_EQ(bus->read8(0xFB), 9);                        // song 3: 2 + 7
    delete desc;
}

// The parallel cable (#552, VICE's standard cable): the C64's user port to
// a true 1541's VIA1 port A. The drive (job $D0 runs its buffer) puts $5A
// on the cable with VIA1 CA2's handshake, which sets CIA2's FLAG; it then
// waits for two PC2 strobes on CB1 (the C64 reading $DD01, then writing
// $A7 to it) and reads $A7 off the cable
TEST_CASE(c64_parallel_cable_true_1541) {
    ensureRegistriesAndLoad();
    auto* desc = MachineRegistry::instance().createMachine("c64");
    ASSERT(desc != nullptr);
    auto* drive = dynamic_cast<IecDrive*>(desc->ioRegistry->findHandler("Drive8"));
    ASSERT(drive != nullptr);
    std::string err;
    if (!drive->setOption("mode", "true", err)) { delete desc; return; }   // no DOS ROM
    ASSERT(drive->setOption("parallel", "on", err));
    IBus* bus = desc->buses[0].bus;
    uint64_t cycles = 0;
    while (cycles < 3000000) cycles += (uint64_t)desc->schedulerStep(*desc);
    IBus* db = drive->trueDriveDevice()->bus();
    const uint8_t prog[] = {
        0xA9, 0xFF, 0x8D, 0x03, 0x18,                   // DDRA out
        0xAD, 0x0C, 0x18, 0x29, 0xF1, 0x09, 0x0A, 0x8D, 0x0C, 0x18,   // CA2: pulse on ORA access
        0xA9, 0x10, 0x8D, 0x0D, 0x18,                   // clear CB1's flag
        0xA9, 0x5A, 0x8D, 0x01, 0x18,                   // $5A, handshake
        0xAD, 0x0D, 0x18, 0x29, 0x10, 0xF0, 0xF9,       // wait for CB1
        0xA9, 0x10, 0x8D, 0x0D, 0x18,
        0xAD, 0x0D, 0x18, 0x29, 0x10, 0xF0, 0xF9,       // and again
        0xA9, 0x00, 0x8D, 0x03, 0x18,                   // DDRA in
        0xAD, 0x01, 0x18, 0x8D, 0x00, 0x06,             // the cable into $0600
        0x4C, 0x37, 0x05,                               // JMP * ($0537)
    };
    static_assert(sizeof prog == 0x3A, "the JMP's address");
    for (size_t i = 0; i < sizeof prog; ++i) db->write8((uint32_t)(0x0500 + i), prog[i]);
    db->write8(0x0600, 0x00);
    bus->write8(0xDD03, 0x00);                          // user port in
    (void)bus->read8(0xDD0D);
    db->write8(0x0002, 0xD0);                           // job: run buffer 2
    bool flag = false;
    for (const uint64_t end = cycles + 200000; cycles < end && !flag;) {
        cycles += (uint64_t)desc->schedulerStep(*desc);
        flag = (bus->peek8(0xDD0D) & 0x10) != 0;
    }
    ASSERT(flag);                                       // the drive's handshake
    (void)bus->read8(0xDD0D);
    ASSERT_EQ((int)bus->read8(0xDD01), 0x5A);           // (strobe 1)
    for (const uint64_t end = cycles + 200; cycles < end;) cycles += (uint64_t)desc->schedulerStep(*desc);
    bus->write8(0xDD03, 0xFF);
    bus->write8(0xDD01, 0xA7);                          // (strobe 2)
    for (const uint64_t end = cycles + 20000; cycles < end;) cycles += (uint64_t)desc->schedulerStep(*desc);
    ASSERT_EQ((int)db->peek8(0x0600), 0xA7);
    // Off: the user port floats
    ASSERT(drive->setOption("parallel", "off", err));
    bus->write8(0xDD03, 0x00);
    ASSERT_EQ((int)bus->read8(0xDD01), 0xFF);
    delete desc;
}
