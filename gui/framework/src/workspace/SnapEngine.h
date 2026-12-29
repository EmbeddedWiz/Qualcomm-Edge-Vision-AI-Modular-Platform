#pragma once

#include <QRect>
#include <Qt>
#include <QVector>

namespace evision {

// ------------------------------------------------------------------ #
// Soft snap: align to a target only when the dragged
// edge/corner comes within `radius` of it — sibling window edge,
// canvas edge, or grid line. No forced alignment: outside the
// radius the value passes through unchanged. Pure functions,
// headless-testable.
// ------------------------------------------------------------------ #
class SnapEngine {
public:
    struct Context {
        QRect canvas;           // workspace inner rect
        QVector<QRect> others;  // sibling windows (frame passes them)
        // Soft magnet window (should snap from 3..5 pixels — by hand the
        // windows cannot be placed flush): a SIBLING window edge within
        // this many px pulls
        // the moving edge FLUSH. 5 px keeps the grab forgiving while
        // still reading as "precise" (spec: 5–8 px band).
        int radius = 5;
        int gridStep = 32;      // 0 = no grid targets
    };

    // Per-axis target groups, in snap PRIORITY order (highest first):
    //   1. sibling window edges  -> FLUSH window-to-window (the fix: a
    //      nearby grid line no longer wins over "butt up against a
    //      window", which is why flush hand-placement failed);
    //   2. canvas edges;
    //   3. grid lines.
    struct AxisTargets {
        QVector<int> sibling;
        QVector<int> canvas;
        QVector<int> grid;
    };

    // Aligns the moving window's edges/corners to targets. X and Y
    // are independent; per axis the nearer edge (left/top preferred
    // on ties) wins.
    static QRect snapMove(const Context& ctx, const QRect& moving);

    // Only the DRAGGED edge(s) get aligned; the opposite edge stays
    // at the caller's raw value. Callers build the raw rect with
    // the anchor corner preserved, the engine aligns the moving edge.
    static QRect snapResize(const Context& ctx, const QRect& moving,
                            Qt::Edges dragged);

private:
    static AxisTargets xTargets(const Context& ctx);
    static AxisTargets yTargets(const Context& ctx);
    // `snapped` (out, optional): true when the value actually moved to a
    // target — "no target nearby" must not cancel a snap on the other
    // edge of the moving window. Within `radius`, the highest-priority
    // group that has a hit wins; inside that group the NEAREST target
    // wins (sibling > canvas > grid).
    static int snapValue(int value, const AxisTargets& ax, int radius,
                         bool* snapped = nullptr);
};

} // namespace evision
