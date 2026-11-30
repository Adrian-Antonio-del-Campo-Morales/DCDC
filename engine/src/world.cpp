#include "world.hpp"

namespace dcdc {

Entity spawn_entity(Id id, const ActorDefinition& definition, Tile tile) {
    Entity entity;
    entity.id = id;
    entity.definition = definition.id;
    entity.kind = definition.kind;
    entity.position = tile;
    entity.hp = definition.initial_hp;
    entity.attack_damage = definition.attack_damage;
    entity.attack_range = definition.attack_range;
    entity.attack_cooldown = definition.attack_cooldown_ticks;
    entity.projectile = definition.projectile;
    return entity;
}

ActorView describe_entity(const Entity& actor) {
    ActorView view;
    view.id = actor.id;
    view.kind = actor.kind;
    view.definition = actor.definition;
    view.x = actor.position.x;
    view.y = actor.position.y;
    view.hp = actor.hp;
    view.boss = actor.boss;
    return view;
}

} // namespace dcdc
