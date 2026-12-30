#include "softiec_target.h"
#include "plugins/devices/iec_drive/main/iec_drive.h"
#include "libmem/main/ibus.h"
#include <algorithm>

namespace {
const char* const IDENTIFICATION = "SOFTWARE IEC TARGET V1.0";
const char* const ST_TEXT_OK = "00,OK";               // c_status_ok
// The target's own one-byte statuses
const std::string ST_OK("\x00", 1);
const std::string ST_NOT_FOUND("\x01", 1);
const std::string ST_SAVE_ERROR("\x02", 1);
const std::string ST_NO_INPUT("\x03", 1);
const std::string ST_UNKNOWN("\x04", 1);
const std::string ST_NOT_LOADED("\x05", 1);
}  // namespace

ICbmDos* SoftIecTarget::drive() {
    if (!m_host.softIec || m_host.softIecMode == 2) return nullptr;   // serves_uci()
    ICbmDos& d = m_host.softIec->dos();
    d.ensureInit();
    return &d;
}

std::string SoftIecTarget::nameAt(const std::vector<uint8_t>& cmd, size_t at) {
    std::string s;
    for (size_t i = at; i < cmd.size() && cmd[i]; ++i) s += (char)cmd[i];
    return s;
}

// ext_open_file: the name to the channel, as OPEN sends it under ATN
void SoftIecTarget::openFile(int sa, const std::string& name) {
    ICbmDos* d = drive();
    m_ch[(size_t)sa] = Channel{};
    const uint8_t u = (uint8_t)d->unit();
    d->listen(u);
    d->second((uint8_t)(0xF0 | sa));
    for (char c : name) d->ciout((uint8_t)c);
    d->unlsn();
}

void SoftIecTarget::closeFile(int sa) {
    ICbmDos* d = drive();
    m_ch[(size_t)sa] = Channel{};
    const uint8_t u = (uint8_t)d->unit();
    d->listen(u);
    d->second((uint8_t)(0xE0 | sa));
    d->unlsn();
}

void SoftIecTarget::fill(int sa, size_t n) {
    Channel& ch = m_ch[(size_t)sa];
    if (ch.end || ch.ahead.size() >= n) return;
    ICbmDos* d = drive();
    const uint8_t u = (uint8_t)d->unit();
    if (d->talk(u) == -2) {
        ch.end = true;
        return;
    }
    d->tksa((uint8_t)(0x60 | sa));
    while (ch.ahead.size() < n) {
        uint8_t b = 0;
        const int st = d->acptr(&b);
        if (st == -2 || (st >= 0 && (st & 0x02))) {   // nothing (a missing file, or past its end)
            ch.end = true;
            break;
        }
        ch.ahead.push_back(b);
        if (st >= 0 && (st & 0x40)) {                 // EOI: this was the last
            ch.end = true;
            break;
        }
    }
    d->untlk();
}

bool SoftIecTarget::write(int sa, const uint8_t* data, size_t n) {
    ICbmDos* d = drive();
    const uint8_t u = (uint8_t)d->unit();
    d->listen(u);
    d->second((uint8_t)(0x60 | sa));
    bool ok = true;
    for (size_t i = 0; i < n; ++i) {
        const int st = d->ciout(data[i]);
        if (st > 0) ok = false;
    }
    d->unlsn();
    return ok;
}

// prepare_data: up to `count` bytes of the input channel as the next part;
// the last part once the file has no more
void SoftIecTarget::prepare(size_t count, UciReply& r) {
    Channel& ch = m_ch[(size_t)m_input];
    fill(m_input, count + 1);                         // one more: whether this part is the last
    const size_t n = std::min(count, ch.ahead.size());
    r.data.assign(ch.ahead.begin(), ch.ahead.begin() + (long)n);
    r.last = ch.end && ch.ahead.size() <= count;
    m_prepared = n;
}

void SoftIecTarget::command(const std::vector<uint8_t>& c, UciReply& r) {
    r = UciReply{};
    r.status = ST_UNKNOWN;
    if (!drive()) {                                   // "IEC Drive" disabled
        r.status = ST_NOT_LOADED;
        return;
    }
    const uint8_t op = c.size() > 1 ? c[1] : 0;
    auto byteAt = [&](size_t i) { return i < c.size() ? c[i] : (uint8_t)0; };
    switch (op) {
        case 0x01:
            r.data.assign(IDENTIFICATION, IDENTIFICATION + 24);
            r.status = ST_TEXT_OK;
            break;
        case 0x10: {                                  // LOAD_SU: open on channel 0, the file's address
            openFile(0, nameAt(c, 8));
            fill(0, 2);
            Channel& ch = m_ch[0];
            if (ch.ahead.empty()) {
                r.status = ST_NOT_FOUND;
                break;
            }
            uint8_t lo = ch.ahead.front();
            ch.ahead.pop_front();
            fill(0, 1);
            uint8_t hi = 0;
            if (!ch.ahead.empty()) {
                hi = ch.ahead.front();
                ch.ahead.pop_front();
            }
            m_start = (uint16_t)(lo | (hi << 8));
            r.data = {lo, hi};
            if (!byteAt(2)) m_start = (uint16_t)(byteAt(4) | (byteAt(5) << 8));   // LOAD ...,8,0 relocates
            r.status = ST_OK;
            break;
        }
        case 0x11: {                                  // LOAD_EX: the rest into RAM, or compared with it
            const bool verify = byteAt(3) != 0;
            Channel& ch = m_ch[0];
            uint32_t addr = m_start;
            bool error = false;
            for (;;) {
                if (addr > 0xFFFF) break;             // the top of memory: the rest is dropped
                fill(0, 512);
                if (ch.ahead.empty()) break;
                const uint8_t b = ch.ahead.front();
                ch.ahead.pop_front();
                if (verify) {
                    const uint8_t have = m_host.dma ? m_host.dma->read8(addr) : 0;
                    if (have != b) {
                        error = true;
                        break;
                    }
                } else if (m_host.dma) {
                    m_host.dma->write8(addr, b);
                }
                ++addr;
            }
            if (verify) r.status = std::string(1, error ? '\x80' : '\x00');
            else r.status = std::string{'\x00', (char)(addr & 0xFF), (char)((addr >> 8) & 0xFF)};
            closeFile(0);
            break;
        }
        case 0x12: {                                  // SAVE: channel 1, the address, the memory
            const uint16_t start = (uint16_t)(byteAt(4) | (byteAt(5) << 8));
            const uint16_t end = (uint16_t)(byteAt(6) | (byteAt(7) << 8));
            openFile(1, nameAt(c, 8));
            std::vector<uint8_t> data{(uint8_t)(start & 0xFF), (uint8_t)(start >> 8)};
            for (uint16_t a = start; a != end; ++a) data.push_back(m_host.dma ? m_host.dma->read8(a) : 0);
            r.status = write(1, data.data(), data.size()) ? ST_OK : ST_SAVE_ERROR;
            closeFile(1);
            break;
        }
        case 0x13:                                    // OPEN
            openFile(byteAt(2) & 0x0F, nameAt(c, 4));
            m_input = -1;
            r.status.clear();
            break;
        case 0x14:                                    // CLOSE
            closeFile(byteAt(2) & 0x0F);
            r.status = ST_TEXT_OK;
            break;
        case 0x15:                                    // CHKIN: a first, short part
            m_input = byteAt(2) & 0x0F;
            prepare(32, r);
            r.status.clear();
            break;
        case 0x16: {                                  // CHKOUT: open, close or data
            m_input = -1;
            const uint8_t sa = byteAt(2);
            if ((sa & 0xF0) == 0xF0) openFile(sa & 0x0F, nameAt(c, 4));
            else if ((sa & 0xF0) == 0xE0) closeFile(sa & 0x0F);
            else if (c.size() > 4) write(sa & 0x0F, c.data() + 4, c.size() - 4);
            else write(sa & 0x0F, nullptr, 0);
            r.status = ST_TEXT_OK;
            break;
        }
        default:
            break;
    }
}

// get_more_data: the part the C64 accepted is gone; the next, up to 256 bytes
void SoftIecTarget::more(UciReply& r) {
    r = UciReply{};
    if (m_input < 0 || !drive()) {
        r.status = ST_NO_INPUT;
        return;
    }
    Channel& ch = m_ch[(size_t)m_input];
    for (size_t i = 0; i < m_prepared && !ch.ahead.empty(); ++i) ch.ahead.pop_front();
    prepare(256, r);
    r.status = ST_OK;
}

// The C64 ends a CHKIN by aborting it: the bytes it read are gone, the rest
// stay for the next CHKIN (iec_drive->abort_read)
void SoftIecTarget::abort(int taken) {
    if (m_input < 0) return;
    Channel& ch = m_ch[(size_t)m_input];
    const size_t n = std::min((size_t)std::max(taken, 0), m_prepared);
    for (size_t i = 0; i < n && !ch.ahead.empty(); ++i) ch.ahead.pop_front();
    m_input = -1;
    m_prepared = 0;
}

void SoftIecTarget::c64Reset() {
    for (auto& ch : m_ch) ch = Channel{};
    m_input = -1;
    m_prepared = 0;
}
