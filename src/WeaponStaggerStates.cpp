#include "WeaponStaggerStates.h"

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

#include <chrono>
#include <cstdint>
#include <thread>

#include "Settings.h"
#include "logger.h"

namespace {
    constexpr const char* kReactionVariable = "StaggerReactionFHB";

    void CastSelfSpell(RE::Actor* actor, const char* plugin, std::uint32_t id, bool optional)
    {
        if (!actor || id == 0) return;
        auto* dataHandler = RE::TESDataHandler::GetSingleton();
        auto* spell = dataHandler ? dataHandler->LookupForm<RE::SpellItem>(id, plugin) : nullptr;
        if (!spell) {
            if (optional) {
                logger::info("[FHB STAGGER SPELL] Optional form unavailable plugin={} local={:03X}", plugin, id);
            } else {
                logger::warn("[FHB STAGGER SPELL] Missing native form plugin={} local={:03X}", plugin, id);
            }
            return;
        }
        auto* caster = actor->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
        if (!caster) {
            logger::warn("[FHB STAGGER SPELL] No instant caster actor={:08X} plugin={} local={:03X}",
                actor->GetFormID(), plugin, id);
            return;
        }
        caster->CastSpellImmediate(spell, false, actor, 1.0f, false, 0.0f, actor);
        logger::info("[FHB STAGGER SPELL] Submitted actor={:08X} plugin={} local={:03X} full={:08X}",
            actor->GetFormID(), plugin, id, spell->GetFormID());
    }

    // Use the equipped weapon's keyword rather than its display name;
    // localization and custom names should not affect parry classification.
    bool HasKatanaKeyword(RE::TESObjectWEAP* weapon)
    {
        return weapon && weapon->HasKeywordByEditorID("WeapTypeKatana");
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

    // The animation event is authoritative. Each spell lookup/cast is independent:
    // a missing native form must not prevent the optional Balance Patch cast.
    void CastStaggerSpell(RE::Actor* reactionTarget, std::uint32_t spellID)
    {
        if (!reactionTarget) {
            logger::warn("[FHB STAGGER SPELL] No reaction target for {:03X}", spellID);
            return;
        }
        const auto handle = reactionTarget->GetHandle();
        const auto* tasks = SKSE::GetTaskInterface();
        if (!handle || !tasks) {
            logger::warn("[FHB STAGGER SPELL] Cannot queue actor={:08X} spell={:03X}",
                reactionTarget->GetFormID(), spellID);
            return;
        }

        tasks->AddTask([handle, spellID, tasks]() {
            auto actor = handle.get();
            if (!actor) {
                logger::warn("[FHB STAGGER SPELL] Actor handle expired for {:03X}", spellID);
                return;
            }
            auto* dataHandler = RE::TESDataHandler::GetSingleton();
            auto* caster = actor->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            if (!dataHandler || !caster) {
                logger::warn("[FHB STAGGER SPELL] Cannot cast actor={:08X} spell={:03X} dataHandler={} caster={}",
                    actor->GetFormID(), spellID, dataHandler != nullptr, caster != nullptr);
                return;
            }

            const auto castSelf = [&](const char* plugin, std::uint32_t id, bool optional) {
                CastSelfSpell(actor.get(), plugin, id, optional);
            };

            // The event ID selects exactly one spell bundle. Form IDs are local
            // to their own plugin; each lookup is independent.
            switch (spellID) {
            case 0x81A:  // Block slide (actual block or all-block stagger).
                castSelf("For Honor Blocking.esp", 0x81A, false);
                castSelf("For Honor Balance Patch.esp", 0x879, true);
                // Only the new, separate Reforged cooldown is delayed.
                // Do not schedule anything if the optional spell is unavailable.
                if (dataHandler->LookupForm<RE::SpellItem>(0x610, "For Honor Balance Patch.esp")) {
                    std::thread([handle, tasks]() {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                        tasks->AddTask([handle]() {
                            if (auto target = handle.get()) {
                                CastSelfSpell(target.get(), "For Honor Balance Patch.esp", 0x610, true);
                            }
                        });
                    }).detach();
                }
                break;
            case 0x81D:  // Unblockable knockdown.
                castSelf("For Honor Blocking.esp", 0x81D, false);
                castSelf("For Honor Balance Patch.esp", 0x81A, true);
                // Delay only the stumble knockdown self cooldown; follow-up stays immediate.
                if (dataHandler->LookupForm<RE::SpellItem>(0x8BA, "For Honor Balance Patch.esp")) {
                    std::thread([handle, tasks]() {
                        std::this_thread::sleep_for(std::chrono::milliseconds(3300));
                        tasks->AddTask([handle]() {
                            if (auto target = handle.get()) {
                                CastSelfSpell(target.get(), "For Honor Balance Patch.esp", 0x8BA, true);
                            }
                        });
                    }).detach();
                }
                break;
            case 0x818:  // Parry knockdown.
                castSelf("For Honor Blocking.esp", 0x818, false);
                castSelf("For Honor Balance Patch.esp", 0x86D, true);
                // Delay only the parry knockdown self cooldown; follow-up stays immediate.
                if (dataHandler->LookupForm<RE::SpellItem>(0x8BB, "For Honor Balance Patch.esp")) {
                    std::thread([handle, tasks]() {
                        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
                        tasks->AddTask([handle]() {
                            if (auto target = handle.get()) {
                                CastSelfSpell(target.get(), "For Honor Balance Patch.esp", 0x8BB, true);
                            }
                        });
                    }).detach();
                }
                break;
            case 0x821:  // Standing parry.
                castSelf("For Honor Blocking.esp", 0x821, false);
                castSelf("For Honor Balance Patch.esp", 0x8B1, true);
                // Standing parry uses the same self cooldown as parry knockdown.
                if (dataHandler->LookupForm<RE::SpellItem>(0x8BB, "For Honor Balance Patch.esp")) {
                    std::thread([handle, tasks]() {
                        std::this_thread::sleep_for(std::chrono::milliseconds(2300));
                        tasks->AddTask([handle]() {
                            if (auto target = handle.get()) {
                                CastSelfSpell(target.get(), "For Honor Balance Patch.esp", 0x8BB, true);
                            }
                        });
                    }).detach();
                }
                break;
            default:
                logger::warn("[FHB STAGGER SPELL] Unknown event spell {:03X}", spellID);
                break;
            }
        });
    }

    bool Signal(RE::Actor* reactionTarget, RE::Actor* source, Reaction reaction, bool /*effectiveBlock*/)
    {
        if (!reactionTarget || !source || reactionTarget == source) return false;
        const auto loadout = GetLoadout(source);
        const auto state = ResolveState(reaction, loadout);
        if (!reactionTarget->SetGraphVariableInt(kReactionVariable, state)) {
            logger::warn("[FHB WEAPON REACTION] {} missing int graph variable {}",
                reactionTarget->GetName(), kReactionVariable);
            return false;
        }
        if (Settings::debugLogging) {
            logger::info("[FHB WEAPON REACTION] target={} type={} state={}",
                reactionTarget->GetName(), static_cast<std::int32_t>(reaction), state);
        }
        return true;
    }
}
