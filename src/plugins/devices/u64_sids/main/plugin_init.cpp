#include "mmemu_plugin_api.h"
#include "u64_sids.h"

static IOHandler* createU64Sids() {
    return new U64Sids();
}

static DevicePluginInfo s_devices[] = {
    {"u64_sids", createU64Sids}
};

static SimPluginManifest s_manifest = {
    MMEMU_PLUGIN_API_VERSION,
    "u64-sids",
    "C64 Ultimate SIDs (sockets and UltiSIDs)",
    "1.0.0",
    nullptr,        // deps
    nullptr,        // supportedMachineIds
    0, nullptr,     // cores
    0, nullptr,     // toolchains
    1, s_devices,   // devices
    0, nullptr,     // machines
    0, nullptr,     // loaders
    0, nullptr      // cartridges
};

extern "C" SimPluginManifest* mmemuPluginInit(const SimPluginHostAPI* host) {
    (void)host;
    return &s_manifest;
}
