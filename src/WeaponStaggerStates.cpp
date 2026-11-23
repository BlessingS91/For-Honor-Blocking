#include "WeaponStaggerStates.h"

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "Settings.h"
#include "logger.h"

namespace {
    using namespace std::chrono_literals;

    constexpr const char* kReactionVariable = "StaggerReactionFHB";
    constexpr const char* kFollowupVariable = "FollowupFHB";
    constexpr auto kReactionSignalDuration = 1000ms;

    std::mutex resetMutex;
    std::unordered_map<RE::FormID, std::uint64_t> resetGenerations;
    std::uint64_t nextGeneration = 0;

    // Use the equipped weapon's keyword rather than its display name;
    // localization and custom names should not affect parry classification.
    bool HasKatanaKeyword(RE::TESObjectWEAP* weapon)
    {
        return weapon && weapon->HasKeywordByEditorID("WeapTypeKatana");
    }

    // Follow-up categories are independent of the weapon-specific state.
    // A blocked unblockable and a blocked zone both provide the same block-
    // slide follow-up, including when AllBlockFHB fakes the normal block.
    std::int32_t GetFollowupType(WeaponStaggerStates::Reaction reaction, bool effectiveBlock)
    {
        using WeaponStaggerStates::Reaction;
        switch (reaction) {
        case Reaction::UnblockableBlocked:
            return 4; // Block-slide follow-up (including all-block).
        case Reaction::UnblockableUnblocked:
            return 1;
        case Reaction::ZoneAttack:
            return effectiveBlock ? 4 : 2; // Preserve the 3xxx zone stagger.
        case Reaction::ParryKnockdown:
        case Reaction::ParryStanding:
            return 3;
        default:
            return 0;
        }
    }

    WeaponStaggerStates::WeaponClass ClassifyHand(RE::TESForm* equipped)
    {
        using WeaponStaggerStates::WeaponClass;
        if (!equipped) {
            return WeaponClass::Empty;
        }
        if (auto* weapon = equipped->As<RE::TESObjectWEAP>()) {
            const auto type = weapon->GetWeaponType();
            if (HasKatanaKeyword(weapon)) {
                if (type == RE::WEAPON_TYPE::kOneHandSword) {
                    return WeaponClass::KatanaOneHand;
                }
                if (type == RE::WEAPON_TYPE::kTwoHandSword) {
                    return WeaponClass::KatanaTwoHand;
                }
            }
            switch (type) {
            case RE::WEAPON_TYPE::kOneHandDagger:
                return WeaponClass::Dagger;
            case RE::WEAPON_TYPE::kOneHandSword:
                return WeaponClass::Sword;
            case RE::WEAPON_TYPE::kOneHandAxe:
                return WeaponClass::OneHandAxe;
            case RE::WEAPON_TYPE::kOneHandMace:
                return WeaponClass::Mace;
            case RE::WEAPON_TYPE::kTwoHandSword:
                return WeaponClass::Greatsword;
            case RE::WEAPON_TYPE::kTwoHandAxe:
                return WeaponClass::TwoHandAxe;
            case RE::WEAPON_TYPE::kBow:
                return WeaponClass::Bow;
            case RE::WEAPON_TYPE::kCrossbow:
                return WeaponClass::Crossbow;
            case RE::WEAPON_TYPE::kStaff:
                return WeaponClass::Staff;
            case RE::WEAPON_TYPE::kHandToHandMelee:
                return WeaponClass::Unarmed;
            default:
                return WeaponClass::Other;
            }
        }
        if (equipped->As<RE::TESObjectARMO>()) {
            return WeaponClass::Shield;
        }
        return WeaponClass::Other;
    }
}

namespace WeaponStaggerStates {
    Loadout GetLoadout(RE::Actor* source)
    {
        if (!source) {
            return {};
        }
        Loadout result;
        result.right = ClassifyHand(source->GetEquippedObject(false));
        result.left = ClassifyHand(source->GetEquippedObject(true));
        if (result.right == WeaponClass::Empty && result.left == WeaponClass::Empty) {
            result.right = WeaponClass::Unarmed;
        }
        return result;
    }

    std::int32_t ResolveState(Reaction reaction, const Loadout& loadout)
    {
        return static_cast<std::int32_t>(reaction) * 1000 +
               static_cast<std::int32_t>(loadout.right) * 16 +
               static_cast<std::int32_t>(loadout.left);
    }

    Reaction SelectParryReaction(RE::Actor* parryingActor)
    {
        const auto loadout = GetLoadout(parryingActor);
        const auto right = loadout.right;
        const auto left = loadout.left;
        if (right == WeaponClass::KatanaOneHand || left == WeaponClass::KatanaOneHand ||
            right == WeaponClass::KatanaTwoHand || left == WeaponClass::KatanaTwoHand) {
            return Reaction::ParryStanding;
        }
        const bool swordAndSword = right == WeaponClass::Sword && left == WeaponClass::Sword;
        const bool swordAndDagger =
            (right == WeaponClass::Sword && left == WeaponClass::Dagger) ||
            (right == WeaponClass::Dagger && left == WeaponClass::Sword);
        return (swordAndSword || swordAndDagger)
            ? Reaction::ParryStanding : Reaction::ParryKnockdown;
    }

    void ResetFollowup(RE::Actor* reactionTarget)
    {
        if (!reactionTarget) {
            return;
        }
        // Only stagger-stop events close an active follow-up. Ordinary
        // block-stop events must not erase the block-slide window.
        std::int32_t current = 0;
        reactionTarget->GetGraphVariableInt(kFollowupVariable, current);
        reactionTarget->SetGraphVariableInt(kFollowupVariable, 0);
        if (Settings::debugLogging && current != 0) {
            logger::info("[FHB FOLLOWUP] STAGGER STOP actor={} cleared={}",
                reactionTarget->GetName(), current);
        }
    }

    bool Signal(RE::Actor* reactionTarget, RE::Actor* source, Reaction reaction, bool effectiveBlock)
    {
        if (!reactionTarget || !source || reactionTarget == source) {
            return false;
        }

        const auto loadout = GetLoadout(source);
        const auto state = ResolveState(reaction, loadout);
        if (!reactionTarget->SetGraphVariableInt(kReactionVariable, state)) {
            logger::warn("[FHB WEAPON REACTION] {} missing int graph variable {}",
                reactionTarget->GetName(), kReactionVariable);
            return false;
        }

        // The hit directly assigns the defender's follow-up. No pending
        // queue or second activation event: the player's animation reads
        // this value on its current target whenever it checks conditions.
        const auto followupType = GetFollowupType(reaction, effectiveBlock);
        if (!reactionTarget->SetGraphVariableInt(kFollowupVariable, followupType)) {
            logger::warn("[FHB FOLLOWUP] {} missing int graph variable {}",
                reactionTarget->GetName(), kFollowupVariable);
        }

        const auto handle = reactionTarget->GetHandle();
        const auto* tasks = SKSE::GetTaskInterface();
        if (!handle || !tasks) {
            reactionTarget->SetGraphVariableInt(kReactionVariable, 0);
            reactionTarget->SetGraphVariableInt(kFollowupVariable, 0);
            return false;
        }

        const auto actorID = reactionTarget->GetFormID();
        std::uint64_t generation;
        {
            std::scoped_lock lock(resetMutex);
            generation = ++nextGeneration;
            resetGenerations[actorID] = generation;
        }

        logger::info("[FHB WEAPON REACTION] target={} type={} right={} left={} state={}",
            reactionTarget->GetName(), static_cast<std::int32_t>(reaction),
            static_cast<std::int32_t>(loadout.right),
            static_cast<std::int32_t>(loadout.left), state);
        if (Settings::debugLogging) {
            logger::info("[FHB FOLLOWUP] ASSIGNED actor={} reaction={} effectiveBlock={} type={}",
                reactionTarget->GetName(), static_cast<std::int32_t>(reaction), effectiveBlock, followupType);
        }

        std::thread([handle, actorID, generation, state, tasks]() {
            std::this_thread::sleep_for(kReactionSignalDuration);
            tasks->AddTask([handle, actorID, generation, state]() {
                {
                    std::scoped_lock lock(resetMutex);
                    const auto it = resetGenerations.find(actorID);
                    if (it == resetGenerations.end() || it->second != generation) {
                        return;
                    }
                    resetGenerations.erase(it);
                }
                if (auto actor = handle.get()) {
                    std::int32_t current = 0;
                    if (actor->GetGraphVariableInt(kReactionVariable, current) && current == state) {
                        actor->SetGraphVariableInt(kReactionVariable, 0);
                    }
                }
            });
        }).detach();
        return true;
    }
}
