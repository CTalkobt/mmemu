#pragma once
#include "libdevices/main/io_handler.h"
#include "libdevices/main/sample_queue.h"
#include "libmem/main/ibus.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

/**
 * MEGA65 audio DMA, as gs4510.vhdl has it: four channels that fetch samples
 * from chip RAM in the background and a stereo mix of them (cpu_pcm_left /
 * cpu_pcm_right).
 *
 *   $D711  bit 7 AUDEN (the mix goes to the audio output), 6 a fetch is
 *          waiting (read only), 5 AUD!WRBLK (stored), 4 NOMIX (stored),
 *          3 PWM/PDM (stored)
 *   $D712  bit 7 / 6 left / right clipped (read only), bit 1 swap left/right
 *   $D713  bits 7-4 IRQ flags of channels 0-3, bits 3-0 IRQ enables of 0-3
 *   $D714-$D717  IRQ offset (bits 15-8) of channels 0-3
 *   $D71C/$D71D  right volume of channels 0/1; $D71E/$D71F left of 2/3
 *
 *   Channel n at $D720 + 16n:
 *   +0  bit 7 enable, 6 repeat, 5 signed (flip the sample's sign bit),
 *       4 sine (the 32-step sine table), 3 stop, 2 sample_valid (read only),
 *       1-0 width: 00 low nybble, 01 high nybble, 10 8-bit, 11 16-bit
 *   +1-+3  base (loop) address; +4-+6 time base; +7-+8 top address (16 bits)
 *   +9  volume; +A-+C current address (takes effect on the +C write);
 *   +D-+F timing counter (takes effect on the +F write)
 *
 * Every clock of 40.5 MHz an enabled channel adds its time base to its
 * 24-bit timing counter; the clock after it carries, the next sample is due.
 * Channels 0/1 play left at their volume and right at their pan volume,
 * 2/3 the other way round. When the current address's low 16 bits reach
 * the top address the channel restarts at the base address (repeat) or
 * stops. Samples are fetched only while the CPU runs at 40 MHz.
 *
 * The mix (or with AUDEN clear, the CPU's $D6F8-$D6FB) is sampled at the
 * output rate into a stereo queue, the mixer's PCM inputs (pullStereo).
 */
class AudioDmaDevice : public IOHandler {
public:
    explicit AudioDmaDevice(uint32_t baseAddr = 0xD710);
    ~AudioDmaDevice() override = default;

    const char* name() const override { return m_name.c_str(); }
    uint32_t    baseAddr() const override { return m_base; }
    uint32_t    addrMask() const override { return 0x7F; }
    void setName(const std::string& n) override { m_name = n; }
    void setBaseAddr(uint32_t a) override { m_base = a; }

    /** Chip RAM, which the channels fetch from (24-bit addresses). */
    void setDmaBus(IBus* bus) override { m_bus = bus; }
    /** Output sample rate of pullStereo(). */
    void setSampleRate(int hz);
    /** The machine's clock in 40.5 MHz cycles; without it, tick() counts
     *  its cycles as clocks. */
    void setClock(std::function<uint64_t()> now) { m_now = std::move(now); }
    /** The machine's 40.5 MHz clock count, read directly: with it the
     *  machine calls sync() when nextEvent() is due instead of tick(), and
     *  register accesses catch up first. */
    void setClockSource(const uint64_t* clocks) { m_clockSrc = clocks; }
    /** The clock by which sync() must run: now while a channel plays or a
     *  fetch waits; while idle, a while ahead (the output only gets zeros). */
    uint64_t nextEvent() const { return m_nextEvent; }
    /** Catch up to the clock now. */
    void sync();
    /** Whether the CPU runs at 40 MHz now; without it, always. */
    void setFullSpeed(std::function<bool()> full) { m_fullSpeed = std::move(full); }
    /** Raises the CPU's internal IRQ (a channel reached its IRQ address). */
    void setIrq(std::function<void()> irq) { m_irq = std::move(irq); }

    void reset() override;
    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void tick(uint64_t cycles) override;
    void getDeviceInfo(DeviceInfo& out) const override;
    std::vector<std::string> deviceAliases() const override { return {"AUDIODMA", "MEGA65AUDIO"}; }

    /** Take up to `frames` stereo frames (L, R interleaved, -1..1). */
    int pullStereo(float* buffer, int frames);
    int sampleRate() const { return m_sampleRate; }

    /** The mix now (cpu_pcm_left / right, after the swap). */
    int16_t left() const;
    int16_t right() const;
    /** $D6F8-$D6FB (sdcardio.vhdl pcm_left / pcm_right, 16-bit little
     *  endian, left then right): the output while $D711 bit 7 is clear
     *  (audio_complex.vhdl pcm_selected). reg is 0-3. */
    uint8_t readPcm(int reg) const { return (uint8_t)((reg < 2 ? m_pcmL : m_pcmR) >> ((reg & 1) * 8)); }
    void writePcm(int reg, uint8_t val);
    /** The mixer's PCM inputs now (pcm_selected_left / right). */
    int16_t pcmSelectedLeft()  const { return m_enable ? left()  : m_pcmL; }
    int16_t pcmSelectedRight() const { return m_enable ? right() : m_pcmR; }
    /** A channel's sample now (audio_dma_current_value). */
    int16_t channelValue(int ch) const { return m_ch[ch].value; }
    /** Advance the channels by `clocks` 40.5 MHz cycles. */
    void advance(uint64_t clocks);

private:
    struct Channel {
        bool     enabled = false, repeat = false, isSigned = false, sine = false, stop = false;
        bool     valid = false;          // sample_valid: never reset
        uint8_t  width = 0;
        uint32_t base = 0x050000;        // 24 bits
        uint32_t timeBase = 0;           // 24 bits
        uint16_t top = 0;
        uint8_t  volume = 0, panVolume = 0;
        uint32_t addr = 0x050000;        // current address, 24 bits
        uint32_t addrSet = 0;            // +A-+C latch
        uint32_t counter = 0;            // timing counter, 24 bits
        bool     carry = false;          // its bit 24
        uint32_t counterSet = 0;         // +D-+F latch
        bool     pending = false, pendingMsb = false;
        int16_t  value = 0;
        bool     irqEnable = false, irqFlag = false;
        uint8_t  irqOffset = 0;
    };
    // The background fetch in flight (pending_dma_target), on the shadow RAM
    // from clock postAt
    struct Fetch { bool active = false; int ch = 0; bool msb = false; uint32_t addr = 0; uint64_t postAt = 0; };
    // The CPU's recent instructions: their clocks and which left chip RAM free
    struct BusWindow { uint64_t start = 0; uint32_t len = 0; uint32_t free = 0; };
    static constexpr size_t BUS_WINDOWS = 16;
public:
    /** The CPU's instruction about to be advanced: `clocks` long (at 40.5
     *  MHz), bit i of `freeMask` set if its clock i leaves chip RAM free
     *  (MOS45GS02::busFree). gs4510.vhdl (checked in GHDL): a fetch posted
     *  on the shadow RAM completes on the first free clock from then, its
     *  byte the clock after, and the next is posted two clocks later, so a
     *  fetch takes 3 clocks on an idle bus. Clocks no instruction covers
     *  (stalls, DMA jobs) are free. */
    void addCpuBus(uint32_t clocks, uint32_t freeMask);
    /** Whether addCpuBus would record anything: a channel is enabled or a
     *  fetch is waiting (the caller can skip working out the free mask). */
    bool needsCpuBus() const { return m_busy; }
    /** pending_dma_busy, for the F018 DMA, which pauses a copy or fill while
     *  a fetch is in flight (DMAgicCopyPauseForAudioDMA): only while it can
     *  complete (at 40 MHz), so a job below full speed never stalls. */
    bool fetchBusy() const { return m_fetch.active && !(m_fullSpeed && !m_fullSpeed()); }
private:

    void     dueSample(int ch);
    void     schedule();
    void     complete();
    void     checkTop(int ch);
    void     checkIrq(int ch);
    void     settle();
    uint64_t clocksToDue(const Channel& c) const;
    void     mix(int32_t& l, int32_t& r) const;
    void     readReg(uint32_t off, uint8_t* val) const;
    bool     writeReg(IBus* bus, uint32_t off, uint8_t val);
    bool     idle() const {
        if (m_fetch.active) return false;
        for (const auto& c : m_ch)
            if (c.enabled || c.pending) return false;
        return true;
    }
    bool     busFreeAt(uint64_t clk) const;
    // !idle(), kept by everything that can change it (reset, register
    // writes, sync, tick) so the machine can ask after every instruction
    bool     m_busy = false;
    uint64_t firstFree(uint64_t from, uint64_t until) const;
    uint64_t now() const { return m_clockSrc ? *m_clockSrc : m_now ? m_now() : 0; }

    uint32_t    m_base;
    std::string m_name{"Audio DMA"};
    IBus*       m_bus = nullptr;
    std::function<uint64_t()> m_now;
    std::function<bool()>     m_fullSpeed;
    std::function<void()>     m_irq;
    const uint64_t* m_clockSrc = nullptr;
    uint64_t    m_nextEvent = 0;
    uint64_t    m_lastClock = 0;
    uint64_t    m_clk = 0;          // the clocks advance() has run
    BusWindow   m_win[BUS_WINDOWS];
    size_t      m_winHead = 0;
    bool        m_clockSeen = false;

    Channel m_ch[4];
    Fetch   m_fetch;
    bool    m_enable = false;            // $D711 bit 7
    int16_t m_pcmL = 0, m_pcmR = 0;      // $D6F8-$D6FB
    bool    m_disableWrites = true;      // bit 5 (power-on 1)
    bool    m_noMix = false;             // bit 4
    bool    m_pwm = false;               // bit 3
    bool    m_swap = false;              // $D712 bit 1

    int         m_sampleRate = 44100;
    double      m_clocksPerSample = 40500000.0 / 44100;
    double      m_sampleClock = 0;       // clocks till the next output sample
    SampleQueue m_out;
};
