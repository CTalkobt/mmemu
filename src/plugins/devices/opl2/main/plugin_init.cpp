#include "opl2.h"
#include "mmemu_plugin_api.h"

static IOHandler* createOpl2() {
    return new Opl2(0xDF40);
}

static DevicePluginInfo s_devices[] = {
    {"opl2", createOpl2}
};

static SimPluginManifest s_manifest = {
    MMEMU_PLUGIN_API_VERSION,
    "opl2_plugin",
    "OPL2 FM synthesiser",
    "1.0.0",
    nullptr, nullptr,              // deps, supportedMachineIds
    0, nullptr,                     // coreCount, cores
    0, nullptr,                     // toolchainCount, toolchains
    1, s_devices,                   // deviceCount, devices
    0, nullptr,                     // machineCount, machines
    0, nullptr,                     // loaderCount, loaders
    0, nullptr                      // cartridgeCount, cartridges
};

extern "C" SimPluginManifest* mmemuPluginInit(const SimPluginHostAPI* host) {
    (void)host;
    return &s_manifest;
}
