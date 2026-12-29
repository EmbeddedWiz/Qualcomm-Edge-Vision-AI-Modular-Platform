#include "metrics/FrameTraceMonitor.h"

#include <QHash>
#include <QSet>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>

namespace evision {

namespace {

constexpr int kMaxIssues = 32;
constexpr int kMaxSubSamples = 512;
constexpr double kE2eToleranceMs = 2.0;   // integer ms stamps, contiguous chain

double percentileSorted(const std::vector<double>& sorted, double q)
{
    if (sorted.empty())
        return 0.0;
    const int n = static_cast<int>(sorted.size());
    int idx = static_cast<int>(std::ceil(q * (n - 1)));
    if (idx < 0)
        idx = 0;
    if (idx > n - 1)
        idx = n - 1;
    return sorted[static_cast<size_t>(idx)];
}

// Measure of the union of half-open [start, end) intervals. Parallel
// children overlap -> max; sequential -> sum; never double-counted.
double unionMs(std::vector<std::pair<qint64, qint64>>& iv)
{
    if (iv.empty())
        return 0.0;
    std::sort(iv.begin(), iv.end());
    qint64 curS = iv.front().first;
    qint64 curE = iv.front().second;
    qint64 total = 0;
    for (size_t i = 1; i < iv.size(); ++i) {
        if (iv[i].first <= curE) {
            if (iv[i].second > curE)
                curE = iv[i].second;
        } else {
            total += curE - curS;
            curS = iv[i].first;
            curE = iv[i].second;
        }
    }
    total += curE - curS;
    return static_cast<double>(std::max<qint64>(0, total));
}

} // namespace

FrameTraceMonitor::FrameTraceMonitor()
    : FrameTraceMonitor(Config{})
{
}

FrameTraceMonitor::FrameTraceMonitor(Config cfg)
    : m_cfg(cfg)
{
    if (m_cfg.frameRing < 16)
        m_cfg.frameRing = 16;
    if (m_cfg.maxSpans < 4)
        m_cfg.maxSpans = 4;
    if (m_cfg.ttlMs <= 0)
        m_cfg.ttlMs = 3000;
    if (m_cfg.maxAgeMs <= 0)
        m_cfg.maxAgeMs = 5000;
    m_frames.resize(static_cast<size_t>(m_cfg.frameRing));
}

qint64 FrameTraceMonitor::nowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
        .count();
}

void FrameTraceMonitor::clearFrame(FrameTrace& f)
{
    f.busSequence = 0;
    f.sourceSequence = 0;
    f.sourceEpoch = 0;
    f.captureMs = 0;
    f.dequeuedMs = 0;
    f.convertedMs = 0;
    f.grabMs = 0;
    f.publishedMs = 0;
    f.deliveredMs = 0;
    f.closed = false;
    f.expired = false;
    f.spans.clear();   // keeps capacity: no allocation on the hot path
}

// ------------------------------------------------------------------ #
// Graph declaration
// ------------------------------------------------------------------ #

TraceNodeId FrameTraceMonitor::addNode(const QString& label, TraceNodeId parent,
                                       SpanKind kind, AggMode mode,
                                       double budgetMs)
{
    QMutexLocker lock(&m_mu);
    if (parent != kInvalidTraceNode
        && (parent > static_cast<TraceNodeId>(m_nodes.size()) || parent == 0))
        parent = kInvalidTraceNode;
    NodeDef nd;
    nd.id = static_cast<TraceNodeId>(m_nodes.size()) + 1;
    nd.parent = parent;
    nd.label = label;
    nd.kind = kind;
    nd.mode = mode;
    nd.budgetMs = budgetMs > 0.0 ? budgetMs : 0.0;
    nd.order = m_nodes.size();
    m_nodes.push_back(nd);
    return nd.id;
}

TraceNodeId FrameTraceMonitor::nodeByLabel(const QString& label) const
{
    QMutexLocker lock(&m_mu);
    for (const auto& nd : m_nodes)
        if (nd.label == label)
            return nd.id;
    return kInvalidTraceNode;
}

int FrameTraceMonitor::nodeCount() const
{
    QMutexLocker lock(&m_mu);
    return m_nodes.size();
}

const FrameTraceMonitor::NodeDef*
FrameTraceMonitor::nodeDefLocked(TraceNodeId id) const
{
    if (id == kInvalidTraceNode || id > static_cast<quint32>(m_nodes.size()))
        return nullptr;
    return &m_nodes[static_cast<int>(id) - 1];
}

// ------------------------------------------------------------------ #
// Hot path
// ------------------------------------------------------------------ #

void FrameTraceMonitor::framePublished(const FrameMetaTrace& meta)
{
    if (meta.busSequence == 0)
        return;
    QMutexLocker lock(&m_mu);

    // Same key published twice: keep one record, drop the stale spans.
    if (auto it = m_slot.find(meta.busSequence); it != m_slot.end())
        clearFrame(m_frames[static_cast<size_t>(it.value())]);

    const int idx = m_head;
    FrameTrace& f = m_frames[static_cast<size_t>(idx)];
    if (f.busSequence != 0)
        m_slot.remove(f.busSequence);
    clearFrame(f);
    if (f.spans.capacity() < static_cast<size_t>(m_cfg.maxSpans))
        f.spans.reserve(static_cast<size_t>(m_cfg.maxSpans));

    f.busSequence = meta.busSequence;
    f.sourceSequence = meta.sourceSequence;
    f.sourceEpoch = meta.sourceEpoch;
    f.captureMs = meta.captureMs;
    f.dequeuedMs = meta.dequeuedMs;
    f.convertedMs = meta.convertedMs;
    f.grabMs = meta.grabMs;
    f.publishedMs = meta.publishedMs;

    m_slot.insert(f.busSequence, idx);
    m_head = (m_head + 1) % m_cfg.frameRing;

    // Stamp chain must be non-decreasing (zeros = stage not applicable).
    const qint64 chain[5] = { meta.captureMs, meta.dequeuedMs, meta.convertedMs,
                              meta.grabMs, meta.publishedMs };
    bool badOrder = false;
    qint64 prev = -1;
    for (qint64 t : chain) {
        if (t <= 0)
            continue;
        if (prev >= 0 && t < prev) {
            badOrder = true;
            break;
        }
        prev = t;
    }
    if (badOrder) {
        ++m_validation.nonMonotonic;
        addIssueLocked(f.busSequence, QStringLiteral("stamp-order"),
                       QStringLiteral("capture..publish out of order"));
    }

    // A capture stamp from a different clock domain shows up as a negative
    // or absurdly large capture->publish age.
    if (meta.captureMs > 0 && meta.publishedMs > 0) {
        const qint64 age = meta.publishedMs - meta.captureMs;
        if (age < 0 || age > m_cfg.maxAgeMs) {
            ++m_validation.clockSkew;
            addIssueLocked(f.busSequence, QStringLiteral("clock"),
                           QStringLiteral("capture->publish age %1 ms")
                               .arg(age));
        }
    }
}

void FrameTraceMonitor::frameDelivered(quint64 busSequence, qint64 deliveredMs)
{
    if (busSequence == 0)
        return;
    QMutexLocker lock(&m_mu);
    FrameTrace* f = findFrameLocked(busSequence);
    if (!f) {
        ++m_validation.orphanSpans;
        addIssueLocked(busSequence, QStringLiteral("deliver"),
                       QStringLiteral("delivery for an evicted frame"));
        return;
    }
    if (deliveredMs > 0 && f->deliveredMs == 0)
        f->deliveredMs = deliveredMs;
}

void FrameTraceMonitor::record(const TraceSpan& span)
{
    if (span.node == kInvalidTraceNode)
        return;
    QMutexLocker lock(&m_mu);
    if (span.endMs < span.startMs) {
        ++m_validation.nonMonotonic;
        addIssueLocked(span.busSequence, QStringLiteral("span"),
                       QStringLiteral("span ends before it starts"));
        return;
    }
    FrameTrace* f = findFrameLocked(span.busSequence);
    if (!f || (span.sourceEpoch != 0 && f->sourceEpoch != 0
               && span.sourceEpoch != f->sourceEpoch)) {
        ++m_validation.orphanSpans;
        addIssueLocked(span.busSequence, QStringLiteral("orphan"),
                       QStringLiteral("span without its frame"));
        return;
    }
    for (const TraceSpan& s : f->spans) {
        if (s.node == span.node && s.kind == span.kind) {
            ++m_validation.duplicateSpans;
            addIssueLocked(span.busSequence, QStringLiteral("duplicate"),
                           QStringLiteral("node %1 kind %2")
                               .arg(span.node)
                               .arg(int(span.kind)));
            return;
        }
    }
    if (static_cast<int>(f->spans.size()) >= m_cfg.maxSpans) {
        ++m_validation.overflowSpans;
        addIssueLocked(span.busSequence, QStringLiteral("overflow"),
                       QStringLiteral("more than %1 spans").arg(m_cfg.maxSpans));
        return;
    }
    f->spans.push_back(span);
    if (span.kind == SpanKind::Flow)
        f->closed = true;
}

void FrameTraceMonitor::subscriberSample(TraceNodeId branch,
                                         const SubscriberCounters& c,
                                         qint64 monoMs)
{
    if (branch == kInvalidTraceNode)
        return;
    QMutexLocker lock(&m_mu);
    const NodeDef* nd = nodeDefLocked(branch);
    const QString label = nd ? nd->label : QStringLiteral("node %1").arg(branch);

    // Frames can be in flight (published, not yet delivered/dropped), so
    // completeness is checked one-way; completed > published is impossible.
    const quint64 completed = c.delivered + c.filtered + c.dropped;
    if (completed > c.published) {
        ++m_validation.accountingMismatch;
        addIssueLocked(0, QStringLiteral("accounting"),
                       QStringLiteral("%1: completed %2 > published %3")
                           .arg(label)
                           .arg(completed)
                           .arg(c.published));
    }
    auto& list = m_subs[branch];
    if (!list.isEmpty()) {
        const SubscriberCounters& p = list.last().c;
        if (c.published < p.published || c.delivered < p.delivered
            || c.filtered < p.filtered || c.dropped < p.dropped) {
            ++m_validation.accountingMismatch;
            addIssueLocked(0, QStringLiteral("accounting"),
                           QStringLiteral("%1: cumulative counter went back")
                               .arg(label));
        }
    }
    SubSample s;
    s.monoMs = monoMs;
    s.c = c;
    list.push_back(s);
    if (list.size() > kMaxSubSamples)
        list.remove(0, list.size() - kMaxSubSamples);
}

void FrameTraceMonitor::clearSubscriber(TraceNodeId branch)
{
    if (branch == kInvalidTraceNode)
        return;
    QMutexLocker lock(&m_mu);
    m_subs.remove(branch);
}

// ------------------------------------------------------------------ #
// Aggregation on GUI demand
// ------------------------------------------------------------------ #

FrameTraceMonitor::Snapshot
FrameTraceMonitor::snapshot(qint64 windowMs, qint64 nowMs, TraceSortKey sort,
                            bool ascending) const
{
    QMutexLocker lock(&m_mu);
    Snapshot out;
    out.nowMs = nowMs;
    out.windowMs = windowMs;
    const qint64 win = std::max<qint64>(0, windowMs);
    const qint64 start = nowMs - win;
    const double windowSec = win > 0 ? double(win) / 1000.0 : 0.0;

    // ---- tree shape --------------------------------------------------
    QHash<TraceNodeId, QVector<TraceNodeId>> children;
    QVector<TraceNodeId> roots;
    for (const NodeDef& nd : m_nodes) {
        if (nd.parent == kInvalidTraceNode)
            roots.push_back(nd.id);
        else
            children[nd.parent].push_back(nd.id);
    }

    // ---- frames in window --------------------------------------------
    std::vector<const FrameTrace*> live;
    live.reserve(m_frames.size());
    quint64 abandoned = 0;
    for (const FrameTrace& f : m_frames) {
        if (f.busSequence == 0 || f.publishedMs <= 0)
            continue;
        if (f.publishedMs < start || f.publishedMs > nowMs)
            continue;
        if (!f.closed && nowMs - f.publishedMs > m_cfg.ttlMs) {
            ++abandoned;
            continue;   // expired before finishing: not a valid sample
        }
        live.push_back(&f);
    }
    out.framesInWindow = live.size();

    // ---- per-node values ---------------------------------------------
    QHash<TraceNodeId, std::vector<double>> values;
    QHash<TraceNodeId, std::vector<double>> unionValues;
    QHash<TraceNodeId, Stats> stats;

    for (const FrameTrace* f : live) {
        for (const TraceSpan& s : f->spans) {
            const NodeDef* nd = nodeDefLocked(s.node);
            if (!nd || s.endMs < s.startMs)
                continue;
            const double dur = double(s.endMs - s.startMs);
            if (nd->mode == AggMode::Sample) {
                if (!s.reused)
                    values[s.node].push_back(dur);
            } else if (nd->mode == AggMode::Flow) {
                values[s.node].push_back(dur);   // explicit e2e, reused too
            }
        }
    }

    for (const NodeDef& nd : m_nodes) {
        if (nd.mode != AggMode::Union)
            continue;
        QVector<TraceNodeId> desc;
        std::function<void(TraceNodeId)> collect = [&](TraceNodeId id) {
            desc.push_back(id);
            for (TraceNodeId c : children.value(id))
                collect(c);
        };
        collect(nd.id);
        QSet<TraceNodeId> inSet;
        for (TraceNodeId d : desc)
            inSet.insert(d);

        auto& outv = unionValues[nd.id];
        for (const FrameTrace* f : live) {
            std::vector<std::pair<qint64, qint64>> iv;
            for (const TraceSpan& s : f->spans) {
                if (!inSet.contains(s.node) || s.kind == SpanKind::Flow
                    || s.reused || s.endMs < s.startMs)
                    continue;
                iv.emplace_back(s.startMs, s.endMs);
            }
            if (!iv.empty())
                outv.push_back(unionMs(iv));
        }
    }

    // ---- stats ---------------------------------------------------------
    auto finish = [&](TraceNodeId id, const std::vector<double>& raw) {
        Stats st;
        if (!raw.empty()) {
            std::vector<double> v = raw;
            std::sort(v.begin(), v.end());
            st.n = static_cast<int>(v.size());
            st.p50 = percentileSorted(v, 0.50);
            st.p95 = percentileSorted(v, 0.95);
            st.p99 = percentileSorted(v, 0.99);
            st.maxV = v.back();
            double sum = 0.0;
            for (double x : v)
                sum += x;
            st.mean = sum / v.size();
            st.fps = windowSec > 0 ? st.n / windowSec : 0.0;
        }
        stats.insert(id, st);
    };
    for (auto it = values.constBegin(); it != values.constEnd(); ++it)
        finish(it.key(), it.value());
    for (auto it = unionValues.constBegin(); it != unionValues.constEnd(); ++it)
        finish(it.key(), it.value());

    // ---- dropped per branch (subscriber deltas) -----------------------
    for (auto it = m_subs.constBegin(); it != m_subs.constEnd(); ++it) {
        const auto& list = it.value();
        if (list.isEmpty())
            continue;
        const SubSample* base = nullptr;
        for (const SubSample& s : list) {
            if (s.monoMs <= start)
                base = &s;   // last sample at or before the window start
        }
        if (!base)
            base = &list.first();
        const SubSample& last = list.last();
        quint64 d = 0;
        if (last.c.dropped >= base->c.dropped)
            d = last.c.dropped - base->c.dropped;
        Stats& st = stats[it.key()];
        st.dropped = d;
    }

    // ---- validation (window-local part) -------------------------------
    out.validation = m_validation;
    out.validation.abandonedFrames = abandoned;
    out.validation.e2eMismatch = 0;

    for (const FrameTrace* f : live) {
        // Both branches instrument a frame from their own callbacks; give
        // them a moment before judging, or a flow recorded a few ms early
        // would look like it has gaps.
        if (nowMs - f->publishedMs < 100)
            continue;
        for (const TraceSpan& flow : f->spans) {
            if (flow.kind != SpanKind::Flow || flow.endMs <= flow.startMs)
                continue;
            std::vector<std::pair<qint64, qint64>> iv;
            qint64 firstStart = std::numeric_limits<qint64>::max();
            for (const TraceSpan& s : f->spans) {
                if (s.kind == SpanKind::Flow || s.reused)
                    continue;
                const qint64 a = std::max(s.startMs, flow.startMs);
                const qint64 b = std::min(s.endMs, flow.endMs);
                if (b > a) {
                    iv.emplace_back(a, b);
                    firstStart = std::min(firstStart, a);
                }
            }
            if (iv.empty())
                continue;   // nothing instrumented inside: cannot judge
            // A flow whose head (capture..first component) has no segments
            // yet is not judgeable — the prefix is simply recorded by
            // another branch that may not have run.
            if (firstStart > flow.startMs + static_cast<qint64>(kE2eToleranceMs))
                continue;
            const double u = unionMs(iv);
            const double want = double(flow.endMs - flow.startMs);
            if (std::fabs(u - want) > kE2eToleranceMs) {
                ++out.validation.e2eMismatch;
                if (out.validation.issues.size() < kMaxIssues)
                    out.validation.issues.push_back(
                        TraceIssue{ f->busSequence, QStringLiteral("e2e"),
                                    QStringLiteral("flow %1 ms vs segments %2 ms")
                                        .arg(want)
                                        .arg(u) });
            }
        }
    }

    // ---- rows (depth-first; siblings sorted, parents in order) --------
    auto rowLabel = [&](TraceNodeId id) {
        const NodeDef* nd = nodeDefLocked(id);
        return nd ? nd->label : QStringLiteral("?");
    };
    auto sortIds = [&](QVector<TraceNodeId>& ids) {
        if (sort == TraceSortKey::Pipeline || ids.size() < 2)
            return;   // declaration order: stable, no jitter
        auto cmp = [&](TraceNodeId a, TraceNodeId b) {
            const Stats sa = stats.value(a);
            const Stats sb = stats.value(b);
            if (sort != TraceSortKey::Name) {
                const bool ha = sa.n > 0;
                const bool hb = sb.n > 0;
                if (ha != hb)
                    return ha;   // rows without data always sink, either order
            }
            int c = 0;
            switch (sort) {
            case TraceSortKey::Name:
                c = QString::compare(rowLabel(a), rowLabel(b),
                                     Qt::CaseInsensitive);
                break;
            case TraceSortKey::P50:
                c = sa.p50 < sb.p50 ? -1 : (sa.p50 > sb.p50 ? 1 : 0);
                break;
            case TraceSortKey::P95:
                c = sa.p95 < sb.p95 ? -1 : (sa.p95 > sb.p95 ? 1 : 0);
                break;
            case TraceSortKey::P99:
                c = sa.p99 < sb.p99 ? -1 : (sa.p99 > sb.p99 ? 1 : 0);
                break;
            case TraceSortKey::Max:
                c = sa.maxV < sb.maxV ? -1 : (sa.maxV > sb.maxV ? 1 : 0);
                break;
            case TraceSortKey::Fps:
                c = sa.fps < sb.fps ? -1 : (sa.fps > sb.fps ? 1 : 0);
                break;
            case TraceSortKey::Dropped:
                c = sa.dropped < sb.dropped ? -1
                    : (sa.dropped > sb.dropped ? 1 : 0);
                break;
            case TraceSortKey::Pipeline:
                break;
            }
            if (c == 0)
                c = a < b ? -1 : (a > b ? 1 : 0);
            return ascending ? c < 0 : c > 0;
        };
        std::stable_sort(ids.begin(), ids.end(), cmp);
    };

    std::function<void(TraceNodeId, int)> build = [&](TraceNodeId id, int depth) {
        const NodeDef* nd = nodeDefLocked(id);
        if (!nd)
            return;
        NodeRow row;
        row.id = id;
        row.parent = nd->parent;
        row.depth = depth;
        row.label = nd->label;
        row.kind = nd->kind;
        row.mode = nd->mode;
        row.budgetMs = nd->budgetMs;
        row.stats = stats.value(id);
        QVector<TraceNodeId> kids = children.value(id);
        row.hasChildren = !kids.isEmpty();
        if (nd->budgetMs > 0.0 && row.stats.n > 0) {
            if (row.stats.p95 <= nd->budgetMs)
                row.health = 0;
            else if (row.stats.p95 <= 2.0 * nd->budgetMs)
                row.health = 1;
            else
                row.health = 2;
        }
        out.rows.push_back(row);
        sortIds(kids);
        for (TraceNodeId k : kids)
            build(k, depth + 1);
    };
    for (TraceNodeId r : roots)
        build(r, 0);

    return out;
}

// ------------------------------------------------------------------ #
// Diagnostics
// ------------------------------------------------------------------ #

quint64 FrameTraceMonitor::frameCount() const
{
    QMutexLocker lock(&m_mu);
    return static_cast<quint64>(m_slot.size());
}

bool FrameTraceMonitor::hasFrame(quint64 busSequence) const
{
    QMutexLocker lock(&m_mu);
    return m_slot.contains(busSequence);
}

ValidationSummary FrameTraceMonitor::validation() const
{
    QMutexLocker lock(&m_mu);
    return m_validation;
}

void FrameTraceMonitor::reset()
{
    QMutexLocker lock(&m_mu);
    for (FrameTrace& f : m_frames)
        clearFrame(f);
    m_slot.clear();
    m_head = 0;
    m_subs.clear();
    m_validation = ValidationSummary{};
}

// ------------------------------------------------------------------ #
// Locked helpers
// ------------------------------------------------------------------ #

void FrameTraceMonitor::addIssueLocked(quint64 busSeq, const QString& kind,
                                       const QString& detail)
{
    if (m_validation.issues.size() >= kMaxIssues)
        return;
    m_validation.issues.push_back(TraceIssue{ busSeq, kind, detail });
}

FrameTraceMonitor::FrameTrace*
FrameTraceMonitor::findFrameLocked(quint64 busSeq)
{
    const auto it = m_slot.constFind(busSeq);
    if (it == m_slot.constEnd())
        return nullptr;
    return &m_frames[static_cast<size_t>(it.value())];
}

} // namespace evision
