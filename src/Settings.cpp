#include "Settings.h"

#include <Windows.h>
#include <filesystem>
#include <system_error>
#include <vector>
#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include "NPCDirectionalBlock.h"

#include <string>

#include <array>

#include <algorithm>

#include <cmath>

#include <cstdio>

#include "AttackCancel.h"

#include "AttackTrackingMode.h"

#include "InputTracking.h"

#include "logger.h"

namespace Settings {

    namespace {
        bool saveSucceeded = true;

        void ReportError(const char* section, const char* key, DWORD error) {
            saveSucceeded = false;
            // Persistence errors must be visible even when runtime debug logging is off.
            if (auto log = spdlog::default_logger()) {
                auto diagnostics = log->clone("FHB INI");
                diagnostics->set_level(spdlog::level::err);
                diagnostics->error("[FHB INI] Write/path failure [{}] {} (Win32 error {})", section, key, error);
                diagnostics->flush();
            }
        }

        const std::wstring& IniPath() {
            static const std::wstring path = []() -> std::wstring {
                std::vector<wchar_t> buffer(32768);
                const DWORD size = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
                if (!size || size >= buffer.size()) {
                    ReportError("INI", "GetModuleFileNameW", size ? ERROR_INSUFFICIENT_BUFFER : GetLastError());
                    return {};
                }
                return (std::filesystem::path(std::wstring(buffer.data(), size)).parent_path() /
                        L"Data" / L"SKSE" / L"Plugins" / L"ForHonorBlocking.ini").wstring();
            }();
            return path;
        }

        std::wstring Wide(const char* text) {
            if (!text || !*text) return {};
            const int count = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
            if (count <= 0) return {};
            std::wstring result(static_cast<std::size_t>(count), L'\0');
            if (!MultiByteToWideChar(CP_ACP, 0, text, -1, result.data(), count)) return {};
            result.resize(static_cast<std::size_t>(count - 1));
            return result;
        }

    } // namespace

    std::uint32_t ReadIniString(const char* section, const char* key, const char* fallback,
                            char* buffer, std::uint32_t capacity) {
        if (!buffer || !capacity) return 0;
        const auto wSection = Wide(section);
        const auto wKey = Wide(key);
        const auto wFallback = Wide(fallback);
        std::vector<wchar_t> wideBuffer(capacity, L'\0');
        std::wstring value = wFallback;
        if (!IniPath().empty()) {
            GetPrivateProfileStringW(wSection.c_str(), wKey.c_str(), wFallback.c_str(),
                                    wideBuffer.data(), capacity, IniPath().c_str());
            value = wideBuffer.data();
        }
        // Keep the legacy narrow-string format for existing callers/Editor IDs.
        while (!value.empty()) {
            const int bytes = WideCharToMultiByte(CP_ACP, 0, value.c_str(), -1, nullptr, 0, nullptr, nullptr);
            if (bytes > 0 && static_cast<DWORD>(bytes) <= capacity) {
                if (WideCharToMultiByte(CP_ACP, 0, value.c_str(), -1, buffer,
                                       static_cast<int>(capacity), nullptr, nullptr)) {
                    return static_cast<DWORD>(bytes - 1);
                }
            }
            value.pop_back();
        }
        buffer[0] = '\0';
        return 0;
    }

    std::uint32_t ReadIniInt(const char* section, const char* key, int fallback) {
        if (IniPath().empty()) return static_cast<UINT>(fallback);
        const auto wSection = Wide(section);
        const auto wKey = Wide(key);
        return GetPrivateProfileIntW(wSection.c_str(), wKey.c_str(), fallback, IniPath().c_str());
    }

    bool WriteIniValue(const char* section, const char* key, const char* value) {
        if (IniPath().empty()) {
            saveSucceeded = false;
            return false;
        }
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(IniPath()).parent_path(), ec);
        if (ec) {
            ReportError(section, key, static_cast<DWORD>(ec.value()));
            return false;
        }
        const auto wSection = Wide(section);
        const auto wKey = Wide(key);
        const auto wValue = Wide(value);
        SetLastError(ERROR_SUCCESS);
        if (!WritePrivateProfileStringW(wSection.c_str(), wKey.c_str(), wValue.c_str(), IniPath().c_str())) {
            ReportError(section, key, GetLastError());
            return false;
        }
        return true;
    }


    // ============================================================================

    // BLOCKING SETTINGS - RUNTIME VALUES

    // Persistent values are loaded from the [Blocking] section.

    // ============================================================================

    float blockSkillLevel = 0.0f;

    bool hasEmpoweredBlock = false;

    bool empoweredBlockRequired = false;
    bool directionalAttacksEnabled = true;

    float baseBlockDamageReduction = 25.0f;

    float failedBlockDamageBonus = 25.0f;

    float lightBlockTimeSlowMagnitude = 0.0f;

    float heavyBlockTimeSlowMagnitude = 0.0f;

    float lightAttackReductionPerLevel = 1.0f;

    float powerAttackReductionPerLevel = 0.35f;

    float lightAttackerStagger = 25.0f;

    float lightDefenderStagger = 25.0f;

    float powerAttackerStagger = 0.0f;

    float powerDefenderStagger = 0.0f;

    // Block stamina cost for each attacking weapon type.

    float staminaOneHandSword = 10.0f;

    float staminaDagger = 6.0f;

    float staminaOneHandAxe = 11.0f;

    float staminaMace = 12.0f;

    float staminaTwoHandSword = 16.0f;

    float staminaTwoHandAxe = 18.0f;

    float staminaBow = 6.0f;

    float staminaCrossbow = 8.0f;

    float staminaStaff = 4.0f;

    float staminaUnarmed = 5.0f;

    float staminaOther = 10.0f;

    // Blocking-related identifiers and diagnostics.

    std::string superiorBlockPerk;

    bool debugLogging = false;

    // ========================================================================

    // HUD CONFIGURATION (shared geometry, independent Player/NPC values)

    // ========================================================================

    PlayerUISettings PlayerUI{};

    NPCUISettings NPCUI{};

    namespace {

        // ============================================================================

        // INI SECTIONS AND FILE LOCATION

        // Both modules share ForHonorBlocking.ini but use different sections.

        // ============================================================================

        constexpr const char* kSection = "Blocking";

        constexpr const char* kInputTrackingSection = "InputTracking";

        constexpr const char* kAttackCancelSection = "AttackCancel";



        // ============================================================================

        // INI READ HELPERS

        // Reads existing values without changing previous fallback behavior.

        // ============================================================================

        float GetFloatInSection(const char* section, const char* key, float defaultValue) {

            char buffer[64]{};

            ReadIniString(section, key, "", buffer, sizeof(buffer));

            if (buffer[0] == '\0') {

                return defaultValue;

            }

            try {

                return std::stof(buffer);

            } catch (...) {

                return defaultValue;

            }

        }

        float GetFloat(const char* key, float defaultValue) {

            return GetFloatInSection(kSection, key, defaultValue);

        }

        int GetInputTrackingInt(const char* key, int defaultValue) {

            return static_cast<int>(ReadIniInt(kInputTrackingSection, key, defaultValue));

        }

        // ============================================================================

        // INI WRITE HELPERS

        // Writes updated values to the matching INI section.

        // ============================================================================

        void WriteFloatInSection(const char* section, const char* key, float value) {

            const std::string valueString = std::to_string(value);

            WriteIniValue(section, key, valueString.c_str());

        }

        void WriteFloat(const char* key, float value) {

            WriteFloatInSection(kSection, key, value);

        }

        void WriteInputTrackingInt(const char* key, int value) {

            const std::string valueString = std::to_string(value);

            WriteIniValue(kInputTrackingSection, key, valueString.c_str());

        }

        std::string GetString(const char* key, const char* defaultValue) {

            char buffer[256]{};

            ReadIniString(kSection, key, defaultValue, buffer, sizeof(buffer));

            return buffer;

        }

        void WriteString(const char* key, const std::string& value) {

            WriteIniValue(kSection, key, value.c_str());

        }

    }

    // ============================================================================

    // HUD INI HELPERS - PlayerHUD and NPCHUD are separate INI sections.

    // Existing [Blocking] and [InputTracking] sections remain unchanged.

    // ============================================================================

    namespace {

        int ReadHudInt(const char* section, const char* name, int fallback) {

            return static_cast<int>(ReadIniInt(section, name, fallback));

        }

        bool ReadHudBool(const char* section, const char* name, bool fallback) {

            return ReadHudInt(section, name, fallback ? 1 : 0) != 0;

        }

        std::string ReadHudString(const char* section, const char* name, const std::string& fallback) {

            char data[512]{};

            ReadIniString(section, name, fallback.c_str(), data, sizeof(data));

            return data;

        }

        void WriteHudInt(const char* section, const char* name, int value) {

            const auto data = std::to_string(value);

            WriteIniValue(section, name, data.c_str());

        }

        void WriteHudBool(const char* section, const char* name, bool value) {

            WriteHudInt(section, name, value ? 1 : 0);

        }

        void WriteHudString(const char* section, const char* name, const std::string& value) {

            WriteIniValue(section, name, value.c_str());

        }

        std::array<float, 4> ReadHudColor(const char* section, const char* name, std::array<float, 4> fallback) {

            const auto value = ReadHudString(section, name, "");

            if (value.empty()) return fallback;

            float channels[4]{};

            if (std::sscanf(value.c_str(), "%f,%f,%f,%f", &channels[0], &channels[1], &channels[2], &channels[3]) != 4)

                return fallback;

            for (int i = 0; i < 4; ++i) {

                if (!std::isfinite(channels[i])) return fallback;

                fallback[i] = std::clamp(channels[i], 0.0f, 1.0f);

            }

            return fallback;

        }

        void WriteHudColor(const char* section, const char* name, const std::array<float, 4>& color) {

            const auto value = std::to_string(color[0]) + "," + std::to_string(color[1]) + "," +

                               std::to_string(color[2]) + "," + std::to_string(color[3]);

            WriteHudString(section, name, value);

        }

        void LoadHudPlayer() {

            constexpr auto section = "PlayerHUD";

            auto& s = PlayerUI;

            s.enabled = ReadHudBool(section, "enabled", s.enabled);

            s.editMode = ReadHudBool(section, "editMode", s.editMode);

            s.showOnlyWhileBlocking = ReadHudBool(section, "showOnlyWhileBlocking", s.showOnlyWhileBlocking);

            s.requireTDMTargetLock = ReadHudBool(section, "requireTDMTargetLock", s.requireTDMTargetLock);
            s.unlockTDMOnBlockRelease = ReadHudBool(section, "unlockTDMOnBlockRelease", s.unlockTDMOnBlockRelease);

            s.showCenter = ReadHudBool(section, "showCenter", s.showCenter);

            s.moveCenterWithDirection = ReadHudBool(section, "moveCenterWithDirection", s.moveCenterWithDirection);

            s.centerInThirdPerson = ReadHudBool(section, "centerInThirdPerson", s.centerInThirdPerson);

            s.scaleWithResolution = ReadHudBool(section, "scaleWithResolution", s.scaleWithResolution);

            s.positionXPercent = ReadHudInt(section, "positionXPercent", s.positionXPercent);

            s.positionYPercent = ReadHudInt(section, "positionYPercent", s.positionYPercent);

            s.attachOffsetXPixels = ReadHudInt(section, "attachOffsetXPixels", s.attachOffsetXPixels);

            s.attachOffsetYPixels = ReadHudInt(section, "attachOffsetYPixels", s.attachOffsetYPixels);

            s.scalePercent = ReadHudInt(section, "scalePercent", s.scalePercent);

            s.diameterPixels = ReadHudInt(section, "diameterPixels", s.diameterPixels);

            s.centerPieceSizePercent = ReadHudInt(section, "centerPieceSizePercent", s.centerPieceSizePercent);

            s.rotationDegrees = ReadHudInt(section, "rotationDegrees", s.rotationDegrees);

            s.opacityPercent = std::clamp(ReadHudInt(section, "opacityPercent", s.opacityPercent), 0, 100);

            s.activeOpacityPercent = std::clamp(ReadHudInt(section, "activeOpacityPercent", s.activeOpacityPercent), 0, 100);

            s.centerMovementPixels = ReadHudInt(section, "centerMovementPixels", s.centerMovementPixels);

            s.centerMovementDurationMs = ReadHudInt(section, "centerMovementDurationMs", s.centerMovementDurationMs);

            s.activeColor = ReadHudColor(section, "activeColor", s.activeColor);

            s.unblockableColor = ReadHudColor(section, "unblockableColor", s.unblockableColor);

            s.inactiveColor = ReadHudColor(section, "inactiveColor", s.inactiveColor);

            s.borderColor = ReadHudColor(section, "borderColor", s.borderColor);

            s.centerColor = ReadHudColor(section, "centerColor", s.centerColor);

            s.centerActiveColor = ReadHudColor(section, "centerActiveColor", s.centerActiveColor);

            s.sharedSegmentImage = ReadHudString(section, "sharedSegmentImage", s.sharedSegmentImage);

            s.centerImage = ReadHudString(section, "centerImage", s.centerImage);

            for (int index = 0; index < 3; ++index) {

                const auto key = "segmentImage" + std::to_string(index + 1);

                s.segmentImages[index] = ReadHudString(section, key.c_str(), s.segmentImages[index]);

            }

        }

        void LoadHudNpc() {

            constexpr auto section = "NPCHUD";

            auto& s = NPCUI;

            s.enabled = ReadHudBool(section, "enabled", s.enabled);

            s.alwaysShowInCombat = ReadHudBool(section, "alwaysShowInCombat", s.alwaysShowInCombat);

            s.scaleWithResolution = ReadHudBool(section, "scaleWithResolution", s.scaleWithResolution);

            s.scaleWithDistance = ReadHudBool(section, "scaleWithDistance", s.scaleWithDistance);

            s.mirrorAttackDirections = ReadHudBool(section, "mirrorAttackDirections", s.mirrorAttackDirections);
            s.topThreshold = GetFloatInSection(section, "topThreshold", s.topThreshold);

            s.showCenter = ReadHudBool(section, "showCenter", s.showCenter);

            s.scalePercent = ReadHudInt(section, "scalePercent", s.scalePercent);

            s.opacityPercent = std::clamp(ReadHudInt(section, "opacityPercent", s.opacityPercent), 0, 100);

            s.activeOpacityPercent = std::clamp(ReadHudInt(section, "activeOpacityPercent", s.activeOpacityPercent), 0, 100);

            s.offsetXPixels = ReadHudInt(section, "offsetXPixels", s.offsetXPixels);

            s.offsetYPixels = ReadHudInt(section, "offsetYPixels", s.offsetYPixels);

            s.rotationDegrees = ReadHudInt(section, "rotationDegrees", s.rotationDegrees);

            s.diameterPixels = ReadHudInt(section, "diameterPixels", s.diameterPixels);

            s.centerPieceSizePercent = ReadHudInt(section, "centerPieceSizePercent", s.centerPieceSizePercent);

            s.activeColor = ReadHudColor(section, "activeColor", s.activeColor);

            s.unblockableColor = ReadHudColor(section, "unblockableColor", s.unblockableColor);

            s.inactiveColor = ReadHudColor(section, "inactiveColor", s.inactiveColor);

            s.borderColor = ReadHudColor(section, "borderColor", s.borderColor);

            s.centerColor = ReadHudColor(section, "centerColor", s.centerColor);

            s.sharedSegmentImage = ReadHudString(section, "sharedSegmentImage", s.sharedSegmentImage);

            s.centerImage = ReadHudString(section, "centerImage", s.centerImage);

            for (int index = 0; index < 3; ++index) {

                const auto key = "segmentImage" + std::to_string(index + 1);

                s.segmentImages[index] = ReadHudString(section, key.c_str(), s.segmentImages[index]);

            }

        }

        void SaveHudPlayer() {

            constexpr auto section = "PlayerHUD";

            const auto& s = PlayerUI;

            WriteHudBool(section, "enabled", s.enabled);

            WriteHudBool(section, "editMode", s.editMode);

            WriteHudBool(section, "showOnlyWhileBlocking", s.showOnlyWhileBlocking);

            WriteHudBool(section, "requireTDMTargetLock", s.requireTDMTargetLock);
            WriteHudBool(section, "unlockTDMOnBlockRelease", s.unlockTDMOnBlockRelease);

            WriteHudBool(section, "showCenter", s.showCenter);

            WriteHudBool(section, "moveCenterWithDirection", s.moveCenterWithDirection);

            WriteHudBool(section, "centerInThirdPerson", s.centerInThirdPerson);

            WriteHudBool(section, "scaleWithResolution", s.scaleWithResolution);

            WriteHudInt(section, "positionXPercent", s.positionXPercent);

            WriteHudInt(section, "positionYPercent", s.positionYPercent);

            WriteHudInt(section, "attachOffsetXPixels", s.attachOffsetXPixels);

            WriteHudInt(section, "attachOffsetYPixels", s.attachOffsetYPixels);

            WriteHudInt(section, "scalePercent", s.scalePercent);

            WriteHudInt(section, "diameterPixels", s.diameterPixels);

            WriteHudInt(section, "centerPieceSizePercent", s.centerPieceSizePercent);

            WriteHudInt(section, "rotationDegrees", s.rotationDegrees);

            WriteHudInt(section, "opacityPercent", s.opacityPercent);

            WriteHudInt(section, "activeOpacityPercent", s.activeOpacityPercent);

            WriteHudInt(section, "centerMovementPixels", s.centerMovementPixels);

            WriteHudInt(section, "centerMovementDurationMs", s.centerMovementDurationMs);

            WriteHudColor(section, "activeColor", s.activeColor);

            WriteHudColor(section, "unblockableColor", s.unblockableColor);

            WriteHudColor(section, "inactiveColor", s.inactiveColor);

            WriteHudColor(section, "borderColor", s.borderColor);

            WriteHudColor(section, "centerColor", s.centerColor);

            WriteHudColor(section, "centerActiveColor", s.centerActiveColor);

            WriteHudString(section, "sharedSegmentImage", s.sharedSegmentImage);

            WriteHudString(section, "centerImage", s.centerImage);

            for (int index = 0; index < 3; ++index) {

                const auto key = "segmentImage" + std::to_string(index + 1);

                WriteHudString(section, key.c_str(), s.segmentImages[index]);

            }

        }

        void SaveHudNpc() {

            constexpr auto section = "NPCHUD";

            const auto& s = NPCUI;

            WriteHudBool(section, "enabled", s.enabled);

            WriteHudBool(section, "alwaysShowInCombat", s.alwaysShowInCombat);

            WriteHudBool(section, "scaleWithResolution", s.scaleWithResolution);

            WriteHudBool(section, "scaleWithDistance", s.scaleWithDistance);

            WriteHudBool(section, "mirrorAttackDirections", s.mirrorAttackDirections);
            WriteFloatInSection(section, "topThreshold", s.topThreshold);

            WriteHudBool(section, "showCenter", s.showCenter);

            WriteHudInt(section, "scalePercent", s.scalePercent);

            WriteHudInt(section, "opacityPercent", s.opacityPercent);

            WriteHudInt(section, "activeOpacityPercent", s.activeOpacityPercent);

            WriteHudInt(section, "offsetXPixels", s.offsetXPixels);

            WriteHudInt(section, "offsetYPixels", s.offsetYPixels);

            WriteHudInt(section, "rotationDegrees", s.rotationDegrees);

            WriteHudInt(section, "diameterPixels", s.diameterPixels);

            WriteHudInt(section, "centerPieceSizePercent", s.centerPieceSizePercent);

            WriteHudColor(section, "activeColor", s.activeColor);

            WriteHudColor(section, "unblockableColor", s.unblockableColor);

            WriteHudColor(section, "inactiveColor", s.inactiveColor);

            WriteHudColor(section, "borderColor", s.borderColor);

            WriteHudColor(section, "centerColor", s.centerColor);

            WriteHudString(section, "sharedSegmentImage", s.sharedSegmentImage);

            WriteHudString(section, "centerImage", s.centerImage);

            for (int index = 0; index < 3; ++index) {

                const auto key = "segmentImage" + std::to_string(index + 1);

                WriteHudString(section, key.c_str(), s.segmentImages[index]);

            }

        }

    }

    // ============================================================================

    // LOAD SETTINGS FROM INI

    // ============================================================================

    namespace {
        template <class Config>
        void LoadCancelExtras(Config& config) {
            if constexpr (requires { config.useWeaponSwingWindow; }) {
                config.useWeaponSwingWindow = ReadHudBool(kAttackCancelSection, "UseWeaponSwingWindow", config.useWeaponSwingWindow);
            }
        }

        template <class Config>
        void SaveCancelExtras(const Config& config) {
            if constexpr (requires { config.useWeaponSwingWindow; }) {
                WriteHudBool(kAttackCancelSection, "UseWeaponSwingWindow", config.useWeaponSwingWindow);
            }
        }

        RE::TESGlobal* DirectionalAttacksGlobal() {
            auto* handler = RE::TESDataHandler::GetSingleton();
            return handler ? handler->LookupForm<RE::TESGlobal>(0x825, "For Honor Blocking.esp") : nullptr;
        }

        void ApplySavedDirectionalAttacks() {
            if (auto* global = DirectionalAttacksGlobal()) {
                global->value = directionalAttacksEnabled ? 1.0f : 0.0f;
            }
        }

        void OnSettingsMessage(SKSE::MessagingInterface::Message* message) {
            if (!message) return;
            if (message->type == SKSE::MessagingInterface::kDataLoaded ||
                message->type == SKSE::MessagingInterface::kPostLoadGame ||
                message->type == SKSE::MessagingInterface::kNewGame) {
                ApplySavedDirectionalAttacks();
            }
        }
    }

    void Load() {
        const auto pathUtf8 = std::filesystem::path(IniPath()).u8string();
        const std::string iniPath(pathUtf8.begin(), pathUtf8.end());
        logger::info("[FHB INI] Loading settings from {}", iniPath);
        directionalAttacksEnabled = ReadHudBool(kSection, "DirectionalAttacksEnabled", true);
        static bool listenerRegistered = false;
        if (!listenerRegistered) {
            if (auto* messaging = SKSE::GetMessagingInterface()) {
                listenerRegistered = messaging->RegisterListener(OnSettingsMessage);
            }
            if (!listenerRegistered) {
                logger::error("[FHB INI] Failed to register directional attacks settings listener");
            }
        }
        ApplySavedDirectionalAttacks();

        // [Blocking] - damage reduction, stagger, and superior block.

        empoweredBlockRequired = GetFloat("EmpoweredBlockRequired", 0.0f) != 0.0f;

        baseBlockDamageReduction = std::clamp(GetFloat("BaseBlockDamageReduction", 25.0f), 0.0f, 100.0f);

        failedBlockDamageBonus = std::clamp(GetFloat("FailedBlockDamageBonus", 25.0f), 0.0f, 100.0f);

        const auto lightSlow = GetFloat("LightBlockTimeSlowMagnitude", 0.0f);

        const auto heavySlow = GetFloat("HeavyBlockTimeSlowMagnitude", 0.0f);

        lightBlockTimeSlowMagnitude = std::isfinite(lightSlow) ? std::clamp(lightSlow, 0.0f, 1.0f) : 0.0f;

        heavyBlockTimeSlowMagnitude = std::isfinite(heavySlow) ? std::clamp(heavySlow, 0.0f, 1.0f) : 0.0f;

        lightAttackReductionPerLevel = GetFloat("LightAttackReductionPerLevel", 1.0f);

        powerAttackReductionPerLevel = GetFloat("PowerAttackReductionPerLevel", 0.35f);

        lightAttackerStagger = GetFloat("LightAttackerStagger", 25.0f);

        lightDefenderStagger = GetFloat("LightDefenderStagger", 25.0f);

        powerAttackerStagger = GetFloat("PowerAttackerStagger", 0.0f);

        powerDefenderStagger = GetFloat("PowerDefenderStagger", 0.0f);

        superiorBlockPerk = GetString("SuperiorBlockPerk", "");

        // [Blocking] - stamina cost by weapon type.

        staminaOneHandSword = GetFloat("StaminaOneHandSword", 10.0f);

        staminaDagger = GetFloat("StaminaDagger", 6.0f);

        staminaOneHandAxe = GetFloat("StaminaOneHandAxe", 10.0f);

        staminaMace = GetFloat("StaminaMace", 12.0f);

        staminaTwoHandSword = GetFloat("StaminaTwoHandSword", 16.0f);

        staminaTwoHandAxe = GetFloat("StaminaTwoHandAxe", 18.0f);

        staminaBow = GetFloat("StaminaBow", 6.0f);

        staminaCrossbow = GetFloat("StaminaCrossbow", 8.0f);

        staminaStaff = GetFloat("StaminaStaff", 4.0f);

        staminaUnarmed = GetFloat("StaminaUnarmed", 2.0f);

        staminaOther = GetFloat("StaminaOther", 10.0f);

        // [Blocking] - diagnostic logging.

        debugLogging = GetFloat("DebugLogging", 0.0f) != 0.0f;

        // [InputTracking] - mouse, right-stick, and directional zones.

        // FHC owns input tracking; its values remain in the existing INI section.

        InputTrackingTuning::Values tuning{};

        tuning.mouseSensitivity = GetFloatInSection(kInputTrackingSection, "MouseSensitivity", tuning.mouseSensitivity);

        tuning.mouseDeadzone = GetFloatInSection(kInputTrackingSection, "MouseDeadzone", tuning.mouseDeadzone);

        tuning.controllerSensitivity = GetFloatInSection(kInputTrackingSection, "ControllerSensitivity", tuning.controllerSensitivity);

        tuning.controllerDeadzone = GetFloatInSection(kInputTrackingSection, "ControllerDeadzone", tuning.controllerDeadzone);

        tuning.controllerSmoothing = GetFloatInSection(kInputTrackingSection, "ControllerSmoothing", tuning.controllerSmoothing);

        tuning.topSectorDegrees = GetInputTrackingInt("TopSectorDegrees", tuning.topSectorDegrees);

        tuning.bottomNeutralAngleDegrees = GetInputTrackingInt("BottomNeutralAngleDegrees", tuning.bottomNeutralAngleDegrees);

        tuning.centerNeutralZonePercent = GetInputTrackingInt("CenterNeutralZonePercent", tuning.centerNeutralZonePercent);

        tuning.directionSwitchDelayMs = GetInputTrackingInt("DirectionSwitchDelayMs", tuning.directionSwitchDelayMs);

        tuning.neutralDecayMs = GetInputTrackingInt("NeutralDecayMs", tuning.neutralDecayMs);

        InputTrackingTuning::Set(tuning);

        // [AttackCancel] - in the same ForHonorBlocking.ini.

        auto& cancel = AttackCancel::GetConfig();

        cancel.enabled = ReadHudBool(kAttackCancelSection, "Enabled", cancel.enabled);
        LoadCancelExtras(cancel);

        cancel.windowMs = std::clamp(

            ReadHudInt(kAttackCancelSection, "WindowMs", cancel.windowMs), 0, 1000);

        const float staminaCost = GetFloatInSection(

            kAttackCancelSection, "StaminaCost", cancel.staminaCost);

        cancel.staminaCost = std::isfinite(staminaCost)

            ? std::clamp(staminaCost, 0.0f, 100.0f)

            : AttackCancel::Config{}.staminaCost;

        // Player/NPC HUD settings are independent.

        LoadHudPlayer();

        LoadHudNpc();
        auto& npcBlockingColor = NPCDirectionalBlock::GetBlockingColor();
        npcBlockingColor = ReadHudColor("NPCDirectionalBlock", "BlockingColor", npcBlockingColor);

        // Player + NPC use the same head-height and horizontal center band.

        // Use fresh keys rather than interpreting the old TopConeDegrees as distance.

        const float savedTopHeadOffset = GetFloat("TopHeadHeightOffset", 0.0f);

        AttackTrackingMode::topHeadHeightOffset.store(

            std::isfinite(savedTopHeadOffset) ? std::clamp(savedTopHeadOffset, -100.0f, 100.0f) : 0.0f,

            std::memory_order_relaxed);

        const float savedTopCenter = GetFloat("TopCenterHalfWidth", 15.0f);

        AttackTrackingMode::topCenterHalfWidth.store(

            std::isfinite(savedTopCenter) ? std::clamp(savedTopCenter, 0.0f, 100.0f) : 15.0f,

            std::memory_order_relaxed);

        // Hand (default) or estimated visual weapon tip. Applies to both

        // player and NPC attack-direction tracking.

        AttackTrackingMode::useWeaponTip.store(

            ReadHudBool(kSection, "UseWeaponTipTracking", false), std::memory_order_relaxed);

        logger::info(

            "SETTINGS LOAD | "

            "EmpoweredBlockRequired={} | "

            "LightAttackReductionPerLevel={} | "

            "PowerAttackReductionPerLevel={} | "

            "LightAttackerStagger={} | "

            "LightDefenderStagger={} | "

            "PowerAttackerStagger={} | "

            "PowerDefenderStagger={} | "

            "DebugLogging={}",

            empoweredBlockRequired, lightAttackReductionPerLevel, powerAttackReductionPerLevel, lightAttackerStagger,

            lightDefenderStagger, powerAttackerStagger, powerDefenderStagger, debugLogging);

    }

    void ApplyRuntimeLogging() {

        if (const auto log = spdlog::default_logger()) {

            log->set_level(debugLogging ? spdlog::level::info : spdlog::level::off);

        }

    }

    // ============================================================================

    // SAVE SETTINGS TO INI

    // Persist the current module values to ForHonorBlocking.ini.

    // ============================================================================

    bool Save() {
        saveSucceeded = true;

        // [Blocking] - damage reduction, stagger, and superior block.

        WriteFloat("EmpoweredBlockRequired", empoweredBlockRequired ? 1.0f : 0.0f);
        WriteHudBool(kSection, "DirectionalAttacksEnabled", directionalAttacksEnabled);
        ApplySavedDirectionalAttacks();

        WriteFloat("BaseBlockDamageReduction", baseBlockDamageReduction);

        WriteFloat("FailedBlockDamageBonus", failedBlockDamageBonus);

        WriteFloat("LightBlockTimeSlowMagnitude", lightBlockTimeSlowMagnitude);

        WriteFloat("HeavyBlockTimeSlowMagnitude", heavyBlockTimeSlowMagnitude);

        WriteFloat("LightAttackReductionPerLevel", lightAttackReductionPerLevel);

        WriteFloat("PowerAttackReductionPerLevel", powerAttackReductionPerLevel);

        WriteFloat("LightAttackerStagger", lightAttackerStagger);

        WriteFloat("LightDefenderStagger", lightDefenderStagger);

        WriteFloat("PowerAttackerStagger", powerAttackerStagger);

        WriteFloat("PowerDefenderStagger", powerDefenderStagger);

        WriteString("SuperiorBlockPerk", superiorBlockPerk);

        // Shared player/NPC Top thresholds (game units).

        WriteFloat("TopHeadHeightOffset", std::clamp(

            AttackTrackingMode::topHeadHeightOffset.load(std::memory_order_relaxed), -100.0f, 100.0f));

        WriteFloat("TopCenterHalfWidth", std::clamp(

            AttackTrackingMode::topCenterHalfWidth.load(std::memory_order_relaxed), 0.0f, 100.0f));

        WriteHudBool(kSection, "UseWeaponTipTracking",

                     AttackTrackingMode::useWeaponTip.load(std::memory_order_relaxed));

        // [Blocking] - stamina cost by weapon type.

        WriteFloat("StaminaOneHandSword", staminaOneHandSword);

        WriteFloat("StaminaDagger", staminaDagger);

        WriteFloat("StaminaOneHandAxe", staminaOneHandAxe);

        WriteFloat("StaminaMace", staminaMace);

        WriteFloat("StaminaTwoHandSword", staminaTwoHandSword);

        WriteFloat("StaminaTwoHandAxe", staminaTwoHandAxe);

        WriteFloat("StaminaBow", staminaBow);

        WriteFloat("StaminaCrossbow", staminaCrossbow);

        WriteFloat("StaminaStaff", staminaStaff);

        WriteFloat("StaminaUnarmed", staminaUnarmed);

        WriteFloat("StaminaOther", staminaOther);

        // [Blocking] - diagnostic logging.

        WriteFloat("DebugLogging", debugLogging ? 1.0f : 0.0f);

        // [InputTracking] - save all controls from the input-tracking module.

        const auto tuning = InputTrackingTuning::Get();

        WriteFloatInSection(kInputTrackingSection, "MouseSensitivity", tuning.mouseSensitivity);

        WriteFloatInSection(kInputTrackingSection, "MouseDeadzone", tuning.mouseDeadzone);

        WriteFloatInSection(kInputTrackingSection, "ControllerSensitivity", tuning.controllerSensitivity);

        WriteFloatInSection(kInputTrackingSection, "ControllerDeadzone", tuning.controllerDeadzone);

        WriteFloatInSection(kInputTrackingSection, "ControllerSmoothing", tuning.controllerSmoothing);

        WriteInputTrackingInt("TopSectorDegrees", tuning.topSectorDegrees);

        WriteInputTrackingInt("BottomNeutralAngleDegrees", tuning.bottomNeutralAngleDegrees);

        WriteInputTrackingInt("CenterNeutralZonePercent", tuning.centerNeutralZonePercent);

        WriteInputTrackingInt("DirectionSwitchDelayMs", tuning.directionSwitchDelayMs);

        WriteInputTrackingInt("NeutralDecayMs", tuning.neutralDecayMs);

        // [AttackCancel] - persist the module's own options.

        const auto& cancel = AttackCancel::GetConfig();

        WriteHudBool(kAttackCancelSection, "Enabled", cancel.enabled);
        SaveCancelExtras(cancel);

        WriteHudInt(kAttackCancelSection, "WindowMs", std::clamp(cancel.windowMs, 0, 1000));

        WriteFloatInSection(kAttackCancelSection, "StaminaCost",

                            std::isfinite(cancel.staminaCost)

                                ? std::clamp(cancel.staminaCost, 0.0f, 100.0f)

                                : AttackCancel::Config{}.staminaCost);

        SaveHudPlayer();

        SaveHudNpc();
        WriteHudColor("NPCDirectionalBlock", "BlockingColor", NPCDirectionalBlock::GetBlockingColor());

        ApplyRuntimeLogging();
        return saveSucceeded;

    }

    // ============================================================================

    // RESTORE DEFAULT SETTINGS

    // Restores in-memory values; the caller decides when to save the INI.

    // ============================================================================

    void ResetToDefaults() {

        // Blocking defaults.

        empoweredBlockRequired = false;
        directionalAttacksEnabled = true;
        ApplySavedDirectionalAttacks();

        baseBlockDamageReduction = 25.0f;

        failedBlockDamageBonus = 25.0f;

        lightBlockTimeSlowMagnitude = 0.0f;

        heavyBlockTimeSlowMagnitude = 0.0f;

        lightAttackReductionPerLevel = 1.0f;

        powerAttackReductionPerLevel = 0.35f;

        lightAttackerStagger = 25.0f;

        lightDefenderStagger = 25.0f;

        powerAttackerStagger = 0.0f;

        powerDefenderStagger = 0.0f;

        superiorBlockPerk.clear();

        // Weapon stamina defaults.

        staminaOneHandSword = 10.0f;

        staminaDagger = 6.0f;

        staminaOneHandAxe = 10.0f;

        staminaMace = 12.0f;

        staminaTwoHandSword = 16.0f;

        staminaTwoHandAxe = 18.0f;

        staminaBow = 6.0f;

        staminaCrossbow = 8.0f;

        staminaStaff = 4.0f;

        staminaUnarmed = 2.0f;

        staminaOther = 10.0f;

        debugLogging = false;

        // Directional input defaults; provided by InputTracking.h.

        InputTrackingTuning::Reset();

        AttackCancel::GetConfig() = AttackCancel::Config{};

        PlayerUI = PlayerUISettings{};

        NPCUI = NPCUISettings{};

        AttackTrackingMode::topHeadHeightOffset.store(0.0f, std::memory_order_relaxed);

        AttackTrackingMode::topCenterHalfWidth.store(15.0f, std::memory_order_relaxed);

        AttackTrackingMode::useWeaponTip.store(false, std::memory_order_relaxed);

    }

}
