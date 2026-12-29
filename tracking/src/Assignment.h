#pragma once

// Hungarian assignment used by ByteTrack's linear_assignment().
// Upstream calls lap.lapjv(cost, extend_cost=True, cost_limit=thresh);
// here the same result is produced by forbidding edges above maxCost and
// dropping any leftover forbidden pair. Optimal assignment, O(n^3).

#include <utility>
#include <vector>

namespace evision::tracking::detail {

// cost: rows x cols (any shape). Returns matched {row, col} pairs whose
// cost is <= maxCost. Unmatched rows/columns are simply absent.
std::vector<std::pair<int, int>> linearAssignment(
    const std::vector<std::vector<double>>& cost, double maxCost);

} // namespace evision::tracking::detail
