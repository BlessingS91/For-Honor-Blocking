#pragma once

#include <cstdint>

namespace RE {
    class Actor;
}

// Selects short-lived defender animation states only. No weapon damage,
// poise damage, stagger magnitude, perks, or reaction gameplay is applied here.
namespace WeaponStaggerStates {
    enum class Reaction : std::int32_t {
        UnblockableBlocked = 1,
        UnblockableUnblocked = 2,
        ZoneAttack = 3,
        ParryKnockdown = 4,
        ParryStanding = 5
    };

    enum class WeaponClass : std::int32_t {
        Empty = 0,
        Dagger = 1,
        Sword = 2,
        OneHandAxe = 3,
        Mace = 4,
        Greatsword = 5,
        TwoHandAxe = 6,
        Bow = 7,
        Crossbow = 8,
        Staff = 9,
        Unarmed = 10,
        Shield = 11,
        Other = 12,
        KatanaOneHand = 13,
        KatanaTwoHand = 14
    };

    struct Loadout {
        WeaponClass right = WeaponClass::Empty;
        WeaponClass left = WeaponClass::Empty;
    };

    // Snapshot of the actor whose equipment defines the animation profile.
    // For parries, this is the parrying actor, not the attacker being staggered.
    Loadout GetLoadout(RE::Actor* source);

    // Stable infrastructure encoding only:
    // reaction * 1000 + rightWeapon * 16 + leftWeapon.
    std::int32_t ResolveState(Reaction reaction, const Loadout& loadout);

    // Sword/sword, sword/dagger, and any recognized 1H/2H katana produce a
    // standing heavy-stagger parry. All other weapon loadouts knock down.
    Reaction SelectParryReaction(RE::Actor* parryingActor);

    // Writes StaggerReactionFHB (weapon-specific animation reaction) and
    // FollowupFHB (1 regular unblockable, 2 zone, 3 parry, 4 block-slide)
    // directly to the defender on hit. Normal block and AllBlockFHB both
    // count as effective blocking for the follow-up. The reaction auto-
    // clears after 1 second; only stagger-stop clears the follow-up.
    // For zone attacks, effectiveBlock does not change the 3xxx reaction.
    bool Signal(RE::Actor* reactionTarget, RE::Actor* source, Reaction reaction,
                bool effectiveBlock = false);

    // Called by staggerStop / SBF_StaggerStop only. Block-stop never clears it.
    void ResetFollowup(RE::Actor* reactionTarget);
}
