#pragma once
#include "dungeon.hpp"
#include "content.hpp"
#include <map>

namespace dcdc {
// One live actor; health and position belong to this instance.
struct Entity { Id id; std::string definition; ActorKind kind; Tile position; int hp; };
// Active floor and entities in stable ID order. The run allocates IDs across floors.
struct World { Floor floor; std::map<Id, Entity> entities; };
// Construct a live actor from its catalogue definition and an assigned ID.
Entity spawn_entity(Id id, const ActorDefinition& definition, Tile tile);
// Copy one live actor to the immutable representation used in published views.
ActorView describe_entity(const Entity& actor);
} // namespace dcdc
