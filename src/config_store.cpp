#include "config_store.h"
#include "builtin_languages.h"
#include "pinyin_table.h"
#include "../external/json/json.hpp"

#include <Windows.h>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <cstdarg>
#include <cstdio>
#include <filesystem>

using json = nlohmann::json;

ConfigStore& ConfigStore::Get()
{
    static ConfigStore inst;
    return inst;
}

std::string ConfigStore::ToLowerAscii(const std::string& s)
{
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c == '/') c = '\\';
    }
    return out;
}

std::string ConfigStore::ExtractFileName(const std::string& path)
{
    size_t pos = path.find_last_of("\\/");
    if (pos == std::string::npos) return path;
    return path.substr(pos + 1);
}

// Builds both full Pinyin (e.g. "baizhequn") and Pinyin initials (e.g. "bzq") for UTF-8 text
// using the embedded Unicode CJK (U+4E00..U+9FFF) table, preserving ASCII letters/digits.
static void ExtractPinyinFullAndInitials(const std::string& utf8, std::string& outFull, std::string& outInitials)
{
    outFull.clear();
    outInitials.clear();
    if (utf8.empty()) return;
    outFull.reserve(utf8.size() * 2);
    outInitials.reserve(utf8.size());

    const unsigned char* s = reinterpret_cast<const unsigned char*>(utf8.data());
    const size_t n = utf8.size();
    for (size_t i = 0; i < n; ) {
        uint32_t cp = 0;
        unsigned char c = s[i];
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((c & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
            i += 4;
        } else {
            i += 1;
            continue;
        }

        if (cp < 0x80) {
            if (cp >= 'A' && cp <= 'Z') {
                char lc = static_cast<char>(cp - 'A' + 'a');
                outFull.push_back(lc);
                outInitials.push_back(lc);
            } else if ((cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9')) {
                char lc = static_cast<char>(cp);
                outFull.push_back(lc);
                outInitials.push_back(lc);
            }
        } else if (cp >= kPinyinCjkStart && cp <= kPinyinCjkEnd) {
            uint16_t idx = g_CjkToPinyinIdx[cp - kPinyinCjkStart];
            if (idx > 0 && idx < kPinyinSylCount) {
                const char* py = g_PinyinSyllables[idx];
                if (py && py[0]) {
                    outFull += py;
                    outInitials.push_back(py[0]);
                }
            }
        }
    }
}

bool ConfigStore::MatchesSearch(const std::string& textUtf8, const std::string& queryLower)
{
    if (queryLower.empty()) return true;
    if (textUtf8.empty()) return false;
    if (ToLowerAscii(textUtf8).find(queryLower) != std::string::npos) {
        return true;
    }
    // Check full Pinyin & Pinyin initials when query is ASCII letters/digits (ignoring spaces)
    std::string cleanQ;
    cleanQ.reserve(queryLower.size());
    bool asciiAlnum = true;
    for (unsigned char c : queryLower) {
        if (c == ' ' || c == '\t') continue;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            cleanQ.push_back(static_cast<char>(c));
        } else {
            asciiAlnum = false;
            break;
        }
    }
    if (asciiAlnum && !cleanQ.empty()) {
        std::string fullPy, initPy;
        ExtractPinyinFullAndInitials(textUtf8, fullPy, initPy);
        if (fullPy.find(cleanQ) != std::string::npos || initPy.find(cleanQ) != std::string::npos) {
            return true;
        }
    }
    return false;
}

static bool IsHexDigitAscii(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// Canonicalizes RaceMenu/Skyrim runtime node names such as "(FE182B57)[1]/ (FE182B6F) [100%]"
// so ESL/ESP load-order shifts, slot index changes, or character weight changes still match saved rules:
// - "(FEXXXYYY)" (light plugin FormID) -> "(fe*yyy)" (masks 12-bit light load index, keeps 12-bit local ID)
// - "(XXYYYYYY)" (full plugin FormID)  -> "(*yyyyyy)" (masks 8-bit load index, keeps 24-bit local ID)
// - "[123]" (slot index)               -> "[slot]"
// - "[100%]" (weight %)                -> "[wt]"
// - ignores ASCII case & whitespace
std::string ConfigStore::CanonicalizeShapeName(const std::string& raw)
{
    std::string s = ToLowerAscii(raw);
    std::string out;
    out.reserve(s.size());

    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        char c = s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++i;
            continue;
        }
        // Check for "(XXXXXXXX)" 8-hex-digit runtime FormID
        if (c == '(' && i + 9 < n && s[i + 9] == ')') {
            bool allHex = true;
            for (size_t k = 1; k <= 8; ++k) {
                if (!IsHexDigitAscii(s[i + k])) {
                    allHex = false;
                    break;
                }
            }
            if (allHex) {
                if (s[i + 1] == 'f' && s[i + 2] == 'e') {
                    // ESL light plugin: keep "fe*" + last 3 hex digits (12-bit local record ID)
                    out += "(fe*";
                    out.append(s, i + 6, 3);
                    out += ')';
                } else {
                    // Full plugin: keep "*" + last 6 hex digits (24-bit local record ID)
                    out += "(*";
                    out.append(s, i + 3, 6);
                    out += ')';
                }
                i += 10;
                continue;
            }
        }
        // Check for "[digits]" (slot) or "[digits%]" (weight percentage)
        if (c == '[') {
            size_t closePos = s.find(']', i + 1);
            if (closePos != std::string::npos && closePos > i + 1) {
                bool isPct = (s[closePos - 1] == '%');
                size_t numEnd = isPct ? (closePos - 1) : closePos;
                bool allDigits = (numEnd > i + 1);
                for (size_t k = i + 1; k < numEnd; ++k) {
                    if (s[k] < '0' || s[k] > '9') {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits) {
                    out += isPct ? "[wt]" : "[slot]";
                    i = closePos + 1;
                    continue;
                }
            }
        }
        out.push_back(c);
        ++i;
    }
    return out;
}

// Guarantees valid UTF-8 for ImGui & JSON regardless of ESP language (English/Chinese/Japanese/ANSI)
std::string ConfigStore::SanitizeUtf8(const char* raw)
{
    if (!raw || !raw[0]) return {};
    std::string out;
    const unsigned char* s = reinterpret_cast<const unsigned char*>(raw);
    size_t i = 0;
    while (s[i] && out.size() < 240) {
        unsigned char c = s[i];
        if (c < 0x20) {
            ++i;
            continue;
        }
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
            ++i;
        } else if ((c & 0xE0) == 0xC0 && (s[i + 1] & 0xC0) == 0x80) {
            out.push_back(static_cast<char>(s[i]));
            out.push_back(static_cast<char>(s[i + 1]));
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && (s[i + 1] & 0xC0) == 0x80 && (s[i + 2] & 0xC0) == 0x80) {
            out.push_back(static_cast<char>(s[i]));
            out.push_back(static_cast<char>(s[i + 1]));
            out.push_back(static_cast<char>(s[i + 2]));
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && (s[i + 1] & 0xC0) == 0x80 && (s[i + 2] & 0xC0) == 0x80 && (s[i + 3] & 0xC0) == 0x80) {
            out.push_back(static_cast<char>(s[i]));
            out.push_back(static_cast<char>(s[i + 1]));
            out.push_back(static_cast<char>(s[i + 2]));
            out.push_back(static_cast<char>(s[i + 3]));
            i += 4;
        } else {
            // Invalid UTF-8 byte (e.g., raw Latin-1/GBK from unlocalized ESP): replace safely
            out.push_back('?');
            ++i;
        }
    }
    return out;
}

void ConfigStore::InitPaths()
{
    char modulePath[MAX_PATH] = {};
    HMODULE hMod = nullptr;
    GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(&ConfigStore::Get),
        &hMod);
    if (hMod) {
        GetModuleFileNameA(hMod, modulePath, MAX_PATH);
    }

    std::filesystem::path dllPath(modulePath);
    std::filesystem::path dir = dllPath.parent_path() / "StockingOil";
    std::filesystem::path langDir = dllPath.parent_path() / "StockingOil Language";
    std::filesystem::path texDir  = dllPath.parent_path() / "StockingOil Textures";
    std::filesystem::path tplDir  = dllPath.parent_path() / "StockingOil Templates";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::filesystem::create_directories(texDir, ec);
    std::filesystem::create_directories(tplDir, ec);

    m_configDir  = dir.string();
    m_langDir    = langDir.string();
    m_texDir     = texDir.string();
    m_tplDir     = tplDir.string();
    m_configPath = (dir / "config.json").string();
    m_iniPath    = (dllPath.parent_path() / "StockingOil.ini").string();
    m_logPath    = (dir / "StockingOil.log").string();

    // Truncate log on startup
    std::ofstream ofs(m_logPath, std::ios::trunc);
}

void ConfigStore::Log(const char* fmt, ...)
{
    if (m_logPath.empty()) return;
    char buf[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    SYSTEMTIME st;
    GetLocalTime(&st);
    std::ofstream ofs(m_logPath, std::ios::app);
    if (ofs) {
        char ts[64];
        snprintf(ts, sizeof(ts), "[%02u:%02u:%02u.%03u] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        ofs << ts << buf << "\n";
    }
}

void ConfigStore::EnsureDefaultPresets()
{
    if (!presets.empty()) return;
    bool en = IsEnglish();

    // 1. 经典黑丝油光 / Classic Black Oil
    {
        OilPreset p;
        p.name = en ? "Classic Black Oil" : "经典黑丝油光";
        p.fineReflectionGain   = 2.10f;
        p.broadReflectionGain  = 0.08f;
        p.specularGain         = 1.25f;
        p.environmentGain      = 0.85f;
        p.fineRoughness        = 0.40f;
        p.broadRoughness       = 0.52f;
        p.fineWeight           = 0.35f;
        p.anisotropy           = 0.86f;
        p.fiberRotationDegrees = 0.0f;
        p.nativeSpecular       = 0.045f;
        p.fresnelBaseOpacity   = 0.32f;
        p.fresnelOpacity       = 1.00f;
        p.edgeOpacityStrength  = 1.00f;
        p.edgeOpacityPower     = 1.85f;
        p.edgeOpacityMaxPath   = 15.0f;
        p.frontOpacityScale    = 0.82f;
        p.opacityExponent      = 0.65f;
        p.blackDye             = 0.30f;
        p.baseGain             = 1.15f;
        p.normalStrength       = 0.45f;
        p.specularAA           = 1.60f;
        presets.push_back(p);
    }

    // 2. 超透暗边黑丝 / Sheer Dark-Edge Black
    {
        OilPreset p;
        p.name = en ? "Sheer Dark-Edge Black" : "超透暗边黑丝";
        p.fineReflectionGain   = 1.75f;
        p.broadReflectionGain  = 0.05f;
        p.specularGain         = 1.10f;
        p.environmentGain      = 0.75f;
        p.fineRoughness        = 0.36f;
        p.broadRoughness       = 0.50f;
        p.fineWeight           = 0.38f;
        p.anisotropy           = 0.88f;
        p.fresnelBaseOpacity   = 0.14f;
        p.fresnelOpacity       = 1.00f;
        p.edgeOpacityStrength  = 1.00f;
        p.edgeOpacityPower     = 2.10f;
        p.edgeOpacityMaxPath   = 16.0f;
        p.frontOpacityScale    = 0.65f;
        p.opacityExponent      = 0.85f;
        p.blackDye             = 0.35f;
        p.baseGain             = 1.10f;
        p.normalStrength       = 0.40f;
        p.specularAA           = 1.50f;
        presets.push_back(p);
    }

    // 3. 强油光亮丝 / High-Gloss Wet Look
    {
        OilPreset p;
        p.name = en ? "High-Gloss Wet Look" : "强油光亮丝";
        p.fineReflectionGain   = 3.40f;
        p.broadReflectionGain  = 0.22f;
        p.specularGain         = 1.65f;
        p.environmentGain      = 1.00f;
        p.fineRoughness        = 0.28f;
        p.broadRoughness       = 0.42f;
        p.fineWeight           = 0.45f;
        p.anisotropy           = 0.90f;
        p.nativeSpecular       = 0.065f;
        p.fresnelBaseOpacity   = 0.38f;
        p.fresnelOpacity       = 1.00f;
        p.edgeOpacityStrength  = 1.00f;
        p.edgeOpacityPower     = 1.65f;
        p.edgeOpacityMaxPath   = 14.0f;
        p.frontOpacityScale    = 0.85f;
        p.opacityExponent      = 0.55f;
        p.blackDye             = 0.20f;
        p.baseGain             = 1.20f;
        p.normalStrength       = 0.50f;
        p.specularAA           = 1.80f;
        presets.push_back(p);
    }

    // 4. 肉丝/白丝自然油光 / Natural Nude or White
    {
        OilPreset p;
        p.name = en ? "Natural Nude / White" : "肉丝/白丝自然油光";
        p.fineReflectionGain   = 1.65f;
        p.broadReflectionGain  = 0.12f;
        p.specularGain         = 1.05f;
        p.environmentGain      = 0.85f;
        p.fineRoughness        = 0.44f;
        p.broadRoughness       = 0.55f;
        p.fineWeight           = 0.32f;
        p.anisotropy           = 0.84f;
        p.fresnelBaseOpacity   = 0.20f;
        p.fresnelOpacity       = 0.90f;
        p.edgeOpacityStrength  = 0.85f;
        p.edgeOpacityPower     = 1.60f;
        p.edgeOpacityMaxPath   = 10.0f;
        p.frontOpacityScale    = 0.85f;
        p.opacityExponent      = 0.75f;
        p.tintPreserve         = 0.85f;
        p.blackDye             = 0.00f;
        p.baseGain             = 1.05f;
        p.normalStrength       = 0.45f;
        p.specularAA           = 1.50f;
        presets.push_back(p);
    }

    // 5. 丝绸/缎面服装柔光 / Silk & Satin Garment
    {
        OilPreset p;
        p.name = en ? "Silk / Satin Garment" : "丝绸/缎面服装柔光";
        p.fineReflectionGain   = 1.40f;
        p.broadReflectionGain  = 0.32f;
        p.specularGain         = 1.15f;
        p.environmentGain      = 0.90f;
        p.fineRoughness        = 0.38f;
        p.broadRoughness       = 0.48f;
        p.fineWeight           = 0.40f;
        p.anisotropy           = 0.65f;
        p.nativeSpecular       = 0.05f;
        p.fresnelBaseOpacity   = 0.00f;
        p.fresnelOpacity       = 0.00f;
        p.edgeOpacityStrength  = 0.25f;
        p.edgeOpacityPower     = 1.80f;
        p.frontOpacityScale    = 1.00f;
        p.opacityExponent      = 1.00f;
        p.tintPreserve         = 0.65f;
        p.blackDye             = 0.00f;
        p.baseGain             = 1.02f;
        p.normalStrength       = 0.60f;
        p.specularAA           = 1.40f;
        presets.push_back(p);
    }

    // 6. 漆皮/胶衣高光 / Latex & Gloss Leather
    {
        OilPreset p;
        p.name = en ? "Latex / Gloss Leather" : "漆皮/胶衣高光";
        p.fineReflectionGain   = 2.60f;
        p.broadReflectionGain  = 0.45f;
        p.specularGain         = 1.80f;
        p.environmentGain      = 1.10f;
        p.fineRoughness        = 0.16f;
        p.broadRoughness       = 0.28f;
        p.fineWeight           = 0.55f;
        p.anisotropy           = 0.35f;
        p.nativeSpecular       = 0.08f;
        p.fresnelBaseOpacity   = 0.00f;
        p.fresnelOpacity       = 0.00f;
        p.edgeOpacityStrength  = 0.35f;
        p.edgeOpacityPower     = 2.20f;
        p.frontOpacityScale    = 1.00f;
        p.opacityExponent      = 1.00f;
        p.blackDye             = 0.00f;
        p.baseGain             = 1.00f;
        p.normalStrength       = 0.35f;
        p.specularAA           = 1.80f;
        presets.push_back(p);
    }
}

static json PresetToJson(const OilPreset& p)
{
    return json{
        {"fineReflectionGain", p.fineReflectionGain},
        {"broadReflectionGain", p.broadReflectionGain},
        {"specularGain", p.specularGain},
        {"environmentGain", p.environmentGain},
        {"fineRoughness", p.fineRoughness},
        {"broadRoughness", p.broadRoughness},
        {"fineWeight", p.fineWeight},
        {"anisotropy", p.anisotropy},
        {"fiberRotationDegrees", p.fiberRotationDegrees},
        {"nativeSpecular", p.nativeSpecular},
        {"smoothness", p.smoothness},
        {"fresnelBaseOpacity", p.fresnelBaseOpacity},
        {"fresnelOpacity", p.fresnelOpacity},
        {"edgeOpacityStrength", p.edgeOpacityStrength},
        {"edgeOpacityPower", p.edgeOpacityPower},
        {"edgeOpacityMaxPath", p.edgeOpacityMaxPath},
        {"frontOpacityScale", p.frontOpacityScale},
        {"opacityExponent", p.opacityExponent},
        {"tintPreserve", p.tintPreserve},
        {"blackDye", p.blackDye},
        {"dyeColorR", p.dyeColorR},
        {"dyeColorG", p.dyeColorG},
        {"dyeColorB", p.dyeColorB},
        {"baseGain", p.baseGain},
        {"normalStrength", p.normalStrength},
        {"specularAA", p.specularAA},
        {"alphaReflectionPower", p.alphaReflectionPower},
        {"alphaReflectionInfl", p.alphaReflectionInfl},
        {"suppressEmission", p.suppressEmission},
        {"weaveStrength", p.weaveStrength},
        {"weaveScale", p.weaveScale},
        {"extNormalFile", p.extNormalFile},
        {"extNormalStrength", p.extNormalStrength},
        {"extNormalTiling", p.extNormalTiling},
        {"extNormalFlipY", p.extNormalFlipY},
    };
}

static OilPreset PresetFromJson(const json& j)
{
    OilPreset p;
    p.name                 = j.value("name", p.name);
    p.fineReflectionGain   = j.value("fineReflectionGain", p.fineReflectionGain);
    p.broadReflectionGain  = j.value("broadReflectionGain", p.broadReflectionGain);
    p.specularGain         = j.value("specularGain", p.specularGain);
    p.environmentGain      = j.value("environmentGain", p.environmentGain);
    p.fineRoughness        = j.value("fineRoughness", p.fineRoughness);
    p.broadRoughness       = j.value("broadRoughness", p.broadRoughness);
    p.fineWeight           = j.value("fineWeight", p.fineWeight);
    p.anisotropy           = j.value("anisotropy", p.anisotropy);
    p.fiberRotationDegrees = j.value("fiberRotationDegrees", p.fiberRotationDegrees);
    p.nativeSpecular       = j.value("nativeSpecular", p.nativeSpecular);
    p.smoothness           = j.value("smoothness", p.smoothness);
    p.fresnelBaseOpacity   = j.value("fresnelBaseOpacity", p.fresnelBaseOpacity);
    p.fresnelOpacity       = j.value("fresnelOpacity", p.fresnelOpacity);
    p.edgeOpacityStrength  = j.value("edgeOpacityStrength", p.edgeOpacityStrength);
    p.edgeOpacityPower     = j.value("edgeOpacityPower", p.edgeOpacityPower);
    p.edgeOpacityMaxPath   = j.value("edgeOpacityMaxPath", p.edgeOpacityMaxPath);
    p.frontOpacityScale    = j.value("frontOpacityScale", p.frontOpacityScale);
    p.opacityExponent      = j.value("opacityExponent", p.opacityExponent);
    p.tintPreserve         = j.value("tintPreserve", p.tintPreserve);
    p.blackDye             = j.value("blackDye", p.blackDye);
    p.dyeColorR            = j.value("dyeColorR", p.dyeColorR);
    p.dyeColorG            = j.value("dyeColorG", p.dyeColorG);
    p.dyeColorB            = j.value("dyeColorB", p.dyeColorB);
    p.baseGain             = j.value("baseGain", p.baseGain);
    p.normalStrength       = j.value("normalStrength", p.normalStrength);
    p.specularAA           = j.value("specularAA", p.specularAA);
    p.alphaReflectionPower = j.value("alphaReflectionPower", p.alphaReflectionPower);
    p.alphaReflectionInfl  = j.value("alphaReflectionInfl", p.alphaReflectionInfl);
    p.suppressEmission     = j.value("suppressEmission", p.suppressEmission);
    p.weaveStrength        = j.value("weaveStrength", p.weaveStrength);
    p.weaveScale           = j.value("weaveScale", p.weaveScale);
    p.extNormalFile        = j.value("extNormalFile", p.extNormalFile);
    p.extNormalStrength    = j.value("extNormalStrength", p.extNormalStrength);
    p.extNormalTiling      = j.value("extNormalTiling", p.extNormalTiling);
    p.extNormalFlipY       = j.value("extNormalFlipY", p.extNormalFlipY);
    return p;
}

int ConfigStore::ParseKeyName(const std::string& raw)
{
    std::string s = ToLowerAscii(raw);
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    if (s.empty() || s == "none" || s == "off") return 0;
    if (s.size() == 1) {
        char c = s[0];
        if (c >= 'a' && c <= 'z') return static_cast<int>(c - 'a' + 'A');
        if (c >= '0' && c <= '9') return static_cast<int>(c);
        if (c == '~' || c == '`') return VK_OEM_3;
        if (c == '-') return VK_OEM_MINUS;
        if (c == '=') return VK_OEM_PLUS;
        if (c == '[') return VK_OEM_4;
        if (c == ']') return VK_OEM_6;
        if (c == ';') return VK_OEM_1;
        if (c == '\'') return VK_OEM_7;
        if (c == ',') return VK_OEM_COMMA;
        if (c == '.') return VK_OEM_PERIOD;
        if (c == '/') return VK_OEM_2;
        if (c == '\\') return VK_OEM_5;
    }
    if (s.size() == 4 && s.rfind("num", 0) == 0 && s[3] >= '0' && s[3] <= '9') {
        return VK_NUMPAD0 + (s[3] - '0');
    }
    if (s == "tab") return VK_TAB;
    if (s == "space") return VK_SPACE;
    if (s == "capslock") return VK_CAPITAL;
    if (s == "f1") return VK_F1;   if (s == "f2") return VK_F2;   if (s == "f3") return VK_F3;
    if (s == "f4") return VK_F4;   if (s == "f5") return VK_F5;   if (s == "f6") return VK_F6;
    if (s == "f7") return VK_F7;   if (s == "f8") return VK_F8;   if (s == "f9") return VK_F9;
    if (s == "f10") return VK_F10; if (s == "f11") return VK_F11; if (s == "f12") return VK_F12;
    if (s == "insert" || s == "ins") return VK_INSERT;
    if (s == "delete" || s == "del") return VK_DELETE;
    if (s == "home") return VK_HOME;
    if (s == "end") return VK_END;
    if (s == "pageup" || s == "pgup") return VK_PRIOR;
    if (s == "pagedown" || s == "pgdn") return VK_NEXT;
    if (s == "pause") return VK_PAUSE;
    if (s == "scrolllock") return VK_SCROLL;
    try {
        int v = std::stoi(s, nullptr, 0);
        if (v >= 0 && v <= 255) return v;
    } catch (...) {}
    return VK_F10;
}

std::string ConfigStore::FormatKeyName(int vk)
{
    if (vk == 0) return "OFF";
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return std::string("Num") + static_cast<char>('0' + (vk - VK_NUMPAD0));
    }
    switch (vk) {
        case VK_F1: return "F1"; case VK_F2: return "F2"; case VK_F3: return "F3";
        case VK_F4: return "F4"; case VK_F5: return "F5"; case VK_F6: return "F6";
        case VK_F7: return "F7"; case VK_F8: return "F8"; case VK_F9: return "F9";
        case VK_F10: return "F10"; case VK_F11: return "F11"; case VK_F12: return "F12";
        case VK_INSERT: return "Insert"; case VK_DELETE: return "Delete";
        case VK_HOME: return "Home"; case VK_END: return "End";
        case VK_PRIOR: return "PageUp"; case VK_NEXT: return "PageDown";
        case VK_PAUSE: return "Pause"; case VK_SCROLL: return "ScrollLock";
        case VK_TAB: return "Tab"; case VK_SPACE: return "Space"; case VK_CAPITAL: return "CapsLock";
        default: {
            char buf[32];
            snprintf(buf, sizeof(buf), "0x%02X", vk);
            return buf;
        }
    }
}

void ConfigStore::LoadIniUnlocked()
{
    if (m_iniPath.empty()) return;
    DWORD attr = GetFileAttributesA(m_iniPath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        SaveIniUnlocked();
        return;
    }
    char keyBuf[64] = {};
    if (GetPrivateProfileStringA("General", "ToggleKey", "", keyBuf, sizeof(keyBuf), m_iniPath.c_str()) > 0) {
        toggleKey = ParseKeyName(keyBuf);
    }
    char langBuf[64] = {};
    if (GetPrivateProfileStringA("General", "Language", "", langBuf, sizeof(langBuf), m_iniPath.c_str()) > 0) {
        std::string raw(langBuf);
        while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t')) raw.erase(raw.begin());
        while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' || raw.back() == '\n')) raw.pop_back();
        std::string lg = ToLowerAscii(raw);
        if (lg == "en" || lg == "english" || lg == "en_us") {
            language = "en";
        } else if (lg == "zh" || lg == "zh_cn" || lg == "cn" || lg == "chinese") {
            language = "zh_CN";
        } else if (!raw.empty()) {
            language = raw;
        }
    }
    int en = GetPrivateProfileIntA("General", "GlobalEnabled", globalEnabled ? 1 : 0, m_iniPath.c_str());
    globalEnabled = (en != 0);
}

void ConfigStore::SaveIniUnlocked()
{
    if (m_iniPath.empty()) return;
    std::ofstream ofs(m_iniPath, std::ios::trunc);
    if (!ofs) return;
    ofs << "[General]\n";
    ofs << "; Language pack name (matches <Language>.json in SKSE\\Plugins\\StockingOil Language\\)\n";
    ofs << "Language=" << language << "\n";
    ofs << "; Floating panel toggle key (F10, F11, F12, Insert, Home, PageUp, PageDown, or OFF)\n";
    ofs << "ToggleKey=" << FormatKeyName(toggleKey) << "\n";
    ofs << "GlobalEnabled=" << (globalEnabled ? 1 : 0) << "\n";
}

void ConfigStore::ScanLanguagesUnlocked()
{
    availableLanguages.clear();
    auto hasCode = [&](const std::string& code) {
        std::string cl = ToLowerAscii(code);
        for (const auto& info : availableLanguages) {
            if (ToLowerAscii(info.code) == cl) return true;
        }
        return false;
    };

    std::error_code ec;
    if (!m_langDir.empty() && std::filesystem::exists(m_langDir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(m_langDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            auto ext = ToLowerAscii(entry.path().extension().string());
            if (ext != ".json") continue;
            std::string code = entry.path().stem().string();
            if (code.empty() || hasCode(code)) continue;

            std::string disp = code;
            try {
                std::ifstream ifs(entry.path());
                if (ifs.is_open()) {
                    json j;
                    ifs >> j;
                    if (j.is_object() && j.contains("_language_name") && j["_language_name"].is_string()) {
                        std::string n = j["_language_name"].get<std::string>();
                        if (!n.empty()) disp = n;
                    }
                }
            } catch (...) {}

            availableLanguages.push_back(LangInfo{code, disp});
        }
    }

    if (!hasCode("zh_CN")) {
        availableLanguages.push_back(LangInfo{"zh_CN", "中文 (zh_CN)"});
    }
    if (!hasCode("en")) {
        availableLanguages.push_back(LangInfo{"en", "English"});
    }

    std::sort(availableLanguages.begin(), availableLanguages.end(), [](const LangInfo& a, const LangInfo& b) {
        auto prio = [](const std::string& c) {
            if (c == "zh_CN") return 0;
            if (c == "en") return 1;
            return 2;
        };
        int pa = prio(a.code);
        int pb = prio(b.code);
        if (pa != pb) return pa < pb;
        return a.code < b.code;
    });
}

void ConfigStore::ScanTexturesUnlocked()
{
    availableTextures.clear();
    // Always include the 3 indestructible built-in fabric normal maps embedded in StockingOil.dll
    static const char* kBuiltinTex[] = {
        "nylon_fine_knit.png",
        "silk_twill.png",
        "mesh_fishnet.png",
    };
    for (const char* b : kBuiltinTex) {
        availableTextures.emplace_back(b);
    }

    if (m_texDir.empty()) return;
    std::error_code ec;
    if (!std::filesystem::exists(m_texDir, ec)) return;
    std::vector<std::string> customTex;
    for (const auto& entry : std::filesystem::directory_iterator(m_texDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string ext = ToLowerAscii(entry.path().extension().string());
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tif" || ext == ".tiff") {
            std::string u8name = entry.path().filename().u8string();
            std::string low = ToLowerAscii(u8name);
            bool isDup = false;
            for (const char* b : kBuiltinTex) {
                if (low == b) { isDup = true; break; }
            }
            if (!isDup) {
                customTex.push_back(std::move(u8name));
            }
        }
    }
    std::sort(customTex.begin(), customTex.end());
    for (auto& s : customTex) {
        availableTextures.push_back(std::move(s));
    }
}

static std::string SanitizeTemplateFileName(const std::string& raw)
{
    std::string s = raw;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '.')) s.pop_back();
    for (char& c : s) {
        if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            c = '_';
        }
    }
    return s;
}

void ConfigStore::ScanTemplatesUnlocked()
{
    customTemplates.clear();
    if (m_tplDir.empty()) return;
    std::error_code ec;
    if (!std::filesystem::exists(m_tplDir, ec)) return;

    for (const auto& entry : std::filesystem::directory_iterator(m_tplDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (ToLowerAscii(entry.path().extension().string()) != ".json") continue;
        std::string stemU8 = entry.path().stem().u8string();
        if (stemU8.empty() || IsBuiltinPreset(stemU8)) continue;
        try {
            std::ifstream ifs(entry.path());
            if (!ifs.is_open()) continue;
            json j;
            ifs >> j;
            if (!j.is_object()) continue;
            OilPreset p = PresetFromJson(j);
            p.name = j.value("name", stemU8);
            if (p.name.empty()) p.name = stemU8;
            customTemplates.push_back(std::move(p));
        } catch (const std::exception& e) {
            Log("WARN parsing custom template '%s': %s", stemU8.c_str(), e.what());
        }
    }
    std::sort(customTemplates.begin(), customTemplates.end(), [](const OilPreset& a, const OilPreset& b) {
        return a.name < b.name;
    });
}

bool ConfigStore::SaveCustomTemplateUnlocked(const std::string& rawName, const OilPreset& params)
{
    std::string safeName = SanitizeTemplateFileName(rawName);
    if (safeName.empty() || IsBuiltinPreset(safeName) || m_tplDir.empty()) return false;

    std::error_code ec;
    std::filesystem::create_directories(m_tplDir, ec);
    std::filesystem::path outPath = std::filesystem::path(m_tplDir) / std::filesystem::u8path(safeName + ".json");

    json j = PresetToJson(params);
    j["name"] = safeName;

    std::ofstream ofs(outPath, std::ios::trunc);
    if (!ofs) {
        Log("ERROR failed to save custom template '%s'", safeName.c_str());
        return false;
    }
    ofs << j.dump(2);
    ofs.close();
    ScanTemplatesUnlocked();
    Log("Saved custom template '%s' to StockingOil Templates.", safeName.c_str());
    return true;
}

bool ConfigStore::DeleteCustomTemplateUnlocked(const std::string& rawName)
{
    std::string safeName = SanitizeTemplateFileName(rawName);
    if (safeName.empty() || IsBuiltinPreset(safeName) || m_tplDir.empty()) return false;

    std::error_code ec;
    std::filesystem::path target = std::filesystem::path(m_tplDir) / std::filesystem::u8path(safeName + ".json");
    bool removed = std::filesystem::remove(target, ec);
    if (!removed) {
        // Fallback: scan by stem or embedded "name"
        for (const auto& entry : std::filesystem::directory_iterator(m_tplDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (ToLowerAscii(entry.path().extension().string()) != ".json") continue;
            if (entry.path().stem().u8string() == rawName) {
                removed = std::filesystem::remove(entry.path(), ec);
                break;
            }
        }
    }
    ScanTemplatesUnlocked();
    if (removed) {
        Log("Deleted custom template '%s'.", rawName.c_str());
    }
    return removed;
}

std::string ConfigStore::LocalizeTextureName(const std::string& fileName) const
{
    if (fileName.empty()) {
        return T("s.ext_norm_none", "无 (关闭)", "None (Off)");
    }
    std::string low = ToLowerAscii(fileName);
    if (low == "nylon_fine_knit.png") {
        return T("tex.nylon_fine_knit", "细腻尼龙针织 (内置)", "Fine Nylon Knit (Built-in)");
    }
    if (low == "silk_twill.png") {
        return T("tex.silk_twill", "丝绸斜纹 (内置)", "Silk Twill (Built-in)");
    }
    if (low == "mesh_fishnet.png") {
        return T("tex.mesh_fishnet", "菱形渔网 (内置)", "Diamond Fishnet (Built-in)");
    }
    // Custom user texture: strip extension for clean display
    size_t dot = fileName.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        return fileName.substr(0, dot);
    }
    return fileName;
}

void ConfigStore::LoadLanguageUnlocked(const std::string& code)
{
    language = code.empty() ? "zh_CN" : code;
    langStrings.clear();

    // 1. Load embedded built-in JSON first as an indestructible fallback (zh_CN for Chinese, en for all others)
    std::string langL = ToLowerAscii(language);
    bool useZhBuiltin = (langL == "zh_cn" || langL == "zh" || langL == "cn" || langL == "chinese");
    const char* builtinJsonStr = useZhBuiltin ? g_BuiltinLang_zhCN : g_BuiltinLang_en;
    try {
        json jb = json::parse(builtinJsonStr);
        if (jb.is_object()) {
            for (auto it = jb.begin(); it != jb.end(); ++it) {
                if (it.key() == "_language_name") continue;
                if (it.value().is_string()) {
                    langStrings[it.key()] = it.value().get<std::string>();
                }
            }
        }
    } catch (const std::exception& e) {
        Log("WARN parsing built-in language fallback: %s", e.what());
    }

    // 2. Overlay external disk JSON pack if present (disk always takes priority so custom edits/translations work!)
    if (m_langDir.empty()) return;
    std::error_code ec;
    if (!std::filesystem::exists(m_langDir, ec)) {
        Log("Language folder not found (%s); using embedded built-in strings for '%s'.", m_langDir.c_str(), language.c_str());
        return;
    }

    std::filesystem::path target = std::filesystem::path(m_langDir) / (language + ".json");
    if (!std::filesystem::exists(target, ec)) {
        // Case-insensitive stem fallback
        std::string targetL = ToLowerAscii(language);
        for (const auto& entry : std::filesystem::directory_iterator(m_langDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (ToLowerAscii(entry.path().extension().string()) != ".json") continue;
            if (ToLowerAscii(entry.path().stem().string()) == targetL) {
                target = entry.path();
                break;
            }
        }
    }

    if (!std::filesystem::exists(target, ec)) {
        Log("External language pack '%s.json' not found; using embedded built-in strings (%zu keys).", language.c_str(), langStrings.size());
        return;
    }

    try {
        std::ifstream ifs(target);
        if (!ifs.is_open()) return;
        json j;
        ifs >> j;
        size_t diskCount = 0;
        if (j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it) {
                if (it.key() == "_language_name") continue;
                if (it.value().is_string()) {
                    langStrings[it.key()] = it.value().get<std::string>();
                    ++diskCount;
                }
            }
        }
        Log("Loaded %zu UI strings from language pack: %s (total active keys=%zu)", diskCount, target.string().c_str(), langStrings.size());
    } catch (const std::exception& e) {
        Log("ERROR parsing language pack %s: %s", target.string().c_str(), e.what());
    }
}

void ConfigStore::SetLanguageUnlocked(const std::string& code)
{
    LoadLanguageUnlocked(code);
}

const char* ConfigStore::T(const char* key, const char* zhFallback, const char* enFallback) const
{
    if (key) {
        auto it = langStrings.find(key);
        if (it != langStrings.end() && !it->second.empty()) {
            return it->second.c_str();
        }
    }
    return IsEnglish() ? enFallback : zhFallback;
}

int ConfigStore::GetBuiltinPresetIndex(const std::string& rawName)
{
    struct BuiltinPair {
        const char* zh;
        const char* en;
    };
    static const BuiltinPair kBuiltins[] = {
        { "经典黑丝油光",     "Classic Black Oil" },
        { "超透暗边黑丝",     "Sheer Dark-Edge Black" },
        { "强油光亮丝",       "High-Gloss Wet Look" },
        { "肉丝/白丝自然油光", "Natural Nude / White" },
        { "丝绸/缎面服装柔光", "Silk / Satin Garment" },
        { "漆皮/胶衣高光",     "Latex / Gloss Leather" },
    };
    for (int i = 0; i < 6; ++i) {
        if (rawName == kBuiltins[i].zh || rawName == kBuiltins[i].en) {
            return i;
        }
    }
    return -1;
}

const char* ConfigStore::LocalizePresetName(const std::string& rawName) const
{
    struct BuiltinPresetMap {
        const char* key;
        const char* zh;
        const char* en;
    };
    static const BuiltinPresetMap kBuiltins[] = {
        { "preset.classic_black",   "经典黑丝油光",     "Classic Black Oil" },
        { "preset.sheer_dark_edge", "超透暗边黑丝",     "Sheer Dark-Edge Black" },
        { "preset.high_gloss",      "强油光亮丝",       "High-Gloss Wet Look" },
        { "preset.natural_nude",    "肉丝/白丝自然油光", "Natural Nude / White" },
        { "preset.silk_satin",      "丝绸/缎面服装柔光", "Silk / Satin Garment" },
        { "preset.latex_leather",   "漆皮/胶衣高光",     "Latex / Gloss Leather" },
    };
    int idx = GetBuiltinPresetIndex(rawName);
    if (idx >= 0 && idx < 6) {
        return T(kBuiltins[idx].key, kBuiltins[idx].zh, kBuiltins[idx].en);
    }
    return rawName.c_str();
}

std::string ConfigStore::GetCurrentLanguageDisplayName() const
{
    std::string curL = ToLowerAscii(language);
    for (const auto& info : availableLanguages) {
        if (ToLowerAscii(info.code) == curL) {
            return info.displayName;
        }
    }
    return language;
}

bool ConfigStore::Load()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    presets.clear();
    rules.clear();

    // Load INI & language packs first so language is known before creating default presets!
    LoadIniUnlocked();
    ScanLanguagesUnlocked();
    ScanTexturesUnlocked();
    ScanTemplatesUnlocked();
    LoadLanguageUnlocked(language);

    // Built-in templates are always initialized fresh from factory defaults (read-only)
    EnsureDefaultPresets();

    std::ifstream ifs(m_configPath);
    if (!ifs.is_open()) {
        Log("Config not found, creating default config at %s", m_configPath.c_str());
        json root;
        root["globalEnabled"]    = globalEnabled;
        root["playerOnlyEffect"] = playerOnlyEffect;
        root["toggleKey"]        = toggleKey;
        root["rules"]            = json::array();
        std::ofstream ofs(m_configPath);
        if (ofs) ofs << root.dump(2);
        return true;
    }

    try {
        json root;
        ifs >> root;
        globalEnabled    = root.value("globalEnabled", true);
        playerOnlyEffect = root.value("playerOnlyEffect", false);
        toggleKey        = root.value("toggleKey", 0x79);

        // Read legacy global "presets" ONLY to migrate old config.json rules that lack embedded "params"
        std::vector<OilPreset> legacyPresets;
        if (root.contains("presets") && root["presets"].is_array()) {
            for (const auto& item : root["presets"]) {
                OilPreset p = PresetFromJson(item);
                if (!p.name.empty()) {
                    legacyPresets.push_back(std::move(p));
                }
            }
        }

        auto resolveLegacyPreset = [&](const std::string& name) -> OilPreset {
            for (const auto& lp : legacyPresets) {
                if (lp.name == name) return lp;
            }
            if (OilPreset* builtin = FindPreset(name)) {
                return *builtin;
            }
            return presets.empty() ? OilPreset{} : presets[0];
        };

        size_t migratedCount = 0;
        if (root.contains("rules") && root["rules"].is_array()) {
            for (const auto& item : root["rules"]) {
                TargetRule r;
                r.shapeName     = item.value("shapeName", "");
                r.diffuseFilter = item.value("diffuseFilter", "");
                r.displayName   = item.value("displayName", "");
                r.presetName    = item.value("presetName", "");
                r.enabled       = item.value("enabled", true);
                if (item.contains("params") && item["params"].is_object()) {
                    r.params = PresetFromJson(item["params"]);
                } else {
                    r.params = resolveLegacyPreset(r.presetName);
                    ++migratedCount;
                }
                if (!r.shapeName.empty()) {
                    rules.push_back(std::move(r));
                }
            }
        }
        // INI overrides ToggleKey / GlobalEnabled so user edits to StockingOil.ini always take effect
        LoadIniUnlocked();
        LoadLanguageUnlocked(language);
        if (migratedCount > 0) {
            Log("Migrated %zu legacy rules from global presets into independent per-garment params.", migratedCount);
        }
        Log("Loaded %zu built-in templates and %zu target rules (ToggleKey=%s, Lang=%s).",
            presets.size(), rules.size(), FormatKeyName(toggleKey).c_str(), language.c_str());
        return true;
    } catch (const std::exception& e) {
        Log("ERROR parsing config.json: %s", e.what());
        LoadIniUnlocked();
        return false;
    }
}

bool ConfigStore::Save()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    EnsureDefaultPresets();
    SaveIniUnlocked();

    json root;
    root["globalEnabled"]    = globalEnabled;
    root["playerOnlyEffect"] = playerOnlyEffect;
    root["toggleKey"]        = toggleKey;

    root["rules"] = json::array();
    for (const auto& r : rules) {
        root["rules"].push_back(json{
            {"shapeName", r.shapeName},
            {"diffuseFilter", r.diffuseFilter},
            {"displayName", r.displayName},
            {"presetName", r.presetName},
            {"enabled", r.enabled},
            {"params", PresetToJson(r.params)},
        });
    }

    std::ofstream ofs(m_configPath, std::ios::trunc);
    if (!ofs) {
        Log("ERROR failed to save config to %s", m_configPath.c_str());
        return false;
    }
    ofs << root.dump(2);
    Log("Saved %zu target rules with per-garment params.", rules.size());
    return true;
}

OilPreset* ConfigStore::FindPreset(const std::string& name)
{
    for (auto& p : presets) {
        if (p.name == name) return &p;
    }
    int bi = GetBuiltinPresetIndex(name);
    if (bi >= 0) {
        for (auto& p : presets) {
            if (GetBuiltinPresetIndex(p.name) == bi) return &p;
        }
    }
    return presets.empty() ? nullptr : &presets[0];
}

TargetRule* ConfigStore::FindRule(const std::string& shapeName, const std::string& diffusePath)
{
    std::string shapeL = ToLowerAscii(shapeName);
    std::string diffL  = ToLowerAscii(diffusePath);
    std::string fileL  = ToLowerAscii(ExtractFileName(diffusePath));

    // Pass 1 (Fast path): exact shape name + diffuse filter
    for (auto& r : rules) {
        if (ToLowerAscii(r.shapeName) != shapeL) continue;
        if (r.diffuseFilter.empty()) return &r;
        std::string filtL = ToLowerAscii(r.diffuseFilter);
        if (fileL == filtL || diffL.find(filtL) != std::string::npos) {
            return &r;
        }
    }

    // Pass 2 (Fallback): canonicalized FormID / slot / weight match + mandatory diffuse filter
    if (fileL.empty() && diffL.empty()) {
        return nullptr;
    }
    std::string canonShape;
    bool computedCanon = false;

    for (auto& r : rules) {
        if (r.diffuseFilter.empty()) continue;
        std::string filtL = ToLowerAscii(r.diffuseFilter);
        if (!(fileL == filtL || diffL.find(filtL) != std::string::npos)) {
            continue;
        }

        if (!computedCanon) {
            canonShape = CanonicalizeShapeName(shapeName);
            computedCanon = true;
        }
        std::string canonRule = CanonicalizeShapeName(r.shapeName);
        if (!canonShape.empty() && canonRule == canonShape) {
            std::string logKey = "M|" + shapeL + "|" + ToLowerAscii(r.shapeName);
            if (m_loggedFallbackEvents.size() < 256 && m_loggedFallbackEvents.emplace(logKey, true).second) {
                Log("[RuleFallback] Matched shifted shape '%s' -> saved rule '%s' (canonical='%s', diffuse='%s')",
                    shapeName.c_str(), r.shapeName.c_str(), canonShape.c_str(), fileL.c_str());
            }
            return &r;
        } else {
            std::string logKey = "N|" + shapeL + "|" + fileL + "|" + ToLowerAscii(r.shapeName);
            if (m_loggedFallbackEvents.size() < 256 && m_loggedFallbackEvents.emplace(logKey, true).second) {
                Log("[RuleFallback] Texture '%s' matched rule '%s' (canonical='%s'), but shape '%s' (canonical='%s') did not match.",
                    fileL.c_str(), r.shapeName.c_str(), canonRule.c_str(), shapeName.c_str(), canonShape.c_str());
            }
        }
    }
    return nullptr;
}

const OilPreset* ConfigStore::MatchRuleAndPreset(const std::string& shapeName, const std::string& diffusePath, bool isPlayer, bool& outHighlighted)
{
    outHighlighted = false;

    std::string shapeL = ToLowerAscii(shapeName);
    std::string fileL  = ToLowerAscii(ExtractFileName(diffusePath));

    if (!highlightShape.empty()) {
        bool diffOk = highlightDiffuse.empty() || ToLowerAscii(highlightDiffuse) == fileL;
        if (diffOk) {
            if (ToLowerAscii(highlightShape) == shapeL ||
                (!highlightDiffuse.empty() && CanonicalizeShapeName(highlightShape) == CanonicalizeShapeName(shapeName))) {
                outHighlighted = true;
            }
        }
    }

    if (!globalEnabled || previewCompareDisable) {
        return nullptr;
    }

    if (playerOnlyEffect && !isPlayer) {
        return nullptr;
    }

    TargetRule* r = FindRule(shapeName, diffusePath);
    if (!r || !r->enabled) {
        return nullptr;
    }
    return &r->params;
}
