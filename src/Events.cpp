#include "Events.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <thread>
#include <unordered_map>
#include "AttackDirectionLock.h"
#include "PowerAttackKey.h"
#include "Settings.h"
#include "Unblockables.h"
#include "WeaponStaggerStates.h"
#include "logger.h"
namespace {
    using namespace std::chrono_literals;
    constexpr float kParryBaseDurationMs = 2000.0f;
    constexpr float kParryScalingMsPerLevel = 4.0f;
    constexpr float kAllBlockBaseDurationMs = 2000.0f;
    constexpr float kAllBlockScalingMsPerLevel = 4.0f;
    std::chrono::milliseconds GetScaledDuration(RE::Actor* actor, float baseDuration, float scaling) {
        const auto* actorValueOwner = actor->AsActorValueOwner();
        const float blockSkill =
            actorValueOwner ? std::clamp(actorValueOwner->GetActorValue(RE::ActorValue::kBlock), 0.0f, 100.0f) : 0.0f;
        const float duration = std::clamp(baseDuration + blockSkill * scaling, 1.0f, 10000.0f);
        return std::chrono::milliseconds(static_cast<std::int64_t>(std::lround(duration)));
    }
    std::mutex resetMutex;
    std::unordered_map<std::uint64_t, std::uint64_t> resetGenerations;
    std::uint64_t nextGeneration = 0;
    void ActivateWindow(RE::Actor* actor, const char* variable, std::uint8_t variableID,
                        std::chrono::milliseconds duration, std::int32_t value = 1) {
        if (!actor) {
            return;
        }
        const auto handle = actor->GetHandle();
        if (!handle) {
            return;
        }
        const auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) {
            return;
        }
        if (!actor->SetGraphVariableInt(variable, value)) {
            logger::warn("[FHB] Failed to set {}", variable);
            return;
        }
        const std::uint64_t key = (static_cast<std::uint64_t>(actor->GetFormID()) << 3) | variableID;
        std::uint64_t generation;
        {
            std::scoped_lock lock(resetMutex);
            generation = ++nextGeneration;
            resetGenerations[key] = generation;
        }
        logger::info("[FHB] {} = {}", variable, value);
        std::thread([handle, variable, key, generation, tasks, duration]() {
            std::this_thread::sleep_for(duration);
            tasks->AddTask([handle, variable, key, generation]() {
                {
                    std::scoped_lock lock(resetMutex);
                    const auto it = resetGenerations.find(key);
                    if (it == resetGenerations.end() || it->second != generation) {
                        return;
                    }
                    resetGenerations.erase(it);
                }
                if (auto actor = handle.get()) {
                    actor->SetGraphVariableInt(variable, 0);
                    logger::info("[FHB] {} = 0", variable);
                }
            });
        }).detach();
    }
}
namespace FHB {
    void Events::ActivateParryKnockdown(RE::Actor* actor) { ActivateWindow(actor, "ParryKnockdownFHB", 3, 200ms); }
    // Retained for other existing call sites; no longer used for unblockable reactions.
    void Events::ActivateGuardBroken(RE::Actor* actor) { ActivateWindow(actor, "GuardBrokenFHB", 4, 2000ms); }
    void Events::ActivateUnblockableReaction(RE::Actor*, int) {}
    void Events::AddEventSink() {
        REL::Relocation<std::uintptr_t> pcVtbl{RE::VTABLE_PlayerCharacter[2]};
        REL::Relocation<std::uintptr_t> npcVtbl{RE::VTABLE_Character[2]};
        _PCProcessEvent = pcVtbl.write_vfunc(0x1, reinterpret_cast<std::uintptr_t>(&PCProcessEvent));
        _NPCProcessEvent = npcVtbl.write_vfunc(0x1, reinterpret_cast<std::uintptr_t>(&NPCProcessEvent));
        logger::info("[FHB] Animation event hooks installed.");
    }
    RE::BSEventNotifyControl Events::ProcessEvent(RE::BSTEventSink<RE::BSAnimationGraphEvent>* a_this,
                                                  RE::BSAnimationGraphEvent* a_event,
                                                  RE::BSTEventSource<RE::BSAnimationGraphEvent>* a_source) {
        if (!a_event || !a_event->holder) {
            return RE::BSEventNotifyControl::kContinue;
        }
        auto* actor = const_cast<RE::Actor*>(a_event->holder->As<RE::Actor>());
        if (!actor) {
            return RE::BSEventNotifyControl::kContinue;
        }
        const auto& tag = a_event->tag;
        if (actor->IsPlayerRef()) {
            if (Settings::debugLogging &&
                (tag == "blockStop" || tag == "BlockStop" || tag == "SBF_BlockStop" ||
                 tag == "blockStart" || tag == "BlockStart" || tag == "blockStartOut" ||
                 tag == "SBF_BlockStart" || tag == "StaggerStart" || tag == "staggerStart" ||
                 tag == "SBF_StaggerStart" || tag == "blockHitStart" || tag == "blockHitStop" ||
                 tag == "Maxsu_BlockHitWinOpen" || tag == "Maxsu_BlockHitWinClose" ||
                 tag == "Maxsu_GuardBreakStart" || tag == "Maxsu_GuardBreakStop")) {
                std::int32_t wantBlock = 0;
                std::int32_t direction = 0;
                actor->GetGraphVariableInt("iWantBlock", wantBlock);
                actor->GetGraphVariableInt("BlockDirectionFHB", direction);
                const auto* state = actor->AsActorState();
                const auto readBool = [actor](const char* name) {
                    bool value = false;
                    return actor->GetGraphVariableBool(name, value) && value;
                };
                logger::info("[GUARD TRANSITION] event={} native={} graph={} hit={} want={} nativeWant={} dir={} maxsuBroken={} driven={} attackState={}",
                             tag.c_str(), actor->IsBlocking(), readBool("IsBlocking"),
                             readBool("IsBlockHit"), wantBlock,
                             state && state->actorState2.wantBlocking, direction,
                             readBool("Maxsu_IsGuardBreak"), readBool("bAnimationDriven"),
                             state ? static_cast<int>(state->GetAttackState()) : -1);
            }
        }

        // The animation event alone selects the spell. Both block-slide
        // animation sets emit BlockSlideStartFHB. No graph-state checks here.
        std::uint32_t staggerSpellID = 0;
        if (tag == "BlockSlideStartFHB") {
            staggerSpellID = 0x81A;
        } else if (tag == "UnblockableKnockdownStartFHB") {
            staggerSpellID = 0x81D;
        } else if (tag == "ParryKnockdownStartFHB") {
            staggerSpellID = 0x818;
        } else if (tag == "ParryStaggerStartFHB") {
            staggerSpellID = 0x821;
        }
        if (staggerSpellID != 0) {
            logger::info("[FHB STAGGER EVENT] actor={:08X} event={} nativeSpell={:03X}",
                         actor->GetFormID(), tag.c_str(), staggerSpellID);
            WeaponStaggerStates::CastStaggerSpell(actor, staggerSpellID);
            return RE::BSEventNotifyControl::kContinue;
        }
        // Freeze the player direction only during committed attack animations.
        // Input continues tracking; only BlockDirectionFHB graph writes are frozen.
        if (actor->IsPlayerRef()) {
            if (tag == "preHitFrame") {
                AttackDirectionLock::Lock();
            } else if (tag == "MCO_WinOpen" || tag == "MCO_PowerWinOpen" || tag == "MCO_Recovery" ||
                       tag == "MCO_EndAnimation" || tag == "attackStop" || tag == "StaggerStart" ||
                       tag == "staggerStart" || tag == "blockStartOut" || tag == "recoilStart" ||
                       tag == "recoilLargeStart" || tag == "SBF_ReadyStart" || tag == "sbf_readyStart" ||
                       tag == "SBF_DefaultStart" || tag == "SBF_NormalAttackStop" || tag == "SBF_PowerAttackStop" ||
                       tag == "SBF_BlockStop" || tag == "SBF_BashStart" || tag == "SBF_BashIntroStart" ||
                       tag == "SBF_BashPowerStart" || tag == "SBF_StaggerStart" || tag == "SBF_UnequipStart" ||
                       tag == "SBF_ShoutStart" || tag == "SBF_CastStart" || tag == "SBF_BowAttackStart" ||
                       tag == "SBF_CrossbowAttackStart" || tag == "SBF_CrossbowReloadStart" || tag == "SBF_LeftEquip" ||
                       tag == "SBF_RightEquip" || tag == "SBF_MagicWeapEquip" || tag == "SBF_EnterBed" ||
                       tag == "SBF_ExitBed" || tag == "SBF_EnterBedroll" || tag == "SBF_ExitBedroll" ||
                       tag == "SBF_SwimStart" || tag == "SBF_MountStart" || tag == "SBF_DismountStart" ||
                       tag == "SBF_BleedOutStart") {
                // Do not unlock on WinClose or attack/block start events:
                // these can fire while the current animation is committed.
                AttackDirectionLock::Unlock();
            }
        }
        if (actor->IsPlayerRef()) {
            PowerAttackKey::OnPlayerAnimationEvent(tag.c_str());
        }
        // Creature classification is kept in Unblockables.cpp. Event timing and
        // activation are the same as before this refactor.
        if (tag == "weaponSwing" && !actor->IsPlayerRef()) {
            float damageMult = 0.0f;
            if (const auto isUnblockable = Unblockables::GetCreatureSwingUnblockable(actor, damageMult)) {
                if (*isUnblockable) {
                    ActivateWindow(actor, "UnblockableFHB", 1, 2000ms);
                } else {
                    actor->SetGraphVariableInt("UnblockableFHB", 0);
                }
                if (Settings::debugLogging) {
                    logger::info("[CREATURE] {} unblockable={}", actor->GetName(), *isUnblockable);
                }
            }
        }
        if (tag == "ParryStartFHB") {
            actor->SetGraphVariableInt("ParrySuccessFHB", 0);
            actor->SetGraphVariableInt("ParryActiveFHB", 1);
            const auto duration = GetScaledDuration(actor, kParryBaseDurationMs, kParryScalingMsPerLevel);
            ActivateWindow(actor, "ParryWindowFHB", 0, duration);
            logger::info("[FHB] Parry window duration: {} ms", duration.count());
        } else if (tag == "UnblockableStartFHB") {
            ActivateWindow(actor, "UnblockableFHB", 1, 2000ms);
        } else if (tag == "ZoneAttackStartFHB") {
            ActivateWindow(actor, "ZoneAttackFHB", 6, 2000ms);
        } else if (tag == "AllBlockStartFHB") {
            const auto duration = GetScaledDuration(actor, kAllBlockBaseDurationMs, kAllBlockScalingMsPerLevel);
            ActivateWindow(actor, "AllBlockFHB", 2, duration);
            logger::info("[FHB] All-block window duration: {} ms", duration.count());
        } else if (tag == "staggerStop" || tag == "StaggerStop" || tag == "SBF_StaggerStop") {
            actor->SetGraphVariableInt("StaggerDirectionFHB", 0);
            // Do not clear this on staggerStart: OAR must read the reaction
            // when the stagger animation is selected. Clear only on exit.
            actor->SetGraphVariableInt("StaggerReactionFHB", 0);
        } else if (tag == "MCO_WinOpen" || tag == "MCO_WinClose" || tag == "MCO_PowerWinOpen" ||
                   tag == "MCO_PowerWinClose" || tag == "MCO_Recovery" || tag == "StaggerStart" ||
                   tag == "BlockStart" || tag == "recoilStart" || tag == "attackStop" || tag == "SBF_ReadyStart" ||
                   tag == "sbf_readyStart" || tag == "SBF_DefaultStart" || tag == "SBF_NormalAttackStart" ||
                   tag == "SBF_PowerAttackStart" || tag == "SBF_NormalAttackStop" || tag == "SBF_PowerAttackStop" ||
                   tag == "SBF_BlockStart" || tag == "SBF_BlockStop" || tag == "SBF_BashStart" ||
                   tag == "SBF_BashIntroStart" || tag == "SBF_BashPowerStart" || tag == "SBF_StaggerStart" ||
                   tag == "SBF_UnequipStart" || tag == "SBF_ShoutStart" || tag == "SBF_CastStart" ||
                   tag == "SBF_BowAttackStart" || tag == "SBF_CrossbowAttackStart" ||
                   tag == "SBF_CrossbowReloadStart" || tag == "SBF_LeftEquip" || tag == "SBF_RightEquip" ||
                   tag == "SBF_MagicWeapEquip" || tag == "SBF_EnterBed" || tag == "SBF_EnterBedroll" ||
                   tag == "SBF_SwimStart" || tag == "SBF_MountStart" || tag == "SBF_DismountStart" ||
                   tag == "SBF_BleedOutStart") {
            actor->SetGraphVariableInt("ParryWindowFHB", 0);
            actor->SetGraphVariableInt("ParryActiveFHB", 0);
            actor->SetGraphVariableInt("ParrySuccessFHB", 0);
            actor->SetGraphVariableInt("AllBlockFHB", 0);
            actor->SetGraphVariableInt("UnblockableFHB", 0);
            actor->SetGraphVariableInt("ZoneAttackFHB", 0);
            // This path can run several times per swing; don't flood the log.
        }
        return RE::BSEventNotifyControl::kContinue;
    }
    RE::BSEventNotifyControl Events::PCProcessEvent(RE::BSTEventSink<RE::BSAnimationGraphEvent>* a_this,
                                                    RE::BSAnimationGraphEvent* a_event,
                                                    RE::BSTEventSource<RE::BSAnimationGraphEvent>* a_source) {
        ProcessEvent(a_this, a_event, a_source);
        return _PCProcessEvent(a_this, a_event, a_source);
    }
    RE::BSEventNotifyControl Events::NPCProcessEvent(RE::BSTEventSink<RE::BSAnimationGraphEvent>* a_this,
                                                     RE::BSAnimationGraphEvent* a_event,
                                                     RE::BSTEventSource<RE::BSAnimationGraphEvent>* a_source) {
        ProcessEvent(a_this, a_event, a_source);
        return _NPCProcessEvent(a_this, a_event, a_source);
    }
}
