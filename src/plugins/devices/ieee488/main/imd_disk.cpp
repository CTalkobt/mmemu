// ImageDisk (.imd) files for the 1571's MFM disks (see imd_disk.h).

#include "imd_disk.h"
#include "libdevices/main/disk_file.h"
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <unistd.h>

bool ImdDisk::open(const std::string& path) {
    std::vector<uint8_t> d;
    if (!diskfile::read(path, d)) return false;           // plain, .gz or .zip
    if (d.size() < 4 || d[0] != 'I' || d[1] != 'M' || d[2] != 'D') return false;
    size_t o = 0;
    while (o < d.size() && d[o] != 0x1A) ++o;
    if (o >= d.size()) return false;
    std::string header(d.begin(), d.begin() + (long)o);
    ++o;
    std::vector<Track> tracks;
    while (o < d.size()) {
        if (o + 5 > d.size()) return false;
        Track t;
        t.mode = d[o];
        t.cyl = d[o + 1];
        const uint8_t hd = d[o + 2];
        t.head = hd & 1;
        t.cylMap = hd & 0x80;
        t.headMap = hd & 0x40;
        const int n = d[o + 3];
        t.sizeCode = d[o + 4];
        o += 5;
        if (t.sizeCode > 6 && t.sizeCode != 0xFF) return false;
        const bool variable = t.sizeCode == 0xFF;           // a size table after the maps
        if (o + (size_t)n * (1 + t.cylMap + t.headMap + (variable ? 2 : 0)) > d.size()) return false;
        t.sectors.resize((size_t)n);
        for (int i = 0; i < n; ++i) {
            t.sectors[i].id = d[o + i];
            t.sectors[i].cyl = t.cyl;
            t.sectors[i].head = t.head;
        }
        o += (size_t)n;
        if (t.cylMap) { for (int i = 0; i < n; ++i) t.sectors[i].cyl = d[o + i]; o += (size_t)n; }
        if (t.headMap) { for (int i = 0; i < n; ++i) t.sectors[i].head = d[o + i]; o += (size_t)n; }
        for (int i = 0; i < n; ++i) {
            if (variable) {
                t.sectors[i].size = (uint16_t)(d[o] | d[o + 1] << 8);
                o += 2;
                if (!t.sectors[i].size || t.sectors[i].size > 8192) return false;
            } else {
                t.sectors[i].size = (uint16_t)(128u << t.sizeCode);
            }
        }
        for (int i = 0; i < n; ++i) {
            if (o >= d.size()) return false;
            Sector& s = t.sectors[i];
            const size_t size = s.size;
            s.type = d[o++];
            if (s.type == 0) continue;
            if (s.type > 8) return false;
            if (s.type % 2 == 0) {                          // compressed: one byte
                if (o >= d.size()) return false;
                s.data.assign(size, d[o++]);
            } else {
                if (o + size > d.size()) return false;
                s.data.assign(d.begin() + (long)o, d.begin() + (long)(o + size));
                o += size;
            }
        }
        tracks.push_back(std::move(t));
    }
    m_tracks = std::move(tracks);
    m_header = header;
    m_path = path;
    m_writable = diskfile::writable(path);
    m_raw = false;
    return true;
}

bool ImdDisk::openRaw(const std::string& path) {
    std::vector<uint8_t> d;
    if (!diskfile::read(path, d)) return false;
    struct Geometry { size_t bytes; int heads, sectors, first, side1First; };
    static const Geometry kFormats[] = {
        {163840, 1, 8, 1, 1},       // IBM PC 160 KB
        {184320, 1, 9, 1, 1},       // IBM PC 180 KB
        {204800, 1, 10, 0, 0},      // Kaypro II
        {327680, 2, 8, 1, 1},       // IBM PC 320 KB
        {368640, 2, 9, 1, 1},       // IBM PC 360 KB
        {409600, 2, 10, 0, 10},     // Kaypro 4: side 1 numbered 10-19
    };
    const Geometry* g = nullptr;
    for (const auto& f : kFormats) if (f.bytes == d.size()) g = &f;
    if (!g) return false;
    std::vector<Track> tracks;
    size_t o = 0;
    for (int cyl = 0; cyl < 40; ++cyl) {
        for (int h = 0; h < g->heads; ++h) {
            Track t;
            t.mode = 5;                                     // 250 kbps MFM
            t.cyl = (uint8_t)cyl;
            t.head = (uint8_t)h;
            t.sizeCode = 2;                                 // 512 bytes
            t.sectors.resize((size_t)g->sectors);
            for (int s = 0; s < g->sectors; ++s) {
                Sector& sec = t.sectors[(size_t)s];
                sec.id = (uint8_t)((h ? g->side1First : g->first) + s);
                sec.cyl = (uint8_t)cyl;
                sec.head = (uint8_t)h;
                sec.size = 512;
                sec.data.assign(d.begin() + (long)o, d.begin() + (long)(o + 512));
                o += 512;
            }
            tracks.push_back(std::move(t));
        }
    }
    m_tracks = std::move(tracks);
    m_header = "IMD 1.18: raw image";
    m_path = path;
    m_writable = diskfile::writable(path);
    m_raw = true;
    return true;
}

bool ImdDisk::save() {
    if (!m_writable) return false;
    if (m_raw) {
        // Track by track, side by side, the sectors in number order (a
        // sector that lost its data reads back as $E5s)
        std::vector<uint8_t> d;
        for (const Track& t : m_tracks) {
            std::vector<const Sector*> order;
            for (const Sector& s : t.sectors) order.push_back(&s);
            std::sort(order.begin(), order.end(), [](const Sector* a, const Sector* b) { return a->id < b->id; });
            for (const Sector* s : order) {
                if (s->data.size() == s->size) d.insert(d.end(), s->data.begin(), s->data.end());
                else d.insert(d.end(), s->size, 0xE5);
            }
        }
        return diskfile::save(m_path, d);
    }
    std::vector<uint8_t> d(m_header.begin(), m_header.end());
    d.push_back(0x1A);
    for (const Track& t : m_tracks) {
        d.push_back(t.mode);
        d.push_back(t.cyl);
        d.push_back((uint8_t)(t.head | (t.cylMap ? 0x80 : 0) | (t.headMap ? 0x40 : 0)));
        d.push_back((uint8_t)t.sectors.size());
        d.push_back(t.sizeCode);
        for (const Sector& s : t.sectors) d.push_back(s.id);
        if (t.cylMap) for (const Sector& s : t.sectors) d.push_back(s.cyl);
        if (t.headMap) for (const Sector& s : t.sectors) d.push_back(s.head);
        if (t.sizeCode == 0xFF)
            for (const Sector& s : t.sectors) { d.push_back((uint8_t)s.size); d.push_back((uint8_t)(s.size >> 8)); }
        for (const Sector& s : t.sectors) {
            if (s.type == 0 || s.data.empty()) { d.push_back(0); continue; }
            const bool same = std::all_of(s.data.begin(), s.data.end(), [&](uint8_t b) { return b == s.data[0]; });
            const uint8_t base = (uint8_t)((s.type - 1) & ~1);      // 0 plain, 2 deleted, 4 error, 6 both
            if (same) { d.push_back((uint8_t)(base + 2)); d.push_back(s.data[0]); }
            else { d.push_back((uint8_t)(base + 1)); d.insert(d.end(), s.data.begin(), s.data.end()); }
        }
    }
    return diskfile::save(m_path, d);
}

ImdDisk::Track* ImdDisk::track(int cyl, int side) {
    for (Track& t : m_tracks)
        if (t.cyl == cyl && t.head == side) return &t;
    return nullptr;
}

ImdDisk::Sector* ImdDisk::sector(int cyl, int side, int id) {
    Track* t = track(cyl, side);
    if (!t) return nullptr;
    for (Sector& s : t->sectors)
        if (s.id == id) return &s;
    return nullptr;
}

int ImdDisk::sectorSize(int cyl, int side) {
    Track* t = track(cyl, side);
    if (!t) return 0;
    if (t->sizeCode == 0xFF) return t->sectors.empty() ? 0 : t->sectors[0].size;
    return 128 << t->sizeCode;
}

int ImdDisk::sectorSize(int cyl, int side, int id) {
    Sector* s = sector(cyl, side, id);
    return s ? s->size : 0;
}

int ImdDisk::sizeCodeOf(const Track& t) {
    if (t.sizeCode != 0xFF) return t.sizeCode;
    int bytes = t.sectors.empty() ? 256 : t.sectors[0].size, code = 0;
    while ((128 << code) < bytes && code < 6) ++code;
    return code;
}

bool ImdDisk::format(int lastTrack, int sectors, int sizeCode, int firstSector, int interleave,
                     int logicalTrack, int trackOffset, uint8_t fill, bool doubleSided, int side,
                     const std::vector<uint8_t>& table) {
    if (!m_writable || sectors <= 0 || sectors > 64 || sizeCode < 0 || sizeCode > 3) return false;
    if (interleave <= 0) interleave = 1;
    std::vector<Track> tracks;
    for (int cyl = trackOffset; cyl <= lastTrack + trackOffset && cyl < 256; ++cyl) {
        for (int h = 0; h < 2; ++h) {
            if (doubleSided ? false : h != side) continue;
            Track t;
            t.cyl = (uint8_t)cyl;
            t.head = (uint8_t)h;
            t.sizeCode = (uint8_t)sizeCode;
            const uint8_t logical = (uint8_t)(logicalTrack + cyl - trackOffset);
            t.cylMap = logical != t.cyl;
            t.sectors.resize((size_t)sectors);
            std::vector<bool> used((size_t)sectors, false);
            int pos = 0;
            for (int i = 0; i < sectors; ++i) {
                if (table.size() >= (size_t)sectors) pos = i;   // a sector table: the IDs in physical order
                else while (used[(size_t)pos]) pos = (pos + 1) % sectors;   // the interleave
                used[(size_t)pos] = true;
                Sector& s = t.sectors[(size_t)pos];
                s.id = table.size() >= (size_t)sectors ? table[(size_t)i] : (uint8_t)(firstSector + i);
                s.cyl = logical;
                s.head = (uint8_t)h;
                s.type = 1;
                s.size = (uint16_t)(128 << sizeCode);
                s.data.assign((size_t)(128 << sizeCode), fill);
                pos = (pos + interleave) % sectors;
            }
            tracks.push_back(std::move(t));
        }
    }
    m_tracks = std::move(tracks);
    return save();
}
