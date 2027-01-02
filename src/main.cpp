#include "skse_minimal.h"
#include "addrlib.h"
#include "config_store.h"
#include "hooks.h"
#include "smf_bridge.h"

#include <Windows.h>
#include <cstdio>
#include <filesystem>

static PluginHandle g_pluginHandle = 0;
static SKSEMessagingInterface* g_messaging = nullptr;

static bool ResolveRuntimeAddresses(uint32_t runtimeVersion)
{
    auto& store = ConfigStore::Get();

    uint32_t major = (runtimeVersion >> 24) & 0xFF;
    uint32_t minor = (runtimeVersion >> 16) & 0xFF;
    uint32_t build = (runtimeVersion >> 4)  & 0xFFF;
    uint32_t sub   = runtimeVersion & 0xF;

    store.Log("Detected Skyrim runtime version: %u.%u.%u.%u (0x%08X)", major, minor, build, sub, runtimeVersion);

    // Fast path for verified SE 1.5.97
    if (major == 1 && minor == 5 && build == 97) {
        SkyrimRuntime::IsAE                          = false;
        SkyrimRuntime::RVA_BSLightingShader_Vtbl     = 0x1864DE8;
        SkyrimRuntime::RVA_PlayerCharacter_Singleton = 0x2F26EF8;
        SkyrimRuntime::RVA_Renderer_Singleton        = 0x3028490;
        store.Log("Using verified SE 1.5.97 RVAs.");
        return true;
    }

    // AE 1.6.x (or other SE versions): resolve via Address Library
    bool isAE = (major > 1 || (major == 1 && minor >= 6));
    SkyrimRuntime::IsAE = isAE;

    char exePath[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exePath, MAX_PATH);
    std::filesystem::path gameDir = std::filesystem::path(exePath).parent_path();

    char binName[128];
    if (isAE) {
        snprintf(binName, sizeof(binName), "versionlib-%u-%u-%u-%u.bin", major, minor, build, sub);
    } else {
        snprintf(binName, sizeof(binName), "version-%u-%u-%u-%u.bin", major, minor, build, sub);
    }

    std::filesystem::path candidates[] = {
        gameDir / "Data" / "SKSE" / "Plugins" / binName,
        std::filesystem::path(store.GetConfigDir()).parent_path() / binName,
    };

    uint64_t idVtbl     = isAE ? SkyrimRuntime::ID_AE_BSLightingShader_Vtbl : SkyrimRuntime::ID_SE_BSLightingShader_Vtbl;
    uint64_t idPlayer   = isAE ? SkyrimRuntime::ID_AE_PlayerCharacter_Ptr   : SkyrimRuntime::ID_SE_PlayerCharacter_Ptr;
    uint64_t idRenderer = isAE ? SkyrimRuntime::ID_AE_Renderer_Singleton    : SkyrimRuntime::ID_SE_Renderer_Singleton;

    for (const auto& cand : candidates) {
        std::unordered_map<uint64_t, uint64_t> resolved;
        if (AddrLib::LookupMultiple(cand.string(), { idVtbl, idPlayer, idRenderer }, resolved)) {
            SkyrimRuntime::RVA_BSLightingShader_Vtbl     = static_cast<uintptr_t>(resolved[idVtbl]);
            SkyrimRuntime::RVA_PlayerCharacter_Singleton = static_cast<uintptr_t>(resolved[idPlayer]);
            SkyrimRuntime::RVA_Renderer_Singleton        = static_cast<uintptr_t>(resolved[idRenderer]);
            store.Log("Resolved %s RVAs from %s.", isAE ? "AE" : "SE", cand.string().c_str());
            return true;
        }
    }

    store.Log("ERROR: Could not find Address Library file '%s'!", binName);
    SkyrimRuntime::RVA_BSLightingShader_Vtbl     = 0;
    SkyrimRuntime::RVA_PlayerCharacter_Singleton = 0;
    return false;
}

static void OnSKSEMessage(SKSEMessagingInterface::Message* msg)
{
    if (!msg) return;

    if (msg->type == SKSEMessagingInterface::kMessage_PostLoad) {
        ConfigStore::Get().Log("SKSE kMessage_PostLoad received. Registering SKSE Menu Framework...");
        SMFBridge::Register();
    } else if (msg->type == SKSEMessagingInterface::kMessage_DataLoaded) {
        if (SkyrimRuntime::RVA_BSLightingShader_Vtbl != 0) {
            ConfigStore::Get().Log("SKSE kMessage_DataLoaded received. Installing Standalone BSLightingShader + DrawIndexed hooks...");
            Hooks::InstallGameHooks();
        }
    }
}

extern "C"
{
    __declspec(dllexport) SKSEPluginVersionData SKSEPlugin_Version = {
        1,
        0x01000000,
        "StockingOil",
        "StockingOil",
        "",
        1,
        (1u << 0) | (1u << 2),
        { 0 },
        0
    };

    __declspec(dllexport) bool SKSEPlugin_Query(const SKSEInterface* skse, PluginInfo* info)
    {
        info->infoVersion = PluginInfo::kInfoVersion;
        info->name        = "StockingOil";
        info->version     = 100;
        if (!skse || skse->isEditor) return false;
        return true;
    }

    __declspec(dllexport) bool SKSEPlugin_Load(const SKSEInterface* skse)
    {
        auto& store = ConfigStore::Get();
        store.InitPaths();
        store.Log("StockingOil 1.1.8 (Standalone, Vanilla/ENB/CS Universal) loading...");

        store.Load();

        uint32_t rtVer = skse ? skse->runtimeVersion : 0;
        ResolveRuntimeAddresses(rtVer);

        if (!Hooks::InstallD3D11Hooks()) {
            store.Log("WARNING: D3D11 hooks failed.");
        }

        if (skse) {
            g_pluginHandle = skse->GetPluginHandle();
            g_messaging = reinterpret_cast<SKSEMessagingInterface*>(
                skse->QueryInterface(kInterface_Messaging));
            if (g_messaging && g_messaging->RegisterListener) {
                g_messaging->RegisterListener(g_pluginHandle, "SKSE", OnSKSEMessage);
            }
        }

        return true;
    }
}

BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID)
{
    return TRUE;
}
