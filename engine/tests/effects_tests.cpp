// Independent verification of the effects milestone against the published production seam.
//
// Ownership: this file, tests/synergy_campaign.cpp, engine/effects-tests.cmake,
// docs/effects-verification.md and .git/effects-test-report.txt belong to the effects test owner.
// Production sources, the existing engine suite and the root/core CMake files are not edited here.
//
// The independent model is deliberately restricted to the real published seam instead of a
// general effect graph:
//
//   * one root operation reaches exactly two actors, `event_source` and `event_target`;
//   * every trigger is owned by one actor, fires on one of the four published events
//     (hit_dealt / hit_taken / defeat_dealt / defeat_taken) and deals its own fixed damage to
//     either `event_source` or `event_target` of the event that fired it;
//   * a child operation never re-applies the root's flat bonus or modifier instances.
//
// This is the same policy engine/include/content.hpp documents, so the reference can be
// translated onto dcdc::World/dcdc::Hit/dcdc::DamageBuild and executed by the real
// resolve_effects(World&, const Hit&, const DamageBuild&). The adapter compares the published
// outcome - every operation's requested and applied damage, defeat and skip flags, the operation
// order with its trigger instance and definition provenance, the operation count and every
// entity's final health - rather than trusting the resolver.
//
// The reference itself keeps the documented arithmetic (flat sources first, then every modifier
// in ascending instance ID order with truncation toward zero after each step, one clamp at the
// end) and the documented queue rules (one FIFO per root, all matching siblings in instance order,
// an instance fires at most once per causal path, at most 256 processed operations including the
// root). tests/synergy_campaign.cpp is included at the bottom of this file and predicts 1,000
// combinations with its own restricted expression and independent path-count arithmetic.
//
// The production header is only used when the build defines DCDC_EFFECTS_HAVE_PRODUCTION (see
// engine/effects-tests.cmake). Without it the hand cases still verify the independent reference,
// the campaign fails as a reference-only checkpoint, and the integration gate reports that the
// real seam is not built.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if defined(DCDC_EFFECTS_HAVE_PRODUCTION)
#include <filesystem>
#include <fstream>

#include "effects.hpp"
#include "run.hpp"
#include "test_arena.hpp"
#endif

namespace dcdc_ref {

// Same intermediate magnitude bound as the production resolver and docs/effects-verification.md:
// 10^15. Anything outside it is reported as a content failure instead of wrapping around
// silently. A smaller bound here would reject operations production accepts.
constexpr long long kMaxMagnitude = 1'000'000'000'000'000LL;
// Per-root operation budget from docs/architecture.md (root included).
constexpr long long kWorkLimit = 256;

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

// Multiplier schema from content.hpp: the numerator is never negative and the denominator is
// positive, so a descriptor outside it is rejected instead of being normalized.
bool valid_multiplier(long long numerator, long long denominator) {
    if (numerator < 0 || numerator > kMaxMagnitude) return false;
    if (denominator <= 0 || denominator > kMaxMagnitude) return false;
    return true;
}

// The four published trigger events and the two published child targets.
enum class TriggerEvent { hit_dealt, hit_taken, defeat_dealt, defeat_taken };
enum class TriggerTarget { event_source, event_target };

const char* event_name(TriggerEvent event) {
    switch (event) {
        case TriggerEvent::hit_dealt: return "hit_dealt";
        case TriggerEvent::hit_taken: return "hit_taken";
        case TriggerEvent::defeat_dealt: return "defeat_dealt";
        case TriggerEvent::defeat_taken: return "defeat_taken";
    }
    return "?";
}

const char* target_name(TriggerTarget target) {
    return target == TriggerTarget::event_source ? "event_source" : "event_target";
}

struct DamageModifier {
    std::string definition;
    bool multiplier = false;
    long long flat = 0;
    long long numerator = 1;
    long long denominator = 1;
    long long instance_id = 0;
};

// A trigger deals exactly its catalogue damage. It never re-applies the root build.
struct Trigger {
    std::string definition;
    TriggerEvent event = TriggerEvent::hit_dealt;
    TriggerTarget target = TriggerTarget::event_target;
    long long damage = 0;
    long long instance_id = 0;
};

struct Entity {
    long long id = 0;
    std::string definition;
    long long hp = 0;
    std::vector<Trigger> triggers;
    std::vector<DamageModifier> modifiers;
};

struct Case {
    std::string name;
    std::uint64_t seed = 0;
    // Declaration order is the install order: triggers first, then modifiers, entity by entity.
    std::vector<Entity> entities;
    long long root_source = 0;
    long long root_target = 0;
    long long root_base_damage = 0;
    long long root_flat_bonus = 0;
    // Modifier instances of the root source gathered into the root DamageBuild, by definition.
    std::vector<std::string> root_modifier_labels;
};

struct DamageOutcome {
    bool ok = true;
    long long damage = 0;
    std::string error;
};

DamageOutcome compute_damage(long long base_damage, long long flat_bonus,
                             const std::vector<DamageModifier>& modifiers) {
    DamageOutcome result;
    if (base_damage < -kMaxMagnitude || base_damage > kMaxMagnitude) {
        result.ok = false;
        result.error = "base damage out of bounds: " + std::to_string(base_damage);
        return result;
    }

    std::vector<const DamageModifier*> ordered;
    ordered.reserve(modifiers.size());
    for (const DamageModifier& modifier : modifiers) ordered.push_back(&modifier);
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const DamageModifier* a, const DamageModifier* b) {
                         return a->instance_id < b->instance_id;
                     });

    long long value = base_damage;
    // The caller's flat total (passives, profile levels, sharpen) lands before every multiplier.
    if (!checked_add(value, flat_bonus, value)) {
        result.ok = false;
        result.error = "flat adjustment overflow from the damage build";
        return result;
    }
    for (const DamageModifier* modifier : ordered) {
        if (modifier->multiplier) continue;
        if (!checked_add(value, modifier->flat, value)) {
            result.ok = false;
            result.error = "flat adjustment overflow from " + modifier->definition + " (instance " +
                           std::to_string(modifier->instance_id) + ")";
            return result;
        }
    }
    for (const DamageModifier* modifier : ordered) {
        if (!modifier->multiplier) continue;
        if (!valid_multiplier(modifier->numerator, modifier->denominator)) {
            result.ok = false;
            result.error = "invalid multiplier " + std::to_string(modifier->numerator) + "/" +
                           std::to_string(modifier->denominator) + " from " +
                           modifier->definition;
            return result;
        }
        long long scaled = 0;
        if (!checked_mul(value, modifier->numerator, scaled)) {
            result.ok = false;
            result.error = "multiplier overflow from " + modifier->definition + " (instance " +
                           std::to_string(modifier->instance_id) + ")";
            return result;
        }
        value = scaled / modifier->denominator; // truncates toward zero, once per modifier
    }
    result.damage = value < 0 ? 0 : value;
    return result;
}

// One processed operation, in the shape the published EffectOperation log reports it. A skipped
// operation is a processed operation: it counts toward the work limit and produces no child.
struct Operation {
    bool skipped = false;
    long long source = 0;
    long long target = 0;
    long long trigger_instance = 0; // 0 at the root
    std::string trigger_definition;
    long long requested = 0;
    long long applied = 0;
    bool defeated = false;
};

struct Outcome {
    bool ok = true;
    std::string error;
    std::vector<Entity> entities;     // final state
    std::vector<Operation> operations; // resolution order
    std::vector<long long> defeats;   // entity IDs in defeat order
    std::vector<long long> blocked;   // reference-only diagnostics: path-local repeats
    long long operation_count = 0;    // processed operations, root included
};

Outcome resolve(const Case& source) {
    Outcome outcome;
    outcome.entities = source.entities;

    std::map<long long, std::size_t> index;
    for (std::size_t i = 0; i < outcome.entities.size(); ++i) {
        const Entity& entity = outcome.entities[i];
        if (entity.id == 0) {
            outcome.ok = false;
            outcome.error = "entity definition " + entity.definition + " uses id 0";
            return outcome;
        }
        if (!index.emplace(entity.id, i).second) {
            outcome.ok = false;
            outcome.error = "duplicate entity id " + std::to_string(entity.id) + " (" +
                            entity.definition + ")";
            return outcome;
        }
    }

    std::set<long long> instances;
    std::set<std::string> definitions;
    for (const Entity& entity : outcome.entities) {
        for (const Trigger& trigger : entity.triggers) {
            if (trigger.instance_id <= 0 || !instances.insert(trigger.instance_id).second) {
                outcome.ok = false;
                outcome.error = "duplicate or missing trigger instance " + trigger.definition;
                return outcome;
            }
            if (!definitions.insert(trigger.definition).second) {
                outcome.ok = false;
                outcome.error = "duplicate effect definition " + trigger.definition;
                return outcome;
            }
        }
        for (const DamageModifier& modifier : entity.modifiers) {
            if (modifier.instance_id <= 0 || !instances.insert(modifier.instance_id).second) {
                outcome.ok = false;
                outcome.error = "duplicate or missing modifier instance " + modifier.definition;
                return outcome;
            }
            if (!definitions.insert(modifier.definition).second) {
                outcome.ok = false;
                outcome.error = "duplicate effect definition " + modifier.definition;
                return outcome;
            }
        }
    }

    const auto root_source = index.find(source.root_source);
    const auto root_target = index.find(source.root_target);
    if (root_source == index.end() || root_target == index.end()) {
        outcome.ok = false;
        outcome.error = "the root hit references an unknown actor";
        return outcome;
    }
    const std::string root_definition = outcome.entities[root_source->second].definition;

    // The root build gathers named modifier instances of the root source. The resolver sorts them
    // by instance ID, so the gather order below never changes a result.
    std::vector<DamageModifier> root_modifiers;
    for (const std::string& label : source.root_modifier_labels) {
        const auto found = std::find_if(
            outcome.entities[root_source->second].modifiers.begin(),
            outcome.entities[root_source->second].modifiers.end(),
            [&label](const DamageModifier& modifier) { return modifier.definition == label; });
        if (found == outcome.entities[root_source->second].modifiers.end()) {
            outcome.ok = false;
            outcome.error = "the root build names unknown modifier " + label;
            return outcome;
        }
        root_modifiers.push_back(*found);
    }

    struct Pending {
        long long attacker = 0;
        long long victim = 0;
        long long base_damage = 0;
        long long flat_bonus = 0;
        const std::vector<DamageModifier>* modifiers = nullptr;
        std::vector<long long> used; // trigger instances already fired on this causal path
        long long trigger_instance = 0;
        std::string trigger_definition;
        std::string path;
    };

    auto failure = [&](const std::string& detail, const Pending& operation) {
        outcome.ok = false;
        outcome.error = "effects: " + detail + "; root '" + root_definition + "'";
        if (operation.trigger_instance != 0) {
            outcome.error += " via trigger '" + operation.trigger_definition + "' (instance " +
                             std::to_string(operation.trigger_instance) + ")";
        } else {
            outcome.error += " at the root operation";
        }
        if (!operation.path.empty()) outcome.error += "; path " + operation.path;
        return outcome;
    };

    std::vector<Pending> queue;
    {
        Pending root;
        root.attacker = source.root_source;
        root.victim = source.root_target;
        root.base_damage = source.root_base_damage;
        root.flat_bonus = source.root_flat_bonus;
        root.modifiers = &root_modifiers;
        root.path = "root " + root_definition;
        queue.push_back(std::move(root));
    }

    const std::vector<DamageModifier> no_modifiers;

    auto enqueue = [&](bool defeated, const Pending& parent) {
        std::vector<std::pair<long long, const Trigger*>> matching;
        const auto attacker = index.find(parent.attacker);
        if (attacker != index.end()) {
            for (const Trigger& trigger : outcome.entities[attacker->second].triggers) {
                const bool matches = trigger.event == TriggerEvent::hit_dealt ||
                                     (defeated && trigger.event == TriggerEvent::defeat_dealt);
                if (matches) matching.emplace_back(parent.attacker, &trigger);
            }
        }
        const auto victim = index.find(parent.victim);
        if (victim != index.end()) {
            for (const Trigger& trigger : outcome.entities[victim->second].triggers) {
                const bool matches = trigger.event == TriggerEvent::hit_taken ||
                                     (defeated && trigger.event == TriggerEvent::defeat_taken);
                if (matches) matching.emplace_back(parent.victim, &trigger);
            }
        }
        std::stable_sort(matching.begin(), matching.end(),
                         [](const std::pair<long long, const Trigger*>& a,
                            const std::pair<long long, const Trigger*>& b) {
                             return a.second->instance_id < b.second->instance_id;
                         });
        for (const auto& entry : matching) {
            const long long owner = entry.first;
            const Trigger& trigger = *entry.second;
            if (std::find(parent.used.begin(), parent.used.end(), trigger.instance_id) !=
                parent.used.end()) {
                // The published resolver drops the repeat silently; this diagnostic is
                // reference-only and never compared against production.
                outcome.blocked.push_back(trigger.instance_id);
                continue;
            }
            Pending child;
            child.attacker = owner;
            child.victim = trigger.target == TriggerTarget::event_source ? parent.attacker
                                                                        : parent.victim;
            child.base_damage = trigger.damage;
            child.flat_bonus = 0;
            child.modifiers = nullptr; // fixed child damage never re-applies the root build
            child.used = parent.used;
            child.used.push_back(trigger.instance_id);
            child.trigger_instance = trigger.instance_id;
            child.trigger_definition = trigger.definition;
            child.path = parent.path + " -> " + trigger.definition;
            queue.push_back(std::move(child));
        }
    };

    std::size_t head = 0;
    while (head < queue.size()) {
        if (outcome.operation_count >= kWorkLimit) {
            return failure("the " + std::to_string(kWorkLimit) +
                               "-operation root limit was exceeded before operation " +
                               std::to_string(outcome.operation_count + 1),
                           queue[head]);
        }
        Pending operation = std::move(queue[head]);
        ++head;
        ++outcome.operation_count;

        const auto victim = index.find(operation.victim);
        if (victim == index.end() || outcome.entities[victim->second].hp <= 0) {
            Operation skipped;
            skipped.skipped = true;
            skipped.source = operation.attacker;
            skipped.target = operation.victim;
            skipped.trigger_instance = operation.trigger_instance;
            skipped.trigger_definition = operation.trigger_definition;
            outcome.operations.push_back(skipped);
            continue;
        }

        const DamageOutcome damage =
            compute_damage(operation.base_damage, operation.flat_bonus,
                           operation.modifiers == nullptr ? no_modifiers : *operation.modifiers);
        if (!damage.ok) return failure(damage.error, operation);

        Entity& target = outcome.entities[victim->second];
        const long long before = target.hp;
        const long long applied = std::min(damage.damage, before);
        target.hp = before - applied;
        const bool defeated = before > 0 && target.hp == 0;

        Operation record;
        record.source = operation.attacker;
        record.target = operation.victim;
        record.trigger_instance = operation.trigger_instance;
        record.trigger_definition = operation.trigger_definition;
        record.requested = damage.damage;
        record.applied = applied;
        record.defeated = defeated;
        outcome.operations.push_back(record);

        if (defeated) {
            outcome.defeats.push_back(operation.victim);
        }
        enqueue(defeated, operation);
    }
    return outcome;
}

// ---------------------------------------------------------------------------------------
// Reporting helpers.
// ---------------------------------------------------------------------------------------

std::string describe_case(const Case& test_case) {
    std::ostringstream out;
    out << "case \"" << test_case.name << "\" seed=0x" << std::hex << test_case.seed << std::dec
        << " actors=[";
    for (std::size_t i = 0; i < test_case.entities.size(); ++i) {
        if (i != 0) out << " | ";
        const Entity& entity = test_case.entities[i];
        out << entity.id << ":" << entity.definition << " hp=" << entity.hp << " triggers=[";
        const std::size_t shown = std::min<std::size_t>(entity.triggers.size(), 6);
        for (std::size_t t = 0; t < shown; ++t) {
            if (t != 0) out << ", ";
            const Trigger& trigger = entity.triggers[t];
            out << trigger.definition << '#' << trigger.instance_id << ' '
                << event_name(trigger.event) << " -> " << target_name(trigger.target) << " dmg"
                << trigger.damage;
        }
        if (entity.triggers.size() > shown) {
            out << ", ... " << (entity.triggers.size() - shown) << " more";
        }
        out << "] modifiers=[";
        for (std::size_t m = 0; m < entity.modifiers.size(); ++m) {
            if (m != 0) out << ' ';
            const DamageModifier& modifier = entity.modifiers[m];
            out << modifier.definition << '#' << modifier.instance_id;
            if (modifier.multiplier) {
                out << " x" << modifier.numerator << '/' << modifier.denominator;
            } else {
                out << (modifier.flat >= 0 ? " +" : " ") << modifier.flat;
            }
        }
        out << ']';
    }
    out << "] root " << test_case.root_source << " -> " << test_case.root_target << " base "
        << test_case.root_base_damage << " flat " << test_case.root_flat_bonus << " build=[";
    for (std::size_t i = 0; i < test_case.root_modifier_labels.size(); ++i) {
        if (i != 0) out << ' ';
        out << test_case.root_modifier_labels[i];
    }
    out << ']';
    return out.str();
}

std::string describe_outcome(const Outcome& outcome) {
    std::ostringstream out;
    out << "operations=" << outcome.operation_count << " ok=" << (outcome.ok ? 1 : 0);
    if (!outcome.error.empty()) out << " error=\"" << outcome.error << '"';
    const std::size_t shown = std::min<std::size_t>(outcome.operations.size(), 12);
    for (std::size_t i = 0; i < shown; ++i) {
        const Operation& operation = outcome.operations[i];
        out << " [#" << i << ' ' << (operation.skipped ? "skipped" : "hit") << " e"
            << operation.source << "->e" << operation.target << " dmg" << operation.requested
            << '/' << operation.applied;
        if (operation.defeated) out << " DEFEAT";
        if (operation.trigger_instance != 0) {
            out << " via " << operation.trigger_definition << '#' << operation.trigger_instance;
        }
        out << ']';
    }
    if (outcome.operations.size() > shown) {
        out << " ... " << (outcome.operations.size() - shown) << " more";
    }
    out << " hp=[";
    for (std::size_t i = 0; i < outcome.entities.size(); ++i) {
        if (i != 0) out << ' ';
        out << outcome.entities[i].id << ':' << outcome.entities[i].hp;
    }
    out << "] defeats=" << outcome.defeats.size() << " blocked=" << outcome.blocked.size();
    return out.str();
}

int g_failures = 0;

void report_failure(const Case& test_case, const Outcome& outcome, const std::string& what,
                    const std::string& detail, int line) {
    std::cerr << "effects_tests.cpp:" << line << ": " << test_case.name
              << ": check failed: " << what << '\n';
    if (!detail.empty()) std::cerr << "  " << detail << '\n';
    std::cerr << "  case: " << describe_case(test_case) << '\n';
    std::cerr << "  outcome: " << describe_outcome(outcome) << '\n';
    ++g_failures;
}

class Checker {
public:
    Checker(const Case& test_case, const Outcome& outcome)
        : test_case_(test_case), outcome_(outcome) {}

    void ok(bool condition, const std::string& what, int line) const {
        if (condition) return;
        report_failure(test_case_, outcome_, what, "", line);
    }

    void eq(long long actual, long long expected, const std::string& what, int line) const {
        if (actual == expected) return;
        report_failure(test_case_, outcome_, what,
                       "actual " + std::to_string(actual) + ", expected " +
                           std::to_string(expected),
                       line);
    }

    void text(const std::string& actual, const std::string& expected, const std::string& what,
              int line) const {
        if (actual == expected) return;
        report_failure(test_case_, outcome_, what,
                       "actual \"" + actual + "\", expected \"" + expected + "\"", line);
    }

    void ids(const std::vector<long long>& actual, const std::vector<long long>& expected,
             const std::string& what, int line) const {
        if (actual == expected) return;
        std::ostringstream detail;
        detail << "actual [";
        for (std::size_t i = 0; i < actual.size(); ++i) {
            if (i != 0) detail << ", ";
            detail << actual[i];
        }
        detail << "], expected [";
        for (std::size_t i = 0; i < expected.size(); ++i) {
            if (i != 0) detail << ", ";
            detail << expected[i];
        }
        detail << ']';
        report_failure(test_case_, outcome_, what, detail.str(), line);
    }

private:
    const Case& test_case_;
    const Outcome& outcome_;
};

#define REF_CHECK(checker, condition) (checker).ok((condition), #condition, __LINE__)
#define REF_EQ(checker, actual, expected) (checker).eq((actual), (expected), #actual, __LINE__)
#define REF_TEXT(checker, actual, expected) \
    (checker).text((actual), (expected), #actual, __LINE__)
#define REF_IDS(checker, actual, expected) (checker).ids((actual), (expected), #actual, __LINE__)

long long hp_of(const Outcome& outcome, long long id) {
    for (const Entity& entity : outcome.entities) {
        if (entity.id == id) return entity.hp;
    }
    return -1;
}

long long skipped_count(const Outcome& outcome) {
    long long count = 0;
    for (const Operation& operation : outcome.operations) {
        if (operation.skipped) ++count;
    }
    return count;
}

std::vector<long long> trigger_sequence(const Outcome& outcome) {
    std::vector<long long> sequence;
    sequence.reserve(outcome.operations.size());
    for (const Operation& operation : outcome.operations) {
        sequence.push_back(operation.trigger_instance);
    }
    return sequence;
}

// ---------------------------------------------------------------------------------------
// Case builders. Instance IDs are assigned in install order: entity by entity in declaration
// order, triggers before modifiers. The adapter installs in the same order, so production
// allocates exactly these run-local instance IDs.
// ---------------------------------------------------------------------------------------

Entity actor(long long id, long long hp) {
    Entity entity;
    entity.id = id;
    entity.definition = "actor_" + std::to_string(id);
    entity.hp = hp;
    return entity;
}

Trigger trigger(const std::string& definition, TriggerEvent event, TriggerTarget target,
                long long damage) {
    Trigger result;
    result.definition = definition;
    result.event = event;
    result.target = target;
    result.damage = damage;
    return result;
}

DamageModifier flat_modifier(const std::string& definition, long long value) {
    DamageModifier modifier;
    modifier.definition = definition;
    modifier.flat = value;
    return modifier;
}

DamageModifier multiplier(const std::string& definition, long long numerator,
                          long long denominator) {
    DamageModifier modifier;
    modifier.definition = definition;
    modifier.multiplier = true;
    if (!valid_multiplier(numerator, denominator)) {
        std::cerr << "effects_tests.cpp: invalid multiplier " << numerator << '/'
                  << denominator << '\n';
        std::abort();
    }
    modifier.numerator = numerator;
    modifier.denominator = denominator;
    return modifier;
}

Case make_case(const std::string& name, std::uint64_t seed = 1) {
    Case test_case;
    test_case.name = name;
    test_case.seed = seed;
    return test_case;
}

bool assign_instance_ids(Case& source) {
    std::set<std::string> definitions;
    long long next = 1;
    for (Entity& entity : source.entities) {
        for (Trigger& trigger_instance : entity.triggers) {
            if (!definitions.insert(trigger_instance.definition).second) {
                std::cerr << "effects_tests.cpp: duplicate effect definition "
                          << trigger_instance.definition << " in " << source.name << '\n';
                return false;
            }
            trigger_instance.instance_id = next++;
        }
        for (DamageModifier& modifier : entity.modifiers) {
            if (!definitions.insert(modifier.definition).second) {
                std::cerr << "effects_tests.cpp: duplicate effect definition "
                          << modifier.definition << " in " << source.name << '\n';
                return false;
            }
            modifier.instance_id = next++;
        }
    }
    return true;
}

// Every root build label must name a modifier of the root source.
void use_all_source_modifiers(Case& source) {
    source.root_modifier_labels.clear();
    for (const Entity& entity : source.entities) {
        if (entity.id != source.root_source) continue;
        for (const DamageModifier& modifier : entity.modifiers) {
            source.root_modifier_labels.push_back(modifier.definition);
        }
    }
}

// ---------------------------------------------------------------------------------------
// Production adapter: translate one Case onto the published seam and execute it.
// ---------------------------------------------------------------------------------------

// One translation of an Operation, so hand cases and the campaign compare the same shape.
struct ProductionRun {
    bool available = false;          // the build defines DCDC_EFFECTS_HAVE_PRODUCTION
    std::string setup_error;         // adapter could not express the case
    bool ok = true;                  // the resolver reported success
    std::string error;               // resolver provenance when !ok
    long long operation_count = 0;
    std::vector<Operation> operations;
    std::map<long long, long long> hp;
};

#if defined(DCDC_EFFECTS_HAVE_PRODUCTION)

dcdc::TriggerEvent production_event(TriggerEvent event) {
    switch (event) {
        case TriggerEvent::hit_dealt: return dcdc::TriggerEvent::hit_dealt;
        case TriggerEvent::hit_taken: return dcdc::TriggerEvent::hit_taken;
        case TriggerEvent::defeat_dealt: return dcdc::TriggerEvent::defeat_dealt;
        case TriggerEvent::defeat_taken: return dcdc::TriggerEvent::defeat_taken;
    }
    return dcdc::TriggerEvent::hit_taken;
}

dcdc::EffectTarget production_target(TriggerTarget target) {
    return target == TriggerTarget::event_source ? dcdc::EffectTarget::event_source
                                                 : dcdc::EffectTarget::event_target;
}

#endif

ProductionRun run_production(const Case& source) {
    ProductionRun result;
#if defined(DCDC_EFFECTS_HAVE_PRODUCTION)
    result.available = true;

    // Content: one catalogue definition per effect definition, keyed by its stable label.
    dcdc::Catalogue catalogue;
    for (const Entity& entity : source.entities) {
        for (const Trigger& trigger_instance : entity.triggers) {
            dcdc::TriggerDefinition definition;
            definition.id = trigger_instance.definition;
            definition.event = production_event(trigger_instance.event);
            definition.target = production_target(trigger_instance.target);
            definition.damage = static_cast<int>(trigger_instance.damage);
            catalogue.triggers[definition.id] = definition;
        }
        for (const DamageModifier& modifier : entity.modifiers) {
            dcdc::ModifierDefinition definition;
            definition.id = modifier.definition;
            definition.kind = modifier.multiplier ? dcdc::ModifierKind::multiplier
                                                  : dcdc::ModifierKind::flat;
            definition.flat = static_cast<int>(modifier.flat);
            definition.numerator = static_cast<int>(modifier.numerator);
            definition.denominator = static_cast<int>(modifier.denominator);
            catalogue.modifiers[definition.id] = definition;
        }
    }

    dcdc::World world;
    for (const Entity& entity : source.entities) {
        dcdc::Entity live;
        live.id = static_cast<dcdc::Id>(entity.id);
        live.definition = entity.definition;
        live.kind = dcdc::ActorKind::enemy; // neither actor kind changes effect resolution
        live.position = dcdc::Tile{0, 0};
        live.hp = static_cast<int>(entity.hp);
        world.entities.emplace(live.id, live);
    }

    // Install every instance in ascending instance ID order with one shared counter, exactly as
    // a run installs its actors, so production allocates the IDs the reference expects.
    struct Install {
        long long instance_id = 0;
        bool is_trigger = false;
        dcdc::Id owner = 0;
        std::string definition;
    };
    std::vector<Install> installs;
    for (const Entity& entity : source.entities) {
        for (const Trigger& trigger_instance : entity.triggers) {
            installs.push_back(Install{trigger_instance.instance_id, true,
                                       static_cast<dcdc::Id>(entity.id),
                                       trigger_instance.definition});
        }
        for (const DamageModifier& modifier : entity.modifiers) {
            installs.push_back(Install{modifier.instance_id, false,
                                       static_cast<dcdc::Id>(entity.id), modifier.definition});
        }
    }
    std::sort(installs.begin(), installs.end(), [](const Install& a, const Install& b) {
        return a.instance_id < b.instance_id;
    });

    dcdc::Id next_instance_id = 1;
    for (const Install& install : installs) {
        if (install.instance_id != static_cast<long long>(next_instance_id)) {
            result.setup_error = "instance IDs must be contiguous from 1; the case uses " +
                                 std::to_string(install.instance_id) + " where " +
                                 std::to_string(next_instance_id) + " was expected";
            return result;
        }
        const auto entity = world.entities.find(install.owner);
        if (entity == world.entities.end()) {
            result.setup_error = "install owner " + std::to_string(install.owner) + " is missing";
            return result;
        }
        if (install.is_trigger) {
            dcdc::install_triggers(catalogue, install.owner, {install.definition},
                                  next_instance_id, entity->second.triggers);
            if (entity->second.triggers.empty() ||
                entity->second.triggers.back().instance_id !=
                    static_cast<dcdc::Id>(install.instance_id)) {
                result.setup_error = "install_triggers did not allocate instance " +
                                     std::to_string(install.instance_id) + " for " +
                                     install.definition;
                return result;
            }
        } else {
            dcdc::install_modifiers(catalogue, install.owner, {install.definition},
                                   next_instance_id, entity->second.modifiers);
            if (entity->second.modifiers.empty() ||
                entity->second.modifiers.back().instance_id !=
                    static_cast<dcdc::Id>(install.instance_id)) {
                result.setup_error = "install_modifiers did not allocate instance " +
                                     std::to_string(install.instance_id) + " for " +
                                     install.definition;
                return result;
            }
        }
    }

    dcdc::DamageBuild build;
    build.flat_bonus = static_cast<int>(source.root_flat_bonus);
    const auto root_entity = world.entities.find(static_cast<dcdc::Id>(source.root_source));
    if (root_entity == world.entities.end()) {
        result.setup_error = "the root source is missing";
        return result;
    }
    // Gather the root build in a rotated order: the resolver sorts by instance ID, so the gather
    // order must never change a result.
    const std::size_t gathered = source.root_modifier_labels.size();
    const std::size_t shift = gathered == 0 ? 0 : static_cast<std::size_t>(source.seed % gathered);
    for (std::size_t i = 0; i < gathered; ++i) {
        const std::string& label = source.root_modifier_labels[(i + shift) % gathered];
        const auto found = std::find_if(
            root_entity->second.modifiers.begin(), root_entity->second.modifiers.end(),
            [&label](const dcdc::ModifierInstance& instance) { return instance.definition == label; });
        if (found == root_entity->second.modifiers.end()) {
            result.setup_error = "the root build names unknown modifier " + label;
            return result;
        }
        build.modifiers.push_back(*found);
    }

    dcdc::Hit root;
    root.source = static_cast<dcdc::Id>(source.root_source);
    root.target = static_cast<dcdc::Id>(source.root_target);
    root.base_damage = static_cast<int>(source.root_base_damage);
    root.definition = root_entity->second.definition;

    const dcdc::EffectResolution resolution = dcdc::resolve_effects(world, root, build);
    result.ok = resolution.ok;
    result.error = resolution.error;
    result.operation_count = static_cast<long long>(resolution.operations);
    result.operations.reserve(resolution.log.size());
    for (const dcdc::EffectOperation& operation : resolution.log) {
        Operation record;
        record.skipped = operation.skipped_dead;
        record.source = static_cast<long long>(operation.source);
        record.target = static_cast<long long>(operation.target);
        record.trigger_instance = static_cast<long long>(operation.trigger_instance);
        record.trigger_definition = operation.trigger_definition;
        record.requested = operation.requested;
        record.applied = operation.applied;
        record.defeated = operation.defeated;
        result.operations.push_back(std::move(record));
    }
    for (const auto& entry : world.entities) {
        result.hp[static_cast<long long>(entry.first)] =
            static_cast<long long>(entry.second.hp);
    }
#else
    (void)source;
#endif
    return result;
}

// Compare the reference outcome with the executed production resolution, field by field.
bool compare_with_production(const Case& source, const Outcome& reference, std::string& detail) {
    const ProductionRun production = run_production(source);
    if (!production.available) {
        detail = "the build does not contain the production seam; configure with "
                 "DCDC_EFFECTS_HAVE_PRODUCTION and the real effects resolver";
        return false;
    }
    if (!production.setup_error.empty()) {
        detail = "the adapter could not express the case: " + production.setup_error;
        return false;
    }
    if (reference.ok != production.ok) {
        detail = "resolver success differs: reference " + std::string(reference.ok ? "ok" : "failed") +
                 (reference.ok ? std::string() : " (\"" + reference.error + "\")") + ", production " +
                 (production.ok ? "ok" : "failed (" + production.error + ")");
        return false;
    }
    if (reference.operation_count != production.operation_count) {
        detail = "operation count differs: reference " +
                 std::to_string(reference.operation_count) + ", production " +
                 std::to_string(production.operation_count);
        return false;
    }
    if (reference.operations.size() != production.operations.size()) {
        detail = "logged operation count differs: reference " +
                 std::to_string(reference.operations.size()) + ", production " +
                 std::to_string(production.operations.size());
        return false;
    }
    for (std::size_t i = 0; i < reference.operations.size(); ++i) {
        const Operation& expected = reference.operations[i];
        const Operation& actual = production.operations[i];
        std::ostringstream mismatch;
        if (expected.skipped != actual.skipped) mismatch << " skipped " << expected.skipped << '/' << actual.skipped;
        if (expected.source != actual.source) mismatch << " source " << expected.source << '/' << actual.source;
        if (expected.target != actual.target) mismatch << " target " << expected.target << '/' << actual.target;
        if (expected.trigger_instance != actual.trigger_instance) {
            mismatch << " trigger_instance " << expected.trigger_instance << '/'
                     << actual.trigger_instance;
        }
        if (expected.trigger_definition != actual.trigger_definition) {
            mismatch << " trigger_definition " << expected.trigger_definition << '/'
                     << actual.trigger_definition;
        }
        if (expected.requested != actual.requested) {
            mismatch << " requested " << expected.requested << '/' << actual.requested;
        }
        if (expected.applied != actual.applied) {
            mismatch << " applied " << expected.applied << '/' << actual.applied;
        }
        if (expected.defeated != actual.defeated) {
            mismatch << " defeated " << expected.defeated << '/' << actual.defeated;
        }
        if (mismatch.str().empty()) continue;
        detail = "operation " + std::to_string(i) + " differs (reference/production):" +
                 mismatch.str();
        return false;
    }
    std::vector<long long> production_defeats;
    for (const Operation& operation : production.operations) {
        if (operation.defeated) production_defeats.push_back(operation.target);
    }
    if (reference.defeats != production_defeats) {
        std::ostringstream text;
        text << "defeats differ: reference [";
        for (std::size_t i = 0; i < reference.defeats.size(); ++i) {
            if (i != 0) text << ", ";
            text << reference.defeats[i];
        }
        text << "], production [";
        for (std::size_t i = 0; i < production_defeats.size(); ++i) {
            if (i != 0) text << ", ";
            text << production_defeats[i];
        }
        text << ']';
        detail = text.str();
        return false;
    }
    for (const Entity& entity : reference.entities) {
        const auto found = production.hp.find(entity.id);
        if (found == production.hp.end()) {
            detail = "production world has no entity " + std::to_string(entity.id);
            return false;
        }
        if (found->second != entity.hp) {
            detail = "actor " + std::to_string(entity.id) + " health differs: reference " +
                     std::to_string(entity.hp) + ", production " +
                     std::to_string(found->second);
            return false;
        }
    }
    return true;
}

#if defined(DCDC_EFFECTS_HAVE_PRODUCTION)
constexpr bool kProductionAdapterConnected = true;
#else
constexpr bool kProductionAdapterConnected = false;
#endif

// Report the production agreement of a hand case. Without the production seam the hand cases
// remain a reference check, and the campaign gate below still fails.
void check_production(const Case& test_case, const Outcome& outcome, int line) {
    if (!kProductionAdapterConnected) return;
    std::string detail;
    if (compare_with_production(test_case, outcome, detail)) return;
    report_failure(test_case, outcome, "production resolver agreement", detail, line);
}

// ---------------------------------------------------------------------------------------
// Hand-calculated cases. Every expectation is derived by hand from the rules documented in
// docs/architecture.md and the published headers, never from engine/src/effects.cpp.
// ---------------------------------------------------------------------------------------

// 1. Flat adjustments are summed before any multiplier: (9 + 3 + 1) * 2 * 3/2 = 39.
//    Applying the flats after the first multiplier gives 33; applying the multipliers first
//    gives 31. Both wrong orders are asserted to differ.
void hand_flat_before_multipliers() {
    Case test_case = make_case("flat adjustments before multipliers");
    test_case.entities.push_back(actor(1, 100));
    test_case.entities.push_back(actor(2, 100));
    test_case.root_source = 1;
    test_case.root_target = 2;
    test_case.root_base_damage = 9;
    test_case.entities[0].modifiers = {
        multiplier("m_double", 2, 1),
        flat_modifier("f_three", 3),
        flat_modifier("f_one", 1),
        multiplier("m_three_halves", 3, 2),
    };
    if (!assign_instance_ids(test_case)) return;
    use_all_source_modifiers(test_case);

    const Outcome outcome = resolve(test_case);
    const Checker checker(test_case, outcome);
    REF_CHECK(checker, outcome.ok);
    if (!outcome.ok) return;
    REF_EQ(checker, outcome.operations.size(), 1);
    REF_EQ(checker, outcome.operations[0].requested, 39);
    REF_EQ(checker, outcome.operations[0].applied, 39);
    REF_EQ(checker, hp_of(outcome, 2), 61);
    REF_EQ(checker, hp_of(outcome, 1), 100);

    const long long flats_after_first_multiplier = (9 * 2 + 3 + 1) * 3 / 2;
    const long long multipliers_before_flats = 9 * 2 * 3 / 2 + 3 + 1;
    REF_EQ(checker, flats_after_first_multiplier, 33);
    REF_EQ(checker, multipliers_before_flats, 31);
    check_production(test_case, outcome, __LINE__);
}

// 2. Each multiplier truncates toward zero before the next one applies: 5 -> 7 -> 10. One
//    rounding of the exact product 45/4 would give 11.
void hand_per_multiplier_truncation() {
    Case test_case = make_case("per-multiplier truncation");
    test_case.entities.push_back(actor(1, 100));
    test_case.entities.push_back(actor(2, 100));
    test_case.root_source = 1;
    test_case.root_target = 2;
    test_case.root_base_damage = 5;
    test_case.entities[0].modifiers = {
        multiplier("m_first", 3, 2),
        multiplier("m_second", 3, 2),
    };
    if (!assign_instance_ids(test_case)) return;
    use_all_source_modifiers(test_case);

    const Outcome outcome = resolve(test_case);
    const Checker checker(test_case, outcome);
    REF_CHECK(checker, outcome.ok);
    if (!outcome.ok) return;
    REF_EQ(checker, outcome.operations[0].requested, 10);
    REF_EQ(checker, hp_of(outcome, 2), 90);

    const long long exact_product_rounded_once = 45 / 4;
    REF_EQ(checker, exact_product_rounded_once, 11);
    REF_CHECK(checker, exact_product_rounded_once != 10);
    check_production(test_case, outcome, __LINE__);
}

// 2b. The intermediate magnitude bound. Production and this reference both accept values up to
//     10^15 and report anything larger as a content failure, so these cases would fail under a
//     smaller reference bound. Every expected value is a hand-computed power of ten built from
//     catalogue-legal multipliers (numerator 0..100, denominator 1):
//
//       base 100, five x100         -> 100 * 100^5 = 10^12  (> 10^9, accepted)
//       base 100, six x100, one x10 -> 100 * 100^6 * 10 = 10^15  (the bound, accepted)
//       the same plus one x2        -> 10^15 * 2 = 2 * 10^15  (rejected at 'm_two')
//
//     The target holds 100 health, so an accepted request is applied as 100 and defeats it.
void hand_arithmetic_boundary() {
    auto power_case = [](const std::string& name, int hundreds, bool times_ten, bool times_two) {
        Case test_case = make_case(name);
        test_case.entities.push_back(actor(1, 100));
        test_case.entities.push_back(actor(2, 100));
        test_case.root_source = 1;
        test_case.root_target = 2;
        test_case.root_base_damage = 100;
        for (int i = 1; i <= hundreds; ++i) {
            test_case.entities[0].modifiers.push_back(
                multiplier("m_hundred_" + std::to_string(i), 100, 1));
        }
        if (times_ten) test_case.entities[0].modifiers.push_back(multiplier("m_ten", 10, 1));
        if (times_two) test_case.entities[0].modifiers.push_back(multiplier("m_two", 2, 1));
        assign_instance_ids(test_case);
        use_all_source_modifiers(test_case);
        return test_case;
    };

    {
        // 10^12 is valid but above the former 10^9 reference bound.
        const Case test_case =
            power_case("intermediate above 10^9 is accepted", 5, false, false);
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations.size(), 1);
        REF_EQ(checker, outcome.operations[0].requested, 1'000'000'000'000LL);
        REF_EQ(checker, outcome.operations[0].applied, 100);
        REF_EQ(checker, outcome.operations[0].defeated, 1);
        REF_EQ(checker, hp_of(outcome, 2), 0);
        check_production(test_case, outcome, __LINE__);
    }
    {
        // Exactly 10^15 is the largest accepted intermediate.
        const Case test_case = power_case("exactly 10^15 is accepted", 6, true, false);
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations.size(), 1);
        REF_EQ(checker, outcome.operations[0].requested, 1'000'000'000'000'000LL);
        REF_EQ(checker, outcome.operations[0].applied, 100);
        REF_EQ(checker, outcome.operations[0].defeated, 1);
        REF_EQ(checker, hp_of(outcome, 2), 0);
        check_production(test_case, outcome, __LINE__);
    }
    {
        // 2 * 10^15 is one step past the bound; the failure names the multiplier and the root.
        const Case test_case = power_case("above 10^15 is rejected", 6, true, true);
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, !outcome.ok);
        REF_EQ(checker, outcome.operation_count, 1);
        REF_EQ(checker, outcome.operations.size(), 0);
        REF_CHECK(checker, outcome.error.find("m_two") != std::string::npos);
        REF_CHECK(checker, outcome.error.find("actor_1") != std::string::npos);
        REF_EQ(checker, hp_of(outcome, 2), 100);
        check_production(test_case, outcome, __LINE__);
    }
}

// 3. Instance order, not vector order, decides the result, because each multiplier truncates
//    immediately: 7 * 1/2 = 3 then * 3 = 9, while 7 * 3 = 21 then / 2 = 10.
//    The DamageBuild.flat_bonus field is a flat source and lands before the multipliers.
void hand_instance_order_decides() {
    auto build_case = [](const std::string& name, bool triple_first) {
        Case test_case = make_case(name);
        test_case.entities.push_back(actor(1, 100));
        test_case.entities.push_back(actor(2, 100));
        test_case.root_source = 1;
        test_case.root_target = 2;
        test_case.root_base_damage = 5;
        test_case.entities[0].modifiers.push_back(flat_modifier("f_two", 2));
        if (triple_first) {
            test_case.entities[0].modifiers.push_back(multiplier("m_triple", 3, 1));
            test_case.entities[0].modifiers.push_back(multiplier("m_half", 1, 2));
        } else {
            test_case.entities[0].modifiers.push_back(multiplier("m_half", 1, 2));
            test_case.entities[0].modifiers.push_back(multiplier("m_triple", 3, 1));
        }
        assign_instance_ids(test_case);
        use_all_source_modifiers(test_case);
        return test_case;
    };

    {
        // Install order f_two#1, m_half#2, m_triple#3: 5 + 2 = 7, 7 / 2 = 3, 3 * 3 = 9.
        const Case test_case = build_case("ascending instance order truncates", false);
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations[0].requested, 9);
        REF_EQ(checker, hp_of(outcome, 2), 91);
        check_production(test_case, outcome, __LINE__);
    }
    {
        // The same sources installed in the other order change the result: 7 * 3 = 21, 21 / 2 = 10.
        const Case test_case = build_case("reversed install order changes the result", true);
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations[0].requested, 10);
        REF_EQ(checker, hp_of(outcome, 2), 90);
        check_production(test_case, outcome, __LINE__);
    }
    {
        // Gather order is irrelevant: the same case with the build labels rotated still gives 9.
        Case test_case = build_case("rotated build order keeps the result", false);
        std::reverse(test_case.root_modifier_labels.begin(),
                     test_case.root_modifier_labels.end());
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations[0].requested, 9);
        check_production(test_case, outcome, __LINE__);
    }
    {
        // DamageBuild.flat_bonus is a flat source: base 5 + 2 = 7, then 1/2 then 3 gives 9.
        Case test_case = make_case("the damage build flat bonus lands before multipliers");
        test_case.entities.push_back(actor(1, 100));
        test_case.entities.push_back(actor(2, 100));
        test_case.root_source = 1;
        test_case.root_target = 2;
        test_case.root_base_damage = 5;
        test_case.root_flat_bonus = 2;
        test_case.entities[0].modifiers = {multiplier("m_half", 1, 2),
                                           multiplier("m_triple", 3, 1)};
        if (!assign_instance_ids(test_case)) return;
        use_all_source_modifiers(test_case);
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations[0].requested, 9);
        check_production(test_case, outcome, __LINE__);
    }
}

// 4. The clamp happens once, after every multiplier, and fractions truncate toward zero.
void hand_clamp_and_fractional_floor() {
    {
        // (2 - 7) * 3 = -15 -> 0: a live target keeps its health and the hit is still recorded.
        Case test_case = make_case("negative adjusted damage clamps to zero");
        test_case.entities.push_back(actor(1, 100));
        test_case.entities.push_back(actor(2, 100));
        test_case.root_source = 1;
        test_case.root_target = 2;
        test_case.root_base_damage = 2;
        test_case.entities[0].modifiers = {flat_modifier("f_minus_seven", -7),
                                           multiplier("m_triple", 3, 1)};
        if (!assign_instance_ids(test_case)) return;
        use_all_source_modifiers(test_case);
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations.size(), 1);
        REF_EQ(checker, outcome.operations[0].requested, 0);
        REF_EQ(checker, outcome.operations[0].applied, 0);
        REF_EQ(checker, hp_of(outcome, 2), 100);
        REF_EQ(checker, outcome.defeats.size(), 0);
        check_production(test_case, outcome, __LINE__);
    }
    {
        // 7 - 2 = 5; 5 * 2/3 = 10/3 = 3.33 -> 3.
        Case test_case = make_case("fractional damage floors");
        test_case.entities.push_back(actor(1, 100));
        test_case.entities.push_back(actor(2, 100));
        test_case.root_source = 1;
        test_case.root_target = 2;
        test_case.root_base_damage = 7;
        test_case.entities[0].modifiers = {flat_modifier("f_minus_two", -2),
                                           multiplier("m_two_thirds", 2, 3)};
        if (!assign_instance_ids(test_case)) return;
        use_all_source_modifiers(test_case);
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations[0].requested, 3);
        REF_EQ(checker, hp_of(outcome, 2), 97);
        check_production(test_case, outcome, __LINE__);
    }
}

// 5. A zero-damage hit still matches the victim's hit_taken triggers and never defeats anyone.
void hand_zero_damage() {
    {
        Case test_case = make_case("zero damage still matches hit_taken");
        test_case.entities.push_back(actor(1, 10));
        test_case.entities.push_back(actor(2, 10));
        test_case.entities[1].triggers.push_back(
            trigger("riposte", TriggerEvent::hit_taken, TriggerTarget::event_source, 2));
        test_case.root_source = 1;
        test_case.root_target = 2;
        test_case.root_base_damage = 3;
        test_case.entities[0].modifiers = {flat_modifier("f_remove_three", -3)};
        if (!assign_instance_ids(test_case)) return;
        use_all_source_modifiers(test_case);

        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations.size(), 2);
        REF_EQ(checker, outcome.operations[0].requested, 0);
        REF_EQ(checker, outcome.operations[0].applied, 0);
        REF_EQ(checker, outcome.operations[0].defeated, 0);
        REF_EQ(checker, outcome.operations[1].source, 2);
        REF_EQ(checker, outcome.operations[1].target, 1);
        REF_EQ(checker, outcome.operations[1].requested, 2);
        REF_EQ(checker, hp_of(outcome, 2), 10);
        REF_EQ(checker, hp_of(outcome, 1), 8);
        REF_EQ(checker, outcome.defeats.size(), 0);
        check_production(test_case, outcome, __LINE__);
    }
    {
        // Zero damage at 1 HP: no defeat, so the boss signature defeat_taken trigger never fires.
        Case test_case = make_case("zero damage cannot defeat");
        test_case.entities.push_back(actor(1, 10));
        test_case.entities.push_back(actor(2, 1));
        test_case.entities[1].triggers.push_back(
            trigger("last_word", TriggerEvent::defeat_taken, TriggerTarget::event_source, 9));
        test_case.root_source = 1;
        test_case.root_target = 2;
        test_case.root_base_damage = 5;
        test_case.entities[0].modifiers = {flat_modifier("f_remove_five", -5)};
        if (!assign_instance_ids(test_case)) return;
        use_all_source_modifiers(test_case);

        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operations.size(), 1);
        REF_EQ(checker, hp_of(outcome, 2), 1);
        REF_EQ(checker, hp_of(outcome, 1), 10);
        REF_EQ(checker, outcome.defeats.size(), 0);
        check_production(test_case, outcome, __LINE__);
    }
}

// 6. Secondary death: the root kills the boss, and the boss's defeat_taken backlash kills the
//    original source. Two actors, two defeats in one chain; no third actor is invented.
void hand_boss_defeat_backlash_kills_source() {
    Case test_case = make_case("boss defeat backlash kills the source");
    test_case.entities.push_back(actor(1, 10));
    test_case.entities.push_back(actor(2, 5));
    test_case.entities[1].triggers.push_back(
        trigger("backlash", TriggerEvent::defeat_taken, TriggerTarget::event_source, 10));
    test_case.root_source = 1;
    test_case.root_target = 2;
    test_case.root_base_damage = 5;
    if (!assign_instance_ids(test_case)) return;

    const Outcome outcome = resolve(test_case);
    const Checker checker(test_case, outcome);
    REF_CHECK(checker, outcome.ok);
    if (!outcome.ok) return;
    REF_EQ(checker, outcome.operations.size(), 2);
    REF_EQ(checker, outcome.operations[0].requested, 5);
    REF_EQ(checker, outcome.operations[0].defeated, 1);
    REF_EQ(checker, outcome.operations[1].source, 2);
    REF_EQ(checker, outcome.operations[1].target, 1);
    REF_EQ(checker, outcome.operations[1].requested, 10);
    REF_EQ(checker, outcome.operations[1].defeated, 1);
    REF_IDS(checker, outcome.defeats, (std::vector<long long>{2, 1}));
    REF_EQ(checker, hp_of(outcome, 1), 0);
    REF_EQ(checker, hp_of(outcome, 2), 0);
    check_production(test_case, outcome, __LINE__);
}

// 7. Exactly one defeat per actor, and a dead target absorbs its queued operations as skips.
//    Root kills B (1 HP). B's hit_taken and defeat_taken triggers both hit A, and A's hit_taken
//    trigger sends two operations back at the dead B.
void hand_one_defeat_and_dead_skip() {
    Case test_case = make_case("one defeat per actor and dead targets are skipped");
    test_case.entities.push_back(actor(1, 10));
    test_case.entities.push_back(actor(2, 1));
    test_case.entities[0].triggers.push_back(
        trigger("avenge", TriggerEvent::hit_taken, TriggerTarget::event_source, 5));
    test_case.entities[1].triggers.push_back(
        trigger("graze", TriggerEvent::hit_taken, TriggerTarget::event_source, 1));
    test_case.entities[1].triggers.push_back(
        trigger("burst", TriggerEvent::defeat_taken, TriggerTarget::event_source, 2));
    test_case.root_source = 1;
    test_case.root_target = 2;
    test_case.root_base_damage = 1;
    if (!assign_instance_ids(test_case)) return;

    const Outcome outcome = resolve(test_case);
    const Checker checker(test_case, outcome);
    REF_CHECK(checker, outcome.ok);
    if (!outcome.ok) return;
    // Root, graze, burst, avenge (skipped, B is dead), avenge again (skipped).
    REF_EQ(checker, outcome.operations.size(), 5);
    REF_EQ(checker, outcome.operation_count, 5);
    REF_EQ(checker, outcome.defeats.size(), 1);
    REF_IDS(checker, outcome.defeats, (std::vector<long long>{2}));
    REF_EQ(checker, skipped_count(outcome), 2);
    REF_EQ(checker, outcome.operations[0].applied, 1);
    REF_EQ(checker, outcome.operations[1].requested, 1);
    REF_EQ(checker, outcome.operations[2].requested, 2);
    REF_EQ(checker, outcome.operations[3].skipped, 1);
    REF_EQ(checker, outcome.operations[3].applied, 0);
    REF_EQ(checker, outcome.operations[4].skipped, 1);
    REF_EQ(checker, hp_of(outcome, 1), 7);
    REF_EQ(checker, hp_of(outcome, 2), 0);
    check_production(test_case, outcome, __LINE__);
}

// 8. One FIFO per root and stable sibling order. Root children are t1 (id 1) and u1 (id 2);
//    t1 has a child u1 (id 2) and every u1 operation has a child d1 (id 3).
//    FIFO processes the root's u1 before t1's child: 0,1,2,2,3,3. Depth first would give
//    0,1,2,3,2,3.
void hand_fifo_and_sibling_order() {
    Case test_case = make_case("stable sibling order and one FIFO");
    test_case.entities.push_back(actor(1, 100));
    test_case.entities.push_back(actor(2, 100));
    test_case.entities[0].triggers.push_back(
        trigger("t1", TriggerEvent::hit_dealt, TriggerTarget::event_target, 4));
    test_case.entities[1].triggers.push_back(
        trigger("u1", TriggerEvent::hit_taken, TriggerTarget::event_source, 3));
    test_case.entities[1].triggers.push_back(
        trigger("d1", TriggerEvent::hit_dealt, TriggerTarget::event_target, 2));
    test_case.root_source = 1;
    test_case.root_target = 2;
    test_case.root_base_damage = 10;
    if (!assign_instance_ids(test_case)) return;

    const Outcome outcome = resolve(test_case);
    const Checker checker(test_case, outcome);
    REF_CHECK(checker, outcome.ok);
    if (!outcome.ok) return;
    REF_EQ(checker, outcome.operations.size(), 6);
    REF_IDS(checker, trigger_sequence(outcome),
            (std::vector<long long>{0, 1, 2, 2, 3, 3}));
    REF_EQ(checker, hp_of(outcome, 2), 86); // 10 + 4
    REF_EQ(checker, hp_of(outcome, 1), 90); // 3 + 3 + 2 + 2
    REF_EQ(checker, outcome.defeats.size(), 0);

    const Outcome again = resolve(test_case);
    REF_TEXT(checker, describe_outcome(again), describe_outcome(outcome));
    check_production(test_case, outcome, __LINE__);
}

// 9. The documented two-on-hit-trigger family of the campaign, hand-sized: source owns two
//    hit_dealt triggers that both damage the target. Paths are the ordered sequences of the
//    distinct triggers, so the root plus 2 branches plus 2 crosschildren is five operations and
//    the target takes the root damage plus each trigger damage twice.
void hand_two_branch_path_count() {
    Case test_case = make_case("two branches and their crosschildren");
    test_case.entities.push_back(actor(1, 100));
    test_case.entities.push_back(actor(2, 100));
    test_case.entities[0].triggers.push_back(
        trigger("spark_a", TriggerEvent::hit_dealt, TriggerTarget::event_target, 3));
    test_case.entities[0].triggers.push_back(
        trigger("spark_b", TriggerEvent::hit_dealt, TriggerTarget::event_target, 5));
    test_case.root_source = 1;
    test_case.root_target = 2;
    test_case.root_base_damage = 7;
    if (!assign_instance_ids(test_case)) return;

    const Outcome outcome = resolve(test_case);
    const Checker checker(test_case, outcome);
    REF_CHECK(checker, outcome.ok);
    if (!outcome.ok) return;
    REF_EQ(checker, outcome.operations.size(), 5);
    REF_IDS(checker, trigger_sequence(outcome),
            (std::vector<long long>{0, 1, 2, 2, 1}));
    // 7 + 2 * (3 + 5) = 23
    REF_EQ(checker, hp_of(outcome, 2), 77);
    REF_EQ(checker, hp_of(outcome, 1), 100);
    const long long total = [&outcome] {
        long long sum = 0;
        for (const Operation& operation : outcome.operations) sum += operation.requested;
        return sum;
    }();
    REF_EQ(checker, total, 23);
    check_production(test_case, outcome, __LINE__);
}

// 10. Path-local cycles: an instance fires at most once per causal path, and the same instance
//     may fire again on a different path. The source's triggers are installed first (t1 #1,
//     v1 #2), then the target's (u1 #3). u1 fires twice, from the root and from t1's branch,
//     and every repeat of an instance already on its own path is dropped.
void hand_path_local_cycle() {
    Case test_case = make_case("path-local cycle blocking");
    test_case.entities.push_back(actor(1, 100));
    test_case.entities.push_back(actor(2, 100));
    test_case.entities[0].triggers.push_back(
        trigger("t1", TriggerEvent::hit_dealt, TriggerTarget::event_target, 1));
    test_case.entities[0].triggers.push_back(
        trigger("v1", TriggerEvent::hit_taken, TriggerTarget::event_source, 5));
    test_case.entities[1].triggers.push_back(
        trigger("u1", TriggerEvent::hit_taken, TriggerTarget::event_source, 2));
    test_case.root_source = 1;
    test_case.root_target = 2;
    test_case.root_base_damage = 10;
    if (!assign_instance_ids(test_case)) return;

    const Outcome outcome = resolve(test_case);
    const Checker checker(test_case, outcome);
    REF_CHECK(checker, outcome.ok);
    if (!outcome.ok) return;
    // root, t1#1, u1#3, u1#3 (the other path), v1#2, v1#2, t1#1.
    REF_EQ(checker, outcome.operations.size(), 7);
    REF_IDS(checker, trigger_sequence(outcome),
            (std::vector<long long>{0, 1, 3, 3, 2, 2, 1}));
    REF_EQ(checker, outcome.blocked.size(), 6);
    REF_EQ(checker, hp_of(outcome, 2), 78); // 10 + 1 + 5 + 5 + 1
    REF_EQ(checker, hp_of(outcome, 1), 96); // u1 twice for 2
    REF_EQ(checker, outcome.defeats.size(), 0);
    check_production(test_case, outcome, __LINE__);
}

// 11. A queued operation still resolves after the actor that produced it has died. The victim's
//     hit_taken trigger is installed first (instance 1), so it kills the source before the
//     source's own queued operation resolves.
void hand_source_death_mid_queue() {
    Case test_case = make_case("a queued operation resolves after its producer died");
    test_case.entities.push_back(actor(2, 100)); // declared first: instance 1
    test_case.entities.push_back(actor(1, 3));
    test_case.entities[0].triggers.push_back(
        trigger("backhand", TriggerEvent::hit_taken, TriggerTarget::event_source, 5));
    test_case.entities[1].triggers.push_back(
        trigger("heavy", TriggerEvent::hit_dealt, TriggerTarget::event_target, 7));
    test_case.root_source = 1;
    test_case.root_target = 2;
    test_case.root_base_damage = 1;
    if (!assign_instance_ids(test_case)) return;

    const Outcome outcome = resolve(test_case);
    const Checker checker(test_case, outcome);
    REF_CHECK(checker, outcome.ok);
    if (!outcome.ok) return;
    // root, backhand (kills 1), heavy (producer is dead, still resolves), backhand (skip).
    REF_EQ(checker, outcome.operations.size(), 4);
    REF_IDS(checker, trigger_sequence(outcome), (std::vector<long long>{0, 1, 2, 1}));
    REF_EQ(checker, outcome.operations[1].defeated, 1);
    REF_EQ(checker, outcome.operations[1].applied, 3);
    REF_EQ(checker, outcome.operations[2].source, 1);
    REF_EQ(checker, outcome.operations[2].applied, 7);
    REF_EQ(checker, outcome.operations[3].skipped, 1);
    REF_EQ(checker, hp_of(outcome, 1), 0);
    REF_EQ(checker, hp_of(outcome, 2), 92);
    REF_EQ(checker, outcome.defeats.size(), 1);
    REF_IDS(checker, outcome.defeats, (std::vector<long long>{1}));
    check_production(test_case, outcome, __LINE__);
}

// 12. The per-root work limit. The root kills the target, so each queued child for it is a
//     processed skip, and the target's defeat_taken trigger is the last child:
//     operations = 1 root + N skipped children + 1 defeat operation.
//     N = 254 is exactly 256 operations and passes; N = 255 needs 257 and fails with the root
//     and trigger provenance.
void hand_work_limit_boundary() {
    auto limit_case = [](int children, const std::string& name) {
        Case test_case = make_case(name);
        test_case.entities.push_back(actor(1, 100));
        test_case.entities.push_back(actor(2, 1));
        for (int i = 1; i <= children; ++i) {
            test_case.entities[0].triggers.push_back(trigger(
                "chain_link_" + std::to_string(i), TriggerEvent::hit_dealt,
                TriggerTarget::event_target, 1));
        }
        test_case.entities[1].triggers.push_back(trigger(
            "chain_backlash", TriggerEvent::defeat_taken, TriggerTarget::event_source, 3));
        test_case.root_source = 1;
        test_case.root_target = 2;
        test_case.root_base_damage = 1;
        assign_instance_ids(test_case);
        return test_case;
    };

    {
        const Case test_case = limit_case(254, "work limit exactly 256 operations");
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, outcome.ok);
        if (!outcome.ok) return;
        REF_EQ(checker, outcome.operation_count, 256);
        REF_EQ(checker, outcome.operations.size(), 256);
        REF_EQ(checker, skipped_count(outcome), 254);
        REF_EQ(checker, outcome.operations.back().trigger_instance, 255);
        REF_EQ(checker, outcome.operations.back().source, 2);
        REF_EQ(checker, outcome.operations.back().applied, 3);
        REF_EQ(checker, hp_of(outcome, 1), 97);
        REF_EQ(checker, hp_of(outcome, 2), 0);
        check_production(test_case, outcome, __LINE__);
    }
    {
        const Case test_case = limit_case(255, "work limit fails at operation 257");
        const Outcome outcome = resolve(test_case);
        const Checker checker(test_case, outcome);
        REF_CHECK(checker, !outcome.ok);
        REF_EQ(checker, outcome.operation_count, 256);
        REF_EQ(checker, outcome.operations.size(), 256);
        REF_EQ(checker, skipped_count(outcome), 255);
        REF_CHECK(checker, outcome.error.find("256") != std::string::npos);
        REF_CHECK(checker, outcome.error.find("actor_1") != std::string::npos);
        REF_CHECK(checker, outcome.error.find("chain_backlash") != std::string::npos);
        check_production(test_case, outcome, __LINE__);
    }
}

// A lower-ID defeat trigger precedes a higher-ID hit trigger from the same lethal outcome.
void hand_global_hit_defeat_sibling_order() {
    Case test_case = make_case("global hit and defeat sibling order");
    // Declaration order allocates the victim's defeat instance 1, then the attacker's hit 2.
    Entity victim = actor(2, 1);
    victim.triggers.push_back(trigger("early_backlash", TriggerEvent::defeat_taken,
                                      TriggerTarget::event_source, 2));
    Entity attacker = actor(1, 10);
    attacker.triggers.push_back(trigger("late_echo", TriggerEvent::hit_dealt,
                                        TriggerTarget::event_source, 1));
    test_case.entities = {victim, attacker};
    test_case.root_source = 1;
    test_case.root_target = 2;
    test_case.root_base_damage = 1;
    if (!assign_instance_ids(test_case)) return;
    const Outcome outcome = resolve(test_case);
    const Checker checker(test_case, outcome);
    REF_CHECK(checker, outcome.ok);
    REF_EQ(checker, outcome.operations.size(), 3);
    if (outcome.operations.size() == 3) {
        REF_EQ(checker, outcome.operations[1].trigger_instance, 1);
        REF_EQ(checker, outcome.operations[2].trigger_instance, 2);
        REF_EQ(checker, outcome.operations[1].source, 2);
        REF_EQ(checker, outcome.operations[1].target, 1);
        REF_EQ(checker, outcome.operations[1].applied, 2);
        REF_CHECK(checker, !outcome.operations[1].skipped);
    }
    REF_EQ(checker, hp_of(outcome, 2), 0);
    REF_EQ(checker, hp_of(outcome, 1), 7);
    check_production(test_case, outcome, __LINE__);
}

void run_hand_cases() {
    if (!kProductionAdapterConnected) {
        std::cout << "production adapter: this build has no DCDC_EFFECTS_HAVE_PRODUCTION, so the "
                     "hand cases verify the independent reference only\n";
    }
    hand_flat_before_multipliers();
    hand_per_multiplier_truncation();
    hand_arithmetic_boundary();
    hand_instance_order_decides();
    hand_clamp_and_fractional_floor();
    hand_zero_damage();
    hand_boss_defeat_backlash_kills_source();
    hand_one_defeat_and_dead_skip();
    hand_fifo_and_sibling_order();
    hand_two_branch_path_count();
    hand_path_local_cycle();
    hand_source_death_mid_queue();
    hand_work_limit_boundary();
    hand_global_hit_defeat_sibling_order();
}

// ---------------------------------------------------------------------------------------
// Simulation integration gates: the real Simulation, a temporary catalogue, internal arena.
// ---------------------------------------------------------------------------------------

#if defined(DCDC_EFFECTS_HAVE_PRODUCTION)
namespace integration {

const char* kContentDirectory = "dcdc_effects_integration_content";

void check(bool condition, const std::string& what) {
    if (condition) return;
    std::cerr << "effects integration: check failed: " << what << '\n';
    ++g_failures;
}

dcdc::Floor arena_floor(const std::vector<std::string>& rows, dcdc::Tile entry, dcdc::Tile boss,
                        std::vector<dcdc::Spawn> spawns) {
    dcdc::Floor floor;
    floor.grid.rows = rows;
    floor.entry = entry;
    floor.boss = boss;
    floor.mandatory.push_back(entry);
    floor.mandatory.push_back(boss);
    floor.spawns = std::move(spawns);
    return floor;
}

void remove_catalogue() {
    std::error_code error;
    std::filesystem::remove(std::string(kContentDirectory) + "/catalogue.json", error);
    std::filesystem::remove(kContentDirectory, error);
}

// A failed fixture write leaves nothing behind, so a failed gate never leaves the relative
// directory for the next run or the shared data/ directory.
bool write_catalogue(const std::string& json) {
    std::error_code error;
    std::filesystem::create_directory(kContentDirectory, error);
    if (error) {
        std::cerr << "effects integration: cannot create " << kContentDirectory << '\n';
        ++g_failures;
        remove_catalogue();
        return false;
    }
    std::ofstream out(std::string(kContentDirectory) + "/catalogue.json",
                      std::ios::binary | std::ios::trunc);
    out << json;
    out.close();
    if (!out) {
        std::cerr << "effects integration: cannot write the temporary catalogue\n";
        ++g_failures;
        remove_catalogue();
        return false;
    }
    return true;
}

dcdc::SimulationConfig config(unsigned seed) {
    dcdc::SimulationConfig value;
    value.content_directory = kContentDirectory;
    value.seed = seed;
    value.scenario = dcdc::Scenario::expedition;
    value.participants = 1;
    return value;
}

const dcdc::ActorView* find_actor(const dcdc::GameView& view, dcdc::Id id) {
    for (const dcdc::ActorView& actor : view.entities) {
        if (actor.id == id) return &actor;
    }
    return nullptr;
}

dcdc::Id boss_id(const dcdc::GameView& view) {
    for (const dcdc::ActorView& actor : view.entities) {
        if (actor.boss) return actor.id;
    }
    return 0;
}

// A boss whose defeat_taken trigger damages the attacker for more than the player's health:
// the boss and the player die in one resolving chain, and player defeat takes precedence.
const char* kBacklashCatalogue =
    "{\"version\":1,"
    "\"weapons\":[{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":5,\"range\":1,"
    "\"cooldown_ticks\":12}],"
    "\"modifiers\":[],"
    "\"triggers\":["
    "{\"id\":\"wanderer_echo\",\"event\":\"hit_dealt\",\"target\":\"event_target\",\"damage\":0},"
    "{\"id\":\"revenant_backlash\",\"event\":\"defeat_taken\",\"target\":\"event_source\","
    "\"damage\":10}],"
    "\"actors\":["
    "{\"id\":\"guard\",\"kind\":\"enemy\",\"initial_hp\":5,\"attack_damage\":1,"
    "\"attack_range\":1,\"attack_cooldown_ticks\":45},"
    "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"],"
    "\"triggers\":[\"wanderer_echo\"]},"
    "{\"id\":\"revenant\",\"kind\":\"enemy\",\"initial_hp\":5,\"attack_damage\":1,"
    "\"attack_range\":1,\"attack_cooldown_ticks\":45,\"triggers\":[\"revenant_backlash\"]}]}";

void boss_backlash_defeats_the_player() {
    if (!write_catalogue(kBacklashCatalogue)) return;
    try {
        const std::vector<dcdc::Floor> floors{arena_floor(
            {"#####", "#...#", "#####"}, dcdc::Tile{1, 1}, dcdc::Tile{3, 1},
            {dcdc::Spawn{"guard", dcdc::Tile{2, 1}, true}}), arena_floor(
            {"#####", "#...#", "#####"}, dcdc::Tile{1, 1}, dcdc::Tile{3, 1},
            {dcdc::Spawn{"revenant", dcdc::Tile{2, 1}, true}})};
        const auto simulation = dcdc::make_arena_simulation(config(3), floors);
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        simulation->step({dcdc::AttackAt{1, 0}});
        check(simulation->view().exit_available, "the first boss opens the floor transition");
        simulation->step({dcdc::AdvanceFloor{}});
        const dcdc::GameView before = simulation->view();
        check(before.floor_id.value_or(0) == dcdc::kExpeditionFloors,
              "the simultaneous death occurs on the final floor, where a surviving player wins");
        check(before.phase == dcdc::Phase::running, "the arena run starts");
        check(before.player_health == 10, "the player starts at full health");
        check(before.entities.size() == 2, "the arena holds the player and the boss");

        simulation->step({dcdc::AttackAt{1, 0}});
        const dcdc::GameView after = simulation->view();
        check(after.phase == dcdc::Phase::defeat,
              "the boss defeat backlash kills the player and the simultaneous death is a defeat");
        check(after.player_health == 0, "the player ends at zero health");
        check(find_actor(after, before.player_id.value_or(0)) == nullptr,
              "the defeated player leaves the world");
        check(after.entities.empty(),
              "both the boss and the player are removed after the simultaneous death");
        check(!after.exit_available, "a defeat never publishes the exit");
    } catch (const std::exception& error) {
        std::cerr << "effects integration: " << error.what() << '\n';
        ++g_failures;
    }
    remove_catalogue();
}

// Inspect actual installed identities, rather than inferring identity from damage totals.
const char* kIdentityCatalogue = R"json({"version":1,
"modifiers":[{"id":"actor_flat","kind":"flat","flat":1},
{"id":"weapon_scale","kind":"multiplier","numerator":3,"denominator":2},
{"id":"passive_flat","kind":"flat","flat":2}],
"triggers":[{"id":"echo","event":"hit_dealt","target":"event_target","damage":0}],
"weapons":[{"id":"blade","kind":"melee","damage":3,"range":1,"cooldown_ticks":12,
"modifiers":["weapon_scale"]}],
"passives":[{"id":"focus","modifiers":["passive_flat"]}],
"actors":[{"id":"wanderer","kind":"player","initial_hp":10,"weapons":["blade"],
"passives":["focus"],"triggers":["echo"],"modifiers":["actor_flat"]},
{"id":"guard","kind":"enemy","initial_hp":5,"attack_damage":1,"attack_range":1,
"attack_cooldown_ticks":45,"triggers":["echo"],"modifiers":["actor_flat"]}]})json";

void instances_survive_a_floor_transition() {
    if (!write_catalogue(kIdentityCatalogue)) return;
    try {
        const auto catalogue = dcdc::load_catalogue(kContentDirectory);
        const auto floor = arena_floor({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                                      {{"guard", {2, 1}, true}});
        auto run = dcdc::start_run(1, 7, catalogue.actors.at("wanderer"), catalogue, floor);
        const auto player = run.world.entities.at(run.player_id);
        const auto weapon = run.loadout.weapons[0].value();
        const auto passive = run.passive_modifiers;
        const auto old_enemy = run.world.entities.rbegin()->second;
        const auto next_effect = run.next_effect_id;
        const auto next_entity = run.next_entity_id;
        check(player.triggers.size() == 1 && player.modifiers.size() == 1 &&
              weapon.modifier_instances.size() == 1 && passive.size() == 1,
              "the JSON loader and start_run install all four player effect sources");
        if (player.triggers.empty() || player.modifiers.empty() ||
            weapon.modifier_instances.empty() || passive.empty()) return;
        check(player.triggers[0].owner == run.player_id &&
              passive[0].owner == run.player_id &&
              weapon.modifier_instances[0].owner == weapon.id,
              "installed effects preserve their actor or item owner");
        dcdc::advance_floor(run, catalogue, floor);
        const auto& carried = run.world.entities.at(run.player_id);
        check(carried.triggers[0].instance_id == player.triggers[0].instance_id &&
              carried.modifiers[0].instance_id == player.modifiers[0].instance_id &&
              run.loadout.weapons[0]->modifier_instances[0].instance_id ==
                  weapon.modifier_instances[0].instance_id &&
              run.passive_modifiers[0].instance_id == passive[0].instance_id,
              "player, weapon and passive instance IDs survive advance_floor unchanged");
        const auto& enemy = run.world.entities.at(next_entity);
        check(enemy.id > old_enemy.id && run.next_entity_id == next_entity + 1 &&
              run.world.entities.count(old_enemy.id) == 0,
              "the new floor allocates a fresh monotonic enemy entity ID");
        check(enemy.triggers.size() == 1 && enemy.modifiers.size() == 1,
              "the new enemy installs its own trigger and modifier");
        if (!enemy.triggers.empty() && !enemy.modifiers.empty()) {
            check(enemy.triggers[0].instance_id == next_effect &&
                  enemy.modifiers[0].instance_id == next_effect + 1 &&
                  run.next_effect_id == next_effect + 2 &&
                  enemy.triggers[0].owner == enemy.id && enemy.modifiers[0].owner == enemy.id,
                  "enemy effect IDs advance monotonically without reusing prior IDs");
        }
    } catch (const std::exception& error) {
        std::cerr << "effects integration: " << error.what() << '\n';
        ++g_failures;
    }
    remove_catalogue();
}

void operation_cap_aborts_the_run() {
    // Five always-matching instances generate 326 path-local operations: above the 256 cap.
    std::ostringstream json;
    json << R"({"version":1,"weapons":[{"id":"blade","kind":"melee","damage":1,"range":1,"cooldown_ticks":12}],"triggers":[)";
    for (int i = 0; i < 5; ++i) {
        if (i) json << ',';
        json << "{\"id\":\"spark_" << i
             << "\",\"event\":\"hit_dealt\",\"target\":\"event_target\",\"damage\":0}";
    }
    json << R"(],"actors":[{"id":"wanderer","kind":"player","initial_hp":10,"weapons":["blade"],"triggers":["spark_0","spark_1","spark_2","spark_3","spark_4"]},{"id":"guard","kind":"enemy","initial_hp":1000,"attack_damage":1,"attack_range":1,"attack_cooldown_ticks":45}]})";
    if (!write_catalogue(json.str())) return;
    try {
        const auto floor = arena_floor({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                                      {{"guard", {2, 1}, true}});
        const auto simulation = dcdc::make_arena_simulation(config(9), {floor});
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        std::ostringstream errors;
        auto* previous = std::cerr.rdbuf(errors.rdbuf());
        try { simulation->step({dcdc::AttackAt{1, 0}}); }
        catch (...) { std::cerr.rdbuf(previous); throw; }
        std::cerr.rdbuf(previous);
        const auto aborted = simulation->view();
        check(aborted.phase == dcdc::Phase::defeat && aborted.player_health == 10,
              "the content cap aborts before the enemy attacks, despite a living player");
        check(errors.str().find("256") != std::string::npos &&
              errors.str().find("blade") != std::string::npos &&
              errors.str().find("spark_") != std::string::npos,
              "the simulation reports the cap with root and trigger provenance");
        simulation->step({dcdc::AttackAt{1, 0}, dcdc::SetMovement{1, 0}, dcdc::AdvanceFloor{}});
        const auto stopped = simulation->view();
        check(stopped.phase == dcdc::Phase::defeat && stopped.entities.size() == 2 &&
              stopped.player_health == aborted.player_health &&
              stopped.entities[1].hp == aborted.entities[1].hp &&
              stopped.entities[0].x == aborted.entities[0].x,
              "gameplay commands cannot resume or modify the aborted run");
        simulation->step({dcdc::ReturnToSelection{}});
        check(simulation->view().phase == dcdc::Phase::selection,
              "explicit ReturnToSelection leaves the aborted run");
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        check(simulation->view().phase == dcdc::Phase::running &&
              simulation->view().run_id != aborted.run_id,
              "selection starts a fresh running expedition after the abort");
    } catch (const std::exception& error) {
        std::cerr << "effects integration: " << error.what() << '\n';
        ++g_failures;
    }
    remove_catalogue();
}

void run() {
    boss_backlash_defeats_the_player();
    instances_survive_a_floor_transition();
    operation_cap_aborts_the_run();
    std::cout << "effects integration: final-floor simultaneous defeat, installed identities, "
                 "and content-cap abort/restart checked\n";
}

} // namespace integration
#endif

void run_integration_cases() {
#if defined(DCDC_EFFECTS_HAVE_PRODUCTION)
    integration::run();
#else
    std::cerr << "effects integration: this build has no production seam; configure the target "
                 "with DCDC_EFFECTS_HAVE_PRODUCTION\n";
    ++g_failures;
#endif
}

} // namespace dcdc_ref

// The 1,000-combination acceptance campaign shares the reference model and the production
// adapter above. It is included rather than linked so the suite stays one translation unit
// without adding a header file.
#include "synergy_campaign.cpp"

int main(int argc, char** argv) {
    bool hand_only = false;
    bool campaign_only = false;
    bool integration_only = false;
    bool reference_only = false;
    bool verbose = false;
    int only_case = -1;
    bool have_seed = false;
    std::uint64_t only_seed = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--hand") {
            hand_only = true;
        } else if (argument == "--campaign") {
            campaign_only = true;
        } else if (argument == "--integration") {
            integration_only = true;
        } else if (argument == "--reference-only") {
            reference_only = true;
        } else if (argument == "--verbose") {
            verbose = true;
        } else if (argument == "--case" && i + 1 < argc) {
            only_case = std::atoi(argv[++i]);
            campaign_only = true;
        } else if (argument == "--seed" && i + 1 < argc) {
            const std::string text = argv[++i];
            char* end = nullptr;
            only_seed = std::strtoull(text.c_str(), &end, 0);
            if (end == text.c_str() || *end != '\0') {
                std::cerr << "dcdc effects tests: --seed expects a number\n";
                return 2;
            }
            have_seed = true;
            campaign_only = true;
        } else {
            std::cerr << "usage: dcdc_effects_tests [--hand | --campaign | --integration] "
                         "[--reference-only] [--case <index> | --seed <number>] [--verbose]\n";
            return 2;
        }
    }

    if (only_case < -1) {
        std::cerr << "dcdc effects tests: --case expects a nonnegative index\n";
        return 2;
    }
    if (only_case >= 0 && have_seed) {
        std::cerr << "dcdc effects tests: choose either --case or --seed\n";
        return 2;
    }
    const int modes = (hand_only ? 1 : 0) + (campaign_only ? 1 : 0) + (integration_only ? 1 : 0);
    if (modes > 1) {
        std::cerr << "dcdc effects tests: choose one of --hand, --campaign, --integration\n";
        return 2;
    }
    if (reference_only && !campaign_only) {
        std::cerr << "dcdc effects tests: --reference-only applies to --campaign\n";
        return 2;
    }
    if (modes == 0) hand_only = true;
    if (only_case >= 0) verbose = true;

    if (hand_only) {
        dcdc_ref::run_hand_cases();
        if (dcdc_ref::g_failures != 0) {
            std::cerr << "effects reference: " << dcdc_ref::g_failures
                      << " hand-case check(s) failed\n";
        }
        std::cout << "effects reference: hand-calculated cases "
                  << (dcdc_ref::g_failures == 0 ? "passed" : "failed") << '\n';
    }

    if (integration_only) {
        dcdc_ref::run_integration_cases();
        std::cout << "effects integration: simulation gates "
                  << (dcdc_ref::g_failures == 0 ? "passed" : "failed") << '\n';
    }

    int campaign_failures = 0;
    if (campaign_only) {
        if (have_seed) {
            campaign_failures =
                dcdc_ref::campaign::run_seed(only_seed, verbose, reference_only);
        } else {
            campaign_failures = dcdc_ref::campaign::run(dcdc_ref::campaign::kCampaignCases,
                                                        only_case, verbose, reference_only);
        }
    }

    if (dcdc_ref::g_failures == 0 && campaign_failures == 0) {
        if (!campaign_only) std::cout << "dcdc effects tests: all checks passed\n";
        return 0;
    }
    std::cerr << "dcdc effects tests: " << dcdc_ref::g_failures << " check(s) and "
              << campaign_failures << " campaign case(s) failed\n";
    return 1;
}
