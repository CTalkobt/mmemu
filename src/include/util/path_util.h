#ifndef MMEMU_PATH_UTIL_H
#define MMEMU_PATH_UTIL_H

#include <string>
#include <vector>
#include <filesystem>

class PathUtil {
public:
    static std::string findResource(const std::string& relPath);
    /** Plugin directories in precedence order: the running binary's ../lib
     *  (when it holds mmsim plugins), ./lib, ~/.local/lib/mmsim/plugins,
     *  /usr/local/lib/mmsim/plugins, /usr/lib/mmsim/plugins. */
    static std::vector<std::string> getPluginSearchPaths();
    /** The running binary's directory, or "" when it can't be found. */
    static std::string executableDir();
    static std::vector<std::string> getDataSearchPaths();
};

#endif
