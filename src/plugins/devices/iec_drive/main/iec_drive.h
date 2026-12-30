#pragma once

#include "libdevices/main/io_handler.h"
#include "libdevices/main/iport_device.h"
#include "libdevices/main/isignal_line.h"
#include "plugins/devices/ieee488/main/cbm_host_dos.h"
#include "plugins/devices/ieee488/main/cbm_image_dos.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

/**
 * A Commodore serial-bus (IEC) disk drive at the line level: the drive's side
 * of the serial protocol (ATN, CLK, DATA; see "Commodore Peripheral Bus" /
 * the 1541 ROM), serving a host folder (the default) or a disk image through
 * the same DOS as the PET's IEEE-488 drive (CbmHostDos, CbmImageDos).
 *
 * The machine tells it what the computer drives (`setComputerLines`, true =
 * asserted, i.e. pulled low) and reads back what the bus carries
 * (`clkLine()`/`dataLine()`, true = released/high, as the computer's input
 * pins see them through the bus's wired AND). Time comes from `tick()` in
 * cycles of `setClockHz`.
 *
 * The drive talks back as a 1541 does: each bit is held ~60 us, a byte frame
 * waits up to 1 ms for the listener's acknowledgement, the last byte goes
 * with EOI, and a file that is not there is answered by never sending (the
 * computer's read times out: FILE NOT FOUND).
 *
 * With setFastSerial() it is a 1571 on the C128's fast serial bus (the
 * computer's CIA1 shift register, SRQ as its clock), as the C128 KERNAL
 * expects ($E33B-$E4D1): a computer that shifts out a byte just before
 * asserting ATN is fast; the drive answers with a byte of its own when it
 * is ready for the first command byte, so the KERNAL marks it fast ($0A1C).
 * Then data bytes outside ATN go through the shift registers in the same
 * handshake (the talker pulls CLK and shifts the byte; the listener pulls
 * DATA to acknowledge), and the burst commands ("U0" + bytes: read, write,
 * inquire disk) move whole sectors: a byte for each CLK toggle of the
 * computer (read), or for each CLK toggle of the drive (write), the status
 * when the computer pulls CLK after a written sector.
 */
class Drive1541;

class IecDrive : public IOHandler, public IPortDevice {
public:
    explicit IecDrive(int unit = 8);
    ~IecDrive() override;

    // IOHandler (no registers)
    const char* name() const override { return m_name.c_str(); }
    void        setName(const std::string& n) override { m_name = n; }
    uint32_t    baseAddr() const override { return 0; }
    uint32_t    addrMask() const override { return 0; }
    bool ioRead(IBus*, uint32_t, uint8_t*) override { return false; }
    bool ioWrite(IBus*, uint32_t, uint8_t) override { return false; }
    void reset() override;
    void tick(uint64_t cycles) override;
    void getDeviceInfo(DeviceInfo& out) const override;
    /**
     * Options: "unit" 8-11 (the drive's device number jumpers), "power"
     * on/off (off: it never answers and leaves the lines alone; on again
     * resets it), "type" 1541/1571/1581 (mounting an image sets it as the
     * C64 Ultimate's drives do: a D71 a 1571, a D81 a 1581, a D64 a 1541
     * unless the drive is a 1571), "mode" dos/true. In dos mode the type is
     * a label: the DOS reads any of D64, D71 and D81 and serves host folders.
     * In true mode Drive1541, with its CPU and the type's DOS ROM, answers in
     * its place: a 1541 or 1571 reads D64/G64/P64 (a 1571 D71/G71 too), a
     * 1581 D81; no host folders.
     */
    bool setOption(const std::string& key, const std::string& value, std::string& err) override;
    /** CLI "drives": no arguments, a line about this drive; "<name> <option> <value>" sets one. */
    bool deviceCommand(const std::string& verb, const std::vector<std::string>& args, std::string& out) override;
    int unit() const { return m_dos->unit(); }
    /** The DOS answering in dos mode (a host folder or the mounted image), for
     *  the C64 Ultimate's Software IEC target, which bypasses the bus. */
    ICbmDos& dos() { return *m_dos; }
    bool powered() const { return m_powered; }
    int driveType() const { return m_type; }
    bool imageMounted() const;
    bool trueDrive() const { return m_trueOn; }
    Drive1541* trueDriveDevice() const { return m_true.get(); }
    std::string statusLine() const;

    /** The parallel cable (#552): "parallel" is the computer's user port (a
     *  CIA port B), "pc2" its strobe in, "flag" its CIA FLAG out. Only a
     *  true 1541 or 1541-II takes the cable ("parallel on"). */
    IPortDevice* namedPort(const std::string& n) override { return n == "parallel" ? &m_userPort : nullptr; }
    ISignalLine* getSignalLine(const char* n) override { return std::string(n) == "pc2" ? &m_pc2 : nullptr; }
    void setSignalLine(const char* n, ISignalLine* line) override { if (std::string(n) == "flag") m_hostFlag = line; }

    bool mountDisk(int unit, const std::string& path) override;
    int defaultDiskUnit() const override;
    void ejectDisk(int unit) override;
    bool getDiskStatus(int unit, int& track, int& sector, bool& led) override;
    std::string getMountedDiskPath(int unit) override;

    /** The machine's clock, for the protocol's microsecond timings. */
    void setClockHz(uint32_t hz) override;

    /**
     * IPortDevice: the computer's side of the bus on a CIA port (C64 and C128
     * CIA2 port A). Bits 3-5 drive ATN, CLK and DATA through 7406 inverters
     * (a 1 pulls the line low); bits 6 and 7 read CLK and DATA.
     */
    uint8_t readPort() override;
    uint8_t peekPort() override;
    uint8_t dosReadPort() const {
        uint8_t v = 0x3F;
        if (clkLine())  v |= 0x40;
        if (dataLine()) v |= 0x80;
        return v;
    }
    void writePort(uint8_t v) override;
    void setDdr(uint8_t d) override;
    /** What the computer drives (true = asserted / pulled low). */
    void setComputerLines(bool atn, bool clk, bool data);
    /** The bus levels (true = high, released): what the computer reads. */
    bool clkLine() const  { return !(m_cClk || m_dClk); }
    bool dataLine() const { return !(m_cData || m_dData); }
    bool atnLine() const  { return !m_cAtn; }

    /** Make it a 1571 on fast serial: `toHost` shifts a byte into the
     *  computer's serial register. */
    void setFastSerial(std::function<void(uint8_t)> toHost);
    /** A byte the computer shifted out on fast serial. */
    void fastByteFromHost(uint8_t b);
    /** The computer announced fast serial for the current ATN sequence. */
    bool hostFast() const { return m_hostFast; }
    /** Load address of a `$` listing (Commodore drives send $0401). */
    void setDirectoryLoadAddress(uint16_t a) { m_host.setDirectoryLoadAddress(a); }

private:
    enum class St {
        Idle,            // not addressed: lines released
        RxWaitReady,     // listener: holding DATA, waiting for the talker to release CLK
        RxWaitStart,     // listener: DATA released, waiting for CLK (or EOI timeout)
        RxEoiAck,        // listener: acknowledging EOI with a DATA pulse
        RxBits,          // listener: sampling bits on CLK going high
        RxFrameEnd,      // listener: 8 bits in, waiting for CLK low to acknowledge
        Turnaround,      // to talker: waiting for the computer to release CLK
        TxStart,         // talker: holding CLK, waiting for the listener (DATA low) and Tbb
        TxWaitListener,  // talker: CLK released, waiting for DATA high
        TxEoiWait,       // talker: last byte: waiting for the EOI acknowledge (DATA low)
        TxEoiRelease,    // talker: ... and for DATA high again
        TxBitSetup,      // talker: CLK low, data bit on DATA
        TxBitValid,      // talker: CLK high, the bit valid
        TxFrame,         // talker: 8 bits out, waiting for DATA low (acknowledge)
        Silent,          // talker with nothing to send / after the last byte
        BurstArm,        // burst: waiting for the computer to release CLK
        BurstOut,        // burst read / inquire: a byte for each computer CLK toggle
        BurstIn,         // burst write: a byte for each drive CLK toggle
        BurstStatus,     // burst write: sector in, waiting for the computer to pull CLK
        BurstDone,       // burst write: status sent, waiting for CLK released
    };

    void enter(St s) { m_st = s; m_t0 = m_now; }
    double us() const { return (double)(m_now - m_t0) / m_cyclesPerUs; }
    void step();
    void atnStart();
    void atnEnd();
    void command(uint8_t b);
    void received(uint8_t b);
    bool busClk() const  { return m_cClk || m_dClk; }      // true = asserted
    bool busData() const { return m_cData || m_dData; }

    // An input bit floats high (the CIA's pull-up), so its 7406 pulls the
    // line low, as an output 1 does: with the DDR at 0 all three are asserted
    void portLines() {
        const uint8_t out = (uint8_t)((m_pra & m_ddr) | ~m_ddr);
        setComputerLines(out & 0x08, out & 0x10, out & 0x20);
    }
    uint8_t m_pra = 0, m_ddr = 0;    // the CIA port, when wired as an IPortDevice

    std::string m_name = "Drive8";
    bool m_powered = true;
    bool m_trueOn = false;                 // "mode true": m_true answers
    std::unique_ptr<Drive1541> m_true;
    uint32_t m_hostHz = 985248;
    bool setMode(bool trueDrive, std::string& err);
    bool setTrueModel(int model, std::string& err);
    void restartDos();
    int m_type = 1541;
    // The parallel cable
    bool m_parallel = false;
    ISignalLine* m_hostFlag = nullptr;
    bool cableLive() const { return m_parallel && m_trueOn && m_true && m_powered; }
    struct UserPort : IPortDevice {
        IecDrive* d = nullptr;
        uint8_t pr = 0, ddr = 0;
        uint8_t out() const { return (uint8_t)((pr & ddr) | ~ddr); }
        uint8_t readPort() override;
        uint8_t peekPort() override;
        void writePort(uint8_t v) override;
        void setDdr(uint8_t v) override;
    } m_userPort;
    struct Pc2 : ISignalLine {
        IecDrive* d = nullptr;
        bool level = true;
        bool get() const override { return level; }
        void set(bool l) override;
        void pulse() override { set(false); set(true); }
    } m_pc2;
    void wireCable();
    double m_cyclesPerUs = 1.0;
    uint64_t m_now = 0, m_t0 = 0;
    St m_st = St::Idle;

    // Lines (true = asserted)
    bool m_cAtn = false, m_cClk = false, m_cData = false;   // the computer
    bool m_dClk = false, m_dData = false;                   // the drive
    bool m_prevAtn = false;
    bool m_prevClk = false;

    // Bytes
    uint8_t m_byte = 0;
    int m_bits = 0;
    bool m_eoi = false;            // listener: EOI seen for this byte
    bool m_underAtn = false;       // the byte being received is a command

    // The DOS
    CbmHostDos m_host;
    CbmImageDos m_image;
    ICbmDos* m_dos = &m_host;
    bool m_imageMounted = false;
    bool m_listener = false, m_talker = false;
    bool m_lastWasOurListen = false, m_lastWasOurTalk = false;
    bool m_hasPending = false;
    uint8_t m_pendingByte = 0;
    int m_pendingStatus = 0;
    int m_pendingChannel = -1;
    uint8_t m_txByte = 0;
    bool m_txLast = false;

    // Fast serial (1571)
    std::function<void(uint8_t)> m_fastToHost;
    bool m_fastAnnounce = false;   // a byte from the computer before this ATN
    bool m_hostFast = false;       // this ATN sequence is fast
    bool m_burstClk = false;       // the computer's CLK at the last burst byte
    bool fast() const { return m_fastToHost && m_hostFast; }
    void startBurstSector();
    void fastload(const std::string& name);
};
