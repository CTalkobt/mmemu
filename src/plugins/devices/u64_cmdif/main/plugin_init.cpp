#include "mmemu_plugin_api.h"
#include "u64_cmdif.h"

static IOHandler* createU64CommandInterface() {
    return new U64CommandInterface();
}

static DevicePluginInfo s_devices[] = {
    {"u64_cmdif", createU64CommandInterface}
};

static SimPluginManifest s_manifest = {
    MMEMU_PLUGIN_API_VERSION,
    "u64-cmdif",
    "C64 Ultimate command interface (Ultimate DOS, control target)",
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
