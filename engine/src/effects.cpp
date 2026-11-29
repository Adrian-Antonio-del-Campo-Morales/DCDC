#include "effects.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace dcdc {
namespace {

// Content numbers stay small. Every intermediate is bounded so arithmetic overflow is reported
// as a content failure instead of wrapping around silently.
constexpr long long kMaxMagnitude = 1'000'000'000'000'000LL;
// One root may process this many operations, its own included.
constexpr std::size_t kOperationLimit = 256;

bool checked_add(long long a, long long b, long long& out) {
    if (b > 0 && a > kMaxMagnitude - b) return false;
    if (b < 0 && a < -kMaxMagnitude - b) return false;
    out = a + b;
    return true;
}

bool checked_mul(long long a, long long b, long long& out) {
    if (a == 0 || b == 0) {
        out = 0;
        return true;
    }
    const long long magnitude_a = a < 0 ? -a : a;
    const long long magnitude_b = b < 0 ? -b : b;
    if (magnitude_a > kMaxMagnitude / magnitude_b) return false;
    out = a * b;
    return out >= -kMaxMagnitude && out <= kMaxMagnitude;
}

struct DamageOutcome {
    bool ok = true;
    std::string error;
    long long damage = 0;
};

std::string describe_modifier(const ModifierInstance& modifier) {
    return "modifier '" + modifier.definition + "' (instance " +
           std::to_string(modifier.instance_id) + ")";
}

// Flat adjustments first, then multipliers in ascending source instance order. Each multiplier
// step multiplies before dividing and truncates toward zero; the clamp happens once, at the
// end. Example: base 5 and a flat 2 resolve to 7, then instance 10 with 1/2 gives 3 and
// instance 20 with 3 gives 9. Swapping the instance IDs gives 21 and then 10.
DamageOutcome compute_damage(long long base_damage, long long context_flat_bonus,
                             const std::vector<ModifierInstance>& modifiers) {
    DamageOutcome result;
    std::vector<const ModifierInstance*> ordered;
    ordered.reserve(modifiers.size());
    for (const ModifierInstance& modifier : modifiers) ordered.push_back(&modifier);
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const ModifierInstance* a, const ModifierInstance* b) {
                         return a->instance_id < b->instance_id;
                     });

    long long value = base_damage;
    // The caller's flat total (passives, profile levels, sharpen) is a flat adjustment like
    // any other and therefore lands before the first multiplier.
    if (!checked_add(value, context_flat_bonus, value)) {
        result.ok = false;
        result.error = "flat adjustment overflow from the damage context";
        return result;
    }
    for (const ModifierInstance* modifier : ordered) {
        if (modifier->kind != ModifierKind::flat) continue;
        if (!checked_add(value, modifier->flat, value)) {
            result.ok = false;
            result.error = "flat adjustment overflow from " + describe_modifier(*modifier);
            return result;
        }
    }
    for (const ModifierInstance* modifier : ordered) {
        if (modifier->kind != ModifierKind::multiplier) continue;
        if (modifier->denominator <= 0) {
            result.ok = false;
            result.error =
                describe_modifier(*modifier) + " has a non-positive multiplier denominator";
            return result;
        }
        long long scaled = 0;
        if (!checked_mul(value, modifier->numerator, scaled)) {
            result.ok = false;
            result.error = "multiplier overflow from " + describe_modifier(*modifier);
            return result;
        }
        value = scaled / modifier->denominator; // truncates toward zero
    }
    if (value < 0) value = 0;
    result.damage = value;
    return result;
}

} // namespace

void install_triggers(const Catalogue& catalogue, Id owner,
                      const std::vector<std::string>& definitions, Id& next_instance_id,
                      std::vector<TriggerInstance>& out) {
    for (const std::string& definition : definitions) {
        const TriggerDefinition* found = find_trigger(catalogue, definition);
        if (found == nullptr) continue; // content validation rejects unknown references
        TriggerInstance instance;
        instance.instance_id = next_instance_id++;
        instance.owner = owner;
        instance.definition = found->id;
        instance.event = found->event;
        instance.target = found->target;
        instance.damage = found->damage;
        out.push_back(instance);
    }
}

void install_modifiers(const Catalogue& catalogue, Id owner,
                       const std::vector<std::string>& definitions, Id& next_instance_id,
                       std::vector<ModifierInstance>& out) {
    for (const std::string& definition : definitions) {
        const ModifierDefinition* found = find_modifier(catalogue, definition);
        if (found == nullptr) continue; // content validation rejects unknown references
        ModifierInstance instance;
        instance.instance_id = next_instance_id++;
        instance.owner = owner;
        instance.definition = found->id;
        instance.kind = found->kind;
        instance.flat = found->flat;
        instance.numerator = found->numerator;
        instance.denominator = found->denominator;
        out.push_back(instance);
    }
}

EffectResolution resolve_effects(World& world, const Hit& root, const DamageBuild& build) {
    EffectResolution resolution;
    const std::string root_definition = root.definition.empty() ? std::string("hit") : root.definition;

    // One queued operation. `attacker` and `victim` are the roles of the event that produced
    // it, so a trigger can address either side. `used` holds the trigger instances already
    // fired on this causal path, which is what stops cycles.
    struct Pending {
        Id attacker = 0;
        Id victim = 0;
        long long base_damage = 0;
        long long flat_bonus = 0;
        const std::vector<ModifierInstance>* modifiers = nullptr;
        std::vector<Id> used;
        Id trigger_instance = 0;
        std::string trigger_definition;
        std::string path;
    };

    auto failure = [&](const std::string& detail, const Pending& operation) {
        resolution.ok = false;
        resolution.error = "effects: " + detail + "; root '" + root_definition + "'";
        if (operation.trigger_instance != 0) {
            resolution.error += " via trigger '" + operation.trigger_definition + "' (instance " +
                                std::to_string(operation.trigger_instance) + ")";
        } else {
            resolution.error += " at the root operation";
        }
        if (!operation.path.empty()) resolution.error += "; path " + operation.path;
        return resolution;
    };

    std::vector<Pending> queue;
    {
        Pending operation;
        operation.attacker = root.source;
        operation.victim = root.target;
        operation.base_damage = root.base_damage;
        operation.flat_bonus = build.flat_bonus;
        operation.modifiers = &build.modifiers;
        operation.path = "root " + root_definition;
        queue.push_back(std::move(operation));
    }

    const std::vector<ModifierInstance> no_modifiers;

    std::size_t head = 0;
    while (head < queue.size()) {
        // The cap counts the root and every operation popped after it. Failing before 257
        // keeps the accepted maximum at exactly 256.
        if (resolution.operations >= kOperationLimit) {
            return failure("the " + std::to_string(kOperationLimit) +
                               "-operation root limit was exceeded before operation " +
                               std::to_string(resolution.operations + 1),
                           queue[head]);
        }
        Pending operation = std::move(queue[head]);
        ++head;
        ++resolution.operations;

        const auto victim = world.entities.find(operation.victim);
        if (victim == world.entities.end() || victim->second.hp <= 0) {
            // A dead or absent target absorbs the operation: no health, no damage, no trigger.
            EffectOperation skipped;
            skipped.source = operation.attacker;
            skipped.target = operation.victim;
            skipped.trigger_instance = operation.trigger_instance;
            skipped.trigger_definition = operation.trigger_definition;
            skipped.skipped_dead = true;
            resolution.log.push_back(skipped);
            continue;
        }

        const DamageOutcome damage =
            compute_damage(operation.base_damage, operation.flat_bonus,
                           operation.modifiers == nullptr ? no_modifiers : *operation.modifiers);
        if (!damage.ok) return failure(damage.error, operation);

        const long long before = victim->second.hp;
        const long long applied = std::min(damage.damage, before);
        victim->second.hp = static_cast<int>(before - applied);

        EffectOperation record;
        record.source = operation.attacker;
        record.target = operation.victim;
        record.trigger_instance = operation.trigger_instance;
        record.trigger_definition = operation.trigger_definition;
        record.requested = damage.damage;
        record.applied = applied;
        record.defeated = before > 0 && victim->second.hp == 0;
        resolution.log.push_back(record);
        const bool defeated = record.defeated;

        // Merge all matching hit and defeat triggers in one stable instance-ID order, regardless
        // of event type. A self-inflicted operation matches both roles, but an
        // instance has exactly one event, so no instance can be queued twice.
        auto enqueue = [&]() {
            std::vector<const TriggerInstance*> matching;
            const auto attacker = world.entities.find(operation.attacker);
            if (attacker != world.entities.end()) {
                for (const TriggerInstance& trigger : attacker->second.triggers) {
                    if (trigger.event == TriggerEvent::hit_dealt ||
                        (defeated && trigger.event == TriggerEvent::defeat_dealt)) {
                        matching.push_back(&trigger);
                    }
                }
            }
            const auto target = world.entities.find(operation.victim);
            if (target != world.entities.end()) {
                for (const TriggerInstance& trigger : target->second.triggers) {
                    if (trigger.event == TriggerEvent::hit_taken ||
                        (defeated && trigger.event == TriggerEvent::defeat_taken)) {
                        matching.push_back(&trigger);
                    }
                }
            }
            std::stable_sort(matching.begin(), matching.end(),
                             [](const TriggerInstance* a, const TriggerInstance* b) {
                                 return a->instance_id < b->instance_id;
                             });
            for (const TriggerInstance* trigger : matching) {
                if (std::find(operation.used.begin(), operation.used.end(),
                              trigger->instance_id) != operation.used.end()) {
                    continue; // this instance already fired on this causal path
                }
                Pending child;
                // The trigger's owner produces this operation, even when the owner has already
                // been killed by the event that fired the trigger.
                child.attacker = trigger->owner;
                child.victim = trigger->target == EffectTarget::event_source ? operation.attacker
                                                                            : operation.victim;
                child.base_damage = trigger->damage;
                child.flat_bonus = 0;
                child.modifiers = nullptr; // fixed child damage never re-applies the root build
                child.used = operation.used;
                child.used.push_back(trigger->instance_id);
                child.trigger_instance = trigger->instance_id;
                child.trigger_definition = trigger->definition;
                child.path = operation.path + " -> " + trigger->definition;
                queue.push_back(std::move(child));
            }
        };

        enqueue();
    }
    return resolution;
}

} // namespace dcdc
