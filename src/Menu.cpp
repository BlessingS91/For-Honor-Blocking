#include "Menu.h"

#include <SKSE/SKSE.h>
#include <SKSEMenuFramework.h>
#include <algorithm>
#include <cmath>

#include "AttackCancel.h"
#include "AttackTrackingMode.h"
#include "Blocking.h"
#include "InputTracking.h"
#include "Prisma.h"
#include "Settings.h"

namespace BlockKey {
    void RenderBlockingSettings();
    void RenderAttackCancelBindings();
    bool HasUnsavedInputChanges();
    bool HasInputBindingConflict();
    bool SaveInputBindings();
    void DiscardInputBindings();
}

namespace PowerAttackKey {
    void RenderInputSettings();
    bool HasUnsavedInputChanges();
    bool SaveInputBindings();
    void DiscardInputBindings();
}

namespace {
    namespace ui = ImGuiMCP;

    constexpr auto kSection = "For Honor Blocking";
    constexpr auto kCombatPage = "Combat Settings";
    constexpr auto kInputsPage = "Input Bindings";
    constexpr auto kDirectionalPage = "Directional Controls";
    constexpr auto kPlayerUIPage = "Player UI";
    constexpr auto kNpcUIPage = "NPC UI";

    void SectionTitle(const char* title, const char* description) {
        ui::Text("%s", title);
        ui::SameLine();
        ui::TextDisabled("(?)");
        if (ui::IsItemHovered()) {
            ui::SetTooltip("%s", description);
        }
    }

    void RenderSaveSettingsButton(int& status) {
        if (ui::Button("Save Settings")) {
            status = Settings::Save() ? 1 : -1;
        }
    }

    void RenderSaveStatus(int status) {
        if (status == 1) {
            ui::Text("Last manual save: successful.");
        } else if (status == -1) {
            ui::TextWrapped("Settings could not be fully saved. Check the SKSE log for [FHB INI] errors.");
        }
    }

    void RenderCombatSettings() {
        static int saveStatus = 0;
        SectionTitle("Blocking and Directional Combat",
                     "Configure directional blocking, damage reduction and stamina consumption.\n\n"
                     "Match your guard to the incoming attack to receive additional damage and stamina reduction.\n"
                     "Power attacks consume twice the base block stamina cost.\n"
                     "Drag a slider or type a value in its adjacent input box.");
        Blocking::RenderSettings();

        ui::Separator();
        SectionTitle("Power Attack Feinting",
                     "Configure the ability to cancel power attacks during their startup.\n\n"
                     "Adjust the cancel window and stamina cost.");
        AttackCancel::RenderSettings();

        ui::Separator();
        SectionTitle("Debug", "Enable diagnostic logging for troubleshooting. Leave disabled during normal gameplay.");
        if (ui::Checkbox("Debug Logging", &Settings::debugLogging)) {
            Settings::Save();
        }

        ui::Separator();
        SectionTitle("Settings",
                     "Settings are saved automatically when changed. Save Settings also writes the current INI-backed "
                     "settings immediately. "
                     "Reset to Defaults restores the global settings and saves them.");
        RenderSaveSettingsButton(saveStatus);
        ui::SameLine();
        if (ui::Button("Reset to Defaults")) {
            Settings::ResetToDefaults();
            saveStatus = Settings::Save() ? 1 : -1;
            Prisma::ApplyUISettings();
        }
        RenderSaveStatus(saveStatus);
    }

    void RenderInputs() {
        static bool lastSaveFailed = false;

        SectionTitle("Block",
                     "Configure the dedicated blocking input.\n\n"
                     "You can attack while holding Block and automatically return to your blocking stance without "
                     "releasing it.");
        BlockKey::RenderBlockingSettings();

        ui::Separator();
        SectionTitle("Power Attacks",
                     "Configure the dedicated power attack input for keyboard/mouse or controller.\n\n"
                     "Keyboard modifiers are optional.\n"
                     "Use these bindings instead of an external One Click Power Attack mod.");
        PowerAttackKey::RenderInputSettings();

        ui::Separator();
        SectionTitle("Power Attack Feinting",
                     "Configure a dedicated button for canceling power attacks without pressing Block.\n\n"
                     "Feinting is only available during the configured cancel window.");
        BlockKey::RenderAttackCancelBindings();

        ui::Separator();
        SectionTitle("Input Changes", "Save Input Bindings applies pending changes. Discard Changes restores the last saved bindings.");
        const bool blockChanges = BlockKey::HasUnsavedInputChanges();
        const bool powerChanges = PowerAttackKey::HasUnsavedInputChanges();
        const bool conflict = BlockKey::HasInputBindingConflict();

        if (conflict) {
            ui::TextWrapped("Block and Attack Cancel cannot share a key on the same device.");
        } else if (blockChanges || powerChanges) {
            ui::Text("Unsaved changes");
        }

        if (lastSaveFailed) {
            ui::TextWrapped("Some bindings could not be saved. Check the SKSE log.");
        }

        if (ui::Button("Save Input Bindings")) {
            if (conflict) {
                lastSaveFailed = false;
            } else {
                const bool blockSaved = !blockChanges || BlockKey::SaveInputBindings();
                const bool powerSaved = !powerChanges || PowerAttackKey::SaveInputBindings();
                lastSaveFailed = !(blockSaved && powerSaved);
            }
        }

        ui::SameLine();
        if (ui::Button("Discard Changes")) {
            BlockKey::DiscardInputBindings();
            PowerAttackKey::DiscardInputBindings();
            lastSaveFailed = false;
        }
    }

    void RenderDirectionalControls() {
        static int saveStatus = 0;
        SectionTitle("Directional Input",
                     "Configure how input determines your attack and blocking direction.\n\n"
                     "Sensitivity determines how responsive direction changes are.\n"
                     "Deadzones prevent small or unintended inputs from changing direction.\n"
                     "Drag a slider or enter a value in its adjacent numeric box.");
        ui::Separator();
        InputTrackingTuning::RenderSettings();

        ui::Separator();
        SectionTitle("Attack Direction Tracking",
                     "Configure how incoming attack directions are classified for players and NPCs. "
                     "These settings do not affect mouse or controller guard input.");
        bool useWeaponTip = AttackTrackingMode::useWeaponTip.load(std::memory_order_relaxed);
        float heightOffset = AttackTrackingMode::topHeadHeightOffset.load(std::memory_order_relaxed);
        float centerHalfWidth = AttackTrackingMode::topCenterHalfWidth.load(std::memory_order_relaxed);

        bool changed = FHBMenu::Checkbox("Use Weapon Tip Tracking", &useWeaponTip,
                                         "Enabled: track the weapon tip. Disabled: track the attacking hand. "
                                         "If a valid weapon tip is unavailable, hand tracking is used instead.");
        changed |= FHBMenu::SliderFloat("Top Head Height Offset", &heightOffset, -100.0f, 100.0f,
                                       "Required height above the defender's head, in game units. "
                                       "Higher values make Top attacks harder to qualify. "
                                       "Negative values allow attacks below head height.");
        changed |= FHBMenu::SliderFloat("Top Center Half Width", &centerHalfWidth, 0.0f, 100.0f,
                                       "Maximum horizontal distance from the defender's chest centerline, "
                                       "in game units. A wider band allows more overhead attacks to count as Top. "
                                       "Both the height and center-width conditions must be satisfied.");
        if (changed) {
            AttackTrackingMode::useWeaponTip.store(useWeaponTip, std::memory_order_relaxed);
            AttackTrackingMode::topHeadHeightOffset.store(heightOffset, std::memory_order_relaxed);
            AttackTrackingMode::topCenterHalfWidth.store(centerHalfWidth, std::memory_order_relaxed);
            saveStatus = Settings::Save() ? 1 : -1;
        }

        ui::Separator();
        RenderSaveSettingsButton(saveStatus);
        RenderSaveStatus(saveStatus);
    }
}

namespace Menu {
    void Install() {
        if (!SKSEMenuFramework::IsInstalled()) {
            SKSE::log::info("[menu] SKSE Menu Framework not loaded, settings page unavailable");
            return;
        }

        SKSEMenuFramework::SetSection(kSection);
        SKSEMenuFramework::AddSectionItem(kCombatPage, RenderCombatSettings);
        SKSEMenuFramework::AddSectionItem(kInputsPage, RenderInputs);
        SKSEMenuFramework::AddSectionItem(kDirectionalPage, RenderDirectionalControls);
        // Prisma owns the section titles and help markers for both HUD pages.
        SKSEMenuFramework::AddSectionItem(kPlayerUIPage, Prisma::RenderPlayerSettings);
        SKSEMenuFramework::AddSectionItem(kNpcUIPage, Prisma::RenderNPCSettings);

        SKSE::log::info("[menu] registered {}/{}", kSection, kCombatPage);
        SKSE::log::info("[menu] registered {}/{}", kSection, kInputsPage);
        SKSE::log::info("[menu] registered {}/{}", kSection, kDirectionalPage);
        SKSE::log::info("[menu] registered {}/{}", kSection, kPlayerUIPage);
        SKSE::log::info("[menu] registered {}/{}", kSection, kNpcUIPage);
    }
}

namespace FHBMenu {
    namespace ui = ImGuiMCP;

    void Help(const char* description) {
        ui::SameLine();
        ui::TextDisabled("(?)");
        if (ui::IsItemHovered()) {
            ui::SetTooltip("%s", description);
        }
    }

    static void BeginNumericRow(const char* label, const char* description, float& inputWidth) {
        ui::PushID(label);
        ui::TextUnformatted(label);
        Help(description);
        const float available = std::max(4.0f, ui::GetContentRegionAvail().x - ui::GetStyle()->ItemSpacing.x);
        inputWidth = std::min(100.0f, available * 0.35f);
        ui::SetNextItemWidth(available - inputWidth);
    }

    bool SliderFloat(const char* label, float* value, float minimum, float maximum,
                            const char* description) {
        float inputWidth = 0.0f;
        BeginNumericRow(label, description, inputWidth);
        float next = *value;
        bool changed = ui::SliderFloat("##slider", &next, minimum, maximum, "%.1f",
                                       ui::ImGuiSliderFlags_AlwaysClamp);
        ui::SameLine();
        ui::SetNextItemWidth(inputWidth);
        changed |= ui::InputFloat("##value", &next, 0.0f, 0.0f, "%.1f");
        ui::PopID();
        if (!changed || !std::isfinite(next)) return false;
        next = std::clamp(std::round(next * 10.0f) / 10.0f, minimum, maximum);
        if (next == *value) return false;
        *value = next;
        return true;
    }

    bool SliderInt(const char* label, int* value, int minimum, int maximum,
                          const char* description) {
        float inputWidth = 0.0f;
        BeginNumericRow(label, description, inputWidth);
        int next = *value;
        bool changed = ui::SliderInt("##slider", &next, minimum, maximum, "%d",
                                     ui::ImGuiSliderFlags_AlwaysClamp);
        ui::SameLine();
        ui::SetNextItemWidth(inputWidth);
        changed |= ui::InputInt("##value", &next, 0, 0);
        ui::PopID();
        if (!changed) return false;
        next = std::clamp(next, minimum, maximum);
        if (next == *value) return false;
        *value = next;
        return true;
    }

    bool Checkbox(const char* label, bool* value, const char* description) {
        const bool changed = ui::Checkbox(label, value);
        Help(description);
        return changed;
    }
}
