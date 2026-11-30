#include "content.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace dcdc {
namespace {

using Json = nlohmann::json;

std::string read_file(const std::string& path) {
    std::ifstream input(path.c_str(), std::ios::in | std::ios::binary);
    if (!input) throw std::runtime_error("content: cannot open " + path);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    if (input.bad()) throw std::runtime_error("content: cannot read " + path);
    return buffer.str();
}

std::string catalogue_path(const std::string& directory) {
    if (directory.empty()) throw std::runtime_error("content: the content directory is empty");
    const char last = directory[directory.size() - 1];
    if (last == '/' || last == '\\') return directory + "catalogue.json";
    return directory + "/catalogue.json";
}

// Validates the parsed document and reports the file plus the failing field.
class CatalogueReader {
public:
    CatalogueReader(std::string origin, const Json& root)
        : origin_(std::move(origin)), root_(root) {}

    Catalogue read() {
        if (!root_.is_object()) fail("", "expected a JSON object at the top level");
        for (auto member = root_.begin(); member != root_.end(); ++member) {
            const std::string key = member.key();
            if (key != "version" && key != "actors" && key != "weapons" && key != "passives" &&
                key != "armor" && key != "abilities" && key != "upgrades" && key != "modifiers" &&
                key != "triggers") {
                fail(key, "unknown field");
            }
        }

        const auto version = root_.find("version");
        if (version != root_.end()) {
            if (!version->is_number() || version->get<double>() != 1.0) {
                fail("version", "unsupported catalogue version, expected 1");
            }
        }

        Catalogue catalogue;
        read_modifiers(catalogue);
        read_triggers(catalogue);
        read_weapons(catalogue);
        read_passives(catalogue);
        read_armor(catalogue);
        read_abilities(catalogue);
        read_upgrades(catalogue);
        read_actors(catalogue);
        validate_armor_characters(catalogue);

        return catalogue;
    }

private:
    [[noreturn]] void fail(const std::string& where, const std::string& message) const {
        throw std::runtime_error(origin_ + ": " + (where.empty() ? std::string("catalogue") : where) + ": " + message);
    }

    const Json& require(const Json& object, const std::string& key, const std::string& where) const {
        const auto found = object.find(key);
        if (found == object.end()) fail(where, "missing required field '" + key + "'");
        return *found;
    }

    void reject_unknown_fields(const Json& object, const std::string& where,
                               const std::vector<std::string>& allowed) const {
        for (auto member = object.begin(); member != object.end(); ++member) {
            const std::string key = member.key();
            bool known = false;
            for (const std::string& candidate : allowed) {
                if (candidate == key) {
                    known = true;
                    break;
                }
            }
            if (!known) fail(where + "." + key, "unknown field");
        }
    }

    void validate_identifier(const std::string& value, const std::string& where) const {
        if (value.empty()) fail(where, "must not be empty");
        if (value.size() > 64) fail(where, "must be at most 64 characters");
        if (!(value[0] >= 'a' && value[0] <= 'z')) fail(where, "must start with a lowercase letter");
        for (const char character : value) {
            const bool allowed = (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
                                 character == '_' || character == '-';
            if (!allowed) fail(where, "may only contain lowercase letters, digits, '_' and '-'");
        }
    }

    std::string read_identifier(const Json& object, const std::string& where) const {
        const Json& id = require(object, "id", where);
        if (!id.is_string()) fail(where + ".id", "expected a string");

        const std::string value = id.get<std::string>();
        validate_identifier(value, where + ".id");
        return value;
    }

    // An optional identifier-valued reference: absent means the empty string.
    std::string read_optional_identifier(const Json& object, const std::string& key,
                                         const std::string& where) const {
        const auto found = object.find(key);
        if (found == object.end()) return {};
        if (!found->is_string()) fail(where + "." + key, "expected a string");
        const std::string value = found->get<std::string>();
        validate_identifier(value, where + "." + key);
        return value;
    }

    int read_integer(const Json& object, const std::string& key, const std::string& where,
                     int minimum, int maximum) const {
        const Json& value = require(object, key, where);
        if (!value.is_number()) fail(where + "." + key, "expected an integer");
        const double number = value.get<double>();
        if (!std::isfinite(number) || std::floor(number) != number) fail(where + "." + key, "expected a whole number");
        if (number < static_cast<double>(minimum) || number > static_cast<double>(maximum)) {
            fail(where + "." + key, "must be between " + std::to_string(minimum) + " and " + std::to_string(maximum));
        }
        return static_cast<int>(number);
    }

    // An optional integer field: the fallback applies when the key is absent.
    int read_optional_integer(const Json& object, const std::string& key, const std::string& where,
                             int fallback, int minimum, int maximum) const {
        if (object.find(key) == object.end()) return fallback;
        return read_integer(object, key, where, minimum, maximum);
    }

    std::vector<std::string> read_string_array(const Json& object, const std::string& key,
                                               const std::string& where, std::size_t maximum,
                                               bool required) const {
        const auto found = object.find(key);
        if (found == object.end()) {
            if (required) fail(where, "missing required field '" + key + "'");
            return {};
        }
        if (!found->is_array()) fail(where + "." + key, "expected an array of strings");
        if (found->size() > maximum) {
            fail(where + "." + key, "must contain at most " + std::to_string(maximum) + " entries");
        }
        std::vector<std::string> values;
        values.reserve(found->size());
        for (std::size_t index = 0; index < found->size(); ++index) {
            const Json& item = found->at(index);
            const std::string entry = where + "." + key + "[" + std::to_string(index) + "]";
            if (!item.is_string()) fail(entry, "expected a string");
            const std::string value = item.get<std::string>();
            if (value.empty()) fail(entry, "must not be empty");
            values.push_back(value);
        }
        return values;
    }

    ActorKind read_actor_kind(const Json& object, const std::string& where) const {
        const Json& kind = require(object, "kind", where);
        if (!kind.is_string()) fail(where + ".kind", "expected a string");
        const std::string value = kind.get<std::string>();
        if (value == "player") return ActorKind::player;
        if (value == "enemy") return ActorKind::enemy;
        fail(where + ".kind", "expected 'player' or 'enemy'");
    }

    WeaponKind read_weapon_kind(const Json& object, const std::string& where) const {
        const Json& kind = require(object, "kind", where);
        if (!kind.is_string()) fail(where + ".kind", "expected a string");
        const std::string value = kind.get<std::string>();
        if (value == "melee") return WeaponKind::melee;
        if (value == "ranged") return WeaponKind::ranged;
        // A magic weapon casts along the ranged geometry; content validates its range the same
        // way and only the combat behaviour differs.
        if (value == "magic") return WeaponKind::magic;
        fail(where + ".kind", "expected 'melee', 'ranged' or 'magic'");
    }

    ModifierKind read_modifier_kind(const Json& object, const std::string& where) const {
        const Json& kind = require(object, "kind", where);
        if (!kind.is_string()) fail(where + ".kind", "expected a string");
        const std::string value = kind.get<std::string>();
        if (value == "flat") return ModifierKind::flat;
        if (value == "multiplier") return ModifierKind::multiplier;
        fail(where + ".kind", "expected 'flat' or 'multiplier'");
    }

    TriggerEvent read_trigger_event(const Json& object, const std::string& where) const {
        const Json& event = require(object, "event", where);
        if (!event.is_string()) fail(where + ".event", "expected a string");
        const std::string value = event.get<std::string>();
        if (value == "hit_dealt") return TriggerEvent::hit_dealt;
        if (value == "hit_taken") return TriggerEvent::hit_taken;
        if (value == "defeat_dealt") return TriggerEvent::defeat_dealt;
        if (value == "defeat_taken") return TriggerEvent::defeat_taken;
        fail(where + ".event",
             "expected 'hit_dealt', 'hit_taken', 'defeat_dealt' or 'defeat_taken'");
    }

    EffectTarget read_effect_target(const Json& object, const std::string& where) const {
        const Json& target = require(object, "target", where);
        if (!target.is_string()) fail(where + ".target", "expected a string");
        const std::string value = target.get<std::string>();
        if (value == "event_source") return EffectTarget::event_source;
        if (value == "event_target") return EffectTarget::event_target;
        fail(where + ".target", "expected 'event_source' or 'event_target'");
    }

    void read_modifiers(Catalogue& catalogue) const {
        const auto modifiers = root_.find("modifiers");
        if (modifiers == root_.end()) return;
        if (!modifiers->is_array()) fail("modifiers", "expected an array of modifier definitions");

        for (std::size_t index = 0; index < modifiers->size(); ++index) {
            const std::string where = "modifiers[" + std::to_string(index) + "]";
            const Json& item = modifiers->at(index);
            if (!item.is_object()) fail(where, "expected a modifier object");

            ModifierDefinition modifier;
            modifier.id = read_identifier(item, where);
            modifier.kind = read_modifier_kind(item, where);
            if (modifier.kind == ModifierKind::flat) {
                reject_unknown_fields(item, where, {"id", "kind", "flat"});
                modifier.flat = read_integer(item, "flat", where, -100, 100);
            } else {
                reject_unknown_fields(item, where, {"id", "kind", "numerator", "denominator"});
                // A multiplier is never negative: the denominator is positive and the numerator
                // nonnegative, so damage can be reduced but never inverted.
                modifier.numerator = read_integer(item, "numerator", where, 0, 100);
                modifier.denominator = read_integer(item, "denominator", where, 1, 100);
            }

            if (catalogue.modifiers.find(modifier.id) != catalogue.modifiers.end()) {
                fail(where + ".id", "duplicate modifier definition '" + modifier.id + "'");
            }
            catalogue.modifiers.emplace(modifier.id, modifier);
        }
    }

    void read_triggers(Catalogue& catalogue) const {
        const auto triggers = root_.find("triggers");
        if (triggers == root_.end()) return;
        if (!triggers->is_array()) fail("triggers", "expected an array of trigger definitions");

        for (std::size_t index = 0; index < triggers->size(); ++index) {
            const std::string where = "triggers[" + std::to_string(index) + "]";
            const Json& item = triggers->at(index);
            if (!item.is_object()) fail(where, "expected a trigger object");
            reject_unknown_fields(item, where, {"id", "event", "target", "damage"});

            TriggerDefinition trigger;
            trigger.id = read_identifier(item, where);
            trigger.event = read_trigger_event(item, where);
            trigger.target = read_effect_target(item, where);
            // Fixed damage only: a trigger never re-applies weapon, passive or profile bonuses.
            trigger.damage = read_integer(item, "damage", where, 0, 100);

            if (catalogue.triggers.find(trigger.id) != catalogue.triggers.end()) {
                fail(where + ".id", "duplicate trigger definition '" + trigger.id + "'");
            }
            catalogue.triggers.emplace(trigger.id, trigger);
        }
    }

    // Resolve a list of modifier IDs against the catalogue, reporting the failing entry.
    std::vector<std::string> read_modifier_references(const Json& object, const std::string& where,
                                                     const Catalogue& catalogue) const {
        std::vector<std::string> definitions = read_string_array(object, "modifiers", where, 8, false);
        for (std::size_t index = 0; index < definitions.size(); ++index) {
            if (catalogue.modifiers.find(definitions[index]) == catalogue.modifiers.end()) {
                fail(where + ".modifiers[" + std::to_string(index) + "]",
                     "unknown modifier '" + definitions[index] + "'");
            }
        }
        return definitions;
    }

    void read_weapons(Catalogue& catalogue) const {
        const auto weapons = root_.find("weapons");
        if (weapons == root_.end()) return;
        if (!weapons->is_array()) fail("weapons", "expected an array of weapon definitions");

        for (std::size_t index = 0; index < weapons->size(); ++index) {
            const std::string where = "weapons[" + std::to_string(index) + "]";
            const Json& item = weapons->at(index);
            if (!item.is_object()) fail(where, "expected a weapon object");
            reject_unknown_fields(item, where,
                                  {"id", "kind", "damage", "range", "cooldown_ticks", "modifiers",
                                   "roll_pool"});

            WeaponDefinition weapon;
            weapon.id = read_identifier(item, where);
            weapon.kind = read_weapon_kind(item, where);
            weapon.damage = read_integer(item, "damage", where, 1, 100);
            weapon.range = read_integer(item, "range", where, 1, 24);
            weapon.cooldown_ticks = static_cast<unsigned>(read_integer(item, "cooldown_ticks", where, 1, 600));
            weapon.modifiers = read_modifier_references(item, where, catalogue);
            // A roll pool is an optional, non-empty list of distinct modifier definitions; the
            // purchase picks exactly one entry, so a duplicate would silently bias the roll.
            weapon.roll_pool = read_string_array(item, "roll_pool", where, 4, false);
            if (item.find("roll_pool") != item.end() && weapon.roll_pool.empty()) {
                fail(where + ".roll_pool", "must contain at least one modifier");
            }
            for (std::size_t entry = 0; entry < weapon.roll_pool.size(); ++entry) {
                if (catalogue.modifiers.find(weapon.roll_pool[entry]) == catalogue.modifiers.end()) {
                    fail(where + ".roll_pool[" + std::to_string(entry) + "]",
                         "unknown modifier '" + weapon.roll_pool[entry] + "'");
                }
                for (std::size_t earlier = 0; earlier < entry; ++earlier) {
                    if (weapon.roll_pool[earlier] == weapon.roll_pool[entry]) {
                        fail(where + ".roll_pool[" + std::to_string(entry) + "]",
                             "duplicate modifier '" + weapon.roll_pool[entry] + "'");
                    }
                }
            }

            if (weapon.kind == WeaponKind::melee && weapon.range != 1) {
                fail(where + ".range", "a melee weapon must have range 1");
            }
            if (catalogue.weapons.find(weapon.id) != catalogue.weapons.end()) {
                fail(where + ".id", "duplicate weapon definition '" + weapon.id + "'");
            }
            catalogue.weapons.emplace(weapon.id, weapon);
        }
    }

    void read_passives(Catalogue& catalogue) const {
        const auto passives = root_.find("passives");
        if (passives == root_.end()) return;
        if (!passives->is_array()) fail("passives", "expected an array of passive definitions");

        for (std::size_t index = 0; index < passives->size(); ++index) {
            const std::string where = "passives[" + std::to_string(index) + "]";
            const Json& item = passives->at(index);
            if (!item.is_object()) fail(where, "expected a passive object");
            reject_unknown_fields(item, where, {"id", "damage_bonus", "modifiers"});

            PassiveDefinition passive;
            passive.id = read_identifier(item, where);
            passive.damage_bonus = read_optional_integer(item, "damage_bonus", where, 0, 0, 20);
            passive.modifiers = read_modifier_references(item, where, catalogue);

            if (catalogue.passives.find(passive.id) != catalogue.passives.end()) {
                fail(where + ".id", "duplicate passive definition '" + passive.id + "'");
            }
            catalogue.passives.emplace(passive.id, passive);
        }
    }

    // Body armor definitions: a stable id plus optional modifier references, resolved against
    // the modifiers already read. A piece carries no stat outside the shared modifier path.
    void read_armor(Catalogue& catalogue) const {
        const auto armor = root_.find("armor");
        if (armor == root_.end()) return;
        if (!armor->is_array()) fail("armor", "expected an array of armor definitions");

        for (std::size_t index = 0; index < armor->size(); ++index) {
            const std::string where = "armor[" + std::to_string(index) + "]";
            const Json& item = armor->at(index);
            if (!item.is_object()) fail(where, "expected an armor object");
            reject_unknown_fields(item, where, {"id", "modifiers", "rarity", "characters"});

            ArmorDefinition definition;
            definition.id = read_identifier(item, where);
            // Optional presentation tier. Only the two shipped tiers are accepted, and the
            // default keeps catalogues written before rarity was published valid.
            definition.rarity = read_optional_identifier(item, "rarity", where);
            if (definition.rarity.empty()) definition.rarity = "common";
            if (definition.rarity != "common" && definition.rarity != "rare") {
                fail(where + ".rarity", "expected 'common' or 'rare'");
            }
            // Optional character restriction; resolved against the actors after they are read.
            definition.characters = read_string_array(item, "characters", where, 2, false);
            definition.modifiers = read_modifier_references(item, where, catalogue);

            if (catalogue.armor.find(definition.id) != catalogue.armor.end()) {
                fail(where + ".id", "duplicate armor definition '" + definition.id + "'");
            }
            catalogue.armor.emplace(definition.id, definition);
        }
    }

    // A body item may restrict itself to named player characters. The restriction is load-time
    // content: an unknown or non-player reference is a catalogue error, not a silent no-op.
    void validate_armor_characters(const Catalogue& catalogue) const {
        for (const auto& entry : catalogue.armor) {
            for (const std::string& character : entry.second.characters) {
                const auto actor = catalogue.actors.find(character);
                if (actor == catalogue.actors.end() || actor->second.kind != ActorKind::player) {
                    fail("armor", "armor '" + entry.first + "' restricts unknown player character '" +
                                      character + "'");
                }
            }
        }
    }

    // Active character abilities: one fixed-damage area action with its own cooldown. The
    // radius is Manhattan tiles, so a diagonal neighbour is at distance 2 and included.
    void read_abilities(Catalogue& catalogue) const {
        const auto abilities = root_.find("abilities");
        if (abilities == root_.end()) return;
        if (!abilities->is_array()) fail("abilities", "expected an array of ability definitions");

        for (std::size_t index = 0; index < abilities->size(); ++index) {
            const std::string where = "abilities[" + std::to_string(index) + "]";
            const Json& item = abilities->at(index);
            if (!item.is_object()) fail(where, "expected an ability object");
            reject_unknown_fields(item, where, {"id", "damage", "radius", "cooldown_ticks"});

            AbilityDefinition ability;
            ability.id = read_identifier(item, where);
            ability.damage = read_integer(item, "damage", where, 1, 100);
            ability.radius = read_integer(item, "radius", where, 1, 3);
            ability.cooldown_ticks = static_cast<unsigned>(read_integer(item, "cooldown_ticks", where, 1, 600));

            if (catalogue.abilities.find(ability.id) != catalogue.abilities.end()) {
                fail(where + ".id", "duplicate ability definition '" + ability.id + "'");
            }
            catalogue.abilities.emplace(ability.id, ability);
        }
    }

    void read_upgrades(Catalogue& catalogue) const {
        const auto upgrades = root_.find("upgrades");
        if (upgrades == root_.end()) return;
        if (!upgrades->is_array()) fail("upgrades", "expected an array of upgrade definitions");

        for (std::size_t index = 0; index < upgrades->size(); ++index) {
            const std::string where = "upgrades[" + std::to_string(index) + "]";
            const Json& item = upgrades->at(index);
            if (!item.is_object()) fail(where, "expected an upgrade object");
            reject_unknown_fields(item, where, {"id", "damage_bonus_per_level"});

            UpgradeDefinition upgrade;
            upgrade.id = read_identifier(item, where);
            upgrade.damage_bonus_per_level = read_integer(item, "damage_bonus_per_level", where, 1, 20);

            if (catalogue.upgrades.find(upgrade.id) != catalogue.upgrades.end()) {
                fail(where + ".id", "duplicate upgrade definition '" + upgrade.id + "'");
            }
            catalogue.upgrades.emplace(upgrade.id, upgrade);
        }
    }

    void read_actors(Catalogue& catalogue) const {
        const auto actors = root_.find("actors");
        if (actors == root_.end()) fail("actors", "missing required array of actor definitions");
        if (!actors->is_array()) fail("actors", "expected an array of actor definitions");

        for (std::size_t index = 0; index < actors->size(); ++index) {
            const std::string where = "actors[" + std::to_string(index) + "]";
            const Json& item = actors->at(index);
            if (!item.is_object()) fail(where, "expected an actor object");

            ActorDefinition actor;
            actor.id = read_identifier(item, where);
            actor.kind = read_actor_kind(item, where);
            if (actor.kind == ActorKind::player) {
                reject_unknown_fields(item, where,
                                      {"id", "kind", "initial_hp", "weapons", "passives", "unlock",
                                       "ability", "triggers", "modifiers"});
            } else {
                reject_unknown_fields(item, where,
                                      {"id", "kind", "initial_hp", "attack_damage", "attack_range",
                                       "attack_cooldown_ticks", "projectile", "triggers", "modifiers"});
            }

            actor.initial_hp = read_integer(item, "initial_hp", where, 1, 100000);

            if (actor.kind == ActorKind::player) {
                actor.weapons = read_string_array(item, "weapons", where, 2, true);
                if (actor.weapons.empty()) fail(where + ".weapons", "a player needs at least one weapon");
                for (std::size_t slot = 0; slot < actor.weapons.size(); ++slot) {
                    if (catalogue.weapons.find(actor.weapons[slot]) == catalogue.weapons.end()) {
                        fail(where + ".weapons[" + std::to_string(slot) + "]", "unknown weapon '" + actor.weapons[slot] + "'");
                    }
                }
                actor.passives = read_string_array(item, "passives", where, 8, false);
                for (std::size_t slot = 0; slot < actor.passives.size(); ++slot) {
                    if (catalogue.passives.find(actor.passives[slot]) == catalogue.passives.end()) {
                        fail(where + ".passives[" + std::to_string(slot) + "]",
                             "unknown passive '" + actor.passives[slot] + "'");
                    }
                }
                // Optional gate: this character is selectable only while the loaded profile
                // holds this unlock content ID.
                actor.unlock = read_optional_identifier(item, "unlock", where);
                // Optional active ability, resolved against the abilities read above.
                actor.ability = read_optional_identifier(item, "ability", where);
                if (!actor.ability.empty() &&
                    catalogue.abilities.find(actor.ability) == catalogue.abilities.end()) {
                    fail(where + ".ability", "unknown ability '" + actor.ability + "'");
                }
            } else {
                actor.attack_damage = read_integer(item, "attack_damage", where, 1, 100);
                actor.attack_range = read_integer(item, "attack_range", where, 1, 24);
                actor.attack_cooldown_ticks = static_cast<unsigned>(read_integer(item, "attack_cooldown_ticks", where, 1, 600));
                // Optional travelling shot. Its damage is the actor's own attack_damage, so the
                // catalogue keeps one damage value; this block only times the shot.
                const auto projectile = item.find("projectile");
                if (projectile != item.end()) {
                    const std::string behavior_where = where + ".projectile";
                    if (!projectile->is_object()) fail(behavior_where, "expected an object");
                    reject_unknown_fields(*projectile, behavior_where,
                                          {"telegraph_ticks", "lifetime_ticks"});
                    ProjectileDefinition behavior;
                    behavior.telegraph_ticks = static_cast<unsigned>(read_integer(
                        *projectile, "telegraph_ticks", behavior_where, 0, 600));
                    behavior.lifetime_ticks = static_cast<unsigned>(read_integer(
                        *projectile, "lifetime_ticks", behavior_where, 1, 600));
                    actor.projectile = behavior;
                }
            }

            // Effect instances this actor installs when it enters the world. A player keeps its
            // trigger instances across floors; every spawn installs fresh instances.
            actor.triggers = read_string_array(item, "triggers", where, 8, false);
            for (std::size_t index = 0; index < actor.triggers.size(); ++index) {
                if (catalogue.triggers.find(actor.triggers[index]) == catalogue.triggers.end()) {
                    fail(where + ".triggers[" + std::to_string(index) + "]",
                         "unknown trigger '" + actor.triggers[index] + "'");
                }
            }
            actor.modifiers = read_modifier_references(item, where, catalogue);

            if (catalogue.actors.find(actor.id) != catalogue.actors.end()) {
                fail(where + ".id", "duplicate definition '" + actor.id + "'");
            }
            catalogue.actors.emplace(actor.id, actor);
        }

        bool has_player = false;
        for (const auto& entry : catalogue.actors) {
            if (entry.second.kind == ActorKind::player) has_player = true;
        }
        if (!has_player) fail("actors", "the catalogue needs at least one player definition");

        // An unlock is a permanent character unlock, so it names a defined player character.
        for (const auto& entry : catalogue.actors) {
            if (entry.second.unlock.empty()) continue;
            const auto target = catalogue.actors.find(entry.second.unlock);
            if (target == catalogue.actors.end() || target->second.kind != ActorKind::player) {
                fail("actors", "actor '" + entry.first + "' unlocks unknown player character '" +
                                   entry.second.unlock + "'");
            }
        }
    }

    std::string origin_;
    const Json& root_;
};

} // namespace

const WeaponDefinition* find_weapon(const Catalogue& catalogue, const std::string& id) {
    const auto found = catalogue.weapons.find(id);
    return found == catalogue.weapons.end() ? nullptr : &found->second;
}

const ArmorDefinition* find_armor(const Catalogue& catalogue, const std::string& id) {
    const auto found = catalogue.armor.find(id);
    return found == catalogue.armor.end() ? nullptr : &found->second;
}

const AbilityDefinition* find_ability(const Catalogue& catalogue, const std::string& id) {
    const auto found = catalogue.abilities.find(id);
    return found == catalogue.abilities.end() ? nullptr : &found->second;
}

const ModifierDefinition* find_modifier(const Catalogue& catalogue, const std::string& id) {
    const auto found = catalogue.modifiers.find(id);
    return found == catalogue.modifiers.end() ? nullptr : &found->second;
}

const TriggerDefinition* find_trigger(const Catalogue& catalogue, const std::string& id) {
    const auto found = catalogue.triggers.find(id);
    return found == catalogue.triggers.end() ? nullptr : &found->second;
}

Catalogue load_catalogue(const std::string& directory) {
    const std::string path = catalogue_path(directory);
    const std::string source = read_file(path);

    Json root;
    try {
        root = Json::parse(source);
    } catch (const Json::parse_error& error) {
        throw std::runtime_error("content: invalid JSON: " + path + ": " + error.what());
    }
    return CatalogueReader(path, root).read();
}

} // namespace dcdc
