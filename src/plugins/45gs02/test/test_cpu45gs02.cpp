#include <map>
#include <sstream>
#include <fstream>
#include "test_harness.h"
#include <cstdio>
#include <string>
#include "plugins/45gs02/main/cpu45gs02.h"
#include "libmem/main/memory_bus.h"
#include "libtoolchain/main/idisasm.h"

struct TestFixture {
    FlatMemoryBus bus{"test", 16};
    MOS45GS02 cpu;

    TestFixture() {
        cpu.setDataBus(&bus);
        cpu.reset();
        // Set PC directly — no reset vector needed
        cpu.regWrite(6, 0x0200); // PC = $0200
    }

    void poke(uint16_t addr, uint8_t val) { bus.write8(addr, val); }

    void pokeProgram(uint16_t addr, std::initializer_list<uint8_t> bytes) {
        for (auto b : bytes) bus.write8(addr++, b);
    }

    void step(int n = 1) { for (int i = 0; i < n; i++) cpu.step(); }
};

TEST_CASE(gs02_register_access) {
    TestFixture t;

    // Write and read all registers
    t.cpu.regWrite(0, 0x11); // A
    t.cpu.regWrite(1, 0x22); // X
    t.cpu.regWrite(2, 0x33); // Y
    t.cpu.regWrite(3, 0x44); // Z
    t.cpu.regWrite(4, 0x55); // B
    t.cpu.regWrite(5, 0x01FE); // SP
    t.cpu.regWrite(6, 0x1234); // PC
    t.cpu.regWrite(7, 0x30);   // P

    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x11);
    ASSERT_EQ(t.cpu.regRead(1), (uint32_t)0x22);
    ASSERT_EQ(t.cpu.regRead(2), (uint32_t)0x33);
    ASSERT_EQ(t.cpu.regRead(3), (uint32_t)0x44);
    ASSERT_EQ(t.cpu.regRead(4), (uint32_t)0x55);
    ASSERT_EQ(t.cpu.regRead(5), (uint32_t)0x01FE);
    ASSERT_EQ(t.cpu.regRead(6), (uint32_t)0x1234);
    ASSERT_EQ(t.cpu.regRead(7), (uint32_t)0x30);

    // Q register (idx 8) = A | (X<<8) | (Y<<16) | (Z<<24)
    uint32_t q = t.cpu.regRead(8);
    ASSERT_EQ(q, (uint32_t)(0x11 | (0x22 << 8) | (0x33 << 16) | (0x44 << 24)));

    // Write Q
    t.cpu.regWrite(8, 0xAABBCCDD);
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0xDD); // A = low byte
    ASSERT_EQ(t.cpu.regRead(1), (uint32_t)0xCC); // X
    ASSERT_EQ(t.cpu.regRead(2), (uint32_t)0xBB); // Y
    ASSERT_EQ(t.cpu.regRead(3), (uint32_t)0xAA); // Z

    // Out-of-range register
    ASSERT_EQ(t.cpu.regRead(99), (uint32_t)0);

    // Descriptor
    ASSERT(t.cpu.regDescriptor(0) != nullptr);
    ASSERT(t.cpu.regDescriptor(99) == nullptr);
}

TEST_CASE(gs02_reset) {
    TestFixture t;

    t.cpu.regWrite(0, 0xFF);
    t.cpu.regWrite(1, 0xFF);
    t.cpu.reset();

    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0);   // A = 0
    ASSERT_EQ(t.cpu.regRead(1), (uint32_t)0);   // X = 0
    ASSERT_EQ(t.cpu.regRead(2), (uint32_t)0);   // Y = 0
    ASSERT_EQ(t.cpu.regRead(3), (uint32_t)0);   // Z = 0
    ASSERT_EQ(t.cpu.regRead(5), (uint32_t)0x01FF); // SP
    ASSERT(t.cpu.regRead(7) & 0x04);               // I flag set
}

TEST_CASE(gs02_isa_identity) {
    MOS45GS02 cpu;
    ASSERT(std::string(cpu.isaName()) == "45GS02");
    ASSERT(std::string(cpu.variantName()) == "MEGA65 45GS02");
    ASSERT_EQ(cpu.regCount(), 9);
}

TEST_CASE(gs02_nop) {
    TestFixture t;
    t.poke(0x0200, 0xEA); // NOP
    uint16_t pcBefore = t.cpu.pc();
    t.step();
    ASSERT_EQ(t.cpu.pc(), (uint16_t)(pcBefore + 1));
}

TEST_CASE(gs02_lda_imm) {
    TestFixture t;
    t.pokeProgram(0x0200, {0xA9, 0x42}); // LDA #$42
    t.step();
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x42);
    // N=0, Z=0
    ASSERT((t.cpu.regRead(7) & 0x80) == 0);
    ASSERT((t.cpu.regRead(7) & 0x02) == 0);
}

TEST_CASE(gs02_ldx_ldy_ldz_imm) {
    TestFixture t;
    t.pokeProgram(0x0200, {
        0xA2, 0x10, // LDX #$10
        0xA0, 0x20, // LDY #$20
        0xA3, 0x30  // LDZ #$30
    });
    t.step(3);
    ASSERT_EQ(t.cpu.regRead(1), (uint32_t)0x10);
    ASSERT_EQ(t.cpu.regRead(2), (uint32_t)0x20);
    ASSERT_EQ(t.cpu.regRead(3), (uint32_t)0x30);
}

TEST_CASE(gs02_sta_stx_sty_stz) {
    TestFixture t;
    t.pokeProgram(0x0200, {
        0xA9, 0xAA,       // LDA #$AA
        0x85, 0x10,       // STA $10
        0xA2, 0xBB,       // LDX #$BB
        0x86, 0x11,       // STX $11
        0xA0, 0xCC,       // LDY #$CC
        0x84, 0x12,       // STY $12
        0xA3, 0xDD,       // LDZ #$DD
        0x64, 0x13        // STZ $13
    });
    t.step(8);
    ASSERT_EQ(t.bus.read8(0x10), (uint8_t)0xAA);
    ASSERT_EQ(t.bus.read8(0x11), (uint8_t)0xBB);
    ASSERT_EQ(t.bus.read8(0x12), (uint8_t)0xCC);
    ASSERT_EQ(t.bus.read8(0x13), (uint8_t)0xDD);
}

TEST_CASE(gs02_transfers) {
    TestFixture t;
    t.pokeProgram(0x0200, {
        0xA9, 0x42,  // LDA #$42
        0xAA,        // TAX
        0xA8,        // TAY
        0x4B,        // TAZ
        0xA9, 0x00,  // LDA #$00
        0x8A,        // TXA -> A=$42
        0xA9, 0x00,  // LDA #$00
        0x98,        // TYA -> A=$42
        0xA9, 0x00,  // LDA #$00
        0x6B         // TZA -> A=$42
    });
    t.step(4); // LDA, TAX, TAY, TAZ
    ASSERT_EQ(t.cpu.regRead(1), (uint32_t)0x42); // X
    ASSERT_EQ(t.cpu.regRead(2), (uint32_t)0x42); // Y
    ASSERT_EQ(t.cpu.regRead(3), (uint32_t)0x42); // Z

    t.step(2); // LDA #0, TXA
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x42);

    t.step(2); // LDA #0, TYA
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x42);

    t.step(2); // LDA #0, TZA
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x42);
}

TEST_CASE(gs02_inc_dec) {
    TestFixture t;
    t.pokeProgram(0x0200, {
        0xA9, 0x10,  // LDA #$10
        0x1A,        // INC A
        0xA2, 0x05,  // LDX #$05
        0xCA,        // DEX
        0xA0, 0x00,  // LDY #$00
        0xC8,        // INY
        0xA3, 0x03,  // LDZ #$03
        0x3B         // DEZ
    });
    t.step(2); // LDA, INC A
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x11);

    t.step(2); // LDX, DEX
    ASSERT_EQ(t.cpu.regRead(1), (uint32_t)0x04);

    t.step(2); // LDY, INY
    ASSERT_EQ(t.cpu.regRead(2), (uint32_t)0x01);

    t.step(2); // LDZ, DEZ
    ASSERT_EQ(t.cpu.regRead(3), (uint32_t)0x02);
}

TEST_CASE(gs02_jmp_abs) {
    TestFixture t;
    t.pokeProgram(0x0200, {0x4C, 0x00, 0x10}); // JMP $1000
    t.step();
    ASSERT_EQ(t.cpu.pc(), (uint16_t)0x1000);
}

TEST_CASE(gs02_jsr_rts) {
    TestFixture t;
    // JSR $0300 at $0200, subroutine at $0300 does RTS
    t.pokeProgram(0x0200, {0x20, 0x00, 0x03}); // JSR $0300
    t.poke(0x0300, 0x60);                        // RTS
    t.poke(0x0203, 0xEA);                        // NOP (return point)

    t.step(); // JSR
    ASSERT_EQ(t.cpu.pc(), (uint16_t)0x0300);

    t.step(); // RTS
    ASSERT_EQ(t.cpu.pc(), (uint16_t)0x0203);
}

TEST_CASE(gs02_flags_nz) {
    TestFixture t;

    // LDA #$00 -> Z=1, N=0
    t.pokeProgram(0x0200, {0xA9, 0x00, 0xA9, 0x80, 0xA9, 0x01});
    t.step();
    ASSERT(t.cpu.regRead(7) & 0x02);     // Z set
    ASSERT(!(t.cpu.regRead(7) & 0x80));   // N clear

    // LDA #$80 -> Z=0, N=1
    t.step();
    ASSERT(!(t.cpu.regRead(7) & 0x02));   // Z clear
    ASSERT(t.cpu.regRead(7) & 0x80);      // N set

    // LDA #$01 -> Z=0, N=0
    t.step();
    ASSERT(!(t.cpu.regRead(7) & 0x02));
    ASSERT(!(t.cpu.regRead(7) & 0x80));
}

TEST_CASE(gs02_adc_imm) {
    TestFixture t;
    // CLC; LDA #$10; ADC #$20 = $30
    t.pokeProgram(0x0200, {
        0x18,        // CLC
        0xA9, 0x10,  // LDA #$10
        0x69, 0x20   // ADC #$20
    });
    t.step(3);
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x30);
    ASSERT(!(t.cpu.regRead(7) & 0x01)); // C clear (no overflow)
}

TEST_CASE(gs02_adc_carry) {
    TestFixture t;
    // CLC; LDA #$FF; ADC #$01 = $00, C=1
    t.pokeProgram(0x0200, {
        0x18,        // CLC
        0xA9, 0xFF,  // LDA #$FF
        0x69, 0x01   // ADC #$01
    });
    t.step(3);
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x00);
    ASSERT(t.cpu.regRead(7) & 0x01); // C set
    ASSERT(t.cpu.regRead(7) & 0x02); // Z set
}

TEST_CASE(gs02_sbc_imm) {
    TestFixture t;
    // SEC; LDA #$30; SBC #$10 = $20
    t.pokeProgram(0x0200, {
        0x38,        // SEC
        0xA9, 0x30,  // LDA #$30
        0xE9, 0x10   // SBC #$10
    });
    t.step(3);
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x20);
    ASSERT(t.cpu.regRead(7) & 0x01); // C set (no borrow)
}

TEST_CASE(gs02_pha_pla) {
    TestFixture t;
    t.pokeProgram(0x0200, {
        0xA9, 0x42,  // LDA #$42
        0x48,        // PHA
        0xA9, 0x00,  // LDA #$00
        0x68         // PLA
    });
    t.step(4);
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x42);
}

TEST_CASE(gs02_dec_a) {
    TestFixture t;
    t.pokeProgram(0x0200, {
        0xA9, 0x01,  // LDA #$01
        0x3A         // DEC A
    });
    t.step(2);
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x00);
    ASSERT(t.cpu.regRead(7) & 0x02); // Z set
}

TEST_CASE(gs02_lbeq_offset_base) {
    // 16-bit branch offset is relative to PC+1 (not PC+2)
    // Verified against xemu _BRA16 and gs4510.vhdl B16TakeBranch
    TestFixture t;
    // LBEQ at $0202 with offset $0010:
    // After opcode fetch pc=$0203, then pc += 1 + $0010 = $0214
    t.pokeProgram(0x0200, {
        0xA9, 0x00,        // LDA #$00 (set Z flag)
        0xF3, 0x10, 0x00   // LBEQ +$0010
    });
    t.poke(0x0214, 0xA9);  // LDA #$42 at target
    t.poke(0x0215, 0x42);
    t.step(3);  // LDA #$00, LBEQ, LDA #$42
    ASSERT_EQ(t.cpu.regRead(6), (uint32_t)0x0216);  // PC past LDA #$42
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x42);     // A = $42
}

TEST_CASE(gs02_lbeq_not_taken) {
    TestFixture t;
    // LBEQ at $0202: not taken, falls through to $0205
    t.pokeProgram(0x0200, {
        0xA9, 0x01,        // $0200: LDA #$01 (Z clear)
        0xF3, 0x10, 0x00,  // $0202: LBEQ +$0010 (not taken)
        0xA9, 0x99         // $0205: LDA #$99
    });
    t.step(3);
    ASSERT_EQ(t.cpu.regRead(6), (uint32_t)0x0207);  // PC past LDA #$99
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x99);     // A = $99
}

TEST_CASE(gs02_lbne_offset_base) {
    TestFixture t;
    // LBNE at $0202 with offset $0010: target = $0203 + 1 + $0010 = $0214
    t.pokeProgram(0x0200, {
        0xA9, 0x01,        // LDA #$01 (Z clear)
        0xD3, 0x10, 0x00   // LBNE +$0010
    });
    t.poke(0x0214, 0xA9);
    t.poke(0x0215, 0x55);
    t.step(3);
    ASSERT_EQ(t.cpu.regRead(6), (uint32_t)0x0216);
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x55);
}

TEST_CASE(gs02_lbra_offset_base) {
    TestFixture t;
    // LBRA at $0200 with offset $0010: target = $0201 + 1 + $0010 = $0212
    t.pokeProgram(0x0200, {
        0x83, 0x10, 0x00   // LBRA +$0010
    });
    t.poke(0x0212, 0xA9);  // LDA #$77 at target $0212
    t.poke(0x0213, 0x77);
    t.step(2);
    ASSERT_EQ(t.cpu.regRead(6), (uint32_t)0x0214);
    ASSERT_EQ(t.cpu.regRead(0), (uint32_t)0x77);
}

TEST_CASE(gs02_disasm_entry) {
    TestFixture t;

    // Test a relative branch instruction: BNE $0210 at $0200 (offset is 14 bytes)
    t.pokeProgram(0x0200, {0xD0, 0x0E}); // BNE $0210
    DisasmEntry entry;
    int bytes = t.cpu.disassembleEntry(&t.bus, 0x0200, &entry);
    ASSERT_EQ(bytes, 2);
    ASSERT_EQ(entry.addr, (uint32_t)0x0200);
    ASSERT_EQ(entry.mnemonic, "BNE");
    ASSERT_EQ(entry.operands, "$0210");
    ASSERT_EQ(entry.complete, "BNE $0210");
    ASSERT(entry.isBranch);
    ASSERT(!entry.isCall);
    ASSERT(!entry.isReturn);
    ASSERT_EQ(entry.targetAddr, (uint32_t)0x0210);

    // Test JSR $0300 (0x20 0x00 0x03)
    t.pokeProgram(0x0220, {0x20, 0x00, 0x03}); // JSR $0300
    DisasmEntry entry2;
    bytes = t.cpu.disassembleEntry(&t.bus, 0x0220, &entry2);
    ASSERT_EQ(bytes, 3);
    ASSERT_EQ(entry2.mnemonic, "JSR");
    ASSERT_EQ(entry2.operands, "$0300");
    ASSERT(entry2.isCall);
    ASSERT(!entry2.isBranch);
    ASSERT_EQ(entry2.targetAddr, (uint32_t)0x0300);

    // Test BBR0 $02,$0240
    t.pokeProgram(0x0230, {0x0F, 0x02, 0x0D});
    DisasmEntry entry3;
    bytes = t.cpu.disassembleEntry(&t.bus, 0x0230, &entry3);
    ASSERT_EQ(bytes, 3);
    ASSERT_EQ(entry3.mnemonic, "BBR0");
    ASSERT(entry3.isBranch);
    ASSERT_EQ(entry3.targetAddr, (uint32_t)0x0240);
}


// decodeEntry() (used per step while a debugger is attached) must agree with
// disassembleEntry() on length, flags, branch/call target and stack effect,
// and the stack effect must match the disassembled mnemonic.
TEST_CASE(gs02_decode_entry_matches_disassembly) {
    MOS45GS02 cpu;
    auto expectedStackOp = [](const std::string& mn) {
        if (mn == "PHA") return StackOp::PUSH_A;
        if (mn == "PHX") return StackOp::PUSH_X;
        if (mn == "PHY") return StackOp::PUSH_Y;
        if (mn == "PHZ") return StackOp::PUSH_Z;
        if (mn == "PHP") return StackOp::PUSH_P;
        if (mn == "PLA" || mn == "PLX" || mn == "PLY" || mn == "PLZ" || mn == "PLP") return StackOp::PULL;
        if (mn == "BRK") return StackOp::BRK;
        return StackOp::NONE;
    };
    const uint8_t operands[][3] = { {0x00, 0x00, 0x00}, {0x7F, 0x12, 0x34}, {0x80, 0xFF, 0x80}, {0xFE, 0xFF, 0xFF} };
    for (int op = 0; op < 256; op++) {
        for (const auto& o : operands) {
            FlatMemoryBus bus("system", 16);
            bus.write8(0x2000, (uint8_t)op);
            for (int i = 0; i < 3; i++) bus.write8(0x2001 + i, o[i]);
            DisasmEntry full, lite;
            cpu.disassembleEntry(&bus, 0x2000, &full);
            cpu.decodeEntry(&bus, 0x2000, &lite);
            if (lite.bytes != full.bytes || lite.targetAddr != full.targetAddr)
                printf("    op=$%02X '%s': bytes %d/%d target $%X/$%X\n", op, full.complete.c_str(),
                       lite.bytes, full.bytes, lite.targetAddr, full.targetAddr);
            ASSERT_EQ(lite.bytes, full.bytes);
            ASSERT_EQ(lite.isCall, full.isCall);
            ASSERT_EQ(lite.isReturn, full.isReturn);
            ASSERT_EQ(lite.isBranch, full.isBranch);
            ASSERT_EQ(lite.targetAddr, full.targetAddr);
            ASSERT(lite.stackOp == full.stackOp);
            ASSERT(full.stackOp == expectedStackOp(full.mnemonic));
        }
    }
    // Prefixed forms take the full path
    FlatMemoryBus bus("system", 16);
    const uint8_t ldq[] = { 0x42, 0x42, 0xAD, 0x00, 0x20 };  // LDQ $2000
    for (int i = 0; i < 5; i++) bus.write8(0x3000 + i, ldq[i]);
    DisasmEntry full, lite;
    cpu.disassembleEntry(&bus, 0x3000, &full);
    cpu.decodeEntry(&bus, 0x3000, &lite);
    ASSERT_EQ(lite.bytes, full.bytes);
    ASSERT_EQ(lite.bytes, 5);
}

// #4: instruction timing (40 MHz from MEGAcyc, checked in GHDL)
TEST_CASE(gs02_timing_fast) {
    TestFixture t;   // the CPU starts with the 40.5 MHz timing
    t.pokeProgram(0x0200, {
        0xA9, 0x01,             // LDA #$01           2
        0xAD, 0x34, 0x12,       // LDA $1234          5
        0x42, 0x42, 0xA5, 0x12, // LDQ $12            1+1+8
        0xEA, 0xB2, 0x12,       // LDA [$12],Z        1+9 (GHDL; MEGAcyc 1+12)
        0xF0, 0x00,             // BEQ (taken, +0)    2+2 (A = 0)
        0xD0, 0x00,             // BNE (not taken)    2
    });
    ASSERT_EQ(t.cpu.step(), 2);
    ASSERT_EQ(t.cpu.step(), 5);
    ASSERT_EQ(t.cpu.step(), 10);
    ASSERT_EQ(t.cpu.step(), 10);
    ASSERT_EQ(t.cpu.step(), 4);
    ASSERT_EQ(t.cpu.step(), 2);
    ASSERT_EQ(t.cpu.regRead(6), (uint32_t)0x0210);
}

TEST_CASE(gs02_timing_slow_and_c65) {
    TestFixture t;
    t.cpu.setTiming(MOS45GS02::Timing::Slow);   // 1/2 MHz: 6502 cycles
    t.cpu.regWrite(1, 0x01);                     // X = 1
    t.pokeProgram(0x0200, {
        0xBD, 0x00, 0x10,       // LDA $1000,X        4
        0xBD, 0xFF, 0x10,       // LDA $10FF,X        4 (gs4510.vhdl: no page penalty)
        0x9D, 0xFF, 0x10,       // STA $10FF,X        5
        0x42,                   // NEG                0 (Graham's table: a KIL slot)
    });
    ASSERT_EQ(t.cpu.step(), 4);
    ASSERT_EQ(t.cpu.step(), 4);
    ASSERT_EQ(t.cpu.step(), 5);
    ASSERT_EQ(t.cpu.step(), 0);

    // A taken branch to another page than the next instruction's: +1, +1
    t.cpu.regWrite(6, 0x02F0);
    t.pokeProgram(0x02F0, { 0xF0, 0x20 });       // BEQ $0312 (memory is 0: Z set)
    ASSERT_EQ(t.cpu.step(), 4);
    ASSERT_EQ(t.cpu.regRead(6), (uint32_t)0x0312);
    t.cpu.regWrite(6, 0x0300);
    t.pokeProgram(0x0300, { 0x80, 0x10 });       // BRA $0312: 2 + 1
    ASSERT_EQ(t.cpu.step(), 3);

    t.cpu.setTiming(MOS45GS02::Timing::C65);    // 3.5 MHz: 65CE02 cycles
    t.pokeProgram(0x0312, {
        0x42, 0x42, 0xA5, 0x12, // LDQ $12            2+2+3 (each byte from the 4502 column)
        0xEA,                   // NOP                1
        0xBD, 0xFF, 0x10,       // LDA $10FF,X        4 (no page penalty)
    });
    ASSERT_EQ(t.cpu.step(), 7);
    ASSERT_EQ(t.cpu.step(), 1);
    ASSERT_EQ(t.cpu.step(), 4);
    // Taken branches cost nothing more at 3.5 MHz; BIT abs is 4 (the VHDL)
    t.pokeProgram(0x031A, { 0xF0, 0x40, });           // BEQ $035C (A = 0: Z set)
    t.cpu.regWrite(0, 0);
    t.cpu.regWrite(7, t.cpu.regRead(7) | 0x02);
    ASSERT_EQ(t.cpu.step(), 2);
    t.pokeProgram(0x035C, { 0x2C, 0x00, 0x10 });      // BIT $1000
    ASSERT_EQ(t.cpu.step(), 4);
}

// Every opcode and its Q / far forms as gs4510.vhdl runs them, from a GHDL
// simulation (tests/45gs02/ghdl): the program it ran, run here at each speed,
// each measured instruction's cycles (40.5 MHz clocks; 1 and 3.5 MHz cycles)
// and, at 40.5 MHz, the clocks it leaves chip RAM free (busFree)
TEST_CASE(gs02_timing_every_form_ghdl) {
    struct Row { std::string name; int fast, slow, c65; std::string bus; };
    std::map<uint16_t, Row> rows;
    std::ifstream csv("tests/45gs02/ghdl/timings.csv");
    ASSERT(csv.good());
    std::string line;
    std::getline(csv, line);
    while (std::getline(csv, line)) {
        const size_t q = line.find('"', 1);
        Row r; r.name = line.substr(1, q - 1);
        std::vector<std::string> f;
        std::stringstream ss(line.substr(q + 2));
        for (std::string x; std::getline(ss, x, ',');) f.push_back(x);
        ASSERT_EQ((int)f.size(), 8);
        r.fast = std::stoi(f[2]); r.slow = std::stoi(f[3]); r.c65 = std::stoi(f[5]); r.bus = f[7];
        rows[(uint16_t)std::stoi(f[1], nullptr, 16)] = r;
    }
    ASSERT_EQ((int)rows.size(), 372);
    const MOS45GS02::Timing timings[3] = { MOS45GS02::Timing::Fast, MOS45GS02::Timing::Slow, MOS45GS02::Timing::C65 };
    int bad = 0;
    for (auto timing : timings) {
        TestFixture t;
        std::ifstream hex("tests/45gs02/ghdl/program.hex");
        ASSERT(hex.good());
        while (std::getline(hex, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::stringstream ss(line);
            std::string a; ss >> a;
            uint32_t addr = (uint32_t)std::stoul(a, nullptr, 16);
            for (std::string b; ss >> b;) t.poke((uint16_t)addr++, (uint8_t)std::stoul(b, nullptr, 16));
        }
        t.cpu.setTiming(timing);
        for (int r = 0; r < 4; r++) t.cpu.regWrite(r, 0);
        t.cpu.regWrite(4, 0); t.cpu.regWrite(5, 0x01F0); t.cpu.regWrite(7, 0x04); t.cpu.regWrite(6, 0x1000);
        int seen = 0;
        for (int i = 0; i < 20000; i++) {
            const uint16_t pc = (uint16_t)t.cpu.regRead(6);
            const int cyc = t.cpu.step();
            if ((uint16_t)t.cpu.regRead(6) == pc) break;          // the closing JMP *
            auto it = rows.find(pc);
            if (it == rows.end()) continue;
            seen++;
            const Row& r = it->second;
            int want = timing == MOS45GS02::Timing::Fast ? r.fast : timing == MOS45GS02::Timing::Slow ? r.slow : r.c65;
            const int got = cyc + ((r.name == "BRK imp" && timing != MOS45GS02::Timing::Fast) ? 7 : 0);  // the machine's slow interrupt
            if (got != want) { printf("    %s (timing %d): %d, GHDL %d\n", r.name.c_str(), (int)timing, got, want); bad++; }
            if (timing == MOS45GS02::Timing::Fast) {
                uint32_t free = 0;
                for (size_t k = 0; k < r.bus.size(); k++) if (r.bus[k] == '.') free |= 1u << k;
                if (t.cpu.busFree() != free) { printf("    %s: free $%X, GHDL $%X\n", r.name.c_str(), t.cpu.busFree(), free); bad++; }
            }
        }
        ASSERT_EQ(seen, 372);
    }
    ASSERT_EQ(bad, 0);
}

// IRQ and NMI entry as gs4510.vhdl takes them, from a GHDL simulation
// (tests/45gs02/ghdl, irqgen.py): its program run here at 40.5 MHz with the
// line asserted where its test bench asserted it (as the armed instruction
// ends: latched for the next decode if that instruction ended in
// InstructionFetch, else for the one after), each interrupt taken after the
// same instruction, in the same clocks (8 from a decode, 7 from
// InstructionFetch). A single-cycle instruction, prefixes included, keeps
// the next decode from taking one until an implied or immediate one runs.
// A line that falls on an InstructionFetch clock itself is latched too late
// for it and costs the decode path's 8; mmsim decides per instruction, takes
// any line seen by then as pending in InstructionFetch, and gives 7.
TEST_CASE(gs02_interrupts_ghdl) {
    struct Row { std::string name; bool nmi; uint16_t after; int entry; };
    std::map<uint16_t, Row> rows;                   // by armed PC
    std::ifstream csv("tests/45gs02/ghdl/interrupts.csv");
    ASSERT(csv.good());
    std::string line;
    std::getline(csv, line);
    while (std::getline(csv, line)) {
        const size_t q = line.find('"', 1);
        Row r; r.name = line.substr(1, q - 1);
        std::vector<std::string> f;
        std::stringstream ss(line.substr(q + 2));
        for (std::string x; std::getline(ss, x, ',');) f.push_back(x);
        ASSERT_EQ((int)f.size(), 11);
        r.nmi = f[0] == "NMI";
        r.after = (uint16_t)std::stoul(f[3], nullptr, 16);
        r.entry = std::stoi(f[4]);
        rows[(uint16_t)std::stoul(f[2], nullptr, 16)] = r;
    }
    ASSERT_EQ((int)rows.size(), 66);
    TestFixture t;
    std::ifstream hex("tests/45gs02/ghdl/irqprogram.hex");
    ASSERT(hex.good());
    while (std::getline(hex, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::stringstream ss(line);
        std::string a; ss >> a;
        uint32_t addr = (uint32_t)std::stoul(a, nullptr, 16);
        for (std::string b; ss >> b;) t.poke((uint16_t)addr++, (uint8_t)std::stoul(b, nullptr, 16));
    }
    t.cpu.setTiming(MOS45GS02::Timing::Fast);
    for (int r = 0; r < 4; r++) t.cpu.regWrite(r, 0);
    t.cpu.regWrite(4, 0); t.cpu.regWrite(5, 0x01F0); t.cpu.regWrite(7, 0x04); t.cpu.regWrite(6, 0x1000);
    const Row* armed = nullptr;     // waiting to assert
    const Row* active = nullptr;    // asserted, not yet taken
    bool onFetchClock = false;      // asserted on the armed instruction's InstructionFetch clock
    uint16_t lastPc = 0;
    int seen = 0, bad = 0;
    for (int i = 0; i < 20000; i++) {
        const uint16_t pc = (uint16_t)t.cpu.regRead(6);
        const int cyc = t.cpu.step();
        if (t.cpu.lastStepKind() == MOS45GS02::StepKind::Interrupt) {
            if (!active) { printf("    unexpected interrupt at $%04X\n", pc); bad++; continue; }
            seen++;
            const int want = active->entry - (onFetchClock && lastPc == active->after ? 1 : 0);
            if (lastPc != active->after || cyc != want) {
                printf("    %s: after $%04X in %d, GHDL after $%04X in %d\n", active->name.c_str(),
                       lastPc, cyc, active->after, active->entry);
                bad++;
            }
            t.cpu.setIrqLine(false);
            active = nullptr;
            continue;
        }
        if ((uint16_t)t.cpu.regRead(6) == pc) break;          // the closing JMP *
        lastPc = pc;
        t.cpu.setNmiLine(false);                               // (an 8-clock pulse: one edge)
        if (armed) {
            (armed->nmi ? (void)t.cpu.setNmiLine(true) : (void)t.cpu.setIrqLine(true));
            active = armed; armed = nullptr;
        }
        auto it = rows.find(pc);
        if (it != rows.end()) {
            if (t.cpu.endedInFetch()) {
                (it->second.nmi ? (void)t.cpu.setNmiLine(true) : (void)t.cpu.setIrqLine(true));
                active = &it->second;
                onFetchClock = true;
            } else {
                armed = &it->second;
                onFetchClock = false;
            }
        }
    }
    ASSERT_EQ(seen, 66);
    ASSERT_EQ(bad, 0);
}

// Below 40.5 MHz an IRQ/NMI is charged 7 cycles with SLIEN ($D710 bit 1), and
// one taken at a decode charges the opcode it pre-empts as well (a GHDL run
// at 1 and 3.5 MHz: interrupts.csv's aborted_ columns), at least 1; one taken
// in InstructionFetch charges no opcode
TEST_CASE(gs02_interrupt_slow_charges) {
    auto irq = [](MOS45GS02::Timing timing, bool slien, std::initializer_list<uint8_t> prog) {
        TestFixture t;
        t.pokeProgram(0x1000, prog);
        t.poke(0xFFFE, 0x00); t.poke(0xFFFF, 0x60);
        t.cpu.regWrite(6, 0x1000); t.cpu.regWrite(5, 0x01F0); t.cpu.regWrite(7, 0x00);
        t.cpu.setTiming(timing);
        t.cpu.setSlowInterrupts(slien);
        t.cpu.step();                                // the first instruction
        t.cpu.setIrqLine(true);
        const int c = t.cpu.step();                  // the interrupt, before the second
        ASSERT(t.cpu.lastStepKind() == MOS45GS02::StepKind::Interrupt);
        return c;
    };
    using T = MOS45GS02::Timing;
    ASSERT_EQ(irq(T::Slow, true, { 0xA9, 0x00, 0xAD, 0x00, 0x30 }), 11);   // LDA # | LDA abs: 7 + 4
    ASSERT_EQ(irq(T::Slow, true, { 0xA9, 0x00, 0xEE, 0x00, 0x30 }), 13);   // | INC abs: 7 + 6
    ASSERT_EQ(irq(T::C65, true, { 0xA9, 0x00, 0xEE, 0x00, 0x30 }), 12);    // 3.5 MHz: 7 + 5
    ASSERT_EQ(irq(T::Slow, false, { 0xA9, 0x00, 0xA9, 0x00 }), 2);          // no SLIEN: LDA # only
    ASSERT_EQ(irq(T::Slow, true, { 0xA9, 0x00, 0x42, 0x42, 0xAD, 0x00, 0x30 }), 8);  // NEG (0): 7 + 1
    ASSERT_EQ(irq(T::Slow, true, { 0x48, 0xA9, 0x00 }), 7);                  // after PHA (InstructionFetch)
    ASSERT_EQ(irq(T::Fast, true, { 0x48, 0xA9, 0x00 }), 7);                  // 40.5 MHz: clocks
    ASSERT_EQ(irq(T::Fast, true, { 0xA9, 0x00, 0xA9, 0x00 }), 8);
}

// reg_addr after each 4502 opcode, as gs4510.vhdl's states leave it (mode_lut,
// 4502 half): the operand's address; unchanged for implied and immediate
// (no Cycle2); Cycle2's operand byte in the low half for 8-bit branches,
// BBR/BBS and PHW #; the offset for 16-bit branches; the target for jumps;
// the high byte's address for the word read-modify-writes
TEST_CASE(gs02_reg_addr_every_opcode) {
    static const char* const MODE[256] = {
        "impl", "InnX", "impl", "impl", "nn", "nn", "nn", "nn",
        "impl", "immnn", "A", "impl", "nnnn", "nnnn", "nnnn", "nnrr",
        "rr", "InnY", "InnZ", "rrrr", "nn", "nnX", "nnX", "nn",
        "impl", "nnnnY", "impl", "impl", "nnnn", "nnnnX", "nnnnX", "nnrr",
        "nnnn", "InnX", "Innnn", "InnnnX", "nn", "nn", "nn", "nn",
        "impl", "immnn", "A", "impl", "nnnn", "nnnn", "nnnn", "nnrr",
        "rr", "InnY", "InnZ", "rrrr", "nnX", "nnX", "nnX", "nn",
        "impl", "nnnnY", "impl", "impl", "nnnnX", "nnnnX", "nnnnX", "nnrr",
        "impl", "InnX", "impl", "impl", "nn", "nn", "nn", "nn",
        "impl", "immnn", "A", "impl", "nnnn", "nnnn", "nnnn", "nnrr",
        "rr", "InnY", "InnZ", "rrrr", "nnX", "nnX", "nnX", "nn",
        "impl", "nnnnY", "impl", "impl", "impl", "nnnnX", "nnnnX", "nnrr",
        "impl", "InnX", "immnn", "nnnn", "nn", "nn", "nn", "nn",
        "impl", "immnn", "A", "impl", "Innnn", "nnnn", "nnnn", "nnrr",
        "rr", "InnY", "InnZ", "rrrr", "nnX", "nnX", "nnX", "nn",
        "impl", "nnnnY", "impl", "impl", "InnnnX", "nnnnX", "nnnnX", "nnrr",
        "rr", "InnX", "InnSPY", "rrrr", "nn", "nn", "nn", "nn",
        "impl", "immnn", "impl", "nnnnX", "nnnn", "nnnn", "nnnn", "nnrr",
        "rr", "InnY", "InnZ", "rrrr", "nnX", "nnX", "nnY", "nn",
        "impl", "nnnnY", "impl", "nnnnY", "nnnn", "nnnnX", "nnnnX", "nnrr",
        "immnn", "InnX", "immnn", "immnn", "nn", "nn", "nn", "nn",
        "impl", "immnn", "impl", "nnnn", "nnnn", "nnnn", "nnnn", "nnrr",
        "rr", "InnY", "InnZ", "rrrr", "nnX", "nnX", "nnY", "nn",
        "impl", "nnnnY", "impl", "nnnnX", "nnnnX", "nnnnX", "nnnnY", "nnrr",
        "immnn", "InnX", "immnn", "nn", "nn", "nn", "nn", "nn",
        "impl", "immnn", "impl", "nnnn", "nnnn", "nnnn", "nnnn", "nnrr",
        "rr", "InnY", "InnZ", "rrrr", "nn", "nnX", "nnX", "nn",
        "impl", "nnnnY", "impl", "impl", "nnnn", "nnnnX", "nnnnX", "nnrr",
        "immnn", "InnX", "InnSPY", "nn", "nn", "nn", "nn", "nn",
        "impl", "immnn", "impl", "nnnn", "nnnn", "nnnn", "nnnn", "nnrr",
        "rr", "InnY", "InnZ", "rrrr", "immnnnn", "nnX", "nnX", "nn",
        "impl", "nnnnY", "impl", "impl", "nnnn", "nnnnX", "nnnnX", "nnrr",
    };
    for (int op = 0; op < 256; op++) {
        TestFixture t;
        t.pokeProgram(0x0200, {(uint8_t)op, 0x34, 0x12});
        t.cpu.regWrite(1, 5); t.cpu.regWrite(2, 7); t.cpu.regWrite(3, 3);
        t.cpu.regWrite(5, 0x01F0);
        t.poke(0x34, 0x78); t.poke(0x35, 0x56);           // ($34)
        t.poke(0x39, 0x21); t.poke(0x3A, 0x43);           // ($34,X)
        t.poke(0x224, 0x68); t.poke(0x225, 0x24);         // ($34,SP)
        t.poke(0x1234, 0x56); t.poke(0x1235, 0x34);       // ($1234)
        t.poke(0x1239, 0x9A); t.poke(0x123A, 0x78);       // ($1234,X)
        t.cpu.setRegAddr(0xABCD);
        t.step();
        const std::string m = MODE[op];
        int want;
        if (m == "impl" || m == "A" || m == "immnn") want = 0xABCD;
        else if (m == "rr" || m == "nnrr" || m == "immnnnn") want = 0xAB34;
        else if (m == "rrrr") want = 0x1234;
        else if (m == "nn") want = 0x0034;
        else if (m == "nnX") want = 0x0039;
        else if (m == "nnY") want = 0x003B;
        else if (m == "nnnn") want = 0x1234;
        else if (m == "nnnnX") want = 0x1239;
        else if (m == "nnnnY") want = 0x123B;
        else if (m == "InnX") want = 0x4321;
        else if (m == "InnY") want = 0x567F;
        else if (m == "InnZ") want = 0x567B;
        else if (m == "InnSPY") want = 0x246F;
        else want = (int)t.cpu.pc();                      // Innnn, InnnnX: the target
        if (op == 0x20 || op == 0x4C || op == 0x63) want = (int)t.cpu.pc();
        if (op == 0xC3 || op == 0xE3 || op == 0xCB || op == 0xEB) want++;
        if ((int)t.cpu.regAddr() != want)
            printf("  op $%02X (%s): reg_addr $%04X, want $%04X\n", op, m.c_str(), t.cpu.regAddr(), want);
        ASSERT_EQ((int)t.cpu.regAddr(), want);
    }
}
