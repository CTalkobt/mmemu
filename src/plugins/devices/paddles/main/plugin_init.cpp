#include "mmemu_plugin_api.h"
#include "paddles.h"

namespace {
IOHandler* createPaddles() { return new PaddlesDevice(); }

DevicePluginInfo s_devices[] = {
    {"paddles", createPaddles}
};

SimPluginManifest s_manifest = {
    MMEMU_PLUGIN_API_VERSION,
    "paddles",
    "A pair of Commodore paddles",
    "1.0.0",
    nullptr, nullptr,
    0, nullptr,
    0, nullptr,
    1, s_devices,
    0, nullptr,
    0, nullptr,
    0, nullptr
};
} // namespace

extern "C" SimPluginManifest* mmemuPluginInit(const SimPluginHostAPI* host) {
    (void)host;
    return &s_manifest;
}
