#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dcdc {
namespace test {

// Internal test support: one step of a shortest route across a floor that a suite has already
// published as rows of characters, with '#' solid. Both native suites walk a floor this way —
// `engine/tests/engine_tests.cpp` drives the whole expedition in the engine's own tick loop and
// `engine/tests/host_tests.cpp` drives the same engine through the WebSocket host — so the
// search lives here instead of being copied into each. Actors are deliberately not part of the
// search: both callers attack whatever stands next to the player before asking for a step.
// This is not part of the host-facing boundary and must not be used by production code.
struct Step {
    int dx = 0;
    int dy = 0;
};

// First step from (from_x, from_y) toward (to_x, to_y). Returns no value when the tiles are the
// same, out of bounds, or when no four-way route exists.
inline std::optional<Step> first_step(const std::vector<std::string>& rows, int from_x, int from_y,
                                      int to_x, int to_y) {
    if (rows.empty()) return std::nullopt;
    const int width = static_cast<int>(rows.front().size());
    const int height = static_cast<int>(rows.size());
    if (width <= 0) return std::nullopt;

    const auto inside = [width, height](int x, int y) {
        return x >= 0 && y >= 0 && x < width && y < height;
    };
    if (!inside(from_x, from_y) || !inside(to_x, to_y)) return std::nullopt;
    if (from_x == to_x && from_y == to_y) return std::nullopt;

    const auto solid = [&rows, &inside](int x, int y) {
        if (!inside(x, y)) return true;
        const std::string& row = rows[static_cast<std::size_t>(y)];
        if (static_cast<std::size_t>(x) >= row.size()) return true;
        return row[static_cast<std::size_t>(x)] == '#';
    };
    const auto index = [width](int x, int y) {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
               static_cast<std::size_t>(x);
    };
    constexpr int kOffsets[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};

    // Breadth-first from the start, then step back from the target until the tile next to it.
    std::vector<int> distance(static_cast<std::size_t>(width) * static_cast<std::size_t>(height),
                              -1);
    std::vector<std::pair<int, int>> queue;
    queue.emplace_back(from_x, from_y);
    distance[index(from_x, from_y)] = 0;
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const std::pair<int, int> current = queue[head];
        for (const auto& offset : kOffsets) {
            const int x = current.first + offset[0];
            const int y = current.second + offset[1];
            if (solid(x, y)) continue;
            if (distance[index(x, y)] != -1) continue;
            distance[index(x, y)] = distance[index(current.first, current.second)] + 1;
            queue.emplace_back(x, y);
        }
    }
    if (distance[index(to_x, to_y)] < 0) return std::nullopt;

    int current_x = to_x;
    int current_y = to_y;
    while (distance[index(current_x, current_y)] > 1) {
        bool advanced = false;
        for (const auto& offset : kOffsets) {
            const int x = current_x + offset[0];
            const int y = current_y + offset[1];
            if (solid(x, y)) continue;
            if (distance[index(x, y)] != distance[index(current_x, current_y)] - 1) continue;
            current_x = x;
            current_y = y;
            advanced = true;
            break;
        }
        if (!advanced) return std::nullopt;
    }
    return Step{current_x - from_x, current_y - from_y};
}

} // namespace test
} // namespace dcdc
