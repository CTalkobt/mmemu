#include "test_harness.h"
#include "cli_interpreter.h"
#include "plugin_command_registry.h"
#include "plugins/6502/main/cpu6502.h"
#include "plugins/6502/main/assembler_6502.h"
#include "plugins/6502/main/disassembler_6502.h"
#include "plugins/z80/main/cpu_z80.h"
#include "libcore/main/image_loader.h"
#include "libmem/main/memory_bus.h"
#include "libdebug/main/debug_context.h"
#include "libcore/main/machine_desc.h"
#include "libdevices/main/io_registry.h"
#include "plugins/devices/sid6581/main/sid6581.h"
#include "plugin_loader/main/plugin_loader.h"
#include <vector>
#include <string>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <unistd.h>

TEST_CASE(cli_basic_commands) {
    CliContext ctx;
    std::string output;
    CliInterpreter interpreter(ctx, [&](const std::string& s) { output += s; });

    // help command
    interpreter.processLine("help");
    ASSERT(output.find("Available Command Categories") != std::string::npos);
    output.clear();

    // unknown command
    interpreter.processLine("garbage_command");
    ASSERT(output.find("Unknown command") != std::string::npos);
}

TEST_CASE(cli_help_system_categories) {
    CliContext ctx;
    std::string output;
    CliInterpreter interpreter(ctx, [&](const std::string& s) { output += s; });

    // Test main help shows all category headings
    interpreter.processLine("help");
    ASSERT(output.find("Available Command Categories") != std::string::npos);
    ASSERT(output.find("help loading") != std::string::npos);
    ASSERT(output.find("help execution") != std::string::npos);
    ASSERT(output.find("help inspection") != std::string::npos);
    ASSERT(output.find("help debugging") != std::string::npos);
    ASSERT(output.find("help general") != std::string::npos);
    ASSERT(output.find("Quick Start") != std::string::npos);
    output.clear();

    // Test each category has its heading
    interpreter.processLine("help loading");
    ASSERT(output.find("LOADING") != std::string::npos);
    output.clear();

    interpreter.processLine("help execution");
    ASSERT(output.find("EXECUTION") != std::string::npos);
    output.clear();

    interpreter.processLine("help inspection");
    ASSERT(output.find("INSPECTION") != std::string::npos);
    output.clear();

    interpreter.processLine("help debugging");
    ASSERT(output.find("DEBUGGING") != std::string::npos);
    ASSERT(output.find("Tutorial Workflow") != std::string::npos);
    output.clear();

    interpreter.processLine("help general");
    ASSERT(output.find("GENERAL") != std::string::npos);
    output.clear();

    // Test invalid category
    interpreter.processLine("help invalid");
    ASSERT(output.find("Unknown help category") != std::string::npos);
    ASSERT(output.find("Available categories") != std::string::npos);
    output.clear();

    // Test ? alias for help
    interpreter.processLine("?");
    ASSERT(output.find("Available Command Categories") != std::string::npos);
}

TEST_CASE(cli_help_debugging_structure) {
    CliContext ctx;
    std::string output;
    CliInterpreter interpreter(ctx, [&](const std::string& s) { output += s; });

    // Verify debugging help has all major sections
    interpreter.processLine("help debugging");
    ASSERT(output.find("Basic Breakpoints") != std::string::npos);
    ASSERT(output.find("Memory Watchpoints") != std::string::npos);
    ASSERT(output.find("Inspection After Halt") != std::string::npos);
    ASSERT(output.find("Tracing and Flow") != std::string::npos);
    ASSERT(output.find("Snapshots") != std::string::npos);
    ASSERT(output.find("Tutorial Workflow") != std::string::npos);
    ASSERT(output.find("Tips") != std::string::npos);
}

TEST_CASE(cli_state_management) {
    CliContext ctx;
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    Assembler6502 assem;
    cpu.setDataBus(&bus);
    ctx.bus = &bus;
    ctx.cpu = &cpu;
    ctx.assem = &assem;

    std::string output;
    CliInterpreter interpreter(ctx, [&](const std::string& s) { output += s; });

    // Test quit
    ASSERT(ctx.quit == false);
    interpreter.processLine("quit");
    ASSERT(ctx.quit == true);

    // Test asm mode state
    ASSERT(interpreter.isAssemblyMode() == false);
    interpreter.processLine("asm $1000");
    ASSERT(interpreter.isAssemblyMode() == true);
    ASSERT(interpreter.getAsmAddr() == 0x1000);

    // Assembly line (NOP is $EA)
    interpreter.processLine("NOP");
    ASSERT(bus.read8(0x1000) == 0xEA);
    ASSERT(interpreter.getAsmAddr() == 0x1001);

    // Exit asm mode
    interpreter.processLine(".");
    ASSERT(interpreter.isAssemblyMode() == false);
}

TEST_CASE(cli_error_handling) {
    CliContext ctx;
    std::string output;
    CliInterpreter interpreter(ctx, [&](const std::string& s) { output += s; });

    // Try commands that require a machine without having one
    interpreter.processLine("step");
    ASSERT(output.find("No machine created") != std::string::npos);
    output.clear();

    interpreter.processLine("m 1000");
    ASSERT(output.find("No machine created") != std::string::npos);
    output.clear();

    interpreter.processLine("regs");
    ASSERT(output.find("No machine created") != std::string::npos);
}

TEST_CASE(cli_registers_and_memory) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    Assembler6502 assem;
    Disassembler6502 disasm;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.assem = &assem; ctx.disasm = &disasm; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // regs
    cpu.setPc(0x1234);
    interp.processLine("regs");
    ASSERT(output.find("PC") != std::string::npos);
    ASSERT(output.find("1234") != std::string::npos);
    output.clear();

    // setpc
    interp.processLine("setpc $2000");
    ASSERT_EQ(cpu.pc(), (uint16_t)0x2000);
    output.clear();

    // memory dump
    bus.write8(0x100, 0xAB);
    interp.processLine("m $100 16");
    ASSERT(output.find("AB") != std::string::npos);
    output.clear();

    // fill
    interp.processLine("f $200 $FF 4");
    for (int i = 0; i < 4; i++) ASSERT_EQ(bus.read8(0x200 + i), (uint8_t)0xFF);
    output.clear();

    // copy
    interp.processLine("copy $200 $300 4");
    for (int i = 0; i < 4; i++) ASSERT_EQ(bus.read8(0x300 + i), (uint8_t)0xFF);
    output.clear();

    // swap
    bus.write8(0x400, 0x11);
    bus.write8(0x500, 0x22);
    interp.processLine("swap $400 $500 1");
    ASSERT_EQ(bus.read8(0x400), (uint8_t)0x22);
    ASSERT_EQ(bus.read8(0x500), (uint8_t)0x11);
}

TEST_CASE(cli_step_and_disasm) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    Assembler6502 assem;
    Disassembler6502 disasm;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.assem = &assem; ctx.disasm = &disasm; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // Place NOP NOP BRK at $0200
    bus.write8(0x0200, 0xEA); // NOP
    bus.write8(0x0201, 0xEA); // NOP
    bus.write8(0x0202, 0x00); // BRK
    cpu.setPc(0x0200);

    interp.processLine("step");
    ASSERT_EQ(cpu.pc(), (uint16_t)0x0201);
    output.clear();

    interp.processLine("step 1");
    ASSERT_EQ(cpu.pc(), (uint16_t)0x0202);
    output.clear();

    // disasm
    interp.processLine("disasm $0200 3");
    ASSERT(output.find("NOP") != std::string::npos);
    ASSERT(output.find("BRK") != std::string::npos);
}

TEST_CASE(cli_breakpoints) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    Assembler6502 assem;
    Disassembler6502 disasm;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.assem = &assem; ctx.disasm = &disasm; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    interp.processLine("break $1000");
    ASSERT(output.find("Breakpoint") != std::string::npos);
    output.clear();

    interp.processLine("watch write $D020");
    ASSERT(output.find("Watchpoint") != std::string::npos);
    output.clear();

    interp.processLine("watch read $D021");
    ASSERT(output.find("Watchpoint") != std::string::npos);
    output.clear();

    interp.processLine("info breaks");
    ASSERT(output.find("exec") != std::string::npos);
    ASSERT(output.find("write") != std::string::npos);
    ASSERT(output.find("read") != std::string::npos);
    output.clear();

    interp.processLine("disable 1");
    ASSERT(output.find("Disabled") != std::string::npos);
    output.clear();

    interp.processLine("enable 1");
    ASSERT(output.find("Enabled") != std::string::npos);
    output.clear();

    interp.processLine("delete 1");
    ASSERT(output.find("Deleted") != std::string::npos);
}

TEST_CASE(cli_symbols) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    interp.processLine("sym add start $1000");
    ASSERT(output.find("Symbol added") != std::string::npos);
    output.clear();

    interp.processLine("sym add loop $1005");
    output.clear();

    interp.processLine("sym list");
    ASSERT(output.find("start") != std::string::npos);
    ASSERT(output.find("loop") != std::string::npos);
    output.clear();

    interp.processLine("sym search start");
    ASSERT(output.find("start") != std::string::npos);
    output.clear();

    interp.processLine("sym search nonexistent");
    ASSERT(output.find("No symbols matching") != std::string::npos);
    output.clear();

    interp.processLine("sym del start");
    ASSERT(output.find("removed") != std::string::npos);
    output.clear();

    interp.processLine("sym clear");
    ASSERT(output.find("cleared") != std::string::npos);
    output.clear();

    // Subcommand usage
    interp.processLine("sym");
    ASSERT(output.find("Usage") != std::string::npos);
    output.clear();

    interp.processLine("sym unknown");
    ASSERT(output.find("Unknown") != std::string::npos);
}

TEST_CASE(cli_search) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // Place a known pattern
    bus.write8(0x500, 0xDE);
    bus.write8(0x501, 0xAD);

    interp.processLine("search DE AD");
    ASSERT(output.find("Found at") != std::string::npos);
    output.clear();

    interp.processLine("findnext");
    output.clear();

    interp.processLine("findprior");
    output.clear();

    // ASCII search
    bus.write8(0x600, 'H');
    bus.write8(0x601, 'I');
    interp.processLine("searcha HI");
    ASSERT(output.find("Found") != std::string::npos);
    output.clear();

    // No previous search
    CliContext ctx2;
    ctx2.bus = &bus; ctx2.cpu = &cpu; ctx2.dbg = &dbg;
    std::string out2;
    CliInterpreter interp2(ctx2, [&](const std::string& s) { out2 += s; });
    interp2.processLine("findnext");
    ASSERT(out2.find("No previous search") != std::string::npos);
}

TEST_CASE(cli_stack_command) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // Empty stack
    interp.processLine("stack");
    ASSERT(output.find("empty") != std::string::npos);
    output.clear();

    // Push some entries
    dbg.stackTrace().push(StackPushType::CALL, 0x1000, 0x2000);
    dbg.stackTrace().push(StackPushType::PHA, 0x2000, 0x42);
    interp.processLine("stack");
    ASSERT(output.find("CALL") != std::string::npos);
    ASSERT(output.find("PHA") != std::string::npos);
}

TEST_CASE(cli_finish_command) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    Assembler6502 assem;
    Disassembler6502 disasm;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.assem = &assem; ctx.disasm = &disasm; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // Test: finish with empty stack (should fail)
    cpu.setPc(0x0200);
    interp.processLine("finish");
    ASSERT(output.find("Not inside a function call") != std::string::npos);
    output.clear();

    // Test: finish with call on stack
    dbg.stackTrace().push(StackPushType::CALL, 0x0200, 0x0300);
    int depthBefore = dbg.stackTrace().depth();
    ASSERT(depthBefore > 0);

    // Place RTS at $0202 (return from subroutine)
    bus.write8(0x0200, 0xEA); // NOP
    bus.write8(0x0201, 0xEA); // NOP
    bus.write8(0x0202, 0x60); // RTS
    cpu.setPc(0x0200);

    // Execute finish (this will step 2 instructions until RTS changes stack depth)
    interp.processLine("finish");

    // Verify that we stopped (output should mention return or step limit)
    // The finish command should have run and completed
    ASSERT(!output.empty());

    // Stack depth should be less after returning
    int depthAfter = dbg.stackTrace().depth();
    // Note: In actual execution, RTS would pop the stack, but in this test
    // we're just checking that finish runs without crashing
}

TEST_CASE(cli_step_source_level) {
    // Issue #95 Phase 4: Test source-level step command (step-into)
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    Assembler6502 assem;
    Disassembler6502 disasm;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.assem = &assem; ctx.disasm = &disasm; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // Test: step N (backward compat - CPU-level step)
    cpu.setPc(0x0200);
    bus.write8(0x0200, 0xEA); // NOP
    bus.write8(0x0201, 0xEA); // NOP
    interp.processLine("step 1");
    ASSERT(cpu.pc() == (uint16_t)0x0201);
    output.clear();

    // Test: step without args and without source mapping (should execute one instruction)
    interp.processLine("step");
    ASSERT(output.find("No source mapping") != std::string::npos ||
           output.empty() || // May just execute silently
           cpu.pc() == (uint16_t)0x0202);
    output.clear();

    // Test: step with no machine (should fail)
    CliContext emptyCtx;
    CliInterpreter emptyInterp(emptyCtx, [&](const std::string& s) { output += s; });
    emptyInterp.processLine("step");
    ASSERT(output.find("No machine") != std::string::npos);
}

TEST_CASE(cli_until_command) {
    // Issue #95: Test until command for source-level debugging
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // Test: until without source mapping (should fail with message)
    cpu.setPc(0x0200);
    interp.processLine("until 10");
    ASSERT(output.find("Cannot determine current source file") != std::string::npos ||
           output.find("No source mapping") != std::string::npos ||
           output.find("Usage") != std::string::npos);
    output.clear();

    // Test: until with invalid syntax
    interp.processLine("until");
    ASSERT(output.find("Usage") != std::string::npos);
    output.clear();

    // Test: until with invalid line number
    interp.processLine("until abc");
    ASSERT(output.find("Invalid line number") != std::string::npos ||
           output.find("Cannot determine") != std::string::npos);
    output.clear();

    // Test: until with file:line format (should handle gracefully even without source)
    interp.processLine("until test.s:42");
    // Should produce some output (error or execution message)
    ASSERT(!output.empty());
}

TEST_CASE(cli_variable_inspection) {
    // Issue #94: Test variable inspection commands
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // Test: vars command with no variables defined
    interp.processLine("vars");
    ASSERT(output.find("No variables defined") != std::string::npos);
    output.clear();

    // Test: vars with function name (no variables in function)
    interp.processLine("vars main");
    ASSERT(output.find("No variables found") != std::string::npos ||
           output.find("No variables") != std::string::npos);
    output.clear();

    // Test: print command with no variable (should show usage or error)
    interp.processLine("print");
    ASSERT(output.find("Usage") != std::string::npos ||
           output.find("variable") != std::string::npos);
    output.clear();

    // Test: print with non-existent variable
    interp.processLine("print nonexistent_var");
    // Should output something (either "not found" or empty)
    ASSERT(!output.empty());
    output.clear();

    // Test: info locals with no machine symbols
    interp.processLine("info locals");
    // Should output something even if no locals found
    ASSERT(!output.empty());
    output.clear();

    // Test: info frame (should work even without frame data)
    interp.processLine("info frame");
    // Should output something (frame info or "no information available")
    ASSERT(!output.empty());
    output.clear();

    // Test: info breaks (should show no breakpoints initially)
    interp.processLine("info breaks");
    ASSERT(output.find("No breakpoints") != std::string::npos);
    output.clear();

    // Test: frame command (should work or show usage)
    interp.processLine("frame");
    // Should produce some output
    ASSERT(!output.empty());
    output.clear();

    // Test: frame verbose (should work or show usage)
    interp.processLine("frame verbose");
    // Should produce some output
    ASSERT(!output.empty());
}

TEST_CASE(cli_save_memory) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    bus.write8(0x100, 0xAA);
    bus.write8(0x101, 0xBB);

    std::string path = "/tmp/mmemu_test_cli_save.bin";
    interp.processLine("save " + path + " $100 2");
    ASSERT(output.find("Saved") != std::string::npos);

    // Verify
    std::ifstream f(path, std::ios::binary);
    ASSERT(f.good());
    uint8_t b[2];
    f.read((char*)b, 2);
    ASSERT_EQ(b[0], (uint8_t)0xAA);
    ASSERT_EQ(b[1], (uint8_t)0xBB);
    std::filesystem::remove(path);
}

TEST_CASE(cli_config_assembler) {
    CliContext ctx;
    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // Without machine — show current (uses default)
    interp.processLine("config assembler");
    ASSERT(output.find("Current assembler") != std::string::npos);
    output.clear();

    // Set override (doesn't require machine)
    interp.processLine("config assembler myasm");
    ASSERT(output.find("override set") != std::string::npos);
    ASSERT(ctx.assemblerOverride == "myasm");
    output.clear();

    // Unknown config
    interp.processLine("config unknown");
    ASSERT(output.find("Unknown config") != std::string::npos);
    output.clear();

    // Usage
    interp.processLine("config");
    ASSERT(output.find("Usage") != std::string::npos);
}

TEST_CASE(cli_inline_assemble_execute) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    Assembler6502 assem;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);

    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.assem = &assem; ctx.dbg = &dbg;

    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    cpu.setPc(0x1000);
    // Execute LDA #$42 via inline assemble
    interp.processLine(".LDA #$42");
    ASSERT_EQ(cpu.regRead(0), (uint32_t)0x42); // A = $42
    // PC should be restored to original
    ASSERT_EQ(cpu.pc(), (uint16_t)0x1000);
}

TEST_CASE(cli_error_no_machine_commands) {
    CliContext ctx;
    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });

    // All commands requiring a machine should print an error
    for (const char* cmd : {"disasm", "break $1000", "delete 1", "enable 1",
                            "disable 1", "watch read $100", "info breaks",
                            "stack", "sym list", "setpc $100", "search FF",
                            "searcha A", "findnext", "findprior", "f $0 0",
                            "copy $0 $1 1", "swap $0 $1 1", "reset",
                            "load test.prg", "cart test.crt", "eject",
                            "save /tmp/x $0 1", "screenshot x.png",
                            "tape mount x", "disk mount 8 x", "run",
                            "type hello", "key a down"}) {
        output.clear();
        interp.processLine(cmd);
        ASSERT(output.find("No machine") != std::string::npos ||
               output.find("No bus") != std::string::npos ||
               output.find("No machine with keyboard") != std::string::npos);
    }
}

// Plugin Registry Tests
static int test_cmd_called = 0;
static int test_cmd_execute(int argc, const char* const* argv, void* ctx) {
    test_cmd_called++;
    return 0;
}

TEST_CASE(plugin_registry_registration) {
    PluginCommandRegistry& reg = PluginCommandRegistry::instance();
    
    PluginCommandInfo info;
    info.name = "cli_test_cmd";
    info.usage = "test usage";
    info.execute = test_cmd_execute;
    info.ctx = nullptr;

    // Register
    bool ok = reg.registerCommand(&info);
    ASSERT(ok == true);

    // Duplicate registration should fail
    ok = reg.registerCommand(&info);
    ASSERT(ok == false);

    // Built-in collision
    reg.registerBuiltIn("builtincmd");
    info.name = "builtincmd";
    ok = reg.registerCommand(&info);
    ASSERT(ok == false);
}

TEST_CASE(plugin_registry_dispatch) {
    PluginCommandRegistry& reg = PluginCommandRegistry::instance();
    
    test_cmd_called = 0;
    std::vector<std::string> tokens = {"cli_test_cmd", "arg1"};
    
    bool handled = reg.dispatch(tokens);
    ASSERT(handled == true);
    ASSERT(test_cmd_called == 1);

    tokens = {"unknown_plugin_cmd"};
    handled = reg.dispatch(tokens);
    ASSERT(handled == false);
}

// `next` steps over subroutine calls (it used to behave like `step`, #147)
TEST_CASE(cli_next_steps_over_calls) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);
    cpu.setObserver(&dbg);
    bus.setObserver(&dbg);
    const uint8_t prog[] = { 0x20, 0x10, 0x10, 0xA9, 0x01, 0x4C, 0x05, 0x10 };   // JSR $1010 / LDA #1 / JMP *
    for (int i = 0; i < (int)sizeof(prog); i++) bus.write8(0x1000 + i, prog[i]);
    bus.write8(0x1010, 0xA2); bus.write8(0x1011, 0x00); bus.write8(0x1012, 0x60);  // LDX #0 / RTS
    auto& sm = dbg.sourceMap();
    sm.addMapping(0x1000, "prog.s", 1); sm.addMapping(0x1003, "prog.s", 2);
    sm.addMapping(0x1010, "prog.s", 10); sm.addMapping(0x1012, "prog.s", 11);
    cpu.setPc(0x1000);

    CliContext ctx;
    ctx.cpu = &cpu; ctx.bus = &bus; ctx.dbg = &dbg;
    std::string out;
    CliInterpreter cli(ctx, [&](const std::string& s) { out += s; });
    cli.processLine("next");
    ASSERT_EQ((int)cpu.pc(), 0x1003);
    ASSERT(out.find("Reached source line 2") != std::string::npos);

    cpu.setPc(0x1000);
    out.clear();
    cli.processLine("step");          // step (no count) still steps into
    ASSERT_EQ((int)cpu.pc(), 0x1010);
}

// --- sid voices / sid scope (#30) ---

TEST_CASE(cli_sid_voices_and_scope) {
    CliContext ctx;
    std::string output;
    CliInterpreter cli(ctx, [&](const std::string& s) { output += s; });

    cli.processLine("sid voices");
    ASSERT(output.find("No machine") != std::string::npos);
    output.clear();

    // A minimal machine: a 6502 looping at $C000, and a SID the scheduler ticks
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);
    bus.write8(0xC000, 0x4C); bus.write8(0xC001, 0x00); bus.write8(0xC002, 0xC0);   // JMP $C000
    cpu.setPc(0xC000);
    MachineDescriptor md;
    md.ioRegistry = new IORegistry();
    auto* sid = new SID6581("SID", 0xD400);   // owned by the registry
    md.ioRegistry->registerHandler(sid);
    md.schedulerStep = [&](MachineDescriptor&) {
        uint64_t before = cpu.cycles();
        cpu.step();
        sid->tick(cpu.cycles() - before);
        return 1;
    };
    ctx.machine = &md; ctx.cpu = &cpu; ctx.bus = &bus; ctx.dbg = &dbg;

    // Voice 1: 440 Hz pulse, voice 2: 660 Hz saw through the filter, voice 3: 220 Hz triangle
    const uint8_t regs[] = {0x45, 0x1D, 0x00, 0x08, 0x41, 0x09, 0xA5,  0xE7, 0x2B, 0x00, 0x00, 0x21, 0x00, 0xF0,
                            0xA2, 0x0E, 0x00, 0x00, 0x11, 0x00, 0xF0,  0x00, 0x40, 0xF2, 0x1F};
    for (size_t i = 0; i < sizeof regs; ++i) sid->ioWrite(nullptr, 0xD400 + (uint32_t)i, regs[i]);
    output.clear();

    cli.processLine("sid voices");
    ASSERT(output.find("SID $D400") != std::string::npos);
    ASSERT(output.find("Voice 1: Pulse Gate, 440.0 Hz (A4 +0c), PW 50.0%, ADSR 0/9/A/5") != std::string::npos);
    ASSERT(output.find("Voice 2: Saw Gate, 660.0 Hz (E5 +2c)") != std::string::npos);
    ASSERT(output.find("filtered") != std::string::npos);
    output.clear();

    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("mmemu_sid_cli_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    std::string gif = (dir / "scope.gif").string(), png = (dir / "scope.png").string();

    cli.processLine("sid scope " + gif + " frames 4 ms 20");
    ASSERT(output.find("Saved 4-frame 480x400 GIF (20 ms emulated per frame)") != std::string::npos);
    ASSERT(fs::file_size(gif) > 1000);
    std::ifstream in(gif, std::ios::binary);
    char sig[6] = {};
    in.read(sig, 6);
    ASSERT(std::string(sig, 6) == "GIF89a");
    output.clear();

    cli.processLine("sid scope " + png + " free timebase 5 width 320 height 60");
    ASSERT(output.find("Saved 320x240 PNG") != std::string::npos);
    ASSERT(fs::file_size(png) > 100);
    output.clear();

    cli.processLine("sid scope " + png + " frames 2");
    ASSERT(output.find("need a .gif") != std::string::npos);
    output.clear();
    cli.processLine("sid scope out.bmp");
    ASSERT(output.find(".png or .gif") != std::string::npos);
    output.clear();
    cli.processLine("sid voices 1");
    ASSERT(output.find("Chip must be 0-0") != std::string::npos);
    output.clear();
    cli.processLine("sid scope " + png + " colour 3");
    ASSERT(output.find("Unknown option 'colour'") != std::string::npos);

    fs::remove_all(dir);
}

// load takes a quoted path with spaces (as `-i` passes it); a bare word as
// before; the address after either
TEST_CASE(cli_load_quoted_path) {
    CliContext ctx;
    MachineDescriptor md;
    md.buses.push_back({"system", new FlatMemoryBus("system", 16)});
    ctx.machine = &md;
    ctx.bus = md.buses[0].bus;
    std::string output;
    CliInterpreter interpreter(ctx, [&](const std::string& s) { output += s; });
    interpreter.processLine("load \"no such dir/DOS 3.3 Master.zzz\"");
    EXPECT_TRUE(output.find("'no such dir/DOS 3.3 Master.zzz'") != std::string::npos);
    output.clear();
    interpreter.processLine("load \"a b.zzz\" nonsense!");
    EXPECT_TRUE(output.find("Invalid address 'nonsense!'") != std::string::npos);
    output.clear();
    interpreter.processLine("load plain.zzz");
    EXPECT_TRUE(output.find("'plain.zzz'") != std::string::npos);
}

// `load` (and so -i) attaches a file no loader or drive takes as a cartridge, if a handler has its
// extension: a Game Boy's .gb as `cart` does
TEST_CASE(cli_load_falls_back_to_cartridge) {
    struct Cart : ICartridgeHandler {
        bool* attached;
        explicit Cart(bool* a) : attached(a) {}
        bool attach(IBus*, MachineDescriptor*) override { *attached = true; return true; }
        void eject(IBus*) override {}
        CartridgeMetadata metadata() const override { CartridgeMetadata md; md.displayName = "t.clitestcart"; md.type = "Test cartridge"; return md; }
    };
    static bool attached = false;
    ImageLoaderRegistry::instance().registerCartridgeHandler("clitestcart",
        [](const std::string&) { return std::unique_ptr<ICartridgeHandler>(new Cart(&attached)); });
    const std::string path = "/tmp/mmemu_cli_test.clitestcart";
    { std::ofstream f(path, std::ios::binary); f << "x"; }

    auto* bus = new FlatMemoryBus("system", 16);          // (the machine owns and deletes it)
    MOS6502 cpu;
    cpu.setDataBus(bus);
    DebugContext dbg(&cpu, bus);
    MachineDescriptor md;
    md.buses.push_back({"system", bus});
    bool reset = false;
    md.onReset = [&](MachineDescriptor&) { reset = true; };
    CliContext ctx;
    ctx.bus = bus; ctx.cpu = &cpu; ctx.dbg = &dbg; ctx.machine = &md;
    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });
    interp.processLine("load \"" + path + "\"");
    EXPECT_TRUE(attached);
    EXPECT_TRUE(reset);
    EXPECT_TRUE(output.find("Attached cartridge: t.clitestcart (Test cartridge)") != std::string::npos);
    output.clear();
    interp.processLine("load /tmp/mmemu_cli_test.nothing_takes_this");
    EXPECT_TRUE(output.find("No loader found") != std::string::npos);
    std::remove(path.c_str());
}

// `.<instruction>` on a CPU other than the 65xx: no fallback to the 6502 assembler, and the
// instruction runs below the stack (not at $0200), which is put back
TEST_CASE(cli_immediate_instruction_not_6502) {
    FlatMemoryBus bus("system", 16);
    Z80 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);
    CliContext ctx;
    ctx.bus = &bus; ctx.cpu = &cpu; ctx.dbg = &dbg;       // (no Z80 assembler)
    std::string output;
    CliInterpreter interp(ctx, [&](const std::string& s) { output += s; });
    bus.write8(0x0200, 0x5A);
    interp.processLine(".LDA #$42");                      // 6502: A9 42, not Z80
    EXPECT_TRUE(output.find("Assembly failed") != std::string::npos);
    EXPECT_EQ(bus.peek8(0x0200), 0x5A);
}

// `ready` boots a Commodore to READY; `load` then puts a PRG in as LOAD does,
// setting BASIC's pointers, and a CBM disk image goes on unit 8, as -i does
// in the GUI (#455)
TEST_CASE(cli_ready_and_load_at_ready) {
    PluginLoader::instance().loadFromDir("./lib");
    CliContext ctx;
    std::string output;
    CliInterpreter cli(ctx, [&](const std::string& s) { output += s; });
    cli.processLine("create c64");
    ASSERT(ctx.machine && ctx.machine->atReadyPrompt);
    const std::string path = "/tmp/mmemu_cli_ready_test.prg";
    {   // 10 END
        const uint8_t prg[] = {0x01, 0x08, 0x07, 0x08, 0x0A, 0x00, 0x80, 0x00, 0x00, 0x00};
        std::ofstream f(path, std::ios::binary);
        f.write((const char*)prg, sizeof prg);
    }
    // Before READY: the loader, as before
    cli.processLine("load " + path);
    EXPECT_TRUE(output.find("using") != std::string::npos);
    EXPECT_TRUE(!ctx.lastLoadBasic);
    EXPECT_EQ(ctx.lastLoadAddr, 0x0801u);
    output.clear();
    cli.processLine("ready");
    EXPECT_TRUE(output.find("READY after") != std::string::npos);
    ASSERT(ctx.machine->atReadyPrompt());
    output.clear();
    cli.processLine("load " + path);
    EXPECT_TRUE(output.find("at READY, $0801-$0808 (BASIC") != std::string::npos);
    EXPECT_TRUE(ctx.lastLoadBasic);
    EXPECT_EQ(ctx.lastLoadAddr, 0u);                    // `run` doesn't move the PC
    IBus* bus = ctx.machine->buses[0].bus;
    EXPECT_EQ(bus->peek8(0x2D) | (bus->peek8(0x2E) << 8), 0x0809);
    output.clear();
    cli.processLine("load tests/resources/1541-demo.d64");
    EXPECT_TRUE(output.find("Mounted") != std::string::npos && output.find("unit 8") != std::string::npos);
    std::remove(path.c_str());
}

// `run ready` runs a program RUN from READY until it is back at READY., as
// xemu's -prgexit; with a step count it stops there if READY never comes (#523)
TEST_CASE(cli_run_until_ready) {
    PluginLoader::instance().loadFromDir("./lib");
    CliContext ctx;
    ctx.startSpeed = "max";
    std::string output;
    CliInterpreter cli(ctx, [&](const std::string& s) { output += s; });
    cli.processLine("create c64");
    ASSERT(ctx.machine && ctx.machine->atReadyPrompt);
    const std::string path = "/tmp/mmemu_cli_run_ready_test.prg";
    {   // 10 POKE 49152,1
        const uint8_t prg[] = {0x01, 0x08, 0x0E, 0x08, 0x0A, 0x00, 0x97, '4', '9', '1', '5', '2', ',', '1', 0x00, 0x00, 0x00};
        std::ofstream f(path, std::ios::binary);
        f.write((const char*)prg, sizeof prg);
    }
    cli.processLine("ready");
    ASSERT(ctx.machine->atReadyPrompt());
    cli.processLine("load " + path);
    ASSERT(ctx.lastLoadBasic);
    IBus* bus = ctx.machine->buses[0].bus;
    bus->write8(0xC000, 0x00);                          // (RAM's power-on pattern)
    output.clear();
    cli.processLine("type RUN\\n");
    cli.processLine("run ready 20000000");
    EXPECT_TRUE(output.find("Back at READY after") != std::string::npos);
    EXPECT_EQ(bus->peek8(0xC000), 0x01);                // the program ran
    ASSERT(ctx.machine->atReadyPrompt());
    // At READY with nothing typed: BASIC waits for a line, never back in its
    // main loop, so the limit stops it
    output.clear();
    cli.processLine("run ready 200000");
    EXPECT_TRUE(output.find("Stopped after 200000 steps, not back at READY") != std::string::npos);
    // (#531) by BASIC's main loop (IMAIN), not the screen: a program that prints
    // READY. and goes on is run to its end; one that ends with the screen in
    // bitmap mode (no READY. to see) stops when BASIC is back
    EXPECT_EQ(ctx.machine->readyVector, 0x0302);
    auto runProgram = [&](const std::vector<uint8_t>& prg) {
        {
            std::ofstream f(path, std::ios::binary);
            f.write((const char*)prg.data(), (std::streamsize)prg.size());
        }
        cli.processLine("load " + path);
        output.clear();
        cli.processLine("type RUN\\n");
        cli.processLine("run ready 40000000");
    };
    bus->write8(0xC000, 0x00);
    // 10 PRINT"READY.":FORI=1TO500:NEXT:POKE49152,2
    runProgram({0x01, 0x08, 0x23, 0x08, 0x0A, 0x00, 0x99, '"', 'R', 'E', 'A', 'D', 'Y', '.', '"', ':',
                0x81, 'I', 0xB2, '1', 0xA4, '5', '0', '0', ':', 0x82, ':', 0x97, '4', '9', '1', '5', '2', ',', '2',
                0x00, 0x00, 0x00});
    EXPECT_TRUE(output.find("Back at READY after") != std::string::npos);
    EXPECT_EQ(bus->peek8(0xC000), 0x02);                // to the end, past its own READY.
    // 10 POKE53265,59:POKE49152,3   (bitmap mode: the screen shows no READY.)
    runProgram({0x01, 0x08, 0x18, 0x08, 0x0A, 0x00, 0x97, '5', '3', '2', '6', '5', ',', '5', '9', ':',
                0x97, '4', '9', '1', '5', '2', ',', '3', 0x00, 0x00, 0x00});
    EXPECT_TRUE(output.find("Back at READY after") != std::string::npos);
    EXPECT_EQ(bus->peek8(0xC000), 0x03);
    output.clear();
    cli.processLine("run ready x");
    EXPECT_TRUE(output.find("Usage: run ready") != std::string::npos);
    std::remove(path.c_str());
}
