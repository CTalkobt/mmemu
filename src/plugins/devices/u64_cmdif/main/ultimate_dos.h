#pragma once

#include "u64_cmdif.h"
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

/**
 * The Ultimate DOS command target (1541ultimate software/filemanager/
 * dos.cc, 1541u-documentation uci/ultimate_dos_target.rst) on a host
 * directory.
 *
 * The Ultimate's root ("/") holds one volume, UciHost::volume ("Usb0"),
 * which is the host directory UciHost::root. Names match case-blind, as
 * on FAT; a new file takes its name as given. Paths are kept as typed and
 * end with "/" (Path::cd). Nothing above the volume is reachable.
 *
 * Status texts are the firmware's: its own ("82,FILE NOT FOUND") or the
 * file system's (FileSystem::get_error_string: "FILE DOESN'T EXIST",
 * "FILE EXISTS", "ACCESS DENIED" ...). FA_CREATE_NEW refuses an existing
 * file even with FA_CREATE_ALWAYS (FileManager::fopen_impl; the manual
 * says $0E overwrites).
 *
 * Mount, unmount and swap act on drives A and B (UciHost::drives) as
 * c1541.cc does: by ID among the powered drives, or with ID 0 the last
 * mounted on. An image the drive can't read answers "91,INCOMPATIBLE
 * IMAGE": G64/G71 on mmsim's own drives (they read sectors, not GCR),
 * D71/D81/G71 on a true 1541.
 *
 * Not here: entering disk images (.D64) as directories and the RAM disk
 * commands.
 */
class UltimateDos : public UciTarget {
public:
    explicit UltimateDos(UciHost& host) : m_host(host) {}
    ~UltimateDos() override { closeFile(); }

    void command(const std::vector<uint8_t>& cmd, UciReply& r) override;
    void more(UciReply& r) override;
    void abort() override { m_state = IDLE; }
    void c64Reset() override;

    std::string path() const;

    /** FatFs results, with FileSystem::get_error_string's texts. */
    enum FResult { FR_OK, FR_DISK_ERR, FR_INT_ERR, FR_NOT_READY, FR_NO_FILE, FR_NO_PATH, FR_INVALID_NAME,
                   FR_DENIED, FR_EXIST, FR_INVALID_OBJECT, FR_WRITE_PROTECTED, FR_DISK_FULL = 100,
                   FR_DIR_NOT_EMPTY };
    static const char* errorString(FResult r);

private:
    struct Entry { uint8_t attrib; std::string name; };
    // A name looked up from the current path: its host path (when the
    // directory holding it exists), whether it exists, and the elements
    struct Lookup {
        FResult res = FR_OK;            // FR_OK (exists), FR_NO_FILE, FR_NO_PATH, FR_DENIED (not in a volume)
        std::filesystem::path host;
        std::vector<std::string> elems;
    };
    bool hostDir(const std::vector<std::string>& elems, std::filesystem::path& out) const;
    Lookup lookup(const std::string& name) const;
    static std::vector<std::string> apply(std::vector<std::string> elems, const std::string& path);
    bool listDir(const std::vector<std::string>& elems, std::vector<Entry>& out) const;
    bool fileInfo(const std::filesystem::path& p, const std::string& name, std::vector<uint8_t>& out) const;
    void closeFile();
    void cd(const std::string& to, UciReply& r);
    static FResult fromErrno(int e);
    IecDrive* driveById(uint8_t id) const;
    void swapDisk(IecDrive* drive);

    UciHost& m_host;
    std::vector<std::string> m_elems;       // the path's elements, as typed
    FILE* m_file = nullptr;
    std::filesystem::path m_fileHost;
    std::string m_fileName;
    bool m_canRead = false, m_canWrite = false;
    std::vector<Entry> m_dir;
    size_t m_dirEntries = 0, m_index = 0;
    enum { IDLE, IN_FILE, IN_DIR } m_state = IDLE;
    int m_remaining = 0;
};
