// The 1,000-combination acceptance campaign for the effects milestone.
//
// This file is included by tests/effects_tests.cpp, after the reference model and the production
// adapter, and is never compiled on its own (engine/effects-tests.cmake marks it
// HEADER_FILE_ONLY). Keeping it separate keeps the hand-calculated cases readable while both
// parts share one translation unit.
//
// Family under test, deliberately restricted to the published seam:
//
//   * exactly two actors: source 1 (root event_source) and target 2 (root event_target);
//   * the source owns 1..3 hit_dealt triggers that all deal their fixed catalogue damage to
//     event_target, so every child operation hits the target again;
//   * the target owns no triggers, and both actors keep 1,000,000 health so no case is
//     interrupted by a defeat;
//   * the root hit carries the caller's flat bonus and 0..2 flat plus 0..3 multiplier instances,
//     installed on the source, so the root damage exercises the documented truncation order.
//
// With N distinct source triggers, the causal paths are the ordered sequences of distinct
// triggers: the empty one (the root) plus every sequence of length 1..N. The count is closed
// form, S(N) = sum over k of N! / (N-k)!, and a given trigger ends a sequence in e(N) =
// sum over k of (N-1)! / (N-k)! paths. For N = 2 that is exactly the documented
// root + two branches + two crosschildren = five operations. So
//
//   operations           = S(N) = 1 + N * e(N)
//   target damage        = D + e(N) * sum(trigger damage)
//   target final health  = 1,000,000 - (D + e(N) * sum(trigger damage))
//
// where D is the root damage from campaign_damage(), a restricted expression with its own
// insertion sort and plain arithmetic. Nothing here calls the reference resolver, compute_damage
// or the production code to build the expectation.
//
// Acceptance is not reference-only. Every generated combination is also translated onto the real
// resolve_effects(World&, const Hit&, const DamageBuild&) and compared operation by operation; a
// build without the production seam fails and reports 0 production comparisons. A distinct
// combination is counted by its semantic signature (N, D, trigger damages) - shuffled input
// orders, instance IDs or seeds are not counted twice.

namespace dcdc_ref {
namespace campaign {

constexpr unsigned kCampaignCases = 1000;
constexpr long long kHp = 1'000'000;

struct SplitMix64 {
    std::uint64_t state = 0;

    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    unsigned below(unsigned bound) { return static_cast<unsigned>(next() % bound); }
};

std::uint64_t seed_for(unsigned index, unsigned attempt) {
    std::uint64_t z = 0xDCDC000000000000ull + (static_cast<std::uint64_t>(index) << 8) + attempt;
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// S(n): the number of ordered sequences of distinct elements of an n-element set, the empty
// sequence included.
long long ordered_sequence_count(unsigned n) {
    long long total = 1;
    long long permutations = 1; // n! / (n-k)! for k = 0
    for (unsigned k = 1; k <= n; ++k) {
        permutations *= static_cast<long long>(n - k + 1);
        total += permutations;
    }
    return total;
}

// e(n): the number of those sequences that end with one fixed trigger.
long long endings_per_trigger(unsigned n) {
    long long total = 0;
    long long permutations = 1; // (n-1)! / (n-k)! for k = 1
    for (unsigned k = 1; k <= n; ++k) {
        if (k > 1) permutations *= static_cast<long long>(n - k + 1);
        total += permutations;
    }
    return total;
}

std::string describe_modifiers(const std::vector<DamageModifier>& modifiers) {
    std::ostringstream out;
    for (std::size_t i = 0; i < modifiers.size(); ++i) {
        if (i != 0) out << ' ';
        const DamageModifier& modifier = modifiers[i];
        if (modifier.multiplier) {
            out << 'x' << modifier.numerator << '/' << modifier.denominator;
        } else {
            out << (modifier.flat >= 0 ? "+" : "") << modifier.flat;
        }
    }
    return out.str();
}

// Restricted arithmetic for one generated hit: the caller's flat bonus and every flat instance
// first, then each multiplier in ascending instance order with integer truncation, then one
// clamp. It has a hand-written insertion sort and plain arithmetic, shares no helper with the
// reference model, and needs no overflow bookkeeping because every generated value is tiny.
long long campaign_damage(long long base, long long flat_bonus,
                          const std::vector<DamageModifier>& modifiers) {
    std::vector<const DamageModifier*> ordered;
    ordered.reserve(modifiers.size());
    for (const DamageModifier& modifier : modifiers) ordered.push_back(&modifier);

    for (std::size_t i = 1; i < ordered.size(); ++i) {
        const DamageModifier* value = ordered[i];
        std::size_t j = i;
        while (j > 0 && ordered[j - 1]->instance_id > value->instance_id) {
            ordered[j] = ordered[j - 1];
            --j;
        }
        ordered[j] = value;
    }

    long long value = base + flat_bonus;
    for (const DamageModifier* modifier : ordered) {
        if (!modifier->multiplier) value += modifier->flat;
    }
    for (const DamageModifier* modifier : ordered) {
        if (!modifier->multiplier) continue;
        // Truncates toward zero, once per multiplier and in this order.
        value = value * modifier->numerator / modifier->denominator;
    }
    return value < 0 ? 0 : value;
}

struct Generated {
    Case test_case;
    unsigned trigger_count = 0;
    long long expected_root_damage = 0;
    std::vector<long long> expected_trigger_damage;
    long long expected_firings = 0;      // e(N), per trigger
    long long expected_operations = 0;   // S(N)
    long long expected_total_damage = 0;
    long long expected_target_hp = 0;
    std::string description;             // definitions only, no seed
    std::string signature;               // semantic uniqueness key
};

Generated build(std::uint64_t seed, unsigned index) {
    SplitMix64 rng{seed};
    Generated generated;
    generated.test_case.name = "campaign case " + std::to_string(index);
    generated.test_case.seed = seed;

    Entity source = actor(1, kHp);
    source.definition = "campaign_source";
    Entity target = actor(2, kHp);
    target.definition = "campaign_target";

    const long long root_base = static_cast<long long>(rng.below(21));            // 0..20
    const long long flat_bonus = static_cast<long long>(rng.below(11)) - 3;       // -3..7
    const unsigned flat_count = rng.below(3);                                     // 0..2
    for (unsigned f = 0; f < flat_count; ++f) {
        source.modifiers.push_back(flat_modifier("root_flat_" + std::to_string(f),
                                                 static_cast<long long>(rng.below(13)) - 6));
    }
    static const std::pair<long long, long long> kFactors[] = {
        {1, 2}, {2, 3}, {1, 1}, {3, 2}, {2, 1}, {3, 1}, {5, 4},
    };
    const unsigned multiplier_count = rng.below(4);                               // 0..3
    for (unsigned m = 0; m < multiplier_count; ++m) {
        const std::pair<long long, long long>& factor = kFactors[rng.below(7)];
        source.modifiers.push_back(multiplier("root_mult_" + std::to_string(m), factor.first,
                                             factor.second));
    }

    const unsigned trigger_count = 1 + rng.below(3);                              // 1..3
    for (unsigned t = 0; t < trigger_count; ++t) {
        source.triggers.push_back(trigger("spark_" + std::to_string(t),
                                          TriggerEvent::hit_dealt, TriggerTarget::event_target,
                                          static_cast<long long>(rng.below(31)))); // 0..30
    }

    generated.test_case.entities.push_back(source);
    generated.test_case.entities.push_back(target);
    generated.test_case.root_source = 1;
    generated.test_case.root_target = 2;
    generated.test_case.root_base_damage = root_base;
    generated.test_case.root_flat_bonus = flat_bonus;
    for (const DamageModifier& modifier : source.modifiers) {
        generated.test_case.root_modifier_labels.push_back(modifier.definition);
    }
    assign_instance_ids(generated.test_case);

    // Closed-form expectation. Neither the reference resolver nor campaign_damage is involved in
    // the path counts.
    const long long root_damage = campaign_damage(root_base, flat_bonus, source.modifiers);
    const long long firings = endings_per_trigger(trigger_count);
    const long long operations = ordered_sequence_count(trigger_count);
    long long trigger_damage = 0;
    for (const Trigger& value : source.triggers) trigger_damage += value.damage;

    generated.trigger_count = trigger_count;
    generated.expected_root_damage = root_damage;
    generated.expected_firings = firings;
    generated.expected_operations = operations;
    generated.expected_total_damage = root_damage + firings * trigger_damage;
    generated.expected_target_hp = kHp - generated.expected_total_damage;
    for (const Trigger& value : source.triggers) {
        generated.expected_trigger_damage.push_back(value.damage);
    }

    std::ostringstream description;
    description << "triggers=" << trigger_count << " root=base " << root_base << " flat_bonus "
                << flat_bonus << " mods[" << describe_modifiers(source.modifiers) << ']';
    for (const Trigger& value : source.triggers) {
        description << " spark=" << value.definition << " damage " << value.damage;
    }
    generated.description = description.str();

    std::ostringstream signature;
    signature << operations << '|' << root_damage;
    for (long long damage : generated.expected_trigger_damage) signature << '|' << damage;
    generated.signature = signature.str();
    return generated;
}

bool generate_case(unsigned index, std::set<std::string>& seen, Generated& out) {
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        Generated candidate = build(seed_for(index, attempt), index);
        if (!seen.insert(candidate.signature).second) continue; // same observed outcome
        out = std::move(candidate);
        return true;
    }
    return false;
}

// Compare the resolved reference outcome with the independent closed-form expectation.
bool compare_reference(const Generated& generated, const Outcome& outcome, std::string& detail) {
    if (!outcome.ok) {
        detail = "reference resolution failed: " + outcome.error;
        return false;
    }
    if (outcome.operation_count != generated.expected_operations) {
        detail = "operations: reference " + std::to_string(outcome.operation_count) +
                 ", closed form " + std::to_string(generated.expected_operations);
        return false;
    }
    if (static_cast<long long>(outcome.operations.size()) != generated.expected_operations) {
        detail = "logged operations differ from the operation count";
        return false;
    }
    if (!outcome.defeats.empty()) {
        detail = "a generated case defeated an actor";
        return false;
    }

    const Entity& source = generated.test_case.entities[0];
    const long long target = generated.test_case.root_target;
    std::vector<long long> firings(source.triggers.size(), 0);
    long long total = 0;
    long long root_damage = -1;
    for (const Operation& operation : outcome.operations) {
        if (operation.skipped) {
            detail = "a generated case skipped a dead target";
            return false;
        }
        if (operation.defeated) {
            detail = "a generated case recorded a defeat";
            return false;
        }
        if (operation.source != generated.test_case.root_source || operation.target != target) {
            detail = "an operation did not go from source to target";
            return false;
        }
        if (operation.applied != operation.requested) {
            detail = "requested and applied damage differ although the target never died";
            return false;
        }
        if (operation.trigger_instance == 0) {
            if (root_damage != -1) {
                detail = "the root operation appears more than once";
                return false;
            }
            root_damage = operation.requested;
        } else {
            std::size_t index = source.triggers.size();
            for (std::size_t i = 0; i < source.triggers.size(); ++i) {
                if (source.triggers[i].instance_id == operation.trigger_instance) {
                    index = i;
                    break;
                }
            }
            if (index == source.triggers.size()) {
                detail = "an operation used an unknown trigger instance " +
                         std::to_string(operation.trigger_instance);
                return false;
            }
            ++firings[index];
            if (operation.requested != source.triggers[index].damage) {
                detail = "trigger " + source.triggers[index].definition + " requested " +
                         std::to_string(operation.requested) + " instead of its fixed " +
                         std::to_string(source.triggers[index].damage);
                return false;
            }
        }
        total += operation.requested;
    }

    if (root_damage != generated.expected_root_damage) {
        detail = "root damage: resolved " + std::to_string(root_damage) + ", closed form " +
                 std::to_string(generated.expected_root_damage);
        return false;
    }
    for (std::size_t i = 0; i < firings.size(); ++i) {
        if (firings[i] != generated.expected_firings) {
            detail = "trigger " + source.triggers[i].definition + " fired " +
                     std::to_string(firings[i]) + " times, closed-form path count " +
                     std::to_string(generated.expected_firings);
            return false;
        }
    }
    if (total != generated.expected_total_damage) {
        detail = "total damage: resolved " + std::to_string(total) + ", closed form " +
                 std::to_string(generated.expected_total_damage);
        return false;
    }
    const long long final_hp = hp_of(outcome, target);
    if (final_hp != generated.expected_target_hp) {
        detail = "target health: resolved " + std::to_string(final_hp) + ", closed form " +
                 std::to_string(generated.expected_target_hp);
        return false;
    }
    return true;
}

std::string describe_seed(std::uint64_t seed) {
    std::ostringstream out;
    out << "0x" << std::hex << seed << std::dec;
    return out.str();
}

// Resolve one generated case, check the independent expectation, then compare the real
// production resolver. Returns true when every required comparison passed.
bool resolve_case(const Generated& generated, bool reference_only, bool verbose,
                  unsigned& reference_compared, unsigned& production_compared) {
    const Outcome outcome = resolve(generated.test_case);
    std::string reference_error;
    if (!compare_reference(generated, outcome, reference_error)) {
        std::cerr << "campaign case " << generated.test_case.name << " (seed "
                  << describe_seed(generated.test_case.seed) << ") failed: " << reference_error
                  << '\n'
                  << "  definitions: " << generated.description << '\n'
                  << "  case: " << describe_case(generated.test_case) << '\n'
                  << "  outcome: " << describe_outcome(outcome) << '\n';
        return false;
    }
    ++reference_compared;

    if (!reference_only) {
        std::string production_detail;
        if (!compare_with_production(generated.test_case, outcome, production_detail)) {
            std::cerr << "campaign case " << generated.test_case.name << " (seed "
                      << describe_seed(generated.test_case.seed)
                      << ") failed: production comparison: " << production_detail << '\n'
                      << "  definitions: " << generated.description << '\n'
                      << "  expected: operations " << generated.expected_operations << ", root "
                      << generated.expected_root_damage << ", total "
                      << generated.expected_total_damage << ", target health "
                      << generated.expected_target_hp << '\n'
                      << "  case: " << describe_case(generated.test_case) << '\n'
                      << "  outcome: " << describe_outcome(outcome) << '\n';
            return false;
        }
        ++production_compared;
    }

    if (verbose) {
        std::cout << "campaign case " << generated.test_case.name << " (seed "
                  << describe_seed(generated.test_case.seed) << "): " << generated.description
                  << '\n'
                  << "  expected operations " << generated.expected_operations
                  << ", firings per trigger " << generated.expected_firings << ", root "
                  << generated.expected_root_damage << ", total "
                  << generated.expected_total_damage << ", target health "
                  << generated.expected_target_hp << '\n';
    }
    return true;
}

// Run the campaign. `only_case` reproduces one index after advancing the full generation and
// dedup history. `reference_only` is an explicit checkpoint and never claims acceptance.
int run(unsigned case_count, int only_case, bool verbose, bool reference_only) {
    const unsigned required = only_case >= 0 ? 1u : case_count;
    if (!reference_only && !kProductionAdapterConnected) {
        std::cerr << "synergy campaign: production acceptance is required, but the production "
                     "adapter is not connected. 0 of "
                  << required
                  << " required combinations were compared against production; reference-only "
                     "output is a checkpoint, not acceptance.\n";
        return 1;
    }

    int failures = 0;
    std::set<std::string> seen;
    unsigned generated_count = 0;
    unsigned reference_compared = 0;
    unsigned production_compared = 0;
    unsigned one_trigger = 0;
    unsigned two_triggers = 0;
    unsigned three_triggers = 0;
    long long total_hits = 0;
    long long zero_damage_triggers = 0;
    long long multiplier_cases = 0;
    long long negative_root_cases = 0;

    const unsigned last = only_case >= 0 ? static_cast<unsigned>(only_case) : case_count - 1;
    for (unsigned index = 0; index <= last; ++index) {
        Generated generated;
        if (!generate_case(index, seen, generated)) {
            std::cerr << "campaign case " << index
                      << ": could not generate a combination distinct from the earlier cases\n";
            if (only_case >= 0) {
                std::cerr << "  the reported case cannot be reproduced because its index "
                             "depends on an earlier generation failure\n";
                return 1;
            }
            ++failures;
            continue;
        }
        if (only_case >= 0 && index != static_cast<unsigned>(only_case)) continue;
        ++generated_count;

        if (generated.trigger_count == 1) ++one_trigger;
        if (generated.trigger_count == 2) ++two_triggers;
        if (generated.trigger_count == 3) ++three_triggers;
        total_hits += generated.expected_operations;
        for (long long damage : generated.expected_trigger_damage) {
            if (damage == 0) ++zero_damage_triggers;
        }
        for (const DamageModifier& modifier : generated.test_case.entities[0].modifiers) {
            if (modifier.multiplier) {
                ++multiplier_cases;
                break;
            }
        }
        if (generated.expected_root_damage == 0) ++negative_root_cases;

        if (!resolve_case(generated, reference_only, verbose, reference_compared,
                          production_compared)) {
            ++failures;
        }
    }

    const char* mode = reference_only ? "reference-only checkpoint, NOT acceptance"
                                      : "production acceptance";
    std::cout << "synergy campaign (" << mode << "): " << generated_count
              << " generated, " << reference_compared << " reference-compared, "
              << production_compared << " production-compared, " << failures << " failed\n";
    std::cout << "  varies: two actors, 1..3 hit_dealt triggers ($1-trigger " << one_trigger
              << ", 2-trigger " << two_triggers << ", 3-trigger " << three_triggers
              << "), trigger damage 0..30, root base 0..20 with flat bonus -3..7, 0..2 flat and "
                 "0..3 multiplier instances from {1/2,2/3,1,3/2,2,3,5/4}\n";
    std::cout << "  expects: operations = S(N) = 1 + N*e(N), target damage = D + e(N)*sum(damage), "
                 "from an independent ordered-sequence path count and a separate per-multiplier "
                 "truncation expression; "
              << total_hits << " operations, at most "
              << ordered_sequence_count(3) << " per root, " << multiplier_cases
              << " cases with multiplier instances, " << zero_damage_triggers
              << " zero-damage triggers, " << negative_root_cases
              << " roots clamped to zero; every actor keeps " << kHp
              << " health so defeat paths stay in the hand cases\n";

    if (reference_only) return failures;
    // Acceptance: every required combination must have been generated and compared to production.
    if (generated_count != required || reference_compared != required ||
        production_compared != required || failures != 0) {
        std::cerr << "synergy campaign: acceptance requires " << required
                  << " generated and " << required << " production-compared combinations; got "
                  << generated_count << " generated and " << production_compared
                  << " production-compared with " << failures << " failure(s)\n";
        return failures == 0 ? 1 : failures;
    }
    return 0;
}

// Reproduce one case directly from the seed printed in a failure, without dedup history.
int run_seed(std::uint64_t seed, bool verbose, bool reference_only) {
    if (!reference_only && !kProductionAdapterConnected) {
        std::cerr << "synergy campaign: production acceptance is required, but the production "
                     "adapter is not connected. 0 of 1 required combinations was compared "
                     "against production; reference-only output is a checkpoint, not "
                     "acceptance.\n";
        return 1;
    }

    const Generated generated = build(seed, 0);
    unsigned reference_compared = 0;
    unsigned production_compared = 0;
    const bool ok = resolve_case(generated, reference_only, verbose, reference_compared,
                                 production_compared);
    const char* mode = reference_only ? "reference-only checkpoint, NOT acceptance"
                                      : "production acceptance";
    std::cout << "synergy campaign (seed " << describe_seed(seed) << ", " << mode << "): 1 "
              << "generated, " << reference_compared << " reference-compared, "
              << production_compared << " production-compared, " << (ok ? 0 : 1) << " failed\n";
    if (ok) return 0;
    return 1;
}

} // namespace campaign
} // namespace dcdc_ref
