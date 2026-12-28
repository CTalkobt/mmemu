#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class CbmSectorDisk;

/**
 * A D64, D71 or D81 seen as a directory, as the Ultimate's file manager
 * enters one (1541ultimate software/filesystem/filesystem_d64.cc,
 * embedded_d64.cc; names: components/pattern.cc, cbmname.h).
 *
 *  - The listing (DirInCBM::get_entry) starts with the disk's name as a
 *    volume (AM_VOL; 24 bytes of the header from the name on), then each
 *    file of type 1-6 in directory order: its PETSCII name up to the
 *    padding, AM_RDO when locked, AM_DIR for a DIR, the size in blocks
 *    times 254, the entry's date and time; the type is the extension
 *    (SEQ, PRG, USR, REL, CBM; CVT for a GEOS file).
 *  - A name is matched against the FAT form (petscii_to_fat: bytes a FAT
 *    name can't hold as {hex}, then "." and the type in lower case) as a
 *    pattern, case-blind, with * and ?.
 *  - A new file's type comes from its extension (CbmFileName::init: prg,
 *    seq, usr, rel, cvt; else PRG) and its name from the rest
 *    (fat_to_petscii: {hex} escapes, upper case).
 */
namespace cbmdir {

struct Entry {
    uint8_t attrib = 0;          // AM_RDO, AM_VOL, AM_DIR
    std::string name;            // PETSCII, as the directory has it
    std::string ext;             // "PRG" ... ("" for the volume and DIR)
    uint8_t type = 0;            // the directory's type byte
    uint32_t size = 0;           // blocks * 254
    uint16_t date = 0, time = 0; // FAT format
    int track = 0, sector = 0;   // the first data block
    uint8_t recordSize = 0;      // REL
};

/** The image for a host file by its extension (d64, d71, d81), opened; null if it isn't one. */
std::unique_ptr<CbmSectorDisk> open(const std::string& path);
/** Whether the file's extension makes it an image the file manager enters. */
bool isImage(const std::string& path);
/** The volume and the files, in directory order. */
std::vector<Entry> list(const CbmSectorDisk& disk);
/** The FAT form of an entry's name, with its extension. */
std::string fatName(const Entry& e);
/** A file's bytes: its block chain (a REL file's starts with its record size and 0). */
std::vector<uint8_t> read(const CbmSectorDisk& disk, const Entry& e);
/** petscii_to_fat / fat_to_petscii. */
std::string petsciiToFat(const std::string& pet);
std::string fatToPetscii(const std::string& fat, bool cutExt);
/** CbmFileName::init: the type a new file's name gives (2 PRG, 1 SEQ, 3 USR, 4 REL, 7 CVT). */
uint8_t typeFromName(const std::string& fat, bool& cut);
/** pattern_match, case-blind. */
bool patternMatch(const std::string& pattern, const std::string& fixed);

}  // namespace cbmdir
