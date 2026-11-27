#pragma once
#include "simulation.hpp"
#include <map>

namespace dcdc {
// Immutable definitions shared by every run. Keys are stable JSON content IDs.
struct ActorDefinition { std::string id; ActorKind kind; int initial_hp; };
struct Catalogue { std::map<std::string, ActorDefinition> actors; };
// Read JSON, resolve references, and report the path and field of an invalid definition.
Catalogue load_catalogue(const std::string& directory);
} // namespace dcdc
