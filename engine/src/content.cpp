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
                key != "upgrades") {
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
        read_weapons(catalogue);
        read_passives(catalogue);
        read_upgrades(catalogue);
        read_actors(catalogue);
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

    std::string read_identifier(const Json& object, const std::string& where) const {
        const Json& id = require(object, "id", where);
        if (!id.is_string()) fail(where + ".id", "expected a string");

        const std::string value = id.get<std::string>();
        if (value.empty()) fail(where + ".id", "must not be empty");
        if (value.size() > 64) fail(where + ".id", "must be at most 64 characters");
        if (!(value[0] >= 'a' && value[0] <= 'z')) fail(where + ".id", "must start with a lowercase letter");
        for (const char character : value) {
            const bool allowed = (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
                                 character == '_' || character == '-';
            if (!allowed) fail(where + ".id", "may only contain lowercase letters, digits, '_' and '-'");
        }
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
        fail(where + ".kind", "expected 'melee' or 'ranged'");
    }

    void read_weapons(Catalogue& catalogue) const {
        const auto weapons = root_.find("weapons");
        if (weapons == root_.end()) return;
        if (!weapons->is_array()) fail("weapons", "expected an array of weapon definitions");

        for (std::size_t index = 0; index < weapons->size(); ++index) {
            const std::string where = "weapons[" + std::to_string(index) + "]";
            const Json& item = weapons->at(index);
            if (!item.is_object()) fail(where, "expected a weapon object");
            reject_unknown_fields(item, where, {"id", "kind", "damage", "range", "cooldown_ticks"});

            WeaponDefinition weapon;
            weapon.id = read_identifier(item, where);
            weapon.kind = read_weapon_kind(item, where);
            weapon.damage = read_integer(item, "damage", where, 1, 100);
            weapon.range = read_integer(item, "range", where, 1, 24);
            weapon.cooldown_ticks = static_cast<unsigned>(read_integer(item, "cooldown_ticks", where, 1, 600));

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
            reject_unknown_fields(item, where, {"id", "damage_bonus"});

            PassiveDefinition passive;
            passive.id = read_identifier(item, where);
            passive.damage_bonus = read_integer(item, "damage_bonus", where, 1, 20);

            if (catalogue.passives.find(passive.id) != catalogue.passives.end()) {
                fail(where + ".id", "duplicate passive definition '" + passive.id + "'");
            }
            catalogue.passives.emplace(passive.id, passive);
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
                reject_unknown_fields(item, where, {"id", "kind", "initial_hp", "weapons", "passives"});
            } else {
                reject_unknown_fields(item, where,
                                      {"id", "kind", "initial_hp", "attack_damage", "attack_range", "attack_cooldown_ticks"});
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
            } else {
                actor.attack_damage = read_integer(item, "attack_damage", where, 1, 100);
                actor.attack_range = read_integer(item, "attack_range", where, 1, 24);
                actor.attack_cooldown_ticks = static_cast<unsigned>(read_integer(item, "attack_cooldown_ticks", where, 1, 600));
            }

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
    }

    std::string origin_;
    const Json& root_;
};

} // namespace

const WeaponDefinition* find_weapon(const Catalogue& catalogue, const std::string& id) {
    const auto found = catalogue.weapons.find(id);
    return found == catalogue.weapons.end() ? nullptr : &found->second;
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
