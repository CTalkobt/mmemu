#include <iostream>
#include <fstream>
#include <sstream>
#include <cstdlib>
#include "libtoolchain/main/basic_tokenizer.h"
#include <iomanip>
#include <string>
#include <memory>
#include <csignal>
#include <cstdlib>
#include "cli_interpreter.h"
#include "libcore/main/image_loader.h"
#include "gdb_server.h"
#include "serial_monitor_server.h"
#include "vice_monitor_server.h"
#include "plugin_loader/main/plugin_loader.h"
#include "plugin_command_registry.h"
#include "include/util/logging.h"
#include "include/version.h"
#include "libcore/main/json_machine_loader.h"

// Defined in cli_interpreter.cpp
extern volatile sig_atomic_t g_interrupted;
static void sigintHandler(int) { g_interrupted = 1; }

int main(int argc, char *argv[]) {
    // --tokenize <in.bas> <out.prg> [--dialect basic2|basic65] [--start <addr>]  (#149)
    // Runs on its own (for Makefiles): no plugins or machine needed.
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) != "--tokenize") continue;
        if (i + 2 >= argc) {
            std::cerr << "Usage: mmemu-cli --tokenize <in.bas> <out.prg> [--dialect basic2|basic65] [--start <addr>]\n";
            return 2;
        }
        std::string inPath = argv[i + 1], outPath = argv[i + 2];
        basic_tokenizer::Dialect dialect = basic_tokenizer::Dialect::Basic2;
        long start = -1;
        for (int j = 1; j < argc; ++j) {
            std::string a = argv[j];
            if (a == "--dialect" && j + 1 < argc && !basic_tokenizer::parseDialect(argv[j + 1], dialect)) {
                std::cerr << "Unknown dialect '" << argv[j + 1] << "' (basic2 or basic65)\n";
                return 2;
            }
            if (a == "--start" && j + 1 < argc) {
                std::string v = argv[j + 1];
                start = std::strtol(v.c_str() + (v[0] == '$' ? 1 : 0), nullptr, v[0] == '$' || v.rfind("0x", 0) == 0 ? 16 : 10);
            }
        }
        std::ifstream in(inPath);
        if (!in) { std::cerr << inPath << ": error: cannot open\n"; return 1; }
        std::stringstream text;
        text << in.rdbuf();
        auto res = basic_tokenizer::tokenize(text.str(), dialect,
                                             start >= 0 ? (uint16_t)start : basic_tokenizer::defaultStart(dialect), inPath);
        for (const auto& e : res.errors) std::cerr << e << "\n";
        if (!res.errors.empty()) return 1;
        std::ofstream out(outPath, std::ios::binary);
        out.write((const char*)res.prg.data(), (std::streamsize)res.prg.size());
        if (!out) { std::cerr << outPath << ": error: cannot write\n"; return 1; }
        std::cout << "Tokenised " << inPath << " -> " << outPath << " (" << res.prg.size() - 2 << " bytes)\n";
        return 0;
    }

    (void)argc; (void)argv;

    // Install SIGINT handler so Ctrl-C breaks out of run loops
    struct sigaction sa = {};
    sa.sa_handler = sigintHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);

    std::cout << "mmemu - Multi Machine Emulator (CLI)\n";
    std::cout << "Version " MMSIM_VERSION_FULL "\n";

    LogRegistry::instance().init();

    // Parse verbosity flags and experimental mode early so logging is active for plugin loading
    int verbosity = 0;
    bool experimentalMode = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-vv" || arg == "--trace")   { verbosity = 2; }
        else if (arg == "-v" || arg == "--verbose") { if (verbosity < 1) verbosity = 1; }
        else if (arg == "--experimental") { experimentalMode = true; }
    }
    if (verbosity >= 2)
        LogRegistry::instance().setGlobalLevel(spdlog::level::trace);
    else if (verbosity >= 1)
        LogRegistry::instance().setGlobalLevel(spdlog::level::debug);

    // Set experimental mode via environment variable for machine factory to pick up
    if (experimentalMode)
        setenv("MMSIM_EXPERIMENTAL_PREFIX", "1", 1);

    PluginLoader::instance().setCommandRegisterFn([](const PluginCommandInfo* info) {
        PluginCommandRegistry::instance().registerCommand(info);
    });
    
    // Register built-ins to prevent collisions
    const char* builtIns[] = {"help", "?", "list", "create", "reset", "step", "backstep", "bs", "setpc", "regs", "m", "f", "copy", "search", "searcha", "findnext", "findprior", "disasm", "asm", "type", "key", "joy", "mouse", "load", "intercept", "hle", "quit", "q", nullptr};
    for (int i = 0; builtIns[i]; ++i) {
        PluginCommandRegistry::instance().registerBuiltIn(builtIns[i]);
    }
    
    // Process command line args early (especially for help)
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h" || arg == "-?") {
            std::cout << "Usage: mmemu-cli [options]\n"
                      << "Options:\n"
                      << "  -m, --machine <id>        Create a machine on startup\n"
                      << "  -i, --mount <path>        Mount a disk/tape/program image\n"
                      << "  -t, --type <text>         Type text into the machine\n"
                      << "  --run                     Auto-start the loaded program (a BASIC one RUN: until it is\n"
                      << "                            back at READY., then the commands on stdin)\n"
                      << "  --steps <n>               --run: at most n steps\n"
                      << "  --screenshot <file.png>   --run: the screen when the run stops, then exit\n"
                      << "  --dumpmem <file>          --run: chip RAM $00000-$5FFFF when the run stops (as\n"
                      << "                            xemu's -dumpmem; the machine's first 384 KB), then exit\n"
                      << "  --speed <real|max|MHz>    Speed for created machines (default real: real time;\n"
                      << "                            max runs unpaced, e.g. for tests)\n"
                      << "  --tokenize <in.bas> <out.prg> [--dialect basic2|basic65] [--start <addr>]\n"
                      << "                            Tokenise a BASIC text file to a PRG and exit\n"
                      << "  --gdb-port <port>         Start GDB RSP server on <port>\n"
                      << "  --serial-monitor-port <p> Start MEGA65 serial monitor server on <p>\n"
                      << "  --vice-monitor-port <p>   Start VICE protocol monitor server on <p> (default: 6510)\n"
                      << "  --experimental            Enable experimental features (45GS02 prefix peek-ahead,\n"
                      << "                            F018B DMA SWAP/MIX/MODULO operations)\n"
                      << "  -v, --verbose             Enable debug logging\n"
                      << "  -vv, --trace              Enable trace logging (very verbose)\n"
                      << "  -h, -?, --help            Show this help\n";
            return 0;
        }
    }

    PluginLoader::instance().loadFromStandardLocations();

    // Load JSON machines after all plugins are registered
    {
        JsonMachineLoader jsonLoader;
        jsonLoader.loadFile("machines/rawMega65.json");
    }

    CliContext ctx;
    ctx.startSpeed = "real";   // #169: run at real time unless --speed says otherwise
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--speed") ctx.startSpeed = argv[i + 1];
    CliInterpreter interpreter(ctx, [](const std::string& out) {
        std::cout << out;
        std::cout.flush();
    });

    // Process other command line args (machine, mount, type, gdb, run, serial-monitor, vice-monitor)
    uint16_t gdbPort = 0;
    uint16_t serialMonitorPort = 0;
    uint16_t viceMonitorPort = 0;
    bool autoRun = false;
    std::string runSteps, screenshotPath, dumpPath;   // --steps, --screenshot, --dumpmem (#523)
    auto bootToReady = [&]() {
        if (ctx.machine && ctx.machine->atReadyPrompt && !ctx.machine->atReadyPrompt())
            interpreter.processLine("ready");
    };
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((arg == "--machine" || arg == "-m") && i + 1 < argc) {
            interpreter.processLine("create " + std::string(argv[++i]));
        } else if ((arg == "--mount" || arg == "-i") && i + 1 < argc) {
            const std::string path = argv[++i];
            // A PRG on a machine whose boot clears memory (the Commodores):
            // boot to READY first, then it goes in as LOAD puts it (#455)
            if (const auto* loader = ImageLoaderRegistry::instance().findLoader(path);
                loader && std::string(loader->name()).find("PRG") != std::string::npos)
                bootToReady();
            std::ostringstream cmd;                     // quoted: the path may have spaces
            cmd << "load " << std::quoted(path);
            interpreter.processLine(cmd.str());
        } else if ((arg == "--type" || arg == "-t") && i + 1 < argc) {
            bootToReady();                              // keys typed during the boot are lost
            interpreter.processLine("type " + std::string(argv[++i]));
        } else if (arg == "--run") {
            autoRun = true;
        } else if (arg == "--steps" && i + 1 < argc) {
            runSteps = argv[++i];
            if (runSteps.empty() || runSteps.find_first_not_of("0123456789") != std::string::npos) {
                std::cerr << "Error: --steps needs a number of steps\n";
                return 1;
            }
        } else if (arg == "--screenshot" && i + 1 < argc) {
            screenshotPath = argv[++i];
        } else if (arg == "--dumpmem" && i + 1 < argc) {
            dumpPath = argv[++i];
        } else if (arg == "--speed" && i + 1 < argc) {
            ++i;   // read before -m above
        } else if (arg == "--gdb-port" && i + 1 < argc) {
            gdbPort = std::stoi(argv[++i]);
        } else if (arg == "--serial-monitor-port" && i + 1 < argc) {
            serialMonitorPort = std::stoi(argv[++i]);
        } else if (arg == "--vice-monitor-port" && i + 1 < argc) {
            viceMonitorPort = std::stoi(argv[++i]);
        }
    }

    // Auto-start: RUN a BASIC program put in at READY, else run from the
    // loaded PRG's address
    // (a BASIC program until it is back at READY., #523; --steps a limit)
    if (autoRun && ctx.cpu) {
        if (ctx.lastLoadBasic) {
            interpreter.processLine("type RUN\\n");
            if (ctx.machine && ctx.machine->atReadyPrompt) interpreter.processLine("run ready " + runSteps);
            else interpreter.processLine(runSteps.empty() ? "run" : "run " + runSteps);
        } else {
            interpreter.processLine(runSteps.empty() ? "run" : "run " + runSteps);
        }
    }
    if ((!screenshotPath.empty() || !dumpPath.empty()) && !autoRun)
        std::cerr << "Warning: --screenshot / --dumpmem are written after --run\n";
    if (autoRun && (!screenshotPath.empty() || !dumpPath.empty())) {
        int rc = 0;
        if (!screenshotPath.empty()) {
            std::ostringstream cmd;
            cmd << "screenshot " << screenshotPath;
            interpreter.processLine(cmd.str());
        }
        if (!dumpPath.empty()) {
            // RAM as it is, through the machine's physical bus (no I/O reads)
            IBus* phys = ctx.machine && !ctx.machine->buses.empty() ? ctx.machine->buses[0].bus : ctx.bus;
            std::ofstream f(dumpPath, std::ios::binary);
            for (uint32_t a = 0; f && phys && a < 0x60000; ++a) f.put((char)phys->peek8(a));
            if (!f || !phys) {
                std::cerr << "Error: cannot write " << dumpPath << "\n";
                rc = 1;
            } else {
                std::cout << "Saved 393216 bytes to " << dumpPath << "\n";
            }
        }
        return rc;
    }

    // Start GDB server if requested
    std::unique_ptr<GdbServer> gdbServer;
    if (gdbPort > 0 && ctx.cpu && ctx.bus) {
        gdbServer = std::make_unique<GdbServer>(ctx);
        if (gdbServer->start(gdbPort)) {
            std::cout << "GDB server listening on port " << gdbPort << "\n";
        } else {
            std::cerr << "Error: Failed to start GDB server on port " << gdbPort << "\n";
            gdbServer.reset();
        }
    } else if (gdbPort > 0) {
        std::cerr << "Warning: --gdb-port requires a machine (-m). GDB server not started.\n";
    }

    // Start Serial Monitor server if requested
    std::unique_ptr<SerialMonitorServer> serialMonitorServer;
    if (serialMonitorPort > 0 && ctx.cpu && ctx.bus) {
        serialMonitorServer = std::make_unique<SerialMonitorServer>(ctx);
        if (serialMonitorServer->start(serialMonitorPort)) {
            std::cout << "Serial Monitor server listening on port " << serialMonitorPort << "\n";
        } else {
            std::cerr << "Error: Failed to start Serial Monitor server on port " << serialMonitorPort << "\n";
            serialMonitorServer.reset();
        }
    } else if (serialMonitorPort > 0) {
        std::cerr << "Warning: --serial-monitor-port requires a machine (-m). Server not started.\n";
    }

    // Start VICE Monitor server if requested
    std::unique_ptr<ViceMonitorServer> viceMonitorServer;
    if (viceMonitorPort > 0 && ctx.cpu && ctx.bus) {
        viceMonitorServer = std::make_unique<ViceMonitorServer>(ctx);
        if (viceMonitorServer->start(viceMonitorPort)) {
            std::cout << "VICE Monitor server listening on port " << viceMonitorPort << " (VICE protocol compatible)\n";
        } else {
            std::cerr << "Error: Failed to start VICE Monitor server on port " << viceMonitorPort << "\n";
            viceMonitorServer.reset();
        }
    } else if (viceMonitorPort > 0) {
        std::cerr << "Warning: --vice-monitor-port requires a machine (-m). Server not started.\n";
    }

    std::cout << "Type 'help' for a list of commands.\n";
    
    std::string line;
    while (!ctx.quit) {
        if (interpreter.isAssemblyMode()) {
            std::cout << std::hex << std::uppercase << std::setfill('0') << std::setw(4) << interpreter.getAsmAddr() << "> ";
        } else {
            std::cout << "> ";
        }
        
        if (!std::getline(std::cin, line)) break;
        interpreter.processLine(line);
    }

    PluginLoader::instance().unloadAll();
    return 0;
}
