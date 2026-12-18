#include "smf_bridge.h"
#include "config_store.h"
#include "ui_menu.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

namespace SMFBridge
{
    struct ImVec2 { float x, y; };
    struct ImVec4 { float x, y, z, w; };

    struct SMFWindowInterface
    {
        std::atomic<bool> IsOpen{false};
    };

    using FnAddSectionItem     = void(__cdecl*)(const char* path, void(__stdcall* fn)());
    using FnRenameSection      = bool(__cdecl*)(const char* oldName, const char* newName);
    using FnAddWindow          = SMFWindowInterface*(__cdecl*)(void(__stdcall* fn)());
    using FnBegin              = bool(__cdecl*)(const char* name, bool* p_open, int flags);
    using FnEnd                = void(__cdecl*)();
    using FnSetNextWindowSize  = void(__cdecl*)(ImVec2 size, int cond);
    using FnSetNextWindowPos   = void(__cdecl*)(ImVec2 pos, int cond, ImVec2 pivot);
    using FnBeginChildStr      = bool(__cdecl*)(const char* str_id, ImVec2 size, int child_flags, int window_flags);
    using FnEndChild           = void(__cdecl*)();
    using FnText               = void(__cdecl*)(const char* fmt, ...);
    using FnTextColored        = void(__cdecl*)(ImVec4 col, const char* fmt, ...);
    using FnTextDisabled       = void(__cdecl*)(const char* fmt, ...);
    using FnCheckbox           = bool(__cdecl*)(const char* label, bool* v);
    using FnButton             = bool(__cdecl*)(const char* label, ImVec2 size);
    using FnSmallButton        = bool(__cdecl*)(const char* label);
    using FnSliderFloat        = bool(__cdecl*)(const char* label, float* v, float v_min, float v_max, const char* fmt, int flags);
    using FnSameLine           = void(__cdecl*)(float offset_from_start_x, float spacing);
    using FnSeparator          = void(__cdecl*)();
    using FnSpacing            = void(__cdecl*)();
    using FnBeginCombo         = bool(__cdecl*)(const char* label, const char* preview_value, int flags);
    using FnEndCombo           = void(__cdecl*)();
    using FnSelectableBool     = bool(__cdecl*)(const char* label, bool selected, int flags, ImVec2 size);
    using FnCollapsingHeader   = bool(__cdecl*)(const char* label, int flags);
    using FnIsItemHovered      = bool(__cdecl*)(int flags);
    using FnIsItemClicked      = bool(__cdecl*)(int mouse_button);
    using FnBeginTooltip       = bool(__cdecl*)();
    using FnEndTooltip         = void(__cdecl*)();
    using FnPushIDInt              = void(__cdecl*)(int int_id);
    using FnPopID                  = void(__cdecl*)();
    using FnInputTextWithHint      = bool(__cdecl*)(const char* label, const char* hint, char* buf, size_t buf_size, int flags, void* cb, void* ud);
    using FnOpenPopupStr           = void(__cdecl*)(const char* str_id, int popup_flags);
    using FnBeginPopup             = bool(__cdecl*)(const char* str_id, int flags);
    using FnEndPopup               = void(__cdecl*)();
    using FnGetContentRegionAvail  = void(__cdecl*)(ImVec2* pOut);
    using FnSetNextItemWidth       = void(__cdecl*)(float item_width);
    using FnColorEdit3             = bool(__cdecl*)(const char* label, float col[3], int flags);
    using FnSetWindowFocusNil      = void(__cdecl*)();
    using FnSetNextWantCaptureKbd  = void(__cdecl*)(bool want_capture_keyboard);

    struct SMFApi
    {
        FnAddSectionItem        AddSectionItem        = nullptr;
        FnRenameSection         RenameSection         = nullptr;
        FnAddWindow             AddWindow             = nullptr;
        FnBegin                 Begin                 = nullptr;
        FnEnd                   End                   = nullptr;
        FnSetNextWindowSize     SetNextWindowSize     = nullptr;
        FnSetNextWindowPos      SetNextWindowPos      = nullptr;
        FnBeginChildStr         BeginChild            = nullptr;
        FnEndChild              EndChild              = nullptr;
        FnText                  Text                  = nullptr;
        FnTextColored           TextColored           = nullptr;
        FnTextDisabled          TextDisabled          = nullptr;
        FnCheckbox              Checkbox              = nullptr;
        FnButton                Button                = nullptr;
        FnSmallButton           SmallButton           = nullptr;
        FnSliderFloat           SliderFloat           = nullptr;
        FnSameLine              SameLine              = nullptr;
        FnSeparator             Separator             = nullptr;
        FnSpacing               Spacing               = nullptr;
        FnBeginCombo            BeginCombo            = nullptr;
        FnEndCombo              EndCombo              = nullptr;
        FnSelectableBool        Selectable            = nullptr;
        FnCollapsingHeader      CollapsingHeader      = nullptr;
        FnIsItemHovered         IsItemHovered         = nullptr;
        FnIsItemClicked         IsItemClicked         = nullptr;
        FnBeginTooltip          BeginTooltip          = nullptr;
        FnEndTooltip            EndTooltip            = nullptr;
        FnPushIDInt             PushID                = nullptr;
        FnPopID                 PopID                 = nullptr;
        FnInputTextWithHint     InputTextWithHint     = nullptr;
        FnOpenPopupStr          OpenPopup             = nullptr;
        FnBeginPopup            BeginPopup            = nullptr;
        FnEndPopup              EndPopup              = nullptr;
        FnGetContentRegionAvail GetContentRegionAvail = nullptr;
        FnSetNextItemWidth      SetNextItemWidth      = nullptr;
        FnColorEdit3            ColorEdit3            = nullptr;
        FnSetWindowFocusNil     SetWindowFocusNil     = nullptr;
        FnSetNextWantCaptureKbd SetNextWantCaptureKbd = nullptr;
        bool                    ready                 = false;
    };

    static SMFApi s_api;
    static SMFWindowInterface* s_floatingWin = nullptr;
    static std::atomic<int> s_closeGraceFrames{0};
    static std::atomic<ULONGLONG> s_lastRenderTick{0};
    static bool s_skinnedOnly = true;
    static bool s_playerOnlyScan = true;
    static char s_searchBuf[128] = "";
    static char s_savedSearchBuf[128] = "";
    static char s_tplNameBuf[128] = "";
    static int s_selectedRuleIdx = -1;
    static std::string s_statusMsg;
    static std::string s_registeredSection;
    static std::atomic<bool> s_waitingForKeyBind{false};
    static ULONGLONG s_keyBindStartTick = 0;

    inline const char* T(const char* key, const char* zh, const char* en)
    {
        return ConfigStore::Get().T(key, zh, en);
    }

    static void SyncSMFSectionName()
    {
        if (!s_api.ready || !s_api.RenameSection || s_registeredSection.empty()) return;
        std::string newSec = T("smf.section", "丝袜油光着色器", "StockingOil Shader");
        if (!newSec.empty() && newSec != s_registeredSection) {
            if (s_api.RenameSection(s_registeredSection.c_str(), newSec.c_str())) {
                s_registeredSection = newSec;
            }
        }
    }

    bool IsWaitingForKeyBind()
    {
        return s_waitingForKeyBind.load();
    }

    bool IsAvailable() { return s_api.ready && s_floatingWin != nullptr; }

    bool IsFloatingWindowOpen()
    {
        return s_floatingWin != nullptr && s_floatingWin->IsOpen.load() && s_closeGraceFrames.load() <= 0;
    }

    void SetFloatingWindowOpen(bool open)
    {
        if (!s_floatingWin) return;
        if (open) {
            s_closeGraceFrames.store(0);
            s_floatingWin->IsOpen.store(true);
        } else {
            // Keep SMF ticking ImGui for 3 hidden frames before setting IsOpen=false:
            // Frame 1: no InputText drawn + clear window focus -> EndFrame clears ActiveId
            // Frame 2: NewFrame recomputes io.WantCaptureKeyboard = false -> SMF releases Skyrim WASD
            // Frame 3: IsOpen = false cleanly with zero stuck keyboard capture!
            if (s_floatingWin->IsOpen.load() && s_closeGraceFrames.load() <= 0) {
                s_closeGraceFrames.store(3);
            }
            auto& store = ConfigStore::Get();
            std::lock_guard<std::mutex> lock(store.Mutex());
            store.highlightShape.clear();
            store.highlightDiffuse.clear();
        }
    }

    void ToggleFloatingWindow()
    {
        SetFloatingWindowOpen(!IsFloatingWindowOpen());
    }

    bool IsScannerActive()
    {
        if (IsFloatingWindowOpen()) return true;
        ULONGLONG last = s_lastRenderTick.load();
        if (last == 0) return false;
        return (GetTickCount64() - last) < 1000ULL;
    }

    static void ShowTooltip(const char* tip)
    {
        if (!tip || !tip[0]) return;
        if (s_api.IsItemHovered && s_api.BeginTooltip && s_api.EndTooltip && s_api.IsItemHovered(0)) {
            if (s_api.BeginTooltip()) {
                s_api.Text("%s", tip);
                s_api.EndTooltip();
            }
        }
    }

    static void SMFSlider(const char* label, float* v, float vmin, float vmax, float defVal, const char* fmt = "%.2f", const char* tooltip = nullptr)
    {
        if (s_api.SetNextItemWidth && s_api.GetContentRegionAvail) {
            ImVec2 avail{0.0f, 0.0f};
            s_api.GetContentRegionAvail(&avail);
            float w = std::max(110.0f, avail.x - 165.0f);
            s_api.SetNextItemWidth(w);
        }
        s_api.SliderFloat(label, v, vmin, vmax, fmt, 0);
        if (s_api.IsItemClicked && s_api.IsItemClicked(1)) {
            *v = defVal;
        }
        ShowTooltip(tooltip);
    }

    static void RenderStockingsBody(bool isFloating)
    {
        auto& store = ConfigStore::Get();
        bool wantSave = false;
        bool wantReload = false;

        {
            std::lock_guard<std::mutex> lock(store.Mutex());

            store.highlightShape.clear();
            store.highlightDiffuse.clear();

            if (s_selectedRuleIdx >= static_cast<int>(store.rules.size())) {
                s_selectedRuleIdx = static_cast<int>(store.rules.size()) - 1;
            }
            if (s_selectedRuleIdx < 0 && !store.rules.empty()) {
                s_selectedRuleIdx = 0;
            }

            // Top bar
            s_api.Checkbox(T("bar.master_enable", "总开关", "Master Enable"), &store.globalEnabled);
            s_api.SameLine(0.0f, 10.0f);
            s_api.Checkbox(T("bar.player_only", "仅对玩家生效", "Player Only"), &store.playerOnlyEffect);
            s_api.SameLine(0.0f, 10.0f);
            s_api.Checkbox(T("bar.compare_off", "临时关闭对比", "Compare Off"), &store.previewCompareDisable);
            s_api.SameLine(0.0f, 10.0f);
            if (s_api.Button(T("bar.save_all", "保存配置", "Save Config"), ImVec2{0, 0})) {
                wantSave = true;
                s_statusMsg = T("msg.saved", "配置已保存！", "Saved!");
            }
            s_api.SameLine(0.0f, 8.0f);
            if (s_api.Button(T("bar.reload", "重载配置", "Reload"), ImVec2{0, 0})) {
                wantReload = true;
                s_statusMsg = T("msg.reloaded", "已重新加载配置！", "Reloaded!");
            }
            s_api.SameLine(0.0f, 8.0f);
            if (s_api.Button(T("bar.clear_scan", "清空扫描", "Clear"), ImVec2{0, 0})) {
                store.observedParts.clear();
                s_statusMsg = T("msg.cleared", "已清空扫描列表", "Cleared scan list");
            }
            s_api.SameLine(0.0f, 8.0f);
            {
                std::string langBtn = std::string(T("bar.language", "语言", "Language")) + "##langbtn";
                if (s_api.Button(langBtn.c_str(), ImVec2{0, 0})) {
                    store.ScanLanguagesUnlocked();
                    if (s_api.OpenPopup) {
                        s_api.OpenPopup("StockOilLangPopup", 0);
                    }
                }
                if (s_api.BeginPopup && s_api.EndPopup && s_api.BeginPopup("StockOilLangPopup", 0)) {
                    for (const auto& info : store.availableLanguages) {
                        bool sel = (ConfigStore::ToLowerAscii(info.code) == ConfigStore::ToLowerAscii(store.language));
                        if (s_api.Selectable(info.displayName.c_str(), sel, 0, ImVec2{0, 0})) {
                            store.SetLanguageUnlocked(info.code);
                            SyncSMFSectionName();
                            wantSave = true;
                            s_statusMsg = std::string(T("msg.lang_switched", "已切换语言: ", "Switched language: ")) + info.displayName;
                        }
                    }
                    s_api.EndPopup();
                }
            }
            if (!s_statusMsg.empty()) {
                s_api.SameLine(0.0f, 12.0f);
                s_api.TextColored(ImVec4{0.4f, 1.0f, 0.55f, 1.0f}, "%s", s_statusMsg.c_str());
            }

            s_api.Separator();

            // Left pane: parts & rules (responsive width: 35% of window, clamped [260, 420])
            float leftW = isFloating ? 340.0f : 380.0f;
            if (s_api.GetContentRegionAvail) {
                ImVec2 winAvail{0.0f, 0.0f};
                s_api.GetContentRegionAvail(&winAvail);
                if (winAvail.x > 400.0f) {
                    leftW = std::clamp(winAvail.x * 0.35f, 260.0f, 420.0f);
                }
            }
            if (s_api.BeginChild("StockOilLeft", ImVec2{leftW, 0.0f}, 1 /* Borders */, 0)) {
                s_api.TextColored(ImVec4{0.45f, 0.85f, 1.0f, 1.0f}, "%s", T("left.title", "服装/丝袜部件", "Garment / Stocking Parts"));
                s_api.Checkbox(T("left.armor_only", "仅显示服装", "Armor Only"), &s_skinnedOnly);
                s_api.SameLine(0.0f, 12.0f);
                s_api.Checkbox(T("left.player_only_scan", "仅扫描玩家", "Player Only"), &s_playerOnlyScan);
                if (s_api.InputTextWithHint) {
                    if (s_api.SetNextItemWidth) s_api.SetNextItemWidth(-1.0f);
                    s_api.InputTextWithHint("##search", T("left.search_hint", "搜索服装名/部件名/贴图...", "Search armor / shape / texture..."), s_searchBuf, sizeof(s_searchBuf), 0, nullptr, nullptr);
                }

                auto formatPartLabel = [](const ObservedPart& op) -> std::string {
                    if (!op.armorName.empty()) {
                        if (!op.shapeName.empty() && op.shapeName[0] == '(') {
                            if (!op.diffuseFile.empty()) {
                                return "[" + op.armorName + "] (" + op.diffuseFile + ")";
                            }
                            return "[" + op.armorName + "]";
                        }
                        return "[" + op.armorName + "] " + op.shapeName;
                    }
                    std::string label = op.shapeName;
                    if (!op.diffuseFile.empty()) label += "  [" + op.diffuseFile + "]";
                    return label;
                };

                auto isActiveOverlay = [](const ObservedPart& op) -> bool {
                    std::string shapeL = ConfigStore::ToLowerAscii(op.shapeName);
                    if (shapeL.find("[ovl") == std::string::npos) return false;
                    std::string diffL = ConfigStore::ToLowerAscii(op.diffuseFile);
                    if (diffL.empty() || diffL == "blank.dds" || diffL == "default.dds") return false;
                    return true;
                };

                auto isLikelyStocking = [&](const ObservedPart& op) -> bool {
                    if (isActiveOverlay(op)) return true;
                    std::string s = ConfigStore::ToLowerAscii(op.armorName + " " + op.shapeName + " " + op.diffuseFile);
                    return s.find("stock") != std::string::npos || s.find("panty") != std::string::npos ||
                           s.find("tight") != std::string::npos || s.find("hose") != std::string::npos ||
                           s.find("nylon") != std::string::npos || s.find("sock") != std::string::npos ||
                           op.armorName.find("丝袜") != std::string::npos || op.armorName.find("裤袜") != std::string::npos ||
                           op.armorName.find("黑丝") != std::string::npos || op.armorName.find("白丝") != std::string::npos ||
                           op.armorName.find("袜") != std::string::npos;
                };

                auto isLikelyBodyOrHair = [&](const ObservedPart& op) -> bool {
                    if (isActiveOverlay(op)) return false;
                    if (isLikelyStocking(op)) return false;
                    if (op.isBodyOrHair) return true;
                    std::string p = ConfigStore::ToLowerAscii(op.diffusePath + " " + op.shapeName);
                    static const char* kExclude[] = {
                        "femalebody", "femalehead", "femalehands", "femalefeet",
                        "malebody", "malehead", "malehands", "malefeet",
                        "faceparts", "\\hair\\", "hairline", "kshair", "sg_hair",
                        "eyelash", "eyebrow", "brow", "mouth", "teeth", "tongue",
                        "\\eyes\\", "eye_", "vagina", "genital", "pubic", "schlong", "3ba_body", "cbbe"
                    };
                    for (const char* kw : kExclude) {
                        if (p.find(kw) != std::string::npos) return true;
                    }
                    return false;
                };

                std::string searchL = ConfigStore::ToLowerAscii(s_searchBuf);
                std::vector<ObservedPart> parts;
                for (const auto& kv : store.observedParts) {
                    const auto& op = kv.second;
                    if (store.currentFrame > op.lastSeenFrame + 300) continue;
                    if (s_playerOnlyScan && !op.isPlayer) continue;
                    if (s_skinnedOnly) {
                        if (!op.isSkinned && !op.isPlayer) continue;
                        if (isLikelyBodyOrHair(op)) continue;
                    }
                    if (!searchL.empty()) {
                        if (!ConfigStore::MatchesSearch(op.armorName, searchL) &&
                            !ConfigStore::MatchesSearch(op.shapeName, searchL) &&
                            !ConfigStore::MatchesSearch(op.diffuseFile, searchL)) {
                            continue;
                        }
                    }
                    parts.push_back(op);
                }
                std::sort(parts.begin(), parts.end(), [&](const ObservedPart& a, const ObservedPart& b) {
                    int pa = isLikelyStocking(a) ? 0 : 1;
                    int pb = isLikelyStocking(b) ? 0 : 1;
                    if (pa != pb) return pa < pb;
                    return formatPartLabel(a) < formatPartLabel(b);
                });

                s_api.Text(T("left.visible_parts", "当前画面检测到的部件 (%zu 个)：", "Visible parts (%zu):"), parts.size());
                float obsH = 180.0f;
                if (s_api.GetContentRegionAvail) {
                    ImVec2 avail{0.0f, 0.0f};
                    s_api.GetContentRegionAvail(&avail);
                    // Reserve ~68px for separator + "已保存的服装" heading + saved-garment search box, split remaining 50/50
                    obsH = (avail.y - 68.0f) * 0.5f;
                    if (obsH < 60.0f) obsH = 60.0f;
                }
                if (s_api.BeginChild("StockOilObs", ImVec2{0.0f, obsH}, 1, 0)) {
                    if (parts.empty()) {
                        s_api.TextDisabled("%s", T("left.no_parts",
                            "暂无部件，请切第三人称看主角（或取消勾选“仅扫描玩家本人”）。",
                            "No parts found. Switch to 3rd-person / tfc (or uncheck Player Only)."));
                    }
                    for (size_t i = 0; i < parts.size(); ++i) {
                        const auto& op = parts[i];
                        s_api.PushID(static_cast<int>(i));

                        TargetRule* existing = store.FindRule(op.shapeName, op.diffusePath);
                        bool isEn = (existing != nullptr && existing->enabled);

                        std::string label = formatPartLabel(op);

                        if (s_api.Checkbox(label.c_str(), &isEn)) {
                            if (isEn) {
                                if (existing) {
                                    existing->enabled = true;
                                    if (existing->displayName.empty() && !op.armorName.empty()) {
                                        existing->displayName = label;
                                    }
                                    s_selectedRuleIdx = static_cast<int>(existing - store.rules.data());
                                } else {
                                    TargetRule r;
                                    r.shapeName     = op.shapeName;
                                    r.diffuseFilter = op.diffuseFile;
                                    r.displayName   = label;
                                    if (!store.presets.empty()) {
                                        r.params     = store.presets[0];
                                        r.presetName = store.presets[0].name;
                                    }
                                    r.enabled       = true;
                                    store.rules.push_back(r);
                                    s_selectedRuleIdx = static_cast<int>(store.rules.size()) - 1;
                                }
                                s_statusMsg = std::string(T("msg.enabled", "已开启并选中: ", "Enabled & selected: ")) + label;
                            } else if (existing) {
                                existing->enabled = false;
                                s_statusMsg = std::string(T("msg.disabled", "已关闭: ", "Disabled: ")) + label;
                            }
                        }
                        if (s_api.IsItemHovered && s_api.IsItemHovered(0)) {
                            store.highlightShape   = op.shapeName;
                            store.highlightDiffuse = op.diffuseFile;
                            if (s_api.BeginTooltip && s_api.BeginTooltip()) {
                                if (!op.armorName.empty()) {
                                    s_api.Text(T("tip.esp_armor", "ESP服装名: %s", "ESP Armor: %s"), op.armorName.c_str());
                                }
                                s_api.Text(T("tip.shape", "部件名: %s", "Shape: %s"), op.shapeName.c_str());
                                s_api.Text(T("tip.texture", "贴图: %s", "Texture: %s"), op.diffusePath.empty() ? "(none)" : op.diffusePath.c_str());
                                s_api.Text(T("tip.owner", "归属: %s", "Owner: %s"), op.isPlayer ? T("tip.owner_player", "玩家本人", "Player") : T("tip.owner_npc", "其他NPC", "NPC"));
                                s_api.TextColored(ImVec4{0.3f, 1.0f, 1.0f, 1.0f}, "%s", T("tip.highlighted", "已在画面中青色高亮此部件", "Highlighted cyan in-game"));
                                s_api.EndTooltip();
                            }
                        }
                        s_api.PopID();
                    }
                }
                s_api.EndChild();

                s_api.Separator();
                s_api.TextColored(ImVec4{1.0f, 0.82f, 0.4f, 1.0f}, T("left.saved_rules", "已保存的服装 (%zu 件，点击切换编辑对象)：", "Saved Garments (%zu - Click to Select):"), store.rules.size());
                if (s_api.InputTextWithHint) {
                    if (s_api.SetNextItemWidth) s_api.SetNextItemWidth(-1.0f);
                    s_api.InputTextWithHint("##savedsearch", T("left.saved_search_hint", "搜索已保存服装...", "Search saved garments..."), s_savedSearchBuf, sizeof(s_savedSearchBuf), 0, nullptr, nullptr);
                }
                std::string savedSearchL = ConfigStore::ToLowerAscii(s_savedSearchBuf);
                if (s_api.BeginChild("StockOilRules", ImVec2{0.0f, 0.0f}, 1, 0)) {
                    int delIdx = -1;
                    for (size_t i = 0; i < store.rules.size(); ++i) {
                        auto& r = store.rules[i];
                        if (!savedSearchL.empty()) {
                            if (!ConfigStore::MatchesSearch(r.displayName, savedSearchL) &&
                                !ConfigStore::MatchesSearch(r.shapeName, savedSearchL) &&
                                !ConfigStore::MatchesSearch(r.diffuseFilter, savedSearchL)) {
                                continue;
                            }
                        }
                        s_api.PushID(10000 + static_cast<int>(i));
                        s_api.Checkbox("##ren", &r.enabled);
                        s_api.SameLine(0.0f, 6.0f);
                        float selW = 160.0f;
                        if (s_api.GetContentRegionAvail) {
                            ImVec2 rowAvail{0.0f, 0.0f};
                            s_api.GetContentRegionAvail(&rowAvail);
                            selW = std::max(70.0f, rowAvail.x - 56.0f);
                        }
                        std::string showName = r.displayName.empty() ? r.shapeName : r.displayName;
                        bool isRowSelected = (static_cast<int>(i) == s_selectedRuleIdx);
                        if (s_api.Selectable(showName.c_str(), isRowSelected, 0, ImVec2{selW, 0.0f})) {
                            s_selectedRuleIdx = static_cast<int>(i);
                        }
                        if (s_api.IsItemHovered && s_api.IsItemHovered(0)) {
                            store.highlightShape   = r.shapeName;
                            store.highlightDiffuse = r.diffuseFilter;
                        }
                        s_api.SameLine(0.0f, 6.0f);
                        if (s_api.SmallButton(T("left.btn_delete", "删除", "Del"))) {
                            delIdx = static_cast<int>(i);
                        }
                        s_api.PopID();
                    }
                    if (delIdx >= 0) {
                        store.rules.erase(store.rules.begin() + delIdx);
                        if (s_selectedRuleIdx == delIdx) s_selectedRuleIdx = -1;
                        else if (s_selectedRuleIdx > delIdx) --s_selectedRuleIdx;
                        s_statusMsg = T("msg.rule_deleted", "已删除服装", "Garment removed");
                    }
                }
                s_api.EndChild();
            }
            s_api.EndChild();

            s_api.SameLine(0.0f, 10.0f);

            // Right pane: sliders
            if (s_api.BeginChild("StockOilRight", ImVec2{0.0f, 0.0f}, 1, 0)) {
                TargetRule* selectedRule = (s_selectedRuleIdx >= 0 && s_selectedRuleIdx < static_cast<int>(store.rules.size()))
                    ? &store.rules[s_selectedRuleIdx]
                    : nullptr;

                if (selectedRule) {
                    std::string targetLabel = selectedRule->displayName.empty() ? selectedRule->shapeName : selectedRule->displayName;
                    s_api.TextColored(ImVec4{1.0f, 0.85f, 0.35f, 1.0f},
                        T("right.editing_garment", "当前编辑服装：%s", "Editing Garment: %s"), targetLabel.c_str());

                    OilPreset* activePreset = &selectedRule->params;
                    ImVec2 rightAvail{400.0f, 0.0f};
                    if (s_api.GetContentRegionAvail) {
                        s_api.GetContentRegionAvail(&rightAvail);
                    }
                    if (s_api.SetNextItemWidth) {
                        s_api.SetNextItemWidth(std::max(120.0f, rightAvail.x - 245.0f));
                    }
                    bool hasMatchingCustomTpl = false;
                    for (const auto& ct : store.customTemplates) {
                        if (ct.name == selectedRule->presetName) {
                            hasMatchingCustomTpl = true;
                            break;
                        }
                    }
                    const char* templatePreview = ConfigStore::IsBuiltinPreset(selectedRule->presetName)
                        ? store.LocalizePresetName(selectedRule->presetName)
                        : (hasMatchingCustomTpl
                            ? selectedRule->presetName.c_str()
                            : T("right.template_placeholder", "选择模板一键套用...", "Choose a template..."));
                    if (s_api.BeginCombo(T("right.bound_preset", "套用模板", "Apply Template"), templatePreview, 0)) {
                        for (const auto& p : store.presets) {
                            bool sel = (ConfigStore::GetBuiltinPresetIndex(p.name) >= 0 &&
                                        ConfigStore::GetBuiltinPresetIndex(p.name) == ConfigStore::GetBuiltinPresetIndex(selectedRule->presetName));
                            const char* dispName = store.LocalizePresetName(p.name);
                            if (s_api.Selectable(dispName, sel, 0, ImVec2{0, 0})) {
                                selectedRule->params     = p;
                                selectedRule->presetName = p.name;
                                s_statusMsg = std::string(T("msg.template_applied", "已套用模板: ", "Applied template: ")) + dispName;
                            }
                        }
                        if (!store.customTemplates.empty()) {
                            s_api.Separator();
                            for (const auto& ct : store.customTemplates) {
                                bool sel = (ct.name == selectedRule->presetName);
                                if (s_api.Selectable(ct.name.c_str(), sel, 0, ImVec2{0, 0})) {
                                    selectedRule->params     = ct;
                                    selectedRule->presetName = ct.name;
                                    s_statusMsg = std::string(T("msg.template_applied", "已套用模板: ", "Applied template: ")) + ct.name;
                                }
                            }
                        }
                        s_api.EndCombo();
                    }
                    s_api.SameLine(0.0f, 6.0f);
                    if (s_api.SmallButton(T("right.btn_save_tpl", "存为模板", "Save Tpl"))) {
                        store.ScanTemplatesUnlocked();
                        if (s_api.OpenPopup) {
                            s_api.OpenPopup("StockOilSaveTplPopup", 0);
                        }
                    }
                    ShowTooltip(T("st.save_tpl", "将当前服装的参数保存为自定义模板，存放在 StockingOil Templates 文件夹（可分享/导入）", "Save current garment params as a reusable custom template in StockingOil Templates\\"));
                    if (s_api.BeginPopup && s_api.EndPopup && s_api.BeginPopup("StockOilSaveTplPopup", 0)) {
                        if (s_api.InputTextWithHint) {
                            if (s_api.SetNextItemWidth) s_api.SetNextItemWidth(190.0f);
                            s_api.InputTextWithHint("##tplname", T("right.tpl_name_hint", "输入模板名...", "Template name..."), s_tplNameBuf, sizeof(s_tplNameBuf), 0, nullptr, nullptr);
                            s_api.SameLine(0.0f, 6.0f);
                            if (s_api.Button(T("right.btn_confirm_save", "保存", "Save"), ImVec2{0, 0})) {
                                std::string nn(s_tplNameBuf);
                                if (nn.empty()) {
                                    s_statusMsg = T("msg.tpl_name_empty", "请先输入模板名称！", "Please enter a template name!");
                                } else if (ConfigStore::IsBuiltinPreset(nn)) {
                                    s_statusMsg = T("msg.tpl_name_builtin", "不能使用内置模板名，请换一个名称！", "Cannot use a built-in template name!");
                                } else if (store.SaveCustomTemplateUnlocked(nn, selectedRule->params)) {
                                    selectedRule->presetName = nn;
                                    s_tplNameBuf[0] = '\0';
                                    s_statusMsg = std::string(T("msg.tpl_saved", "已保存自定义模板: ", "Saved custom template: ")) + nn;
                                }
                            }
                        }
                        if (!store.customTemplates.empty()) {
                            s_api.Separator();
                            s_api.TextDisabled("%s", T("right.custom_tpl_header", "已保存的自定义模板：", "Saved Custom Templates:"));
                            std::string delTplName;
                            for (size_t ci = 0; ci < store.customTemplates.size(); ++ci) {
                                s_api.PushID(20000 + static_cast<int>(ci));
                                s_api.Text("%s", store.customTemplates[ci].name.c_str());
                                s_api.SameLine(0.0f, 10.0f);
                                if (s_api.SmallButton(T("left.btn_delete", "删除", "Del"))) {
                                    delTplName = store.customTemplates[ci].name;
                                }
                                s_api.PopID();
                            }
                            if (!delTplName.empty() && store.DeleteCustomTemplateUnlocked(delTplName)) {
                                s_statusMsg = std::string(T("msg.tpl_deleted", "已删除自定义模板: ", "Deleted custom template: ")) + delTplName;
                            }
                        }
                        s_api.EndPopup();
                    }

                    s_api.Separator();
                    OilPreset defVal;

                    if (s_api.CollapsingHeader(T("sec.specular", "油光亮带与高光反射", "Oil Sheen & Anisotropic Specular"), 32)) {
                        SMFSlider(T("s.fine_gain", "纵向亮带强度", "Fine Reflection Gain"), &activePreset->fineReflectionGain, 0.0f, 8.0f, defVal.fineReflectionGain, "%.2f",
                            T("st.fine_gain", "细长油光亮带的亮度。越高越有强油光/拉丝感（右键重置）", "Brightness of the sharp anisotropic oil sheen band. Higher = stronger glossy streaks (Right-click to reset)"));
                        SMFSlider(T("s.broad_gain", "宽亮面强度", "Broad Reflection Gain"), &activePreset->broadReflectionGain, 0.0f, 1.0f, defVal.broadReflectionGain, "%.2f",
                            T("st.broad_gain", "大面积柔和反光的强度。想要锐利细线条（如VRC油丝）可调低至0~0.08", "Broad soft reflection strength. Keep low (0~0.08) for sharp, crisp silk highlight lines"));
                        SMFSlider(T("s.spec_gain", "直射高光总强度", "Direct Specular Gain"), &activePreset->specularGain, 0.0f, 4.0f, defVal.specularGain, "%.2f",
                            T("st.spec_gain", "所有高光的总倍率（同时影响太阳光、火把点光源与环境油光）", "Master multiplier for all oil specular highlights (sun, point lights, and ambient sheen)"));
                        SMFSlider(T("s.env_gain", "环境反射倍率", "Environment Reflection"), &activePreset->environmentGain, 0.0f, 1.5f, defVal.environmentGain, "%.2f",
                            T("st.env_gain", "室内/阴天无强直射光时的柔和油光亮度。室内觉得不够亮可适当拉高", "Ambient oil sheen in interiors/shade without direct sunlight. Raise if indoor sheen looks dim"));
                        SMFSlider(T("s.fine_rough", "亮带粗糙度", "Fine Roughness"), &activePreset->fineRoughness, 0.055f, 1.0f, defVal.fineRoughness, "%.3f",
                            T("st.fine_rough", "控制油光亮带的粗细与锐利度：越小越细越锐利（拉丝线感），越大越宽越柔和", "Controls sharpness/width of the oil band: lower = thinner, sharper highlight lines; higher = wider & softer"));
                        SMFSlider(T("s.broad_rough", "宽高光粗糙度", "Broad Roughness"), &activePreset->broadRoughness, 0.055f, 1.0f, defVal.broadRoughness, "%.3f",
                            T("st.broad_rough", "宽亮面反光的柔和程度，数值越小越像漆皮/胶衣，越大越像哑光布料", "Roughness of the broad sheen lobe. Lower = latex/glossy leather; higher = matte fabric"));
                        SMFSlider(T("s.fine_weight", "细高光占比", "Fine Lobe Weight"), &activePreset->fineWeight, 0.0f, 1.0f, defVal.fineWeight, "%.2f",
                            T("st.fine_weight", "细亮带与宽亮面的比例。拉高会让反光更集中在细长油光线上", "Balance between sharp oil band and broad sheen. Higher = more focused glossy lines"));
                        SMFSlider(T("s.aniso", "纤维各向异性", "Fiber Anisotropy"), &activePreset->anisotropy, -0.98f, 0.98f, defVal.anisotropy, "%.2f",
                            T("st.aniso", "控制高光拉伸方向与细长程度：接近±0.9时高光拉成长条线，0为普通圆形高光", "Stretches highlights along fiber direction: near +-0.9 creates long silk lines; 0 = round specular"));
                        SMFSlider(T("s.fiber_rot", "纤维旋转角度", "Fiber Rotation (Deg)"), &activePreset->fiberRotationDegrees, -180.0f, 180.0f, defVal.fiberRotationDegrees, "%.1f",
                            T("st.fiber_rot", "旋转高光亮带的方向（如0°与90°可切换纵向/横向反光带，适配不同UV贴图）", "Rotates highlight streak orientation (e.g. 0 vs 90 deg switches vertical/horizontal bands)"));
                        SMFSlider(T("s.f0", "基础反射率 (F0)", "Base Reflectance (F0)"), &activePreset->nativeSpecular, 0.0f, 0.25f, defVal.nativeSpecular, "%.3f",
                            T("st.f0", "材质正面基础反光率：普通丝袜约0.04~0.06，漆皮/乳胶可调高至0.08~0.12", "Base front-facing reflectance: ~0.04-0.06 for nylon stockings, ~0.08-0.12 for latex/leather"));
                    }
                    if (s_api.CollapsingHeader(T("sec.opacity", "透肉质感与暗边增厚", "Sheerness & Dark-Edge Opacity"), 32)) {
                        SMFSlider(T("s.base_cover", "整条丝袜覆盖感", "Base Coverage"), &activePreset->fresnelBaseOpacity, 0.0f, 1.0f, defVal.fresnelBaseOpacity, "%.2f",
                            T("st.base_cover", "增强超薄/纹身丝袜正面的整体厚实感与覆盖度", "Increases overall coverage/thickness on sheer and SlaveTats stockings"));
                        SMFSlider(T("s.fresnel_op", "覆盖与暗边总量", "Total Fresnel Opacity"), &activePreset->fresnelOpacity, 0.0f, 1.0f, defVal.fresnelOpacity, "%.2f",
                            T("st.fresnel_op", "边缘增厚/暗边轮廓的总开关倍率，设为0可完全关闭边缘增厚", "Master multiplier for grazing-angle edge thickening. Set to 0 to disable edge contour"));
                        SMFSlider(T("s.edge_str", "暗边增厚强度", "Edge Opacity Strength"), &activePreset->edgeOpacityStrength, 0.0f, 1.0f, defVal.edgeOpacityStrength, "%.2f",
                            T("st.edge_str", "腿部两侧轮廓边缘变厚变深的强度（做出中间透肉、两边厚实的丝袜层次）", "Strength of leg contour thickening at grazing angles (sheer center, thick edges)"));
                        SMFSlider(T("s.edge_pow", "暗边过渡曲线", "Edge Opacity Power"), &activePreset->edgeOpacityPower, 0.25f, 8.0f, defVal.edgeOpacityPower, "%.2f",
                            T("st.edge_pow", "控制边缘增厚的范围：数值越小暗边越宽，越大则只集中在最边缘轮廓", "Controls edge falloff width: lower = wider dark edge; higher = tighter rim at silhouette"));
                        SMFSlider(T("s.op_exp", "基础透明度曲线", "Opacity Exponent"), &activePreset->opacityExponent, 0.3f, 2.0f, defVal.opacityExponent, "%.2f",
                            T("st.op_exp", "控制贴图透明度对暗边的影响：越小超薄纹身丝袜越容易显现暗边", "Maps texture alpha to edge opacity: lower values give stronger edges on ultra-sheer overlays"));
                        SMFSlider(T("s.tint_preserve", "边缘本色增厚 (白丝/彩丝)", "Tint-Preserving Edge (White/Color)"), &activePreset->tintPreserve, 0.0f, 1.0f, defVal.tintPreserve, "%.2f",
                            T("st.tint_preserve", "0=黑丝暗边压黑；调高(0.7~1.0)让白丝/肉丝/彩丝边缘按本色增厚而不发灰", "0 = dark edges for black stockings; raise (0.7~1.0) so white/nude/colored stockings thicken in their own color"));
                    }
                    if (s_api.CollapsingHeader(T("sec.detail", "底色、法线与防闪烁", "Albedo, Normal & Specular AA"), 32)) {
                        SMFSlider(T("s.black_dye", "底色染色强度", "Base Dye Strength"), &activePreset->blackDye, 0.0f, 1.0f, defVal.blackDye, "%.2f",
                            T("st.black_dye", "给丝袜染色的浓淡程度。默认染纯黑可加深黑丝/纹身丝袜黑度，搭配下方取色器可染任意颜色", "Strength of base dyeing. Deepens black/tattoo stockings when black, or dyes any color with the picker below"));
                        if (s_api.ColorEdit3) {
                            if (s_api.SetNextItemWidth && s_api.GetContentRegionAvail) {
                                ImVec2 avail{300.0f, 0.0f};
                                s_api.GetContentRegionAvail(&avail);
                                s_api.SetNextItemWidth(std::max(100.0f, avail.x - 190.0f));
                            }
                            float dyeCol[3] = { activePreset->dyeColorR, activePreset->dyeColorG, activePreset->dyeColorB };
                            if (s_api.ColorEdit3(T("s.dye_color", "自定义染色颜色", "Custom Dye Color"), dyeCol, (1 << 26) /* PickerHueWheel */)) {
                                activePreset->dyeColorR = dyeCol[0];
                                activePreset->dyeColorG = dyeCol[1];
                                activePreset->dyeColorB = dyeCol[2];
                            }
                            if (s_api.IsItemHovered && s_api.IsItemClicked && s_api.IsItemHovered(0) && s_api.IsItemClicked(1)) {
                                activePreset->dyeColorR = 0.0f;
                                activePreset->dyeColorG = 0.0f;
                                activePreset->dyeColorB = 0.0f;
                            }
                            ShowTooltip(T("st.dye_color", "左键点击色块弹出色轮自由染色；右键点击一键重置回纯黑", "Left-click swatch to open Hue Wheel color picker; Right-click to reset to pure black"));
                        }
                        SMFSlider(T("s.norm_str", "法线贴图强度", "Normal Map Strength"), &activePreset->normalStrength, 0.0f, 1.0f, defVal.normalStrength, "%.2f",
                            T("st.norm_str", "服装法线凹凸对油光的影响：调低更光滑顺直，调高更凸显布料褶皱与蕾丝纹理", "How strongly garment normal maps affect highlights: lower = smoother oil bands; higher = sharper folds/lace"));
                        SMFSlider(T("s.spec_aa", "高光防闪烁强度", "Specular AA Strength"), &activePreset->specularAA, 0.0f, 2.0f, defVal.specularAA, "%.2f",
                            T("st.spec_aa", "抑制远距离或细密网格上的高光噪点闪烁，一般保持默认 1.5 即可", "Reduces specular shimmering/aliasing on fine meshes at a distance (default ~1.5 works well)"));
                    }
                    if (s_api.CollapsingHeader(T("sec.weave", "织物微编织与外置法线", "Fabric Micro-Weave & External Normal"), 32)) {
                        SMFSlider(T("s.weave_str", "微编织质感强度", "Micro-Weave Strength"), &activePreset->weaveStrength, 0.0f, 1.0f, defVal.weaveStrength, "%.2f",
                            T("st.weave_str", "程序化生成尼龙微编织凹凸质感（适合平滑丝袜/纹身丝袜；已有针织法线的丝袜或漆皮请保持 0）", "Procedural nylon knit micro-normals for smooth/tattoo stockings (keep 0 for latex or already-knitted textures)"));
                        SMFSlider(T("s.weave_scale", "微编织密度", "Micro-Weave Density"), &activePreset->weaveScale, 20.0f, 400.0f, defVal.weaveScale, "%.0f",
                            T("st.weave_scale", "控制程序化微编织网格的细密程度：数值越大纹理越细腻（拉远会自动抗锯齿淡出）", "Controls fineness of procedural knit weave: higher = finer pores (auto-antialiased at distance)"));

                        s_api.Separator();

                        const char* noneLabel = T("s.ext_norm_none", "无 (关闭)", "None (Off)");
                        std::string curTexPreview = store.LocalizeTextureName(activePreset->extNormalFile);
                        if (s_api.SetNextItemWidth && s_api.GetContentRegionAvail) {
                            ImVec2 avail{300.0f, 0.0f};
                            s_api.GetContentRegionAvail(&avail);
                            s_api.SetNextItemWidth(std::max(110.0f, avail.x - 235.0f));
                        }
                        if (s_api.BeginCombo(T("s.ext_norm_file", "外置织物法线", "External Fabric Normal"), curTexPreview.c_str(), 0)) {
                            if (s_api.Selectable(noneLabel, activePreset->extNormalFile.empty(), 0, ImVec2{0, 0})) {
                                activePreset->extNormalFile.clear();
                            }
                            for (const auto& fn : store.availableTextures) {
                                bool sel = (activePreset->extNormalFile == fn);
                                std::string dispTex = store.LocalizeTextureName(fn);
                                if (s_api.Selectable(dispTex.c_str(), sel, 0, ImVec2{0, 0})) {
                                    activePreset->extNormalFile = fn;
                                }
                            }
                            s_api.EndCombo();
                        }
                        ShowTooltip(T("st.ext_norm_file", "从 SKSE\\Plugins\\StockingOil Textures\\ 读取任意 PNG/JPG 法线图叠加到丝袜上", "Load any PNG/JPG fabric normal map from SKSE\\Plugins\\StockingOil Textures\\"));
                        s_api.SameLine(0.0f, 6.0f);
                        if (s_api.SmallButton(T("s.ext_norm_refresh", "刷新", "Refresh"))) {
                            store.ScanTexturesUnlocked();
                        }

                        SMFSlider(T("s.ext_norm_str", "外置法线强度", "External Normal Strength"), &activePreset->extNormalStrength, 0.0f, 1.0f, defVal.extNormalStrength, "%.2f",
                            T("st.ext_norm_str", "控制外置织物法线贴图的凹凸明显程度（选择法线图后生效）", "Controls bump intensity of the selected external fabric normal map"));
                        SMFSlider(T("s.ext_norm_tile", "外置法线密度", "External Normal Tiling"), &activePreset->extNormalTiling, 1.0f, 64.0f, defVal.extNormalTiling, "%.1f",
                            T("st.ext_norm_tile", "外置织物法线的平铺重复次数：数值越大网格/花纹越细密", "UV tiling repeat count of the external fabric normal map: higher = finer pattern"));
                        s_api.Checkbox(T("s.ext_norm_flipy", "翻转法线 Y 轴 (OpenGL)", "Flip Normal Y (OpenGL)"), &activePreset->extNormalFlipY);
                        ShowTooltip(T("st.ext_norm_flipy", "若网上下载的法线图为 OpenGL 格式、凹凸方向相反，勾选此项即可翻转", "Flip green channel for OpenGL-format normal maps if lighting looks inverted"));
                    }
                } else {
                    s_api.TextColored(ImVec4{0.45f, 0.85f, 1.0f, 1.0f}, "%s",
                        T("right.step2_hint",
                          "请先在左侧勾选或点选一件服装",
                          "Please select or check a garment on the left first"));
                }
            }
            s_api.EndChild();
        }

        if (wantSave) store.Save();
        if (wantReload) store.Load();
    }

    static void __stdcall RenderFloatingWindow()
    {
        if (!s_api.ready || !s_floatingWin || !s_floatingWin->IsOpen.load()) return;
        int grace = s_closeGraceFrames.load();
        if (grace > 0) {
            if (s_api.SetWindowFocusNil)     s_api.SetWindowFocusNil();
            if (s_api.SetNextWantCaptureKbd) s_api.SetNextWantCaptureKbd(false);
            if (grace == 1) {
                s_closeGraceFrames.store(0);
                s_floatingWin->IsOpen.store(false);
            } else {
                s_closeGraceFrames.store(grace - 1);
            }
            return;
        }
        s_lastRenderTick.store(GetTickCount64());

        s_api.SetNextWindowSize(ImVec2{1120.0f, 680.0f}, 4 /* ImGuiCond_FirstUseEver */);
        s_api.SetNextWindowPos(ImVec2{40.0f, 40.0f}, 4, ImVec2{0.0f, 0.0f});

        bool open = true;
        char title[180];
        {
            auto& store = ConfigStore::Get();
            std::lock_guard<std::mutex> lock(store.Mutex());
            snprintf(title, sizeof(title), "%s [%s]###StockingOilFloat",
                T("win.title", "丝袜油光着色器 (StockingOil SKSE 1.0)", "StockingOil Shader (SKSE 1.0)"),
                UIMenu::GetKeyName(store.toggleKey));
        }

        if (s_api.Begin(title, &open, 32 /* ImGuiWindowFlags_NoCollapse */)) {
            RenderStockingsBody(true);
        }
        s_api.End();

        if (!open) {
            SetFloatingWindowOpen(false);
        }
    }

    static void __stdcall RenderSettingsPage()
    {
        if (!s_api.ready) return;
        s_lastRenderTick.store(GetTickCount64());

        auto& store = ConfigStore::Get();
        bool wantSave = false;
        bool wantReload = false;

        {
            std::lock_guard<std::mutex> lock(store.Mutex());

            s_api.TextColored(ImVec4{0.45f, 0.85f, 1.0f, 1.0f}, "%s",
                T("set.header",
                  "丝袜油光着色器 - 基础设置、语言与快捷键",
                  "StockingOil Shader - Settings, Language & Hotkey"));
            s_api.Separator();

            s_api.Checkbox(T("set.enable", "启用丝袜油光总开关", "Enable StockingOil Shader"), &store.globalEnabled);
            s_api.SameLine(0.0f, 20.0f);
            s_api.Checkbox(T("bar.player_only", "仅对玩家生效", "Player Only"), &store.playerOnlyEffect);
            s_api.SameLine(0.0f, 20.0f);
            s_api.Checkbox(T("bar.compare_off", "临时关闭对比", "Compare Off"), &store.previewCompareDisable);

            s_api.Spacing();

            // Language switcher (auto-discovers all *.json in SKSE\Plugins\StockingOil Language\)
            std::string curLangDisp = store.GetCurrentLanguageDisplayName();
            if (s_api.BeginCombo(T("set.language", "界面语言 / Language", "Language / 界面语言"), curLangDisp.c_str(), 0)) {
                for (const auto& info : store.availableLanguages) {
                    bool sel = (ConfigStore::ToLowerAscii(info.code) == ConfigStore::ToLowerAscii(store.language));
                    if (s_api.Selectable(info.displayName.c_str(), sel, 0, ImVec2{0, 0})) {
                        store.SetLanguageUnlocked(info.code);
                        SyncSMFSectionName();
                        wantSave = true;
                        s_statusMsg = std::string(T("msg.lang_switched", "已切换语言: ", "Switched language: ")) + info.displayName;
                    }
                }
                s_api.EndCombo();
            }

            // Press-any-key hotkey binder
            s_api.Spacing();
            s_api.Text("%s:", T("set.hotkey", "独立悬浮面板快捷键", "Floating Panel Hotkey"));
            s_api.SameLine(0.0f, 10.0f);

            if (s_waitingForKeyBind.load()) {
                if (s_api.Button(T("set.key_press_any", "请按下任意键... (ESC取消)", "Press any key... (ESC to cancel)"), ImVec2{0, 0})) {
                    s_waitingForKeyBind.store(false);
                    s_statusMsg = T("msg.hotkey_cancelled", "已取消按键绑定", "Key binding cancelled");
                }
                if (GetTickCount64() - s_keyBindStartTick > 180ULL) {
                    for (int vk = 0x08; vk <= 0xFE; ++vk) {
                        // Skip modifier-only keys & mouse/Win keys
                        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU ||
                            vk == VK_LSHIFT || vk == VK_RSHIFT ||
                            vk == VK_LCONTROL || vk == VK_RCONTROL ||
                            vk == VK_LMENU || vk == VK_RMENU ||
                            vk == VK_LWIN || vk == VK_RWIN || vk == VK_APPS) {
                            continue;
                        }
                        if ((GetAsyncKeyState(vk) & 0x8000) != 0) {
                            s_waitingForKeyBind.store(false);
                            if (vk == VK_ESCAPE) {
                                s_statusMsg = T("msg.hotkey_cancelled", "已取消按键绑定", "Key binding cancelled");
                            } else {
                                store.toggleKey = vk;
                                wantSave = true;
                                s_statusMsg = std::string(T("msg.hotkey_set", "快捷键已修改为: ", "Hotkey set to: ")) + UIMenu::GetKeyName(vk);
                            }
                            break;
                        }
                    }
                }
            } else {
                const char* curKeyName = (store.toggleKey == 0)
                    ? T("set.key_disabled", "已禁用 (仅用F1菜单)", "Disabled (SMF Menu Only)")
                    : UIMenu::GetKeyName(store.toggleKey);
                std::string bindBtn = std::string(curKeyName) + "  (" + T("set.key_click_bind", "点击绑定按键", "Click to Bind Key") + ")##bindkey";
                if (s_api.Button(bindBtn.c_str(), ImVec2{0, 0})) {
                    s_waitingForKeyBind.store(true);
                    s_keyBindStartTick = GetTickCount64();
                }
                if (store.toggleKey != 0) {
                    s_api.SameLine(0.0f, 8.0f);
                    if (s_api.Button(T("set.key_disable_btn", "禁用快捷键", "Disable Hotkey"), ImVec2{0, 0})) {
                        store.toggleKey = 0;
                        wantSave = true;
                        s_statusMsg = std::string(T("msg.hotkey_set", "快捷键已修改为: ", "Hotkey set to: ")) + "OFF";
                    }
                }
            }

            s_api.Spacing();

            if (s_api.Button(T("set.btn_toggle_float", "打开 / 关闭独立悬浮面板", "Open / Close Floating Panel"), ImVec2{0, 0})) {
                ToggleFloatingWindow();
            }
            s_api.SameLine(0.0f, 12.0f);
            if (s_api.Button(T("set.btn_save", "保存全部配置 (INI + JSON)", "Save All (INI + JSON)"), ImVec2{0, 0})) {
                wantSave = true;
                s_statusMsg = T("msg.saved", "配置已保存！", "Configuration saved!");
            }
            s_api.SameLine(0.0f, 12.0f);
            if (s_api.Button(T("set.btn_reload", "重新加载配置", "Reload Config"), ImVec2{0, 0})) {
                wantReload = true;
                s_statusMsg = T("msg.reloaded", "已重新加载配置！", "Configuration reloaded!");
            }

            if (!s_statusMsg.empty()) {
                s_api.Spacing();
                s_api.TextColored(ImVec4{0.4f, 1.0f, 0.55f, 1.0f}, "%s", s_statusMsg.c_str());
            }
        }

        if (wantSave) store.Save();
        if (wantReload) store.Load();
    }

    static void __stdcall RenderStockingsPage()
    {
        if (!s_api.ready) return;
        s_lastRenderTick.store(GetTickCount64());
        RenderStockingsBody(false);
    }

    bool Register()
    {
        HMODULE hSMF = GetModuleHandleA("SKSEMenuFramework.dll");
        if (!hSMF) {
            ConfigStore::Get().Log("SKSEMenuFramework.dll not loaded; fallback to standalone overlay.");
            return false;
        }

        auto load = [&](auto& fn, const char* name) -> bool {
            fn = reinterpret_cast<std::decay_t<decltype(fn)>>(GetProcAddress(hSMF, name));
            if (!fn) {
                ConfigStore::Get().Log("SMF missing export: %s", name);
                return false;
            }
            return true;
        };

        bool ok = true;
        ok &= load(s_api.AddSectionItem,    "AddSectionItem");
        ok &= load(s_api.AddWindow,         "AddWindow");
        ok &= load(s_api.Begin,             "igBegin");
        ok &= load(s_api.End,               "igEnd");
        ok &= load(s_api.SetNextWindowSize, "igSetNextWindowSize");
        ok &= load(s_api.SetNextWindowPos,  "igSetNextWindowPos");
        ok &= load(s_api.BeginChild,        "igBeginChild_Str");
        ok &= load(s_api.EndChild,          "igEndChild");
        ok &= load(s_api.Text,              "igText");
        ok &= load(s_api.TextColored,       "igTextColored");
        ok &= load(s_api.TextDisabled,      "igTextDisabled");
        ok &= load(s_api.Checkbox,          "igCheckbox");
        ok &= load(s_api.Button,            "igButton");
        ok &= load(s_api.SmallButton,       "igSmallButton");
        ok &= load(s_api.SliderFloat,       "igSliderFloat");
        ok &= load(s_api.SameLine,          "igSameLine");
        ok &= load(s_api.Separator,         "igSeparator");
        ok &= load(s_api.Spacing,           "igSpacing");
        ok &= load(s_api.BeginCombo,        "igBeginCombo");
        ok &= load(s_api.EndCombo,          "igEndCombo");
        ok &= load(s_api.Selectable,        "igSelectable_Bool");
        ok &= load(s_api.CollapsingHeader,  "igCollapsingHeader_TreeNodeFlags");
        ok &= load(s_api.IsItemHovered,     "igIsItemHovered");
        ok &= load(s_api.IsItemClicked,     "igIsItemClicked");
        ok &= load(s_api.BeginTooltip,      "igBeginTooltip");
        ok &= load(s_api.EndTooltip,        "igEndTooltip");
        ok &= load(s_api.PushID,            "igPushID_Int");
        ok &= load(s_api.PopID,             "igPopID");
        s_api.RenameSection         = reinterpret_cast<FnRenameSection>(GetProcAddress(hSMF, "RenameSection"));
        s_api.InputTextWithHint     = reinterpret_cast<FnInputTextWithHint>(GetProcAddress(hSMF, "igInputTextWithHint"));
        s_api.OpenPopup             = reinterpret_cast<FnOpenPopupStr>(GetProcAddress(hSMF, "igOpenPopup_Str"));
        s_api.BeginPopup            = reinterpret_cast<FnBeginPopup>(GetProcAddress(hSMF, "igBeginPopup"));
        s_api.EndPopup              = reinterpret_cast<FnEndPopup>(GetProcAddress(hSMF, "igEndPopup"));
        s_api.GetContentRegionAvail = reinterpret_cast<FnGetContentRegionAvail>(GetProcAddress(hSMF, "igGetContentRegionAvail"));
        s_api.SetNextItemWidth      = reinterpret_cast<FnSetNextItemWidth>(GetProcAddress(hSMF, "igSetNextItemWidth"));
        s_api.ColorEdit3            = reinterpret_cast<FnColorEdit3>(GetProcAddress(hSMF, "igColorEdit3"));
        s_api.SetWindowFocusNil     = reinterpret_cast<FnSetWindowFocusNil>(GetProcAddress(hSMF, "igSetWindowFocus_Nil"));
        s_api.SetNextWantCaptureKbd = reinterpret_cast<FnSetNextWantCaptureKbd>(GetProcAddress(hSMF, "igSetNextFrameWantCaptureKeyboard"));

        if (!ok) {
            ConfigStore::Get().Log("SMF API incomplete; fallback to standalone overlay.");
            return false;
        }

        s_api.ready = true;
        s_floatingWin = s_api.AddWindow(&RenderFloatingWindow);
        {
            std::string sec  = T("smf.section", "丝袜油光着色器", "StockingOil Shader");
            std::string pSet = sec + "/" + T("smf.page_settings", "设置与快捷键", "Settings & Hotkey");
            std::string pTun = sec + "/" + T("smf.page_tuning", "丝袜部件与调参", "Garments & Tuning");
            s_registeredSection = sec;
            s_api.AddSectionItem(pSet.c_str(), &RenderSettingsPage);
            s_api.AddSectionItem(pTun.c_str(), &RenderStockingsPage);
        }
        ConfigStore::Get().Log("Registered StockingOil SMF sections AND native floating window (lang=%s, win=%p)!",
            ConfigStore::Get().language.c_str(), s_floatingWin);
        return true;
    }
}
