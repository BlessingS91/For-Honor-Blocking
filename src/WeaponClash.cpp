#include "WeaponClash.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "RE/B/BGSAttackData.h"
#include "RE/H/HighProcessData.h"
#include "Gameplay.h"
#include "Settings.h"
#include "logger.h"

namespace {
    using Clock = std::chrono::steady_clock;

    constexpr auto kClashCooldown = std::chrono::milliseconds(350);
    constexpr float kMutualClashWindow = 20.0f;
    constexpr float kWeaponTierAdvantage = 15.0f;
    constexpr float kPowerAttackMultiplier = 1.5f;

    enum class WeaponTier : int { DaggerOrUnarmed = 0, OneHanded = 1, TwoHanded = 2 };

    struct ClashScore {
        float base = 0.0f;
        WeaponTier tier = WeaponTier::DaggerOrUnarmed;
        bool powerAttack = false;

        float Adjusted() const {
            const float score = base + static_cast<float>(tier) * kWeaponTierAdvantage;
            return score * (powerAttack ? kPowerAttackMultiplier : 1.0f);
        }
    };

    std::mutex clashMutex;
    std::unordered_map<std::uint64_t, Clock::time_point> lastClashes;

    // Read the current attack data, independently for both participants.
    // Missing attack data contributes no power attack bonus.
    bool IsPowerAttack(RE::Actor* actor) {
        if (!actor) {
            return false;
        }

        const auto* high = actor->GetHighProcess();
        return high && high->attackData &&
               high->attackData->data.flags.any(RE::AttackData::AttackFlag::kPowerAttack);
    }

    // Base score = current weapon skill + current Block skill.
    // Unarmed uses One-Handed as a proxy because Skyrim has no unarmed skill.
    bool GetClashScore(RE::Actor* actor, ClashScore& score) {
        if (!actor) {
            return false;
        }

        auto* avOwner = actor->AsActorValueOwner();
        if (!avOwner) {
            return false;
        }

        auto* right = actor->GetEquippedObject(false);
        auto* left = actor->GetEquippedObject(true);
        auto* weapon = right ? right->As<RE::TESObjectWEAP>() : nullptr;

        // Preserve right-hand priority, falling back to the left-hand weapon.
        if (!weapon && left) {
            weapon = left->As<RE::TESObjectWEAP>();
        }

        RE::ActorValue weaponSkill = RE::ActorValue::kOneHanded;

        if (!weapon) {
            // At least one empty hand is required for the unarmed fallback.
            if (right && left) {
                return false;
            }
            score.tier = WeaponTier::DaggerOrUnarmed;
        } else {
            switch (weapon->GetWeaponType()) {
                case RE::WEAPON_TYPE::kHandToHandMelee:
                case RE::WEAPON_TYPE::kOneHandDagger:
                    score.tier = WeaponTier::DaggerOrUnarmed;
                    break;

                case RE::WEAPON_TYPE::kOneHandSword:
                case RE::WEAPON_TYPE::kOneHandAxe:
                case RE::WEAPON_TYPE::kOneHandMace:
                    score.tier = WeaponTier::OneHanded;
                    break;

                case RE::WEAPON_TYPE::kTwoHandSword:
                case RE::WEAPON_TYPE::kTwoHandAxe:
                    score.tier = WeaponTier::TwoHanded;
                    weaponSkill = RE::ActorValue::kTwoHanded;
                    break;

                default:
                    return false;
            }
        }

        score.base = avOwner->GetActorValue(weaponSkill) + avOwner->GetActorValue(RE::ActorValue::kBlock);
        score.powerAttack = IsPowerAttack(actor);
        return true;
    }

    // Parry and unblockable attacks are managed by their own combat systems.
    // Weapon clashes must never interrupt either state.
    bool IsClashImmune(RE::Actor* actor) {
        if (!actor) {
            return false;
        }

        std::int32_t parryActive = 0;
        std::int32_t parryWindow = 0;
        std::int32_t unblockable = 0;

        actor->GetGraphVariableInt("ParryActiveFHB", parryActive);
        actor->GetGraphVariableInt("ParryWindowFHB", parryWindow);
        actor->GetGraphVariableInt("UnblockableFHB", unblockable);

        return parryActive == 1 || parryWindow == 1 || unblockable == 1;
    }

    bool CanTriggerClash(RE::Actor* actorA, RE::Actor* actorB) {
        const auto idA = actorA->GetFormID();
        const auto idB = actorB->GetFormID();
        const auto lowID = std::min(idA, idB);
        const auto highID = std::max(idA, idB);
        const std::uint64_t pairID = (static_cast<std::uint64_t>(lowID) << 32) | highID;

        const auto now = Clock::now();
        std::scoped_lock lock(clashMutex);

        const auto it = lastClashes.find(pairID);
        if (it != lastClashes.end() && now - it->second < kClashCooldown) {
            return false;
        }

        lastClashes[pairID] = now;
        return true;
    }
}

PRECISION_API::WeaponCollisionCallbackReturn WeaponClash::OnWeaponCollision(
    const PRECISION_API::PrecisionHitData& hitData) {
    PRECISION_API::WeaponCollisionCallbackReturn result{};

    auto* actorA = hitData.attacker;
    auto* actorB = hitData.target ? hitData.target->As<RE::Actor>() : nullptr;

    if (!actorA || !actorB || actorA == actorB || actorA->IsDead() || actorB->IsDead() || actorA->IsDisabled() ||
        actorB->IsDisabled()) {
        return result;
    }

    // Weapon clashes require hostility between the two actors.
    // Ignore friendly and neutral weapon collisions.
    if (!actorA->IsHostileToActor(actorB) && !actorB->IsHostileToActor(actorA)) {
        return result;
    }

    // Either special state makes the entire collision ineligible for a clash.
    // Do not apply recoil or consume the normal clash cooldown.
    if (IsClashImmune(actorA) || IsClashImmune(actorB)) {
        return result;
    }

    ClashScore scoreA;
    ClashScore scoreB;

    if (!GetClashScore(actorA, scoreA) || !GetClashScore(actorB, scoreB)) {
        return result;
    }

    if (!CanTriggerClash(actorA, actorB)) {
        return result;
    }

    const float adjustedA = scoreA.Adjusted();
    const float adjustedB = scoreB.Adjusted();
    const float difference = adjustedA - adjustedB;

    // Within 20 adjusted points (including equality): both actors recoil.
    if (std::abs(difference) <= kMutualClashWindow) {
        Gameplay::ApplyLargeStagger(actorA, actorB);
        Gameplay::ApplyLargeStagger(actorB, actorA);

        if (Settings::debugLogging) {
            logger::info(
                "[WEAPON CLASH] Mutual LARGE recoil | {} base={:.1f} tier={} power={} adjusted={:.1f} | "
                "{} base={:.1f} tier={} power={} adjusted={:.1f}",
                actorA->GetName(), scoreA.base, static_cast<int>(scoreA.tier), scoreA.powerAttack, adjustedA,
                actorB->GetName(), scoreB.base, static_cast<int>(scoreB.tier), scoreB.powerAttack, adjustedB);
        }

        return result;
    }

    // Outside the clash window, only the lower adjusted score recoils.
    const bool actorAWins = difference > 0.0f;
    auto* winner = actorAWins ? actorA : actorB;
    auto* loser = actorAWins ? actorB : actorA;
    const float winningScore = actorAWins ? adjustedA : adjustedB;
    const float losingScore = actorAWins ? adjustedB : adjustedA;

    Gameplay::ApplyLargeStagger(loser, winner);

    if (Settings::debugLogging) {
        const auto& winnerScore = actorAWins ? scoreA : scoreB;
        const auto& loserScore = actorAWins ? scoreB : scoreA;
        logger::info("[WEAPON CLASH] Winner={} (power={} adjusted {:.1f}) | Loser={} (power={} adjusted {:.1f}) | LARGE recoil",
                     winner->GetName(), winnerScore.powerAttack, winningScore,
                     loser->GetName(), loserScore.powerAttack, losingScore);
    }

    return result;
}

void WeaponClash::Install(SKSE::PluginHandle pluginHandle, PRECISION_API::IVPrecision2* precisionAPI) {
    if (!precisionAPI) {
        logger::error("[WEAPON CLASH] Precision API unavailable");
        return;
    }

    PRECISION_API::WeaponCollisionCallback callback = OnWeaponCollision;
    const auto result = precisionAPI->AddWeaponWeaponCollisionCallback(pluginHandle, std::move(callback));

    if (result != PRECISION_API::APIResult::OK) {
        logger::error("[WEAPON CLASH] Failed to register callback. Result={}", static_cast<int>(result));
        return;
    }

    logger::info("[WEAPON CLASH] Precision collision callback registered successfully");
}
