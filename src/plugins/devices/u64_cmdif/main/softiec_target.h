#pragma once

#include "u64_cmdif.h"
#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

class ICbmDos;

/**
 * The Ultimate's Software IEC target, command target 5 (1541ultimate
 * software/io/command_interface/softiec_target.cc, doc/uci_softiec_target
 * v1.0): a way into the Software IEC drive that bypasses the serial bus,
 * which the Ultimate's HyperSpeed KERNAL uses for LOAD, SAVE and its
 * channel calls.
 *
 * | Cmd | Name | Command | Reply, status |
 * |-----|------|---------|---------------|
 * | $01 | IDENTIFY | | "SOFTWARE IEC TARGET V1.0", "00,OK" |
 * | $10 | LOAD_SU | sa, verify, addr LE, -, name | the file's address LE; $00, or $01 not found |
 * | $11 | LOAD_EX | sa, verify | ; $00 + end address LE (load), $00/$80 (verify) |
 * | $12 | SAVE | verify, sa, start LE, end LE, name | ; $00, or $02 save error |
 * | $13 | OPEN | sa, -, name | none |
 * | $14 | CLOSE | sa | "00,OK" |
 * | $15 | CHKIN | sa | the first 32 bytes (more: 256 a part), no status |
 * | $16 | CHKOUT | sa, -, data ($Fx: open, $Ex: close) | "00,OK" |
 *
 * LOAD_EX and SAVE move the bytes to and from the C64's RAM as the
 * Ultimate's DMA does. A CHKIN's parts are read ahead; an abort returns the
 * bytes the C64 didn't read to the channel, so the next CHKIN gives them
 * again. With the drive disabled every command answers $05.
 *
 * The drive is the machine's "SoftIEC" IecDrive (a host folder, through
 * CbmHostDos), reached through its DOS's bus calls. Not modelled: the
 * firmware's partition and name commands ($20-$23), which answer $04 as an
 * unknown command does.
 */
class SoftIecTarget : public UciTarget {
public:
    explicit SoftIecTarget(UciHost& host) : m_host(host) {}

    void command(const std::vector<uint8_t>& cmd, UciReply& r) override;
    void more(UciReply& r) override;
    void abort(int taken) override;
    void c64Reset() override;

private:
    ICbmDos* drive();
    void openFile(int sa, const std::string& name);
    void closeFile(int sa);
    /** Read ahead until `n` bytes wait on the channel or the file ends. */
    void fill(int sa, size_t n);
    bool write(int sa, const uint8_t* data, size_t n);
    void prepare(size_t count, UciReply& r);
    static std::string nameAt(const std::vector<uint8_t>& cmd, size_t at);

    UciHost& m_host;
    struct Channel {
        std::deque<uint8_t> ahead;               // read from the DOS, not yet taken by the C64
        bool end = false;                        // the DOS has no more
    };
    std::array<Channel, 16> m_ch;
    int m_input = -1;                            // the channel a CHKIN reads
    size_t m_prepared = 0;                       // the bytes the last part offered
    uint16_t m_start = 0;                        // LOAD_SU's address for LOAD_EX
};
