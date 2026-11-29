#pragma once
#include "dungeon.hpp"
#include "content.hpp"
#include <map>

namespace dcdc {
// One live actor; health, position and combat state belong to this instance.
struct Entity {
    Id id;
    std::string definition;
    ActorKind kind;
    Tile position;
    int hp;
    // Combat stats copied from the catalogue definition when the actor is created.
    int attack_damage = 0;
    int attack_range = 0;
    unsigned attack_cooldown = 0;
    unsigned cooldown_remaining = 0;
    bool boss = false;
    // Effect instances installed from the catalogue when the actor was created. They are
    // allocated once and keep their run-local instance IDs for as long as the actor lives,
    // across floors for the player. A hit never allocates here.
    std::vector<TriggerInstance> triggers;
    std::vector<ModifierInstance> modifiers;
};
// Active floor and entities in stable ID order. The run allocates IDs across floors.
struct World { Floor floor; std::map<Id, Entity> entities; };
// Construct a live actor from its catalogue definition and an assigned ID.
Entity spawn_entity(Id id, const ActorDefinition& definition, Tile tile);
// Copy one live actor to the immutable representation used in published views.
ActorView describe_entity(const Entity& actor);
} // namespace dcdc
