#include "machine_mega65.h"
#include "libcore/main/machine_desc.h"
#include "libcore/main/core_registry.h"
#include "libcore/main/rom_loader.h"
#include "libdevices/main/io_registry.h"
#include "libmem/main/sparse_memory_bus.h"
#include "plugins/devices/map_mmu/main/map_mmu.h"
#include "plugins/devices/map_mmu/main/c64_bank_controller.h"
#include "plugins/devices/map_mmu/main/key_register.h"
#include "plugins/devices/f018b_dma/main/f018b_dma.h"
#include "plugins/devices/audio_dma/main/audio_dma.h"
#include "plugins/devices/mega65_audio_mixer/main/audio_mixer.h"
#include "plugins/devices/mega65_math/main/mega65_math.h"
#include "plugins/devices/mega65_vdc/main/vdc_sim.h"
#include "plugins/devices/opl2/main/opl2.h"
#include "plugins/devices/mega65_ethernet/main/mega65_ethernet.h"
#include "plugins/devices/keyboard/main/mega65_ps2_keys.h"
#include "plugins/devices/mouse1351/main/mouse1351.h"
#include "plugins/devices/amiga_mouse/main/amiga_mouse.h"
#include "plugins/devices/paddles/main/paddles.h"
#include "mega65_mouse_input.h"
#include "plugins/devices/hyper_serial/main/hyper_serial.h"
#include "plugins/devices/exit_trap/main/exit_trap.h"
#include "plugins/devices/keyboard/main/keyboard_matrix_mega65.h"
#include "plugins/devices/virtual_iec/main/virtual_iec.h"
#include "plugins/devices/vic4/main/vic4.h"
#include "plugins/devices/mega65_hypervisor/main/hypervisor_regs.h"
#include "plugins/devices/mega65_hypervisor/main/hdos_handler.h"
#include "libcore/main/intercept.h"
#include "plugins/devices/sdcard/main/sdcard.h"
#include "plugins/devices/sdcard/main/f011.h"
// #include "plugins/devices/mega65_rtc/main/mega65_rtc.h"  // DISABLED (issue #109)
#include "plugins/devices/mega65_io/main/mega65_io_stub.h"
#include "plugins/devices/buffered_uart/main/buffered_uart.h"
#include <fstream>
#include "plugins/devices/sid_pair/main/sid_pair.h"
#include "plugins/devices/cia6526/main/cia6526.h"
#include "libdevices/main/shared_signal_line.h"
#include "libdevices/main/shared_irq_manager.h"
#include "libdevices/main/joystick.h"
#include "libdevices/main/combined_port_device.h"
#include "util/path_util.h"
#include "util/logging.h"
#include <algorithm>
#include <cmath>
#include "plugins/devices/acia6551/main/acia6551.h"
#include <map>
#include <cstring>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>

/** "mega65" logger: machine setup and boot path details (debug), problems (warn). */
static spdlog::logger* m65Log() {
    static auto logger = LogRegistry::instance().getLogger("mega65");
    return logger.get();
}

using json = nlohmann::json;

// Load mega65.json config, return empty object on failure
static json loadMega65Config() {
    std::vector<std::string> paths = {
        "machines/mega65.json",
        PathUtil::findResource("machines/mega65.json"),
    };
    for (const auto& p : paths) {
        std::ifstream f(p);
        if (!f.good()) continue;
        try {
            json doc = json::parse(f);
            if (doc.contains("machines") && doc["machines"].is_array() && !doc["machines"].empty())
                return doc["machines"][0];
        } catch (...) {}
    }
    return json::object();
}

// Search for a file in a list of paths, expanding ~ to $HOME
static std::string findFile(const json& paths, const std::string& fallback = "") {
    const char* home = std::getenv("HOME");
    for (const auto& p : paths) {
        std::string path = p.get<std::string>();
        if (path.size() > 1 && path[0] == '~' && path[1] == '/') {
            if (home) path = std::string(home) + path.substr(1);
            else continue;
        }
        std::ifstream f(path, std::ios::binary);
        if (f.good()) return path;
    }
    return fallback;
}

MachineDescriptor* Mega65MachineFactory::create() {
    json cfg = loadMega65Config();
    auto* desc = new MachineDescriptor();

    desc->machineId    = "mega65";
    desc->uiPanesSet   = true;      // every graphics format (VIC-II and VIC-IV)
    desc->uiPanes      = {"drive", "cartridge", "sidscope", "mega65", "graphics-vic"};
    desc->screenButtons = {
        {"RUN/STOP + RESTORE", {"run_stop", "restore"},
         "Hold RUN/STOP and press RESTORE: the ROM's warm start. It stops a running program and "
         "resets the screen, keeping the program in memory."},
        {"RESTORE", {"restore"},
         "RESTORE on its own: an NMI, which programs can catch through the NMI vector. (On a real "
         "MEGA65, holding RESTORE opens the Freeze menu; mmemu does not emulate that.)"},
    };
    desc->displayName  = "MEGA65";
    desc->licenseClass = "proprietary";

    // -----------------------------------------------------------------------
    // Create 28-bit SparseMemoryBus (physical address space)
    // -----------------------------------------------------------------------
    auto* physBus = new SparseMemoryBus("phys_bus", 28);
    desc->buses.push_back({"phys_bus", physBus});

    // Map 8 MB of physical RAM
    uint8_t* ram = new uint8_t[8 * 1024 * 1024];
    std::memset(ram, 0, 8 * 1024 * 1024);
    physBus->addRegion(0, 8 * 1024 * 1024, ram, true);
    desc->deleters.push_back([ram]() { delete[] ram; });

    // -----------------------------------------------------------------------
    // Load MEGA65 ROM (128 KB) into physical Banks 2-3 ($020000-$03FFFF)
    // -----------------------------------------------------------------------
    uint8_t* romBuf = new uint8_t[128 * 1024];
    std::memset(romBuf, 0xFF, 128 * 1024);
    bool romFileLoaded = false;
    {
        // Find mega65.rom from JSON config or fallback paths
        json romPaths = json::array({"roms/mega65/mega65.rom"});
        if (cfg.contains("roms")) {
            for (const auto& r : cfg["roms"]) {
                if (r.value("label", "") == "mega65rom" && r.contains("paths"))
                    romPaths = r["paths"];
            }
        }
        // Optional with HYPPO and an SD card: HYPPO loads MEGA65.ROM itself.
        std::string romPath = findFile(romPaths);
        if (!romPath.empty())
            romFileLoaded = romLoad(romPath.c_str(), romBuf, 128 * 1024);
    }
    for (uint32_t i = 0; i < 128 * 1024; i++)
        physBus->write8(0x020000 + i, romBuf[i]);
    physBus->clearWriteLog();

    // Verify ROM vectors were loaded correctly
    uint8_t nmiLo = romBuf[0x1FFFA];
    uint8_t nmiHi = romBuf[0x1FFFB];
    uint8_t resetLo = romBuf[0x1FFFC];
    uint8_t resetHi = romBuf[0x1FFFD];
    uint8_t irqLo = romBuf[0x1FFFE];
    uint8_t irqHi = romBuf[0x1FFFF];
    m65Log()->debug("ROM file vectors: NMI=${:02X}{:02X} RESET=${:02X}{:02X} IRQ=${:02X}{:02X}",
                    nmiHi, nmiLo, resetHi, resetLo, irqHi, irqLo);

    // Copy vectors to physical $FFFC-$FFFF so CPU can read them at reset
    // (before MapMmu is configured, physical and logical addresses are the same)
    physBus->write8(0xFFFC, resetLo);
    physBus->write8(0xFFFD, resetHi);
    physBus->write8(0xFFFE, irqLo);
    physBus->write8(0xFFFF, irqHi);

    // MEGA65 boots without cartridge by default. If a cartridge signature is detected
    // at physical address $40.8000, the ROM attempts to copy cartridge bootstrap code
    // via inline DMA. We don't emulate cartridges yet, so skip the fake signature.


    desc->deleters.push_back([romBuf]() { delete[] romBuf; });

    // -----------------------------------------------------------------------
    // Load BRAM contents (flash menu, freezer, onboarding) into physical RAM.
    // On real hardware these live in FPGA Block RAM, pre-loaded at synthesis.
    // HYPPO copies the flash utility from $050000 to $0801 and runs it during
    // reset, so something must be there (see the built-in fallback below).
    // Persistent BRAM: saved to roms/mega65/bram.bin on exit if modified.
    // What is loaded is kept (bramImage) and written back at each reset: the
    // reset reloads HYPPO, whose first-boot flag then runs the flash utility
    // again, and a program may have used that RAM meanwhile.
    // -----------------------------------------------------------------------
    auto bramImage = std::make_shared<std::vector<std::pair<uint32_t, std::vector<uint8_t>>>>();
    {
        struct BramEntry { uint32_t addr; uint32_t maxSize; std::string name;
                           json searchPaths; };
        std::vector<BramEntry> bramFiles;

        // Load BRAM entries from JSON config or use defaults
        if (cfg.contains("bram") && cfg["bram"].is_array()) {
            for (const auto& b : cfg["bram"]) {
                BramEntry e;
                e.addr = b.contains("physAddr") ? (uint32_t)std::stoul(b["physAddr"].get<std::string>(), nullptr, 0) : 0;
                e.maxSize = b.value("maxSize", 65536);
                e.name = b.value("name", "");
                e.searchPaths = b.contains("paths") ? b["paths"] : json::array();
                bramFiles.push_back(e);
            }
        } else {
            bramFiles.push_back({0x012000, 56*1024, "FREEZER.M65", json::array()});
            bramFiles.push_back({0x050000, 64*1024, "mflash.prg", json::array()});
        }

        // Try persistent BRAM file first
        bool bramLoaded = false;
        std::string bramPath = "roms/mega65/bram.bin";
        {
            std::ifstream bf(bramPath, std::ios::binary);
            if (bf.good()) {
                // BRAM file format: [addr32][size32][data...] repeated
                while (bf.good() && !bf.eof()) {
                    uint32_t addr, size;
                    bf.read((char*)&addr, 4);
                    bf.read((char*)&size, 4);
                    if (!bf.good() || size == 0 || size > 256*1024) break;
                    std::vector<uint8_t> tmp(size);
                    bf.read((char*)tmp.data(), size);
                    if (bf.good()) {
                        for (uint32_t i = 0; i < size; i++)
                            physBus->write8(addr + i, tmp[i]);
                        bramImage->emplace_back(addr, std::move(tmp));
                        bramLoaded = true;
                    }
                }
                if (bramLoaded)
                    m65Log()->debug("Loaded persistent BRAM from: {}", bramPath);
            }
        }

        // If no persistent BRAM, load from individual files
        bool flashUtilLoaded = bramLoaded;
        if (!bramLoaded) {
            for (auto& entry : bramFiles) {
                // Build search paths: JSON paths first, then fallback dirs
                json paths = entry.searchPaths;
                if (paths.empty()) {
                    paths.push_back("roms/mega65/" + entry.name);
                    paths.push_back("~/.local/share/xemu-lgb/mega65/" + entry.name);
                    paths.push_back("~/.local/share/mmsim/" + entry.name);
                }
                std::string path = findFile(paths);
                if (path.empty()) continue;
                std::ifstream f(path, std::ios::binary);
                if (!f.good()) continue;

                f.seekg(0, std::ios::end);
                size_t fileSize = f.tellg();
                f.seekg(0);

                // Note: Do not skip the 2-byte PRG header for BRAM files (like mflash.prg),
                // as HYPPO expects it to be present at $050000.
                size_t skip = 0;
                size_t dataSize = fileSize - skip;
                if (dataSize > entry.maxSize) dataSize = entry.maxSize;

                std::vector<uint8_t> tmp(dataSize);
                f.read((char*)tmp.data(), dataSize);
                for (size_t i = 0; i < dataSize; i++)
                    physBus->write8(entry.addr + i, tmp[i]);
                bramImage->emplace_back(entry.addr, tmp);

                m65Log()->debug("Loaded BRAM {} ({}B) at ${:06X} from: {}",
                                entry.name, dataSize, entry.addr, path);
                if (entry.addr == 0x050000) flashUtilLoaded = true;
            }
        }

        // Without a flash utility file, use a minimal stand-in, as xemu does
        // (mega65.c preinit_memory_for_start). HYPPO runs it at $080D: it
        // clears $00, selects MEGA65 I/O and jumps through $CF7F, where it
        // stores a JMP opcode in front of HYPPO's return address at $CF80.
        if (!flashUtilLoaded) {
            static const uint8_t kFlashUtilStub[] = {
                0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78,  // SEI (landing pad for $080D)
                0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78,
                0xA9, 0x00, 0x8D, 0x00, 0x00,                    // LDA #$00 : STA $0000
                0xA9, 0x47, 0x8D, 0x2F, 0xD0,                    // LDA #$47 : STA $D02F
                0xA9, 0x53, 0x8D, 0x2F, 0xD0,                    // LDA #$53 : STA $D02F
                0xA9, 0x4C, 0x8D, 0x7F, 0xCF,                    // LDA #$4C : STA $CF7F
                0x4C, 0x7F, 0xCF                                 // JMP $CF7F
            };
            for (size_t i = 0; i < sizeof(kFlashUtilStub); i++)
                physBus->write8(0x050000 + (uint32_t)i, kFlashUtilStub[i]);
            bramImage->emplace_back(0x050000, std::vector<uint8_t>(std::begin(kFlashUtilStub), std::end(kFlashUtilStub)));
        }
    }

    // -----------------------------------------------------------------------
    // Create MapMmu (virtual address translator)
    // -----------------------------------------------------------------------
    auto* mmu = new MapMmu("mmu", physBus);
    desc->buses.push_back({"mmu", mmu});

    // -----------------------------------------------------------------------
    // Create C64BankController (ROM overlay banking for C64 compatibility)
    // -----------------------------------------------------------------------
    auto* bankCtrl = new C64BankController(physBus);
    bankCtrl->setMapMmu(mmu);

    // The ROM lives in RAM at physical $020000-$03FFFF, where HYPPO loads
    // MEGA65.ROM from the SD card. ROM banking ($01, $D030) and the character
    // set read that RAM, not the host's ROM file, so the machine runs the ROM
    // HYPPO loaded:
    //   CPU $A000-$BFFF (BASIC)  = phys $02A000
    //   CPU $D000-$DFFF (Char)   = phys $02D000
    //   CPU $E000-$FFFF (KERNAL) = phys $02E000
    uint8_t* romRam = ram + 0x020000;
    bankCtrl->setFullRom(romRam, 128 * 1024);
    bankCtrl->setRomPhysBase(0x020000);
    // physical breakpoints see the ROM the banking selects (#443)
    mmu->setRomResolver([bankCtrl](uint32_t a, uint32_t* p) { return bankCtrl->romPhysical(a, p); });
    bankCtrl->setBasicRom (romRam + 0xA000, 8192);
    bankCtrl->setCharRom  (romRam + 0xD000, 4096);

    // -----------------------------------------------------------------------
    // Create I/O Devices
    // -----------------------------------------------------------------------
    auto* keyReg   = new KeyRegister();
    auto* dma      = new F018bDmaDevice(0xD700);
    auto* audio    = new AudioDmaDevice(0xD710);
    auto* mixer    = new Mega65AudioMixer(0xD6F4);
    auto* math     = new Mega65MathDevice(0xD700);
    auto* serial   = new HyperSerialLogger();
    auto* exitTrap = new ExitTrapDevice(0xD6CF);
    auto* sdcard   = new SdCardDevice(0xD680);
    auto* fdc      = new F011Fdc(sdcard);
    // The disk buffers (F011 at +$C00, SD card at +$E00) at physical $FFD6000
    physBus->addRegion(0x0FFD6000, 4096, sdcard->diskBuffer(), true);
    sdcard->setFdcStatusQuery([fdc]() -> uint16_t {
        return fdc->fdcPointer() | (((fdc->statusA() & 0x60) == 0x60) ? 0x200 : 0);
    });
    // NOTE: RTC/NVRAM accessed via I2C on real hardware, not direct memory mapping.
    // Fake RTC at $D710-$D77F was incorrectly colliding with CPU speed control ($D710)
    // and Audio DMA registers ($D711-$D73F). Disabled to fix issue #109.
    // auto* rtc      = new Mega65Rtc(0xD700);  // DISABLED
    auto* ioStub   = new Mega65IoStub();
    auto* kbd      = new KbdMega65();
    auto* cia1     = new CIA6526("CIA1", 0xDC00);
    auto* cia2     = new CIA6526("CIA2", 0xDD00);
    auto* vic4     = new VIC4();
    {
        // The MEGA65's CIAs (in the FPGA) finish a serial port byte at once
        std::string err;
        cia1->setOption("model", "mega65", err);
        cia2->setOption("model", "mega65", err);
    }
    auto* sidPair  = new SidPair();
    // The SIDs run 64 phi cycles at a time (~65 us; a register access
    // catches them up first), not a cycle or two every instruction
    sidPair->setQuad(true);           // the four SIDs, $D400-$D47F
    sidPair->setC64Io([keyReg]() { return keyReg->getCurrentPersonality() == IopersonalityMode::C64; });
    sidPair->setTickBatch(64);
    auto* joy1     = new Joystick();
    auto* joy2     = new Joystick();

    // CPU speed (gs4510.vhdl): the CPU runs at 1, 2, 3.5 or 40.5 MHz while the
    // VIC-IV, SIDs, CIAs and keyboard keep the ~1 MHz phi clock. Warp (the
    // default) keeps the old behaviour of one device cycle per CPU cycle.
    // phiTotal counts the phi cycles devices have seen, for real-time pacing
    // (#169); clocks counts the 40.5 MHz clock (divider, audio DMA, $D67D's
    // interrupt deferral). phiHz is the phi clock, which follows the video
    // standard (pixel_driver.vhdl: 63 cycles a raster of 81 MHz / 5184 in
    // PAL, 65 of 81 MHz / 5148 in NTSC).
    struct SpeedState { bool warp = true; uint64_t phiAcc = 0; uint64_t phiTotal = 0;
                        uint64_t phiDen = 1; uint64_t clockAcc = 0; uint64_t clocks = 0;
                        uint64_t clockDen = 1; uint32_t phiHz = 984375;
                        uint64_t cpuCycles = 0; };
    auto speed = std::make_shared<SpeedState>();
    // The RS-232 slot's ACIA, when one is installed
    auto rs232Acia = std::make_shared<Acia6551*>(nullptr);

    // Wire $D030 ROM banking query from VIC3 to bank controller.
    // When VIC-III is locked (C64 mode), $D030 reads as $FF but the ROM
    // banking bits are not functional — return $00 so only $01 port controls banking.
    // Unlocked, $D030 reads the register (VIC3::ioRead), so read it directly.
    bankCtrl->setD030Query([vic4]() -> uint8_t {
        return vic4->isLocked() ? 0x00 : vic4->d030();
    });

    // Wire $D030 bit 0 (CRAM2K) query to IOStub for color RAM view switching.
    // Bit 0 of $D030 selects whether second KB of color RAM ($DC00-$DFFF)
    // is mapped instead of C64 I/O chip range.
    // The register itself, not a bus read: in VIC-II personality $D030 reads
    // $FF (open), which isn't CRAM2K being set (it would cover the CIAs and
    // the expansion port's I/O1/I/O2 with colour RAM)
    ioStub->setCram2kQuery([vic4]() -> bool {
        return (vic4->d030() & VIC3::D030_CRAM2K) != 0;
    });

    // Hypervisor query wired after CPU creation (see below)

    dma->setDmaBus(physBus);
    dma->setMapController(mmu);  // Wire MAP controller for ETRIGMAPD ($D706) address translation
    audio->setDmaBus(physBus);
    // The audio DMA's mix plays through the SIDs' output, as cpu_pcm
    // through the MEGA65's mixer
    audio->setSampleRate(sidPair->nativeSampleRate());
    sidPair->setPcmSource([audio](float* buf, int frames) { return audio->pullStereo(buf, frames); });
    // The cross-bar mixer (audio_mixer.vhdl) makes the speaker / HDMI pair
    // from the SIDs and the PCM; $D6F8-$D6FB are the audio DMA's inputs
    // The OPL2 (slow_devices.vhdl): its channel_b is the mixer's source 15
    auto* opl = new Opl2(0xDF40);
    desc->deleters.push_back([opl]() { delete opl; });
    opl->setSampleRate(sidPair->nativeSampleRate());
    physBus->addIoWindow({0x7FEFFFF, 1,
        [opl](uint32_t a, uint8_t* v) { return opl->slowRead(a, v); },
        [opl](uint32_t a, uint8_t v) { return opl->slowWrite(a, v); },
        [opl](uint32_t a, uint8_t* v) { return opl->slowPeek(a, v); }});
    physBus->addIoWindow({0x7FFDF40, 0x21,
        [opl](uint32_t a, uint8_t* v) { return opl->slowRead(a, v); },
        [opl](uint32_t a, uint8_t v) { return opl->slowWrite(a, v); },
        [opl](uint32_t a, uint8_t* v) { return opl->slowPeek(a, v); }});
    physBus->addIoWindow({0xFE00000, 0x100,
        [opl](uint32_t a, uint8_t* v) { return opl->slowRead(a, v); },
        [opl](uint32_t a, uint8_t v) { return opl->slowWrite(a, v); },
        [opl](uint32_t a, uint8_t* v) { return opl->slowPeek(a, v); }});
    sidPair->setMixer([mixer, opl](float sl, float sr, float l, float r, float* out) {
        float fm = 0.0f;
        opl->pull(&fm, 1);
        mixer->mixFrame(sl, sr, l, r, out, fm);
    });
    mixer->setPcmRegs([audio](int reg) { return audio->readPcm(reg); },
                      [audio](int reg, uint8_t v) { audio->writePcm(reg, v); });
    mixer->setSources([sidPair, audio, opl](int16_t* src) {
        opl->sync();
        src[15] = opl->channelB();
        float l, r;
        sidPair->combinedNow(l, r);
        src[0] = (int16_t)std::clamp((long)std::lround(l * 32768.0f), -32768L, 32767L);
        src[1] = (int16_t)std::clamp((long)std::lround(r * 32768.0f), -32768L, 32767L);
        src[8] = audio->pcmSelectedLeft();
        src[9] = audio->pcmSelectedRight();
    });
    vic4->setDmaBus(physBus);
    // The VIC-IV draws characters from the character WOM at $FF7E000, which
    // HYPPO fills (CHARROM.M65, then the ROM's $2D000). Seed it from the
    // host ROM file for the no-HYPPO fallback.
    uint8_t* charWom = new uint8_t[4096];
    std::memcpy(charWom, romBuf + 0xD000, 4096);
    physBus->addRegion(0x0FF7E000, 4096, charWom, true);
    desc->deleters.push_back([charWom]() { delete[] charWom; });
    vic4->setCharRom(charWom, 4096);

    // Share colour RAM between VIC4 and Mega65IoStub.
    // Colour RAM: 32KB buffer shared between IOStub ($D800 CPU access),
    // VIC4 (rendering), and physical bus.  On real hardware, colour RAM is
    // at $FF80000 (I/O space).  The KERNAL's cint uses DMA with bank $08
    // ($080000) to fill attribute/colour RAM.  Map at both addresses.
    vic4->setColorRam(ioStub->colorRam());
    physBus->addRegion(0x0FF80000, 32768, ioStub->colorRam(), true);
    physBus->addRegion(0x00080000, 32768, ioStub->colorRam(), true);
    
    // CIA1 as on the C64: port A drives the keyboard columns and reads
    // control port 2; port B reads the keyboard rows and control port 1. A
    // joystick pulls lines low, also ones the CIA drives as outputs.
    // The control ports reach CIA1 through the input stage (mouse_input.vhdl):
    // the joystick (joy1/joy2, with the PS/2 keyboard's joystick keys) and the
    // device in the mouse slot drive a port's lines; the CIA reads the stage's
    struct ControlPorts {
        Mega65MouseInput stage;
        Joystick* joy[2] = {nullptr, nullptr};
        uint8_t devLines[2] = {0x1F, 0x1F};
        void refresh(int port) { stage.setLines(port, (uint8_t)(joy[port]->state() & devLines[port])); }
    };
    struct StagePort : IPortDevice {
        ControlPorts* c;
        int port;
        StagePort(ControlPorts* cp, int p) : c(cp), port(p) {}
        uint8_t readPort() override { return (uint8_t)(0xE0 | c->stage.lines(port)); }
        void writePort(uint8_t) override {}
        void setDdr(uint8_t) override {}
    };
    auto* ctl = new ControlPorts;
    ctl->joy[0] = joy1;
    ctl->joy[1] = joy2;
    ctl->stage.setClock(&speed->clocks);
    auto* port1 = new StagePort(ctl, 0);
    auto* port2 = new StagePort(ctl, 1);
    desc->deleters.push_back([ctl, port1, port2, speed]() { delete port1; delete port2; delete ctl; });
    ioStub->setMouseControl([ctl](uint8_t v) { ctl->stage.writeControl(v); },
                            [ctl]() { return ctl->stage.debug(); });
    auto* combined1A = new CombinedPortDevice();
    combined1A->addDevice(kbd->getPort(0));
    combined1A->addDevice(port2);
    cia1->setPortADevice(combined1A);
    auto* combined1B = new CombinedPortDevice();
    combined1B->addDevice(kbd->getPort(1));
    combined1B->addDevice(port1);
    cia1->setPortBDevice(combined1B);
    cia1->setOutputsReadPins(true);
    desc->deleters.push_back([combined1A]() { delete combined1A; });
    
    // CIA2 Port A is IEC Bus (Commodore serial interface for drives/printers)
    // Create virtual IEC bus device that responds to boot polling
    auto* iec = new VirtualIECBus(8);  // Device 8 is the default disk drive
    cia2->setPortADevice(iec);
    desc->deleters.push_back([iec]() { delete iec; });

    m65Log()->debug("Wired VirtualIECBus to CIA2 Port A");
    
    // Personality switch callback
    keyReg->setPersonalityChangeCallback([vic4](IopersonalityMode mode) {
        vic4->setLocked(mode != IopersonalityMode::MEGA65);
    });

    // -----------------------------------------------------------------------
    // Create IORegistry and register handlers
    // -----------------------------------------------------------------------
    auto* io = new IORegistry();
    // The VDC simulation ($D710 bit 2) takes $D600/$D601 ahead of the rest
    auto* vdc = new Mega65VdcSim(0xD600);
    io->registerHandler(vdc);
    desc->deleters.push_back([vdc]() { delete vdc; });
    // The Ethernet controller (ethernet.vhdl): $D6E0-$D6EF, and its buffers
    // at $FFDE800 and, in the Ethernet personality, $D800-$DFFF (no colour
    // RAM, CIAs or sector buffer there then)
    auto* eth = new Mega65Ethernet();
    io->registerHandler(eth);
    desc->deleters.push_back([eth]() { delete eth; });
    auto georamLatch = std::make_shared<HypervisorRegs*>(nullptr);
    // GeoRAM (gs4510.vhdl write_long_byte): any write to $FFDxFFE/$FFDxFFF
    // latches the block page/block, the CPU's and a 28-bit one alike. These
    // watch before the windows that take the writes ($FFD0000-$FFD3FFF's
    // I/O below catches its own; the Ethernet buffers at $FFDE800)
    for (uint32_t x = 4; x < 16; ++x)
        physBus->addIoWindow({0xFFD0FFE | (x << 12), 2, nullptr,
            [georamLatch](uint32_t a, uint8_t v) {
                if (*georamLatch) (*georamLatch)->georamWrite((uint8_t)a, v);
                return false;                           // the memory or device there gets it too
            }, nullptr});
    physBus->addIoWindow({Mega65Ethernet::PHYS_BUFFER, Mega65Ethernet::BUFFER_SIZE,
        [eth](uint32_t a, uint8_t* v) { *v = eth->bufferRead((uint16_t)(a - Mega65Ethernet::PHYS_BUFFER)); return true; },
        [eth](uint32_t a, uint8_t v) { eth->bufferWrite((uint16_t)(a - Mega65Ethernet::PHYS_BUFFER), v); return true; },
        [eth](uint32_t a, uint8_t* v) { *v = eth->bufferPeek((uint16_t)(a - Mega65Ethernet::PHYS_BUFFER)); return true; }});
    eth->setRegsActive([keyReg]() {
        const auto mode = keyReg->getCurrentPersonality();
        return mode == IopersonalityMode::MEGA65 || mode == IopersonalityMode::ETHERNET;
    });
    eth->setBufferActive([keyReg]() { return keyReg->getCurrentPersonality() == IopersonalityMode::ETHERNET; });
    // SHIFT+£ (ASCII $E0) toggles etherload's enable (iomapper.vhdl)
    ioStub->setTypedHook([eth](uint8_t ascii) { eth->keyTyped(ascii); });
    desc->namedDevices["ethernet"] = eth;
    io->registerHandler(opl);
    io->registerHandler(bankCtrl);
    io->registerHandler(keyReg);
    io->registerHandler(dma);
    io->registerHandler(audio);
    io->registerHandler(mixer);
    io->registerHandler(math);
    io->registerHandler(serial);
    io->registerHandler(vic4);
    io->registerHandler(sidPair);
    io->registerHandler(cia1);
    io->registerHandler(cia2);
    io->registerHandler(exitTrap);
    io->registerHandler(sdcard);
    io->registerHandler(fdc);
    desc->deleters.push_back([fdc]() { delete fdc; });
    // Buffered UARTs $D0E0-$D0EF (buffereduart.vhdl)
    auto* bufferedUart = new BufferedUart();
    io->registerHandler(bufferedUart);
    desc->deleters.push_back([bufferedUart]() { delete bufferedUart; });
    // rtc registration disabled (issue #109: RTC accessed via I2C on real hardware)
    io->registerHandler(ioStub);  // Catch-all for $D600-$D6FF and colour RAM $D800-$DBFF
    io->registerHandler(kbd); // For discovery via IKeyboardMatrix interface
    // What each handler can ever claim, so that an access goes only to the
    // handlers of its page (RAM pages $02-$7F skip the I/O dispatch). The
    // bank controller's ROMs and character ROM cover $8000-$FFFF; the I/O
    // stub's colour RAM reaches $DFFF with CRAM2K, the SD card's sector
    // buffer is mapped at $DE00-$DFFF. Handlers that declare nothing (the
    // ACIA in the rs232 slot) are offered every page.
    using R = std::vector<std::pair<uint16_t, uint16_t>>;
    io->setClaimRanges(bankCtrl,     R{{0x0000, 0x0001}, {0x8000, 0xFFFF}});
    io->setClaimRanges(keyReg,       R{{0xD02F, 0xD02F}});
    io->setClaimRanges(vdc,          R{{0xD600, 0xD601}});
    io->setClaimRanges(eth,          R{{0xD6E0, 0xD6EF}, {0xD800, 0xDFFF}});
    io->setClaimRanges(opl,          R{{0xDF40, 0xDF60}});
    io->setClaimRanges(dma,          R{{0xD700, 0xD70F}});
    io->setClaimRanges(audio,        R{{0xD711, 0xD75F}});
    io->setClaimRanges(mixer,        R{{0xD6F4, 0xD6F5}, {0xD6F8, 0xD6FD}});
    io->setClaimRanges(math,         R{{0xD700, 0xD7FF}});
    io->setClaimRanges(serial,       R{{0xD6C0, 0xD6CF}});
    io->setClaimRanges(vic4,         R{{0xD000, 0xD3FF}});
    io->setClaimRanges(sidPair,      R{{0xD400, 0xD5FF}, {0xD63C, 0xD63C}});
    io->setClaimRanges(cia1,         R{{0xDC00, 0xDC0F}});
    io->setClaimRanges(cia2,         R{{0xDD00, 0xDD0F}});
    io->setClaimRanges(exitTrap,     R{{0xD6CF, 0xD6CF}});
    io->setClaimRanges(sdcard,       R{{0xD680, 0xD6FF}, {0xDE00, 0xDFFF}});
    io->setClaimRanges(fdc,          R{{0xD080, 0xD09F}});
    io->setClaimRanges(bufferedUart, R{{0xD0E0, 0xD0EF}});
    io->setClaimRanges(ioStub,       R{{0xD600, 0xD6FF}, {0xD800, 0xDFFF}});
    io->setClaimRanges(kbd,          R{});
    // Handlers with nothing to do on a tick: not called every instruction
    for (IOHandler* h : std::initializer_list<IOHandler*>{ vdc, opl, bankCtrl, keyReg, serial, exitTrap, sdcard, mixer })
        io->setUnticked(h);
    dma->setIoRegistry(io);  // DMA needs I/O dispatch for bank byte bit 7

    // The I/O at its physical addresses (gs4510.vhdl: long addresses $FFDxxxx
    // are I/O; the CPU's $Dxxx resolves to $FFD0000 + the I/O mode * $1000):
    // $FFD0xxx C64, $FFD1xxx C65, $FFD2xxx Ethernet, $FFD3xxx MEGA65 I/O,
    // whatever $01, MAP or $D02F select. A far store or a DMA job without
    // the I/O flag reaches the palette at $FFD3100, say.
    {
        struct PhysIo {
            IORegistry* io; KeyRegister* key; C64BankController* bank; SparseMemoryBus* bus;
            bool at(uint32_t a, const std::function<bool(uint32_t)>& f) const {
                static const IopersonalityMode kModes[] = {
                    IopersonalityMode::C64, IopersonalityMode::C65,
                    IopersonalityMode::ETHERNET, IopersonalityMode::MEGA65 };
                const IopersonalityMode was = key->getCurrentPersonality();
                const IopersonalityMode mode = kModes[(a >> 12) & 3];
                key->setPersonality(mode);
                bank->setIoForced(true);
                const bool ok = f((uint32_t)(0xD000 | (a & 0x0FFF)));
                bank->setIoForced(false);
                // (a knock at $FFDx02F changes the mode for good)
                if (key->getCurrentPersonality() == mode) key->setPersonality(was);
                return ok;
            }
        };
        const PhysIo p{io, keyReg, bankCtrl, physBus};
        physBus->addIoWindow({0xFFD0000, 0x4000,
            [p](uint32_t a, uint8_t* v) { return p.at(a, [&](uint32_t d) { return p.io->dispatchRead(p.bus, d, v); }); },
            [p, georamLatch](uint32_t a, uint8_t v) {
                if ((a & 0xFFE) == 0xFFE && *georamLatch) (*georamLatch)->georamWrite((uint8_t)a, v);
                return p.at(a, [&](uint32_t d) { return p.io->dispatchWrite(p.bus, d, v); });
            },
            [p](uint32_t a, uint8_t* v) { return p.at(a, [&](uint32_t d) { return p.io->dispatchPeek(p.bus, d, v); }); }});
    }
    desc->ioRegistry = io;

    // Register named devices for device-specific CLI commands (e.g., cia1.advance)
    // TODO: Automate this by iterating the machine JSON spec instead of hardcoding device names
    desc->namedDevices["cia1"] = cia1;
    desc->namedDevices["cia2"] = cia2;
    // CIA2 PA1-0 select the VIC-II bank, an input reading 1 (iomapper.vhdl
    // dd00_bits; bank = not the bits), as on the C64 (#457)
    cia2->setPortAWriteCallback([vic4](uint8_t pra, uint8_t ddra) {
        const uint8_t eff = (uint8_t)((pra & ddra) | ~ddra);
        vic4->setBankBase((uint32_t)(~eff & 0x03) * 0x4000);
    });

    // Wire I/O hooks to MapMmu so virtual space accesses to $D000 etc. are dispatched
    mmu->setIoHooks(
        [io](IBus* b, uint32_t a, uint8_t* v) { return io->dispatchRead(b, a, v); },
        [io](IBus* b, uint32_t a, uint8_t v) { return io->dispatchWrite(b, a, v); },
        [io](IBus* b, uint32_t a, uint8_t* v) { return io->dispatchPeek(b, a, v); }
    );

    // Fast reads: a page that only the bank controller can claim is either
    // its ROM, as $00/$01, $D030, MAP and the hypervisor select it, or the RAM
    // MAP translates it to. Anything that changes those clears the table.
    mmu->setFastPageResolver([io, bankCtrl, mmu, physBus](int page, bool* ram) -> const uint8_t* {
        const auto* hs = io->pageHandlers(page);
        if (!hs) return nullptr;
        bool bank = false;
        for (IOHandler* h : *hs) {
            if (h != bankCtrl) return nullptr;
            bank = true;
        }
        if (bank) {
            const uint8_t* rom = nullptr;
            const int r = bankCtrl->pageSource(page, &rom);
            if (r < 0) return nullptr;
            if (r == 1) return rom;
        }
        *ram = true;
        return physBus->directPage(mmu->translate((uint32_t)page << 8));
    });
    io->setOnChange([mmu]() { mmu->invalidateFastPages(); });
    bankCtrl->setOnChange([mmu]() { mmu->invalidateFastPages(); });
    physBus->setLayoutListener([mmu]() { mmu->invalidateFastPages(); });
    // $D030's ROM bits, and $D02F (the I/O personality locks the VIC-III,
    // whose $D030 then banks nothing)
    io->addWriteWatch(0xD030, [mmu]() { mmu->invalidateFastPages(); });
    io->addWriteWatch(0xD02F, [mmu]() { mmu->invalidateFastPages(); });

    // Joystick callbacks
    desc->joystickPorts = 2;
    desc->primaryJoystickPort = 1;     // control port 2
    desc->onJoystick = [ctl](int port, uint8_t bits) {
        if (port < 0 || port > 1) return;
        ctl->joy[port]->setState(bits);
        ctl->refresh(port);
    };

    // The control ports' pots (iomapper.vhdl, multisid.vhdl): port A is
    // control port 1, B port 2, after the input stage. CIA1's port A bits
    // 7..6 = 01 give the SIDs at $D400/$D420 port A and those at $D440/$D460
    // port B, anything else the other way round. $D620-$D623 read them
    // directly. Nothing on a port reads $FF.
    struct SidPots : IPotSource {
        CIA6526* cia;
        ControlPorts* c;
        bool right;                    // the SIDs at $D400/$D420 (rightsid, backsid)
        SidPots(CIA6526* ci, ControlPorts* cp, bool r) : cia(ci), c(cp), right(r) {}
        uint8_t pot(int n) const override {
            const bool sel = (cia->portAOutput() >> 6) == 1;
            return c->stage.pot(right == sel ? 0 : 1, n);
        }
    };
    auto* rightPots = new SidPots(cia1, ctl, true);
    auto* leftPots = new SidPots(cia1, ctl, false);
    for (int i = 0; i < 4; i++) sidPair->setPotSource(i, i < 2 ? rightPots : leftPots);
    ioStub->setPotQuery([ctl](int r) { return ctl->stage.pot(r >> 1, r & 1); });
    // The mouse slot: a 1351, an Amiga mouse or a pair of paddles on one port
    struct PortDevice {
        std::string kind;
        int port = 0;
        std::unique_ptr<Mouse1351> m1351;
        std::unique_ptr<AmigaMouse> amiga;
        std::unique_ptr<Paddles> paddles;
    };
    auto portDev = std::make_shared<std::unique_ptr<PortDevice>>();
    desc->deleters.push_back([rightPots, leftPots]() { delete rightPots; delete leftPots; });
    {
        MachineDescriptor::ExpansionSlot ms;
        ms.name = "mouse";
        ms.description = "A mouse or paddles on a control port; the host mouse moves them";
        ms.devices = {
            {"1351", "Commodore 1351 in proportional mode: position on the port's pots, left button fire, right button up",
             {"port1", "port2"}, "port1"},
            {"amiga", "Amiga mouse: quadrature on the direction lines, which the core counts as a 1351 when $D61B enables it",
             {"port1", "port2"}, "port1"},
            {"paddles", "A pair of paddles: horizontal motion turns X (POTX), vertical Y (POTY); the buttons are their fires",
             {"port1", "port2"}, "port1"},
        };
        ms.install = [desc, ctl, portDev](const std::string& device, const std::string& option, std::string& err) {
            auto remove = [&]() {
                if (!*portDev) return;
                const int port = (*portDev)->port;
                portDev->reset();
                desc->onMouse = nullptr;
                ctl->devLines[port] = 0x1F;
                ctl->stage.setRawPots(port, 255, 255);
                ctl->refresh(port);
            };
            if (device.empty()) { remove(); return true; }
            if (device != "1351" && device != "amiga" && device != "paddles") {
                err = "no device '" + device + "' for the mouse slot (1351, amiga, paddles)";
                return false;
            }
            if (!option.empty() && option != "port1" && option != "port2") { err = "it goes on port1 or port2"; return false; }
            remove();
            auto d = std::make_unique<PortDevice>();
            d->kind = device;
            d->port = option == "port2" ? 1 : 0;
            const int port = d->port;
            PortDevice* pd = d.get();
            auto present = [ctl, pd, port]() {
                const IPotSource* pots = pd->m1351 ? (IPotSource*)pd->m1351.get()
                                       : pd->amiga ? (IPotSource*)pd->amiga.get() : (IPotSource*)pd->paddles.get();
                ctl->devLines[port] = pd->m1351 ? pd->m1351->joystickBits()
                                    : pd->amiga ? pd->amiga->lines() : pd->paddles->lines();
                ctl->stage.setRawPots(port, pots->pot(0), pots->pot(1));
                ctl->refresh(port);
            };
            if (device == "1351") d->m1351 = std::make_unique<Mouse1351>();
            else if (device == "amiga") d->amiga = std::make_unique<AmigaMouse>();
            else d->paddles = std::make_unique<Paddles>();
            *portDev = std::move(d);
            present();
            desc->onMouse = [pd, present](int dx, int dy, uint8_t buttons, int) {
                if (pd->m1351) { pd->m1351->pointer(dx, dy, buttons); present(); }
                else if (pd->amiga) pd->amiga->pointer(dx, dy, buttons, present);
                else { pd->paddles->pointer(dx, dy, buttons); present(); }
            };
            return true;
        };
        ms.info = [portDev]() -> std::string {
            if (!*portDev) return "";
            const auto& d = **portDev;
            const char* what = d.kind == "1351" ? "1351" : d.kind == "amiga" ? "Amiga mouse" : "paddles";
            return std::string(what) + " (control port " + (d.port ? "2" : "1") + ")";
        };
        desc->expansionSlots.push_back(std::move(ms));
    }

    // Keyboard: a key drives the matrix (the CIA scan sees the C64 keys) and
    // the hardware scanner, which queues its typing event at $D610/$D619
    // using the modifier keys held in the matrix (matrix_to_ascii.vhdl).
    //
    // PC→MEGA65 function key mapping:
    //   PC ESC → RUN/STOP      PC F1 → ESC         PC F2 → ALT
    //   PC F3  → CAPS LOCK     PC F4 → NO SCROLL   PC ALT → MEGA
    //   PC F5  → F1/F2         PC F6 → F3/F4       PC F7 → F5/F6
    //   PC F8  → F7/F8         PC F9 → F9/F10      PC F10 → F10
    //   PC F11 → F11/F12       PC F12 → F12
    desc->onKey = [kbd, ioStub](const std::string& keyName, bool down) {
        // Normalise key name to uppercase
        std::string name = keyName;
        std::transform(name.begin(), name.end(), name.begin(), ::toupper);

        // PC ALT is the MEGA (C=) key; the MEGA65's ALT is on PC F2
        if (name == "ALT") name = "COMMODORE";

        // PC→MEGA65 function key remapping
        if      (name == "F1") name = "ESC";
        else if (name == "F2") name = "ALT";
        else if (name == "F3") name = "CAPS";
        else if (name == "F4") name = "NOSCRL";
        else if (name == "F5") name = "F1";
        else if (name == "F6") name = "F3";
        else if (name == "F7") name = "F5";
        else if (name == "F8") name = "F7";

        // GUI sends "CONTROL" for Ctrl key
        if (name == "CONTROL") name = "CTRL";

        // GUI sends "RUN_STOP" for ESC key
        if (name == "RUN_STOP") name = "RUNSTOP";

        // GUI/CLI key names -> MEGA65 key legends used by the matrix
        static const std::map<std::string, std::string> kAliases = {
            {"LEFT_SHIFT", "LSHIFT"}, {"RIGHT_SHIFT", "RSHIFT"},
            {"SEMICOLON", ";"}, {"COLON", ":"}, {"MINUS", "-"}, {"COMMA", ","},
            {"PERIOD", "."}, {"SLASH", "/"}, {"AT", "@"}, {"KPEQ", "="}, {"EQUALS", "="},
            {"PLUS", "+"}, {"ASTERISK", "*"}, {"UPARROW", "^"}, {"SQUOTE", "'"},
            {"BRACKET_LEFT", "["}, {"BRACKET_RIGHT", "]"},
            {"EXCLAIM", "!"}, {"DQUOTE", "\""}, {"HASH", "#"}, {"DOLLAR", "$"},
            {"PERCENT", "%"}, {"AMPERSAND", "&"}, {"LPAREN", "("}, {"RPAREN", ")"},
            {"QUESTION", "?"}, {"LESS", "<"}, {"GREATER", ">"},
            {"BACKSPACE", "DEL"}, {"DELETE", "DEL"}, {"ENTER", "RETURN"},
            {"SHIFT_L", "LSHIFT"}, {"SHIFT_R", "RSHIFT"}, {"MEGA", "COMMODORE"},
        };
        if (auto it = kAliases.find(name); it != kAliases.end()) name = it->second;

        // Only a key going down is typed: a host's auto-repeat sends more
        // key-downs, and the scanner repeats a held key itself
        const int keyNum = kbd->keyNumber(name);
        const bool wasDown = keyNum >= 0 && kbd->isKeyDown(keyNum);
        bool ok = kbd->pressKeyByName(name, down);
        if (ok && down && keyNum >= 0 && !wasDown) ioStub->typeKey(keyNum);
        return ok;
    };
    ioStub->setKeyboardHooks({
        [kbd]() { return kbd->modifiers(); },
        [kbd]() { return kbd->cursorLeftUp(); },
        // $D615-$D617: the key goes into the matrix and through the scanner,
        // as if typed; $52 holds RESTORE, $72 taps it (virtual_to_matrix.vhdl)
        [kbd, ioStub](uint8_t keyNum, bool down) {
            if (keyNum == 0x52 || keyNum == 0x72) {
                kbd->pressKeyByName("RESTORE", down);
                return;
            }
            kbd->setKey(keyNum, down);
            if (down) ioStub->typeKey(keyNum);
        },
        [kbd](int keyNum) { return kbd->isKeyDown(keyNum); },
    });
    kbd->setKeySink(desc->onKey);

    desc->deleters.push_back([bankCtrl]() { delete bankCtrl; });
    desc->deleters.push_back([keyReg]() { delete keyReg; });
    desc->deleters.push_back([dma]() { delete dma; });
    desc->deleters.push_back([audio]() { delete audio; });
    desc->deleters.push_back([mixer]() { delete mixer; });
    desc->deleters.push_back([math]() { delete math; });
    desc->deleters.push_back([serial]() { delete serial; });
    desc->deleters.push_back([exitTrap]() { delete exitTrap; });
    // rtc deleter removed (issue #109: RTC device disabled)
    desc->deleters.push_back([kbd]() { delete kbd; });
    desc->deleters.push_back([vic4]() { delete vic4; });
    desc->deleters.push_back([sidPair]() { delete sidPair; });
    desc->deleters.push_back([cia1]() { delete cia1; });
    desc->deleters.push_back([cia2]() { delete cia2; });
    desc->deleters.push_back([joy1]() { delete joy1; });
    desc->deleters.push_back([joy2]() { delete joy2; });
    desc->deleters.push_back([combined1B]() { delete combined1B; });

    // -----------------------------------------------------------------------
    // Create 45GS02 CPU
    // -----------------------------------------------------------------------
    CoreRegistry& reg = CoreRegistry::instance();
    ICore* cpu = reg.createCore("45GS02");
    if (!cpu) {
        delete desc;
        return nullptr;
    }

    cpu->setDataBus(mmu);
    cpu->setCodeBus(mmu);

    // Wire MapMmu to CPU so MAP instruction can update mapping state
    cpu->setMapMmu(static_cast<IMapController*>(mmu));

    // -----------------------------------------------------------------------
    // Load HYPPO Hypervisor ROM (16 KB)
    // -----------------------------------------------------------------------
    auto* cpu45 = static_cast<MOS45GS02*>(cpu);
    vic4->setHypervisorQuery([cpu45]() { return cpu45->isHypervisor(); });
    // $D706/$D707 jobs read their list through the CPU's view; inline jobs
    // start at the PC and continue the CPU after the list
    dma->setCpuBus(mmu);
    dma->setPcHooks([cpu45]() { return (uint16_t)cpu45->pc(); },
                    [cpu45](uint16_t pc) { cpu45->setPc(pc); });
    cpu45->setFastReadPages(mmu->fastPages(), physBus, mmu->fastPagesChip(), mmu->fastPagesPhys());

    // Set experimental prefix mode: default (false) = NEG/NEG always consumes as QUAD prefix
    // (current "buggy" behavior for compatibility); experimental (true) = NEG/NEG only consumes
    // if next instruction supports QUAD (peek-ahead, fixes flag contamination with STQ).
    // Can be set via environment variable or future CLI flag.
    const char* expMode = std::getenv("MMSIM_EXPERIMENTAL_PREFIX");
    if (expMode && std::string(expMode) == "1") {
        cpu45->setExperimentalPrefixMode(true);
        // Also enable experimental DMA operations (SWAP, MIX, MODULO)
        dma->setExperimentalDmaOps(true);
    }

    // Wire signals — use SharedIrqManager for proper wired-OR that drives
    // the CPU's IRQ/NMI pins.  SharedSignalLine doesn't push to the CPU.
    auto* irqMgr = new SharedIrqManager(cpu45);
    cia1->setIrqLine(irqMgr->createLine());
    eth->setIrqLine(irqMgr->createLine());       // iomapper.vhdl: ANDed into the CPU's IRQ
    vic4->setIrqLine(irqMgr->createLine());
    desc->deleters.push_back([irqMgr]() { delete irqMgr; });

    // NMI: CIA2 IRQ output is wired to CPU NMI on Commodore.
    // RESTORE key also triggers NMI.  Use SharedNmiManager for wired-OR.
    auto* nmiMgr = new SharedNmiManager(cpu45);
    cia2->setIrqLine(nmiMgr->createLine()); // CIA2 IRQ → CPU NMI
    kbd->setRestoreLine(nmiMgr->createLine());
    desc->deleters.push_back([nmiMgr]() { delete nmiMgr; });

    // An RS-232 cartridge on the expansion port, fitted at run time (VICE
    // c64acia1.c): a SwiftLink or Turbo232 at $DE00, $DF00 or $D700, on NMI,
    // ticking with the 1 MHz devices; its far end: CLI serial (e.g. modem)
    {
        ISignalLine* aciaNmi = nmiMgr->createLine();
        auto acia = rs232Acia;
        desc->deleters.push_back([acia]() { delete *acia; *acia = nullptr; });
        MachineDescriptor::ExpansionSlot rs;
        rs.name = "rs232";
        rs.description = "An RS-232 cartridge on the expansion port; its far end: CLI serial";
        rs.devices = {{"swiftlink", "SwiftLink: a 6551 ACIA with a 3.6864 MHz crystal (up to 38400 bps), interrupting on NMI",
                       {"DE00", "DF00", "D700"}, "DE00"},
                      {"turbo232", "Turbo232: a SwiftLink with an enhanced control register for 57600, 115200 and 230400 bps",
                       {"DE00", "DF00", "D700"}, "DE00"}};
        rs.install = [io, acia, aciaNmi, speed](const std::string& device, const std::string& option, std::string& err) {
            auto remove = [&]() {
                if (!*acia) return;
                io->setDeviceClocked(*acia, false);
                io->unregisterHandler(*acia);
                aciaNmi->set(false);
                delete *acia;
                *acia = nullptr;
            };
            if (device.empty()) { remove(); return true; }
            if (device != "swiftlink" && device != "turbo232") { err = "no device '" + device + "' for the rs232 slot (swiftlink, turbo232)"; return false; }
            auto* a = new Acia6551(0xDE00);
            a->setMode(device == "swiftlink" ? Acia6551::Mode::SwiftLink : Acia6551::Mode::Turbo232);
            if (!a->setOption("base", option.empty() ? "DE00" : option, err)) { delete a; return false; }
            remove();
            a->setName(device == "swiftlink" ? "SwiftLink" : "Turbo232");
            a->setClockHz(speed->phiHz);
            a->setIrqLine(aciaNmi);
            *acia = a;
            io->registerHandler(a);
            io->setDeviceClocked(a);
            return true;
        };
        rs.info = [acia]() -> std::string {
            if (!*acia) return "";
            char b[8];
            std::snprintf(b, sizeof b, "%04X", (*acia)->baseAddr());
            return std::string((*acia)->mode() == Acia6551::Mode::SwiftLink ? "swiftlink" : "turbo232") + " (" + (*acia)->name() + ", " + b + ")";
        };
        desc->expansionSlots.push_back(std::move(rs));
    }

    // KEY register: block personality changes while in hypervisor mode
    keyReg->setHypervisorCheck([cpu45]() { return cpu45->isHypervisor(); });

    // Hypervisor trap entry/exit (gs4510.vhdl TrapToHypervisor / ReturnFromHypervisor):
    // save the CPU port, VIC I/O mode and DMA list address into $D650-$D658, give
    // the hypervisor port $3F/$35 and MEGA65 I/O, and restore them all on exit.
    // I/O mode bits: 00 = C64, 01 = C65, 10 = Ethernet, 11 = MEGA65.
    cpu45->setHypervisorHooks(
        [bankCtrl, keyReg, dma](HypervisorState& h) {
            static const uint8_t kModeBits[] = { 0, 1, 3, 2 };  // indexed by IopersonalityMode
            h.port00      = bankCtrl->portDdr();
            h.port01      = bankCtrl->portValue();
            h.vicMode     = kModeBits[(int)keyReg->getCurrentPersonality()];
            h.dmaListAddr = dma->listAddr();
            bankCtrl->setPort(0x3F, 0x35);
            keyReg->setPersonality(IopersonalityMode::MEGA65);
        },
        [bankCtrl, keyReg, dma](const HypervisorState& h) {
            static const IopersonalityMode kModes[] = {
                IopersonalityMode::C64, IopersonalityMode::C65,
                IopersonalityMode::ETHERNET, IopersonalityMode::MEGA65 };
            bankCtrl->setPort(h.port00, h.port01);
            keyReg->setPersonality(kModes[h.vicMode & 3]);
            dma->setListAddr(h.dmaListAddr);
        });

    // Wire hypervisor mode query (ROM banking disabled in hypervisor mode)
    bankCtrl->setHypervisorQuery([cpu45]() -> bool {
        return cpu45->isHypervisor();
    });
    // SD card: disk image mount registers are hypervisor-only; BUFSEL view
    sdcard->setHypervisorQuery([cpu45]() -> bool { return cpu45->isHypervisor(); });

    uint8_t* hyperRom = nullptr;
    {
        hyperRom = new uint8_t[16384];
        bool hyperLoaded = false;

        // Search paths for HICKUP.M65 — from JSON config or defaults
        json hyperPathsJson = json::array({"roms/mega65/HICKUP.M65", "HICKUP.M65",
                                           "~/.local/share/xemu-lgb/mega65/HICKUP.M65"});
        if (cfg.contains("roms")) {
            for (const auto& r : cfg["roms"]) {
                if (r.value("label", "") == "hyppo" && r.contains("paths"))
                    hyperPathsJson = r["paths"];
            }
        }
        std::string hyperPath = findFile(hyperPathsJson);
        if (!hyperPath.empty()) {
            std::ifstream f(hyperPath, std::ios::binary);
            if (f.good()) {
                f.read((char*)hyperRom, 16384);
                if (f.gcount() == 16384) {
                    hyperLoaded = true;
                    m65Log()->debug("Loaded HYPPO from: {}", hyperPath);
                }
            }
        }
        if (!hyperLoaded) {
            const char* msg = "HYPPO (HICKUP.M65) not found, falling back to the ROM reset vector; "
                              "run 'importmega65' to install it.";
            m65Log()->warn("{}", msg);
            desc->warnings.push_back(msg);
        }

        if (hyperLoaded) {
            cpu45->setHypervisorRom(hyperRom, 16384);
            // Map hypervisor RAM as a writable region on the physical bus at
            // $0FFF8000-$0FFFBFFF. This uses the SAME buffer as m_hyperRam,
            // so DMA writes to $0FFF8000+ (e.g. longpeek results) are visible
            // to the CPU via the hypervisor overlay at $8000-$BFFF.
            physBus->addRegion(0x0FFF8000, 16384, cpu45->hyperRam(), true);
            desc->deleters.push_back([hyperRom]() { delete[] hyperRom; });

            // Wire hypervisor overlay into MapMmu so debugger reads see
            // HYPPO code at $8000-$BFFF when CPU is in hypervisor mode
            mmu->setHypervisorOverlay(
                [cpu45]() { return cpu45->isHypervisor(); },
                cpu45->hyperRam(), 0x8000, 16384);
        } else {
            // No HYPPO — fall back to standard 6502 reset vector
            delete[] hyperRom;
            hyperRom = nullptr;
        }

        // Wire hypervisor registers ($D640-$D67F)
        auto* hyperRegs = new HypervisorRegs(cpu45);
        *georamLatch = hyperRegs;
        io->registerHandler(hyperRegs);
        io->setClaimRanges(hyperRegs, {{0xD640, 0xD67F}});
        io->setUnticked(hyperRegs);
        desc->deleters.push_back([hyperRegs, physBus, cpu45]() {
            physBus->setWriteProtect(1, 0, nullptr);
            cpu45->setInterruptDefer(nullptr);
            delete hyperRegs;
        });
        // $D67D bit 4 is the force_fast "POKE 0,65" sets; bit 6's interrupt
        // defer window is timed on the device (phi) clock
        hyperRegs->setFeatureHooks({
            [bankCtrl]() { return bankCtrl->forceFast(); },
            [bankCtrl](bool on) { bankCtrl->setForceFast(on); },
            [speed]() -> uint64_t { return speed->clocks; },
        });
        cpu45->setInterruptDefer([hyperRegs]() { return hyperRegs->interruptsDeferred(); });
        // GeoRAM's block/page registers (gs4510.vhdl) latch writes whose long
        // address is $FFDxFFF/$FFDxFFE (the physical bus's windows catch the
        // 28-bit ones): $DFFF/$DFFE resolve there instead of to the expansion
        // port while the sector buffer or CRAM2K is mapped, or in the Ethernet
        // personality (viciii_iomode, even in the hypervisor). The core never
        // uses the result: no $DExx window.
        for (uint16_t a : {0xDFFE, 0xDFFF}) {
            io->addWriteWatch(a, std::function<void(uint8_t)>([=](uint8_t v) {
                if (sdcard->isBufferMapped() || (vic4->d030() & VIC3::D030_CRAM2K)
                    || keyReg->getCurrentPersonality() == IopersonalityMode::ETHERNET)
                    hyperRegs->georamWrite((uint8_t)a, v);
            }));
        }
        // The 6502 personality (gs4510.vhdl emu6502): C64 I/O (viciii_iomode
        // "00") with $D67D bit 5 (force_4502) clear, except for code meant to
        // need the 4502: anything with MAP on, and the KERNAL. The VHDL's
        // KERNAL test is reg_pc(15 downto 11) = "111", which numeric_std
        // compares as numbers: PC $3800-$3FFF (with HIRAM), not $E000-$FFFF.
        cpu45->setPersonality6502([keyReg, hyperRegs, bankCtrl, cpu45](uint16_t pc) {
            if (keyReg->getCurrentPersonality() != IopersonalityMode::C64) return false;
            if (hyperRegs->features() & 0x20) return false;
            const bool hiram = (bankCtrl->portValue() & 0x02) || !(bankCtrl->portDdr() & 0x02);
            if ((pc >> 11) == 7 && hiram) return false;
            auto* mmu = cpu45->getMapMmu();
            return !mmu || mmu->getMapState().enables == 0;
        });
        // $D67D.2: HYPPO write-protects the ROM's RAM ($20000-$3FFFF) before
        // it starts the ROM; only the hypervisor may write it then (CPU and DMA)
        physBus->setWriteProtect(0x20000, 0x3FFFF, [hyperRegs, cpu45]() {
            return hyperRegs->romWriteProtected() && !cpu45->isHypervisor();
        });

        // Call intercepts (machines/mega65.json "intercepts") see each user-mode trap first
        hyperRegs->setCallIntercept([desc, cpu45](uint8_t trap, uint8_t function) -> bool {
            return dispatchCallIntercepts(*desc, *cpu45, trap, function);
        });
    }

    desc->cpus.push_back({"main", cpu, mmu, mmu, nullptr, true, 1});

    // Intercepts from machines/mega65.json. Without an "intercepts" key, the
    // HYPPO DOS calls served from a host folder are the ones the machine has
    // always virtualised (with the old "hdos.paths" if given); [] means none.
    {
        registerHdosIntercept();
        json ispec = json::object();
        if (cfg.contains("intercepts")) {
            ispec["intercepts"] = cfg["intercepts"];
        } else {
            json hdosSpec = defaultHdosInterceptSpec();
            if (cfg.contains("hdos") && cfg["hdos"].contains("paths"))
                hdosSpec["paths"] = cfg["hdos"]["paths"];
            ispec["intercepts"] = json::array({hdosSpec});
        }
        installIntercepts(*desc, ispec);
    }

    // Auto-mount SD card image — paths from JSON config (#50)
    {
        json sdPaths = json::array();
        if (cfg.contains("sdcard") && cfg["sdcard"].contains("paths"))
            sdPaths = cfg["sdcard"]["paths"];

        std::string sdPath = findFile(sdPaths);
        if (!sdPath.empty() && sdcard->mountImage(sdPath)) {
            m65Log()->debug("Mounted SD card image: {}", sdPath);
        } else {
            const char* msg = "No SD card image found (searched sdcard.paths in machines/mega65.json, e.g. "
                              "~/.local/share/xemu-lgb/mega65/mega65.img). HYPPO loads MEGA65.ROM from the SD card, so "
                              "the boot will stop at HYPPO's ROM selection menu instead of reaching BASIC 65.";
            m65Log()->warn("{}", msg);
            desc->warnings.push_back(msg);
        }
    }


    // Bus contention model (#20): shared phi_backlog counter.
    // VIC-IV adds badline stall cycles; DMA halt and backlog stall the CPU.
    // Matches VHDL gs4510.vhdl phi_pause / phi_backlog mechanism.
    auto phiBacklog = std::make_shared<int>(0);
    // A keycode frame's hyperrupt (etherload enabled) waits for the next
    // instruction outside the hypervisor: trap $48 (gs4510.vhdl)
    auto ethTrap = std::make_shared<bool>(false);
    eth->setHyperruptHandler([ethTrap]() { *ethTrap = true; });
    // Any other keycode is a PS/2 scan code (ps2_to_matrix.vhdl): into the
    // matrix and the scanner as a virtual key is, joystick lines onto the ports
    auto* ps2 = new Mega65Ps2Keys();
    ps2->setEnabled([ioStub]() { return ioStub->ps2Enabled(); });
    ps2->setOutputs({
        [kbd, ioStub](int keyNum, bool down) {
            kbd->setKey(keyNum, down);
            if (down) ioStub->typeKey((uint8_t)keyNum);
        },
        [kbd](bool down) { kbd->pressKeyByName("RESTORE", down); },
        [kbd]() { kbd->pressKeyByName("CAPS", true); },
        [ctl](int port, uint8_t bits) { ctl->joy[port & 1]->setSecondary(bits); ctl->refresh(port & 1); },
    });
    eth->setScanCodeHandler([ps2](uint16_t code) { ps2->keycode(code); });
    desc->deleters.push_back([ps2]() { delete ps2; });
    // machines/mega65.json "floppy": {"instantFormat": true}: a format on a
    // D81 image completes at once (xemu), not BUSY for ever (the VHDL)
    if (cfg.contains("floppy") && cfg["floppy"].is_object() && cfg["floppy"].contains("instantFormat") &&
        cfg["floppy"]["instantFormat"].is_boolean())
        fdc->setInstantFormat(cfg["floppy"]["instantFormat"].get<bool>());
    // machines/mega65.json "ethernet": {"tap": "tap0", "remoteControl": true,
    // "capture": "frames.pcap"}, or {"nat": true, "forward": ["2323:23"]}
    // (user-mode NAT; host port 2323 reaches the MEGA65's port 23)
    if (cfg.contains("ethernet") && cfg["ethernet"].is_object()) {
        const json& e = cfg["ethernet"];
        std::string err;
        if (e.contains("remoteControl") && e["remoteControl"].is_boolean())
            eth->setRemoteControl(e["remoteControl"].get<bool>());
        if (e.contains("capture") && e["capture"].is_string() && !eth->openCapture(e["capture"].get<std::string>(), err))
            m65Log()->warn("Ethernet capture: {}", err);
        if (e.contains("tap") && e["tap"].is_string() && !eth->attachTap(e["tap"].get<std::string>(), err))
            m65Log()->warn("Ethernet: {}", err);
        if (e.contains("nat") && e["nat"].is_boolean() && e["nat"].get<bool>()) {
            eth->attachNat(err);
            if (e.contains("forward") && e["forward"].is_array())
                for (const auto& fw : e["forward"]) {
                    if (!fw.is_string()) continue;
                    // "[addr:]hostport:guestport"
                    const std::string f = fw.get<std::string>();
                    const size_t last = f.rfind(':');
                    if (last == std::string::npos) continue;
                    std::string host = f.substr(0, last), addr = "127.0.0.1";
                    const size_t c = host.rfind(':');
                    if (c != std::string::npos) { addr = host.substr(0, c); host = host.substr(c + 1); }
                    const int hp = std::atoi(host.c_str()), gp = std::atoi(f.substr(last + 1).c_str());
                    if (hp <= 0 || hp > 65535 || gp <= 0 || gp > 65535 ||
                        !eth->forwardPort((uint16_t)hp, (uint16_t)gp, err, addr))
                        m65Log()->warn("Ethernet forward {}: {}", f, err.empty() ? "bad ports" : err);
                }
        }
    }
    vic4->setStallBacklog(phiBacklog.get());

    // Scheduler: tick I/O devices after each CPU step (needed for cycle-by-cycle DMA).
    // Three stall sources: DMA halt, badline backlog, and I/O wait states.
    // Speeds by gs4510.vhdl's select bits, in half MHz: 1, 2, 3.5, 40.5 MHz.
    // The math unit's cycle counters ($D7F2-$D7F9) count CPU cycles, taken
    // when read: it needs no tick
    math->setCycleSource(&speed->cpuCycles);
    io->setUnticked(math);
    dma->setDivBusyHook([math]() { return math->divBusy(); });
    static const int kHalfRatioBySelect[8] = {
        4,   // 000: 2 MHz
        81,  // 001: 40.5 MHz
        7,   // 010: 3.5 MHz
        81,  // 011: 40.5 MHz
        2,   // 100: 1 MHz
        2,   // 101: 1 MHz (VFAST without FAST)
        7,   // 110: 3.5 MHz
        81,  // 111: 40.5 MHz
    };
    auto halfRatio = [vic4, bankCtrl, cpu45, kbd]() -> int {
        // The hypervisor, force_fast ("POKE 0,65", $D67D bit 4) and a locked
        // ASC/DIN (CAPS LOCK) key, the keyboard's fast key, run at full speed
        // (gs4510.vhdl: the slow-down needs fast_key = '1')
        if (cpu45->isHypervisor() || bankCtrl->forceFast() || kbd->capsLock()) return 81;
        return kHalfRatioBySelect[vic4->cpuSpeedSelect() & 7];
    };
    // The audio DMA runs on the 40.5 MHz clock: the scheduler syncs it when
    // it is due (every instruction while a channel plays), not every tick
    audio->setClockSource(&speed->clocks);
    dma->setClockSource(&speed->clocks);             // floppy / SID mode waits
    dma->setSidSampleHook([sidPair]() { return sidPair->rightSidByte(); });
    dma->setFloppyWrite([fdc](uint64_t at) { fdc->writePulse(at); });
    dma->setAudioBusy([audio]() { return audio->fetchBusy(); });
    opl->setClockSource(&speed->clocks);
    opl->reset();
    eth->setClockSource(&speed->clocks);
    // $DExx/$DFxx reach the expansion port outside the Ethernet personality
    opl->setIoActive([keyReg]() { return keyReg->getCurrentPersonality() != IopersonalityMode::ETHERNET; });
    vdc->setMemory(physBus);
    vdc->setActive([math, cpu45, keyReg]() {
        if (!(math->cpuControl() & 0x04) || cpu45->isHypervisor()) return false;
        const auto mode = keyReg->getCurrentPersonality();
        return mode == IopersonalityMode::MEGA65 || mode == IopersonalityMode::ETHERNET;
    });
    sdcard->setFloppyLines([fdc]() { return fdc->readLines(); }, [fdc](uint8_t v) { fdc->writeLines(v); });
    fdc->setClock([speed]() { return speed->clocks; });
    dma->setFloppyFlux([fdc](uint64_t now, uint64_t& at, uint16_t& gap) { return fdc->nextFlux(now, at, gap); });
    io->setUnticked(audio);
    // Their tick() does nothing (the OPL2 runs on the 40.5 MHz clock the
    // scheduler syncs it to)
    for (IOHandler* h : std::initializer_list<IOHandler*>{ opl, mixer, bankCtrl, keyReg, serial, exitTrap, sdcard, vdc })
        io->setUnticked(h);
    // The video standard ($D06F bit 7) sets the phi clock and the CIAs' TOD
    // input, the VIC-IV's frame pulse (iomapper.vhdl todclock =>
    // viciv_frame_indicate): 50 Hz in PAL, 60 Hz in NTSC
    vic4->setStandardHook([=](bool ntsc) {
        speed->phiHz = ntsc ? 1022727 : 984375;
        desc->clockHz = speed->phiHz;
        for (IOHandler* h : std::initializer_list<IOHandler*>{ sidPair, cia1, cia2, ioStub, bufferedUart })
            h->setClockHz(speed->phiHz);
        if (*rs232Acia) (*rs232Acia)->setClockHz(speed->phiHz);
        cia1->setPowerHz(ntsc ? 60 : 50);
        cia2->setPowerHz(ntsc ? 60 : 50);
    });
    vic4->applyVideoStandard();
    // gs4510.vhdl: the background fetches run only with the CPU at 40 MHz
    audio->setFullSpeed([halfRatio]() { return halfRatio() == 81; });
    // The divider counts 40.5 MHz clocks from its write, which comes at the
    // storing instruction's last cycle: the clock the instruction started at
    // plus its cycles so far (a CPU cycle is 1, ~11.6, ~20.6 or ~41 clocks
    // at 40.5, 3.5, 2 and 1 MHz)
    math->setClock([speed, cpu45, halfRatio]() {
        const int at = cpu45->accessCycle();
        if (!at) return speed->clocks;
        const int r = halfRatio();
        const uint64_t perCycle = r == 81 ? 1 : (uint64_t)(40500000.0 * (r == 7 ? 2.0 / 7 : r == 4 ? 0.5 : 1.0) / speed->phiHz + 0.5);
        return speed->clocks + (uint64_t)at * perCycle;
    });
    audio->setIrq([cpu45]() { cpu45->raiseInternalIrq(); });
    // (the F011's tick only checks whether an image is due to be written back)
    for (IOHandler* h : std::initializer_list<IOHandler*>{ vic4, sidPair, cia1, cia2, kbd, ioStub, bufferedUart, fdc })
        io->setDeviceClocked(h);

    desc->getWarp = [speed]() { return speed->warp; };
    desc->setWarp = [speed](bool on) { speed->warp = on; speed->phiAcc = 0; };
    desc->cpuSpeedMHz = [halfRatio]() { return halfRatio() / 2.0; };
    desc->cpuSpeeds = { 1.0, 2.0, 3.5, 40.5 };
    // Real time (#169): pace the ~1 MHz phi clock the devices run on. Warp (max) is unpaced.
    desc->clockHz = speed->phiHz;
    desc->deviceCycles = [speed]() { return speed->phiTotal; };
    desc->deviceCycleCounter = &speed->phiTotal;
    // The VIC-IV's raster runs on the phi clock (deviceCycles()), warp or not
    desc->rasterPosition = [speed, vic4](RasterPosition& r) {
        r.clock = speed->phiTotal;
        r.line = vic4->rasterLine();
        r.cycleInLine = vic4->rasterCycle();
        r.cyclesPerLine = vic4->cyclesPerLine();
        r.linesPerFrame = vic4->linesPerFrame();
        return true;
    };
    desc->setCpuSpeedMHz = [vic4, bankCtrl](double mhz) {
        // Speed select bits as gs4510.vhdl decodes them (see kHalfRatioBySelect)
        int sel;
        if      (mhz == 1.0)  sel = 0b100;
        else if (mhz == 2.0)  sel = 0b000;
        else if (mhz == 3.5)  sel = 0b110;
        else if (mhz == 40.5) sel = 0b111;
        else return false;
        vic4->setCpuSpeedSelect(sel);
        bankCtrl->setForceFast(false);
        return true;
    };

    // $D710: BADLEN and BADEXTRA set the badline stall, BRCOST the 1/2 MHz
    // branch charge; SLIEN is looked at as each interrupt is taken
    math->setCpuControlHook([vic4, cpu45, phiBacklog](uint8_t v) {
        vic4->setStallBacklog((v & 0x01) ? phiBacklog.get() : nullptr);
        vic4->setBadlineExtraCycles((v >> 4) & 3);
        cpu45->setChargeBranches(v & 0x08);
    });
    vic4->setBadlineExtraCycles((Mega65MathDevice::CPU_CONTROL_RESET >> 4) & 3);
    // What a step derives from the CPU's speed, kept until one of its inputs
    // changes (#490): the speed (hypervisor, force_fast, CAPS LOCK and the
    // select bits, as halfRatio), SLIEN, warp and the phi clock, packed into
    // a key compared every step. The clock ratios hold what phiPerCycle gives.
    struct ClockStep {
        bool direct = true;        // one per CPU cycle (no division)
        uint64_t num = 1, den = 1; // per CPU cycle: num / den
        uint64_t cden = 1;         // 40.5 MHz clocks: den * phiHz (as clockDen)
    };
    struct SpeedCache {
        uint64_t key = ~0ull;
        int real = 81, ratio = 81;
        bool slien = false;
        MOS45GS02::Timing timing = MOS45GS02::Timing::Fast;
        ClockStep clk, phi;        // 40.5 MHz clocks at real, phi cycles at ratio
        ClockStep clk81, phi81;    // the same at 40.5 MHz (an interrupt below it)
    };
    auto cache = std::make_shared<SpeedCache>();
    desc->schedulerStep = [dma, audio, opl, math, phiBacklog, speed, cache, cpu45, ethTrap,
                           vic4, bankCtrl, kbd, eth](MachineDescriptor& d) -> int {
        SpeedCache& sc = *cache;
        {
            const uint64_t key = (uint64_t)cpu45->isHypervisor() | (uint64_t)bankCtrl->forceFast() << 1 |
                                 (uint64_t)kbd->capsLock() << 2 | (uint64_t)(vic4->cpuSpeedSelect() & 7) << 3 |
                                 (uint64_t)(math->cpuControl() & 0x02) << 5 | (uint64_t)speed->warp << 7 |
                                 (uint64_t)speed->phiHz << 8;
            if (key != sc.key) {
                sc.key = key;
                // The hypervisor, force_fast ("POKE 0,65", $D67D bit 4) and a
                // locked ASC/DIN (CAPS LOCK) key, the keyboard's fast key, run
                // at full speed (gs4510.vhdl: the slow-down needs fast_key = '1')
                sc.real = (cpu45->isHypervisor() || bankCtrl->forceFast() || kbd->capsLock())
                        ? 81 : kHalfRatioBySelect[vic4->cpuSpeedSelect() & 7];
                sc.ratio = speed->warp ? 2 : sc.real;
                sc.slien = math->cpuControl() & 0x02;
                // Instruction timing follows the real speed, warp or not (#4)
                sc.timing = sc.real <= 4 ? MOS45GS02::Timing::Slow
                          : sc.real == 7 ? MOS45GS02::Timing::C65 : MOS45GS02::Timing::Fast;
                // Phi cycles a CPU cycle takes at a speed: 1, 1/2 and 2/7 at 1,
                // 2 and 3.5 MHz (a cycle per phi_1mhz/2mhz/3mhz tick); phiHz /
                // 40.5 MHz at full speed
                auto per = [&](int r, uint64_t& num, uint64_t& den) {
                    switch (r) {
                        case 2:  num = 1; den = 1; break;
                        case 4:  num = 1; den = 2; break;
                        case 7:  num = 2; den = 7; break;
                        default: num = speed->phiHz; den = 40500000; break;
                    }
                };
                // The 40.5 MHz clocks: cycles * (phi a cycle) * 40.5 MHz / phiHz,
                // which at 40.5 MHz is the cycles themselves
                auto clkAt = [&](int r) {
                    ClockStep c;
                    per(r, c.num, c.den);
                    c.cden = c.den * speed->phiHz;
                    c.direct = r == 81;
                    c.num *= 40500000ull;
                    return c;
                };
                auto phiAt = [&](int r) {
                    ClockStep c;
                    per(r, c.num, c.den);
                    c.direct = speed->warp || r == 2;
                    return c;
                };
                sc.clk = clkAt(sc.real);
                sc.phi = phiAt(sc.ratio);
                sc.clk81 = clkAt(81);
                sc.phi81 = phiAt(speed->warp ? sc.ratio : 81);
            }
        }
        // Advance devices by `cycles` CPU cycles: CPU-clocked devices by the
        // cycles, phi-clocked ones by the phi cycles that elapsed. The
        // divisions run only when a whole clock (or phi cycle) is due.
        auto advance = [&](uint64_t cycles, const ClockStep& clk, const ClockStep& ph) {
            speed->cpuCycles += cycles;
            if (clk.cden != speed->clockDen) { speed->clockDen = clk.cden; speed->clockAcc = 0; }
            if (clk.direct) {
                speed->clocks += cycles;
            } else {
                speed->clockAcc += cycles * clk.num;
                if (speed->clockAcc >= clk.cden) {
                    const uint64_t q = speed->clockAcc / clk.cden;
                    speed->clocks += q;
                    speed->clockAcc -= q * clk.cden;
                }
            }
            if (speed->clocks >= audio->nextEvent()) audio->sync();
            if (speed->clocks >= opl->nextEvent()) opl->sync();
            if (!d.ioRegistry) return;
            if (ph.direct) {
                speed->phiTotal += cycles;
                d.ioRegistry->tickAll(cycles);
                return;
            }
            if (ph.den != speed->phiDen) { speed->phiDen = ph.den; speed->phiAcc = 0; }
            speed->phiAcc += cycles * ph.num;
            uint64_t phi = 0;
            if (speed->phiAcc >= ph.den) {
                phi = speed->phiAcc / ph.den;
                speed->phiAcc -= phi * ph.den;
            }
            speed->phiTotal += phi;
            d.ioRegistry->tickAll(cycles, phi);
        };
        const int real = sc.real;

        if (dma->isHaltRequested()) {
            // DMA active: tick devices (processes one DMA byte), CPU stays halted
            advance(1, sc.clk, sc.phi);
            return 1;
        }
        // The Ethernet bus monitor's arrest (ethernet.vhdl cpu_arrest)
        if (eth->monitoring() && eth->cpuArrested()) {
            advance(1, sc.clk, sc.phi);
            return 1;
        }
        if (*phiBacklog > 0) {
            if (!speed->warp && sc.ratio == 81) {
                // gs4510.vhdl applies badline/phi backlog only below full speed
                *phiBacklog = 0;
            } else {
                // Badline or I/O stall: CPU paused, tick devices to count down
                (*phiBacklog)--;
                advance(1, sc.clk, sc.phi);
                return 1;
            }
        }
        cpu45->setTiming(sc.timing);
        if (*ethTrap && !cpu45->isHypervisor()) {
            *ethTrap = false;
            cpu45->enterHypervisor((uint16_t)(0x8000 + Mega65Ethernet::TRAP_ETHERNET * 4));
        }
        cpu45->setSlowInterrupts(sc.slien);
        const uint64_t clocksBefore = speed->clocks;
        int cycles = d.cpus[0].cpu->step();
        // The clocks the CPU used chip RAM in hold off an audio fetch (at
        // 40.5 MHz a cycle is a clock; below it fetches wait anyway)
        if (real == 81 && audio->needsCpuBus()) audio->addCpuBus((uint32_t)cycles, cpu45->busFree());
        // Interrupts below full speed (gs4510.vhdl InterruptPushPCL): with
        // $D710 bit 1 (SLIEN) they are charged 7 cycles at the CPU's speed,
        // a BRK on top of its own (an IRQ/NMI's charge is the CPU's,
        // interruptCycles). One that charges nothing costs only its states'
        // 40.5 MHz clocks.
        if (real != 81) {
            const auto kind = cpu45->lastStepKind();
            if (kind == MOS45GS02::StepKind::Interrupt && cycles == 0) {
                advance(8, sc.clk81, sc.phi81);
                return 8;
            }
            if (kind == MOS45GS02::StepKind::Brk && sc.slien) cycles += 7;
        }
        advance((uint64_t)cycles, sc.clk, sc.phi);
        if (eth->monitoring()) eth->logActivity(speed->clocks - clocksBefore);
        return cycles;
    };

    // BASIC's READY. prompt, as xemu's -prg waits for it (inject.c
    // is_ready_on_screen): outside the hypervisor, a "READY." line with the
    // cursor under it, shown as a reversed space ($A0) or, on newer ROMs, a
    // space with the reverse attribute in colour RAM. The boot clears memory,
    // so a program loaded before this is lost (#455).
    desc->readyVector = 0x0302;   // BASIC 65's imain: ready_2 prints READY., then jmp (imain) (#531)
    desc->atReadyPrompt = [vic4, physBus, cpu45]() -> bool {
        if (cpu45->isHypervisor()) return false;
        static const uint8_t kReady[] = {0x12, 0x05, 0x01, 0x04, 0x19, 0x2E};   // screen codes
        const bool locked = vic4->isLocked();
        const uint32_t screen = vic4->videoAddr(vic4->screenBase());
        int width = locked ? 40 : vic4->getLineStep();
        if (width <= 0) width = (vic4->d031() & 0x80) ? 80 : 40;
        const int rows = locked ? 25 : std::min(vic4->getDispRows(), 60);
        const uint32_t colour = 0x0FF80000 + (locked ? 0 : vic4->getColBase());
        for (int r = 1; r < rows; ++r) {
            const uint32_t line = screen + (uint32_t)(r * width);
            bool match = true;
            for (int i = 0; i < 6 && match; ++i)
                match = physBus->peek8(line - (uint32_t)width + (uint32_t)i) == kReady[i];
            if (!match) continue;
            const uint8_t under = physBus->peek8(line);
            if (under == 0xA0) return true;
            if (under == 0x20 && (physBus->peek8(colour + (uint32_t)(r * width)) & 0xF0) == 0x20) return true;
        }
        return false;
    };
    // A PRG into bank 0 at READY, as xemu's prg_inject_callback: at $0801 (C64
    // BASIC) the end pointer $2D/$2E, at $2001 (BASIC 65) $82/$83 and $AE/$AF
    desc->injectPrg = [physBus](const std::vector<uint8_t>& prg, bool* basicProgram, std::string& err) -> bool {
        if (prg.size() < 3) { err = "too short for a PRG"; return false; }
        const uint32_t load = prg[0] | (prg[1] << 8);
        const uint32_t end = load + (uint32_t)prg.size() - 2;
        if (end > 0x10000) { err = "runs past $FFFF"; return false; }
        for (size_t i = 2; i < prg.size(); ++i) physBus->write8(load + (uint32_t)i - 2, prg[i]);
        const bool basic = load == 0x0801 || load == 0x2001;
        if (load == 0x0801) {
            physBus->write8(0x2D, (uint8_t)end); physBus->write8(0x2E, (uint8_t)(end >> 8));
        } else if (load == 0x2001) {
            physBus->write8(0x82, (uint8_t)end); physBus->write8(0x83, (uint8_t)(end >> 8));
            physBus->write8(0xAE, (uint8_t)end); physBus->write8(0xAF, (uint8_t)(end >> 8));
        }
        if (basicProgram) *basicProgram = basic;
        return true;
    };

    // Reset callback: reset all I/O devices, then CPU.
    // Load reset vectors from ROM ($FFFA, $FFFC, $FFFE) per MEGA65 specification.
    // If HYPPO is loaded, it enters hypervisor mode; otherwise start at C65 KERNAL.
    desc->onReset = [physBus, romBuf, romFileLoaded, bramImage](MachineDescriptor& d) {
        // Hard reset: restore the ROM image at $20000-$3FFFF (the previous run
        // may have changed it), as xemu does before re-entering HYPPO. Without
        // a host ROM file, HYPPO reloads it from the SD card.
        if (romFileLoaded)
            for (uint32_t i = 0; i < 128 * 1024; i++)
                physBus->write8(0x020000 + i, romBuf[i]);
        // The BRAM contents too (the flash utility HYPPO runs from $50000)
        for (const auto& [addr, bytes] : *bramImage)
            for (size_t i = 0; i < bytes.size(); i++)
                physBus->write8(addr + (uint32_t)i, bytes[i]);
        if (d.ioRegistry) d.ioRegistry->resetAll();
        for (auto& slot : d.cpus)
            if (slot.cpu) slot.cpu->reset();

        auto* cpu = static_cast<MOS45GS02*>(d.cpus[0].cpu);

        // Read vectors directly from ROM buffer ($FFFA-$FFFF)
        uint8_t nmiLo = romBuf[0x1FFFA];
        uint8_t nmiHi = romBuf[0x1FFFB];
        uint8_t resetLo = romBuf[0x1FFFC];
        uint8_t resetHi = romBuf[0x1FFFD];
        uint8_t irqLo = romBuf[0x1FFFE];
        uint8_t irqHi = romBuf[0x1FFFF];

        uint16_t nmiVec = nmiLo | ((uint16_t)nmiHi << 8);
        uint16_t resetVec = resetLo | ((uint16_t)resetHi << 8);
        uint16_t irqVec = irqLo | ((uint16_t)irqHi << 8);

        m65Log()->debug("ROM vectors: NMI=${:04X} RESET=${:04X} IRQ=${:04X}", nmiVec, resetVec, irqVec);

        // With HYPPO loaded, cpu->reset() has entered hypervisor mode at $8100
        // (gs4510.vhdl reset: trap $40). Let HYPPO initialise the machine, load
        // the ROM and exit to its reset vector, as on hardware and in xemu.
        if (cpu->isHypervisor()) {
            m65Log()->debug("Booting via HYPPO at ${:04X}", cpu->pc());
            return;
        }

        // cpu->reset() already initialized all registers from reset vector at $FFFC-$FFFD.
        // Only override P register for boot flags.
        cpu->regWrite(7, 0x24);         // P: I=1 (disable IRQ), E=0 (16-bit native mode)

        // Initialize MAP state: enable block 7 to overlay ROM at $E000-$FFFF.
        // The ROM is stored at physical $020000-$03FFFF, so we need to:
        // - Set megabyteLow/High to MB 2 (0x020000 base)
        // - Enable block 7 with offset 0xE000 to map $E000-$FFFF to ROM
        auto* mc = cpu->getMapMmu();
        if (mc) {
            MapState ms;
            memset(&ms, 0, sizeof(ms));
            ms.megabyteLow = 0x020000;   // ROM physical base
            ms.megabyteHigh = 0x020000;  // ROM physical base for upper 32KB too
            ms.offsets[7] = 0xE000;      // Block 7 offset within the MB
            ms.enables = 0x80;           // Enable only block 7 (bit 7 = 1)
            mc->setMapState(ms);
        }

        // Default I/O channels
        IBus* mb = d.cpus[0].dataBus;
        mb->write8(0x9A, 0x03);    // default output = screen
        mb->write8(0x99, 0x00);    // default input = keyboard

        m65Log()->debug("Booting C65 KERNAL at ${:04X}", resetVec);
    };

    return desc;
}
