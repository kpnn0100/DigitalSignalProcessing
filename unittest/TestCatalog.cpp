// The DSP library offers no instrument of its own (REQ-device-14, amended 2026-12-04): a host defines
// DeviceRegistry::types(), find() and create() — its catalog. This library's tests and render harness are such a host, offering nothing;
// they reach the building blocks through DeviceRegistry::part. (The arstro umbrella's catalog:
// apps/solaris/instrument/Catalog.cpp, generated from its list of instruments.)
#include "../src/device/Device.h"

namespace arstro
{
    const std::vector<DeviceType> &DeviceRegistry::types()
    {
        static const std::vector<DeviceType> none;
        return none;
    }
    const DeviceType *DeviceRegistry::find(const std::string &name)
    {
        for (const auto &t : types())
            if (t.name == name) return &t;
        return nullptr;
    }
    std::unique_ptr<Device> DeviceRegistry::create(const std::string &name)
    {
        const DeviceType *t = find(name);
        return t ? t->create(*t) : nullptr;
    }
}
