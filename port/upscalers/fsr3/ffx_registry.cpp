#include "ffx_provider.h"
#include "ffx_provider_fsr3upscale.h"

namespace {

const ffxProvider* const k_provider = &ffxProvider_FSR3Upscale::Instance;

bool provides(ffxStructType_t type, uint64_t id = 0)
{
    return k_provider->CanProvide(type) && (!id || k_provider->GetId() == id);
}

}

const ffxProvider* GetffxProvider(ffxStructType_t descType, uint64_t overrideId, void*)
{
    return provides(descType, overrideId) ? k_provider : nullptr;
}

const ffxProvider* GetAssociatedProvider(ffxContext* context)
{
    return reinterpret_cast<const InternalContextHeader*>(*context)->provider;
}

uint64_t GetProviderCount(ffxStructType_t descType, void* device)
{
    return GetProviderVersions(descType, device, UINT64_MAX, nullptr, nullptr);
}

uint64_t GetProviderVersions(ffxStructType_t descType, void*, uint64_t capacity, uint64_t* versionIds, const char** versionNames)
{
    if (!capacity || !provides(descType)) return 0;
    if (versionIds) versionIds[0] = k_provider->GetId();
    if (versionNames) versionNames[0] = k_provider->GetVersionName();
    return 1;
}
