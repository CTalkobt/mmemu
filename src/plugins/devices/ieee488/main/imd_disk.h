#pragma once

// An MFM disk in an ImageDisk (.imd) file, as the 1571 reads and writes
// non-Commodore disks (CP/M formats: Kaypro, Osborne, Epson, IBM, ...).
//
// ImageDisk (Dave Dunfield): an ASCII header ("IMD v.vv: date time"), a
// comment, $1A, then each track: mode (0-2 FM, 3-5 MFM at 500/300/250
// kbps), cylinder, head (bit 7: a sector cylinder map follows, bit 6: a
// sector head map), sector count, sector size (0 = 128 ... 6 = 8192), the
// sector numbering map, the optional maps, then a record per sector:
// 0 unavailable, 1 data, 2 compressed (one fill byte), 3/4 with a deleted
// data mark, 5/6 with a data error, 7/8 both. A size code of $FF means each
// sector has its own size: a table of 16-bit (little-endian) sizes follows
// the maps.
//
// Or a raw sector image (.img, .dsk): the sectors one after another, track
// by track and side by side, the geometry taken from the file's size (the
// common 40-track CP/M formats the 1571 reads; see openRaw).

#include <cstdint>
#include <string>
#include <vector>

class ImdDisk {
public:
    struct Sector {
        uint8_t id = 0;          // the sector number in its header
        uint8_t cyl = 0;         // the cylinder in its header
        uint8_t head = 0;        // the head in its header
        uint8_t type = 1;        // the IMD record type (0 = no data)
        uint16_t size = 0;       // its bytes (a type 0 sector has no data)
        std::vector<uint8_t> data;
    };
    struct Track {
        uint8_t mode = 5;        // 250 kbps MFM
        uint8_t cyl = 0, head = 0;
        uint8_t sizeCode = 1;    // 128 << sizeCode bytes a sector; $FF: each its own
        bool cylMap = false, headMap = false;
        std::vector<Sector> sectors;   // in their physical order
    };

    /** Read an .imd file. False if it is not one. */
    bool open(const std::string& path);
    /**
     * Read a raw sector image of an MFM disk, its geometry from its size
     * (40 cylinders, 512-byte sectors, interleave 1): 160 KB IBM 8 sectors
     * (1-8) one side, 180 KB 9 sectors one side, 200 KB Kaypro II (10, 0-9),
     * 320 KB / 360 KB IBM double sided, 400 KB Kaypro 4 (side 1 10-19).
     * False if the size is none of these. save() writes it back raw.
     */
    bool openRaw(const std::string& path);
    bool raw() const { return m_raw; }
    /** Write the disk back to its file. False if it cannot be written. */
    bool save();
    bool writable() const { return m_writable; }
    const std::string& path() const { return m_path; }

    /** The track at a physical cylinder and side, or nullptr. */
    Track* track(int cyl, int side);
    /** A sector by its header number on a cylinder and side, or nullptr. */
    Sector* sector(int cyl, int side, int id);
    /** Bytes in a sector of that track (0 if there is no track; with
     *  variable sizes, its first sector's). */
    int sectorSize(int cyl, int side);
    /** Bytes in a sector by its number (0 if it isn't there). */
    int sectorSize(int cyl, int side, int id);
    /** The track's size code (0-3 as the 1571 reports it; with variable
     *  sizes, its first sector's). */
    static int sizeCodeOf(const Track& t);
    const std::vector<Track>& tracks() const { return m_tracks; }

    /**
     * A low-level MFM format (the 1571's burst FORMAT MFM): cylinders 0 to
     * lastTrack on side `side` (both with doubleSided), `sectors` sectors of
     * 128 << sizeCode bytes filled with `fill`, numbered from `firstSector`
     * (or `table`: the numbers in physical order) laid out with
     * `interleave`, the header track numbers from `logicalTrack`. The image
     * file is written back.
     */
    bool format(int lastTrack, int sectors, int sizeCode, int firstSector, int interleave,
                int logicalTrack, int trackOffset, uint8_t fill, bool doubleSided, int side,
                const std::vector<uint8_t>& table);

private:
    std::string m_path, m_header;
    std::vector<Track> m_tracks;
    bool m_writable = false;
    bool m_raw = false;
};
