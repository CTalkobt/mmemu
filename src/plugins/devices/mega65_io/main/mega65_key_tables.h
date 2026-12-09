#pragma once
#include <cstdint>

/**
 * The MEGA65's typing event tables, from matrix_to_ascii.vhdl (mega65-core):
 * what the hardware keyboard scanner queues at $D610 (ASCII) and $D619
 * (PETSCII) for each of the 72 keys.
 *
 * Key numbers are the C65 matrix positions: CIA1 port A line * 8 + port B
 * bit for the 64 C64 keys (A = 10, LSHIFT = 15, RETURN = 1), then the C65
 * row: NO SCROLL 64, TAB 65, ALT 66, HELP 67, F9 68, F11 69, F13 70, ESC 71.
 * These are also the codes written to the virtual key registers $D615-$D617.
 */

/** Modifier bits, as $D611 and $D60A report them. */
enum Mega65Bucky : uint8_t {
    M65_BUCKY_LSHIFT = 0x01,
    M65_BUCKY_RSHIFT = 0x02,
    M65_BUCKY_CTRL   = 0x04,
    M65_BUCKY_MEGA   = 0x08,
    M65_BUCKY_ALT    = 0x10,
    M65_BUCKY_NOSCRL = 0x20,
    M65_BUCKY_CAPS   = 0x40,
};

/** Number of keys the scanner sees (8x8 C64 matrix plus the C65 row). */
constexpr int M65_KEY_COUNT = 72;

/** The modifier bit a key number drives, or 0 for a typing key. */
uint8_t mega65BuckyForKey(int keyNum);

struct Mega65TypingCode {
    bool    valid;    ///< false: the key makes no typing event
    uint8_t ascii;    ///< $D610 value; $FF where the ASCII table has no code
    uint8_t petscii;  ///< $D619 value
};

/**
 * The typing event for `keyNum` going down, as matrix_to_ascii.vhdl makes it.
 * @param bucky          current modifier state (Mega65Bucky bits)
 * @param cursorUpLeft   the cursor UP or LEFT key is held (forces the shifted set)
 * @param disableMods    $D611 bit 7: modifiers don't select a table
 */
Mega65TypingCode mega65TypingCode(int keyNum, uint8_t bucky, bool cursorUpLeft, bool disableMods);
