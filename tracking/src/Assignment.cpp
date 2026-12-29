#include "Assignment.h"

#include <algorithm>
#include <limits>

namespace evision::tracking::detail {
namespace {

// Classic shortest-augmenting-path Hungarian algorithm (min cost) for a
// square matrix. Returns row -> column, -1 when unassigned.
std::vector<int> hungarianSquare(const std::vector<std::vector<double>>& a)
{
    const int n = int(a.size());
    const double kInf = std::numeric_limits<double>::max() / 4.0;
    std::vector<double> u(n + 1, 0.0);
    std::vector<double> v(n + 1, 0.0);
    std::vector<int> p(n + 1, 0);
    std::vector<int> way(n + 1, 0);

    for (int i = 1; i <= n; ++i) {
        p[0] = i;
        int j0 = 0;
        std::vector<double> minv(n + 1, kInf);
        std::vector<char> used(n + 1, 0);
        do {
            used[j0] = 1;
            const int i0 = p[j0];
            double delta = kInf;
            int j1 = 0;
            for (int j = 1; j <= n; ++j) {
                if (used[j])
                    continue;
                const double cur = a[i0 - 1][j - 1] - u[i0] - v[j];
                if (cur < minv[j]) {
                    minv[j] = cur;
                    way[j] = j0;
                }
                if (minv[j] < delta) {
                    delta = minv[j];
                    j1 = j;
                }
            }
            for (int j = 0; j <= n; ++j) {
                if (used[j]) {
                    u[p[j]] += delta;
                    v[j] -= delta;
                } else {
                    minv[j] -= delta;
                }
            }
            j0 = j1;
        } while (p[j0] != 0);
        do {
            const int j1 = way[j0];
            p[j0] = p[j1];
            j0 = j1;
        } while (j0 != 0);
    }

    std::vector<int> rowToCol(n, -1);
    for (int j = 1; j <= n; ++j)
        if (p[j] != 0)
            rowToCol[p[j] - 1] = j - 1;
    return rowToCol;
}

} // namespace

std::vector<std::pair<int, int>> linearAssignment(
    const std::vector<std::vector<double>>& cost, double maxCost)
{
    std::vector<std::pair<int, int>> out;
    const int rows = int(cost.size());
    if (rows == 0)
        return out;
    const int cols = int(cost[0].size());
    if (cols == 0)
        return out;

    // Same construction as lapjv's cost_limit: an edge above the limit is
    // not a candidate. The veto value must dwarf any real 1-IoU cost.
    constexpr double kForbidden = 1.0e9;
    const int n = std::max(rows, cols);
    std::vector<std::vector<double>> a(n, std::vector<double>(n, 0.0));
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) {
            const double v = cost[r][c];
            a[r][c] = (v > maxCost) ? kForbidden : v;
        }

    const std::vector<int> assign = hungarianSquare(a);
    for (int r = 0; r < rows; ++r) {
        const int c = assign[r];
        if (c < 0 || c >= cols)
            continue;
        if (cost[r][c] <= maxCost)
            out.emplace_back(r, c);
    }
    return out;
}

} // namespace evision::tracking::detail
