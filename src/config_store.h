#pragma once
#include "oil_types.h"
#include <vector>
#include <string>
#include <mutex>
#include <unordered_map>

struct LangInfo
{
    std::string code;
    std::string displayName;
};

class ConfigStore
{
public:
    static ConfigStore& Get();

    void InitPaths();
    bool Load();
    bool Save();

    std::string GetConfigDir() const { return m_configDir; }
    std::string GetLangDir() const { return m_langDir; }
    std::string GetTexDir() const { return m_texDir; }
    std::string GetTplDir() const { return m_tplDir; }
    std::string GetLogPath() const { return m_logPath; }

    void Log(const char* fmt, ...);

    // Thread-safe access (locked by m_mutex)
    std::mutex& Mutex() { return m_mutex; }

    bool        globalEnabled = true;
    bool        playerOnlyEffect = false;
    bool        previewCompareDisable = false;
    int         toggleKey = 0x79; // VK_F10 (avoid F9 quick-load)
    std::string language = "zh_CN"; // matches <code >.json in SKSE\Plugins\StockingOil Language\

    bool IsEnglish() const { return language == "en"; }

    std::vector<LangInfo>                        availableLanguages;
    std::unordered_map<std::string, std::string> langStrings;
    std::vector<std::string>                     availableTextures;

    // Call while holding Mutex() (or during single-threaded startup)
    void ScanLanguagesUnlocked();
    void ScanTexturesUnlocked();
    void ScanTemplatesUnlocked();
    bool SaveCustomTemplateUnlocked(const std::string& name, const OilPreset& params);
    bool DeleteCustomTemplateUnlocked(const std::string& name);
    void SetLanguageUnlocked(const std::string& code);
    const char* T(const char* key, const char* zhFallback, const char* enFallback) const;
    const char* LocalizePresetName(const std::string& rawName) const;
    std::string LocalizeTextureName(const std::string& fileName) const;
    static int  GetBuiltinPresetIndex(const std::string& rawName);
    static bool IsBuiltinPreset(const std::string& rawName) { return GetBuiltinPresetIndex(rawName) >= 0; }
    std::string GetCurrentLanguageDisplayName() const;

    std::vector<OilPreset>  presets;         // 6 read-only built-in templates
    std::vector<OilPreset>  customTemplates; // User-saved templates in StockingOil Templates folder
    std::vector<TargetRule> rules;

    // Currently hovered/highlighted part in the UI (shapeName + diffuseFile)
    std::string highlightShape;
    std::string highlightDiffuse;

    // Live observed parts from SetupGeometry
    std::unordered_map<std::string, ObservedPart> observedParts;
    std::unordered_map<const void*, std::string>  bipedPartToArmorName;
    uint64_t currentFrame = 0;

    // Helpers (call while holding Mutex())
    OilPreset* FindPreset(const std::string& name);
    TargetRule* FindRule(const std::string& shapeName, const std::string& diffusePath);
    const OilPreset* MatchRuleAndPreset(const std::string& shapeName, const std::string& diffusePath, bool isPlayer, bool& outHighlighted);

    static std::string ToLowerAscii(const std::string& s);
    static std::string ExtractFileName(const std::string& path);
    static std::string SanitizeUtf8(const char* raw);
    static std::string CanonicalizeShapeName(const std::string& raw);
    static bool        MatchesSearch(const std::string& textUtf8, const std::string& queryLower);

private:
    ConfigStore() = default;
    void EnsureDefaultPresets();

    std::mutex  m_mutex;
    std::string m_configDir;
    std::string m_langDir;
    std::string m_texDir;
    std::string m_tplDir;
    std::string m_configPath;
    std::string m_iniPath;
    std::string m_logPath;
    std::unordered_map<std::string, bool> m_loggedFallbackEvents;
    void LoadIniUnlocked();
    void SaveIniUnlocked();
    void LoadLanguageUnlocked(const std::string& code);
    static int ParseKeyName(const std::string& name);
    static std::string FormatKeyName(int vk);
};
