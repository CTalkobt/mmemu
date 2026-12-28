#include "cbm_image_dir.h"
#include "plugins/cbm-loader/main/cbm_sector_disk.h"
#include "plugins/cbm-loader/main/d64_parser.h"
#include "plugins/cbm-loader/main/d71_parser.h"
#include "plugins/cbm-loader/main/d81_parser.h"
#include <cctype>
#include <cstring>

namespace cbmdir {

namespace {
enum : uint8_t { AM_RDO = 0x01, AM_VOL = 0x08, AM_DIR = 0x10 };

std::string extOf(const std::string& path) {
    const size_t dot = path.rfind('.');
    const size_t slash = path.find_last_of("/\\");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    std::string e = path.substr(dot + 1);
    for (auto& c : e) c = (char)tolower((unsigned char)c);
    return e;
}

bool hex2bin(char c, uint8_t& v) {
    if (c >= '0' && c <= '9') { v = (uint8_t)(c - '0'); return true; }
    c = (char)toupper((unsigned char)c);
    if (c >= 'A' && c <= 'F') { v = (uint8_t)(c - 'A' + 10); return true; }
    return false;
}
}  // namespace

bool isImage(const std::string& path) {
    const std::string e = extOf(path);
    return e == "d64" || e == "d71" || e == "d81";
}

std::unique_ptr<CbmSectorDisk> open(const std::string& path) {
    const std::string e = extOf(path);
    std::unique_ptr<CbmSectorDisk> d;
    if (e == "d64") d.reset(new D64Parser());
    else if (e == "d71") d.reset(new D71Parser());
    else if (e == "d81") d.reset(new D81Parser());
    else return nullptr;
    if (!d->open(path)) return nullptr;
    return d;
}

std::vector<Entry> list(const CbmSectorDisk& disk) {
    std::vector<Entry> out;
    const auto& g = disk.geometry();
    const auto& data = disk.data();
    const uint32_t ho = disk.sectorOffset(g.headerTrack, g.headerSector);
    if (ho == 0xFFFFFFFF || ho + 256 > data.size()) return out;
    // The volume: 24 bytes from the name (name, padding, ID, DOS type)
    Entry v;
    v.attrib = AM_VOL;
    for (int i = 0; i < 24 && data[ho + (uint32_t)g.diskNameOffset + (uint32_t)i]; ++i)
        v.name += (char)data[ho + (uint32_t)g.diskNameOffset + (uint32_t)i];
    out.push_back(v);
    std::vector<bool> visited((size_t)g.totalSectors() + 1, false);
    int t = g.dirTrack, s = g.dirSector;
    while (t) {
        const uint32_t o = disk.sectorOffset(t, s);
        if (o == 0xFFFFFFFF || o + 256 > data.size()) break;
        const size_t abs = o / 256;
        if (abs < visited.size()) {
            if (visited[abs]) break;                 // a loop
            visited[abs] = true;
        }
        for (int i = 0; i < 8; ++i) {
            const uint8_t* p = &data[o + (uint32_t)i * 32];
            const uint8_t type = p[2];
            const uint8_t tp = type & 0x0F;
            if (!type || tp < 1 || tp > 6) continue;
            Entry e;
            for (int k = 0; k < 16; ++k) {
                if (p[5 + k] == 0xA0 || p[5 + k] < 0x20) break;
                e.name += (char)p[5 + k];
            }
            e.type = type;
            e.attrib = (type & 0x40) ? AM_RDO : 0;
            e.track = p[3];
            e.sector = p[4];
            e.recordSize = p[23];
            e.size = (uint32_t)(p[30] | p[31] << 8) * 254;
            const uint8_t year = p[25];
            const uint16_t yr = year < 80 ? (uint16_t)(year + 20) : (uint16_t)(year - 80);
            e.date = (uint16_t)(yr << 9 | p[26] << 5 | p[27]);
            e.time = (uint16_t)(p[28] << 11 | p[29] << 5);
            const uint8_t geos = p[24];
            if (tp >= 1 && tp <= 3 && (geos == 0 || geos == 1) && p[21]) e.ext = "CVT";
            else if (tp == 1) e.ext = "SEQ";
            else if (tp == 2) e.ext = "PRG";
            else if (tp == 3) e.ext = "USR";
            else if (tp == 4) e.ext = "REL";
            else if (tp == 5) e.ext = "CBM";
            else e.attrib |= AM_DIR;                 // 6: DIR, no extension
            out.push_back(e);
        }
        t = data[o];
        s = data[o + 1];
    }
    return out;
}

std::string petsciiToFat(const std::string& pet) {
    static const char* const reserved[] = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5",
                                           "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4",
                                           "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    std::string fat;
    for (const char* r : reserved) {
        const size_t n = strlen(r);
        if (pet.compare(0, n, r) == 0 && (pet.size() == n || pet[n] == '.')) { fat = "{}"; break; }
    }
    static const char hex[] = "0123456789ABCDEF";
    bool first = true, escape = false;
    for (size_t k = 0; k < pet.size(); ++k) {
        const char p = pet[k];
        if ((uint8_t)p == 160) {                     // trailing shifted spaces: the padding
            size_t q = k;
            while (q < pet.size() && (uint8_t)pet[q] == 160) ++q;
            if (q == pet.size()) break;
        }
        const uint8_t u = (uint8_t)p;
        if (u < 32 || u >= 96 || p == ':' || p == '/' || p == '\\' || p == '*' || p == '"' || p == '<' ||
            p == '>' || p == '?' || (first && p == '.')) {
            if (!escape) { fat += '{'; escape = true; }
            fat += hex[u >> 4];
            fat += hex[u & 15];
        } else {
            if (escape) { fat += '}'; escape = false; }
            fat += p;
        }
        first = false;
    }
    if (escape) fat += '}';
    if (fat.size() > 3) {
        std::string tail = fat.substr(fat.size() - 4);
        for (auto& c : tail) c = (char)tolower((unsigned char)c);
        if (tail == ".prg" || tail == ".seq" || tail == ".usr" || tail == ".rel") fat += "{}";
    }
    return fat;
}

std::string fatName(const Entry& e) {
    std::string n = petsciiToFat(e.name);
    if (!e.ext.empty()) {
        n += '.';
        for (char c : e.ext) n += (char)tolower((unsigned char)c);
    }
    return n;
}

std::string fatToPetscii(const std::string& fat, bool cutExt) {
    size_t max = fat.size();
    if (cutExt) {
        for (size_t j = fat.size(); j-- > 0 && j + 4 >= fat.size();) {
            if (fat[j] == '.') { max = j; break; }
        }
    }
    std::string pet;
    bool escape = false;
    size_t k = 0;
    while (k < max && pet.size() < 16) {
        const char f = fat[k];
        if (f == '{') { escape = true; ++k; }
        if (escape) {
            if (k + 1 >= fat.size()) break;
            uint8_t hb, lb;
            if (!hex2bin(fat[k], hb) || !hex2bin(fat[k + 1], lb)) {
                escape = false;                      // not advanced: '}' or text
            } else {
                pet += (char)(hb << 4 | lb);
                k += 2;
            }
        } else if (f == '}') {
            escape = false;
            ++k;
        } else {
            pet += (char)toupper((unsigned char)f);
            ++k;
        }
    }
    return pet;
}

uint8_t typeFromName(const std::string& fat, bool& cut) {
    // get_extension: up to 3 characters after the last '.'
    std::string ext;
    const size_t dot = fat.rfind('.');
    if (dot != std::string::npos) ext = fat.substr(dot + 1, 3);
    for (auto& c : ext) c = (char)tolower((unsigned char)c);
    cut = true;
    if (ext == "prg") return 0x02;
    if (ext == "usr") return 0x03;
    if (ext == "rel") return 0x04;
    if (ext == "seq") return 0x01;
    if (ext == "cvt") return 0x07;
    cut = false;
    return 0x02;
}

std::vector<uint8_t> read(const CbmSectorDisk& disk, const Entry& e) {
    std::vector<uint8_t> out;
    if ((e.type & 0x07) == 4) {                      // REL: the record size, then 0
        out.push_back(e.recordSize);
        out.push_back(0);
    }
    const auto& data = disk.data();
    std::vector<bool> visited((size_t)disk.geometry().totalSectors() + 1, false);
    int t = e.track, s = e.sector;
    while (t) {
        const uint32_t o = disk.sectorOffset(t, s);
        if (o == 0xFFFFFFFF || o + 256 > data.size()) break;
        const size_t abs = o / 256;
        if (abs < visited.size()) {
            if (visited[abs]) break;
            visited[abs] = true;
        }
        if (data[o]) {
            out.insert(out.end(), data.begin() + o + 2, data.begin() + o + 256);
        } else {
            for (uint32_t i = 2; i <= data[o + 1]; ++i) out.push_back(data[o + i]);
        }
        t = data[o];
        s = data[o + 1];
    }
    return out;
}

bool patternMatch(const std::string& pattern, const std::string& fixed) {
    size_t p = 0, f = 0, starP = std::string::npos, starF = 0;
    while (true) {
        if (f == fixed.size()) {
            while (p < pattern.size() && pattern[p] == '*') ++p;
            if (p == pattern.size()) return true;
        } else if (p < pattern.size() && pattern[p] == '*') {
            ++p;
            if (p == pattern.size()) return true;
            starP = p;
            starF = f;
            continue;
        } else if (p < pattern.size() &&
                   (pattern[p] == '?' || toupper((unsigned char)pattern[p]) == toupper((unsigned char)fixed[f]))) {
            ++p;
            ++f;
            continue;
        }
        if (starP == std::string::npos || starF >= fixed.size()) return false;
        ++starF;
        p = starP;
        f = starF;
    }
}

}  // namespace cbmdir
