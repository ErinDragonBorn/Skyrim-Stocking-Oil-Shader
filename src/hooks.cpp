#include "hooks.h"
#include "skse_minimal.h"
#include "config_store.h"
#include "ui_menu.h"
#include "smf_bridge.h"

#include "../external/minhook/include/MinHook.h"
#include "../external/imgui/imgui.h"
#include "../external/imgui/backends/imgui_impl_win32.h"
#include "../external/imgui/backends/imgui_impl_dx11.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wincodec.h>
#include "oil_ps_dxbc.h"
#include "builtin_normals.h"
#include <cstring>
#include <atomic>
#include <unordered_map>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace Hooks
{
    using FnPresent       = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT);
    using FnResizeBuffers = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
    using FnSetupGeometry = void(__fastcall*)(void* a_shader, void* a_pass, uint32_t a_flags);
    using FnDrawIndexed   = void(__stdcall*)(ID3D11DeviceContext*, UINT, UINT, INT);
    using FnGetBiped2     = void* const*(__fastcall*)(const void* refr);
    using FnD3D11CreateDevice = HRESULT(__stdcall*)(
        IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
        ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    using FnD3D11CreateDeviceAndSwapChain = HRESULT(__stdcall*)(
        IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
        const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);

    static FnPresent       oPresent       = nullptr;
    static FnResizeBuffers oResizeBuffers = nullptr;
    static FnSetupGeometry oSetupGeometry   = nullptr;
    static FnSetupGeometry oRestoreGeometry = nullptr;
    static FnD3D11CreateDevice             oD3D11CreateDevice             = nullptr;
    static FnD3D11CreateDeviceAndSwapChain oD3D11CreateDeviceAndSwapChain = nullptr;
    static void**          g_playerPtr    = nullptr;
    static bool            g_loggedBipedOnce = false;
    static bool            g_inDummyCreate   = false;

    static constexpr int   kMaxDrawHooks = 4;
    static void*           g_hookedDrawAddrs[kMaxDrawHooks] = {};
    static FnDrawIndexed   oDrawIndexedSlots[kMaxDrawHooks] = {};
    static int             g_hookedDrawCount = 0;
    static void*           g_lastCheckedDrawAddr = nullptr;

    static ID3D11Device*             g_device          = nullptr;
    static ID3D11DeviceContext*      g_context         = nullptr;
    static ID3D11Device*             g_fallbackDevice  = nullptr;
    static ID3D11DeviceContext*      g_fallbackContext = nullptr;
    static IDXGISwapChain*           g_swapChain       = nullptr;
    static ID3D11RenderTargetView*   g_rtv             = nullptr;
    static ID3D11PixelShader*        g_overlayPS       = nullptr;
    static ID3D11BlendState*         g_overlayBlend    = nullptr;
    static ID3D11DepthStencilState*  g_dssLessEqual    = nullptr;
    static ID3D11DepthStencilState*  g_dssGreaterEqual = nullptr;
    static ID3D11DepthStencilState*  g_dssAlways       = nullptr;
    static ID3D11SamplerState*       g_wrapSampler     = nullptr;
    static std::unordered_map<std::string, ID3D11ShaderResourceView*> g_extNormalCache;
    static HWND                      g_hwnd            = nullptr;
    static WNDPROC                   g_origWndProc     = nullptr;
    static bool                      g_isUnicodeWnd    = false;

    static ID3D11Buffer*             g_cbDisabled = nullptr;
    static ID3D11Buffer*             g_cbActive   = nullptr;
    static OilCBuffer                g_lastUploadedCB{};
    static bool                      g_hasUploadedCB = false;

    struct PendingDraw
    {
        bool                      active             = false;
        bool                      matched            = false;
        bool                      highlighted        = false;
        bool                      isModelSpaceNormal = false;
        ID3D11PixelShader*        firstPS            = nullptr;
        ID3D11ShaderResourceView* firstSRV0          = nullptr;
        OilPreset                 preset;
    };
    static thread_local PendingDraw  g_pendingDraw{};
    static std::atomic<int>          g_overlayDrawLogs{0};

    static std::atomic<bool>       g_d3dReady{false};
    static std::atomic<bool>       g_fallbackImguiReady{false};
    static std::atomic<ULONGLONG>  g_lastPresentTick{0};
    static std::atomic<bool>       g_loggedAltCtxOnce{false};
    static ULONGLONG               g_lastLateBindTick = 0;
    static ULONGLONG               g_startTick = 0;
    static bool                    g_prevToggleDown = false;
    static bool                    g_prevReloadDown = false;
    static bool                    g_prevEscDown    = false;
    static std::atomic<int>        g_loggedGeoCount{0};

    // Pure-C POD struct for SEH-safe extraction from Skyrim engine pointers
    struct RawGeoInfo
    {
        char  shapeName[256];
        char  diffusePath[512];
        void* ancestors[24];
        int   ancestorCount;
        bool  isSkinned;
        bool  isBodyOrHair;
        bool  isModelSpaceNormal;
        bool  isPlayer;
        bool  valid;
    };

    struct RawBipedEntry
    {
        void* partClone;
        char  armorName[256];
    };

    static bool IsReadablePtr(const void* p);

    static int SafeScanPlayerBiped(RawBipedEntry* outEntries, int maxEntries)
    {
        int count = 0;
        __try {
            if (!g_playerPtr || !IsReadablePtr(g_playerPtr)) return 0;
            void* player = *g_playerPtr;
            if (!IsReadablePtr(player)) return 0;

            void** vtbl = *reinterpret_cast<void***>(player);
            if (!IsReadablePtr(vtbl)) return 0;
            auto fnGetBiped2 = reinterpret_cast<FnGetBiped2>(vtbl[Skyrim1597::IDX_TESObjectREFR_GetBiped2]);
            if (!IsReadablePtr(reinterpret_cast<const void*>(fnGetBiped2))) return 0;

            void* const* bipedRef = fnGetBiped2(player);
            if (!IsReadablePtr(bipedRef)) return 0;
            void* biped = *bipedRef;
            if (!IsReadablePtr(biped)) return 0;

            uintptr_t baseArr = reinterpret_cast<uintptr_t>(biped) + Skyrim1597::OFF_BipedAnim_Objects;
            for (size_t i = 0; i < Skyrim1597::COUNT_BIPED_OBJECTS && count < maxEntries; ++i) {
                uintptr_t entry = baseArr + i * Skyrim1597::SIZE_BIPOBJECT;
                void* item      = *reinterpret_cast<void**>(entry + Skyrim1597::OFF_BIPOBJECT_Item);
                void* partClone = *reinterpret_cast<void**>(entry + Skyrim1597::OFF_BIPOBJECT_PartClone);
                if (!IsReadablePtr(item) || !IsReadablePtr(partClone)) continue;

                uint8_t formType = *reinterpret_cast<uint8_t*>(
                    reinterpret_cast<uintptr_t>(item) + Skyrim1597::OFF_TESForm_FormType);
                if (formType != Skyrim1597::FORMTYPE_Armor) continue;

                const char* fullName = *reinterpret_cast<const char**>(
                    reinterpret_cast<uintptr_t>(item) + Skyrim1597::OFF_TESObjectARMO_FullName);
                if (!IsReadablePtr(fullName) || fullName[0] == '\0') continue;

                outEntries[count].partClone = partClone;
                size_t k = 0;
                for (; k + 1 < sizeof(outEntries[count].armorName) && fullName[k] != '\0'; ++k) {
                    outEntries[count].armorName[k] = fullName[k];
                }
                outEntries[count].armorName[k] = '\0';
                ++count;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return count;
        }
        return count;
    }

    static void RefreshPlayerBipedAndPrune()
    {
        auto& store = ConfigStore::Get();

        // Refresh player's equipped BipedAnim -> ESP armor name map every 30 frames while scanner is active
        if ((store.currentFrame % 30) == 0 && (UIMenu::IsOpen() || SMFBridge::IsScannerActive())) {
            RawBipedEntry entries[42]{};
            int n = SafeScanPlayerBiped(entries, 42);
            std::lock_guard<std::mutex> lock(store.Mutex());
            store.bipedPartToArmorName.clear();
            for (int i = 0; i < n; ++i) {
                std::string clean = ConfigStore::SanitizeUtf8(entries[i].armorName);
                if (!clean.empty()) {
                    store.bipedPartToArmorName[entries[i].partClone] = clean;
                }
            }
            if (!g_loggedBipedOnce && n > 0) {
                g_loggedBipedOnce = true;
                store.Log("BipedAnim scan found %d equipped player armors (first: '%s').",
                    n, ConfigStore::SanitizeUtf8(entries[0].armorName).c_str());
            }
        }

        // Auto-prune stale observedParts every 60 frames so switching outfits auto-refreshes without clicking Clear
        if ((store.currentFrame % 60) == 0) {
            std::lock_guard<std::mutex> lock(store.Mutex());
            uint64_t cur = store.currentFrame;
            for (auto it = store.observedParts.begin(); it != store.observedParts.end(); ) {
                if (cur > it->second.lastSeenFrame + 180) {
                    it = store.observedParts.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    static bool IsReadablePtr(const void* p)
    {
        uintptr_t v = reinterpret_cast<uintptr_t>(p);
        return v > 0x10000ULL && v < 0x00007FFFFFFFFFFFULL;
    }

    static void SafeCopyStr(char* dst, size_t dstSize, const char* src)
    {
        if (!dst || dstSize == 0) return;
        dst[0] = '\0';
        if (!IsReadablePtr(src)) return;
        size_t i = 0;
        for (; i + 1 < dstSize; ++i) {
            char c = src[i];
            if (c == '\0') break;
            if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) {
                if (static_cast<unsigned char>(c) < 0x80) break;
            }
            dst[i] = c;
        }
        dst[i] = '\0';
    }

    static void SafeExtractDiffuse(void* prop, RawGeoInfo* out)
    {
        __try {
            if (!IsReadablePtr(prop)) return;
            uint64_t flags = *reinterpret_cast<uint64_t*>(
                reinterpret_cast<uintptr_t>(prop) + Skyrim1597::OFF_BSShaderProperty_Flags);
            out->isSkinned          = (flags & Skyrim1597::FLAG_Skinned) != 0;
            out->isBodyOrHair       = (flags & Skyrim1597::FLAG_BodyFaceHairMask) != 0;
            out->isModelSpaceNormal = (flags & (1ULL << 12)) != 0;

            void* mat = *reinterpret_cast<void**>(
                reinterpret_cast<uintptr_t>(prop) + Skyrim1597::OFF_BSShaderProperty_Material);
            if (IsReadablePtr(mat)) {
                void* diffTex = *reinterpret_cast<void**>(
                    reinterpret_cast<uintptr_t>(mat) + Skyrim1597::OFF_BSLightingMat_DiffuseTex);
                if (IsReadablePtr(diffTex)) {
                    const char* tname = *reinterpret_cast<const char**>(
                        reinterpret_cast<uintptr_t>(diffTex) + Skyrim1597::OFF_NiTexture_Name);
                    SafeCopyStr(out->diffusePath, sizeof(out->diffusePath), tname);
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out->diffusePath[0] = '\0';
        }
    }

    static void SafeExtractOwnerAndArmor(void* geom, RawGeoInfo* out)
    {
        out->ancestorCount = 0;
        __try {
            void* player = (g_playerPtr && IsReadablePtr(g_playerPtr)) ? *g_playerPtr : nullptr;
            void* cur = geom;
            for (int depth = 0; depth < 24 && IsReadablePtr(cur); ++depth) {
                out->ancestors[out->ancestorCount++] = cur;
                if (!out->isPlayer && player != nullptr) {
                    void* userData = *reinterpret_cast<void**>(
                        reinterpret_cast<uintptr_t>(cur) + Skyrim1597::OFF_NiAVObject_UserData);
                    if (userData == player) {
                        out->isPlayer = true;
                    }
                }
                cur = *reinterpret_cast<void**>(
                    reinterpret_cast<uintptr_t>(cur) + Skyrim1597::OFF_NiAVObject_Parent);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            // Keep whatever was already extracted
        }
    }

    static void SafeExtractGeometryInfo(void* a_pass, RawGeoInfo* out)
    {
        out->shapeName[0]       = '\0';
        out->diffusePath[0]     = '\0';
        out->ancestorCount      = 0;
        out->isSkinned          = false;
        out->isBodyOrHair       = false;
        out->isModelSpaceNormal = false;
        out->isPlayer           = false;
        out->valid              = false;

        void* geom = nullptr;
        void* prop = nullptr;
        __try {
            if (!IsReadablePtr(a_pass)) return;

            uintptr_t passAddr = reinterpret_cast<uintptr_t>(a_pass);
            geom = *reinterpret_cast<void**>(passAddr + Skyrim1597::OFF_BSRenderPass_Geometry);
            prop = *reinterpret_cast<void**>(passAddr + Skyrim1597::OFF_BSRenderPass_ShaderProperty);

            if (IsReadablePtr(geom)) {
                const char* sname = *reinterpret_cast<const char**>(
                    reinterpret_cast<uintptr_t>(geom) + Skyrim1597::OFF_NiObjectNET_Name);
                SafeCopyStr(out->shapeName, sizeof(out->shapeName), sname);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out->valid = false;
            return;
        }

        if (prop) SafeExtractDiffuse(prop, out);
        if (geom) SafeExtractOwnerAndArmor(geom, out);
        if (out->shapeName[0] == '\0' && out->diffusePath[0] != '\0') {
            std::strncpy(out->shapeName, "(unnamed)", sizeof(out->shapeName) - 1);
            out->shapeName[sizeof(out->shapeName) - 1] = '\0';
        }
        out->valid = (out->shapeName[0] != '\0');
    }

    static void CreateRenderTarget(IDXGISwapChain* sc)
    {
        if (g_rtv || !g_device || !sc) return;
        ID3D11Texture2D* backBuf = nullptr;
        if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuf))) && backBuf) {
            g_device->CreateRenderTargetView(backBuf, nullptr, &g_rtv);
            backBuf->Release();
        }
    }

    static void ReleaseRenderTarget()
    {
        if (g_rtv) {
            g_rtv->Release();
            g_rtv = nullptr;
        }
    }

    static void CreateConstantBuffers()
    {
        if (!g_device) return;

        if (!g_cbDisabled) {
            OilCBuffer zeroCB{};
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = sizeof(OilCBuffer);
            bd.Usage     = D3D11_USAGE_IMMUTABLE;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem = &zeroCB;
            HRESULT hr = g_device->CreateBuffer(&bd, &init, &g_cbDisabled);
            if (FAILED(hr)) {
                ConfigStore::Get().Log("ERROR CreateBuffer(cbDisabled) failed: 0x%08X", (unsigned)hr);
            }
        }

        if (!g_cbActive) {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth      = sizeof(OilCBuffer);
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            HRESULT hr = g_device->CreateBuffer(&bd, nullptr, &g_cbActive);
            if (FAILED(hr)) {
                ConfigStore::Get().Log("ERROR CreateBuffer(cbActive) failed: 0x%08X", (unsigned)hr);
            }
        }
    }

    static LRESULT CALLBACK hkWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
    {
        if (uMsg == WM_KEYDOWN || uMsg == WM_SYSKEYDOWN) {
            if (UIMenu::IsWaitingForKeyBind() && (lParam & (1 << 30)) == 0) {
                if (wParam != VK_SHIFT && wParam != VK_CONTROL && wParam != VK_MENU) {
                    UIMenu::OnKeyBindCaptured(static_cast<int>(wParam));
                }
                return 0;
            }
            int toggleKey = ConfigStore::Get().toggleKey;
            if (toggleKey != 0 && static_cast<int>(wParam) == toggleKey && (lParam & (1 << 30)) == 0) {
                UIMenu::Toggle();
                return 0;
            }
            if (wParam == VK_ESCAPE && UIMenu::IsOpen()) {
                UIMenu::SetOpen(false);
                return 0;
            }
        }

        if (UIMenu::IsOpen() && g_fallbackImguiReady.load()) {
            ImGui_ImplWin32_WndProcHandler(hWnd, uMsg, wParam, lParam);
            switch (uMsg) {
                case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
                case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
                case WM_MBUTTONDOWN: case WM_MBUTTONUP:
                case WM_MOUSEWHEEL:  case WM_MOUSEHWHEEL:
                case WM_MOUSEMOVE:
                case WM_KEYDOWN:     case WM_KEYUP:     case WM_CHAR:
                case WM_SYSKEYDOWN:  case WM_SYSKEYUP:
                    return 0;
            }
        }

        if (g_isUnicodeWnd) {
            return CallWindowProcW(g_origWndProc, hWnd, uMsg, wParam, lParam);
        }
        return CallWindowProcA(g_origWndProc, hWnd, uMsg, wParam, lParam);
    }

    static bool IsMainColorRTV(ID3D11RenderTargetView* rtv)
    {
        if (!rtv) return false;
        ID3D11Resource* res = nullptr;
        rtv->GetResource(&res);
        if (!res) return false;

        bool ok = false;
        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex))) && tex) {
            D3D11_TEXTURE2D_DESC td{};
            tex->GetDesc(&td);
            if (td.Width >= 640 && td.Height >= 360) {
                switch (td.Format) {
                    case DXGI_FORMAT_R16G16B16A16_FLOAT:
                    case DXGI_FORMAT_R11G11B10_FLOAT:
                    case DXGI_FORMAT_R8G8B8A8_UNORM:
                    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                    case DXGI_FORMAT_B8G8R8A8_UNORM:
                    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                    case DXGI_FORMAT_R10G10B10A2_UNORM:
                    case DXGI_FORMAT_R32G32B32A32_FLOAT:
                        ok = true;
                        break;
                    default:
                        break;
                }
            }
            tex->Release();
        }
        res->Release();
        return ok;
    }

    static ID3D11ShaderResourceView* GetOrLoadExtNormalSRV(const std::string& fileName)
    {
        if (fileName.empty() || !g_device || !g_context) return nullptr;
        auto it = g_extNormalCache.find(fileName);
        if (it != g_extNormalCache.end()) {
            return it->second;
        }
        // Cache nullptr first so missing/corrupt files are never retried every frame
        g_extNormalCache[fileName] = nullptr;

        // Convert texDir (ANSI from GetModuleFileNameA) and fileName (UTF-8 from u8string) separately
        auto toWide = [](const std::string& s, UINT cp) -> std::wstring {
            if (s.empty()) return {};
            int len = MultiByteToWideChar(cp, 0, s.c_str(), -1, nullptr, 0);
            if (len <= 1) return {};
            std::wstring ws(static_cast<size_t>(len - 1), L'\0');
            MultiByteToWideChar(cp, 0, s.c_str(), -1, ws.data(), len);
            return ws;
        };
        std::wstring wpath = toWide(ConfigStore::Get().GetTexDir(), CP_ACP) + L"\\" + toWide(fileName, CP_UTF8);
        bool diskFileExists = (!wpath.empty() && GetFileAttributesW(wpath.c_str()) != INVALID_FILE_ATTRIBUTES);

        const uint8_t* builtinData = nullptr;
        size_t         builtinSize = 0;
        if (!diskFileExists) {
            std::string low = ConfigStore::ToLowerAscii(fileName);
            if (low == "nylon_fine_knit.png") {
                builtinData = g_BuiltinNormal_NylonKnit;
                builtinSize = sizeof(g_BuiltinNormal_NylonKnit);
            } else if (low == "silk_twill.png") {
                builtinData = g_BuiltinNormal_SilkTwill;
                builtinSize = sizeof(g_BuiltinNormal_SilkTwill);
            } else if (low == "mesh_fishnet.png") {
                builtinData = g_BuiltinNormal_MeshFishnet;
                builtinSize = sizeof(g_BuiltinNormal_MeshFishnet);
            }
        }
        if (!diskFileExists && !builtinData) {
            ConfigStore::Get().Log("[ExtNormal] WARN: Texture file not found: '%s'", fileName.c_str());
            return nullptr;
        }

        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool didCoInit = SUCCEEDED(hrCo);

        IWICImagingFactory* factory = nullptr;
        IWICStream* stream = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICFormatConverter* conv = nullptr;
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;

        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (SUCCEEDED(hr) && factory) {
            if (diskFileExists) {
                hr = factory->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder);
            } else {
                hr = factory->CreateStream(&stream);
                if (SUCCEEDED(hr) && stream) {
                    hr = stream->InitializeFromMemory(const_cast<BYTE*>(builtinData), static_cast<DWORD>(builtinSize));
                }
                if (SUCCEEDED(hr) && stream) {
                    hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
                }
            }
        }
        if (SUCCEEDED(hr) && decoder) {
            hr = decoder->GetFrame(0, &frame);
        }
        if (SUCCEEDED(hr) && frame) {
            hr = factory->CreateFormatConverter(&conv);
        }
        if (SUCCEEDED(hr) && conv) {
            hr = conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
        }
        UINT width = 0, height = 0;
        if (SUCCEEDED(hr) && conv) {
            hr = conv->GetSize(&width, &height);
        }
        if (SUCCEEDED(hr) && width > 0 && height > 0 && width <= 4096 && height <= 4096) {
            std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
            hr = conv->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data());
            if (SUCCEEDED(hr)) {
                D3D11_TEXTURE2D_DESC td{};
                td.Width              = width;
                td.Height             = height;
                td.MipLevels          = 0; // full mip chain for zero shimmering
                td.ArraySize          = 1;
                td.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
                td.SampleDesc.Count   = 1;
                td.Usage              = D3D11_USAGE_DEFAULT;
                td.BindFlags          = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                td.MiscFlags          = D3D11_RESOURCE_MISC_GENERATE_MIPS;
                hr = g_device->CreateTexture2D(&td, nullptr, &tex);
                if (SUCCEEDED(hr) && tex) {
                    g_context->UpdateSubresource(tex, 0, nullptr, pixels.data(), width * 4, 0);
                    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
                    sd.Format                    = td.Format;
                    sd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
                    sd.Texture2D.MostDetailedMip = 0;
                    sd.Texture2D.MipLevels       = static_cast<UINT>(-1);
                    hr = g_device->CreateShaderResourceView(tex, &sd, &srv);
                    if (SUCCEEDED(hr) && srv) {
                        g_context->GenerateMips(srv);
                        g_extNormalCache[fileName] = srv;
                        ConfigStore::Get().Log("[ExtNormal] Loaded fabric normal '%s' (%ux%u, %s).",
                            fileName.c_str(), width, height, diskFileExists ? "disk" : "built-in");
                    }
                }
            }
        }
        if (!srv) {
            ConfigStore::Get().Log("[ExtNormal] WARN: Failed to load '%s' (hr=0x%08X).", fileName.c_str(), static_cast<unsigned>(hr));
        }

        if (tex)     tex->Release();
        if (conv)    conv->Release();
        if (frame)   frame->Release();
        if (decoder) decoder->Release();
        if (stream)  stream->Release();
        if (factory) factory->Release();
        if (didCoInit) CoUninitialize();
        return srv;
    }

    static void HandleDrawIndexed(FnDrawIndexed origDraw, ID3D11DeviceContext* ctx, UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation)
    {
        static thread_local bool s_inDrawIndexed = false;
        if (s_inDrawIndexed) {
            origDraw(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
            return;
        }
        struct ScopedGuard {
            bool& flag;
            explicit ScopedGuard(bool& f) : flag(f) { flag = true; }
            ~ScopedGuard() { flag = false; }
        } guard(s_inDrawIndexed);

        origDraw(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);

        if (!g_pendingDraw.active || !ctx || !g_overlayPS || !g_overlayBlend || !g_cbActive) {
            return;
        }
        if (ctx != g_context) {
            ID3D11Device* ctxDev = nullptr;
            ctx->GetDevice(&ctxDev);
            bool sameDevice = (ctxDev != nullptr && ctxDev == g_device);
            if (ctxDev) ctxDev->Release();
            if (!sameDevice) {
                return;
            }
            bool expected = false;
            if (g_loggedAltCtxOnce.compare_exchange_strong(expected, true)) {
                ConfigStore::Get().Log("[Standalone] Rendering overlay on wrapped/alternate ID3D11DeviceContext (%p != %p, same Device=%p).",
                    ctx, g_context, g_device);
            }
        }

        // Skip depth-only / shadow passes
        ID3D11PixelShader* prevPS = nullptr;
        ctx->PSGetShader(&prevPS, nullptr, nullptr);
        if (!prevPS) {
            g_pendingDraw.active = false;
            return;
        }

        // Support multi-partition skinned meshes (3BA/UBE/HDT-SMP split into multiple DrawIndexed calls per SetupGeometry):
        // Each partition can bind its own VB/IB, but all partitions of the same geometry share the exact same PS and diffuse SRV (t0),
        // and RestoreGeometry clears g_pendingDraw.active as soon as all partitions finish!
        ID3D11ShaderResourceView* curSRV0 = nullptr;
        ctx->PSGetShaderResources(0, 1, &curSRV0);
        if (g_pendingDraw.firstPS == nullptr) {
            g_pendingDraw.firstPS   = prevPS;
            g_pendingDraw.firstSRV0 = curSRV0;
        } else if (prevPS != g_pendingDraw.firstPS || curSRV0 != g_pendingDraw.firstSRV0) {
            g_pendingDraw.active = false;
            if (curSRV0) curSRV0->Release();
            prevPS->Release();
            return;
        }
        if (curSRV0) curSRV0->Release();

        PendingDraw d = g_pendingDraw;

        ID3D11RenderTargetView* rtv0 = nullptr;
        ID3D11DepthStencilView* dsv  = nullptr;
        ctx->OMGetRenderTargets(1, &rtv0, &dsv);
        bool validTarget = IsMainColorRTV(rtv0);
        if (rtv0) rtv0->Release();
        if (dsv)  dsv->Release();

        if (!validTarget) {
            prevPS->Release();
            return;
        }

        // Save states we touch
        ID3D11BlendState* prevBlend = nullptr;
        FLOAT prevBlendFactor[4] = {};
        UINT  prevSampleMask = 0xFFFFFFFF;
        ctx->OMGetBlendState(&prevBlend, prevBlendFactor, &prevSampleMask);

        ID3D11DepthStencilState* prevDSS = nullptr;
        UINT prevStencilRef = 0;
        ctx->OMGetDepthStencilState(&prevDSS, &prevStencilRef);

        ID3D11Buffer* prevCB13 = nullptr;
        ctx->PSGetConstantBuffers(13, 1, &prevCB13);

        // Choose depth state matching current Standard-Z or Reverse-Z pass with DepthWrite OFF
        ID3D11DepthStencilState* useDSS = g_dssLessEqual;
        if (prevDSS) {
            D3D11_DEPTH_STENCIL_DESC desc{};
            prevDSS->GetDesc(&desc);
            if (!desc.DepthEnable) {
                useDSS = g_dssAlways;
            } else if (desc.DepthFunc == D3D11_COMPARISON_GREATER || desc.DepthFunc == D3D11_COMPARISON_GREATER_EQUAL) {
                useDSS = g_dssGreaterEqual;
            } else {
                useDSS = g_dssLessEqual;
            }
        }

        ID3D11ShaderResourceView* extSRV = nullptr;
        if (d.matched && !d.preset.extNormalFile.empty() && d.preset.extNormalStrength > 0.001f) {
            extSRV = GetOrLoadExtNormalSRV(d.preset.extNormalFile);
        }

        float timeSec = d.highlighted ? (static_cast<float>(GetTickCount64() - g_startTick) * 0.001f) : 0.0f;
        OilCBuffer cb = PackOilCBuffer(d.preset, d.matched, d.highlighted ? 1.0f : 0.0f, timeSec);
        cb.reserved[0] = d.isModelSpaceNormal ? 1.0f : 0.0f;
        cb.extNormal[3] = (extSRV != nullptr) ? 1.0f : 0.0f;

        if (!g_hasUploadedCB || std::memcmp(&cb, &g_lastUploadedCB, sizeof(OilCBuffer)) != 0) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(g_cbActive, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                std::memcpy(mapped.pData, &cb, sizeof(OilCBuffer));
                ctx->Unmap(g_cbActive, 0);
                g_lastUploadedCB = cb;
                g_hasUploadedCB  = true;
            }
        }

        ID3D11ShaderResourceView* prevSRV15  = nullptr;
        ID3D11SamplerState*       prevSamp15 = nullptr;
        if (extSRV) {
            ctx->PSGetShaderResources(15, 1, &prevSRV15);
            ctx->PSGetSamplers(15, 1, &prevSamp15);
            ctx->PSSetShaderResources(15, 1, &extSRV);
            if (g_wrapSampler) {
                ctx->PSSetSamplers(15, 1, &g_wrapSampler);
            }
        }

        const FLOAT zeroFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        ctx->PSSetShader(g_overlayPS, nullptr, 0);
        ctx->PSSetConstantBuffers(13, 1, &g_cbActive);
        ctx->OMSetBlendState(g_overlayBlend, zeroFactor, 0xFFFFFFFF);
        if (useDSS) {
            ctx->OMSetDepthStencilState(useDSS, prevStencilRef);
        }

        origDraw(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);

        int lcnt = g_overlayDrawLogs.load(std::memory_order_relaxed);
        if (lcnt < 3 && g_overlayDrawLogs.compare_exchange_strong(lcnt, lcnt + 1)) {
            ConfigStore::Get().Log("[Standalone] Rendered overlay pass #%d (IndexCount=%u, matched=%d, highlight=%d, msn=%d)",
                lcnt + 1, IndexCount, d.matched ? 1 : 0, d.highlighted ? 1 : 0, d.isModelSpaceNormal ? 1 : 0);
        }

        // Restore all D3D11 state cleanly
        if (extSRV) {
            ctx->PSSetShaderResources(15, 1, &prevSRV15);
            ctx->PSSetSamplers(15, 1, &prevSamp15);
            if (prevSRV15)  prevSRV15->Release();
            if (prevSamp15) prevSamp15->Release();
        }
        ctx->PSSetShader(prevPS, nullptr, 0);
        ctx->PSSetConstantBuffers(13, 1, &prevCB13);
        ctx->OMSetBlendState(prevBlend, prevBlendFactor, prevSampleMask);
        ctx->OMSetDepthStencilState(prevDSS, prevStencilRef);

        prevPS->Release();
        if (prevCB13)  prevCB13->Release();
        if (prevBlend) prevBlend->Release();
        if (prevDSS)   prevDSS->Release();
    }

    template <int Slot>
    static void __stdcall hkDrawIndexedSlot(ID3D11DeviceContext* ctx, UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation)
    {
        HandleDrawIndexed(oDrawIndexedSlots[Slot], ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
    }

    static FnDrawIndexed const kDrawHookTrampolines[kMaxDrawHooks] = {
        &hkDrawIndexedSlot<0>,
        &hkDrawIndexedSlot<1>,
        &hkDrawIndexedSlot<2>,
        &hkDrawIndexedSlot<3>,
    };

    static void CreateOverlayResources()
    {
        if (!g_device) return;
        if (g_overlayPS)       { g_overlayPS->Release();       g_overlayPS       = nullptr; }
        if (g_overlayBlend)    { g_overlayBlend->Release();    g_overlayBlend    = nullptr; }
        if (g_dssLessEqual)    { g_dssLessEqual->Release();    g_dssLessEqual    = nullptr; }
        if (g_dssGreaterEqual) { g_dssGreaterEqual->Release(); g_dssGreaterEqual = nullptr; }
        if (g_dssAlways)       { g_dssAlways->Release();       g_dssAlways       = nullptr; }
        if (g_wrapSampler)     { g_wrapSampler->Release();     g_wrapSampler     = nullptr; }
        for (auto& kv : g_extNormalCache) {
            if (kv.second) kv.second->Release();
        }
        g_extNormalCache.clear();

        HRESULT hr = g_device->CreatePixelShader(
            g_StockingOilOverlayPS_DXBC, sizeof(g_StockingOilOverlayPS_DXBC), nullptr, &g_overlayPS);
        if (FAILED(hr)) {
            ConfigStore::Get().Log("ERROR: CreatePixelShader(StockingOilOverlay) failed: 0x%08X", (unsigned)hr);
        }

        // Premultiplied-style blend on RTV[0] ONLY (RTV[1..7] write-masked OFF so CS GBuffer is untouched!)
        D3D11_BLEND_DESC bd{};
        bd.AlphaToCoverageEnable  = FALSE;
        bd.IndependentBlendEnable = TRUE;
        bd.RenderTarget[0].BlendEnable           = TRUE;
        bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ZERO;
        bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;
        bd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
        for (int i = 1; i < 8; ++i) {
            bd.RenderTarget[i].BlendEnable           = FALSE;
            bd.RenderTarget[i].RenderTargetWriteMask = 0;
        }
        g_device->CreateBlendState(&bd, &g_overlayBlend);

        auto makeDSS = [&](BOOL depthEn, D3D11_COMPARISON_FUNC func, ID3D11DepthStencilState** out) {
            D3D11_DEPTH_STENCIL_DESC d{};
            d.DepthEnable    = depthEn;
            d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
            d.DepthFunc      = func;
            d.StencilEnable  = FALSE;
            g_device->CreateDepthStencilState(&d, out);
        };
        makeDSS(TRUE,  D3D11_COMPARISON_LESS_EQUAL,    &g_dssLessEqual);
        makeDSS(TRUE,  D3D11_COMPARISON_GREATER_EQUAL, &g_dssGreaterEqual);
        makeDSS(FALSE, D3D11_COMPARISON_ALWAYS,        &g_dssAlways);

        D3D11_SAMPLER_DESC sd{};
        sd.Filter         = D3D11_FILTER_ANISOTROPIC;
        sd.AddressU       = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.AddressV       = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.AddressW       = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.MaxAnisotropy  = 8;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MinLOD         = 0.0f;
        sd.MaxLOD         = D3D11_FLOAT32_MAX;
        g_device->CreateSamplerState(&sd, &g_wrapSampler);
    }

    static void HookContextDrawIndexed(ID3D11DeviceContext* ctx)
    {
        if (!ctx) return;
        void** vtbl = *reinterpret_cast<void***>(ctx);
        if (!IsReadablePtr(vtbl)) return;
        void* pDrawIndexed = vtbl[12]; // ID3D11DeviceContext::DrawIndexed
        if (!pDrawIndexed || pDrawIndexed == g_lastCheckedDrawAddr) return;
        g_lastCheckedDrawAddr = pDrawIndexed;

        for (int i = 0; i < g_hookedDrawCount; ++i) {
            if (g_hookedDrawAddrs[i] == pDrawIndexed || reinterpret_cast<void*>(kDrawHookTrampolines[i]) == pDrawIndexed) {
                return;
            }
        }
        if (g_hookedDrawCount >= kMaxDrawHooks) return;

        MH_STATUS st = MH_Initialize();
        if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) return;

        int slot = g_hookedDrawCount;
        if (MH_CreateHook(pDrawIndexed, reinterpret_cast<void*>(kDrawHookTrampolines[slot]), reinterpret_cast<void**>(&oDrawIndexedSlots[slot])) == MH_OK &&
            MH_EnableHook(pDrawIndexed) == MH_OK) {
            g_hookedDrawAddrs[slot] = pDrawIndexed;
            g_hookedDrawCount++;
            ConfigStore::Get().Log("[Standalone] Hooked ID3D11DeviceContext::DrawIndexed slot #%d at %p!", slot, pDrawIndexed);
        }
    }

    static void CaptureRealD3D11Device(ID3D11Device* dev, ID3D11DeviceContext* ctx, const char* source, bool forceReplace = false)
    {
        if (!dev) return;
        if (g_device == dev && (!ctx || g_context == ctx) && g_cbDisabled && g_cbActive && g_overlayPS) return;
        if (g_device && !forceReplace) return;

        if (g_cbDisabled) { g_cbDisabled->Release(); g_cbDisabled = nullptr; }
        if (g_cbActive)   { g_cbActive->Release();   g_cbActive   = nullptr; }
        if (g_context)    { g_context->Release();    g_context    = nullptr; }
        if (g_device)     { g_device->Release();     g_device     = nullptr; }
        g_hasUploadedCB = false;

        g_device = dev;
        g_device->AddRef();
        if (ctx) {
            g_context = ctx;
            g_context->AddRef();
        } else {
            g_device->GetImmediateContext(&g_context);
        }
        if (g_startTick == 0) g_startTick = GetTickCount64();
        CreateConstantBuffers();
        CreateOverlayResources();
        HookContextDrawIndexed(g_context);
        ConfigStore::Get().Log("Captured real D3D11 device via %s (Device=%p, Context=%p, overlayPS=%p, blend=%p).",
            source, g_device, g_context, g_overlayPS, g_overlayBlend);
    }

    static void SafeBindFromGameRenderer(uintptr_t base)
    {
        if (SkyrimRuntime::RVA_Renderer_Singleton == 0) return;
        ID3D11Device*        realDev = nullptr;
        ID3D11DeviceContext* realCtx = nullptr;
        __try {
            uintptr_t rendererAddr = base + SkyrimRuntime::RVA_Renderer_Singleton;
            void* devPtr = *reinterpret_cast<void**>(rendererAddr + SkyrimRuntime::OFF_Renderer_Device);
            void* ctxPtr = *reinterpret_cast<void**>(rendererAddr + SkyrimRuntime::OFF_Renderer_Context);
            if (IsReadablePtr(devPtr) && IsReadablePtr(ctxPtr)) {
                realDev = reinterpret_cast<ID3D11Device*>(devPtr);
                realCtx = reinterpret_cast<ID3D11DeviceContext*>(ctxPtr);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            realDev = nullptr;
            realCtx = nullptr;
        }
        if (realDev && realCtx) {
            CaptureRealD3D11Device(realDev, realCtx, "BSGraphics::Renderer", true);
        }
    }

    static HRESULT __stdcall hkD3D11CreateDevice(
        IDXGIAdapter* pAdapter, D3D_DRIVER_TYPE DriverType, HMODULE Software, UINT Flags,
        const D3D_FEATURE_LEVEL* pFeatureLevels, UINT FeatureLevels, UINT SDKVersion,
        ID3D11Device** ppDevice, D3D_FEATURE_LEVEL* pFeatureLevel, ID3D11DeviceContext** ppImmediateContext)
    {
        HRESULT hr = oD3D11CreateDevice(pAdapter, DriverType, Software, Flags, pFeatureLevels, FeatureLevels, SDKVersion,
            ppDevice, pFeatureLevel, ppImmediateContext);
        if (!g_inDummyCreate && SUCCEEDED(hr) && ppDevice && *ppDevice && !g_fallbackDevice) {
            g_fallbackDevice  = *ppDevice;
            g_fallbackContext = ppImmediateContext ? *ppImmediateContext : nullptr;
        }
        return hr;
    }

    static HRESULT __stdcall hkD3D11CreateDeviceAndSwapChain(
        IDXGIAdapter* pAdapter, D3D_DRIVER_TYPE DriverType, HMODULE Software, UINT Flags,
        const D3D_FEATURE_LEVEL* pFeatureLevels, UINT FeatureLevels, UINT SDKVersion,
        const DXGI_SWAP_CHAIN_DESC* pSwapChainDesc, IDXGISwapChain** ppSwapChain,
        ID3D11Device** ppDevice, D3D_FEATURE_LEVEL* pFeatureLevel, ID3D11DeviceContext** ppImmediateContext)
    {
        HRESULT hr = oD3D11CreateDeviceAndSwapChain(pAdapter, DriverType, Software, Flags, pFeatureLevels, FeatureLevels, SDKVersion,
            pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
        if (!g_inDummyCreate && SUCCEEDED(hr) && ppDevice && *ppDevice) {
            bool isTinyProbe = (pSwapChainDesc && pSwapChainDesc->BufferDesc.Width > 0 && pSwapChainDesc->BufferDesc.Width <= 256 &&
                                pSwapChainDesc->BufferDesc.Height > 0 && pSwapChainDesc->BufferDesc.Height <= 256);
            if (!isTinyProbe) {
                // Record latest non-tiny device as DX12-FrameGen fallback (do NOT hook DrawIndexed yet!)
                g_fallbackDevice  = *ppDevice;
                g_fallbackContext = ppImmediateContext ? *ppImmediateContext : nullptr;
            }
        }
        return hr;
    }

    static void InitD3DResources(IDXGISwapChain* sc)
    {
        if (g_d3dReady.load()) return;

        g_swapChain = sc;
        if (g_startTick == 0) g_startTick = GetTickCount64();

        // Always grab HWND first (works even on DX12 FrameGen swapchains so F10/PageDown hotkeys work!)
        DXGI_SWAP_CHAIN_DESC sd{};
        if (SUCCEEDED(sc->GetDesc(&sd)) && sd.OutputWindow) {
            g_hwnd = sd.OutputWindow;
        }

        // If D3D11CreateDevice hook didn't already capture the device, try SwapChain::GetDevice(ID3D11Device)
        if (!g_device) {
            ID3D11Device* scDev = nullptr;
            if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&scDev))) && scDev) {
                CaptureRealD3D11Device(scDev, nullptr, "SwapChain::GetDevice");
                scDev->Release();
            } else {
                ConfigStore::Get().Log("Note: SwapChain is non-D3D11 (e.g. DX12 FrameGen); relying on D3D11CreateDevice hook (Device=%p, HWND=%p).", g_device, g_hwnd);
            }
        }

        g_d3dReady.store(true);

        if (SMFBridge::IsAvailable()) {
            ConfigStore::Get().Log("Overlay ready (using SKSE Menu Framework native floating window; HWND=%p, Device=%p).", g_hwnd, g_device);
            return;
        }

        if (!g_device || !g_context) return;

        // Fallback standalone ImGui only if SKSE Menu Framework is NOT installed
        CreateRenderTarget(sc);
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        UIMenu::InitializeFonts();
        ImGui_ImplWin32_Init(g_hwnd);
        ImGui_ImplDX11_Init(g_device, g_context);

        if (g_hwnd && !g_origWndProc) {
            g_isUnicodeWnd = (IsWindowUnicode(g_hwnd) != FALSE);
            if (g_isUnicodeWnd) {
                g_origWndProc = reinterpret_cast<WNDPROC>(
                    SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(hkWndProc)));
            } else {
                g_origWndProc = reinterpret_cast<WNDPROC>(
                    SetWindowLongPtrA(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(hkWndProc)));
            }
        }
        g_fallbackImguiReady.store(true);
        ConfigStore::Get().Log("D3D11 fallback standalone overlay initialized.");
    }

    static ULONGLONG                 g_lastGeoPollTick = 0;

    static void PollSMFHotkeys()
    {
        if (!g_hwnd) {
            g_hwnd = FindWindowA("Skyrim Special Edition", nullptr);
        }
        if (!g_hwnd || GetForegroundWindow() != g_hwnd) return;
        if (SMFBridge::IsWaitingForKeyBind()) {
            g_prevToggleDown = true; // prevent newly bound key from immediately firing
            return;
        }

        int toggleKey = ConfigStore::Get().toggleKey;
        if (toggleKey != 0) {
            bool down = (GetAsyncKeyState(toggleKey) & 0x8000) != 0;
            if (down && !g_prevToggleDown) {
                SMFBridge::ToggleFloatingWindow();
            }
            g_prevToggleDown = down;
        }

        bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        bool f8Down   = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        bool reloadDown = ctrlDown && f8Down;
        if (reloadDown && !g_prevReloadDown) {
            ConfigStore::Get().Load();
        }
        g_prevReloadDown = reloadDown;

        bool escDown = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        if (escDown && !g_prevEscDown && SMFBridge::IsFloatingWindowOpen()) {
            SMFBridge::SetFloatingWindowOpen(false);
        }
        g_prevEscDown = escDown;
    }

    static HRESULT __stdcall hkPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags)
    {
        g_lastPresentTick.store(GetTickCount64(), std::memory_order_relaxed);
        if (!g_d3dReady.load()) {
            InitD3DResources(pSwapChain);
        }

        ConfigStore::Get().currentFrame++;
        RefreshPlayerBipedAndPrune();

        if (SMFBridge::IsAvailable()) {
            PollSMFHotkeys();
        } else if (g_fallbackImguiReady.load() && UIMenu::IsOpen()) {
            if (!g_rtv) CreateRenderTarget(pSwapChain);
            if (g_rtv && g_context) {
                ID3D11RenderTargetView* prevRTVs[8] = {};
                ID3D11DepthStencilView* prevDSV     = nullptr;
                g_context->OMGetRenderTargets(8, prevRTVs, &prevDSV);

                ImGui::GetIO().MouseDrawCursor = true;
                ImGui_ImplDX11_NewFrame();
                ImGui_ImplWin32_NewFrame();
                ImGui::NewFrame();
                UIMenu::Render();
                ImGui::Render();

                g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
                ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

                g_context->OMSetRenderTargets(8, prevRTVs, prevDSV);
                for (int i = 0; i < 8; ++i) {
                    if (prevRTVs[i]) prevRTVs[i]->Release();
                }
                if (prevDSV) prevDSV->Release();
            }
        } else if (g_fallbackImguiReady.load()) {
            ImGui::GetIO().MouseDrawCursor = false;
        }

        return oPresent(pSwapChain, SyncInterval, Flags);
    }

    static HRESULT __stdcall hkResizeBuffers(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags)
    {
        ReleaseRenderTarget();
        HRESULT hr = oResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
        if (SUCCEEDED(hr) && g_fallbackImguiReady.load()) {
            CreateRenderTarget(pSwapChain);
        }
        return hr;
    }

    static void __fastcall hkRestoreGeometry(void* a_shader, void* a_pass, uint32_t a_flags)
    {
        g_pendingDraw.active    = false;
        g_pendingDraw.firstPS   = nullptr;
        g_pendingDraw.firstSRV0 = nullptr;
        oRestoreGeometry(a_shader, a_pass, a_flags);
    }

    static void __fastcall hkSetupGeometry(void* a_shader, void* a_pass, uint32_t a_flags)
    {
        g_pendingDraw.active    = false;
        g_pendingDraw.firstPS   = nullptr;
        g_pendingDraw.firstSRV0 = nullptr;
        oSetupGeometry(a_shader, a_pass, a_flags);

        // Drive per-frame hotkey polling & biped scan whenever Present hook is skipped (ENB)
        // OR bypassed by a DX12 FrameGen / Streamline SwapChain (e.g. TheosRenderPipeline)
        ULONGLONG now = GetTickCount64();
        if (now - g_lastGeoPollTick >= 16ULL) {
            g_lastGeoPollTick = now;
            ULONGLONG lastPres = g_lastPresentTick.load(std::memory_order_relaxed);
            if (!oPresent || lastPres == 0 || (now - lastPres) > 250ULL) {
                ConfigStore::Get().currentFrame++;
                RefreshPlayerBipedAndPrune();
                if (SMFBridge::IsAvailable()) {
                    PollSMFHotkeys();
                }
            }
        }

        if (!g_context || !g_cbDisabled || !g_cbActive || !g_overlayPS) {
            if (now - g_lastLateBindTick >= 500ULL) {
                g_lastLateBindTick = now;
                if (uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr))) {
                    SafeBindFromGameRenderer(base);
                }
            }
            if (!g_context || !g_cbDisabled || !g_cbActive || !g_overlayPS) {
                return;
            }
        }

        RawGeoInfo info{};
        SafeExtractGeometryInfo(a_pass, &info);

        if (!info.valid) {
            return;
        }

        int cnt = g_loggedGeoCount.load(std::memory_order_relaxed);
        if (cnt < 8 && g_loggedGeoCount.compare_exchange_strong(cnt, cnt + 1)) {
            ConfigStore::Get().Log("SetupGeometry sample #%d: shape='%s' skinned=%d diffuse='%s'",
                cnt + 1, info.shapeName, info.isSkinned ? 1 : 0, info.diffusePath);
        }

        auto& store = ConfigStore::Get();
        bool matched = false;
        bool highlighted = false;
        OilPreset presetCopy;

        {
            std::lock_guard<std::mutex> lock(store.Mutex());

            // Always record visible parts while scanner is active; skinned parts never dropped by cap
            if (UIMenu::IsOpen() || SMFBridge::IsScannerActive()) {
                std::string armorName;
                if (!store.bipedPartToArmorName.empty()) {
                    for (int a = 0; a < info.ancestorCount; ++a) {
                        auto bit = store.bipedPartToArmorName.find(info.ancestors[a]);
                        if (bit != store.bipedPartToArmorName.end()) {
                            armorName = bit->second;
                            break;
                        }
                    }
                }

                std::string file = ConfigStore::ExtractFileName(info.diffusePath);
                std::string key  = ConfigStore::ToLowerAscii(std::string(info.shapeName) + "|" + file);
                auto it = store.observedParts.find(key);
                if (it != store.observedParts.end()) {
                    it->second.lastSeenFrame = store.currentFrame;
                    it->second.isSkinned     = info.isSkinned;
                    it->second.isBodyOrHair  = info.isBodyOrHair;
                    if (info.isPlayer) it->second.isPlayer = true;
                    if (!armorName.empty()) {
                        it->second.armorName = armorName;
                    }
                } else if (info.isSkinned || info.isPlayer || store.observedParts.size() < 256) {
                    ObservedPart op;
                    op.shapeName     = info.shapeName;
                    op.armorName     = armorName;
                    op.diffusePath   = info.diffusePath;
                    op.diffuseFile   = file;
                    op.isSkinned     = info.isSkinned;
                    op.isBodyOrHair  = info.isBodyOrHair;
                    op.isPlayer      = info.isPlayer;
                    op.lastSeenFrame = store.currentFrame;
                    store.observedParts.emplace(std::move(key), std::move(op));
                }
            }

            if (!store.rules.empty() || !store.highlightShape.empty()) {
                const OilPreset* p = store.MatchRuleAndPreset(info.shapeName, info.diffusePath, info.isPlayer, highlighted);
                if (p) {
                    presetCopy = *p;
                    matched    = true;
                }
            }
        }

        if (matched || highlighted) {
            // Re-check g_context->vtbl[12] in case d3d11.dll CContext dynamically switched vtables
            // (e.g. under TheosRenderPipeline / DX12 FrameGen interop)
            if (g_context) {
                void** curVtbl = *reinterpret_cast<void***>(g_context);
                if (curVtbl && curVtbl[12] != g_lastCheckedDrawAddr) {
                    HookContextDrawIndexed(g_context);
                }
            }
            g_pendingDraw.active             = true;
            g_pendingDraw.matched            = matched;
            g_pendingDraw.highlighted        = highlighted;
            g_pendingDraw.isModelSpaceNormal = info.isModelSpaceNormal;
            g_pendingDraw.preset             = presetCopy;
        } else {
            g_pendingDraw.active = false;
        }
    }

    bool InstallD3D11Hooks()
    {
        MH_STATUS mhSt = MH_Initialize();
        if (mhSt != MH_OK && mhSt != MH_ERROR_ALREADY_INITIALIZED) {
            ConfigStore::Get().Log("ERROR MH_Initialize failed (%d).", static_cast<int>(mhSt));
            return false;
        }

        // Detect ENB proxy d3d11.dll (lives in Skyrim game dir, not System32).
        // Never hook ENB's packed d3d11.dll exports or ENB's wrapped SwapChain::Present!
        // Instead, we bind cleanly via BSGraphics::Renderer in kMessage_DataLoaded.
        HMODULE hD3D11 = GetModuleHandleA("d3d11.dll");
        if (hD3D11) {
            char modPath[MAX_PATH] = {};
            if (GetModuleFileNameA(hD3D11, modPath, MAX_PATH) > 0) {
                std::string pLow = ConfigStore::ToLowerAscii(modPath);
                if (pLow.find("\\windows\\") == std::string::npos) {
                    ConfigStore::Get().Log("[Standalone] ENB / proxy d3d11.dll detected (%s): skipping Present hook for 100%% ENB stability!", modPath);
                    return true;
                }
            }
        } else {
            hD3D11 = LoadLibraryA("d3d11.dll");
        }

        // On genuine Windows System32 d3d11.dll (non-ENB), hook D3D11CreateDevice / D3D11CreateDeviceAndSwapChain
        // so DX12 FrameGen / Streamline SwapChains (where SwapChain::GetDevice(ID3D11Device) fails) still capture the real D3D11 device.
        if (hD3D11) {
            void* pCreateDev = reinterpret_cast<void*>(GetProcAddress(hD3D11, "D3D11CreateDevice"));
            void* pCreateDevSC = reinterpret_cast<void*>(GetProcAddress(hD3D11, "D3D11CreateDeviceAndSwapChain"));
            if (pCreateDev && MH_CreateHook(pCreateDev, reinterpret_cast<void*>(&hkD3D11CreateDevice), reinterpret_cast<void**>(&oD3D11CreateDevice)) == MH_OK) {
                MH_EnableHook(pCreateDev);
            }
            if (pCreateDevSC && MH_CreateHook(pCreateDevSC, reinterpret_cast<void*>(&hkD3D11CreateDeviceAndSwapChain), reinterpret_cast<void**>(&oD3D11CreateDeviceAndSwapChain)) == MH_OK) {
                MH_EnableHook(pCreateDevSC);
            }
            ConfigStore::Get().Log("Hooked genuine Windows d3d11.dll device creation (DX12 FrameGen compatible).");
        }

        WNDCLASSEXA wc{};
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_CLASSDC;
        wc.lpfnWndProc   = DefWindowProcA;
        wc.hInstance     = GetModuleHandleA(nullptr);
        wc.lpszClassName = "StockingOilDummyWnd";
        RegisterClassExA(&wc);

        HWND dummyWnd = CreateWindowExA(0, wc.lpszClassName, "", WS_OVERLAPPEDWINDOW,
            0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount       = 1;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage       = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow      = dummyWnd;
        sd.SampleDesc.Count  = 1;
        sd.Windowed          = TRUE;
        sd.SwapEffect        = DXGI_SWAP_EFFECT_DISCARD;

        IDXGISwapChain*      dummySC  = nullptr;
        ID3D11Device*        dummyDev = nullptr;
        ID3D11DeviceContext* dummyCtx = nullptr;
        D3D_FEATURE_LEVEL    fl{};

        g_inDummyCreate = true;
        HRESULT hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION,
            &sd, &dummySC, &dummyDev, &fl, &dummyCtx);

        if (FAILED(hr)) {
            hr = D3D11CreateDeviceAndSwapChain(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                nullptr, 0, D3D11_SDK_VERSION,
                &sd, &dummySC, &dummyDev, &fl, &dummyCtx);
        }
        g_inDummyCreate = false;

        bool ok = false;
        if (SUCCEEDED(hr) && dummySC) {
            void** vtbl = *reinterpret_cast<void***>(dummySC);
            void* pPresent       = vtbl[8];
            void* pResizeBuffers = vtbl[13];

            if (MH_CreateHook(pPresent, &hkPresent, reinterpret_cast<void**>(&oPresent)) == MH_OK &&
                MH_CreateHook(pResizeBuffers, &hkResizeBuffers, reinterpret_cast<void**>(&oResizeBuffers)) == MH_OK) {
                MH_EnableHook(pPresent);
                MH_EnableHook(pResizeBuffers);
                ok = true;
                ConfigStore::Get().Log("Installed DXGI Present (%p) and ResizeBuffers (%p) hooks.", pPresent, pResizeBuffers);
            } else {
                ConfigStore::Get().Log("ERROR MH_CreateHook on DXGI SwapChain failed.");
            }
        } else {
            ConfigStore::Get().Log("ERROR dummy D3D11CreateDeviceAndSwapChain failed: 0x%08X", (unsigned)hr);
        }

        if (dummyCtx) dummyCtx->Release();
        if (dummyDev) dummyDev->Release();
        if (dummySC)  dummySC->Release();
        if (dummyWnd) DestroyWindow(dummyWnd);
        UnregisterClassA(wc.lpszClassName, wc.hInstance);

        return ok;
    }

    bool InstallGameHooks()
    {
        uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        if (!base) return false;

        g_playerPtr = reinterpret_cast<void**>(base + Skyrim1597::RVA_PlayerCharacter_Singleton);
        SafeBindFromGameRenderer(base);
        if (!g_device && g_fallbackDevice) {
            CaptureRealD3D11Device(g_fallbackDevice, g_fallbackContext, "D3D11CreateDeviceFallback", false);
        }

        void** vtbl = reinterpret_cast<void**>(base + Skyrim1597::RVA_BSLightingShader_Vtbl);
        void** slotSetup   = &vtbl[Skyrim1597::IDX_BSLightingShader_SetupGeometry];
        void** slotRestore = &vtbl[Skyrim1597::IDX_BSLightingShader_SetupGeometry + 1];

        DWORD oldProt = 0;
        if (!VirtualProtect(slotSetup, sizeof(void*) * 2, PAGE_READWRITE, &oldProt)) {
            ConfigStore::Get().Log("ERROR VirtualProtect on BSLightingShader vtable[6..7] (%p) failed.", slotSetup);
            return false;
        }

        oSetupGeometry   = reinterpret_cast<FnSetupGeometry>(*slotSetup);
        *slotSetup       = reinterpret_cast<void*>(&hkSetupGeometry);
        oRestoreGeometry = reinterpret_cast<FnSetupGeometry>(*slotRestore);
        *slotRestore     = reinterpret_cast<void*>(&hkRestoreGeometry);

        VirtualProtect(slotSetup, sizeof(void*) * 2, oldProt, &oldProt);

        ConfigStore::Get().Log("Hooked BSLightingShader::SetupGeometry[6] & RestoreGeometry[7] at %p.", slotSetup);
        return true;
    }
}
