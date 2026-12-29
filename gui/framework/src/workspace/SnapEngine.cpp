#include "workspace/SnapEngine.h"

namespace evision {

int SnapEngine::snapValue(int value, const AxisTargets& ax, int radius,
                          bool* snapped)
{
    // Priority cascade (highest first): a SIBLING window edge that is
    // within the radius always wins over a nearer canvas edge or grid
    // line — this is what makes hand-placed windows butt up FLUSH to
    // their neighbors instead of a stray grid line stealing the snap
    // (placing windows flush failed because grid lines and window edges
    // were one flat nearest-wins list). Inside the winning group the
    // nearest target wins.
    const QVector<int>* groups[] = {
        &ax.sibling, &ax.canvas, &ax.grid};
    for (const QVector<int>* g : groups) {
        int best = 0;
        int bestDist = radius + 1;
        for (int t : *g) {
            const int d = qAbs(t - value);
            if (d <= radius && d < bestDist) {
                best = t;
                bestDist = d;
            }
        }
        if (bestDist <= radius) {   // this group has a hit -> stop here
            if (snapped)
                *snapped = true;
            return best;
        }
    }
    if (snapped)
        *snapped = false;
    return value;
}

SnapEngine::AxisTargets SnapEngine::xTargets(const Context& ctx)
{
    AxisTargets t;
    t.canvas << ctx.canvas.left() << ctx.canvas.right();
    for (const QRect& o : ctx.others)
        t.sibling << o.left() << o.right();
    if (ctx.gridStep > 0) {
        const int first =
            ((ctx.canvas.left() + ctx.gridStep - 1) / ctx.gridStep) * ctx.gridStep;
        for (int g = first; g <= ctx.canvas.right(); g += ctx.gridStep)
            t.grid << g;
    }
    return t;
}

SnapEngine::AxisTargets SnapEngine::yTargets(const Context& ctx)
{
    AxisTargets t;
    t.canvas << ctx.canvas.top() << ctx.canvas.bottom();
    for (const QRect& o : ctx.others)
        t.sibling << o.top() << o.bottom();
    if (ctx.gridStep > 0) {
        const int first =
            ((ctx.canvas.top() + ctx.gridStep - 1) / ctx.gridStep) * ctx.gridStep;
        for (int g = first; g <= ctx.canvas.bottom(); g += ctx.gridStep)
            t.grid << g;
    }
    return t;
}

QRect SnapEngine::snapMove(const Context& ctx, const QRect& moving)
{
    const AxisTargets xt = xTargets(ctx);
    const AxisTargets yt = yTargets(ctx);
    QRect r = moving;

    // X: a "no target nearby" edge must not cancel a snap of the other
    // edge (only edges that actually snap compete; ties -> left/top).
    bool snapL = false, snapR = false;
    const int L = snapValue(r.left(), xt, ctx.radius, &snapL);
    const int R = snapValue(r.right(), xt, ctx.radius, &snapR);
    const int dL = qAbs(L - r.left());
    const int dR = qAbs(R - r.right());
    if (snapL && (!snapR || dL <= dR))
        r.moveLeft(L);
    else if (snapR)
        r.moveRight(R);

    bool snapT = false, snapB = false;
    const int T = snapValue(r.top(), yt, ctx.radius, &snapT);
    const int B = snapValue(r.bottom(), yt, ctx.radius, &snapB);
    const int dT = qAbs(T - r.top());
    const int dB = qAbs(B - r.bottom());
    if (snapT && (!snapB || dT <= dB))
        r.moveTop(T);
    else if (snapB)
        r.moveBottom(B);
    return r;
}

QRect SnapEngine::snapResize(const Context& ctx, const QRect& moving, Qt::Edges dragged)
{
    const AxisTargets xt = xTargets(ctx);
    const AxisTargets yt = yTargets(ctx);

    int L = moving.left(), T = moving.top();
    int R = moving.right(), B = moving.bottom();
    if (dragged & Qt::LeftEdge)
        L = snapValue(L, xt, ctx.radius);
    if (dragged & Qt::RightEdge)
        R = snapValue(R, xt, ctx.radius);
    if (dragged & Qt::TopEdge)
        T = snapValue(T, yt, ctx.radius);
    if (dragged & Qt::BottomEdge)
        B = snapValue(B, yt, ctx.radius);
    // A snap must never cross the (preserved) opposite edge.
    L = qMin(L, R);
    T = qMin(T, B);
    return QRect(QPoint(L, T), QSize(R - L + 1, B - T + 1));
}

} // namespace evision
