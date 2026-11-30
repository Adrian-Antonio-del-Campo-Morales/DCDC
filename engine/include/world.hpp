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
    // Copied from the catalogue definition. Present for the enemy that fires travelling shots.
    std::optional<ProjectileDefinition> projectile;
};
// One travelling enemy shot. Its ID comes from the run's entity allocator, so it is unique
// within the run. The direction is fixed at fire time: the bolt never homes, which lets a
// moving player leave the line before impact. Modifier instances are captured at fire time so
// a later owner death cannot change the shot's damage build.
struct Projectile {
    Id id = 0;
    Id owner = 0;
    std::string definition;
    Tile position{0, 0};
    int dx = 0;
    int dy = 0;
    int damage = 0;
    unsigned telegraph_ticks = 0;
    unsigned lifetime_ticks = 0;
    std::vector<ModifierInstance> modifiers;
};
// Active floor, entities in stable ID order and travelling shots in stable ID order. The run
// allocates IDs across floors for both maps.
struct World {
    Floor floor;
    std::map<Id, Entity> entities;
    std::map<Id, Projectile> projectiles;
};
// Construct a live actor from its catalogue definition and an assigned ID.
Entity spawn_entity(Id id, const ActorDefinition& definition, Tile tile);
// Copy one live actor to the immutable representation used in published views.
ActorView describe_entity(const Entity& actor);
} // namespace dcdc
