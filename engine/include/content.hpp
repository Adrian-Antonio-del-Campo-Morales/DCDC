#pragma once
#include "simulation.hpp"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace dcdc {
// One damage modifier: a flat adjustment or a rational multiplier. Flat adjustments apply
// before any multiplier. Multipliers apply in ascending runtime instance ID order; each step
// multiplies before dividing and truncates toward zero, so the order is observable.
enum class ModifierKind { flat, multiplier };
struct ModifierDefinition {
    std::string id;
    ModifierKind kind = ModifierKind::flat;
    // Flat addition, used by ModifierKind::flat only.
    int flat = 0;
    // Rational factor, used by ModifierKind::multiplier only. The denominator is always
    // positive and the numerator is never negative.
    int numerator = 1;
    int denominator = 1;
};

// The event that fires a trigger, relative to the actor that owns the trigger.
//   hit_dealt     the owner dealt damage with an operation
//   hit_taken     the owner took damage from an operation
//   defeat_dealt  the owner's operation took a live actor from positive health to zero
//   defeat_taken  the owner was taken from positive health to zero by an operation
enum class TriggerEvent { hit_dealt, hit_taken, defeat_dealt, defeat_taken };
// Which actor a trigger's operation damages, relative to the event that fired it: the attacker
// (event_source) or the victim (event_target) of that event.
enum class EffectTarget { event_source, event_target };
// A trigger installs one fixed-damage operation. It never re-applies weapon, passive, sharpen
// or profile bonuses: its damage is exactly this catalogue value. Zero is allowed: the
// operation still matches, resolves and fires further triggers, but removes no health.
struct TriggerDefinition {
    std::string id;
    TriggerEvent event = TriggerEvent::hit_taken;
    EffectTarget target = EffectTarget::event_target;
    int damage = 0;
};

// A modifier installed once per owner. `instance_id` is run-local, monotonic and never reused,
// so identical content resolves in the same order on every replay.
struct ModifierInstance {
    Id instance_id = 0;
    Id owner = 0;
    std::string definition;
    ModifierKind kind = ModifierKind::flat;
    int flat = 0;
    int numerator = 1;
    int denominator = 1;
};
// A trigger installed once per owner and retained for as long as the owner lives.
struct TriggerInstance {
    Id instance_id = 0;
    Id owner = 0;
    std::string definition;
    TriggerEvent event = TriggerEvent::hit_taken;
    EffectTarget target = EffectTarget::event_target;
    int damage = 0;
};

// Immutable definitions shared by every run. Keys are stable JSON content IDs.
// Optional enemy ranged behavior: instead of a direct strike on a clear cardinal ray, the
// enemy fires one travelling bolt. The bolt keeps the enemy's `attack_damage`, aims along the
// ray, spends `telegraph_ticks` visible before it moves, then advances one tile per tick and
// is removed after `lifetime_ticks` moves or on the first solid tile. The enemy's
// `attack_range` still bounds the firing ray.
struct ProjectileDefinition {
    unsigned telegraph_ticks = 0;
    unsigned lifetime_ticks = 0;
};
struct ActorDefinition {
    std::string id;
    ActorKind kind;
    int initial_hp;
    // Enemies act with a direct attack; players carry a starting loadout instead.
    int attack_damage = 0;
    int attack_range = 0;
    unsigned attack_cooldown_ticks = 0;
    // Enemy-only. Present means the enemy fires a projectile instead of striking directly.
    std::optional<ProjectileDefinition> projectile;
    // Player starting loadout (at most two slots) and permanent passive effects.
    std::vector<std::string> weapons;
    std::vector<std::string> passives;
    // Optional player-only content ID the loaded profile must contain before this character
    // may be selected. Empty means always selectable. It resolves to a player definition.
    std::string unlock;
    // Optional player-only active ability content ID. Empty means the character has none.
    std::string ability;
    // Effect definitions every actor of this kind installs when it enters the world.
    std::vector<std::string> triggers;
    std::vector<std::string> modifiers;
};
struct WeaponDefinition {
    std::string id;
    WeaponKind kind = WeaponKind::melee;
    int damage = 0;
    int range = 0;
    unsigned cooldown_ticks = 0;
    // Modifier definitions carried by the weapon instance and applied to its hits.
    std::vector<std::string> modifiers;
    // Optional roll pool for a weapon sold with one rolled modifier: 1 to 4 distinct modifier
    // IDs. The shop picks exactly one when the item is purchased. Empty for a plain weapon.
    std::vector<std::string> roll_pool;
};
// A passive modifies combat outcomes while it is held: a flat damage bonus and any modifier
// definitions installed on the holder when the run starts.
struct PassiveDefinition {
    std::string id;
    int damage_bonus = 0;
    std::vector<std::string> modifiers;
};
// A body armor piece. It carries catalogue modifiers and no stat of its own: equipping it
// installs those instances once on the player, using the same damage path as a weapon or a
// passive. There is no defense, health or second armor slot.
struct ArmorDefinition {
    std::string id;
    // Presentation tier published with the item. The shipped catalogue uses the two tiers
    // `common` and `rare`; validation rejects anything else so the client never guesses.
    std::string rarity = "common";
    // Player definitions allowed to wear this piece. Empty means every character. The engine
    // enforces this when the floor's loot drop is collected, and the requirement is published
    // with the drop so the browser can show why a character cannot take it.
    std::vector<std::string> characters;
    std::vector<std::string> modifiers;
};
// One active character ability. It is independent of the equipped weapon: its damage is a fixed
// catalogue value and it hits every live enemy around the caster within `radius` Manhattan tiles.
struct AbilityDefinition {
    std::string id;
    int damage = 0;
    int radius = 0;
    unsigned cooldown_ticks = 0;
};
// A permanent upgrade is earned in a profile and raises the player's attacks per level.
struct UpgradeDefinition { std::string id; int damage_bonus_per_level = 0; };
struct CampaignContent;

struct Catalogue {
    std::shared_ptr<const CampaignContent> campaign;
    std::map<std::string, ActorDefinition> actors;
    std::map<std::string, WeaponDefinition> weapons;
    std::map<std::string, PassiveDefinition> passives;
    std::map<std::string, ArmorDefinition> armor;
    std::map<std::string, AbilityDefinition> abilities;
    std::map<std::string, UpgradeDefinition> upgrades;
    std::map<std::string, ModifierDefinition> modifiers;
    std::map<std::string, TriggerDefinition> triggers;
};
// Resolve a weapon, armor or effect definition; nullptr when the catalogue does not define it.
const WeaponDefinition* find_weapon(const Catalogue& catalogue, const std::string& id);
const ArmorDefinition* find_armor(const Catalogue& catalogue, const std::string& id);
const AbilityDefinition* find_ability(const Catalogue& catalogue, const std::string& id);
// Resolve a modifier or trigger definition; nullptr when the catalogue does not define it.
const ModifierDefinition* find_modifier(const Catalogue& catalogue, const std::string& id);
const TriggerDefinition* find_trigger(const Catalogue& catalogue, const std::string& id);
// Read JSON, resolve references, and report the path and field of an invalid definition.
Catalogue load_catalogue(const std::string& directory);
} // namespace dcdc
