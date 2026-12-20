#include "util/path_util.h"
#include <filesystem>
#include <cstdlib>
#include <vector>

namespace fs = std::filesystem;

std::string PathUtil::executableDir() {
#ifdef __linux__
    std::error_code ec;
    fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (!ec && exe.has_parent_path()) return exe.parent_path().string();
#endif
    return "";
}

static bool holdsPlugins(const fs::path& dir) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().string().rfind("mmemu-plugin-", 0) == 0 &&
            it->path().extension() == ".so")
            return true;
    }
    return false;
}

std::vector<std::string> PathUtil::getPluginSearchPaths() {
    std::vector<std::string> paths;
    // The plugins built with this binary (bin/../lib) come first, wherever it
    // is run from: ./lib depends on the working directory, and without this a
    // binary started elsewhere loads stale installed copies. Only a directory
    // that holds mmsim plugins counts (an installed /usr/local/bin/../lib is a
    // system library directory).
    const std::string exeDir = executableDir();
    if (!exeDir.empty()) {
        fs::path own = fs::path(exeDir) / ".." / "lib";
        if (holdsPlugins(own)) paths.push_back(own.lexically_normal().string());
    }
    std::error_code ec;
    if (paths.empty() || !fs::equivalent(paths[0], "./lib", ec))
        paths.push_back("./lib"); // Local dev path

    const char* home = std::getenv("HOME");
    if (home) {
        paths.push_back(std::string(home) + "/.local/lib/mmsim/plugins");
    }

    paths.push_back("/usr/local/lib/mmsim/plugins");
    paths.push_back("/usr/lib/mmsim/plugins");

    return paths;
}

std::vector<std::string> PathUtil::getDataSearchPaths() {
    std::vector<std::string> paths;
    paths.push_back("."); // Local dev path

    const char* home = std::getenv("HOME");
    if (home) {
        paths.push_back(std::string(home) + "/.local/share/mmsim");
    }

    paths.push_back("/usr/local/share/mmsim");
    paths.push_back("/usr/share/mmsim");

    return paths;
}

std::string PathUtil::findResource(const std::string& relPath) {
    if (fs::exists(relPath)) return relPath;

    for (const auto& base : getDataSearchPaths()) {
        fs::path p = fs::path(base) / relPath;
        if (fs::exists(p)) return p.string();
    }

    return relPath; // Fallback to original
}
