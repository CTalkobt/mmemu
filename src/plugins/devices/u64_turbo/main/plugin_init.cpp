#include "mmemu_plugin_api.h"
#include "u64_turbo.h"

static IOHandler* createU64Turbo() {
    return new U64Turbo();
}

static DevicePluginInfo s_devices[] = {
    {"u64_turbo", createU64Turbo}
};

static SimPluginManifest s_manifest = {
    MMEMU_PLUGIN_API_VERSION,
    "u64-turbo",
    "C64 Ultimate turbo (1-64 MHz)",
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
