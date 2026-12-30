#include "cli_interpreter.h"
#include "libcore/main/machine_speed.h"
#include "libdebug/main/source_stepper.h"
#include "libproject/main/make_runner.h"
#include "libproject/main/diagnostics.h"
#include "libproject/main/launcher.h"
#include "libproject/main/templates.h"
#include <csignal>
#include "include/util/logging.h"
#include "vice_snapshot.h"
#include "lua_engine.h"

// Global interrupt flag — set by SIGINT handler, checked by run loops.
// Defined here (not in main.cpp) so the test binary can link it too.
volatile sig_atomic_t g_interrupted = 0;
#include "libcore/main/machines/machine_registry.h"
#include "libtoolchain/main/toolchain_registry.h"
#include "libcore/main/image_loader.h"
#include "libcore/main/sim_config.h"
#include "libdevices/main/ivideo_output.h"
#include "libdevices/main/iaudio_output.h"
#include "libdevices/main/ikeyboard_matrix.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/disk_file.h"
#include "libdevices/main/idevice_inspectable.h"
#include "plugin_command_registry.h"
#include "libdebug/main/expression_evaluator.h"
#include "libdebug/main/debug_helpers.h"
#include "libdebug/main/source_location_formatter.h"
#include "libdebug/main/frame_analyzer.h"
#include "libdebug/main/gfx_view.h"
#include "libdebug/main/audio_scope.h"
#include "libdebug/main/sid_file.h"
#include "libdevices/main/iaudio_inspect.h"
#include "libdevices/main/ivideo_inspect.h"
#include "util/stb_image_write.h"
#include "imap_controller.h"
#include "libcore/main/intercept.h"
#include "plugins/devices/map_mmu/main/map_mmu.h"
#include <iostream>
#include <chrono>
#include <thread>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <set>
#include <map>
#include <unordered_map>
#include <cctype>
#include <cstring>
#include "libdevices/main/device_info.h"

static std::string toHex(uint32_t v, int width = 4) {
    std::ostringstream ss;
    ss << std::hex << std::uppercase << std::setfill('0') << std::setw(width) << v;
    return ss.str();
}

int CliInterpreter::addrWidth() const {
    if (!m_ctx.bus) return 4;
    uint32_t bits = m_ctx.bus->config().addrBits;
    return (bits + 3) / 4;  // round up to nearest hex digit
}

// Report a source-level step the way the CLI always has
static void reportSourceStep(const source_stepper::Result& r, const std::function<void(const std::string&)>& out) {
    using source_stepper::Stop;
    switch (r.stop) {
        case Stop::NewLine:
            out("Reached source line " + std::to_string(r.location.line) + " in " + r.location.file + "\n");
            break;
        case Stop::Breakpoint:   out("Breakpoint hit.\n"); break;
        case Stop::ProgramEnd:   out("Program end reached.\n"); break;
        case Stop::StepLimit:    out("Warning: Step limit reached (possible infinite loop)\n"); break;
        case Stop::Interrupted:  out("Interrupted.\n"); break;
        case Stop::NotInRoutine: out("Not inside a function call (stack depth is 0).\n"); break;
        default: break;
    }
}

// project open <dir> | info | build [target] | run | close   (#148)
void CliInterpreter::handleProjectCommand(std::stringstream& ss) {
    std::string sub;
    ss >> sub;
    if (sub == "open") {
        std::string dir;
        std::getline(ss >> std::ws, dir);
        if (dir.empty()) dir = ".";
        auto cfg = std::make_unique<project::Config>();
        std::string err;
        if (!project::open(dir, *cfg, err)) { m_output("Error: " + err + "\n"); return; }
        m_project = std::move(cfg);
        m_output("Opened project " + m_project->name + " (" + m_project->dir + ")\n");
        return;
    }
    if (sub == "templates") {
        for (const auto& t : project::templates())
            m_output(t.id + std::string(16 - std::min<size_t>(15, t.id.size()), ' ') + t.description + "\n");
        return;
    }
    if (sub == "new") {
        std::string id, dir;
        ss >> id;
        std::getline(ss >> std::ws, dir);
        if (id.empty() || dir.empty()) { m_output("Syntax: project new <template> <dir>  (see: project templates)\n"); return; }
        std::string err, mainFile;
        if (!project::createFromTemplate(dir, id, project::findMmemuCli(), err, &mainFile)) {
            m_output("Error: " + err + "\n");
            return;
        }
        auto cfg = std::make_unique<project::Config>();
        if (!project::open(dir, *cfg, err)) { m_output("Error: " + err + "\n"); return; }
        m_project = std::move(cfg);
        m_output("Created " + id + " project in " + m_project->dir + " (main file " + mainFile +
                 "); it is now open. Try: project run\n");
        return;
    }
    if (sub == "close") { m_project.reset(); m_output("Project closed.\n"); return; }
    if (!m_project) { m_output("No project open. Use: project open <dir>\n"); return; }
    const project::Config& cfg = *m_project;

    if (sub == "info" || sub.empty()) {
        std::string env;
        for (const auto& [k, v] : cfg.env) env += k + "=" + v + " ";
        m_output("Project:  " + cfg.name + "\nDir:      " + cfg.dir +
                 "\nMachine:  " + (cfg.machine.empty() ? "(current)" : cfg.machine) +
                 "\nBuild:    make " + cfg.buildTarget + "\nRun:      make " + cfg.runTarget +
                 ", load " + cfg.load + (cfg.reset ? ", reset first" : "") + "\nEnv:      " + env + "\n");
        return;
    }
    if (sub != "build" && sub != "run") {
        m_output("Syntax: project open <dir> | info | build [target] | run | close\n");
        return;
    }

    std::string target = sub == "run" ? cfg.runTarget : cfg.buildTarget;
    if (sub == "build") { std::string t; if (ss >> t) target = t; }
    auto before = project::snapshotPrograms(cfg.dir);
    project::DiagnosticParser parser(cfg.dir);
    int errors = 0, warnings = 0;
    m_output("make " + target + "\n");
    auto res = project::runMake(cfg, target, [&](const std::string& line) {
        m_output(line + "\n");
        if (auto d = parser.feed(line)) {
            if (d->severity == project::Diagnostic::Severity::Error) ++errors;
            else if (d->severity == project::Diagnostic::Severity::Warning) ++warnings;
        }
    });
    if (!res.started || !res.error.empty()) { m_output("Error: " + res.error + "\n"); return; }
    std::string summary = std::to_string(errors) + " error(s), " + std::to_string(warnings) + " warning(s)";
    if (!res.ok()) {
        m_output("Build failed (make exit " + std::to_string(res.exitCode) + "): " + summary + "\n");
        return;
    }
    m_output("Build succeeded: " + summary + "\n");
    if (sub == "build") return;

    std::string file = project::programToRun(cfg, before);
    if (file.empty()) {
        m_output("No .prg found after make " + target +
                 "; set run.load in .mmsim/project.json to choose the file.\n");
        return;
    }
    if (!cfg.machine.empty() && (!m_ctx.machine || m_ctx.machine->machineId != cfg.machine))
        handleNormalCommand("create " + cfg.machine);
    if (!m_ctx.machine || !m_ctx.dbg) { m_output("No machine created.\n"); return; }
    auto launched = project::launch(*m_ctx.machine, m_ctx.dbg, file, cfg.reset);
    m_output(launched.message + "\n");
    if (!launched.ok) return;
    std::string dbgInfo = project::loadDebugInfo(*m_ctx.dbg, cfg);
    if (!dbgInfo.empty()) m_output(dbgInfo + "\n");
    m_output("Program started; use 'run' to let it execute.\n");
}

void CliInterpreter::processLine(const std::string& line) {
    if (m_asmMode) {
        handleAssemblyLine(line);
    } else {
        handleNormalCommand(line);
    }
}

void CliInterpreter::handleNormalCommand(const std::string& line) {
    if (line.empty()) return;

    auto parseAddr = [&](const std::string& expr, uint32_t& addr) -> bool {
        return ExpressionEvaluator::evaluate(expr, m_ctx.dbg, addr);
    };

    if (line[0] == '.') {
        if (!m_ctx.cpu) {
            m_output("No machine created.\n");
            return;
        }
        std::string instr = line.substr(1);
        uint8_t opcodes[16];
        int sz = -1;
        // Try primary assembler first
        if (m_ctx.assem)
            sz = m_ctx.assem->assembleLine(instr, opcodes, sizeof(opcodes), m_ctx.cpu->pc());
        // Fallback: the ISA's default assembler, then (65xx CPUs only: the 45GS02's and 65C02's
        // superset of it) the base 6502 one; on another CPU a 6502 line would be the wrong bytes
        const std::string isa = m_ctx.cpu->isaName();
        const bool is65xx = isa == "6502" || isa == "65C02" || isa == "45GS02";
        if (sz <= 0) {
            const char* fallbackIsas[] = { m_ctx.cpu->isaName(), is65xx ? "6502" : nullptr, nullptr };
            for (int fi = 0; sz <= 0 && fallbackIsas[fi]; fi++) {
                IAssembler* fallback = ToolchainRegistry::instance().createAssembler(fallbackIsas[fi]);
                if (fallback) {
                    sz = fallback->assembleLine(instr, opcodes, sizeof(opcodes), m_ctx.cpu->pc());
                    delete fallback;
                }
            }
        }
        if (sz > 0) {
            // Run it from scratch RAM and put that back: $0200 on the 65xx, else just below the stack
            // (on the Game Boy $0200 is cartridge ROM, its writes the mapper's registers)
            const uint32_t scratch = is65xx ? 0x0200 : ((m_ctx.cpu->sp() - 32) & 0xFFFF);
            uint8_t saved[16];
            for (int i = 0; i < sz; ++i) saved[i] = m_ctx.bus->peek8(scratch + i);
            for (int i = 0; i < sz; ++i) m_ctx.bus->write8(scratch + i, opcodes[i]);
            uint32_t oldPc = m_ctx.cpu->pc();
            m_ctx.cpu->setPc(scratch);
            m_ctx.cpu->step();
            m_ctx.cpu->setPc(oldPc);
            for (int i = 0; i < sz; ++i) m_ctx.bus->write8(scratch + i, saved[i]);
            showRegisters();
        } else {
            m_output("Assembly failed: " + instr + "\n");
        }
        return;
    }

    std::stringstream ss(line);
    std::string cmd;
    ss >> cmd;

    if (cmd == "help" || cmd == "?") {
        std::string category;
        ss >> category;
        printHelp(category);
    } else if (cmd == "list") {
        std::vector<std::string> ids;
        MachineRegistry::instance().enumerate(ids);
        m_output("Available machines:\n");
        for (const auto& id : ids) m_output("  " + id + "\n");
    } else if (cmd == "log") {
        std::string sub;
        if (ss >> sub) {
            if (sub == "list") {
                auto names = LogRegistry::instance().getLoggerNames();
                m_output("Registered loggers:\n");
                for (const auto& n : names) {
                    auto l = LogRegistry::instance().getLogger(n);
                    std::string lvl = spdlog::level::to_string_view(l->level()).data();
                    m_output("  " + n + " [" + lvl + "]\n");
                }
            } else if (sub == "level") {
                std::string target, levelStr;
                if (ss >> target >> levelStr) {
                    spdlog::level::level_enum lvl = spdlog::level::from_str(levelStr);
                    if (target == "all") {
                        LogRegistry::instance().setGlobalLevel(lvl);
                        m_output("Set all loggers to " + levelStr + "\n");
                    } else {
                        auto l = LogRegistry::instance().getLogger(target);
                        l->set_level(lvl);
                        m_output("Set logger '" + target + "' to " + levelStr + "\n");
                    }
                } else {
                    m_output("Usage: log level <name|all|kernal> <trace|debug|info|warn|error|off>\n");
                }
            }
        } else {
            m_output("Usage: log <list|level>\n");
        }
    } else if (cmd == "save") {
        std::string path;
        std::string addrStr, lenStr;
        if (ss >> path >> addrStr >> lenStr) {
            uint32_t addr, len;
            if (ExpressionEvaluator::evaluate(addrStr, m_ctx.dbg, addr) &&
                ExpressionEvaluator::evaluate(lenStr, m_ctx.dbg, len)) {
                saveMemory(path, addr, len);
            } else {
                m_output("Invalid address or length.\n");
            }
        } else {
            m_output("Usage: save <path> <addr> <len>\n");
        }
    } else if (cmd == "create") {
        std::string id;
        if (ss >> id) {
            if (MachineDescriptor* md = MachineRegistry::instance().createMachine(id)) {
                if (md->cpus.empty() || md->buses.empty()) {
                    m_output("Error: Machine '" + id + "' is incomplete (missing CPU or Bus).\n");
                    delete md;
                    return;
                }
                MachineSwitchLock switchLock(m_ctx);   // the GDB and monitor servers wait (#453)
                if (m_ctx.machine) {
                    for (auto& slot : m_ctx.machine->cpus) if (slot.cpu) slot.cpu->setObserver(nullptr);
                    if (m_ctx.cpu) m_ctx.cpu->setObserver(nullptr);
                    if (m_ctx.bus) m_ctx.bus->setObserver(nullptr);
                    delete m_ctx.machine;
                    m_ctx.machine = nullptr;
                }
                m_ctx.machine = md;
                m_ctx.cpu = md->cpus[0].cpu;
                {
                    std::string speedErr;   // #169: the CLI starts machines at real time
                    if (!machine_speed::applyStartSpeed(*md, m_ctx.startSpeed, speedErr))
                        m_output("Warning: --speed " + m_ctx.startSpeed + ": " + speedErr + "\n");
                }
                // Use CPU data bus if available, otherwise fallback to machine bus
                m_ctx.bus = m_ctx.cpu->getDataBus() ? m_ctx.cpu->getDataBus() : md->buses[0].bus;
                
                if (m_ctx.disasm) { delete m_ctx.disasm; m_ctx.disasm = nullptr; }
                if (m_ctx.assem)  { delete m_ctx.assem;  m_ctx.assem = nullptr; }
                m_ctx.disasm = ToolchainRegistry::instance().createDisassembler(m_ctx.cpu->isaName());
                m_ctx.assem = resolveAssembler(m_ctx.cpu->isaName(), md->preferredAssembler, "");
                
                if (m_ctx.dbg) { delete m_ctx.dbg; m_ctx.dbg = nullptr; }
                m_ctx.dbg = new DebugContext(m_ctx.cpu, m_ctx.bus);
                if (md->ioRegistry) m_ctx.dbg->setIoRegistry(md->ioRegistry);
                m_ctx.cpu->setObserver(m_ctx.dbg);
                for (auto& slot : md->cpus) if (slot.cpu) slot.cpu->setObserver(m_ctx.dbg);   // breakpoints on every CPU
                m_ctx.bus->setObserver(m_ctx.dbg);
                m_ctx.dbg->onMachineLoad(md);

                for (const auto& path : md->symbolFiles) {
                    m_ctx.dbg->symbols().loadSym(path);
                }

                if (m_ctx.disasm) {
                    m_ctx.disasm->setSymbolTable(&m_ctx.dbg->symbols());
                }

                m_output("Created machine: " + md->displayName + "\n");
                
                if (m_ctx.machine->onReset) {
                    m_ctx.machine->onReset(*m_ctx.machine);
                }
                showRegisters();
            } else {
                m_output("Unknown machine type: " + id + "\n");
            }
        }
    } else if (cmd == "reset") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        if (m_ctx.machine->onReset) {
            m_ctx.machine->onReset(*m_ctx.machine);
            m_output("Machine reset.\n");
        }
        // Refresh bus reference in case it changed during reset
        m_ctx.bus = m_ctx.cpu->getDataBus() ? m_ctx.cpu->getDataBus() : m_ctx.machine->buses[0].bus;
        showRegisters();
    } else if (cmd == "step") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }

        // Check if argument is provided
        std::string arg;
        bool hasArg = !!(ss >> arg);

        if (hasArg) {
            // Old behavior: execute N CPU instructions
            int n = 1;
            try { n = std::stoi(arg); } catch (...) { n = 1; }
            if (m_ctx.dbg) m_ctx.dbg->resume();
            for (int i = 0; i < n; ++i) {
                if (m_ctx.machine && m_ctx.machine->schedulerStep) {
                    m_ctx.machine->schedulerStep(*m_ctx.machine);
                } else {
                    m_ctx.cpu->step();
                }
                if (m_ctx.dbg && m_ctx.dbg->isPaused()) break;
                if (m_ctx.cpu->isProgramEnd(m_ctx.bus)) break;
            }
            showRegisters();
        } else if (m_ctx.dbg) {
            // Source-level step into (one instruction where the PC has no mapping)
            if (m_ctx.dbg->sourceMap().addrToSource(m_ctx.cpu->pc()).file.empty())
                m_output("No source mapping for current PC. Executing one instruction.\n");
            else
                m_output("Stepping to next source line (following function calls)...\n");
            auto r = source_stepper::step(*m_ctx.dbg, m_ctx.cpu, m_ctx.bus, m_ctx.machine,
                                          source_stepper::Mode::Into, 10000000, &g_interrupted);
            if (r.stop == source_stepper::Stop::Interrupted) g_interrupted = 0;
            reportSourceStep(r, m_output);
            showRegisters();
        } else {
            // No source mapping available, just execute one instruction
            if (m_ctx.machine && m_ctx.machine->schedulerStep) {
                m_ctx.machine->schedulerStep(*m_ctx.machine);
            } else {
                m_ctx.cpu->step();
            }
            showRegisters();
        }
    } else if (cmd == "backstep" || cmd == "bs") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }
        if (!m_ctx.dbg) { m_output("No debug context.\n"); return; }
        int n = 1;
        if (ss >> n) {} else { n = 1; }
        int reversed = 0;
        for (int i = 0; i < n; ++i) {
            if (!m_ctx.dbg->reverseStep()) break;
            ++reversed;
        }
        if (reversed == 0) {
            m_output("No undo history available.\n");
        } else {
            m_output("Reversed " + std::to_string(reversed) + " instruction(s).\n");
            showRegisters();
        }
    } else if (cmd == "next") {
        if (!m_ctx.cpu || !m_ctx.dbg) { m_output("No machine created.\n"); return; }
        if (m_ctx.dbg->sourceMap().addrToSource(m_ctx.cpu->pc()).file.empty()) {
            m_output("No source mapping for current PC. Load a source map (srcmap load) to use 'next'.\n");
            return;
        }
        // Step over: next source line at the same call depth or shallower
        m_output("Stepping to next source line...\n");
        auto r = source_stepper::step(*m_ctx.dbg, m_ctx.cpu, m_ctx.bus, m_ctx.machine,
                                      source_stepper::Mode::Over, 10000000, &g_interrupted);
        if (r.stop == source_stepper::Stop::Interrupted) g_interrupted = 0;
        reportSourceStep(r, m_output);
        showRegisters();
    } else if (cmd == "finish") {
        if (!m_ctx.cpu || !m_ctx.dbg) { m_output("No machine created.\n"); return; }
        if (m_ctx.dbg->stackTrace().depth() == 0) {
            m_output("Not inside a function call (stack depth is 0).\n");
            return;
        }
        m_output("Running until function returns...\n");
        auto r = source_stepper::step(*m_ctx.dbg, m_ctx.cpu, m_ctx.bus, m_ctx.machine,
                                      source_stepper::Mode::Out, 10000000, &g_interrupted);
        if (r.stop == source_stepper::Stop::Interrupted) g_interrupted = 0;
        if (r.stop == source_stepper::Stop::Returned) {
            uint32_t returnPC = m_ctx.cpu->pc();
            if (!r.location.file.empty())
                m_output("Function returned at $" + toHex(returnPC) +
                         " (" + r.location.file + ":" + std::to_string(r.location.line) + ")\n");
            else
                m_output("Function returned at $" + toHex(returnPC) + "\n");
        } else {
            reportSourceStep(r, m_output);
        }
        showRegisters();
    } else if (cmd == "until") {
        if (!m_ctx.cpu || !m_ctx.dbg) { m_output("No machine created.\n"); return; }

        // Parse: until <line_number> or until <filename>:<line_number>
        std::string lineSpec;
        if (!(ss >> lineSpec)) {
            m_output("Usage: until <line> or until <filename>:<line>\n");
            return;
        }

        // Determine target file and line
        std::string targetFile;
        int targetLine = -1;

        size_t colonPos = lineSpec.find(':');
        if (colonPos != std::string::npos) {
            // Format: filename:line
            targetFile = lineSpec.substr(0, colonPos);
            try {
                targetLine = std::stoi(lineSpec.substr(colonPos + 1));
            } catch (...) {
                m_output("Invalid line number in '" + lineSpec + "'\n");
                return;
            }
        } else {
            // Format: just line number - use current file
            uint32_t pc = m_ctx.cpu->pc();
            auto srcLoc = m_ctx.dbg->sourceMap().addrToSource(pc);
            if (srcLoc.file.empty()) {
                m_output("Cannot determine current source file. Use 'until <filename>:<line>'\n");
                return;
            }
            targetFile = srcLoc.file;
            try {
                targetLine = std::stoi(lineSpec);
            } catch (...) {
                m_output("Invalid line number: " + lineSpec + "\n");
                return;
            }
        }

        if (targetLine <= 0) {
            m_output("Line number must be > 0\n");
            return;
        }

        m_output("Continuing until " + targetFile + ":" + std::to_string(targetLine) + "\n");
        m_ctx.dbg->resume();

        int steps = 0;
        const int MAX_STEPS = 10000000;

        // Execute until we reach the target line
        while (steps < MAX_STEPS && !g_interrupted) {
            if (m_ctx.machine && m_ctx.machine->schedulerStep) {
                m_ctx.machine->schedulerStep(*m_ctx.machine);
            } else {
                m_ctx.cpu->step();
            }
            ++steps;

            // Check if we hit a breakpoint
            if (m_ctx.dbg->isPaused()) {
                m_output("Breakpoint hit.\n");
                break;
            }

            // Check if program ended
            if (m_ctx.cpu->isProgramEnd(m_ctx.bus)) {
                m_output("Program end reached.\n");
                break;
            }

            // Check if we've reached the target line
            uint32_t currentPC = m_ctx.cpu->pc();
            auto currentLoc = m_ctx.dbg->sourceMap().addrToSource(currentPC);

            if (!currentLoc.file.empty() && currentLoc.file == targetFile && currentLoc.line == targetLine) {
                m_output("Reached " + targetFile + ":" + std::to_string(targetLine) + "\n");
                break;
            }
        }

        if (steps >= MAX_STEPS) {
            m_output("Warning: Step limit reached (target line not found)\n");
        }
        if (g_interrupted) {
            m_output("Interrupted.\n");
            g_interrupted = 0;
        }

        showRegisters();
    } else if (cmd == "undoinfo") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        auto& tb = m_ctx.dbg->trace();
        if (tb.size() == 0) {
            m_output("No undo history available.\n");
        } else {
            const auto& entry = tb.at(tb.size() - 1);
            std::ostringstream os;
            os << "Last instruction: $" << toHex(entry.addr, addrWidth());
            if (!entry.mnemonic.empty()) os << "  " << entry.mnemonic;
            os << "\n  Registers: ";
            for (const auto& [name, val] : entry.regs) {
                int w = (name == "SP" || name == "PC") ? 4 : 2;
                os << name << "=$" << toHex(val, w) << " ";
            }
            os << "\n  Memory writes: " << entry.memWrites.size();
            for (const auto& mw : entry.memWrites) {
                os << "\n    $" << toHex(mw.addr, addrWidth())
                   << ": was $" << toHex(mw.before, 2);
            }
            os << "\n";
            m_output(os.str());
        }
    } else if (cmd == "runto") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }
        if (!m_ctx.dbg) { m_output("No debug context.\n"); return; }
        std::string rest;
        std::getline(ss, rest);
        rest = rest.substr(rest.find_first_not_of(" \t") != std::string::npos ? rest.find_first_not_of(" \t") : 0);
        if (rest.empty()) {
            m_output("Syntax: runto <condition_expression> [max_steps]\n");
            m_output("  Example: runto A == $42\n");
            m_output("  Example: runto *$D012 > 100\n");
        } else {
            // Check for trailing max_steps number
            int maxSteps = 10000000;
            m_ctx.dbg->resume();
            g_interrupted = 0;
            int steps = 0;
            bool condMet = false;
            while (!g_interrupted && steps < maxSteps) {
                if (m_ctx.machine && m_ctx.machine->schedulerStep)
                    m_ctx.machine->schedulerStep(*m_ctx.machine);
                else
                    m_ctx.cpu->step();
                ++steps;
                if (m_ctx.dbg->isPaused()) break;
                if (ExpressionEvaluator::evaluateCondition(rest, m_ctx.dbg)) {
                    condMet = true;
                    break;
                }
            }
            if (condMet)
                m_output("Condition met after " + std::to_string(steps) + " steps.\n");
            else if (g_interrupted)
                m_output("Interrupted after " + std::to_string(steps) + " steps.\n");
            else if (m_ctx.dbg->isPaused())
                m_output("Breakpoint hit after " + std::to_string(steps) + " steps.\n");
            else
                m_output("Max steps reached (" + std::to_string(steps) + ").\n");
            g_interrupted = 0;
            showRegisters();
        }
    } else if (cmd == "run") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }
        std::string expr;
        bool breakpointOnly = false;
        // run ready [N]: until the machine is back at BASIC's READY. after the
        // program has left it (a program RUN from READY that returns), as
        // xemu's -prgexit (#523)
        bool untilReady = false;
        uint64_t maxSteps = 0; // 0 = unlimited
        if (ss >> expr) {
            if (expr == "breakpoint") {
                breakpointOnly = true;
            } else if (expr == "ready") {
                if (!m_ctx.machine || !m_ctx.machine->atReadyPrompt) { m_output("This machine has no READY check.\n"); return; }
                untilReady = true;
                if (std::string n; ss >> n) {
                    if (n.empty() || n.find_first_not_of("0123456789") != std::string::npos) {
                        m_output("Usage: run ready [max steps]\n");
                        return;
                    }
                    maxSteps = std::stoull(n);
                }
            } else {
                // Try as decimal cycle count first (e.g. "run 5000000")
                bool isDecimal = true;
                for (char c : expr) { if (!isdigit(c)) { isDecimal = false; break; } }
                if (isDecimal && expr.size() > 0) {
                    maxSteps = std::stoull(expr);
                } else {
                    uint32_t addr;
                    if (parseAddr(expr, addr)) {
                        m_ctx.cpu->setPc(addr);
                    } else {
                        m_output("Error: Invalid address or step count '" + expr + "'\n");
                        return;
                    }
                }
            }
        } else if (m_ctx.lastLoadAddr != 0) {
            m_ctx.cpu->setPc(m_ctx.lastLoadAddr);
        }
        if (untilReady)
            m_output(maxSteps > 0 ? "Running to READY (at most " + std::to_string(maxSteps) + " steps)... (Ctrl-C to stop)\n"
                                  : std::string("Running to READY... (Ctrl-C to stop)\n"));
        else if (maxSteps > 0)
            m_output("Running " + std::to_string(maxSteps) + " steps... (Ctrl-C to stop)\n");
        else
            m_output("Running... (Ctrl-C to stop)\n");
        g_interrupted = 0;
        m_ctx.dbg->resume();
        // 64 bits: an unbounded run passes 2^31 steps in minutes (#522)
        uint64_t steps = 0;
        const uint64_t STATUS_INTERVAL = 100000; // Report status every 100k steps
        uint64_t nextStatusAt = STATUS_INTERVAL;
        bool leftReady = false, backAtReady = false;
        // (#531) BASIC's main loop: run ready stops when the PC reaches the entry
        // its IMAIN vector holds, after leaving it; the vector read again every
        // 1024 steps (a program may move it); else the screen scan below
        const int readyVector = untilReady ? m_ctx.machine->readyVector : -1;
        auto mainEntry = [&]() -> uint32_t {
            return m_ctx.bus->peek8((uint32_t)readyVector) | (uint32_t)m_ctx.bus->peek8((uint32_t)readyVector + 1) << 8;
        };
        uint32_t mainAt = readyVector >= 0 ? mainEntry() : 0;
        // Real time (#169): sleep whenever emulated time gets ahead of the wall
        // clock, unless the machine runs at max (`speed max`).
        machine_speed::RealTimePacer pacer;
        while (!m_ctx.dbg->isPaused() && !g_interrupted) {
            if (m_ctx.machine && (steps & 255) == 0) {
                auto now = machine_speed::RealTimePacer::Clock::now();
                if (pacer.ahead(*m_ctx.machine, now)) {
                    auto wait = pacer.waitTime(machine_speed::deviceCycles(*m_ctx.machine), now);
                    std::this_thread::sleep_for(std::min<decltype(wait)>(wait, std::chrono::milliseconds(5)));
                    continue;   // re-check (and Ctrl-C) before stepping on
                }
            }
            if (m_ctx.machine && m_ctx.machine->schedulerStep) {
                m_ctx.machine->schedulerStep(*m_ctx.machine);
            } else {
                m_ctx.cpu->step();
            }
            ++steps;
            if (!breakpointOnly && m_ctx.cpu->isProgramEnd(m_ctx.bus)) break;
            if (maxSteps > 0 && steps >= maxSteps) break;
            if (readyVector >= 0) {
                if ((m_ctx.cpu->pc() & 0xFFFF) == mainAt) {
                    if (leftReady) { backAtReady = true; break; }
                } else {
                    leftReady = true;
                }
                if ((steps & 1023) == 0) mainAt = mainEntry();
            }
            // (the screen is scanned every 1024 steps: READY. stays up while the
            // typed RUN is taken, so first it has to go)
            else if (untilReady && (steps & 1023) == 0) {
                const bool ready = m_ctx.machine->atReadyPrompt();
                if (!ready) leftReady = true;
                else if (leftReady) { backAtReady = true; break; }
            }

            // Periodic status reporting to show responsiveness
            if (steps >= nextStatusAt) {
                uint32_t pc = m_ctx.cpu->pc();
                // By the bus width: $XXXX, $BB:XXXX (65816), or the MEGA65's 28 bits
                const int bits = m_ctx.bus ? m_ctx.bus->config().addrBits : 28;
                const std::string at = bits <= 16 ? toHex(pc & 0xFFFF, 4)
                                     : bits <= 24 ? toHex((pc >> 16) & 0xFF, 2) + ":" + toHex(pc & 0xFFFF, 4)
                                                  : toHex(pc >> 20, 2) + ":" + toHex(pc & 0xFFFFF, 5);
                m_output("  " + std::to_string(steps) + " steps, PC=$" + at + "\n");
                nextStatusAt += STATUS_INTERVAL;
            }
        }
        // (#531) BASIC is back in its main loop: run on until its prompt shows (the
        // cursor under READY., what `load` at READY wants), at most ~2M steps (a
        // bitmap screen never shows it)
        if (backAtReady && readyVector >= 0) {
            for (uint64_t n = 0; n < 2000000 && !g_interrupted && !m_ctx.dbg->isPaused(); ++n) {
                if ((n & 1023) == 0 && m_ctx.machine->atReadyPrompt()) break;
                if (m_ctx.machine->schedulerStep) m_ctx.machine->schedulerStep(*m_ctx.machine);
                else m_ctx.cpu->step();
                ++steps;
            }
        }
        if (g_interrupted) {
            m_output("Interrupted.\n");
            g_interrupted = 0;
        } else if (m_ctx.dbg->isPaused()) {
            m_output("Breakpoint hit.\n");
        } else if (backAtReady) {
            m_output("Back at READY after " + std::to_string(steps) + " steps.\n");
        } else if (maxSteps > 0 && steps >= maxSteps) {
            m_output("Stopped after " + std::to_string(steps) + " steps" + (untilReady ? ", not back at READY" : "") + ".\n");
        }
        showRegisters();
    } else if (cmd == "ready") {
        // Run until BASIC waits at READY, on a machine that can tell (#455)
        if (!m_ctx.machine || !m_ctx.cpu) { m_output("No machine created.\n"); return; }
        if (!m_ctx.machine->atReadyPrompt) { m_output("This machine has no READY check.\n"); return; }
        uint64_t maxSteps = 300000000;
        if (std::string n; ss >> n) maxSteps = std::stoull(n);
        uint64_t steps = 0;
        g_interrupted = 0;
        while (!m_ctx.machine->atReadyPrompt() && steps < maxSteps && !g_interrupted) {
            if (m_ctx.machine->schedulerStep) m_ctx.machine->schedulerStep(*m_ctx.machine);
            else m_ctx.cpu->step();
            ++steps;
            if (m_ctx.dbg && m_ctx.dbg->isPaused()) break;
        }
        if (m_ctx.machine->atReadyPrompt())
            m_output("READY after " + std::to_string(steps) + " steps.\n");
        else if (g_interrupted)
            m_output("Interrupted.\n");
        else if (m_ctx.dbg && m_ctx.dbg->isPaused())
            m_output("Breakpoint hit before READY.\n");
        else
            m_output("No READY after " + std::to_string(steps) + " steps.\n");
        g_interrupted = 0;
    } else if (cmd == "load") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        std::string path, expr;
        if (ss >> std::quoted(path)) {                  // "a path with spaces" or a bare word
            uint32_t addr = 0;
            bool hasAddr = false;
            if (ss >> expr) {
                if (parseAddr(expr, addr)) {
                    hasAddr = true;
                } else {
                    m_output("Error: Invalid address '" + expr + "'\n");
                    return;
                }
            }
            // Use the physical bus for loading so data goes to the literal
            // address regardless of MAP state (#79).  For machines without
            // address translation (C64, VIC-20) this is the same as the
            // CPU's dataBus.
            IBus* loadBus = m_ctx.machine->buses[0].bus;
            m_ctx.lastLoadBasic = false;
            auto* loader = ImageLoaderRegistry::instance().findLoader(path);
            // A disk image goes on the default drive (unit 8 on the CBM
            // machines), not to a loader that copies its first file in (#455)
            static const char* const kDiskExts[] = {"d64", "d71", "d80", "d81", "d82", "g64", "g71", "p64", "dnp"};
            const std::string ext = diskfile::imageExt(path);
            int diskUnit = 0;
            IOHandler* diskDrive = nullptr;
            if (!hasAddr && m_ctx.machine->ioRegistry && m_ctx.machine->ioRegistry->defaultDiskUnit() >= 0 &&
                std::find(std::begin(kDiskExts), std::end(kDiskExts), ext) != std::end(kDiskExts))
                diskDrive = m_ctx.machine->ioRegistry->mountDiskDefault(path, &diskUnit);
            // A PRG at READY: in as LOAD puts it, with BASIC's pointers set
            std::vector<uint8_t> prg;
            if (!diskDrive && !hasAddr && loader && std::string(loader->name()).find("PRG") != std::string::npos &&
                m_ctx.machine->atReadyPrompt && m_ctx.machine->injectPrg && m_ctx.machine->atReadyPrompt()) {
                std::ifstream f(path, std::ios::binary);
                prg.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            }
            if (diskDrive) {
                m_output("Mounted '" + path + "' on " + diskDrive->name() + " unit " + std::to_string(diskUnit) + "\n");
            } else if (prg.size() >= 3) {
                bool basic = false;
                std::string err;
                if (m_ctx.machine->injectPrg(prg, &basic, err)) {
                    const uint32_t load = prg[0] | (prg[1] << 8);
                    char range[40];
                    snprintf(range, sizeof range, "$%04X-$%04X", load, (unsigned)(load + prg.size() - 3));
                    m_output("Loaded '" + path + "' at READY, " + range + (basic ? " (BASIC: RUN starts it)" : "") + "\n");
                    m_ctx.lastLoadBasic = basic;
                    m_ctx.lastLoadAddr = basic ? 0 : load;
                } else {
                    m_output("Can't load '" + path + "': " + err + "\n");
                }
            } else if (loader) {
                if (loader->load(path, loadBus, m_ctx.machine, addr)) {
                    m_output("Loaded '" + path + "' using " + loader->name() + "\n");
                    // Extract load address if not provided (for .prg)
                    if (!hasAddr && std::string(loader->name()).find("PRG") != std::string::npos) {
                        std::ifstream f(path, std::ios::binary);
                        uint8_t h[2];
                        f.read((char*)h, 2);
                        m_ctx.lastLoadAddr = h[0] | (h[1] << 8);
                    } else if (hasAddr) {
                        m_ctx.lastLoadAddr = addr;
                    }
                } else {
                    m_output("Failed to load '" + path + "'\n");
                }
            } else if (int unit = 0; IOHandler* drive = m_ctx.machine && m_ctx.machine->ioRegistry
                                              ? m_ctx.machine->ioRegistry->mountDiskDefault(path, &unit) : nullptr) {
                // Not a program: a disk for the machine's default drive (-i game.dsk; #455)
                m_output("Mounted '" + path + "' on " + drive->name() + " unit " + std::to_string(unit) + "\n");
            } else {
                // Nor a disk: a cartridge, as `cart` attaches it (-i game.gb, game.nes, game.sfc)
                bool supported = false;
                ICartridgeHandler* handler = ImageLoaderRegistry::instance().attachCartridge(path, m_ctx.bus, m_ctx.machine, &supported);
                if (handler) {
                    auto md = handler->metadata();
                    m_output("Attached cartridge: " + md.displayName + " (" + md.type + ")\n");
                    if (m_ctx.machine->onReset) m_ctx.machine->onReset(*m_ctx.machine);
                } else if (supported) {
                    m_output("Failed to attach cartridge '" + path + "'\n");
                } else {
                    m_output("No loader found for '" + path + "'\n");
                }
            }
        } else {
            m_output("Syntax: load <path> [address]\n");
        }
    } else if (cmd == "load-vice") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        std::string path;
        if (ss >> path) {
            if (ViceSnapshotLoader::load(path, m_ctx.cpu, m_ctx.bus, m_ctx.dbg,
                                        m_ctx.machine ? m_ctx.machine->ioRegistry : nullptr)) {
                m_output("Loaded VICE snapshot: " + path + "\n");
                showRegisters();
            } else {
                m_output("Failed to load VICE snapshot: " + ViceSnapshotLoader::getLastError() + "\n");
            }
        } else {
            m_output("Syntax: load-vice <path>\n");
        }
    } else if (cmd == "save-vice") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        std::string path;
        if (ss >> path) {
            // Determine machine type from current machine
            std::string machineType = "C64";
            if (m_ctx.machine && m_ctx.machine->displayName.find("VIC-20") != std::string::npos) {
                machineType = "VIC20";
            } else if (m_ctx.machine && m_ctx.machine->displayName.find("MEGA65") != std::string::npos) {
                machineType = "MEGA65";
            } else if (m_ctx.machine && m_ctx.machine->displayName.find("PET") != std::string::npos) {
                machineType = "PET";
            }
            if (ViceSnapshotSaver::save(path, machineType, m_ctx.cpu, m_ctx.bus, m_ctx.dbg,
                                       m_ctx.machine ? m_ctx.machine->ioRegistry : nullptr)) {
                m_output("Saved VICE snapshot: " + path + "\n");
            } else {
                m_output("Failed to save VICE snapshot: " + ViceSnapshotSaver::getLastError() + "\n");
            }
        } else {
            m_output("Syntax: save-vice <path>\n");
        }
    } else if (cmd == "script") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }
        std::string subcmd;
        if (ss >> subcmd) {
            if (subcmd == "run") {
                std::string path;
                if (ss >> path) {
                    LuaEngine engine(m_ctx.cpu, m_ctx.bus, m_ctx.dbg);
                    if (engine.executeFile(path)) {
                        m_output("Script executed: " + path + "\n");
                    } else {
                        m_output("Script error: " + engine.getLastError() + "\n");
                    }
                } else {
                    m_output("Syntax: script run <path>\n");
                }
            } else if (subcmd == "eval") {
                std::string code;
                std::getline(ss, code);
                if (!code.empty()) {
                    LuaEngine engine(m_ctx.cpu, m_ctx.bus, m_ctx.dbg);
                    if (engine.executeString(code)) {
                        m_output("Code executed.\n");
                    } else {
                        m_output("Error: " + engine.getLastError() + "\n");
                    }
                } else {
                    m_output("Syntax: script eval <lua code>\n");
                }
            } else {
                m_output("Usage: script <run|eval>\n");
            }
        } else {
            m_output("Usage: script <run|eval>\n");
        }
    } else if (cmd == "info") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string sub;
        ss >> sub;
        if (sub == "breaks") {
            const auto& breaks = m_ctx.dbg->breakpoints().breakpoints();
            if (breaks.empty()) {
                m_output("No breakpoints set.\n");
            } else {
                m_output("Num     Type        Enb Location              Hits  Condition/Size\n");
                for (const auto& bp : breaks) {
                    std::stringstream row;
                    row << std::left << std::setw(8) << bp.id;
                    std::string type;
                    switch (bp.type) {
                        case BreakpointType::EXEC: type = "exec"; break;
                        case BreakpointType::READ_WATCH: type = "read"; break;
                        case BreakpointType::WRITE_WATCH: type = "write"; break;
                        case BreakpointType::VALUE_WATCH: type = "value"; break;
                    }
                    if (bp.physical) type += " (phys)";
                    row << std::left << std::setw(12) << type;
                    row << (bp.enabled ? "y" : "n") << "   ";

                    // Try to show source location, fall back to address
                    SourceLocation srcLoc = m_ctx.dbg->sourceMap().addrToSource(bp.addr);
                    if (!srcLoc.file.empty() && srcLoc.line > 0) {
                        // Show source location
                        std::string srcDisplay = srcLoc.file + ":" + std::to_string(srcLoc.line);
                        row << std::left << std::setw(23) << srcDisplay;
                    } else {
                        // Fall back to address
                        std::stringstream addrStr;
                        addrStr << "$" << std::hex << std::uppercase << std::setfill('0')
                                << std::setw(bp.physical ? 7 : 4) << bp.addr;
                        row << std::left << std::setw(23) << addrStr.str();
                    }

                    row << std::dec << std::setfill(' ') << std::setw(4) << bp.hitCount << "  ";

                    if (bp.type == BreakpointType::VALUE_WATCH) {
                        row << bp.watchSize << " bytes";
                    } else if (!bp.condition.empty()) {
                        row << bp.condition;
                        if (bp.hitCountLimit > 0) {
                            row << " (limit: " << bp.hitCountLimit << ")";
                        }
                    } else if (bp.hitCountLimit > 0) {
                        row << "(hit limit: " << bp.hitCountLimit << ")";
                    }

                    // Show Lua action if present (Issue #24)
                    if (!bp.luaAction.empty()) {
                        row << " [Lua: " << bp.luaAction.substr(0, 30);
                        if (bp.luaAction.length() > 30) row << "...";
                        row << "]";
                    }

                    m_output(row.str() + "\n");
                }
            }
        } else if (sub == "locals") {
            showLocals();
        } else if (sub == "frame") {
            showFrameLayout();
        } else {
            m_output("Usage: info <breaks|locals|frame>\n");
        }
    } else if (cmd == "break") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string expr;
        if (ss >> expr) {
            // Check for "at" prefix for source-level breakpoints (#95)
            if (expr == "at") {
                // Parse: break at line N [count N]
                std::string lineExpr;
                if (!(ss >> lineExpr)) {
                    m_output("Syntax: break at line <N> [count N] | break at <file>:<N>\n");
                    return;
                }

                // Parse line number, optionally with filename (file:line format)
                std::string filename;
                int lineNum = -1;

                size_t colonPos = lineExpr.find(':');
                if (colonPos != std::string::npos) {
                    // file:line format
                    filename = lineExpr.substr(0, colonPos);
                    std::stringstream ss2(lineExpr.substr(colonPos + 1));
                    ss2 >> lineNum;
                } else {
                    // Just line number
                    if (lineExpr == "line") {
                        if (!(ss >> lineNum)) {
                            m_output("Error: Expected line number after 'line'\n");
                            return;
                        }
                    } else {
                        std::stringstream ss2(lineExpr);
                        ss2 >> lineNum;
                    }
                }

                if (lineNum <= 0) {
                    m_output("Error: Invalid line number\n");
                    return;
                }

                // Check for "count" modifier
                int hitCountLimit = 0;
                std::string countStr;
                if (ss >> countStr && countStr == "count") {
                    if (!(ss >> hitCountLimit)) {
                        m_output("Error: count requires a number\n");
                        return;
                    }
                }

                // Convert source line to address via SourceMap
                uint32_t addr;
                if (!filename.empty()) {
                    addr = m_ctx.dbg->sourceMap().sourceToAddr(filename, lineNum);
                } else {
                    // If no filename specified, use the first file in source map
                    auto files = m_ctx.dbg->sourceMap().getSourceFiles();
                    if (files.empty()) {
                        m_output("Error: No source map loaded. Load an assembly file with .loc directives.\n");
                        return;
                    }
                    addr = m_ctx.dbg->sourceMap().sourceToAddr(files[0], lineNum);
                }

                if (addr == 0xFFFFFFFF) {
                    m_output("Error: Source line " + std::to_string(lineNum));
                    if (!filename.empty()) m_output(" in " + filename);
                    m_output(" not found in source map\n");
                    return;
                }

                int id = m_ctx.dbg->breakpoints().add(addr, BreakpointType::EXEC);
                if (hitCountLimit > 0) {
                    m_ctx.dbg->breakpoints().setHitCountLimit(id, hitCountLimit);
                }

                m_output("Breakpoint " + std::to_string(id) + " at ");
                if (!filename.empty()) {
                    m_output(filename + ":");
                }
                m_output(std::to_string(lineNum) + " (address $" + toHex(addr, addrWidth()) + ")");
                if (hitCountLimit > 0) {
                    m_output(" (stops at hit " + std::to_string(hitCountLimit) + ")");
                }
                m_output("\n");
                return;
            }

            // Check for "when" prefix for conditional breakpoints (#97)
            if (expr == "when") {
                // Parse: break when <condition> [count N]
                std::string rest;
                std::getline(ss, rest);

                // Check for "count" modifier
                int hitCountLimit = 0;
                size_t countPos = rest.find(" count ");
                if (countPos != std::string::npos) {
                    std::string limitStr = rest.substr(countPos + 7);
                    hitCountLimit = std::stoi(limitStr);
                    rest = rest.substr(0, countPos);
                }

                // Create a temporary breakpoint at address 0 for condition testing
                int id = m_ctx.dbg->breakpoints().add(0, BreakpointType::EXEC);
                m_ctx.dbg->breakpoints().setCondition(id, rest);
                if (hitCountLimit > 0) {
                    m_ctx.dbg->breakpoints().setHitCountLimit(id, hitCountLimit);
                }
                m_output("Conditional breakpoint " + std::to_string(id) + " set: when " + rest);
                if (hitCountLimit > 0) {
                    m_output(" (stops at hit " + std::to_string(hitCountLimit) + ")");
                }
                m_output("\n");
                return;
            }

            // Check for "phys" prefix for physical-address breakpoints (#73)
            bool physical = false;
            if (expr == "phys") {
                physical = true;
                if (!(ss >> expr)) {
                    m_output("Syntax: break phys <physical_address>\n");
                    return;
                }
            }

            uint32_t addr;
            if (parseAddr(expr, addr)) {
                // Check for optional modifiers: count N, action "code"
                int hitCountLimit = 0;
                std::string luaAction;
                std::string modifier;

                while (ss >> modifier) {
                    if (modifier == "count") {
                        if (!(ss >> hitCountLimit)) {
                            m_output("Error: count requires a number\n");
                            return;
                        }
                    } else if (modifier == "action") {
                        // Read rest of line as Lua action
                        std::getline(ss, luaAction);
                        // Trim leading whitespace
                        size_t start = luaAction.find_first_not_of(" \t");
                        if (start != std::string::npos) {
                            luaAction = luaAction.substr(start);
                        }
                        // Trim quotes if present
                        if (!luaAction.empty() && luaAction[0] == '"') {
                            luaAction = luaAction.substr(1);
                        }
                        if (!luaAction.empty() && luaAction.back() == '"') {
                            luaAction.pop_back();
                        }
                        break; // action consumes rest of line
                    } else {
                        m_output("Unknown modifier: " + modifier + "\n");
                        return;
                    }
                }

                int id = m_ctx.dbg->breakpoints().add(addr, BreakpointType::EXEC, physical);
                if (hitCountLimit > 0) {
                    m_ctx.dbg->breakpoints().setHitCountLimit(id, hitCountLimit);
                }
                if (!luaAction.empty()) {
                    m_ctx.dbg->breakpoints().setLuaAction(id, luaAction);
                }

                std::string prefix = physical ? "Physical breakpoint " : "Breakpoint ";
                m_output(prefix + std::to_string(id) + " at $" + toHex(addr, physical ? 7 : addrWidth()));
                if (hitCountLimit > 0) {
                    m_output(" (stops at hit " + std::to_string(hitCountLimit) + ")");
                }
                if (!luaAction.empty()) {
                    m_output(" [Lua action]");
                }
                m_output("\n");
            } else {
                m_output("Error: Invalid address '" + expr + "'\n");
            }
        } else {
            m_output("Syntax: break <address> [count N]\n");
            m_output("        break when <condition> [count N]\n");
            m_output("        break at line <N> [count N]\n");
            m_output("        break at <file>:<N> [count N]\n");
            m_output("        break phys <physical_address>\n");
        }
    } else if (cmd == "delete") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        int id;
        if (ss >> id) {
            m_ctx.dbg->breakpoints().remove(id);
            m_output("Deleted breakpoint " + std::to_string(id) + "\n");
        } else {
            m_output("Syntax: delete <id>\n");
        }
    } else if (cmd == "clear") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string expr;
        if (ss >> expr) {
            uint32_t addr;
            if (parseAddr(expr, addr)) {
                m_ctx.dbg->breakpoints().removeByAddress(addr);
                m_output("Cleared breakpoint at $" + toHex(addr, addrWidth()) + "\n");
            } else {
                m_output("Error: Invalid address '" + expr + "'\n");
            }
        } else {
            m_output("Syntax: clear <address>\n");
        }
    } else if (cmd == "enable") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        int id;
        if (ss >> id) {
            m_ctx.dbg->breakpoints().setEnabled(id, true);
            m_output("Enabled breakpoint " + std::to_string(id) + "\n");
        } else {
            m_output("Syntax: enable <id>\n");
        }
    } else if (cmd == "disable") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        int id;
        if (ss >> id) {
            m_ctx.dbg->breakpoints().setEnabled(id, false);
            m_output("Disabled breakpoint " + std::to_string(id) + "\n");
        } else {
            m_output("Syntax: disable <id>\n");
        }
    } else if (cmd == "watch") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string typeStr;
        if (!(ss >> typeStr)) {
            m_output("Syntax: watch <read|write|value> [phys] <address> [size]\n");
            return;
        }

        // Handle value watch: watch value <addr> <size>
        if (typeStr == "value") {
            std::string addrStr;
            uint32_t size;
            if (ss >> addrStr >> size) {
                uint32_t addr;
                if (parseAddr(addrStr, addr)) {
                    int id = m_ctx.dbg->breakpoints().addWatch(addr, size);
                    m_output("Value watch " + std::to_string(id) + " at $" + toHex(addr, addrWidth()) +
                             " for " + std::to_string(size) + " bytes\n");
                } else {
                    m_output("Error: Invalid address '" + addrStr + "'\n");
                }
            } else {
                m_output("Syntax: watch value <address> <size>\n");
            }
            return;
        }

        // Handle read/write watches
        std::string expr;
        if (!(ss >> expr)) {
            m_output("Syntax: watch <read|write|value> [phys] <address> [size]\n");
            return;
        }

        // Check for "phys" modifier: watch read phys $addr
        bool physical = false;
        if (expr == "phys") {
            physical = true;
            if (!(ss >> expr)) {
                m_output("Syntax: watch <read|write> [phys] <address>\n");
                return;
            }
        }

        uint32_t addr;
        if (parseAddr(expr, addr)) {
            BreakpointType type;
            if (typeStr == "read") {
                type = BreakpointType::READ_WATCH;
            } else if (typeStr == "write") {
                type = BreakpointType::WRITE_WATCH;
            } else {
                m_output("Syntax: watch <read|write|value> [phys] <address> [size]\n");
                return;
            }
            int id = m_ctx.dbg->breakpoints().add(addr, type, physical);
            std::string prefix = physical ? "Physical watchpoint " : "Watchpoint ";
            m_output(prefix + std::to_string(id) + " at $" + toHex(addr, physical ? 7 : addrWidth()) + "\n");
        } else {
            m_output("Error: Invalid address '" + expr + "'\n");
        }
    } else if (cmd == "brktrap" || cmd == "pausebrk") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string arg;
        if (ss >> arg) {
            if (arg == "on" || arg == "1" || arg == "true" || arg == "yes") {
                m_ctx.dbg->setPauseOnBrk(true);
                m_output("Pause on BRK: enabled\n");
            } else if (arg == "off" || arg == "0" || arg == "false" || arg == "no") {
                m_ctx.dbg->setPauseOnBrk(false);
                m_output("Pause on BRK: disabled\n");
            } else if (arg == "toggle" || arg == "t") {
                bool enabled = !m_ctx.dbg->isPauseOnBrkEnabled();
                m_ctx.dbg->setPauseOnBrk(enabled);
                m_output("Pause on BRK: " + std::string(enabled ? "enabled" : "disabled") + "\n");
            } else if (arg == "status" || arg == "?" || arg == "show") {
                m_output("Pause on BRK: " + std::string(m_ctx.dbg->isPauseOnBrkEnabled() ? "enabled" : "disabled") + "\n");
            } else {
                m_output("Syntax: brktrap <on|off|toggle|status>\n");
            }
        } else {
            m_output("Pause on BRK: " + std::string(m_ctx.dbg->isPauseOnBrkEnabled() ? "enabled" : "disabled") + "\n");
            m_output("Syntax: brktrap <on|off|toggle|status>\n");
        }
    } else if (cmd == "print") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string varName;
        if (ss >> varName) {
            printVariable(varName);
        } else {
            m_output("Usage: print <variable_name>\n");
        }
    } else if (cmd == "list") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string args;
        if (ss >> std::ws && std::getline(ss, args)) {
            // Remove leading/trailing whitespace
            size_t start = args.find_first_not_of(" \t");
            size_t end = args.find_last_not_of(" \t");
            if (start != std::string::npos) {
                args = args.substr(start, end - start + 1);
                handleListCommand(args);
            } else {
                showCurrentSource();
            }
        } else {
            showCurrentSource();
        }
    } else if (cmd == "stack") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        int n = 8;
        std::string nStr;
        if (ss >> nStr) { try { n = std::stoi(nStr); } catch (...) {} }
        auto& st = m_ctx.dbg->stackTrace();
        auto entries = st.recent(n);
        if (entries.empty()) {
            m_output("Stack: empty\n");
        } else {
            m_output("Stack (depth " + std::to_string(st.depth()) +
                     ", showing " + std::to_string(entries.size()) + "):\n");
            std::stringstream out;
            out << std::hex << std::uppercase << std::setfill('0');
            for (int i = 0; i < (int)entries.size(); ++i) {
                const auto& e = entries[i];
                out << "  " << std::dec << std::setw(3) << i << "  "
                    << std::left << std::setw(5) << stackPushTypeName(e.type) << "  ";
                if (e.type == StackPushType::CALL || e.type == StackPushType::BRK)
                    out << "$" << std::hex << std::setw(4) << e.value;
                else
                    out << "$" << std::hex << std::setw(2) << e.value;
                out << "  pushed by $" << std::setw(4) << e.pushedByPc << "\n";
            }
            m_output(out.str());
        }
    } else if (cmd == "frame") {
        if (!m_ctx.dbg || !m_ctx.bus || !m_ctx.cpu) {
            m_output("No machine created.\n");
            return;
        }
        std::string sub;
        bool verbose = false;
        if (ss >> sub) {
            if (sub == "verbose") {
                verbose = true;
            } else {
                m_output("Usage: frame [verbose]\n");
                return;
            }
        }

        // Estimate frame pointer and size
        uint32_t framePointer = 0x100;  // C64 stack page default
        uint32_t frameSize = 256;

        auto layout = FrameLayoutAnalyzer::analyzeCurrentFrame(m_ctx.dbg, m_ctx.bus, framePointer, frameSize);
        if (layout.empty()) {
            m_output("No frame information available.\n");
            return;
        }

        if (verbose) {
            m_output(FrameLayoutAnalyzer::formatFrameLayout(layout, framePointer, frameSize));
            m_output("\n");
            m_output(FrameLayoutAnalyzer::formatAsStructDefinition(layout));
        } else {
            // Simple format: just the struct definition
            m_output(FrameLayoutAnalyzer::formatAsStructDefinition(layout));
        }
    } else if (cmd == "sym") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string sub;
        if (ss >> sub) {
            if (sub == "add") {
                std::string label, expr;
                if (ss >> label >> expr) {
                    uint32_t addr;
                    if (parseAddr(expr, addr)) {
                        m_ctx.dbg->symbols().addSymbol(addr, label);
                        m_output("Symbol added: " + label + " = $" + toHex(addr, addrWidth()) + "\n");
                    } else {
                        m_output("Error: Invalid address '" + expr + "'\n");
                    }
                } else {
                    m_output("Usage: sym add <label> <address>\n");
                }
            } else if (sub == "del") {
                std::string label;
                if (ss >> label) {
                    m_ctx.dbg->symbols().removeSymbol(label);
                    m_output("Symbol removed: " + label + "\n");
                } else {
                    m_output("Usage: sym del <label>\n");
                }
            } else if (sub == "list") {
                auto syms = m_ctx.dbg->symbols().symbols();
                if (syms.empty()) {
                    m_output("No symbols defined.\n");
                } else {
                    std::stringstream out;
                    int aw = addrWidth();
                    out << std::setfill('0') << std::uppercase << std::hex;
                    for (const auto& pair : syms) {
                        out << "$" << std::setw(aw) << pair.first << "  " << pair.second << "\n";
                    }
                    m_output(out.str());
                }
            } else if (sub == "search") {
                std::string query;
                if (ss >> query) {
                    auto syms = m_ctx.dbg->symbols().symbols();
                    std::stringstream out;
                    int aw = addrWidth();
                    bool found = false;
                    for (const auto& pair : syms) {
                        if (pair.second.find(query) != std::string::npos) {
                            out << "$" << std::hex << std::uppercase << std::setw(aw) << std::setfill('0') << pair.first << "  " << pair.second << "\n";
                            found = true;
                        }
                    }
                    if (found) m_output(out.str());
                    else m_output("No symbols matching '" + query + "' found.\n");
                } else {
                    m_output("Usage: sym search <query>\n");
                }
            } else if (sub == "load") {
                std::string path;
                if (ss >> path) {
                    if (m_ctx.dbg->symbols().loadSym(path)) {
                        m_output("Symbols loaded from: " + path + "\n");
                    } else {
                        m_output("Failed to load symbols from: " + path + "\n");
                    }
                } else {
                    m_output("Usage: sym load <path>\n");
                }
            } else if (sub == "load-c64ide") {
                // Load C64IDE symbol database based on current machine
                std::string machine_type;
                if (m_ctx.machine) {
                    machine_type = m_ctx.machine->machineId;
                }

                std::string sym_path;
                if (machine_type == "c64") {
                    sym_path = "roms/c64/c64ide_symbols.sym";
                } else if (machine_type == "vic20") {
                    // Could add vic20ide_symbols.sym in future
                    m_output("C64IDE symbols not available for VIC-20.\n");
                    return;
                } else {
                    m_output("C64IDE symbols not available for this machine.\n");
                    return;
                }

                if (m_ctx.dbg->symbols().loadSym(sym_path)) {
                    m_output("Loaded C64IDE symbols from: " + sym_path + "\n");
                } else {
                    m_output("Failed to load C64IDE symbols from: " + sym_path + "\n");
                    m_output("Make sure the file exists at: " + sym_path + "\n");
                }
            } else if (sub == "load-o45") {
                std::string path;
                if (ss >> path) {
                    if (m_ctx.dbg->loadDebugSymbolsFromO45(path)) {
                        m_output("Debug symbols loaded from .o45 file: " + path + "\n");
                    } else {
                        m_output("Failed to load debug symbols from .o45 file: " + path + "\n");
                    }
                } else {
                    m_output("Usage: sym load-o45 <path>\n");
                }
            } else if (sub == "clear") {
                m_ctx.dbg->symbols().clear();
                m_output("Symbol table cleared.\n");
            } else {
                m_output("Unknown sym subcommand: " + sub + "\n");
            }
        } else {
            m_output("Usage: sym <add|del|list|search|load|load-c64ide|load-o45|clear>\n");
        }
    } else if (cmd == "serial") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::string spec;
        if (!(ss >> spec)) { m_output("Usage: serial <modem|loopback|tcp:PORT|none|uartN:spec>\n"); return; }
        std::vector<IOHandler*> handlers;
        if (m_ctx.machine->ioRegistry) m_ctx.machine->ioRegistry->enumerate(handlers);
        bool done = false;
        for (auto* h : handlers) {
            if (h->attachSerial(spec)) {
                m_output(std::string(h->name()) + ": serial " + spec + "\n");
                done = true;
                break;
            }
        }
        if (!done) m_output("No serial port took '" + spec + "' (none in this machine, or the port is in use).\n");
    } else if (cmd == "drivewire" || cmd == "dw") {
        // The CoCo's built-in DriveWire 4 server (a Becker cartridge's, or on
        // the bit banger): its drives and virtual serial channels
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::vector<std::string> args;
        for (std::string a; ss >> a;) args.push_back(a);
        std::vector<IOHandler*> handlers;
        if (m_ctx.machine->ioRegistry) m_ctx.machine->ioRegistry->enumerate(handlers);
        std::string out;
        bool done = false;
        for (auto* h : handlers) {
            if (h->deviceCommand("drivewire", args, out)) { done = true; break; }
        }
        m_output(done ? out : "No DriveWire server (CoCo: expansion cart becker, or serial drivewire).\n");
    } else if (cmd == "sids") {
        // The C64 Ultimate's SIDs: sockets, UltiSIDs, their addresses and mixer
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::vector<std::string> args;
        for (std::string a; ss >> a;) args.push_back(a);
        std::vector<IOHandler*> handlers;
        if (m_ctx.machine->ioRegistry) m_ctx.machine->ioRegistry->enumerate(handlers);
        std::string out;
        bool done = false;
        for (auto* h : handlers) {
            if (h->deviceCommand("sids", args, out)) { done = true; break; }
        }
        m_output(done ? out : "No configurable SIDs in this machine (C64 Ultimate: c64u).\n");
    } else if (cmd == "drives") {
        // The drives' power, unit and type (the C64 Ultimate's drives A and B)
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::vector<std::string> args;
        for (std::string a; ss >> a;) args.push_back(a);
        std::vector<IOHandler*> handlers;
        if (m_ctx.machine->ioRegistry) m_ctx.machine->ioRegistry->enumerate(handlers);
        std::string out;
        bool done = false;
        for (auto* h : handlers) {
            std::string one;
            if (h->deviceCommand("drives", args, one)) {
                out += one;
                done = true;
                if (!args.empty()) break;               // a setting goes to the drive it names
            }
        }
        m_output(done ? out : args.empty() ? "No configurable drives in this machine.\n"
                                           : "No drive '" + args[0] + "' (drives lists them).\n");
    } else if (cmd == "uci") {
        // The C64 Ultimate's command interface: on/off, the DOS's host directory
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::vector<std::string> args;
        for (std::string a; ss >> a;) args.push_back(a);
        std::vector<IOHandler*> handlers;
        if (m_ctx.machine->ioRegistry) m_ctx.machine->ioRegistry->enumerate(handlers);
        std::string out;
        bool done = false;
        for (auto* h : handlers) {
            if (h->deviceCommand("uci", args, out)) { done = true; break; }
        }
        m_output(done ? out : "No command interface in this machine (C64 Ultimate: c64u).\n");
    } else if (cmd == "turbo") {
        // The C64 Ultimate's turbo: its menu settings (control, speed, bad lines)
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::vector<std::string> args;
        for (std::string a; ss >> a;) args.push_back(a);
        std::vector<IOHandler*> handlers;
        if (m_ctx.machine->ioRegistry) m_ctx.machine->ioRegistry->enumerate(handlers);
        std::string out;
        bool done = false;
        for (auto* h : handlers) {
            if (h->deviceCommand("turbo", args, out)) { done = true; break; }
        }
        m_output(done ? out : "No turbo in this machine (C64 Ultimate: c64u).\n");
    } else if (cmd == "ethernet" || cmd == "eth") {
        // The MEGA65's Ethernet controller: its host link (a TAP interface),
        // a pcap capture, DIP switch 2 (remote control) and injected frames
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::vector<std::string> args;
        for (std::string a; ss >> a;) args.push_back(a);
        std::vector<IOHandler*> handlers;
        if (m_ctx.machine->ioRegistry) m_ctx.machine->ioRegistry->enumerate(handlers);
        std::string out;
        bool done = false;
        for (auto* h : handlers) {
            if (h->deviceCommand("ethernet", args, out)) { done = true; break; }
        }
        m_output(done ? out : "No Ethernet controller in this machine.\n");
    } else if (cmd == "tape") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::string sub;
        if (ss >> sub) {
            // `tape 2 ...`: a machine's second recorder (the TRS-80 Model I's)
            std::string which = "Tape";
            if (sub == "1" || sub == "2") {
                if (sub == "2") which = "Tape 2";
                if (!(ss >> sub)) { m_output("Usage: tape [2] <mount|play|stop|rewind|record|stoprecord|save>\n"); return; }
            }
            IOHandler* tape = m_ctx.machine->ioRegistry ? m_ctx.machine->ioRegistry->findHandler(which) : nullptr;
            if (!tape) {
                m_output(which == "Tape" ? "No datasette found in this machine.\n" : "This machine has no second recorder.\n");
                return;
            }
            if (sub == "mount") {
                std::string path;
                if (ss >> path) {
                    if (tape->mountTape(path)) {
                        m_output("Mounted tape: " + path + "\n");
                    } else {
                        m_output("Failed to mount tape: " + path + "\n");
                    }
                } else {
                    m_output("Usage: tape mount <path>\n");
                }
            } else if (sub == "record") {
                if (tape->startTapeRecord()) {
                    m_output("Tape: recording started\n");
                } else {
                    m_output("Tape: failed to start recording (write line not connected?)\n");
                }
            } else if (sub == "stoprecord") {
                tape->stopTapeRecord();
                m_output("Tape: recording stopped\n");
            } else if (sub == "save") {
                std::string path;
                if (ss >> path) {
                    if (tape->saveTapeRecording(path)) {
                        m_output("Tape recording saved: " + path + "\n");
                    } else {
                        m_output("Failed to save tape recording\n");
                    }
                } else {
                    m_output("Usage: tape save <path>\n");
                }
            } else {
                if (sub == "wobble") {              // the rest of the line: <percent> [hz] | off
                    std::string rest;
                    std::getline(ss, rest);
                    sub += rest;
                }
                tape->controlTape(sub);
                m_output("Tape: " + sub + "\n");
            }
        } else {
            m_output("Usage: tape [2] <mount|play|stop|rewind|record|stoprecord|save>\n");
        }
    } else if (cmd == "disk") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::string sub;
        if (ss >> sub) {
            if (sub == "mount") {
                int unit;
                std::string path;
                if (ss >> unit >> path) {
                    // An optional device name (any part of it, any case)
                    // picks the drive; otherwise the first that takes it
                    std::string device;
                    ss >> device;
                    auto lower = [](std::string t) {
                        for (char& c : t) c = (char)std::tolower((unsigned char)c);
                        return t;
                    };
                    if (m_ctx.machine->ioRegistry) {
                        std::vector<IOHandler*> handlers;
                        m_ctx.machine->ioRegistry->enumerate(handlers);
                        bool handled = false;
                        for (auto* handler : handlers) {
                            if (!device.empty() && lower(handler->name()).find(lower(device)) == std::string::npos) continue;
                            if (handler->mountDisk(unit, path)) {
                                m_output("Mounted disk '" + path + "' on unit " + std::to_string(unit) + " (" + handler->name() + ")\n");
                                handled = true;
                                break;
                            }
                        }
                        if (!handled) {
                            m_output("Failed to mount disk on unit " + std::to_string(unit) + " (unit not found or mount failed)\n");
                        }
                    }
                } else {
                    m_output("Usage: disk mount <unit> <path> [device]\n");
                }
            } else if (sub == "eject") {
                int unit;
                if (ss >> unit) {
                    if (m_ctx.machine->ioRegistry) {
                        std::vector<IOHandler*> handlers;
                        m_ctx.machine->ioRegistry->enumerate(handlers);
                        for (auto* handler : handlers) {
                            handler->ejectDisk(unit);
                        }
                        m_output("Ejected disk from unit " + std::to_string(unit) + "\n");
                    }
                } else {
                    m_output("Usage: disk eject <unit>\n");
                }
            } else {
                // Others go to the machine's disk controllers (the MEGA65's
                // F011: disk instant-format on|off)
                std::vector<std::string> args{sub};
                for (std::string a; ss >> a;) args.push_back(a);
                std::vector<IOHandler*> handlers;
                if (m_ctx.machine->ioRegistry) m_ctx.machine->ioRegistry->enumerate(handlers);
                std::string out;
                bool done = false;
                for (auto* h : handlers)
                    if (h->deviceCommand("disk", args, out)) { done = true; break; }
                m_output(done ? out : "Usage: disk <mount|eject|instant-format>\n");
            }
        } else {
            m_output("Usage: disk <mount|eject|instant-format>\n");
        }
    } else if (cmd == "cart") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        std::string path;
        if (ss >> std::quoted(path)) {                  // "a path with spaces" or a bare word
            if (auto* old = ImageLoaderRegistry::instance().getActiveCartridge(m_ctx.bus); old && old->unsaved())
                m_output("Unsaved changes to the old cartridge are lost (cartsave saves them).\n");
            bool supported = false;
            ICartridgeHandler* handler = ImageLoaderRegistry::instance().attachCartridge(path, m_ctx.bus, m_ctx.machine, &supported);
            if (supported) {
                if (handler) {
                    auto md = handler->metadata();
                    m_output("Attached cartridge: " + md.displayName + " (" + md.type + ")\n");
                    // Optional: Trigger reset
                    m_output("Resetting machine...\n");
                    if (m_ctx.machine->onReset) m_ctx.machine->onReset(*m_ctx.machine);
                    showRegisters();
                } else {
                    m_output("Failed to attach cartridge '" + path + "'\n");
                }
            } else {
                m_output("Unsupported cartridge format: '" + path + "'\n");
            }
        } else {
            m_output("Syntax: cart <path>\n");
        }
    } else if (cmd == "rom") {
        // ROM sockets on the board (the C128's internal function ROM):
        //   rom                      list them and what is fitted
        //   rom <socket> <path>      fit a ROM image and reset
        //   rom <socket> remove      take it out and reset
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        auto& sockets = m_ctx.machine->romSockets;
        std::string name, path;
        if (!(ss >> name)) {
            if (sockets.empty()) { m_output("This machine has no ROM sockets.\n"); return; }
            for (auto& s : sockets) {
                std::string info = s.info ? s.info() : "";
                m_output("  " + s.name + ": " + (info.empty() ? "(empty)" : info) + "\n    " + s.description + "\n");
            }
            return;
        }
        auto* sock = m_ctx.machine->romSocket(name);
        if (!sock) { m_output("No ROM socket '" + name + "'. Type 'rom' for the list.\n"); return; }
        if (!(ss >> path)) { m_output("Syntax: rom <socket> <path|remove>\n"); return; }
        std::vector<uint8_t> data;
        std::string label;
        if (path != "remove") {
            std::ifstream f(path, std::ios::binary);
            if (!f) { m_output("Cannot open '" + path + "'.\n"); return; }
            data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            if (data.empty()) { m_output("'" + path + "' is empty.\n"); return; }
            auto slash = path.find_last_of('/');
            label = slash == std::string::npos ? path : path.substr(slash + 1);
        }
        std::string err;
        if (!sock->fit(data, label, err)) { m_output("Error: " + err + "\n"); return; }
        std::string info = sock->info ? sock->info() : "";
        m_output(data.empty() ? "ROM socket " + name + " emptied.\n" : "ROM socket " + name + ": " + info + "\n");
        m_output("Resetting machine...\n");
        if (m_ctx.machine->onReset) m_ctx.machine->onReset(*m_ctx.machine);
        showRegisters();
    } else if (cmd == "expansion") {
        // Expansion slots that take a device once the machine is made (the
        // IIe's aux slot: RamWorks III):
        //   expansion                          list the slots, what's fitted and what fits
        //   expansion <slot> <device> [option] fit a device (an option: e.g. a size) and reset
        //   expansion <slot> remove            empty the slot and reset
        //   expansion <slot> save <path>       save the device's memory (an REU's .reu image)
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        auto& slots = m_ctx.machine->expansionSlots;
        std::string name, device, option;
        if (!(ss >> name)) {
            if (slots.empty()) { m_output("This machine has no expansion slots.\n"); return; }
            for (auto& s : slots) {
                std::string info = s.info ? s.info() : "";
                m_output("  " + s.name + ": " + (info.empty() ? "(empty)" : info) + "\n    " + s.description + "\n");
                for (auto& d : s.devices) {
                    std::string opts;
                    for (auto& o : d.options) opts += (opts.empty() ? "" : ", ") + o;
                    m_output("    - " + d.id + ": " + d.description +
                             (opts.empty() ? "" : "\n        options: " + opts + " (default " + d.defaultOption + ")") + "\n");
                }
            }
            return;
        }
        auto* slot = m_ctx.machine->expansionSlot(name);
        if (!slot) { m_output("No expansion slot '" + name + "'. Type 'expansion' for the list.\n"); return; }
        if (!(ss >> device)) {
            std::string info = slot->info ? slot->info() : "";
            m_output("  " + name + ": " + (info.empty() ? "(empty)" : info) + "\n"
                     "Syntax: expansion <slot> <device> [option] | expansion <slot> remove | expansion <slot> save <path>\n");
            return;
        }
        ss >> option;
        if (device == "save") {                         // the fitted device's memory as an image (an REU's .reu)
            if (option.empty()) { m_output("Syntax: expansion <slot> save <path>\n"); return; }
            std::string err;
            if (!slot->save || !slot->save(option, err)) { m_output("Error: " + (err.empty() ? std::string("this slot has nothing to save") : err) + "\n"); return; }
            m_output("Saved " + name + " to " + option + "\n");
            return;
        }
        if (device == "remove") device.clear();
        std::string err;
        if (!slot->install(device, option, err)) { m_output("Error: " + err + "\n"); return; }
        std::string info = slot->info ? slot->info() : "";
        m_output("Expansion slot " + name + ": " + (info.empty() ? "(empty)" : info) + "\n");
        m_output("Resetting machine...\n");
        if (m_ctx.machine->onReset) m_ctx.machine->onReset(*m_ctx.machine);
        showRegisters();
    } else if (cmd == "eject") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        if (auto* cart = ImageLoaderRegistry::instance().getActiveCartridge(m_ctx.bus)) {
            if (cart->unsaved()) m_output("Unsaved changes to the cartridge are lost (cartsave saves them).\n");
            cart->eject(m_ctx.bus);
            ImageLoaderRegistry::instance().setActiveCartridge(m_ctx.bus, nullptr);
            m_output("Cartridge ejected.\n");
            m_output("Resetting machine...\n");
            m_ctx.machine->onReset(*m_ctx.machine);
            showRegisters();
        } else {
            m_output("No cartridge attached.\n");
        }
    } else if (cmd == "cartsave") {
        // The Ultimate's Save Cartridge: flash, EEPROM and store to the .crt
        // (and the files beside it), the one it came from or another
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        auto* cart = ImageLoaderRegistry::instance().getActiveCartridge(m_ctx.bus);
        std::string path, err;
        ss >> std::quoted(path);
        if (!cart) m_output("No cartridge attached.\n");
        else if (cart->save(path, err))
            m_output("Cartridge saved to " + (path.empty() ? cart->metadata().imagePath : path) + "\n");
        else m_output("Error: " + err + "\n");
    } else if (cmd == "freeze") {
        // A freezer cartridge's button (Action Replay, Final Cartridge III, ...)
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        auto* cart = ImageLoaderRegistry::instance().getActiveCartridge(m_ctx.bus);
        if (!cart) m_output("No cartridge attached.\n");
        else if (cart->freeze()) m_output("Freeze button pressed.\n");
        else m_output("This cartridge has no freeze button.\n");
    } else if (cmd == "gfx") {
        // Sprite / character viewer (#28):
        //   gfx formats
        //   gfx <format> <addr> [count] [columns] [vic] [swap] [file.png]
        //   gfx vic-sprite <0-7> [file.png]
        //   gfx vic-charset [count] [columns] [file.png]
        std::vector<std::string> args;
        for (std::string t; ss >> t;) args.push_back(t);
        if (args.empty() || args[0] == "formats") {
            if (args.empty())
                m_output("Syntax: gfx <format> <addr> [count] [columns] [vic] [swap] [file.png]\n"
                         "        gfx chip-sprite <n> [file.png]     (VIC sprite 0-7; Atari player 0-3, 4 = missiles; VERA 0-127)\n"
                         "        gfx chip-charset [count] [columns] [file.png]   (TED: the bitmap in the bitmap modes)\n"
                         "        gfx chip-layer <n> [count] [columns] [file.png]   (VERA tile layer 0/1)\n"
                         "  vic = read memory as the video chip sees it; swap = swap nibble order\n"
                         "  vic-sprite / vic-charset are the same as chip-sprite / chip-charset\n");
            auto fmts = gfx::machineFormats(m_ctx.machine);
            if (fmts.empty()) { m_output("This machine has no graphics viewer formats.\n"); return; }
            m_output(m_ctx.machine ? "Formats for this machine:\n" : "Formats:\n");
            for (const auto* f : fmts) {
                std::ostringstream os;
                os << "  " << std::left << std::setw(14) << f->id << f->label << " (" << f->width << "x"
                   << f->height << ", " << f->stride << " bytes)\n";
                m_output(os.str());
            }
            return;
        }
        if (!m_ctx.machine || !m_ctx.bus) { m_output("No machine created.\n"); return; }
        if (gfx::machineFormats(m_ctx.machine).empty()) {
            m_output("This machine has no graphics viewer (gfx shows VIC-I/II/IV, ANTIC/GTIA, VERA and TED graphics).\n");
            return;
        }

        gfx::ViewRequest req;
        size_t next = 1;
        if (args[0] == "vic-sprite" || args[0] == "chip-sprite") {
            req.source = gfx::Source::Sprite;
            IVideoInspect* vi = gfx::findVideoInspect(m_ctx.machine);
            int n = vi ? vi->spriteCount() : 0;
            int num = -1;
            if (args.size() >= 2 && !args[1].empty() && std::all_of(args[1].begin(), args[1].end(), ::isdigit))
                num = std::stoi(args[1]);
            if (num < 0 || num >= std::max(n, 1)) {
                m_output("Syntax: gfx chip-sprite <0-" + std::to_string(std::max(n, 1) - 1) + "> [file.png]\n"); return;
            }
            req.sprite = num;
            req.videoView = true;
            next = 2;
        } else if (args[0] == "chip-layer") {
            // A tile layer's set (VERA layers 0/1)
            IVideoInspect* vi = gfx::findVideoInspect(m_ctx.machine);
            int layers = vi ? vi->layerCount() : 0;
            if (args.size() < 2 || args[1].size() != 1 || args[1][0] < '0' || args[1][0] - '0' >= std::max(layers, 1)) {
                m_output("Syntax: gfx chip-layer <0-" + std::to_string(std::max(layers, 1) - 1) + "> [count] [columns] [file.png]\n"); return;
            }
            req.source = gfx::Source::Charset;
            req.layer = args[1][0] - '0';
            req.videoView = true;
            req.count = 256;
            req.columns = 16;
            next = 2;
        } else if (args[0] == "vic-charset" || args[0] == "chip-charset") {
            req.source = gfx::Source::Charset;
            req.videoView = true;
            req.count = 256;
            req.columns = 16;
        } else {
            if (!gfx::formatById(args[0], req.format)) { m_output("Unknown format '" + args[0] + "' (see 'gfx formats').\n"); return; }
            if (!gfx::machineHasFormat(m_ctx.machine, req.format)) {
                m_output("Format '" + args[0] + "' is not one this machine's video chip has (see 'gfx formats').\n");
                return;
            }
            if (args.size() < 2 || !parseAddr(args[1], req.addr)) { m_output("Missing or bad address.\n"); return; }
            next = 2;
        }
        std::string file;
        int numbers = 0;
        for (size_t i = next; i < args.size(); ++i) {
            const std::string& a = args[i];
            if (a == "vic") req.videoView = true;
            else if (a == "swap") req.swapNibbles = true;
            else if (a.size() > 4 && a.substr(a.size() - 4) == ".png") file = a;
            else {
                uint32_t n = 0;
                try { n = (uint32_t)std::stoul(a, nullptr, 0); } catch (...) { m_output("Bad argument: " + a + "\n"); return; }
                if (numbers == 0) req.count = (int)std::max(1u, std::min(n, 1024u));
                else if (numbers == 1) req.columns = (int)std::max(1u, std::min(n, 64u));
                ++numbers;
            }
        }
        if (numbers == 1 && req.source == gfx::Source::Address) req.columns = std::min(req.count, 8);

        IVideoInspect* video = gfx::findVideoInspect(m_ctx.machine);
        if (req.videoView && !video) { m_output("This machine's video chip can't be inspected; using the CPU view.\n"); req.videoView = false; }
        gfx::View view = gfx::buildView(req, m_ctx.bus, video);
        if (!view.error.empty()) { m_output(view.error + "\n"); return; }
        const gfx::FormatInfo& fi = gfx::info(view.format);

        std::ostringstream hdr;
        hdr << fi.label << " at $" << std::hex << std::uppercase << view.start << std::dec << ", "
            << view.sheet.count << " item" << (view.sheet.count == 1 ? "" : "s") << ", stride " << view.sheet.stride;
        if (req.videoView) hdr << ", video chip view";
        m_output(hdr.str() + "\n");

        if (!file.empty()) {
            std::vector<uint8_t> rgba = IVideoOutput::toRgbaBytes(view.sheet.argb.data(), view.sheet.argb.size());
            if (stbi_write_png(file.c_str(), view.sheet.width, view.sheet.height, 4, rgba.data(), view.sheet.width * 4))
                m_output("Saved " + std::to_string(view.sheet.width) + "x" + std::to_string(view.sheet.height) + " image to " + file + "\n");
            else
                m_output("Failed to write " + file + "\n");
            return;
        }
        // Terminal: ASCII art, at most 16 items
        IBus* bus = m_ctx.bus;
        gfx::ReadFn read = req.videoView ? gfx::ReadFn([video](uint32_t a) { return video->peekVideo(a); })
                                         : gfx::ReadFn([bus](uint32_t a) { return bus->peek8(a); });
        int rows = view.sheet.cellH != fi.height ? view.sheet.cellH : 0;
        int shown = std::min(view.sheet.count, 16);
        for (int i = 0; i < shown; ++i) {
            std::ostringstream os;
            os << "#" << i << " $" << std::hex << std::uppercase << gfx::itemAddress(view.sheet, i) << "\n";
            m_output(os.str() + gfx::asciiArt(view.format, read, gfx::itemAddress(view.sheet, i), req.swapNibbles, rows));
        }
        if (view.sheet.count > shown)
            m_output("(" + std::to_string(view.sheet.count - shown) + " more; give a .png file to see them all)\n");
    } else if (cmd == "screenshot") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::string filename;
        if (ss >> filename) {
            IVideoOutput* video = nullptr;
            if (m_ctx.machine->ioRegistry) {
                std::vector<IOHandler*> handlers;
                m_ctx.machine->ioRegistry->enumerate(handlers);
                for (auto* handler : handlers) {
                    video = dynamic_cast<IVideoOutput*>(handler);
                    if (video) break;
                }
            }
            if (video) {
                if (video->exportPng(filename)) {
                    m_output("Screenshot saved to " + filename + "\n");
                } else {
                    m_output("Failed to save screenshot to " + filename + "\n");
                }
            } else {
                m_output("No video output device found for this machine.\n");
            }
        } else {
            m_output("Syntax: screenshot <filename.png>\n");
        }
    } else if (cmd == "setpc") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }
        std::string expr;
        if (ss >> expr) {
            uint32_t addr;
            if (parseAddr(expr, addr)) {
                m_ctx.cpu->setPc(addr);
                showRegisters();
            } else {
                m_output("Error: Invalid address '" + expr + "'\n");
            }
        } else {
            m_output("Syntax: setpc <address>\n");
        }
    } else if (cmd == "cpu") {
        // `cpu`: list the machine's CPUs; `cpu <n|name>`: show that one in
        // regs, disasm and m (the C128's 8502 and Z80)
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        auto& cpus = m_ctx.machine->cpus;
        std::string which;
        if (!(ss >> which)) {
            for (size_t i = 0; i < cpus.size(); ++i) {
                m_output(std::string(cpus[i].cpu == m_ctx.cpu ? "* " : "  ") + std::to_string(i) + " " +
                         cpus[i].slotName + " (" + cpus[i].cpu->variantName() + ")" +
                         (cpus[i].active ? " running" : "") + "\n");
            }
            return;
        }
        int pick = -1;
        for (size_t i = 0; i < cpus.size(); ++i)
            if (cpus[i].slotName == which || std::to_string(i) == which) pick = (int)i;
        if (pick < 0) { m_output("No CPU '" + which + "'.\n"); return; }
        MachineSwitchLock switchLock(m_ctx);   // the GDB and monitor servers wait (#453)
        m_ctx.cpu = cpus[(size_t)pick].cpu;
        m_ctx.bus = m_ctx.cpu->getDataBus() ? m_ctx.cpu->getDataBus() : m_ctx.machine->buses[0].bus;
        if (m_ctx.disasm) { delete m_ctx.disasm; m_ctx.disasm = nullptr; }
        m_ctx.disasm = ToolchainRegistry::instance().createDisassembler(m_ctx.cpu->isaName());
        if (m_ctx.disasm && m_ctx.dbg) m_ctx.disasm->setSymbolTable(&m_ctx.dbg->symbols());
        m_output("CPU " + std::to_string(pick) + ": " + cpus[(size_t)pick].slotName + " (" + m_ctx.cpu->variantName() + ")\n");
        showRegisters();
    } else if (cmd == "regs") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }
        showRegisters();
    } else if (cmd == "m") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        std::string expr;
        uint32_t addr = 0;
        if (ss >> expr) {
            // Handle DEVICE.? — list all derived values for a device
            auto dotPos = expr.find('.');
            if (dotPos != std::string::npos && expr.substr(dotPos + 1) == "?" && m_ctx.machine && m_ctx.machine->ioRegistry) {
                std::string devPart = expr.substr(0, dotPos);
                std::transform(devPart.begin(), devPart.end(), devPart.begin(), ::toupper);
                std::vector<IOHandler*> handlers;
                m_ctx.machine->ioRegistry->enumerate(handlers);
                bool found = false;
                for (auto* h : handlers) {
                    std::string hn = h->name();
                    std::string hnUpper = hn;
                    std::transform(hnUpper.begin(), hnUpper.end(), hnUpper.begin(), ::toupper);
                    bool match = (hnUpper == devPart);
                    if (!match) {
                        for (auto& alias : h->deviceAliases()) {
                            std::string au = alias;
                            std::transform(au.begin(), au.end(), au.begin(), ::toupper);
                            if (au == devPart) { match = true; break; }
                        }
                    }
                    if (match) {
                        found = true;
                        auto vals = h->getDerivedValues();
                        if (vals.empty()) {
                            m_output(hn + ": no derived values defined.\n");
                        } else {
                            m_output(hn + " derived values:\n");
                            for (auto& [name, val] : vals) {
                                m_output("  " + hn + "." + name + " = $" + toHex(val, addrWidth()) + "\n");
                            }
                        }
                        // Also show registers from DeviceInfo
                        DeviceInfo info;
                        h->getDeviceInfo(info);
                        if (!info.registers.empty()) {
                            m_output(hn + " registers:\n");
                            for (auto& r : info.registers) {
                                m_output("  $" + toHex(info.baseAddr + r.offset, 4) + " " + r.name +
                                         " = $" + toHex(r.value, 2) + "  " + r.description + "\n");
                            }
                        }
                        break;
                    }
                }
                if (!found) {
                    m_output("Unknown device '" + devPart + "'. Available:\n");
                    for (auto* h : handlers) m_output("  " + std::string(h->name()) + "\n");
                }
            } else if (parseAddr(expr, addr)) {
                uint32_t len = 64;
                if (ss >> expr) {
                    uint32_t l;
                    if (parseAddr(expr, l)) len = l;
                }
                dumpMemory(addr, len);
            } else {
                m_output("Error: Invalid address '" + expr + "'\n");
            }
        }
    } else if (cmd == "f") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        std::string addrExpr, valExpr, lenExpr;
        if (ss >> addrExpr >> valExpr) {
            uint32_t addr, val;
            if (parseAddr(addrExpr, addr) && parseAddr(valExpr, val)) {
                uint32_t len = 1;
                if (ss >> lenExpr) {
                    uint32_t l;
                    if (parseAddr(lenExpr, l)) len = l;
                }
                for (uint32_t i = 0; i < len; ++i) m_ctx.bus->write8(addr + i, (uint8_t)val);
            } else {
                m_output("Error: Invalid address or value expression.\n");
            }
        }
    } else if (cmd == "copy") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        std::string srcExpr, dstExpr, lenExpr;
        if (ss >> srcExpr >> dstExpr >> lenExpr) {
            uint32_t src, dst, len;
            if (parseAddr(srcExpr, src) && parseAddr(dstExpr, dst) && parseAddr(lenExpr, len)) {
                std::vector<uint8_t> tmp(len);
                for (uint32_t i = 0; i < len; ++i) tmp[i] = m_ctx.bus->peek8(src + i);
                for (uint32_t i = 0; i < len; ++i) m_ctx.bus->write8(dst + i, tmp[i]);
            } else {
                m_output("Error: Invalid expression in copy command.\n");
            }
        }
    } else if (cmd == "swap") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        std::string a1Expr, a2Expr, lenExpr;
        if (ss >> a1Expr >> a2Expr >> lenExpr) {
            uint32_t addr1, addr2, len;
            if (parseAddr(a1Expr, addr1) && parseAddr(a2Expr, addr2) && parseAddr(lenExpr, len)) {
                std::vector<uint8_t> tmp(len);
                for (uint32_t i = 0; i < len; ++i) {
                    uint8_t v1 = m_ctx.bus->read8(addr1 + i);
                    uint8_t v2 = m_ctx.bus->read8(addr2 + i);
                    tmp[i] = v1;
                    m_ctx.bus->write8(addr1 + i, v2);
                }
                for (uint32_t i = 0; i < len; ++i) m_ctx.bus->write8(addr2 + i, tmp[i]);
                m_output("Swapped.\n");
            } else {
                m_output("Error: Invalid expression in swap command.\n");
            }
        } else {
            m_output("Syntax: swap <addr1> <addr2> <len>\n");
        }
    } else if (cmd == "search") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        uint32_t mask = m_ctx.bus->config().addrMask;
        std::string patternStr;
        std::vector<uint8_t> pattern;
        while (ss >> patternStr) {
            try {
                pattern.push_back((uint8_t)std::stoul(patternStr, nullptr, 16));
            } catch (...) {}
        }
        if (pattern.empty()) {
            m_output("Syntax: search <hex1> [hex2] ...\n");
            return;
        }
        m_lastSearchPattern = pattern;
        m_lastSearchFoundAddr = 0xFFFFFFFF;
        for (uint32_t i = 0; i + pattern.size() <= mask + 1; ++i) {
            bool match = true;
            for (size_t j = 0; j < pattern.size(); ++j) {
                if (m_ctx.bus->peek8((i + j) & mask) != pattern[j]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                m_output("Found at $" + toHex(i, addrWidth()) + "\n");
                if (m_lastSearchFoundAddr == 0xFFFFFFFF) m_lastSearchFoundAddr = i;
            }
        }
        if (m_lastSearchFoundAddr == 0xFFFFFFFF) m_output("Pattern not found.\n");
    } else if (cmd == "searcha") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        uint32_t mask = m_ctx.bus->config().addrMask;
        std::string pattern;
        std::getline(ss, pattern);
        if (!pattern.empty() && pattern[0] == ' ') pattern = pattern.substr(1);
        if (pattern.empty()) {
            m_output("Syntax: searcha <ascii_string>\n");
            return;
        }
        m_lastSearchPattern.assign(pattern.begin(), pattern.end());
        m_lastSearchFoundAddr = 0xFFFFFFFF;
        for (uint32_t i = 0; i + pattern.size() <= mask + 1; ++i) {
            bool match = true;
            for (size_t j = 0; j < pattern.size(); ++j) {
                if (m_ctx.bus->peek8((i + j) & mask) != (uint8_t)pattern[j]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                m_output("Found at $" + toHex(i, addrWidth()) + "\n");
                if (m_lastSearchFoundAddr == 0xFFFFFFFF) m_lastSearchFoundAddr = i;
            }
        }
        if (m_lastSearchFoundAddr == 0xFFFFFFFF) m_output("Pattern not found.\n");
    } else if (cmd == "findnext") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        if (m_lastSearchPattern.empty()) { m_output("No previous search.\n"); return; }
        uint32_t mask = m_ctx.bus->config().addrMask;
        uint32_t start = (m_lastSearchFoundAddr == 0xFFFFFFFF) ? 0 : (m_lastSearchFoundAddr + 1) & mask;
        for (uint32_t i = 0; i <= mask; ++i) {
            uint32_t curr = (start + i) & mask;
            if (curr + m_lastSearchPattern.size() > mask + 1) continue;
            bool match = true;
            for (size_t j = 0; j < m_lastSearchPattern.size(); ++j) {
                if (m_ctx.bus->peek8((curr + j) & mask) != m_lastSearchPattern[j]) {
                    match = false; break;
                }
            }
            if (match) {
                m_lastSearchFoundAddr = curr;
                m_output("Found at $" + toHex(curr, addrWidth()) + "\n");
                break;
            }
            if (i == mask) m_output("No further occurrences found.\n");
        }
    } else if (cmd == "findprior") {
        if (!m_ctx.bus) { m_output("No machine created.\n"); return; }
        if (m_lastSearchPattern.empty()) { m_output("No previous search.\n"); return; }
        uint32_t mask = m_ctx.bus->config().addrMask;
        uint32_t start = (m_lastSearchFoundAddr == 0xFFFFFFFF) ? mask : (m_lastSearchFoundAddr - 1) & mask;
        bool found = false;
        for (uint32_t i = 0; i <= mask; ++i) {
            uint32_t curr = (start - i) & mask;
            if (curr + m_lastSearchPattern.size() > mask + 1) continue;
            bool match = true;
            for (size_t j = 0; j < m_lastSearchPattern.size(); ++j) {
                if (m_ctx.bus->peek8((curr + j) & mask) != m_lastSearchPattern[j]) {
                    match = false; break;
                }
            }
            if (match) {
                m_lastSearchFoundAddr = curr;
                m_output("Found at $" + toHex(curr, addrWidth()) + "\n");
                found = true;
                break;
            }
        }
        if (!found) m_output("No prior occurrences found.\n");
    } else if (cmd == "disasm") {
        if (!m_ctx.cpu || !m_ctx.disasm) { m_output("No machine created.\n"); return; }
        std::string expr;
        uint32_t addr = m_ctx.cpu->pc();
        int n = 10;
        bool isLogical = false;  // Track if address is 16-bit logical (needs MAP translation)
        if (ss >> expr) {
            if (parseAddr(expr, addr)) {
                // Detect if this is a 16-bit logical address (no bank prefix like 0F000)
                // Addresses with more than 4 hex digits include a bank prefix, so use as-is
                // Addresses with 4 or fewer hex digits are logical addresses that need MAP translation
                std::string addrStr = expr;
                // Remove $ prefix if present
                if (!addrStr.empty() && addrStr[0] == '$') addrStr = addrStr.substr(1);
                // If address is 4 hex digits or less, it's a logical address
                isLogical = (addrStr.length() <= 4);
                if (ss >> n) {}
            } else {
                m_output("Error: Invalid address '" + expr + "'\n");
                return;
            }
        }

        // Apply MAP translation if this is a logical address (MEGA65 only)
        uint32_t displayAddr = addr;
        uint32_t logicalAddr = addr;  // Keep original logical address for display
        if (isLogical && m_ctx.cpu && m_ctx.cpu->getMapMmu()) {
            // Translate logical address through MAP to get physical address
            auto mapMmu = m_ctx.cpu->getMapMmu();
            displayAddr = mapMmu->resolvePhysical((uint16_t)addr);
        }

        for (int i = 0; i < n; ++i) {
            char buf[64];
            std::stringstream res;
            // Display logical address if that's what was requested
            uint32_t showAddr = isLogical ? (logicalAddr & 0xFFFF) : displayAddr;
            res << std::hex << std::uppercase << std::setfill('0') << std::setw(4) << showAddr << ": ";
            int bytes = m_ctx.disasm->disasmOne(m_ctx.bus, displayAddr, buf, sizeof(buf));
            res << buf << "\n";
            m_output(res.str());
            displayAddr += bytes;
            logicalAddr += bytes;
        }
    } else if (cmd == "asm") {
        if (!m_ctx.cpu || !m_ctx.assem) { m_output("No machine created.\n"); return; }
        std::string expr;
        if (ss >> expr) {
            if (expr == "file") {
                // File-based assembly: asm file <path> [loadAddr]
                std::string path;
                if (!(ss >> path)) { m_output("Syntax: asm file <path> [loadAddr]\n"); return; }
                std::string outputPath = path + ".prg";
                AssemblerResult res = m_ctx.assem->assemble(path, outputPath);
                if (res.success) {
                    // Load the .prg into memory
                    uint32_t loadAddr = m_asmAddr;
                    std::string addrStr;
                    if (ss >> addrStr) parseAddr(addrStr, loadAddr);

                    FILE* f = fopen(res.outputPath.c_str(), "rb");
                    if (f) {
                        // .prg format: first 2 bytes = load address (little-endian)
                        uint8_t lo = 0, hi = 0;
                        if (fread(&lo, 1, 1, f) == 1 && fread(&hi, 1, 1, f) == 1) {
                            loadAddr = (uint16_t)lo | ((uint16_t)hi << 8);
                        }
                        int count = 0;
                        uint8_t byte;
                        while (fread(&byte, 1, 1, f) == 1) {
                            m_ctx.bus->write8(loadAddr + count, byte);
                            count++;
                        }
                        fclose(f);
                        std::stringstream msg;
                        msg << "Assembled " << count << " bytes, loaded at $"
                            << std::hex << std::uppercase << std::setfill('0')
                            << std::setw(4) << loadAddr << "\n";
                        m_output(msg.str());
                    } else {
                        m_output("Assembly succeeded but could not read output: " + res.outputPath + "\n");
                    }
                } else {
                    m_output("Assembly failed: " + res.errorMessage + "\n");
                }
            } else {
                uint32_t addr;
                if (parseAddr(expr, addr)) {
                    m_asmAddr = addr;
                    m_asmMode = true;
                } else {
                    m_output("Error: Invalid address '" + expr + "'\n");
                    return;
                }
            }
        } else {
            m_output("Syntax: asm <address> | asm file <path>\n");
        }
    } else if (cmd == "config") {
        std::string subcmd;
        if (ss >> subcmd) {
            if (subcmd == "assembler") {
                std::string name;
                if (ss >> name) {
                    m_ctx.assemblerOverride = name;
                    // Re-resolve assembler with the new override
                    if (m_ctx.cpu && m_ctx.machine) {
                        if (m_ctx.assem) { delete m_ctx.assem; m_ctx.assem = nullptr; }
                        m_ctx.assem = resolveAssembler(m_ctx.cpu->isaName(), m_ctx.machine->preferredAssembler, m_ctx.assemblerOverride);
                    }
                    m_output("Assembler override set to: " + name + "\n");
                } else {
                    // Show current assembler and available list
                    std::string current = m_ctx.assemblerOverride.empty()
                        ? (m_ctx.machine && !m_ctx.machine->preferredAssembler.empty()
                            ? m_ctx.machine->preferredAssembler
                            : "default")
                        : m_ctx.assemblerOverride;
                    m_output("Current assembler: " + current + "\n");
                    auto names = ToolchainRegistry::instance().getAssemblerNames();
                    if (!names.empty()) {
                        m_output("Available: ");
                        for (size_t i = 0; i < names.size(); ++i) {
                            if (i > 0) m_output(", ");
                            m_output(names[i]);
                        }
                        m_output("\n");
                    }
                }
            } else {
                m_output("Unknown config: " + subcmd + "\n");
            }
        } else {
            m_output("Usage: config <assembler> [name]\n");
        }
    } else if (cmd == "type") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::string text;
        std::getline(ss, text);
        if (!text.empty() && text[0] == ' ') text = text.substr(1);
        
        IKeyboardMatrix* kbd = nullptr;
        if (m_ctx.machine->ioRegistry) {
            std::vector<IOHandler*> handlers;
            m_ctx.machine->ioRegistry->enumerate(handlers);
            for (auto* h : handlers) {
                if ((kbd = dynamic_cast<IKeyboardMatrix*>(h))) break;
            }
        }
        
        if (kbd) {
            kbd->enqueueText(text);
            m_output("Enqueued text for typing.\n");
        } else {
            m_output("No keyboard device found in this machine.\n");
        }
    } else if (cmd == "key") {
        if (!m_ctx.machine || !m_ctx.machine->onKey) { m_output("No machine with keyboard created.\n"); return; }
        std::string keyName;
        if (std::string state; ss >> keyName >> state) {
            bool down = (state == "down" || state == "1");
            if (!m_ctx.machine->onKey(keyName, down)) {
                m_output("Unknown key: " + keyName + "\n");
            }
        } else {
            m_output("Syntax: key <name> <down|up|1|0>\n");
        }
    } else if (cmd == "joy") {
        // joy <port> [button ...]: hold exactly these buttons (none = release all)
        if (!m_ctx.machine || (!m_ctx.machine->onGamepad && !m_ctx.machine->onJoystick)) {
            m_output("This machine has no joystick or gamepad input.\n"); return;
        }
        int port;
        if (!(ss >> port)) {
            m_output("Syntax: joy <port> [up down left right fire a b x y l r select start]\n"); return;
        }
        using M = MachineDescriptor;
        static const std::map<std::string, uint32_t> names = {
            {"up", M::PAD_UP}, {"down", M::PAD_DOWN}, {"left", M::PAD_LEFT}, {"right", M::PAD_RIGHT},
            {"fire", M::PAD_B}, {"a", M::PAD_A}, {"b", M::PAD_B}, {"x", M::PAD_X}, {"y", M::PAD_Y},
            {"l", M::PAD_L}, {"r", M::PAD_R}, {"select", M::PAD_SELECT}, {"start", M::PAD_START},
        };
        uint32_t held = 0;
        for (std::string b; ss >> b;) {
            std::transform(b.begin(), b.end(), b.begin(), ::tolower);
            auto it = names.find(b);
            if (it == names.end()) { m_output("Unknown button: " + b + "\n"); return; }
            held |= it->second;
        }
        if (m_ctx.machine->onGamepad) {
            if (!m_ctx.machine->onGamepad(port, held)) m_output("No gamepad port " + std::to_string(port) + "\n");
        } else {
            // CBM joystick: 5 bits, active low
            if (held & ~(M::PAD_UP | M::PAD_DOWN | M::PAD_LEFT | M::PAD_RIGHT | M::PAD_B)) {
                m_output("This machine's joystick has only up, down, left, right and fire.\n"); return;
            }
            if (port < 0 || port >= m_ctx.machine->joystickPorts) {
                m_output("No joystick port " + std::to_string(port) + "\n"); return;
            }
            m_ctx.machine->onJoystick(port, M::cbmJoystickBits(held));
        }
    } else if (cmd == "mouse") {
        // mouse <dx> <dy> [buttons] [wheel]: move, and hold these buttons (bit 0 left, 1 right, 2 middle)
        if (!m_ctx.machine || !m_ctx.machine->onMouse) { m_output("This machine has no mouse.\n"); return; }
        int dx, dy, buttons = 0, wheel = 0;
        if (!(ss >> dx >> dy)) { m_output("Syntax: mouse <dx> <dy> [buttons] [wheel]\n"); return; }
        ss >> buttons >> wheel;
        m_ctx.machine->onMouse(dx, dy, (uint8_t)buttons, wheel);
    } else if (cmd.size() > 5 && cmd.substr(cmd.size() - 5) == ".info") {
        std::string deviceName = cmd.substr(0, cmd.size() - 5);
        if (m_ctx.machine && m_ctx.machine->ioRegistry) {
            IOHandler* handler = m_ctx.machine->ioRegistry->findHandler(deviceName);
            if (!handler) {
                std::vector<IOHandler*> handlers;
                m_ctx.machine->ioRegistry->enumerate(handlers);
                for (auto* h : handlers) {
                    std::string hname = h->name();
                    std::string target = deviceName;
                    std::transform(hname.begin(), hname.end(), hname.begin(), ::tolower);
                    std::transform(target.begin(), target.end(), target.begin(), ::tolower);
                    if (hname == target || hname.find(target) != std::string::npos) {
                        handler = h;
                        break;
                    }
                }
            }
            if (handler) {
                DeviceInfo info;
                handler->getDeviceInfo(info);
                m_output("Device: " + info.name + "\n");
                m_output("Base Address: $" + toHex(info.baseAddr) + "\n");
                m_output("Address Mask: $" + toHex(info.addrMask) + "\n");
                if (!info.dependencies.empty()) {
                    m_output("\nDependencies:\n");
                    for (const auto& d : info.dependencies) m_output("  " + d.first + ": " + d.second + "\n");
                }
                if (!info.state.empty()) {
                    m_output("\nInternal State:\n");
                    for (const auto& s : info.state) m_output("  " + s.first + ": " + s.second + "\n");
                }
                if (!info.switches.empty()) {
                    m_output("\nSwitches:\n");
                    for (const auto& sw : info.switches)
                        m_output("  " + sw.key + ": " + (sw.on ? "on" : "off") + "  (" + sw.label + ")\n");
                }
                if (!info.registers.empty()) {
                    m_output("\nRegisters:\n");
                    for (size_t i = 0; i < info.registers.size(); ++i) {
                        const auto& r = info.registers[i];
                        m_output("  " + r.name + " ($" + toHex(r.offset, 2) + "): $" + toHex(r.value, 2));
                        if (!r.description.empty()) m_output(" (" + r.description + ")");
                        m_output("  ");
                        if ((i + 1) % 3 == 0) m_output("\n");
                    }
                    if (info.registers.size() % 3 != 0) m_output("\n");
                }
                return;
            } else {
                m_output("Device '" + deviceName + "' not found.\n");
            }
        } else {
            m_output("No machine or I/O registry available.\n");
        }
    } else if (cmd == "regwrite") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }
        std::string regName, valExpr;
        if (ss >> regName >> valExpr) {
            uint32_t val;
            if (ExpressionEvaluator::evaluate(valExpr, m_ctx.dbg, val)) {
                int idx = m_ctx.cpu->regIndexByName(regName.c_str());
                if (idx >= 0) {
                    m_ctx.cpu->regWrite(idx, val);
                    showRegisters();
                } else {
                    m_output("Error: Unknown register '" + regName + "'\n");
                }
            } else {
                m_output("Error: Invalid expression '" + valExpr + "'\n");
            }
        } else {
            m_output("Syntax: regwrite <name> <value>\n");
        }
    } else if (cmd == "trace") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string sub;
        if (ss >> sub) {
            if (sub == "dump") {
                int n = 16;
                std::string nStr;
                if (ss >> nStr) { try { n = std::stoi(nStr); } catch (...) {} }
                auto& buf = m_ctx.dbg->trace();
                if (buf.size() == 0) { m_output("Trace buffer empty.\n"); return; }

                // Collect entries matching filter, most recent first
                std::vector<size_t> indices;
                for (size_t i = buf.size(); i > 0 && (int)indices.size() < n; --i) {
                    size_t idx = i - 1;
                    const auto& e = buf.at(idx);
                    if (m_traceFilter == "calls") {
                        auto& m = e.mnemonic;
                        if (m.find("JSR") == std::string::npos && m.find("RTS") == std::string::npos &&
                            m.find("RTI") == std::string::npos && m.find("BSR") == std::string::npos)
                            continue;
                    } else if (m_traceFilter == "io") {
                        // Show only instructions that access I/O ($D000-$DFFF)
                        bool hasIo = false;
                        for (auto& mw : e.memWrites) {
                            if (mw.addr >= 0xD000 && mw.addr <= 0xDFFF) { hasIo = true; break; }
                        }
                        if (!hasIo) continue;
                    }
                    indices.push_back(idx);
                }
                std::reverse(indices.begin(), indices.end());

                if (indices.empty()) { m_output("No matching entries (filter: " + m_traceFilter + ").\n"); return; }
                for (size_t idx : indices) {
                    const auto& e = buf.at(idx);
                    std::ostringstream os;
                    os << "$" << toHex(e.addr, addrWidth()) << ": " << e.mnemonic;
                    if (!e.regs.empty()) {
                        os << "  [";
                        bool first = true;
                        for (auto& [rn, rv] : e.regs) {
                            if (!first) os << " ";
                            os << rn << "=$" << toHex(rv, 2);
                            first = false;
                        }
                        os << "]";
                    }
                    os << "\n";
                    m_output(os.str());
                }
            } else if (sub == "clear") {
                m_ctx.dbg->trace().clear();
                m_output("Trace buffer cleared.\n");
            } else if (sub == "filter") {
                std::string filter;
                if (ss >> filter) {
                    if (filter == "all" || filter == "calls" || filter == "io") {
                        m_traceFilter = filter;
                        m_output("Trace filter set to: " + filter + "\n");
                    } else {
                        m_output("Invalid filter. Valid: all, calls, io\n");
                    }
                } else {
                    m_output("Current trace filter: " + m_traceFilter + "\n");
                }
            } else if (sub == "size") {
                auto& buf = m_ctx.dbg->trace();
                m_output("Trace buffer: " + std::to_string(buf.size()) + "/" +
                         std::to_string(buf.capacity()) + " entries (filter: " + m_traceFilter + ")\n");
            } else {
                m_output("Syntax: trace <dump [n]|clear|filter [mode]|size>\n");
            }
        } else {
            m_output("Syntax: trace <dump [n]|clear|filter [mode]|size>\n");
        }
    } else if (cmd == "snapshot") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string sub;
        if (ss >> sub) {
            if (sub == "save") {
                std::string name;
                if (ss >> name) {
                    int idx = m_ctx.dbg->saveSnapshot(name);
                    m_output("Snapshot " + std::to_string(idx) + " '" + name + "' saved.\n");
                } else {
                    m_output("Syntax: snapshot save <name>\n");
                }
            } else if (sub == "list") {
                const auto& snaps = m_ctx.dbg->snapshots();
                if (snaps.empty()) { m_output("No snapshots.\n"); return; }
                for (size_t i = 0; i < snaps.size(); ++i) {
                    m_output("  " + std::to_string(i) + ": " + snaps[i].label + "\n");
                }
            } else if (sub == "diff") {
                int i1, i2;
                if (ss >> i1 >> i2) {
                    auto diffs = m_ctx.dbg->diffSnapshots(i1, i2);
                    if (diffs.empty()) {
                        m_output("Snapshots are identical.\n");
                    } else {
                        m_output("Memory diff: " + std::to_string(diffs.size()) + " bytes differ:\n");
                        int shown = 0;
                        for (uint32_t a : diffs) {
                            if (++shown > 32) { m_output("  ... (" + std::to_string(diffs.size() - 32) + " more)\n"); break; }
                            m_output("  $" + toHex(a, addrWidth()) + "\n");
                        }
                    }
                } else {
                    m_output("Syntax: snapshot diff <index1> <index2>\n");
                }
            } else if (sub == "delete") {
                std::string arg;
                if (ss >> arg) {
                    if (arg == "*") {
                        int count = m_ctx.dbg->snapshots().size();
                        m_ctx.dbg->clearSnapshots();
                        m_output("Deleted " + std::to_string(count) + " snapshot(s).\n");
                    } else {
                        int idx = std::stoi(arg);
                        if (m_ctx.dbg->deleteSnapshot(idx)) {
                            m_output("Deleted snapshot " + std::to_string(idx) + ".\n");
                        } else {
                            m_output("Error: Invalid snapshot index.\n");
                        }
                    }
                } else {
                    m_output("Syntax: snapshot delete <index|*>\n");
                }
            } else {
                m_output("Syntax: snapshot <save|list|diff|delete> ...\n");
            }
        } else {
            m_output("Syntax: snapshot <save|list|diff|delete> ...\n");
        }
    } else if (cmd == "analyze") {
        if (!m_ctx.cpu || !m_ctx.bus || !m_ctx.disasm) {
            m_output("No machine or disassembler available.\n"); return;
        }
        std::string sub;
        if (ss >> sub && sub == "routine") {
            std::string expr;
            if (ss >> expr) {
                uint32_t entryAddr;
                if (!ExpressionEvaluator::evaluate(expr, m_ctx.dbg, entryAddr)) {
                    m_output("Error: Invalid address expression.\n"); return;
                }
                int maxInsns = 200;
                std::string maxStr;
                if (ss >> maxStr) { try { maxInsns = std::stoi(maxStr); } catch (...) {} }
                if (maxInsns > 5000) maxInsns = 5000;

                uint32_t addrMask = m_ctx.bus->config().addrMask;
                SymbolTable* symTab = m_ctx.dbg ? &m_ctx.dbg->symbols() : nullptr;

                std::set<uint32_t> visited;
                struct QueueItem { uint32_t pc; int depth; };
                std::vector<QueueItem> queue;
                queue.push_back({entryAddr, 0});

                struct CallInfo { uint32_t target; uint32_t from; };
                struct LoopInfo { uint32_t branchAddr; uint32_t target; };

                std::vector<CallInfo> calls;
                std::vector<LoopInfo> loops;
                std::vector<uint32_t> exits;
                int totalInsns = 0;
                uint32_t minAddr = entryAddr, maxAddr = entryAddr;
                int branchCount = 0;

                while (!queue.empty() && totalInsns < maxInsns) {
                    auto item = queue.back(); queue.pop_back();
                    uint32_t pc = item.pc;

                    while (totalInsns < maxInsns) {
                        if (visited.count(pc)) break;
                        visited.insert(pc);

                        DisasmEntry entry;
                        int bytes = m_ctx.disasm->disasmEntry(m_ctx.bus, pc, entry);
                        if (bytes <= 0) break;
                        ++totalInsns;
                        if (pc < minAddr) minAddr = pc;
                        if (pc + bytes - 1 > maxAddr) maxAddr = pc + bytes - 1;

                        if (entry.isReturn) { exits.push_back(pc); break; }
                        else if (entry.isCall) {
                            calls.push_back({entry.targetAddr & addrMask, pc});
                            pc = (pc + bytes) & addrMask;
                        } else if (entry.isBranch) {
                            ++branchCount;
                            uint32_t target = entry.targetAddr & addrMask;
                            if (target <= pc) loops.push_back({pc, target});
                            if (!visited.count(target)) queue.push_back({target, 0});
                            pc = (pc + bytes) & addrMask;
                        } else if (m_ctx.bus->peek8(pc) == 0x4C) {
                            pc = entry.targetAddr & addrMask;
                        } else if (m_ctx.bus->peek8(pc) == 0x6C || m_ctx.bus->peek8(pc) == 0x00) {
                            exits.push_back(pc); break;
                        } else {
                            pc = (pc + bytes) & addrMask;
                        }
                    }
                }

                std::ostringstream os;
                os << "=== Routine at $" << toHex(entryAddr, addrWidth());
                if (symTab) { auto l = symTab->getLabel(entryAddr); if (!l.empty()) os << " (" << l << ")"; }
                os << " ===\n";
                os << "Size: " << (maxAddr - minAddr + 1) << " bytes ($"
                   << toHex(minAddr, addrWidth()) << "-$" << toHex(maxAddr, addrWidth())
                   << "), " << totalInsns << " instructions\n";
                if (totalInsns >= maxInsns) os << "NOTE: Truncated at " << maxInsns << " instructions\n";

                if (!calls.empty()) {
                    os << "\nCalls (" << calls.size() << "):\n";
                    std::map<uint32_t, int> cc;
                    for (auto& c : calls) cc[c.target]++;
                    for (auto& [t, n] : cc) {
                        os << "  JSR $" << toHex(t, addrWidth());
                        if (symTab) { auto l = symTab->getLabel(t); if (!l.empty()) os << " (" << l << ")"; }
                        if (n > 1) os << " x" << n;
                        os << "\n";
                    }
                }
                if (!loops.empty()) {
                    os << "\nLoops (" << loops.size() << "):\n";
                    for (auto& l : loops)
                        os << "  $" << toHex(l.target, addrWidth()) << "-$" << toHex(l.branchAddr, addrWidth()) << "\n";
                }
                if (!exits.empty()) {
                    os << "\nExits: ";
                    for (size_t i = 0; i < exits.size(); ++i) {
                        if (i) os << ", ";
                        uint8_t op = m_ctx.bus->peek8(exits[i]);
                        os << (op == 0x60 ? "RTS" : op == 0x40 ? "RTI" : "BRK") << " at $" << toHex(exits[i], addrWidth());
                    }
                    os << "\n";
                }
                m_output(os.str());
            } else {
                m_output("Syntax: analyze routine <addr> [max_instructions]\n");
            }
        }
    } else if (cmd == "sid") {
        if (!m_ctx.cpu || !m_ctx.bus) { m_output("No machine created.\n"); return; }
        std::string sub;
        ss >> sub;
        const char* sidSyntax =
            "Syntax: sid load <path> [subtune]\n"
            "        sid voices [chip]\n"
            "        sid scope <file.png|file.gif> [frames N] [ms N] [timebase N] [free] [chip N] [width N] [height N]\n";
        if (sub == "voices" || sub == "scope") {
            std::vector<scope::ChipRef> chips = scope::listChips(m_ctx.machine);
            if (chips.empty()) { m_output("This machine has no sound chip with a scope.\n"); return; }
            std::string path;
            if (sub == "scope" && !(ss >> path)) { m_output(sidSyntax); return; }
            bool isGif = false;
            if (sub == "scope" && !scope::snapshotPathOk(path, isGif)) { m_output("The file must end in .png or .gif.\n"); return; }

            // Options: "chip N" etc.; "sid voices 1" is short for chip 1
            int chipNo = 0, frames = 1, frameMs = 40;
            scope::RenderOptions opt;
            std::string key;
            while (ss >> key) {
                if (key == "free") { opt.triggered = false; continue; }
                int val = 0;
                bool bare = sub == "voices" && !key.empty() && std::isdigit((unsigned char)key[0]);
                if (bare) val = std::atoi(key.c_str());
                else {
                    std::string v;
                    if (!(ss >> v) || v.empty() || !std::isdigit((unsigned char)v[0])) {
                        m_output("Expected a number after '" + key + "'.\n" + sidSyntax); return;
                    }
                    val = std::atoi(v.c_str());
                }
                if (bare || key == "chip")   chipNo = val;
                else if (key == "frames")    frames = std::max(1, std::min(300, val));
                else if (key == "ms")        frameMs = std::max(5, std::min(1000, val));
                else if (key == "timebase")  opt.timebaseMs = std::max(1, std::min(80, val));
                else if (key == "width")     opt.width = std::max(160, std::min(1600, val));
                else if (key == "height")    opt.rowHeight = std::max(40, std::min(400, val));
                else { m_output("Unknown option '" + key + "'.\n" + sidSyntax); return; }
            }
            if (chipNo < 0 || chipNo >= (int)chips.size()) {
                m_output("Chip must be 0-" + std::to_string(chips.size() - 1) + ".\n"); return;
            }
            if (frames > 1 && !isGif) { m_output("Several frames need a .gif file.\n"); return; }
            const scope::ChipRef& chip = chips[chipNo];
            if (sub == "voices") {
                m_output(chip.insp->chipName(chip.chip) + "\n" + scope::voiceSummary(chip.insp, chip.chip));
                return;
            }
            if (m_ctx.dbg) m_ctx.dbg->resume();
            scope::Capture cap = scope::capture(chip, opt, frames, frameMs, [this]() {
                if (m_ctx.machine && m_ctx.machine->schedulerStep) m_ctx.machine->schedulerStep(*m_ctx.machine);
                else m_ctx.cpu->step();
                if (g_interrupted) return false;
                return !(m_ctx.dbg && m_ctx.dbg->isPaused());
            });
            if (g_interrupted) g_interrupted = 0;
            m_output(chip.insp->chipName(chip.chip) + "\n" + scope::voiceSummary(chip.insp, chip.chip));
            if (!cap.stopNote.empty()) m_output(cap.stopNote + "\n");
            std::string err, saved;
            if (scope::writeCapture(path, cap, err, saved)) m_output(saved + "\n");
            else m_output("Error: " + err + "\n");
        } else if (sub == "load") {
            std::string path;
            if (!(ss >> path)) { m_output("Syntax: sid load <path> [subtune]\n"); return; }
            int subtune = -1;
            std::string subStr;
            if (ss >> subStr) { try { subtune = std::stoi(subStr); } catch (...) {} }

            if (!m_ctx.machine || !m_ctx.bus || !m_ctx.cpu) { m_output("No machine created.\n"); return; }
            std::ifstream f(path, std::ios::binary);
            if (!f) { m_output("Error: Cannot open file: " + path + "\n"); return; }
            std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            psid::Info info;
            std::string err;
            std::string notes;
            if (!psid::start(raw, subtune, *m_ctx.machine, m_ctx.bus, m_ctx.cpu, info, notes, err)) {
                m_output(notes + "Error: " + err + "\n");
                return;
            }
            m_output(notes + psid::describe(info) + " ('recordaudio' captures it.)\n");
        } else {
            m_output(sidSyntax);
        }
    } else if (cmd == "map") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        // Find MapMmu bus in the machine descriptor
        IMapController* mapCtrl = nullptr;
        for (auto& b : m_ctx.machine->buses) {
            mapCtrl = dynamic_cast<IMapController*>(b.bus);
            if (mapCtrl) break;
        }
        if (!mapCtrl) { m_output("No MAP controller on this machine.\n"); return; }
        const MapState& ms = mapCtrl->getMapState();
        std::ostringstream os;
        os << "MAP State:\n  Enables: $" << toHex(ms.enables, 2) << "\n  Offsets: ";
        for (int i = 0; i < 8; ++i) {
            if (i) os << ", ";
            os << "$" << toHex(ms.offsets[i], 5);
        }
        os << "\n  MB Low: $" << toHex(ms.megabyteLow >> 20, 2)
           << "  MB High: $" << toHex(ms.megabyteHigh >> 20, 2) << "\n";
        m_output(os.str());
    } else if (cmd == "project") {
        handleProjectCommand(ss);
    } else if (cmd == "srcmap") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        auto& map = m_ctx.dbg->sourceMap();
        std::string sub;
        ss >> sub;
        if (sub == "load") {
            std::string mapPath, srcPath;
            if (!(ss >> mapPath)) { m_output("Syntax: srcmap load <ca45 source map> [source file]\n"); return; }
            if (!(ss >> srcPath)) {
                // Guess the source next to the map: same name, common assembly extensions
                std::filesystem::path base(mapPath);
                for (const char* ext : {".s", ".asm", ".s45", ".a65"}) {
                    auto cand = base; cand.replace_extension(ext);
                    if (std::filesystem::exists(cand)) { srcPath = cand.string(); break; }
                }
                if (srcPath.empty()) {
                    m_output("Could not guess the source file; use: srcmap load <map> <source file>\n");
                    return;
                }
            }
            std::vector<std::pair<std::string, uint32_t>> symbols;
            int n = map.loadCa45SourceMap(mapPath, srcPath, &symbols);
            if (n == 0) { m_output("No address mappings found in " + mapPath + "\n"); return; }
            for (const auto& [label, addr] : symbols) m_ctx.dbg->symbols().addSymbol(addr, label);
            m_output("Loaded " + std::to_string(n) + " source lines for " + SourceMap::normalizePath(srcPath)
                     + " and " + std::to_string(symbols.size()) + " symbols.\n");
        } else if (sub == "list") {
            auto files = map.getSourceFiles();
            if (files.empty()) { m_output("No source map loaded.\n"); return; }
            for (const auto& f : files) {
                auto range = map.getLineRange(f);
                m_output(f + "  (lines " + std::to_string(range.first) + "-" + std::to_string(range.second) + ")\n");
            }
        } else if (sub == "clear") {
            map.clear();
            m_output("Source map cleared.\n");
        } else {
            m_output("Syntax: srcmap load <map> [source] | srcmap list | srcmap clear\n");
        }
    } else if (cmd == "intercept" || cmd == "intercepts") {
        // Intercepts installed from the machine's configuration (machines/*.json)
        std::string sub;
        ss >> sub;
        if (sub == "types") {
            for (const auto& t : InterceptRegistry::instance().types()) m_output("  " + t + "\n");
            return;
        }
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        auto& m = *m_ctx.machine;
        if (sub.empty() || sub == "list") {
            if (m.intercepts.empty()) {
                m_output("No intercepts installed: the machine's configuration lists none (\"intercepts\").\n");
                return;
            }
            for (IIntercept* i : m.intercepts)
                m_output("  " + i->name() + " [" + i->type() + "] " + (i->enabled() ? "on " : "off") +
                         "  " + i->describe() + "\n");
            return;
        }
        std::string name;
        ss >> name;
        IIntercept* i = name.empty() ? nullptr : findIntercept(m, name);
        if (sub == "on" || sub == "off" || sub == "set") {
            if (!i) { m_output("No intercept '" + name + "' on this machine (try `intercept list`).\n"); return; }
            if (sub == "set") {
                std::string key, value;
                ss >> key;
                std::getline(ss, value);
                if (!value.empty() && value[0] == ' ') value = value.substr(1);
                if (key.empty()) { m_output("Syntax: intercept set <name> <setting> <value>\n"); return; }
                if (!i->setOption(key, value)) { m_output("'" + i->name() + "' has no setting '" + key + "'.\n"); return; }
            } else {
                i->setEnabled(sub == "on");
            }
            m_output("  " + i->name() + " [" + i->type() + "] " + (i->enabled() ? "on " : "off") + "  " + i->describe() + "\n");
            return;
        }
        m_output("Syntax: intercept [list] | intercept on|off <name> | intercept set <name> <setting> <value> | intercept types\n");
    } else if (cmd == "hle") {
        // Shortcut for the KERNAL file I/O intercept(s) of this machine
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::string sub, arg;
        ss >> sub;
        std::getline(ss, arg);
        if (!arg.empty() && arg[0] == ' ') arg = arg.substr(1);
        int n = 0;
        for (IIntercept* i : m_ctx.machine->intercepts) {
            if (i->type() != "cbm.kernal.fileio") continue;
            if (sub == "on" || sub == "off") i->setEnabled(sub == "on");
            else if (sub == "path" && !arg.empty()) i->setOption("path", arg);
            else if (!sub.empty()) { m_output("Usage: hle on|off|path <path>\n"); return; }
            m_output("  " + i->name() + " " + (i->enabled() ? "on " : "off") + "  " + i->describe() + "\n");
            n++;
        }
        if (!n) m_output("This machine has no KERNAL file I/O intercept (its configuration lists none).\n");
    } else if (cmd == "speed") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        auto& m = *m_ctx.machine;
        if (!machine_speed::controllable(m)) { m_output(machine_speed::describe(m) + "\n"); return; }
        std::string arg, error;
        double requested = 0;
        if (ss >> arg) {
            if (!machine_speed::apply(m, arg, error, &requested)) { m_output(error + "\n"); return; }
        }
        std::string out = machine_speed::describe(m);
        std::string note = machine_speed::pendingNote(m, requested);
        if (!note.empty()) out += "\n" + note;
        m_output(out + "\n");
    } else if (cmd == "warp") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        auto& m = *m_ctx.machine;
        if (!m.getWarp || !m.setWarp) { m_output("This machine has no CPU speed model.\n"); return; }
        std::string arg;
        if (ss >> arg) {
            if (arg == "on" || arg == "1") m.setWarp(true);
            else if (arg == "off" || arg == "0") m.setWarp(false);
            else { m_output("Syntax: warp [on|off]\n"); return; }
        }
        std::ostringstream os;
        os << "Warp: " << (m.getWarp() ? "on (devices advance one cycle per CPU cycle)"
                                        : "off (devices run at real time relative to the CPU)");
        if (m.cpuSpeedMHz) os << "\nCPU speed: " << m.cpuSpeedMHz() << " MHz";
        m_output(os.str() + "\n");
    } else if (cmd == "personality") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        if (!m_ctx.machine->ioRegistry) { m_output("No I/O registry.\n"); return; }
        std::string mode;
        if (ss >> mode) {
            // Write KEY register sequence for personality change
            uint8_t seq[2] = {0, 0};
            if (mode == "c64")       { seq[0] = 0x00; seq[1] = 0x00; }
            else if (mode == "c65")  { seq[0] = 0xA5; seq[1] = 0x96; }
            else if (mode == "mega65" || mode == "gs") { seq[0] = 0x47; seq[1] = 0x53; }
            else { m_output("Unknown personality. Use: c64, c65, mega65\n"); return; }
            m_ctx.machine->ioRegistry->dispatchWrite(nullptr, 0xD02F, seq[0]);
            m_ctx.machine->ioRegistry->dispatchWrite(nullptr, 0xD02F, seq[1]);
            m_output("Personality switched to " + mode + ".\n");
        } else {
            // Read current personality from KEY register
            uint8_t val = 0;
            m_ctx.machine->ioRegistry->dispatchPeek(nullptr, 0xD02F, &val);
            m_output("KEY register: $" + toHex(val, 2) + "\n");
        }
    } else if (cmd == "iomap") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        if (!m_ctx.machine->ioRegistry) { m_output("No I/O registry.\n"); return; }
        std::string expr;
        if (ss >> expr) {
            // Show which handler claims a specific address
            uint32_t addr = 0;
            if (!parseAddr(expr, addr)) {
                m_output("Error: Invalid address '" + expr + "'\n");
                return;
            }
            // Try dispatching to find the claiming handler
            std::vector<IOHandler*> handlers;
            m_ctx.machine->ioRegistry->enumerate(handlers);
            bool found = false;
            for (auto* h : handlers) {
                uint8_t dummy = 0;
                if (h->ioPeek(nullptr, addr, &dummy)) {
                    uint32_t base = h->baseAddr();
                    uint32_t end = base + h->addrMask();
                    m_output("$" + toHex(addr, addrWidth()) + " → "
                           + h->name() + " ($" + toHex(base, addrWidth())
                           + "-$" + toHex(end, addrWidth()) + ")\n");
                    found = true;
                    break;
                }
            }
            if (!found) {
                m_output("$" + toHex(addr, addrWidth()) + " → (no I/O handler claims this address)\n");
            }
        } else {
            // List all registered I/O handlers with their address ranges
            std::vector<IOHandler*> handlers;
            m_ctx.machine->ioRegistry->enumerate(handlers);
            std::ostringstream os;
            os << "I/O Address Map (" << handlers.size() << " handlers):\n";
            for (auto* h : handlers) {
                uint32_t base = h->baseAddr();
                uint32_t end = base + h->addrMask();
                os << "  $" << toHex(base, addrWidth()) << "-$"
                   << toHex(end, addrWidth()) << "  " << h->name();
                if (h->isHaltRequested()) os << " [DMA active]";
                os << "\n";
            }
            m_output(os.str());
        }
    } else if (cmd == "heatmap") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        auto& hm = m_ctx.dbg->heatmap();
        std::string sub;
        if (ss >> sub) {
            if (sub == "on")    { hm.setEnabled(true);  m_output("Heat map recording enabled.\n"); }
            else if (sub == "off")   { hm.setEnabled(false); m_output("Heat map recording disabled.\n"); }
            else if (sub == "reset") { hm.reset();           m_output("Heat map cleared.\n"); }
            else if (sub == "top") {
                int n = 20; ss >> n;
                auto spots = hm.topAddresses(n);
                if (spots.empty()) { m_output("No data recorded. Use 'heatmap on' first.\n"); return; }
                std::ostringstream os;
                os << std::left << std::setw(10) << "Addr" << std::setw(10) << "Reads"
                   << std::setw(10) << "Writes" << "Total\n"
                   << std::string(40, '-') << "\n";
                for (const auto& s : spots) {
                    os << "$" << std::left << std::setw(9) << toHex(s.addr, addrWidth())
                       << std::setw(10) << s.reads << std::setw(10) << s.writes << s.total << "\n";
                }
                m_output(os.str());
            } else if (sub == "page") {
                // Show 256-page overview as ASCII heat bar
                std::ostringstream os;
                os << "Memory heat map (per page, " << (hm.isEnabled() ? "recording" : "PAUSED") << "):\n";
                uint32_t pages = hm.size() / 256;
                for (uint32_t p = 0; p < pages; p += 16) {
                    os << "$" << toHex(p * 256, addrWidth()) << ": ";
                    for (uint32_t i = 0; i < 16 && (p + i) < pages; ++i) {
                        double h = hm.pageHeat(p + i);
                        if (h == 0)      os << '.';
                        else if (h < 0.1) os << '-';
                        else if (h < 0.3) os << '+';
                        else if (h < 0.6) os << '#';
                        else              os << '@';
                    }
                    os << "\n";
                }
                os << "Legend: .=none -=low +=medium #=high @=very high\n";
                m_output(os.str());
            } else {
                m_output("Syntax: heatmap <on|off|reset|top [n]|page>\n");
            }
        } else {
            m_output("Heat map: " + std::string(hm.isEnabled() ? "enabled" : "disabled") + "\n");
            m_output("  heatmap on       - Start recording\n");
            m_output("  heatmap off      - Stop recording\n");
            m_output("  heatmap reset    - Clear all data\n");
            m_output("  heatmap top [n]  - Show top N hotspots\n");
            m_output("  heatmap page     - ASCII page-level overview\n");
        }
    } else if (cmd == "raster") {
        if (!m_ctx.machine || !m_ctx.machine->ioRegistry) {
            m_output("No machine created.\n"); return;
        }
        // Find VIC device via name match and query state from DeviceInfo
        std::vector<IOHandler*> handlers;
        m_ctx.machine->ioRegistry->enumerate(handlers);
        IOHandler* vic = nullptr;
        for (auto* h : handlers) {
            std::string n = h->name();
            if (n.find("VIC") != std::string::npos) { vic = h; break; }
        }
        if (!vic) { m_output("No VIC device found.\n"); return; }
        DeviceInfo info;
        vic->getDeviceInfo(info);
        // Extract raster state from DeviceInfo state entries
        std::ostringstream os;
        os << "Raster beam position:\n";
        for (const auto& [k, v] : info.state) {
            if (k == "Raster Line" || k == "Raster Cycle" ||
                k == "Lines/Frame" || k == "Cycles/Line")
                os << "  " << k << ": " << v << "\n";
        }
        m_output(os.str());
    } else if (cmd == "devinfo") {
        if (!m_ctx.machine || !m_ctx.machine->ioRegistry) {
            m_output("No machine created.\n"); return;
        }
        std::string devName;
        if (!(ss >> devName)) {
            m_output("Syntax: devinfo <device_name>\n");
            m_output("Use 'iomap' to list available devices.\n");
            return;
        }
        // Find handler by exact or partial name match
        IOHandler* handler = m_ctx.machine->ioRegistry->findHandler(devName);
        if (!handler) {
            std::vector<IOHandler*> handlers;
            m_ctx.machine->ioRegistry->enumerate(handlers);
            std::string target = devName;
            std::transform(target.begin(), target.end(), target.begin(), ::tolower);
            for (auto* h : handlers) {
                std::string hn = h->name();
                std::transform(hn.begin(), hn.end(), hn.begin(), ::tolower);
                if (hn == target || hn.find(target) != std::string::npos) {
                    handler = h; break;
                }
            }
        }
        if (!handler) {
            m_output("Device '" + devName + "' not found.\n"); return;
        }
        DeviceInfo info;
        handler->getDeviceInfo(info);
        std::ostringstream os;
        os << info.name << "  base=$" << toHex(info.baseAddr, addrWidth())
           << "  mask=$" << toHex(info.addrMask, addrWidth()) << "\n";
        if (!info.registers.empty()) {
            os << "  Registers:\n";
            for (const auto& r : info.registers) {
                os << "    $" << toHex(info.baseAddr + r.offset, addrWidth())
                   << " " << std::left << std::setw(16) << r.name
                   << " = $" << toHex(r.value, 2);
                if (!r.description.empty()) os << "  " << r.description;
                os << "\n";
            }
        }
        if (!info.state.empty()) {
            os << "  State:\n";
            for (const auto& [k, v] : info.state)
                os << "    " << k << " = " << v << "\n";
        }
        if (!info.switches.empty()) {
            os << "  Switches (devopt " << devName << " <key> on|off):\n";
            for (const auto& sw : info.switches)
                os << "    " << std::left << std::setw(12) << sw.key << (sw.on ? "on " : "off") << "  " << sw.label << "\n";
        }
        const auto pending = handler->pendingOptions();
        if (!pending.empty()) {
            os << "  Held options:\n";
            for (const auto& p : pending) os << "    " << p.key << " = " << p.value << ", " << p.when.str() << "\n";
        }
        m_output(os.str());
    } else if (cmd == "devopt") {
        // devopt <device> [<key> <value> [when now|started|SECONDS]]: a device's
        // settings (its switches), now or held until the device has started
        if (!m_ctx.machine || !m_ctx.machine->ioRegistry) { m_output("No machine created.\n"); return; }
        const std::string syntax = "Syntax: devopt <device> [<key> <value> [when now|started|<seconds>]]\n";
        std::string devName, key, value;
        ss >> devName >> key;
        std::getline(ss, value);
        while (!value.empty() && value[0] == ' ') value.erase(0, 1);
        OptionTiming when;
        const auto w = value.rfind(" when ");
        if (w != std::string::npos) {
            if (!OptionTiming::parse(value.substr(w + 6), when)) { m_output(syntax); return; }
            value = value.substr(0, w);
        }
        if (devName.empty()) { m_output(syntax); return; }
        IOHandler* handler = m_ctx.machine->ioRegistry->findHandler(devName);
        if (!handler) {
            std::vector<IOHandler*> handlers;
            m_ctx.machine->ioRegistry->enumerate(handlers);
            std::string target = devName;
            std::transform(target.begin(), target.end(), target.begin(), ::tolower);
            for (auto* h : handlers) {
                std::string hn = h->name();
                std::transform(hn.begin(), hn.end(), hn.begin(), ::tolower);
                if (hn.find(target) != std::string::npos) { handler = h; break; }
            }
        }
        if (!handler) { m_output("Device '" + devName + "' not found.\n"); return; }
        if (!key.empty()) {
            if (value.empty()) { m_output(syntax); return; }
            std::string err;
            if (!handler->setOptionWhen(key, value, when, err)) {
                m_output(std::string(handler->name()) + ": " + key + ": " + err + "\n");
                return;
            }
        }
        DeviceInfo info;
        handler->getDeviceInfo(info);
        const auto pending = handler->pendingOptions();
        if (info.switches.empty() && pending.empty()) {
            m_output(key.empty() ? std::string(handler->name()) + " has no switches.\n"
                                 : std::string(handler->name()) + ": " + key + " = " + value + "\n");
            return;
        }
        for (const auto& sw : info.switches)
            m_output(std::string(handler->name()) + ": " + sw.key + " " + (sw.on ? "on " : "off") + "  " + sw.label + "\n");
        for (const auto& p : pending)
            m_output(std::string(handler->name()) + ": " + p.key + " = " + p.value + " held, " + p.when.str() + "\n");
    } else if (cmd == "profile") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }
        int steps = 1000000, top = 20;
        ss >> steps; ss >> top;
        if (steps <= 0) steps = 1000000;
        if (top <= 0) top = 20;

        std::unordered_map<uint32_t, int> histogram;
        uint64_t startCycles = m_ctx.cpu->cycles();
        m_output("Profiling " + std::to_string(steps) + " steps...\n");
        g_interrupted = 0;
        for (int i = 0; i < steps && !g_interrupted; ++i) {
            histogram[m_ctx.cpu->pc()]++;
            if (m_ctx.machine && m_ctx.machine->schedulerStep)
                m_ctx.machine->schedulerStep(*m_ctx.machine);
            else
                m_ctx.cpu->step();
            if (m_ctx.dbg && m_ctx.dbg->isPaused()) break;
        }
        g_interrupted = 0;
        uint64_t totalCycles = m_ctx.cpu->cycles() - startCycles;

        std::vector<std::pair<uint32_t, int>> sorted(histogram.begin(), histogram.end());
        std::sort(sorted.begin(), sorted.end(),
                  [](const auto& a, const auto& b) { return a.second > b.second; });
        if ((int)sorted.size() > top) sorted.resize(top);

        int totalSamples = 0;
        for (const auto& [addr, cnt] : histogram) totalSamples += cnt;

        std::ostringstream os;
        os << "Profile: " << totalSamples << " instructions, "
           << totalCycles << " cycles, " << histogram.size() << " unique addresses\n\n"
           << std::left << std::setw(10) << "Addr" << std::setw(8) << "Count"
           << std::setw(8) << "Pct" << "Instruction\n"
           << std::string(50, '-') << "\n";
        for (const auto& [addr, cnt] : sorted) {
            double pct = totalSamples > 0 ? (100.0 * cnt / totalSamples) : 0;
            os << "$" << std::left << std::setw(9) << toHex(addr, addrWidth())
               << std::setw(8) << cnt;
            char pctBuf[16]; std::snprintf(pctBuf, sizeof(pctBuf), "%5.1f%%", pct);
            os << std::setw(8) << pctBuf;
            // Symbol
            if (m_ctx.dbg) {
                std::string sym = m_ctx.dbg->symbols().getLabel(addr);
                if (!sym.empty()) os << sym << ": ";
            }
            // Disassembly
            if (m_ctx.disasm) {
                char buf[64];
                m_ctx.disasm->disasmOne(m_ctx.bus, addr, buf, sizeof(buf));
                os << buf;
            }
            os << "\n";
        }
        m_output(os.str());
    } else if (cmd == "measure") {
        if (!m_ctx.cpu) { m_output("No machine created.\n"); return; }
        std::string startExpr, endExpr;
        if (!(ss >> startExpr >> endExpr)) {
            m_output("Syntax: measure <start_addr> <end_addr>\n");
            m_output("  Runs from start until PC leaves [start, end). Reports cycles.\n");
            return;
        }
        uint32_t startAddr, endAddr;
        if (!parseAddr(startExpr, startAddr) || !parseAddr(endExpr, endAddr)) {
            m_output("Error: Invalid address expression\n"); return;
        }
        m_ctx.cpu->setPc(startAddr);
        uint64_t startCycles = m_ctx.cpu->cycles();
        int instrCount = 0, maxSteps = 10000000;
        for (int i = 0; i < maxSteps; ++i) {
            uint32_t pc = m_ctx.cpu->pc();
            if (pc < startAddr || pc >= endAddr) break;
            if (m_ctx.machine && m_ctx.machine->schedulerStep)
                m_ctx.machine->schedulerStep(*m_ctx.machine);
            else
                m_ctx.cpu->step();
            instrCount++;
            if (m_ctx.dbg && m_ctx.dbg->isPaused()) break;
        }
        uint64_t totalCycles = m_ctx.cpu->cycles() - startCycles;
        double avgCpi = instrCount > 0 ? (double)totalCycles / instrCount : 0;
        std::ostringstream os;
        os << "Region $" << toHex(startAddr, addrWidth()) << " - $" << toHex(endAddr, addrWidth()) << ":\n"
           << "  Instructions: " << instrCount << "\n"
           << "  Total cycles: " << totalCycles << "\n"
           << "  Avg cycles/instr: " << std::fixed << std::setprecision(1) << avgCpi << "\n"
           << "  Final PC: $" << toHex(m_ctx.cpu->pc(), addrWidth()) << "\n";
        m_output(os.str());
    } else if (cmd == "recordaudio") {
        if (!m_ctx.machine) { m_output("No machine created.\n"); return; }
        std::string filename;
        int durationMs = 0;
        if (!(ss >> filename >> durationMs) || durationMs <= 0) {
            m_output("Syntax: recordaudio <filename.wav> <duration_ms>\n"); return;
        }
        if (durationMs > 60000) durationMs = 60000;

        // Find audio device
        IAudioOutput* audioDev = nullptr;
        bool isStereo = false;
        if (m_ctx.machine->ioRegistry) {
            std::vector<IOHandler*> handlers;
            m_ctx.machine->ioRegistry->enumerate(handlers);
            for (auto* h : handlers) {
                auto* ao = dynamic_cast<IAudioOutput*>(h);
                if (ao) {
                    audioDev = ao;
                    isStereo = ao->channels() == 2;
                    break;
                }
            }
        }
        if (!audioDev) { m_output("Error: No audio output device found.\n"); return; }

        int sampleRate = audioDev->nativeSampleRate();
        if (sampleRate <= 0) sampleRate = 44100;
        int numChannels = isStereo ? 2 : 1;
        int totalSamples = (int)((int64_t)sampleRate * durationMs / 1000) * numChannels;

        std::vector<float> recorded;
        recorded.reserve(totalSamples);

        // The machine's clock (#169), e.g. 1.79 MHz on an Atari; else a PAL C64
        uint32_t clockHz = m_ctx.machine->clockHz > 0 ? (uint32_t)m_ctx.machine->clockHz : 985248;
        int64_t totalCycles = (int64_t)clockHz * durationMs / 1000;
        float pullBuf[4096];
        int64_t cyclesRun = 0;
        int batchSize = sampleRate / 20;
        if (batchSize < 256) batchSize = 256;
        int cyclesPerBatch = (int)((int64_t)clockHz * batchSize / sampleRate / numChannels);
        if (cyclesPerBatch < 100) cyclesPerBatch = 100;

        while (cyclesRun < totalCycles && (int)recorded.size() < totalSamples) {
            // Count clock cycles, not instructions: a batch of instructions is
            // 3-5x as many cycles and overflowed the chip's sample buffer,
            // which drops samples (audible skips)
            for (int64_t batchEnd = cyclesRun + cyclesPerBatch; cyclesRun < batchEnd; ) {
                int c = m_ctx.machine->schedulerStep ? m_ctx.machine->schedulerStep(*m_ctx.machine)
                                                     : m_ctx.cpu->step();
                cyclesRun += c > 0 ? c : 1;
            }
            int pulled = audioDev->pullSamples(pullBuf, 4096);
            for (int i = 0; i < pulled && (int)recorded.size() < totalSamples; ++i)
                recorded.push_back(pullBuf[i]);
        }
        // Final drain
        while ((int)recorded.size() < totalSamples) {
            int pulled = audioDev->pullSamples(pullBuf, 4096);
            if (pulled <= 0) break;
            for (int i = 0; i < pulled && (int)recorded.size() < totalSamples; ++i)
                recorded.push_back(pullBuf[i]);
        }

        // Convert to 16-bit PCM and write WAV
        std::vector<int16_t> pcm(recorded.size());
        for (size_t i = 0; i < recorded.size(); ++i) {
            float s = std::max(-1.0f, std::min(1.0f, recorded[i]));
            pcm[i] = (int16_t)(s * 32767.0f);
        }

        std::ofstream wav(filename, std::ios::binary);
        if (!wav) { m_output("Error: Cannot open file: " + filename + "\n"); return; }

        uint32_t dataSize = pcm.size() * 2;
        uint32_t wavFileSize = 36 + dataSize;
        uint16_t bitsPerSample = 16;
        uint16_t blockAlign = numChannels * 2;
        uint32_t byteRate = sampleRate * blockAlign;
        uint16_t audioFmt = 1;
        uint16_t nc = numChannels;
        uint32_t sr = sampleRate;
        uint32_t fmtSize = 16;

        wav.write("RIFF", 4); wav.write(reinterpret_cast<char*>(&wavFileSize), 4);
        wav.write("WAVE", 4);
        wav.write("fmt ", 4); wav.write(reinterpret_cast<char*>(&fmtSize), 4);
        wav.write(reinterpret_cast<char*>(&audioFmt), 2);
        wav.write(reinterpret_cast<char*>(&nc), 2);
        wav.write(reinterpret_cast<char*>(&sr), 4);
        wav.write(reinterpret_cast<char*>(&byteRate), 4);
        wav.write(reinterpret_cast<char*>(&blockAlign), 2);
        wav.write(reinterpret_cast<char*>(&bitsPerSample), 2);
        wav.write("data", 4); wav.write(reinterpret_cast<char*>(&dataSize), 4);
        wav.write(reinterpret_cast<const char*>(pcm.data()), dataSize);

        float durActual = (float)recorded.size() / numChannels / sampleRate;
        std::ostringstream os;
        os << "Recorded " << std::fixed << std::setprecision(2) << durActual
           << "s to " << filename << " (" << (isStereo ? "stereo" : "mono")
           << ", " << sampleRate << " Hz, " << dataSize << " bytes)\n";
        m_output(os.str());
    } else if (cmd == "load-debug-metadata") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string path;
        if (ss >> path) {
            if (m_ctx.dbg->variables().loadFromDebugMetadata(path)) {
                m_output("Debug metadata loaded from: " + path + "\n");
            } else {
                m_output("Error: Could not load debug metadata from: " + path + "\n");
            }
        } else {
            m_output("Usage: load-debug-metadata <file>\n");
        }
    } else if (cmd == "vars") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string funcName;
        if (ss >> funcName) {
            auto vars = m_ctx.dbg->variables().getVariablesInFunction(funcName);
            if (vars.empty()) {
                m_output("No variables found for function: " + funcName + "\n");
            } else {
                std::stringstream out;
                out << "Variables in " << funcName << ":\n";
                out << std::setfill(' ') << std::left;
                for (const auto* var : vars) {
                    out << "  " << std::setw(20) << var->displayName
                        << "  @" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << var->address
                        << "  size=" << std::dec << var->size
                        << "  type=" << formatVariableType(var->type);
                    if (var->sourceLine >= 0) {
                        out << "  line=" << var->sourceLine;
                    }
                    out << "\n";
                }
                m_output(out.str());
            }
        } else {
            auto globals = m_ctx.dbg->variables().getGlobalVariables();
            if (globals.empty()) {
                m_output("No variables defined.\n");
            } else {
                std::stringstream out;
                out << "Global Variables:\n";
                out << std::setfill(' ') << std::left;
                for (const auto* var : globals) {
                    out << "  " << std::setw(20) << var->displayName
                        << "  @" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << var->address
                        << "  size=" << std::dec << var->size
                        << "  type=" << formatVariableType(var->type) << "\n";
                }
                m_output(out.str());
            }
        }
    } else if (cmd == "log") {
        if (!m_ctx.dbg) { m_output("No machine created.\n"); return; }
        std::string sub;
        if (ss >> sub) {
            if (sub == "show") {
                auto& buf = m_ctx.dbg->trace();
                if (buf.size() == 0) { m_output("Trace buffer empty.\n"); return; }

                int count = 20;
                std::string opt;
                if (ss >> opt) {
                    if (opt == "-memory") {
                        std::string memAddr;
                        if (ss >> memAddr) {
                            uint32_t addr = 0;
                            if (!parseAddr(memAddr, addr)) {
                                m_output("Error: Invalid address '" + memAddr + "'\n");
                                return;
                            }
                            // Show memory access pattern to this address
                            std::stringstream out;
                            out << "Memory access pattern for $" << std::hex << std::uppercase
                                << std::setfill('0') << std::setw(addrWidth()) << addr << ":\n";
                            int cycle = 0;
                            for (size_t i = 0; i < buf.size(); ++i) {
                                const auto& e = buf.at(i);
                                for (const auto& mw : e.memWrites) {
                                    if (mw.addr == addr) {
                                        out << "  Cycle " << cycle << ": Updated from $"
                                            << std::hex << std::uppercase << std::setfill('0')
                                            << std::setw(2) << (int)mw.before << " (at $"
                                            << std::setw(addrWidth()) << e.addr << " " << e.mnemonic << ")\n";
                                    }
                                }
                                cycle++;
                            }
                            m_output(out.str());
                        } else {
                            m_output("Usage: log show -memory <address>\n");
                        }
                    } else if (opt == "-calls") {
                        // Show only JSR/RTS instructions
                        std::stringstream out;
                        out << "Function call stack (last 20 calls):\n";
                        int callCount = 0;
                        for (size_t i = buf.size(); i > 0 && callCount < 20; --i) {
                            const auto& e = buf.at(i - 1);
                            if (e.mnemonic.find("JSR") != std::string::npos) {
                                out << "  CALL from $" << std::hex << std::uppercase << std::setfill('0')
                                    << std::setw(addrWidth()) << e.addr << " to ???\n";
                                callCount++;
                            } else if (e.mnemonic.find("RTS") != std::string::npos) {
                                out << "  RETURN from $" << std::hex << std::uppercase << std::setfill('0')
                                    << std::setw(addrWidth()) << e.addr << "\n";
                                callCount++;
                            }
                        }
                        m_output(out.str());
                    } else if (opt == "-last") {
                        // log show -last N
                        try { count = std::stoi(opt.substr(5)); } catch (...) {}
                        // Show last N instructions
                        std::stringstream out;
                        out << "Last " << count << " instructions executed:\n";
                        int shown = 0;
                        for (size_t i = buf.size(); i > 0 && shown < count; --i) {
                            const auto& e = buf.at(i - 1);
                            out << "  $" << std::hex << std::uppercase << std::setfill('0')
                                << std::setw(addrWidth()) << e.addr << ": " << e.mnemonic << "\n";
                            shown++;
                        }
                        m_output(out.str());
                    }
                } else {
                    // Default: show last 20 instructions
                    std::stringstream out;
                    out << "Last 20 instructions executed:\n";
                    int shown = 0;
                    for (size_t i = buf.size(); i > 0 && shown < 20; --i) {
                        const auto& e = buf.at(i - 1);
                        out << "  $" << std::hex << std::uppercase << std::setfill('0')
                            << std::setw(addrWidth()) << e.addr << ": " << e.mnemonic << "\n";
                        shown++;
                    }
                    m_output(out.str());
                }
            } else if (sub == "clear") {
                m_ctx.dbg->trace().clear();
                m_output("Execution log cleared.\n");
            } else {
                m_output("Usage: log show [options] | log clear\n");
                m_output("  log show              - Show last 20 instructions\n");
                m_output("  log show -last N      - Show last N instructions\n");
                m_output("  log show -memory ADDR - Show memory access pattern\n");
                m_output("  log show -calls       - Show function call stack\n");
            }
        } else {
            m_output("Usage: log show [options] | log clear\n");
        }
    } else if (cmd == "maplog") {
        // MAP/MMU debug logging control
        std::string sub;
        if (ss >> sub) {
            if (sub == "on" || sub == "trans") {
                // Enable MAP translation logging
                if (m_ctx.cpu && m_ctx.cpu->getMapMmu()) {
                    m_ctx.cpu->getMapMmu()->setLogMapTranslations(true);
                    m_output("MAP translation logging enabled.\n");
                } else {
                    m_output("Error: MAP controller not found.\n");
                }
            } else if (sub == "mem") {
                // Enable memory access logging
                if (m_ctx.cpu && m_ctx.cpu->getMapMmu()) {
                    m_ctx.cpu->getMapMmu()->setLogMemoryAccess(true);
                    m_output("Memory access logging enabled.\n");
                } else {
                    m_output("Error: MAP controller not found.\n");
                }
            } else if (sub == "off") {
                // Disable all logging
                if (m_ctx.cpu && m_ctx.cpu->getMapMmu()) {
                    m_ctx.cpu->getMapMmu()->setLogMapTranslations(false);
                    m_ctx.cpu->getMapMmu()->setLogMemoryAccess(false);
                    m_output("MAP debug logging disabled.\n");
                } else {
                    m_output("Error: MAP controller not found.\n");
                }
            } else if (sub == "status") {
                // Show logging status
                if (m_ctx.cpu && m_ctx.cpu->getMapMmu()) {
                    auto* mapMmu = m_ctx.cpu->getMapMmu();
                    m_output("MAP logging status:\n");
                    m_output("  Translations: " + std::string(mapMmu->isLoggingTranslations() ? "ON" : "OFF") + "\n");
                    m_output("  Memory access: " + std::string(mapMmu->isLoggingMemAccess() ? "ON" : "OFF") + "\n");
                } else {
                    m_output("Error: MAP controller not found.\n");
                }
            } else {
                m_output("Usage: maplog <on|trans|mem|off|status>\n");
                m_output("  maplog on      - Enable MAP translation logging\n");
                m_output("  maplog trans   - Same as 'on'\n");
                m_output("  maplog mem     - Enable detailed memory access logging\n");
                m_output("  maplog off     - Disable all MAP logging\n");
                m_output("  maplog status  - Show current logging status\n");
            }
        } else {
            m_output("Usage: maplog <on|trans|mem|off|status>\n");
        }
    } else if (cmd == "devices") {
        // List available named devices
        if (!m_ctx.machine || m_ctx.machine->cpus.empty()) {
            m_output("No machine loaded.\n");
        } else {
            m_output("Available devices:\n");
            const auto& namedDevices = m_ctx.machine->namedDevices;
            if (namedDevices.empty()) {
                m_output("  (none)\n");
            } else {
                for (const auto& [name, device] : namedDevices) {
                    m_output("  " + name + "\n");
                }
            }
        }
    } else if (cmd.find('.') != std::string::npos) {
        // Device-specific command: <device_name>.<operation>
        size_t dotPos = cmd.find('.');
        std::string deviceName = cmd.substr(0, dotPos);
        std::string operation = cmd.substr(dotPos + 1);

        if (!m_ctx.machine || m_ctx.machine->cpus.empty()) {
            m_output("No machine loaded.\n");
        } else {
            const auto& namedDevices = m_ctx.machine->namedDevices;
            auto it = namedDevices.find(deviceName);
            if (it == namedDevices.end()) {
                m_output("Error: Device '" + deviceName + "' not found.\n");
                m_output("Use 'devices' to list available devices.\n");
            } else {
                auto* inspectable = dynamic_cast<IDeviceInspectable*>(it->second);
                if (!inspectable) {
                    m_output("Error: Device '" + deviceName + "' does not support inspection.\n");
                } else if (operation == "status") {
                    m_output(inspectable->getStatusString());
                } else if (operation == "advance") {
                    uint32_t cycles = 0;
                    if (ss >> cycles) {
                        m_output(inspectable->advanceCycles(cycles));
                    } else {
                        m_output("Usage: " + deviceName + ".advance <cycles>\n");
                    }
                } else {
                    m_output("Unknown operation '" + operation + "' for device '" + deviceName + "'.\n");
                    m_output("Available operations: status, advance\n");
                }
            }
        }
    } else if (cmd == "quit" || cmd == "q") {
        m_ctx.quit = true;
    } else {
        std::vector<std::string> tokens;
        std::stringstream ss2(line);
        std::string t;
        while (ss2 >> t) tokens.push_back(t);

        if (!PluginCommandRegistry::instance().dispatch(tokens)) {
            m_output("Unknown command: " + cmd + ". Type 'help' for info.\n");
        }
    }
}

void CliInterpreter::handleAssemblyLine(const std::string& line) {
    if (line == ".") {
        m_asmMode = false;
        m_output("Assembly ended.\n");
        return;
    }

    uint8_t opcodes[16];
    int sz = m_ctx.assem->assembleLine(line, opcodes, sizeof(opcodes), m_asmAddr);
    if (sz > 0) {
        std::stringstream res;
        res << "> " << std::hex << std::uppercase << std::setfill('0') << std::setw(4) << m_asmAddr << " ";
        for (int i = 0; i < sz; ++i) {
            m_ctx.bus->write8(m_asmAddr + i, opcodes[i]);
            res << "$" << std::setw(2) << (int)opcodes[i] << " ";
        }
        res << "\n";
        m_output(res.str());
        m_asmAddr += sz;
    } else {
        m_output("Assembly failed: " + line + "\n");
    }
}

void CliInterpreter::printHelp(const std::string& category) {
    if (category == "debugging") {
        printDebuggingGuide();
    } else if (category.empty()) {
        printHelpOverview();
    } else {
        printHelpCategory(category);
    }
}

void CliInterpreter::printHelpOverview() {
    m_output("mmemu Debugger - Available Command Categories:\n"
             "\nUse 'help <category>' for detailed information:\n"
             "  help loading       - Program and cartridge loading\n"
             "  help execution     - Running, stepping, and flow control\n"
             "  help inspection    - Memory and register inspection\n"
             "  help debugging     - Breakpoints, watchpoints, and debugging workflow\n"
             "  help general       - General commands and utilities\n"
             "\nQuick Start:\n"
             "  1. Create a machine:  create c64\n"
             "  2. Load a program:    load game.prg\n"
             "  3. Set breakpoint:    break 2048\n"
             "  4. Run:               run\n"
             "  5. Step:              step\n"
             "  6. Inspect:           regs  (show registers)\n"
             "                        m 2048 16  (dump memory)\n"
             "\nFor interactive debugging tutorial, type: help debugging\n");

    std::vector<std::string> pluginCmds;
    PluginCommandRegistry::instance().listCommands(pluginCmds);
    if (!pluginCmds.empty()) {
        m_output("\nPlugin commands:\n");
        for (const auto& s : pluginCmds) m_output(s + "\n");
    }
}

void CliInterpreter::printHelpCategory(const std::string& category) {
    if (category == "loading") {
        m_output("LOADING - Program and Cartridge Loading Commands:\n"
                 "  load <path> [addr]  - Load a program/binary file at address (quote a path with spaces);\n"
                 "                        a CBM disk image goes on the default drive, a PRG at READY sets BASIC's pointers\n"
                 "  ready [steps]       - Run until BASIC waits at READY (Commodore machines)\n"
                 "  load-vice <path>    - Load a VICE snapshot (.vsf) file\n"
                 "  save-vice <path>    - Save current state to VICE snapshot file\n"
                 "  cart <path>         - Attach a cartridge image\n"
                 "  eject               - Eject currently attached cartridge\n"
                 "  freeze              - Press a freezer cartridge's button (Action Replay, FC III, ...)\n"
                 "  cartsave [file]     - Save the cartridge's flash, EEPROM or store (to its .crt or another)\n"
                 "  rom [socket] [path|remove] - List the board's ROM sockets, or fit/remove a ROM (C128 function ROM)\n"
                 "  expansion [slot] [device [option]|remove] - List the expansion slots, or fit/remove a device\n"
                 "                        (e.g. expansion aux ramworks3 8M on a IIe, expansion port reu 16M on a C64;\n"
                 "                        an REU also takes a .reu image file; expansion port save ram.reu saves one)\n"
                 "  disk mount <unit> <path> [device] - Mount a disk image to drive unit (also .gz / .zip); device: part of the drive's name\n"
                 "  disk eject <unit>   - Eject a disk image\n"
                 "  disk instant-format [on|off] - MEGA65: a format on a D81 image completes at once (xemu), not BUSY for ever (the VHDL)\n"
                 "  tape mount <path>   - Mount a .tap file for playback\n"
                 "  tape play           - Start/resume tape playback\n"
                 "  tape stop           - Release all tape buttons\n"
                 "  tape rewind         - Rewind (Commodore: winds while the motor runs, stops at the start)\n"
                 "  tape ff             - Fast forward (Commodore datasette)\n"
                 "  tape start          - Back to the start of the tape at once\n"
                 "  tape wobble <percent> [hz] | off - Commodore datasette speed wobble (default 0.5% at 3 Hz)\n"
                 "  tape record         - Press Record button\n"
                 "  tape stoprecord     - Release Record button\n"
                 "  tape save <path>    - Write captured buffer to .tap file\n"
                 "  tape 2 <subcommand> - The same for a second recorder (TRS-80 Model I)\n"
                 "  serial <spec>       - RS-232 far end: modem (Hayes AT: ATDT host[:port] dials TCP), loopback,\n"
                 "                        tcp:PORT (a TCP server), none; MEGA65 buffered UART N: uartN:<spec>\n"
                 "  drivewire [...]     - The DriveWire server (CoCo): drives and virtual channels;\n"
                 "                        drivewire channel term tcp:6809 puts /Term on a TCP port\n"
                 "  ethernet [...]      - The MEGA65's Ethernet: ethernet nat (user-mode NAT, DHCP 10.0.2.15)\n"
                 "                        | forward [addr:]hostport guestport | tap tap0 | detach | capture f.pcap|off\n"
                 "                        | remote on|off (DIP 2) | link up|down | inject <hex frame>\n"
                 "  sids [<opt> <val>]  - The C64 Ultimate's SIDs: socket1|2 off|6581|8580, socket1|2addr,\n"
                 "                        ultisid1|2addr unmapped|$D400..$DFE0, *vol off|-42..6, *pan left5..center..right5,\n                        ultisid1|2filter,\n"
                 "                        socketsplit, ultisidsplit, mirroring on|off; no arguments: the map\n"
                 "  turbo [...]         - The C64 Ultimate's turbo: turbo control off|manual|registers|enable-bit\n"
                 "                        | speed 1-64 (MHz) | badlines on|off; no arguments: its state\n"
                 "  drives [...]        - The serial drives: their power, unit and type; drives <drive>\n"
                 "                        power on|off | unit 8-11 | type 1541|1541-II|1571|1581 (c64u: a, b)\n"
                 "                        | mode dos|true (true: the drive's own CPU and DOS ROM)\n"
                 "  uci [...]           - The C64 Ultimate's command interface ($DF1C-$DF1F): uci on|off\n"
                 "                        | root <host dir> (Ultimate DOS's /Usb0/) | volume <name> | home <path>\n"
                 "                        | network on|off (targets 3 and 6, network and HTTP, on the host's network)\n"
                 "                        | softiec uci|on|off | softiec folder <host dir> | softiec unit <8-30>\n"
                 "  sid load <path>     - Load a SID music file (C64)\n"
                 "  sid voices [chip]   - Show each SID voice: waveform, frequency/note, PW, ADSR, envelope\n"
                 "  sid scope <file>    - Save the SID oscilloscope as .png, or .gif with 'frames N'\n"
                 "                        [frames N] [ms N] [timebase N] [free] [chip N] [width N] [height N]\n"
                 "  sym load <path>     - Load symbol table from file\n"
                 "\nExample workflow:\n"
                 "  create c64\n"
                 "  load game.prg 2048\n"
                 "  run\n"
                 "\nVICE Snapshot Examples:\n"
                 "  create c64\n"
                 "  load-vice saved_state.vsf\n"
                 "  break 2000\n"
                 "  run\n"
                 "  save-vice current_state.vsf\n");
    } else if (category == "execution") {
        m_output("EXECUTION - Running, Stepping, and Flow Control:\n"
                 "  run [arg]           - Run (interruptible with periodic status)\n"
                 "                        arg: [addr] run from address or decimal step count\n"
                 "                        e.g., 'run 5000000' runs 5M steps, 'run 2048' runs from 2048\n"
                 "  run breakpoint      - Run until next breakpoint (ignores program end)\n"
                 "  run ready [n]       - Run until back at BASIC's READY. after the program left it\n"
                 "                        (a program RUN from READY that returns; at most n steps;\n"
                 "                        BASIC's main loop reached, by its IMAIN vector, where there is one)\n"
                 "  step [n]            - Step CPU N times, or to next source line if no arg\n"
                 "                        step 5 executes 5 instructions (CPU-level)\n"
                 "                        step (no arg) steps to next source line, following calls\n"
                 "  next                - Step to next source line (skips over function calls)\n"
                 "  until <line>        - Run until reaching source line (requires .loc directives)\n"
                 "  finish              - Run until current function returns\n"
                 "  runto <cond>        - Run until condition expression is true\n"
                 "  setpc <addr>        - Set CPU program counter\n"
                 "  .<instr>            - Assemble and execute a single instruction\n"
                 "  key <name> <state>  - Press/release a key (state: 1/0 or down/up)\n"
                 "  joy <port> [btn..]  - Hold joystick/gamepad buttons (up down left right fire a b x y l r select start; none = release)\n"
                 "  mouse <dx> <dy> [buttons] [wheel] - Move the mouse; buttons bit 0 left, 1 right, 2 middle\n"
                 "  type <text>         - Type text into the machine (supports \\n)\n"
                 "\nExample debugging session:\n"
                 "  break 2048          (set breakpoint at program start)\n"
                 "  run                 (run until breakpoint)\n"
                 "  step                (step one instruction)\n"
                 "  next                (step to next source line)\n"
                 "  regs                (see registers at breakpoint)\n"
                 "\nNotes:\n"
                 "  - Ctrl-C interrupts 'run' at any time\n"
                 "  - Status updates every 100k steps during long runs\n"
                 "  - 'run' without args continues from last breakpoint or loaded program\n");
    } else if (category == "inspection") {
        m_output("INSPECTION - Memory and Register Inspection:\n"
                 "  regs                - Show all CPU registers\n"
                 "  cpu [n|name]        - List the CPUs, or pick the one regs/disasm/m show (C128: main, z80)\n"
                 "  regwrite <n> <v>    - Write value V to register N\n"
                 "  m <addr> [len]      - Dump memory (default 16 bytes)\n"
                 "  disasm <addr> [n]   - Disassemble N instructions\n"
                 "  search <hex...>     - Search for hex pattern in memory\n"
                 "  searcha <str>       - Search for ASCII string in memory\n"
                 "  findnext            - Find next match of last search\n"
                 "  findprior           - Find previous match of last search\n"
                 "  copy <src> <dst> <len> - Copy memory range\n"
                 "  swap <addr1> <addr2> <len> - Swap two memory ranges\n"
                 "  f <addr> <val> [len] - Fill memory range with value\n"
                 "  save <path> <addr> <len> - Save memory to binary file\n"
                 "  screenshot <file>   - Save current screen to PNG\n"
                 "  gfx <fmt> <addr> [n] [cols] [vic] [file.png] - Show sprites/characters (gfx formats)\n"
                 "  gfx vic-sprite <n> | vic-charset [file.png]  - Show a VIC sprite / the current charset\n"
                 "  recordaudio <f> <d> - Record D ms of audio to WAV file\n"
                 "  stack [n]           - Show stack trace (default 8 entries)\n"
                 "  devinfo <name>      - Show device registers and state\n"
                 "  devopt <name> [k v [when started|<secs>]] - Show a device's switches and held\n"
                 "                        options, or set one now or once the device has started\n"
                 "  iomap [addr]        - Show I/O handler for address\n"
                 "  heatmap <cmd>       - Memory access heat map\n"
                 "  raster              - Show current raster beam position\n"
                 "  profile [n] [top]   - Profile N steps, show top hotspots\n"
                 "  measure <s> <e>     - Measure cycles for address range\n"
                 "\nExample usage:\n"
                 "  m 2048 32           (dump 32 bytes from 2048)\n"
                 "  search 4C 20 A9     (find sequence of bytes)\n"
                 "  disasm $8000        (disassemble from ROM area)\n");
    } else if (category == "debugging") {
        printDebuggingGuide();
    } else if (category == "general") {
        m_output("GENERAL - General Commands and Utilities:\n"
                 "  help [category]     - Show help (or specific category help)\n"
                 "  list                - List available machine types\n"
                 "  create <id>         - Create a machine (c64, vic20, pet, mega65)\n"
                 "  asm <addr>          - Interactive assembly mode (end with '.')\n"
                 "  asm file <path>     - Assemble source file and load\n"
                 "  sym <op> [args]     - Symbol management (add/del/list/search/load/clear)\n"
                 "  script run <path>   - Run a Lua script file\n"
                 "  script eval <code>  - Execute Lua code inline\n"
                 "  log <list|level>    - Logging configuration\n"
                 "  map [offsets] [mask] - Read/Write MEGA65 MAP state\n"
                 "  personality <m>     - Switch MEGA65 I/O personality\n"
                 "  project open <dir>  - Open a Makefile project (optional .mmsim/project.json)\n"
                 "  project build [tgt] - Run make (default target: all)\n"
                 "  project run         - make run, then load and start the new .prg\n"
                 "  project info|close  - Show or close the open project\n"
                 "  project templates   - List new-project templates\n"
                 "  project new <t> <dir> - Create a project from a template and open it\n"
                 "  srcmap load <map> [src] - Load a ca45 --source-map file for source-level debugging\n"
                 "  srcmap list|clear   - Show or clear loaded source mappings\n"
                 "  speed [real|max|MHz] - show/set speed: real time or max (unpaced) for `run`;\n"
                 "                        MEGA65 also 1, 2, 3.5, 40 (40.5) MHz (each real time)\n"
                 "  warp [on|off]       - CPU speed model: on = fast (default), off = real-time device clock\n"
                 "  intercept [list]    - Intercepts installed by the machine's configuration\n"
                 "  intercept on|off <name> / set <name> <setting> <value> / types\n"
                 "  hle on|off|path <p> - The KERNAL LOAD/SAVE host-folder intercept (CBM machines)\n"
                 "  analyze routine <addr> - Analyze routine flow and targets\n"
                 "  quit, q             - Exit the program\n"
                 "\nAll address values can be expressions with symbols and math.\n"
                 "Example: break start_routine + 10\n");
    } else {
        m_output("Unknown help category: '" + category + "'\n");
        m_output("Available categories: loading, execution, inspection, debugging, general\n");
    }
}

void CliInterpreter::printDebuggingGuide() {
    m_output("DEBUGGING - Complete Breakpoint and Watchpoint Guide\n"
             "\n=== Basic Breakpoints ===\n"
             "  break <addr>        - Set execution breakpoint at address\n"
             "  break start + 10    - Breakpoint at symbol+offset\n"
             "  break $2000 action \"mmemu.log('hit')\" - Lua action on breakpoint (Issue #24)\n"
             "  break $2000 count 5 - Stop after 5 hits\n"
             "  delete <id>         - Delete breakpoint/watchpoint by id\n"
             "  enable <id>         - Re-enable a disabled breakpoint\n"
             "  disable <id>        - Disable without deleting\n"
             "  info breaks         - List all breakpoints and watchpoints\n"
             "\n=== Memory Watchpoints ===\n"
             "  watch read <addr>   - Halt when address is READ\n"
             "  watch write <addr>  - Halt when address is WRITTEN\n"
             "  Example: watch write $2000  (halt on any write to 2000)\n"
             "\n=== Inspection After Halt ===\n"
             "  regs                - Show CPU registers at breakpoint\n"
             "  m <addr> [len]      - Dump memory around the halt\n"
             "  disasm <addr>       - Show instructions near halt\n"
             "  stack               - Show call stack trace\n"
             "  list [lines]        - Show source code (requires .loc directives)\n"
             "  info locals         - Show local variables with values\n"
             "  info frame          - Show frame layout with variable addresses\n"
             "  frame [verbose]     - Show frame structure (verbose for table + struct)\n"
             "  print <varname>     - Display typed value of a specific variable\n"
             "\n=== Debug Metadata and Symbol Inspection ===\n"
             "  load-debug-metadata <file> - Load debug symbols from assembly file\n"
             "  vars                       - Show all global variables\n"
             "  vars <function>            - Show local variables in a function\n"
             "  sym add <name> <addr>      - Manually add a symbol\n"
             "  sym list                   - List all defined symbols\n"
             "  sym search <query>         - Search for symbols by name\n"
             "  sym load <file>            - Load symbols from .sym file\n"
             "  sym load-c64ide            - Load C64IDE ROM symbol database\n"
             "  sym load-o45 <file>        - Load debug symbols from .o45 object file\n"
             "\n=== Source-Level Debugging (requires .loc directives) ===\n"
             "  list                - Show source code around current PC\n"
             "  list 10-20          - Show source lines 10-20\n"
             "  break at line N     - Set breakpoint at source line\n"
             "  step                - Step to next source line, following function calls\n"
             "  next                - Step to next source line, skipping function calls\n"
             "  until <line>        - Run until reaching specific source line\n"
             "  until file:line     - Run until line in specific file\n"
             "  finish              - Run until current function returns\n"
             "  Note: step (step-into) follows JSR calls, next (step-over) skips them\n"
             "  Note: Source locations display as clickable links in terminals\n"
             "\n=== Execution History & Reverse Debugging ===\n"
             "  log show              - Show last 20 executed instructions\n"
             "  log show -last N       - Show last N instructions\n"
             "  log show -memory ADDR  - Show memory access pattern to address\n"
             "  log show -calls        - Show function call/return stack\n"
             "  log clear             - Clear execution history\n"
             "  backstep              - Step backward one instruction\n"
             "  backstep N            - Step backward N instructions\n"
             "\n=== Tracing and Flow ===\n"
             "  trace dump [n]      - Show last N executed instructions\n"
             "  trace clear         - Clear trace buffer\n"
             "  trace filter <m>    - Set trace filter (all/instructions/memory)\n"
             "  undoinfo            - Show what would be undone by backstep\n"
             "\n=== Snapshots (Save/Restore State) ===\n"
             "  snapshot save <name>  - Save current machine state\n"
             "  snapshot list         - List saved snapshots\n"
             "  snapshot diff <a> <b> - Compare two snapshots\n"
             "  snapshot delete <n>   - Delete snapshot\n"
             "\n=== Tutorial Workflow ===\n"
             "\nStep 1: Set up machine\n"
             "  create c64\n"
             "  load program.prg 2048\n"
             "\nStep 2: Set breakpoint at start of code\n"
             "  break 2048\n"
             "\nStep 3: Run program (will halt at breakpoint)\n"
             "  run\n"
             "\nStep 4: Inspect state at breakpoint\n"
             "  regs                    (see CPU state)\n"
             "  m 2048 32               (see memory around PC)\n"
             "  disasm 2048 10          (see next instructions)\n"
             "\nStep 5: Step through one instruction\n"
             "  step                    (execute next instruction)\n"
             "  regs                    (see new state)\n"
             "\nStep 6: Continue running (if desired)\n"
             "  run                     (continue to next breakpoint)\n"
             "\nStep 7: Set memory watchpoint to catch writes\n"
             "  watch write $2000\n"
             "  run                     (halt when $2000 is written)\n"
             "\nStep 8: Examine trace history\n"
             "  trace dump              (show instruction history)\n"
             "  trace filter instructions\n"
             "\n=== Tips ===\n"
             "- Use 'info breaks' to see all active breakpoints\n"
             "- Breakpoints use expressions: break loop_start + 2\n"
             "- Watchpoints catch both read and write operations\n"
             "- Snapshots let you save/compare state at key points\n"
             "- Trace buffer shows last ~1000 instructions executed\n"
             "- Use 'help execution' for step and run details\n"
             "- Use 'help inspection' for memory/register tools\n");
}

void CliInterpreter::dumpMemory(uint32_t addr, uint32_t len) {
    std::stringstream res;
    for (uint32_t i = 0; i < len; i += 16) {
        res << std::hex << std::uppercase << std::setfill('0') << std::setw(addrWidth()) << (addr + i) << ": ";
        for (uint32_t j = 0; j < 16 && (i + j) < len; ++j) {
            res << std::setw(2) << (int)m_ctx.bus->peek8(addr + i + j) << " ";
        }
        res << "\n";
    }
    m_output(res.str());
}

void CliInterpreter::showRegisters() {
    std::stringstream res;
    int count = m_ctx.cpu->regCount();
    for (int i = 0; i < count; ++i) {
        const auto* desc = m_ctx.cpu->regDescriptor(i);
        if (desc->flags & REGFLAG_INTERNAL) continue;
        
        uint32_t val = m_ctx.cpu->regRead(i);
        res << desc->name << ": ";
        const int digits = desc->width == RegWidth::R32 ? 8 : desc->width == RegWidth::R16 ? 4 : 2;
        res << "$" << std::hex << std::uppercase << std::setfill('0') << std::setw(digits) << val;
        res << "  ";
        if ((i + 1) % 4 == 0) res << "\n";
    }
    res << "\nCycles: " << std::dec << m_ctx.cpu->cycles() << "\n";
    m_output(res.str());
}

void CliInterpreter::saveMemory(const std::string& path, uint32_t addr, uint32_t len) {
    if (!m_ctx.bus) {
        m_output("No bus available.\n");
        return;
    }
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        m_output("Failed to open file for writing: " + path + "\n");
        return;
    }
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t val = m_ctx.bus->read8(addr + i);
        fputc(val, f);
    }
    fclose(f);
    m_output("Saved " + std::to_string(len) + " bytes to " + path + "\n");
}

void CliInterpreter::showLocals() {
    if (!m_ctx.dbg || !m_ctx.cpu || !m_ctx.bus) {
        m_output("No machine created.\n");
        return;
    }

    auto info = DebugHelpers::getLocalVariablesInfo(m_ctx.dbg, m_ctx.bus);
    if (!info.hasVariables) {
        m_output("No variables defined.\n");
        return;
    }

    m_output("Local Variables:\n");
    for (const auto& var : info.variables) {
        std::string valueStr = DebugHelpers::formatVariableValue(var);

        std::ostringstream line;
        line << "  " << std::left << std::setw(20) << var.displayName;
        line << " (" << std::left << std::setw(10) << var.type << ") @ ";
        line << "$" << std::hex << std::uppercase << std::setfill('0')
             << std::setw(addrWidth()) << var.address;
        line << " = " << valueStr;

        m_output(line.str() + "\n");
    }
}

void CliInterpreter::showFrameLayout() {
    if (!m_ctx.dbg || !m_ctx.bus || !m_ctx.cpu) {
        m_output("No machine created.\n");
        return;
    }

    // Estimate frame pointer and size
    uint32_t framePointer = 0x100;  // C64 stack page default
    uint32_t frameSize = 256;

    auto layout = FrameLayoutAnalyzer::analyzeCurrentFrame(m_ctx.dbg, m_ctx.bus, framePointer, frameSize);
    if (layout.empty()) {
        m_output("No frame information available.\n");
        return;
    }

    m_output(FrameLayoutAnalyzer::formatFrameLayout(layout, framePointer, frameSize));
    m_output("\n");
    m_output(FrameLayoutAnalyzer::formatAsStructDefinition(layout));
}

void CliInterpreter::printVariable(const std::string& varName) {
    if (!m_ctx.dbg || !m_ctx.bus) {
        m_output("No machine created.\n");
        return;
    }

    auto var = DebugHelpers::getVariableInfo(m_ctx.dbg, m_ctx.bus, varName);
    if (var.name.empty()) {
        m_output("Variable '" + varName + "' not found.\n");
        return;
    }

    std::string valueStr = DebugHelpers::formatVariableValue(var);

    std::ostringstream out;
    out << var.displayName << " (" << var.type << ")\n";
    out << "  Address: $" << std::hex << std::uppercase << std::setfill('0')
        << std::setw(addrWidth()) << var.address << "\n";
    out << "  Size: " << std::dec << var.size << " bytes\n";
    out << "  Value: " << valueStr << "\n";

    if (var.sourceLine >= 0) {
        out << "  Source line: " << var.sourceLine << "\n";
    }

    m_output(out.str());
}

void CliInterpreter::showSourceLines(const std::string& file, int startLine, int endLine) {
    // Check cache first
    auto cacheIt = m_sourceFileCache.find(file);
    std::vector<std::string> srcLines;

    if (cacheIt == m_sourceFileCache.end()) {
        // Load source file
        std::ifstream f(file);
        if (!f.is_open()) {
            m_output("Source file not found: " + file + "\n");
            return;
        }

        std::string line;
        while (std::getline(f, line)) {
            srcLines.push_back(line);
        }
        f.close();

        m_sourceFileCache[file] = srcLines;
    } else {
        srcLines = cacheIt->second;
    }

    if (srcLines.empty()) {
        m_output("No source lines available.\n");
        return;
    }

    // Validate line range (1-indexed)
    if (startLine < 1) startLine = 1;
    if (endLine < startLine) endLine = startLine;
    if (endLine > (int)srcLines.size()) endLine = srcLines.size();

    m_output(file + " (" + std::to_string(startLine) + "-" + std::to_string(endLine) + "):\n");

    for (int i = startLine - 1; i < endLine && i < (int)srcLines.size(); i++) {
        std::ostringstream line;
        line << std::right << std::setw(4) << (i + 1) << "  " << srcLines[i] << "\n";
        m_output(line.str());
    }
}

void CliInterpreter::showCurrentSource() {
    if (!m_ctx.cpu || !m_ctx.dbg) {
        m_output("No machine created.\n");
        return;
    }

    uint32_t pc = m_ctx.cpu->pc();

    // Create CLI formatter for terminal hyperlinks
    auto formatter = SourceLocationFormatterFactory::create(
        SourceLocationFormatterFactory::Context::CLI);

    // Get source location from source map
    auto srcLoc = m_ctx.dbg->sourceMap().addrToSource(pc);

    // Create formatted location with address context
    FormattedSourceLocation loc;
    if (srcLoc.line >= 0 && !srcLoc.file.empty()) {
        loc.file = srcLoc.file;
        loc.line = srcLoc.line;
        loc.address = pc;

        m_output("Current PC: $" + toHex(pc, addrWidth()) + "\n");
        m_output("Source location: " + formatter->formatWithAddress(loc) + "\n");

        // Show source code context if available
        showSourceLines(srcLoc.file, std::max(1, srcLoc.line - 2), srcLoc.line + 2);
    } else {
        loc.file = "[no source]";
        loc.line = -1;
        loc.address = pc;

        m_output("Current PC: $" + toHex(pc, addrWidth()) + "\n");
        m_output("Source location: " + formatter->format(loc) + "\n");
        m_output("(load .loc directives from assembly or .debug_info file to enable source display)\n");
    }
}

void CliInterpreter::handleListCommand(const std::string& args) {
    // Parse list command arguments:
    // - "10" or "10-20" (source line range from current source file)
    // - "filename:10" (show around line 10 in specific file)
    // - "filename:10-20" (show lines 10-20 in specific file)

    if (!m_ctx.cpu || !m_ctx.dbg) {
        m_output("No machine created.\n");
        return;
    }

    // Check if args contain filename:
    size_t colonPos = args.find(':');
    std::string filename;
    std::string lineSpec;

    if (colonPos != std::string::npos) {
        // filename:line or filename:line-line format
        filename = args.substr(0, colonPos);
        lineSpec = args.substr(colonPos + 1);
    } else {
        // Get current source file from PC
        uint32_t pc = m_ctx.cpu->pc();
        auto srcLoc = m_ctx.dbg->sourceMap().addrToSource(pc);

        if (srcLoc.file.empty()) {
            m_output("Cannot determine current source file. Use 'list filename:line' instead.\n");
            return;
        }
        filename = srcLoc.file;
        lineSpec = args;
    }

    // Parse line specification: "10" or "10-20"
    int startLine, endLine;
    size_t dashPos = lineSpec.find('-');

    if (dashPos != std::string::npos) {
        // Range: "10-20"
        try {
            startLine = std::stoi(lineSpec.substr(0, dashPos));
            endLine = std::stoi(lineSpec.substr(dashPos + 1));
        } catch (const std::exception& e) {
            m_output("Invalid line range format. Use: 'list 10-20' or 'list filename:10-20'\n");
            return;
        }
    } else {
        // Single line: "10" - show context around it
        try {
            int line = std::stoi(lineSpec);
            startLine = std::max(1, line - 3);
            endLine = line + 3;
        } catch (const std::exception& e) {
            m_output("Invalid line number. Use: 'list 10' or 'list filename:10'\n");
            return;
        }
    }

    showSourceLines(filename, startLine, endLine);
}
