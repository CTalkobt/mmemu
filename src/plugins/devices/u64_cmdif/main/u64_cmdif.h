#pragma once

#include "libdevices/main/io_handler.h"
#include "libdevices/main/c64_cartridge.h"
#include "libdevices/main/isignal_line.h"
#include <array>
#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class IecDrive;
class HttpTarget;
class NetworkTarget;

/**
 * A reply from a command target: data for the response queue, whether it
 * is the last part, and text for the status queue.
 */
struct UciReply {
    std::vector<uint8_t> data;
    bool last = true;
    std::string status;
    /** Set by a target that answers later (command_defer): the interface
     *  stays in Command Busy and asks the target's poll() until it is done. */
    bool deferred = false;
};

/**
 * What the targets share with the Ultimate around them: the host directory
 * the DOS sees as a volume, the home directory, the clock and the REU.
 */
struct UciHost {
    std::string root;               // the host directory behind the volume ("" = none)
    std::string volume = "Usb0";    // its name in the Ultimate's root ("/Usb0/")
    std::string home = "/Usb0/";    // DOS_CMD_COPY_HOME_PATH
    int64_t rtcOffset = 0;          // seconds added to the host's clock (DOS_CMD_SET_TIME)
    std::function<std::vector<uint8_t>*()> reuRam;   // the fitted REU's RAM, or null
    IecDrive* drives[2] = {nullptr, nullptr};        // drives A and B
    IecDrive* softIec = nullptr;                     // the Software IEC drive
    int softIecMode = 0;                             // the menu's "IEC Drive": 0 UCI only, 1 enabled, 2 disabled
    IBus* dma = nullptr;                             // the C64's memory as a DMA transfer sees it
    int lastMounted = -1;                            // C1541::last_mounted_drive
    time_t now() const { return time(nullptr) + (time_t)rtcOffset; }
};

/**
 * A command target (1541ultimate software/io/command_interface/
 * command_target.h). The base is the empty target: IDENTIFY answers
 * "NO TARGET", everything else "21,UNKNOWN COMMAND".
 */
class UciTarget {
public:
    virtual ~UciTarget() = default;
    /** cmd[0] is the target byte, cmd[1] the command. */
    virtual void command(const std::vector<uint8_t>& cmd, UciReply& r);
    /** The next part after the C64 accepted one (get_more_data). */
    virtual void more(UciReply& r) { r.status = "00,OK"; }
    /** A deferred command's reply (deferred_reply): false while it runs. */
    virtual bool poll(UciReply&) { return false; }
    /** The C64 aborted; `taken` is how many reply bytes it had read
     *  (command_intf.cc's abort_offset, the response pointer). */
    virtual void abort(int /*taken*/) {}
    /** The C64 was reset: the program talking to the target is gone. */
    virtual void c64Reset() {}
};

/**
 * The Ultimate Command Interface of the C64 Ultimate (#425): five
 * registers at $DF1B-$DF1F through which a C64 program sends commands to
 * the Ultimate's firmware and reads its replies.
 *
 * The registers follow the HDL (1541ultimate fpga/io/command_interface/
 * vhdl_source/command_protocol.vhd); the firmware's side, its dispatcher
 * and targets, follow software/io/command_interface/command_intf.cc and
 * software/filemanager/dos.cc. The firmware answers at once (on the
 * Ultimate it takes a moment, during which the state reads Command Busy).
 *
 * | Addr  | Read | Write |
 * |-------|------|-------|
 * | $DF1B | the Software IEC drive's device number (31: none) | - |
 * | $DF1C | status: 7 data, 6 status, 5-4 state, 3 error, 2 abort, 1 accepted, 0 new command | control: 7 DMA, 6 trigger, 5 IRQ, 3 clear error, 2 abort, 1 data accepted, 0 push command |
 * | $DF1D | $C9 ($49 with the IRQ on) | command byte |
 * | $DF1E | response data ($00 when there is none) | - |
 * | $DF1F | status data ($00 when there is none) | - |
 *
 * $DF18-$DF1A read $FF. The block answers only when the menu's Command
 * Interface setting is on ("enabled", off by default as in the firmware).
 * Queues: command 896 bytes (the last byte repeats), response 896, status
 * 256. The state: 00 idle, 01 busy, 10 data (last), 11 data (more).
 * The IRQ (control bit 5 with the push) is on in the data states, until a
 * response or status read or a data accept.
 *
 * Targets: 1 and 2 Ultimate DOS (each with its own path and file) on a
 * host directory ("root") seen as the volume "/Usb0/"; 3 the network
 * target (TCP and UDP sockets on the host's network, off until "uci
 * network on"); 4 the control target (identify and hardware info); 5 the
 * Software IEC target; 6 the HTTP target (requests over the same host
 * network). Network commands and HTTP exchanges run on worker threads, as
 * on the Ultimate, and the state reads Command Busy until they finish;
 * the rest finish at once. The DMA and trigger bits
 * (the Ultimate holding the C64 during a command) do nothing.
 */
class U64CommandInterface : public IOHandler {
public:
    U64CommandInterface();
    ~U64CommandInterface() override;

    static constexpr int CMD_SIZE = 896, RESP_SIZE = 896, STAT_SIZE = 256;

    // IOHandler
    void setName(const std::string& n) override { m_name = n; }
    const char* name() const override { return m_name.c_str(); }
    uint32_t baseAddr() const override { return m_base; }
    uint32_t addrMask() const override { return 0x07; }
    bool ioRead(IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioPeek(IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t val) override;
    void reset() override;
    void tick(uint64_t) override { finishDeferred(); }
    void setIrqLine(ISignalLine* l) override { m_irq = l; updateIrq(); }
    void setLinkedDevice(const char* as, IOHandler* dev) override;
    /** The bus DMA goes through; without one, the bus the C64's own
     *  accesses come in on (the C64's address space, as the Ultimate's
     *  cartridge-port DMA sees it, and as the REU's slot gives it). */
    /** Target 6, for tests (its certificate file). */
    HttpTarget* httpTarget() const { return m_http; }
    void setDmaBus(IBus* b) override { m_host.dma = b; m_dmaGiven = b != nullptr; }
    bool setOption(const std::string& key, const std::string& value, std::string& err) override;
    bool deviceCommand(const std::string& verb, const std::vector<std::string>& args, std::string& out) override;
    void getDeviceInfo(DeviceInfo& out) const override;

    /** The menu's Command Interface setting. */
    bool enabled() const { return m_enabled; }
    /** Whether it answers now: the setting, unless a cartridge rules it
     *  out (CART_UCI) or needs it (an EasyFlash: on at $DE18, CART_UCI_DE1C). */
    bool active() const { return (m_enabled || m_cartNeeds) && !m_cartOff; }
    /** A cartridge plugged in or out: the firmware's configure_cart moves
     *  the slot base ($DF18, or $DE18 for CART_UCI_DE1C) and switches the
     *  block on or off; without a cartridge the setting rules again. */
    bool setCartridge(IC64Cartridge* cart) override;
    uint8_t statusRegister() const;
    UciHost& host() { return m_host; }
    NetworkTarget& network() { return *m_net; }

private:
    void control(uint8_t v);
    void service();                          // the firmware's handle_event
    void copyResult(const UciReply& r);      // the reply into the queues, state 1x
    void handshakeReset();                   // HANDSHAKE_RESET
    void finishDeferred();                   // a deferred reply, once its target has it
    uint8_t softIecId() const;               // $DF1B: the Software IEC drive's number, 31 for none
    bool setSoftIec(const std::string& mode, std::string& err);
    void updateIrq();
    bool dataState() const { return (m_state & 2) != 0; }
    bool responseValid() const { return dataState() && !m_hsAbort && m_respPtr < m_respLen; }
    bool statusValid() const { return dataState() && !m_hsAbort && m_statPtr < m_statLen; }
    bool irqActive() const { return dataState() && m_irqEn; }
    std::string summary() const;

    std::string m_name = "UCI";
    ISignalLine* m_irq = nullptr;
    IOHandler* m_reu = nullptr;
    bool m_enabled = false;
    bool m_cartNeeds = false, m_cartOff = false;   // a cartridge's require/prohibit
    uint32_t m_base = 0xDF18;                      // slot_base: $DF18, or $DE18

    // command_protocol.vhd
    std::array<uint8_t, CMD_SIZE> m_cmd{};
    std::array<uint8_t, RESP_SIZE> m_resp{};
    std::array<uint8_t, STAT_SIZE> m_stat{};
    int m_cmdPtr = 0, m_respPtr = 0, m_statPtr = 0, m_respLen = 0, m_statLen = 0;
    uint8_t m_state = 0;
    bool m_error = false, m_hsNew = false, m_hsAcc = false, m_hsAbort = false;
    bool m_irqEn = false, m_freeze = false, m_trigger = false;

    // command_intf.cc
    UciHost m_host;
    std::array<std::unique_ptr<UciTarget>, 16> m_targets;
    NetworkTarget* m_net = nullptr;                // target 3
    HttpTarget* m_http = nullptr;                  // target 6
    bool m_dmaGiven = false;
    int m_target = -1;
    uint64_t m_commands = 0;
    bool m_deferred = false, m_deferredNoReply = false;   // a command its target answers later
};
