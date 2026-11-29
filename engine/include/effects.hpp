#pragma once
#include "combat.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace dcdc {
// The damage context of one root hit: the flat total the caller gathered plus every modifier
// instance that applies to the hit. The resolver sorts the instances itself, so the caller's
// gather order never changes a result.
struct DamageBuild {
    // Sum of the flat sources: the character's passives, the profile levels and the run's
    // sharpen bonus.
    int flat_bonus = 0;
    // Modifier instances of the active weapon, the actor and its passives.
    std::vector<ModifierInstance> modifiers;
};

// One resolved operation under a root hit: the damage requested for one actor, the health
// actually removed and whether that took the actor from positive health to zero. `applied` is
// the clamped health removed, never the requested damage.
struct EffectOperation {
    Id source = 0;              // attacker of the triggering event
    Id target = 0;              // victim of this operation
    Id trigger_instance = 0;    // 0 for the root operation
    std::string trigger_definition;
    long long requested = 0;    // damage after every modifier
    long long applied = 0;      // health actually removed
    bool defeated = false;      // this operation caused a positive-to-zero transition
    bool skipped_dead = false;  // the target was already dead; nothing was applied
};

// Result of one root hit. A content failure (arithmetic overflow, a non-positive denominator
// or the 256-operation root limit) sets ok to false and carries root and trigger provenance.
// The caller must abort the run instead of continuing with truncated work.
struct EffectResolution {
    bool ok = true;
    std::string error;
    std::size_t operations = 0;  // processed operations, the root included
    std::vector<EffectOperation> log;
};

// Install the named trigger definitions on one owner, allocating stable run-local instance IDs
// from `next_instance_id` (monotonic and never reused). Unknown definitions are skipped;
// content validation rejects them before a run starts. Installation happens once per actor,
// never per hit.
void install_triggers(const Catalogue& catalogue, Id owner,
                      const std::vector<std::string>& definitions, Id& next_instance_id,
                      std::vector<TriggerInstance>& out);
// Install the named modifier definitions on one owner, in declared order.
void install_modifiers(const Catalogue& catalogue, Id owner,
                       const std::vector<std::string>& definitions, Id& next_instance_id,
                       std::vector<ModifierInstance>& out);

// Resolve one hit together with every operation it triggers on the same world.
//
// Damage: the base starts the value, every flat instance adds to it, then every multiplier
// instance applies in ascending instance ID order. Each multiplier step multiplies before
// dividing and truncates toward zero, so the result depends only on instance IDs, never on the
// order the caller gathered them in. The value is clamped to zero once, after the last
// multiplier.
//
// Matching: a hit fires `hit_dealt` triggers owned by its attacker and `hit_taken` triggers
// owned by its victim, merged in ascending instance ID order. A positive-to-zero transition
// fires `defeat_dealt` and `defeat_taken` the same way, exactly once per transition. A
// zero-damage hit still matches. A target that is already dead is skipped and fires nothing.
//
// Queue: one FIFO per root. The root resolves first. All hit and defeat triggers matching one
// completed outcome merge in ascending instance ID order. Each child records the trigger instances
// used on its causal path; an instance already on that path does not fire again. A root may process at
// most 256 operations including itself; the 257th is a content failure. Queued operations
// resolve even when the actor that produced them has since died.
// This is the only resolution entry point: content failures must reach the caller as the
// returned EffectResolution, never be discarded.
EffectResolution resolve_effects(World& world, const Hit& root, const DamageBuild& build);
} // namespace dcdc
