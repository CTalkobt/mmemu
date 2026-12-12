#include "key_register.h"
#include "libmem/main/ibus.h"

// Knock sequence lookup table: (first byte, second byte) -> personality mode
struct KnockSequence {
    uint8_t first;
    uint8_t second;
    IopersonalityMode mode;
};

static const KnockSequence KNOCK_SEQUENCES[] = {
    { 0x00, 0x00, IopersonalityMode::C64 },
    { 0xA5, 0x96, IopersonalityMode::C65 },
    { 0x47, 0x53, IopersonalityMode::MEGA65 },
    { 0x45, 0x54, IopersonalityMode::ETHERNET },
};

static const int KNOCK_SEQUENCE_COUNT = sizeof(KNOCK_SEQUENCES) / sizeof(KNOCK_SEQUENCES[0]);

KeyRegister::KeyRegister()
    : m_lastWritten(0)
    , m_currentPersonality(IopersonalityMode::C64)
{
}

KeyRegister::~KeyRegister()
{
}

bool KeyRegister::isValidSequence(uint8_t first, uint8_t second, IopersonalityMode& mode) const
{
    for (int i = 0; i < KNOCK_SEQUENCE_COUNT; ++i) {
        if (KNOCK_SEQUENCES[i].first == first && KNOCK_SEQUENCES[i].second == second) {
            mode = KNOCK_SEQUENCES[i].mode;
            return true;
        }
    }
    return false;
}

bool KeyRegister::ioRead(IBus* bus, uint32_t addr, uint8_t* val)
{
    if (addr != 0xD02F) return false;
    // $D02F read returns last written value (or 0 if nothing written)
    *val = m_lastWritten;
    return true;
}

bool KeyRegister::ioWrite(IBus* /*bus*/, uint32_t addr, uint8_t val)
{
    if (addr != 0xD02F) return false;
    // viciv.vhdl: every write goes back to C64 I/O, unless it completes a
    // knock with the write before it (reg_key); reg_key is then this one.
    // (Nothing exempts the hypervisor.)
    const uint8_t prev = m_lastWritten;
    m_lastWritten = val;
    IopersonalityMode mode = IopersonalityMode::C64;
    isValidSequence(prev, val, mode);
    setPersonality(mode);
    return true;
}

void KeyRegister::setPersonality(IopersonalityMode mode)
{
    if (mode == m_currentPersonality) return;
    m_currentPersonality = mode;
    if (m_personalityCallback) m_personalityCallback(mode);
}

void KeyRegister::reset()
{
    m_lastWritten = 0;
    m_currentPersonality = IopersonalityMode::C64;
}

void KeyRegister::tick(uint64_t cycles)
{
    // No clocking needed for KEY register
}
