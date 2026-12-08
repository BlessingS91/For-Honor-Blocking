#include "Prisma.h"
#include <SKSEMenuFramework.h>
#include "Menu.h"
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "PowerAttackKey.h"
#include "NPCDirectionalBlock.h"
#include "PrismaUI_API.h"
#include "Settings.h"
#include "logger.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"

namespace
{
    PRISMA_UI_API::IVPrismaUI1* prismaUI = nullptr;
    PrismaView view = 0;
    bool domReady = false;
    // Committed player graph direction: 0 neutral, 1 top, 2 right, 3 left.
    int currentDirection = 0;
    int currentAttackDirection = 0;
    bool currentAllBlock = false;
    bool currentBlocking = false;
    bool currentUnblockable = false;
    bool currentParrySuccess = false;
    bool currentParrying = false;  // ParryActiveFHB or ParryWindowFHB
    bool runtimeEligible = false;
    bool runtimePreviewEligible = false;
    bool runtimeAttached = false;
    float runtimeXPercent = 50.0f;
    float runtimeYPercent = 50.0f;
    float runtimeResolutionScale = 1.0f;
    std::vector<AttackWarningVisual> attackWarnings;
    // Skyrim menu notifications are needed because paused menus can stop actor updates.
    std::unordered_set<std::string> openMenus;
    void SyncVisibility();
    void RegisterMenuVisibilitySink();

    bool IsFrameworkMenuOpen() {
        return SKSEMenuFramework::IsInstalled() &&
               SKSEMenuFramework::IsAnyBlockingWindowOpened();
    }

    bool IsPlayerMenuPreviewActive() {
        if (!Settings::PlayerUI.enabled || !Settings::PlayerUI.editMode || !IsFrameworkMenuOpen()) {
            return false;
        }
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* ui = RE::UI::GetSingleton();
        // A framework window may pause the game. Allow preview in that case,
        // but not over native inventory, dialogue or other application menus.
        if (!player || !player->Get3D(false) || !ui || ui->IsApplicationMenuOpen() ||
            ui->IsItemMenuOpen() || ui->IsModalMenuOpen() ||
            ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME)) {
            return false;
        }
        const auto* values = player->AsActorValueOwner();
        const float health = values ? values->GetActorValue(RE::ActorValue::kHealth) : 0.0f;
        return std::isfinite(health) && health > 0.0f;
    }

    bool IsViewValid() { return prismaUI && view && prismaUI->IsValid(view); }

    void WriteColor(rapidjson::Writer<rapidjson::StringBuffer>& writer, const std::array<float, 4>& color)
    {
        writer.StartArray();
        for (const float component : color)
        {
            writer.Double(component);
        }
        writer.EndArray();
    }
    // Player attack color is independent of PlayerUI.activeColor (the blocking color).
    // Persist these visual options through the shared Settings INI API.
    constexpr char kPlayerColorIniSection[] = "PlayerUI";
    constexpr char kPlayerAttackColorKey[] = "AttackColor";
    constexpr char kPlayerAttackIndicatorKey[] = "ShowAttackIndicator";
    constexpr std::array<float, 4> kDefaultPlayerAttackColor{0.95f, 0.72f, 0.22f, 1.0f};

    std::array<float, 4> LoadPlayerAttackColor() {
        char buffer[128]{};
        Settings::ReadIniString(kPlayerColorIniSection, kPlayerAttackColorKey, "", buffer, sizeof(buffer));
        float rgba[4]{};
        if (std::sscanf(buffer, "%f,%f,%f,%f", &rgba[0], &rgba[1], &rgba[2], &rgba[3]) != 4) {
            return kDefaultPlayerAttackColor;
        }
        std::array<float, 4> color{};
        for (std::size_t i = 0; i < color.size(); ++i) {
            if (!std::isfinite(rgba[i])) return kDefaultPlayerAttackColor;
            color[i] = std::clamp(rgba[i], 0.0f, 1.0f);
        }
        return color;
    }

    std::array<float, 4>& PlayerAttackColor() {
        static auto color = LoadPlayerAttackColor();
        return color;
    }

    bool SavePlayerAttackColor() {
        const auto& color = PlayerAttackColor();
        char buffer[128]{};
        std::snprintf(buffer, sizeof(buffer), "%.6f,%.6f,%.6f,%.6f", color[0], color[1], color[2], color[3]);
        return Settings::WriteIniValue(kPlayerColorIniSection, kPlayerAttackColorKey, buffer);
    }

    void ResetPlayerAttackColor() {
        PlayerAttackColor() = kDefaultPlayerAttackColor;
    }

    // Separate persisted RGBA for each HUD's blocking outline. Existing INIs
    // without this key start with the corresponding configured blocking color.
    constexpr char kBlockingOutlineColorKey[] = "BlockingOutlineColor";
    constexpr char kNPCColorIniSection[] = "NPCUI";

    std::array<float, 4> LoadBlockingOutlineColor(const char* section,
                                                   const std::array<float, 4>& fallback) {
        char buffer[128]{};
        Settings::ReadIniString(section, kBlockingOutlineColorKey, "", buffer, sizeof(buffer));
        std::array<float, 4> color{};
        if (std::sscanf(buffer, "%f,%f,%f,%f", &color[0], &color[1], &color[2], &color[3]) != 4) {
            return fallback;
        }
        for (auto& component : color) {
            if (!std::isfinite(component)) return fallback;
            component = std::clamp(component, 0.0f, 1.0f);
        }
        return color;
    }

    std::array<float, 4>& PlayerBlockingOutlineColor() {
        static auto color = LoadBlockingOutlineColor(kPlayerColorIniSection, Settings::PlayerUI.activeColor);
        return color;
    }

    std::array<float, 4>& NPCBlockingOutlineColor() {
        static auto color = LoadBlockingOutlineColor(kNPCColorIniSection, NPCDirectionalBlock::GetBlockingColor());
        return color;
    }

    bool SaveBlockingOutlineColor(const char* section, const std::array<float, 4>& color) {
        char buffer[128]{};
        std::snprintf(buffer, sizeof(buffer), "%.6f,%.6f,%.6f,%.6f", color[0], color[1], color[2], color[3]);
        const bool saved = Settings::WriteIniValue(section, kBlockingOutlineColorKey, buffer);
        if (!saved) logger::warn("[FHB INI] Failed to save {}.{}", section, kBlockingOutlineColorKey);
        return saved;
    }

    bool& ShowPlayerAttackIndicator() {
        static bool enabled = Settings::ReadIniInt(
            kPlayerColorIniSection, kPlayerAttackIndicatorKey, 1) != 0;
        return enabled;
    }

    bool SavePlayerAttackIndicator() {
        return Settings::WriteIniValue(kPlayerColorIniSection, kPlayerAttackIndicatorKey,
                                   ShowPlayerAttackIndicator() ? "1" : "0");
    }

    void ResetPlayerAttackIndicator() {
        ShowPlayerAttackIndicator() = true;
    }

    std::string BuildSettingsPayload()
    {
        const auto& ui = Settings::PlayerUI;
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("enabled");
        writer.Bool(ui.enabled);
        writer.Key("editMode");
        writer.Bool(ui.editMode);
        writer.Key("showOnlyWhileBlocking");
        writer.Bool(ui.showOnlyWhileBlocking);
        writer.Key("requireTDMTargetLock");
        writer.Bool(ui.requireTDMTargetLock);
        writer.Key("showCenter");
        writer.Bool(ui.showCenter);
        writer.Key("moveCenterWithDirection");
        writer.Bool(ui.moveCenterWithDirection);
        writer.Key("centerInThirdPerson");
        writer.Bool(ui.centerInThirdPerson);
        writer.Key("scaleWithResolution");
        writer.Bool(ui.scaleWithResolution);
        writer.Key("positionXPercent");
        writer.Int(ui.positionXPercent);
        writer.Key("positionYPercent");
        writer.Int(ui.positionYPercent);
        writer.Key("attachOffsetXPixels");
        writer.Int(ui.attachOffsetXPixels);
        writer.Key("attachOffsetYPixels");
        writer.Int(ui.attachOffsetYPixels);
        writer.Key("scalePercent");
        writer.Int(ui.scalePercent);
        writer.Key("diameterPixels");
        writer.Int(ui.diameterPixels);
        writer.Key("centerPieceSizePercent");
        writer.Int(ui.centerPieceSizePercent);
        writer.Key("rotationDegrees");
        writer.Int(ui.rotationDegrees);
        writer.Key("opacityPercent");
        writer.Int(ui.opacityPercent);
        writer.Key("activeOpacityPercent");
        writer.Int(ui.activeOpacityPercent);
        writer.Key("centerMovementPixels");
        writer.Int(ui.centerMovementPixels);
        writer.Key("centerMovementDurationMs");
        writer.Int(ui.centerMovementDurationMs);
        writer.Key("activeColor");
        WriteColor(writer, ui.activeColor);
        writer.Key("blockingOutlineColor");
        WriteColor(writer, PlayerBlockingOutlineColor());
        writer.Key("attackColor");
        WriteColor(writer, PlayerAttackColor());
        writer.Key("unblockableColor");
        WriteColor(writer, ui.unblockableColor);
        writer.Key("inactiveColor");
        WriteColor(writer, ui.inactiveColor);
        writer.Key("borderColor");
        WriteColor(writer, ui.borderColor);
        writer.Key("centerColor");
        WriteColor(writer, ui.centerColor);
        writer.Key("centerActiveColor");
        WriteColor(writer, ui.centerActiveColor);
        // Empty paths tell PrismaUI to load images from its default assets folder.
        // This also overrides obsolete saved custom paths.
        writer.Key("sharedSegmentImage");
        writer.String("");
        writer.Key("segmentImages");
        writer.StartArray();
        for (std::size_t i = 0; i < ui.segmentImages.size(); ++i)
        {
            writer.String("");
        }
        writer.EndArray();
        writer.Key("centerImage");
        writer.String("");
        const auto& npc = Settings::NPCUI;
        writer.Key("npc");
        writer.StartObject();
        writer.Key("enabled");
        writer.Bool(npc.enabled);
        writer.Key("showCenter");
        writer.Bool(npc.showCenter);
        writer.Key("centerPieceSizePercent");
        writer.Int(npc.centerPieceSizePercent);
        writer.Key("centerColor");
        WriteColor(writer, npc.centerColor);
        writer.Key("centerImage");
        writer.String("");
        writer.Key("alwaysShowInCombat");
        writer.Bool(npc.alwaysShowInCombat);
        writer.Key("scaleWithResolution");
        writer.Bool(npc.scaleWithResolution);
        writer.Key("scaleWithDistance");
        writer.Bool(npc.scaleWithDistance);
        writer.Key("mirrorAttackDirections");
        writer.Bool(npc.mirrorAttackDirections);
        writer.Key("scalePercent");
        writer.Int(npc.scalePercent);
        writer.Key("opacityPercent");
        writer.Int(npc.opacityPercent);
        writer.Key("activeOpacityPercent");
        writer.Int(npc.activeOpacityPercent);
        writer.Key("offsetXPixels");
        writer.Int(npc.offsetXPixels);
        writer.Key("offsetYPixels");
        writer.Int(npc.offsetYPixels);
        writer.Key("rotationDegrees");
        writer.Int(npc.rotationDegrees);
        writer.Key("diameterPixels");
        writer.Int(npc.diameterPixels);
        writer.Key("activeColor");
        WriteColor(writer, npc.activeColor);
        writer.Key("blockingColor");
        WriteColor(writer, NPCDirectionalBlock::GetBlockingColor());
        writer.Key("blockingOutlineColor");
        WriteColor(writer, NPCBlockingOutlineColor());
        writer.Key("unblockableColor");
        WriteColor(writer, npc.unblockableColor);
        writer.Key("inactiveColor");
        WriteColor(writer, npc.inactiveColor);
        writer.Key("borderColor");
        WriteColor(writer, npc.borderColor);
        writer.Key("sharedSegmentImage");
        writer.String("");
        writer.Key("segmentImages");
        writer.StartArray();
        for (std::size_t i = 0; i < npc.segmentImages.size(); ++i)
        {
            writer.String("");
        }
        writer.EndArray();
        writer.EndObject();
        writer.EndObject();
        return buffer.GetString();
    }

    void SendSettings()
    {
        if (!domReady || !IsViewValid())
        {
            return;
        }
        static std::string payload;
        payload = BuildSettingsPayload();
        prismaUI->InteropCall(view, "updateForHonorCombatSettings", payload.c_str());
    }

    void SendDirection()
    {
        if (!domReady || !IsViewValid())
        {
            return;
        }
        static std::string payload;
        payload = std::to_string(currentDirection) + "|" + (currentAllBlock ? "1" : "0") + "|" +
                  (currentUnblockable ? "1" : "0") + "|" + (currentParrySuccess ? "1" : "0") + "|" +
                  (currentBlocking ? "1" : "0") + "|" +
                  std::to_string(ShowPlayerAttackIndicator() ? currentAttackDirection : 0) + "|" +
                  (currentParrying ? "1" : "0");
        prismaUI->InteropCall(view, "updateForHonorCombatDirection", payload.c_str());
    }

    void SendRuntimeState()
    {
        if (!domReady || !IsViewValid())
        {
            return;
        }
        const bool frameworkMenuOpen = IsFrameworkMenuOpen();
        const bool preview = IsPlayerMenuPreviewActive();
        char payload[128]{};
        std::snprintf(payload, sizeof(payload), "%d|%d|%.3f|%.3f|%.3f|%d",
                      (!frameworkMenuOpen && runtimeEligible) ? 1 : 0,
                      preview ? 1 : 0, runtimeXPercent, runtimeYPercent, runtimeResolutionScale,
                      (runtimeAttached && !Settings::PlayerUI.centerInThirdPerson) ? 1 : 0);
        prismaUI->InteropCall(view, "updateForHonorCombatRuntime", payload);
    }

    void SendAttackWarnings()
    {
        if (!domReady || !IsViewValid())
        {
            return;
        }
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartArray();
        // The NPC HUD shares this view; do not render warnings during menu preview.
        if (!IsFrameworkMenuOpen()) {
            for (const auto& warning : attackWarnings)
            {
                writer.StartObject();
                writer.Key("id");
                writer.Uint(warning.id);
                writer.Key("direction");
                writer.Int(warning.direction);
                writer.Key("blockDirection");
                writer.Int(warning.blockDirection);
                writer.Key("blocking");
                writer.Bool(warning.blocking);
                writer.Key("xPercent");
                writer.Double(warning.xPercent);
                writer.Key("yPercent");
                writer.Double(warning.yPercent);
                writer.Key("resolutionScale");
                writer.Double(warning.resolutionScale);
                writer.Key("distanceScale");
                writer.Double(warning.distanceScale);
                writer.Key("hitFrameFlash");
                writer.Bool(warning.hitFrameFlash);
                writer.Key("unblockable");
                writer.Bool(warning.unblockable);
                writer.Key("allBlock");
                writer.Bool(warning.allBlock);
                writer.Key("parryActive");
                writer.Bool(warning.parryActive);
                writer.Key("parryWindow");
                writer.Bool(warning.parryWindow);
                writer.Key("parrySuccess");
                writer.Bool(warning.parrySuccess);
                writer.EndObject();
            }
        }
        writer.EndArray();
        prismaUI->InteropCall(view, "updateForHonorCombatAttackWarnings", buffer.GetString());
    }

    void SendAllState()
    {
        SendSettings();
        SendDirection();
        SendRuntimeState();
        SendAttackWarnings();
    }

    bool EnsureView()
    {
        if (!prismaUI)
        {
            return false;
        }
        if (IsViewValid())
        {
            return true;
        }
        view = 0;
        domReady = false;
#ifdef DEV_SERVER
        constexpr const char* path = "http://localhost:5173";
#else
        constexpr const char* path = "ForHonorCombat/index.html";
#endif
        view = prismaUI->CreateView(path,
                                    [](PrismaView readyView)
                                    {
                                        if (!prismaUI || !view || readyView != view)
                                        {
                                            return;
                                        }
                                        domReady = true;
                                        SendAllState();
                                        SyncVisibility();
                                    });
        if (!view)
        {
            logger::error("For Honor Combat could not create its PrismaUI view.");
            return false;
        }
        prismaUI->RegisterJSListener(view, "hideForHonorCombat", [](const char*) { Prisma::Hide(); });
        return true;
    }

    void SyncVisibility()
    {
        auto* ui = RE::UI::GetSingleton();
        const bool skyrimMenuOpen = ui &&
                                    (ui->GameIsPaused() || ui->IsApplicationMenuOpen() ||
                                     ui->IsItemMenuOpen() || ui->IsModalMenuOpen() ||
                                     ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME));
        const bool frameworkMenuOpen = IsFrameworkMenuOpen();
        const bool preview = IsPlayerMenuPreviewActive();
        const bool shouldShow = preview || (!skyrimMenuOpen && !frameworkMenuOpen &&
            (Settings::PlayerUI.enabled || (Settings::NPCUI.enabled && !attackWarnings.empty())));

        // Actor updates may be paused. Resend both payloads when entering or
        // leaving the framework menu, or when toggling preview in the menu.
        static bool previousFrameworkMenuOpen = false;
        static bool previousPreview = false;
        if (previousFrameworkMenuOpen != frameworkMenuOpen || previousPreview != preview) {
            previousFrameworkMenuOpen = frameworkMenuOpen;
            previousPreview = preview;
            SendRuntimeState();
            SendAttackWarnings();
        }
        const bool viewValid = IsViewValid();
        const bool hidden = viewValid ? prismaUI->IsHidden(view) : true;
        if (!shouldShow)
        {
            if (viewValid && !hidden)
            {
                prismaUI->Hide(view);
            }
            return;
        }
        if (!EnsureView() || !domReady)
        {
            return;
        }
        if (prismaUI->IsHidden(view))
        {
            prismaUI->Show(view);
        }
    }
    class HudMenuVisibilitySink final : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* event,
                                              RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
        {
            if (!event) return RE::BSEventNotifyControl::kContinue;
            const char* name = event->menuName.c_str();
            if (!name || std::string_view(name) == RE::HUDMenu::MENU_NAME) return RE::BSEventNotifyControl::kContinue;
            if (event->opening)
                openMenus.insert(name);
            else
                openMenus.erase(name);
            SyncVisibility();
            return RE::BSEventNotifyControl::kContinue;
        }
    };
    HudMenuVisibilitySink hudMenuVisibilitySink;
    bool menuVisibilitySinkRegistered = false;

    void RegisterMenuVisibilitySink()
    {
        if (menuVisibilitySinkRegistered) return;
        if (auto* ui = RE::UI::GetSingleton())
        {
            ui->AddEventSink(&hudMenuVisibilitySink);
            menuVisibilitySinkRegistered = true;
        }
    }
}

void Prisma::Install()
{
    prismaUI = reinterpret_cast<PRISMA_UI_API::IVPrismaUI1*>(PRISMA_UI_API::RequestPluginAPI());
    if (!prismaUI)
    {
        logger::error("PrismaUI.dll was not found; For Honor Combat HUD is unavailable.");
    }
    else
    {
        logger::info("For Honor Combat linked to PrismaUI!");
    }
}

void Prisma::Preload()
{
    RegisterMenuVisibilitySink();
    if (!EnsureView())
    {
        return;
    }
    prismaUI->Hide(view);
    SendAllState();
    SyncVisibility();
}

void Prisma::Show()
{
    SyncVisibility();
}

void Prisma::Hide()
{
    if (IsViewValid())
    {
        prismaUI->Hide(view);
    }
}

bool Prisma::IsHidden() { return !IsViewValid() || prismaUI->IsHidden(view); }

bool Prisma::IsReady() { return domReady && IsViewValid(); }

void Prisma::ApplyUISettings()
{
    if (!prismaUI)
    {
        return;
    }
    if (Settings::PlayerUI.enabled && (runtimeEligible || IsPlayerMenuPreviewActive()))
    {
        EnsureView();
    }
    SendSettings();
    SendDirection();
    SendRuntimeState();
    SyncVisibility();
}
// ============================================================================
// PLAYER HUD - READ GAMEPLAY GRAPH STATE / UPDATE PRISMAUI
// InputTracking owns BlockDirectionFHB. FHB::Events owns the combat flags.
// This is visual-only: no animation events, graph writes, timers, or new hooks.
// ============================================================================

void Prisma::UpdatePlayerHUD()
{
    RegisterMenuVisibilitySink();
    auto* player = RE::PlayerCharacter::GetSingleton();
    std::int32_t direction = 0;
    std::int32_t attackDirection = 0;
    std::int32_t allBlock = 0;
    std::int32_t unblockable = 0;
    std::int32_t parrySuccess = 0;
    std::int32_t parryActive = 0;
    std::int32_t parryWindow = 0;
    if (player) {
        player->GetGraphVariableInt("BlockDirectionFHB", direction);
        player->GetGraphVariableInt("PlayerAttackIndicatorFHB", attackDirection);
        player->GetGraphVariableInt("AllBlockFHB", allBlock);
        player->GetGraphVariableInt("UnblockableFHB", unblockable);
        player->GetGraphVariableInt("ParrySuccessFHB", parrySuccess);
        player->GetGraphVariableInt("ParryActiveFHB", parryActive);
        player->GetGraphVariableInt("ParryWindowFHB", parryWindow);
    }
    // Forward the existing gameplay states without changing their lifetimes.
    UpdateDirection(std::clamp(static_cast<int>(direction), 0, 3));
    // PlayerAttackIndicatorFHB is player-local and visual-only.
    // Gameplay AttackDirectionFHB remains defender-relative in AttackPosition.cpp.
    const bool isParrying = parryActive == 1 || parryWindow == 1;
    if (currentParrying != isParrying) {
        currentParrying = isParrying;
        SendDirection();
    }
    const int validAttackDirection =
        (attackDirection >= 1 && attackDirection <= 3) ? static_cast<int>(attackDirection) : 0;
    if (currentAttackDirection != validAttackDirection) {
        currentAttackDirection = validAttackDirection;
        SendDirection();
    }
    UpdateAllBlock(allBlock == 1);
    UpdateUnblockable(unblockable == 1);
    UpdateParrySuccess(parrySuccess == 1);
    // ========================================================================
    // PLAYER HUD - VISIBILITY / SCREEN POSITION
    // Preserve the old UI's first-person center and third-person torso anchor.
    // ========================================================================
    float resolutionScale = 1.0f;
    const auto screen = RE::BSGraphics::Renderer::GetScreenSize();
    if (Settings::PlayerUI.scaleWithResolution && screen.height > 0) {
        resolutionScale = std::clamp(static_cast<float>(screen.height) / 1080.0f, 0.5f, 4.0f);
    }
    auto* ui = RE::UI::GetSingleton();
    const auto* actorState = player ? player->AsActorState() : nullptr;
    const auto* actorValues = player ? player->AsActorValueOwner() : nullptr;
    const float health = actorValues ? actorValues->GetActorValue(RE::ActorValue::kHealth) : 0.0f;
    const bool playerReady = player && std::isfinite(health) && health > 0.0f;
    const bool gameActive = ui && !ui->GameIsPaused() &&
                            !ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME);
    // Both optional restrictions are independent; together they require both conditions.
    bool graphBlocking = false;
    bool blockHit = false;
    bool graphBashing = false;
    bool graphStaggering = false;
    bool maxsuGuardBroken = false;
    bool hasMaxsuGuardState = false;
    std::int32_t wantBlock = 0;
    std::int32_t fhbGuardBroken = 0;
    bool targetLocked = false;
    if (player) {
        player->GetGraphVariableBool("IsBlocking", graphBlocking);
        if (!player->GetGraphVariableBool("IsBlockHit", blockHit)) {
            blockHit = false;
        }
        player->GetGraphVariableBool("IsBashing", graphBashing);
        player->GetGraphVariableBool("IsStaggering", graphStaggering);
        hasMaxsuGuardState = player->GetGraphVariableBool("Maxsu_IsGuardBreak", maxsuGuardBroken);
        player->GetGraphVariableInt("iWantBlock", wantBlock);
        player->GetGraphVariableInt("GuardBrokenFHB", fhbGuardBroken);
        player->GetGraphVariableBool("TDM_TargetLock", targetLocked);
    }
    // Ordinary blocking alone drives the edge accent. Reaction and intent
    // signals below affect HUD visibility only, never FHC damage calculations.
    const bool guardBroken = (hasMaxsuGuardState && maxsuGuardBroken) || fhbGuardBroken != 0;
    const bool playerBlocking = player && !guardBroken && (player->IsBlocking() || graphBlocking);
    const bool blockExitPending = PowerAttackKey::IsBlockExitPending();
    const bool reactionVisual = player && blockHit && !guardBroken && !blockExitPending;

    // Maxsu may leave both IsBlocking and IsBlockHit false during a transition.
    // Its block-hit exit conditions use iWantBlock. Read that intent (or the
    // native wantBlocking flag) only as a visual fallback on Maxsu graphs.
    // No attack, stagger, bash, guard-break or intentional SPA exit qualifies.
    const bool heldGuardVisual = player && hasMaxsuGuardState && !guardBroken &&
        actorState && actorState->IsWeaponDrawn() &&
        actorState->GetAttackState() == RE::ATTACK_STATE_ENUM::kNone &&
        !graphStaggering && !graphBashing && !blockExitPending &&
        (wantBlock == 1 || actorState->actorState2.wantBlocking);
    if (currentBlocking != playerBlocking) {
        currentBlocking = playerBlocking;
        SendDirection();
    }
    // Guard breaks keep the HUD visible, but playerBlocking remains false:
    // the outer rim must never imply that an actual guard is active.
    const bool inGuardState = player &&
                              (playerBlocking || reactionVisual || heldGuardVisual || guardBroken || graphBashing ||
                               (actorState && actorState->GetAttackState() == RE::ATTACK_STATE_ENUM::kBash) ||
                               allBlock == 1 || parryActive == 1 || parryWindow == 1 ||
                               parrySuccess == 1 || unblockable == 1 ||
                               (ShowPlayerAttackIndicator() && validAttackDirection != 0));
    const bool blockEligible = !Settings::PlayerUI.showOnlyWhileBlocking || inGuardState;
    const bool targetLockEligible = !Settings::PlayerUI.requireTDMTargetLock || targetLocked;
    const bool eligible = Settings::PlayerUI.enabled && playerReady && gameActive &&
                          actorState && actorState->IsWeaponDrawn() && blockEligible && targetLockEligible;
    if (!playerReady || (!gameActive && !IsPlayerMenuPreviewActive())) {
        UpdateRuntimeState(false, false, 50.0f, 50.0f, resolutionScale, false);
        return;
    }
    const auto* playerCamera = RE::PlayerCamera::GetSingleton();
    if (!playerCamera || playerCamera->IsInFirstPerson() || Settings::PlayerUI.centerInThirdPerson) {
        UpdateRuntimeState(eligible, true, 50.0f, 50.0f, resolutionScale, false);
        return;
    }
    auto* root = player->Get3D(false);
    if (!root) {
        UpdateRuntimeState(false, true, 50.0f, 50.0f, resolutionScale, false);
        return;
    }
    // The same torso-node order used by Honor Combat's original Events.cpp.
    static const std::array<RE::BSFixedString, 6> torsoNodes{
        RE::BSFixedString("NPC Spine1 [Spn1]"),
        RE::BSFixedString("NPC Spine2 [Spn2]"),
        RE::BSFixedString("NPC Spine [Spn0]"),
        RE::BSFixedString("NPC COM [COM ]"),
        RE::BSFixedString("Bip01 Spine1"),
        RE::BSFixedString("Bip01 Spine2")
    };
    RE::NiAVObject* torso = root;
    for (const auto& name : torsoNodes) {
        if (auto* node = root->GetObjectByName(name)) {
            torso = node;
            break;
        }
    }
    auto* camera = RE::Main::WorldRootCamera();
    float x = 0.0f;
    float y = 0.0f;
    float depth = 0.0f;
    if (!camera || !camera->WorldPtToScreenPt3(torso->world.translate, x, y, depth, 1e-5f) ||
        !std::isfinite(x) || !std::isfinite(y)) {
        UpdateRuntimeState(false, true, 50.0f, 50.0f, resolutionScale, false);
        return;
    }
    float xPercent = x * 100.0f;
    float yPercent = (1.0f - y) * 100.0f;
    if (screen.width > 0 && screen.height > 0) {
        xPercent += Settings::PlayerUI.attachOffsetXPixels * resolutionScale * 100.0f /
                    static_cast<float>(screen.width);
        yPercent -= Settings::PlayerUI.attachOffsetYPixels * resolutionScale * 100.0f /
                    static_cast<float>(screen.height);
    }
    UpdateRuntimeState(eligible, true, std::clamp(xPercent, 0.0f, 100.0f),
                       std::clamp(yPercent, 0.0f, 100.0f), resolutionScale, true);
}

void Prisma::UpdateDirection(int direction)
{
    direction = std::clamp(direction, 0, 3);
    if (currentDirection == direction) return;
    currentDirection = direction;
    SendDirection();
    SyncVisibility();
}

void Prisma::UpdateAllBlock(bool allBlock)
{
    if (currentAllBlock == allBlock)
    {
        return;
    }
    currentAllBlock = allBlock;
    SendDirection();
}

void Prisma::UpdateUnblockable(bool unblockable)
{
    if (currentUnblockable == unblockable)
    {
        return;
    }
    currentUnblockable = unblockable;
    SendDirection();
    SyncVisibility();
}

void Prisma::UpdateParrySuccess(bool success)
{
    if (currentParrySuccess == success)
    {
        return;
    }
    currentParrySuccess = success;
    SendDirection();
}

void Prisma::UpdateRuntimeState(bool eligible, bool previewEligible, float xPercent, float yPercent,
                                float resolutionScale, bool attached)
{
    xPercent = std::clamp(xPercent, 0.0f, 100.0f);
    yPercent = std::clamp(yPercent, 0.0f, 100.0f);
    resolutionScale = std::clamp(resolutionScale, 0.5f, 4.0f);
    const bool changed = runtimeEligible != eligible || runtimePreviewEligible != previewEligible ||
                         runtimeAttached != attached || std::abs(runtimeXPercent - xPercent) >= 0.025f ||
                         std::abs(runtimeYPercent - yPercent) >= 0.025f ||
                         std::abs(runtimeResolutionScale - resolutionScale) >= 0.005f;
    runtimeEligible = eligible;
    runtimePreviewEligible = previewEligible;
    runtimeAttached = attached;
    runtimeXPercent = xPercent;
    runtimeYPercent = yPercent;
    runtimeResolutionScale = resolutionScale;
    if (changed)
    {
        SendRuntimeState();
    }
    SyncVisibility();
}

void Prisma::UpdateAttackWarnings(const std::vector<AttackWarningVisual>& warnings)
{
    const auto nearlyEqual = [](float left, float right, float threshold) {
        return std::abs(left - right) < threshold;
    };
    const bool changed =
        attackWarnings.size() != warnings.size() ||
        !std::equal(attackWarnings.begin(), attackWarnings.end(), warnings.begin(), warnings.end(),
                    [&](const AttackWarningVisual& left, const AttackWarningVisual& right)
                    {
                        return left.id == right.id && left.direction == right.direction &&
                               left.blockDirection == right.blockDirection && left.blocking == right.blocking &&
                               nearlyEqual(left.xPercent, right.xPercent, 0.025f) &&
                               nearlyEqual(left.yPercent, right.yPercent, 0.025f) &&
                               nearlyEqual(left.resolutionScale, right.resolutionScale, 0.005f) &&
                               nearlyEqual(left.distanceScale, right.distanceScale, 0.005f) &&
                               left.hitFrameFlash == right.hitFrameFlash && left.unblockable == right.unblockable &&
                               left.allBlock == right.allBlock && left.parryActive == right.parryActive &&
                               left.parryWindow == right.parryWindow && left.parrySuccess == right.parrySuccess;
                    });
    if (!changed)
    {
        return;
    }
    attackWarnings = warnings;
    SendAttackWarnings();
    SyncVisibility();
}

void Prisma::Reset()
{
    currentBlocking = false;
    currentDirection = 0;
    currentAttackDirection = 0;
    currentParrying = false;
    currentAllBlock = false;
    currentUnblockable = false;
    currentParrySuccess = false;
    runtimeEligible = false;
    runtimePreviewEligible = false;
    runtimeAttached = false;
    runtimeXPercent = 50.0f;
    runtimeYPercent = 50.0f;
    runtimeResolutionScale = 1.0f;
    attackWarnings.clear();
    SendDirection();
    SendRuntimeState();
    SendAttackWarnings();
    SyncVisibility();
}
// ============================================================================
// PRISMAUI SETTINGS MENU - PLAYER HUD
// The renderer and settings UI live in this module. Menu.cpp only registers it.
// All changes persist using Settings::Save() and refresh the existing view.
// ============================================================================

namespace {

    void SectionTitle(const char* title, const char* description) {
        namespace ui = ImGuiMCP;
        ui::Text("%s", title);
        ui::SameLine();
        ui::TextDisabled("(?)");
        if (ui::IsItemHovered()) {
            ui::SetTooltip("%s", description);
        }
    }

    bool RenderColorPicker(const char* label, std::array<float, 4>& color) {
        namespace ui = ImGuiMCP;
        constexpr ui::ImGuiColorEditFlags colorFlags =
            ui::ImGuiColorEditFlags_AlphaBar | ui::ImGuiColorEditFlags_AlphaPreviewHalf;
        const bool changed = ui::ColorEdit4(label, color.data(), colorFlags);
        FHBMenu::Help("Set the color and alpha of this HUD element.");
        return changed;
    }

    bool SavePlayerHUDSettings() {
        // Attempt every write, even when one of the others fails.
        const bool settingsSaved = Settings::Save();
        const bool colorSaved = SavePlayerAttackColor();
        const bool indicatorSaved = SavePlayerAttackIndicator();
        const bool outlineSaved = SaveBlockingOutlineColor(kPlayerColorIniSection, PlayerBlockingOutlineColor());
        return settingsSaved && colorSaved && indicatorSaved && outlineSaved;
    }

    void RenderSaveStatus(int status) {
        namespace ui = ImGuiMCP;
        if (status == 1) {
            ui::Text("Last manual save: successful.");
        } else if (status == -1) {
            ui::TextWrapped("Settings could not be fully saved. Check the SKSE log for [FHB INI] errors.");
        }
    }

    void SaveAndRefreshIfChanged(bool changed) {
        if (!changed) return;
        Settings::Save();
        Prisma::ApplyUISettings();
    }
}

void Prisma::RenderPlayerSettings() {
    namespace ui = ImGuiMCP;
    auto& s = Settings::PlayerUI;
    static int saveStatus = 0;
    bool changed = false;

    SectionTitle("Visibility",
        "Enable the player shield and choose when it is shown.\n"
        "Show in Menu previews the shield while the settings menu is open, even without blocking or target lock.\n"
        "The two combat restrictions are independent; enabling both requires both conditions.");
    changed |= FHBMenu::Checkbox("Enable Player HUD", &s.enabled, "Show the player directional shield HUD.");
    changed |= FHBMenu::Checkbox("Show in Menu", &s.editMode, "Preview the player HUD while adjusting its settings, without needing to block or lock on.");
    changed |= FHBMenu::Checkbox("Show Only During Guard / Attack Reactions", &s.showOnlyWhileBlocking, "Restrict HUD visibility to the existing guard and attack reaction states.");
    changed |= FHBMenu::Checkbox("Require TDM Target Lock", &s.requireTDMTargetLock, "Require an active True Directional Movement target lock before showing the player HUD.");
    if (FHBMenu::Checkbox("Show Attack Direction", &ShowPlayerAttackIndicator(), "Display the player attack direction indicator independently of the blocking indicator.")) {
        SavePlayerAttackIndicator();
        changed = true;
    }

    ui::Separator();
    SectionTitle("TDM Integration",
        "Release TDM target lock when you release Block.\n"
        "Bind TDM target lock and Block to the same physical key if you want hold-to-lock behavior.\n"
        "This setting only controls automatic unlocking; TDM still owns target acquisition.");
    changed |= FHBMenu::Checkbox("Release Target Lock on Block Release", &s.unlockTDMOnBlockRelease, "Automatically unlock the TDM target when the block input is released.");

    ui::Separator();
    SectionTitle("Position",
        "Center-screen mode uses the X/Y percentages. Otherwise the indicator follows the player's torso.\n"
        "Negative vertical torso offsets move the indicator down.");
    changed |= FHBMenu::Checkbox("Use Screen Position Instead of Torso", &s.centerInThirdPerson, "Use fixed X/Y screen coordinates instead of following the player torso in third person.");
    if (s.centerInThirdPerson) {
        changed |= FHBMenu::SliderInt("Screen X (%)", &s.positionXPercent, 0, 100, "Horizontal position: 0 is left, 50 is center, 100 is right.");
        changed |= FHBMenu::SliderInt("Screen Y (%)", &s.positionYPercent, 0, 100, "Vertical screen position as a percentage of the display.");
    } else {
        changed |= FHBMenu::SliderInt("Torso Horizontal Offset (px)", &s.attachOffsetXPixels, -1000, 1000, "Horizontal offset from the player torso attachment point.");
        changed |= FHBMenu::SliderInt("Torso Vertical Offset (px)", &s.attachOffsetYPixels, -1000, 1000, "Vertical offset from the player torso. Negative values move the HUD down.");
    }

    ui::Separator();
    SectionTitle("Size and Appearance",
        "Scale with resolution adjusts the shield relative to a 1080p reference.\n"
        "Shield opacity and active indicator opacity are independent.");
    changed |= FHBMenu::Checkbox("Scale With Resolution", &s.scaleWithResolution, "Scale the HUD relative to the display resolution, using 1080p as the reference.");
    changed |= FHBMenu::SliderInt("Scale (%)", &s.scalePercent, 25, 300, "Overall scale relative to the configured base HUD size. 100% is unchanged.");
    changed |= FHBMenu::SliderInt("Shield Diameter (px)", &s.diameterPixels, 96, 800, "Base diameter of the shield before scale modifiers.");
    changed |= FHBMenu::SliderInt("Shield Opacity (%)", &s.opacityPercent, 0, 100, "Opacity of the shield background. 0 is transparent and 100 is opaque.");
    changed |= FHBMenu::SliderInt("Active Indicator Opacity (%)", &s.activeOpacityPercent, 0, 100, "Opacity of the active direction indicator, independent of the shield background.");
    changed |= FHBMenu::SliderInt("Rotation", &s.rotationDegrees, -180, 180, "Rotation of the shield in degrees.");

    ui::Separator();
    SectionTitle("Center Indicator",
        "Configure the center dot. Directional movement shifts it toward the current guard direction.\n"
        "Movement sets the distance, and transition sets the time to move between directions.");
    changed |= FHBMenu::Checkbox("Show Center Indicator", &s.showCenter, "Display the center piece of the directional shield.");
    if (s.showCenter) {
        changed |= FHBMenu::SliderInt("Center Size (%)", &s.centerPieceSizePercent, 10, 200, "Size of the center piece relative to the shield.");
        changed |= FHBMenu::Checkbox("Move Center With Direction", &s.moveCenterWithDirection, "Move the center piece toward the currently selected direction.");
        if (s.moveCenterWithDirection) {
            changed |= FHBMenu::SliderInt("Center Movement (px)", &s.centerMovementPixels, 0, 400, "Distance the center piece moves in the selected direction.");
            changed |= FHBMenu::SliderInt("Center Transition (ms)", &s.centerMovementDurationMs, 0, 1000, "Time taken to move the center indicator between directions. 0 is immediate.");
        }
        changed |= RenderColorPicker("Center Neutral Color", s.centerColor);
        changed |= RenderColorPicker("Center Active Color", s.centerActiveColor);
    }

    ui::Separator();
    SectionTitle("Shield Colors",
        "Set separate colors for blocking, the blocking outline, attacking, unblockable attacks, the shield background and border.");
    changed |= RenderColorPicker("Blocking Color", s.activeColor);
    const bool outlineChanged = RenderColorPicker("Blocking Outline Color", PlayerBlockingOutlineColor());
    changed |= outlineChanged;
    if (RenderColorPicker("Attacking Color", PlayerAttackColor())) {
        SavePlayerAttackColor();
        changed = true;
    }
    changed |= RenderColorPicker("Shield Background", s.inactiveColor);
    changed |= RenderColorPicker("Unblockable Color", s.unblockableColor);
    changed |= RenderColorPicker("Shield Border", s.borderColor);

    SaveAndRefreshIfChanged(changed);
    if (outlineChanged) SaveBlockingOutlineColor(kPlayerColorIniSection, PlayerBlockingOutlineColor());
    ui::Separator();
    if (ui::Button("Save Settings")) {
        saveStatus = SavePlayerHUDSettings() ? 1 : -1;
        ApplyUISettings();
    }
    ui::SameLine();
    if (ui::Button("Reset Player HUD Defaults")) {
        s = Settings::PlayerUISettings{};
        ResetPlayerAttackColor();
        ResetPlayerAttackIndicator();
        PlayerBlockingOutlineColor() = s.activeColor;
        saveStatus = SavePlayerHUDSettings() ? 1 : -1;
        ApplyUISettings();
    }
    RenderSaveStatus(saveStatus);
    // Keep visibility synchronized even if the game is paused in the menu.
    SyncVisibility();
}

void Prisma::RenderNPCSettings() {
    namespace ui = ImGuiMCP;
    auto& s = Settings::NPCUI;
    static int saveStatus = 0;
    bool changed = false;

    SectionTitle("Visibility",
        "Enable directional indicators for NPC attacks and blocks.\n"
        "Mirroring reverses the NPC left/right directions displayed by the HUD.");
    changed |= FHBMenu::Checkbox("Enable NPC HUD", &s.enabled, "Display directional attack and block indicators for NPCs.");
    changed |= FHBMenu::Checkbox("Mirror Attack Directions", &s.mirrorAttackDirections, "Reverse the displayed left and right NPC attack directions.");

    ui::Separator();
    SectionTitle("Position",
        "Adjust each NPC indicator relative to its existing screen anchor.\n"
        "Positive horizontal offsets move right; positive vertical offsets move up.");
    changed |= FHBMenu::SliderInt("Horizontal Offset (px)", &s.offsetXPixels, -1000, 1000, "Horizontal offset from the NPC anchor. Positive values move right.");
    changed |= FHBMenu::SliderInt("Vertical Offset (px)", &s.offsetYPixels, -1000, 1000, "Vertical offset from the NPC anchor. Positive values move up.");

    ui::Separator();
    SectionTitle("Size and Appearance",
        "Scale with resolution adjusts for display size; scale with distance adjusts for NPC distance.\n"
        "Shield opacity and active indicator opacity are independent.");
    changed |= FHBMenu::Checkbox("Scale With Resolution", &s.scaleWithResolution, "Scale the HUD relative to the display resolution, using 1080p as the reference.");
    changed |= FHBMenu::Checkbox("Scale With Distance", &s.scaleWithDistance, "Scale the NPC HUD according to distance from the player.");
    changed |= FHBMenu::SliderInt("Scale (%)", &s.scalePercent, 20, 200, "Overall scale relative to the configured base HUD size. 100% is unchanged.");
    changed |= FHBMenu::SliderInt("Shield Diameter (px)", &s.diameterPixels, 96, 800, "Base diameter of the shield before scale modifiers.");
    changed |= FHBMenu::SliderInt("Shield Opacity (%)", &s.opacityPercent, 0, 100, "Opacity of the shield background. 0 is transparent and 100 is opaque.");
    changed |= FHBMenu::SliderInt("Active Indicator Opacity (%)", &s.activeOpacityPercent, 0, 100, "Opacity of the active direction indicator, independent of the shield background.");
    changed |= FHBMenu::SliderInt("Rotation", &s.rotationDegrees, -180, 180, "Rotation of the shield in degrees.");

    ui::Separator();
    SectionTitle("Center Indicator", "Configure the NPC shield's center dot independently of the player shield.");
    changed |= FHBMenu::Checkbox("Show Center Indicator", &s.showCenter, "Display the center piece of the directional shield.");
    if (s.showCenter) {
        changed |= FHBMenu::SliderInt("Center Size (%)", &s.centerPieceSizePercent, 10, 200, "Size of the center piece relative to the shield.");
        changed |= RenderColorPicker("Center Color", s.centerColor);
    }

    ui::Separator();
    SectionTitle("Shield Colors",
        "Set separate colors for NPC attacks, blocking, the blocking outline, unblockable attacks, the shield background and border.");
    changed |= RenderColorPicker("Attacking Color", s.activeColor);
    if (RenderColorPicker("Blocking Color", NPCDirectionalBlock::GetBlockingColor())) {
        changed = true;
    }
    const bool outlineChanged = RenderColorPicker("Blocking Outline Color", NPCBlockingOutlineColor());
    changed |= outlineChanged;
    changed |= RenderColorPicker("Shield Background", s.inactiveColor);
    changed |= RenderColorPicker("Unblockable Color", s.unblockableColor);
    changed |= RenderColorPicker("Shield Border", s.borderColor);

    SaveAndRefreshIfChanged(changed);
    if (outlineChanged) SaveBlockingOutlineColor(kNPCColorIniSection, NPCBlockingOutlineColor());
    ui::Separator();
    if (ui::Button("Save Settings")) {
        const bool settingsSaved = Settings::Save();
        const bool outlineSaved = SaveBlockingOutlineColor(kNPCColorIniSection, NPCBlockingOutlineColor());
        saveStatus = settingsSaved && outlineSaved ? 1 : -1;
        ApplyUISettings();
    }
    ui::SameLine();
    if (ui::Button("Reset NPC HUD Defaults")) {
        s = Settings::NPCUISettings{};
        NPCDirectionalBlock::ResetBlockingColor();
        NPCBlockingOutlineColor() = NPCDirectionalBlock::GetBlockingColor();
        const bool settingsSaved = Settings::Save();
        const bool outlineSaved = SaveBlockingOutlineColor(kNPCColorIniSection, NPCBlockingOutlineColor());
        saveStatus = settingsSaved && outlineSaved ? 1 : -1;
        ApplyUISettings();
    }
    RenderSaveStatus(saveStatus);
    SyncVisibility();
}
