#pragma once

#include <QHash>
#include <QMutex>
#include <QString>
#include <QVector>

#include <cstdint>
#include <vector>

namespace evision {

// ------------------------------------------------------------------ #
// FrameTraceMonitor — PER-FRAME latency traces of the whole block graph.
// It measures the path from physical capture to the displayed result,
// presents sequential stages and parallel processing branches as nested
// branches, and never mixes the latencies of different frames or of
// different branches.
//
// Why it is NOT LatencyMonitor: the flat meter keeps one ring of numbers
// per stage name, so a sample cannot be tied to the frame that produced
// it and two branches recording the same stage name would merge. Here the
// source of truth is ONE bounded ring of per-frame records keyed by the
// FrameBus sequence number (process-global, assigned in publishFrame and
// never reset), and every span carries (busSequence, sourceEpoch, nodeId).
// End-to-end is computed per frame; branch aggregates are unions of the
// spans of THAT frame, never a sum over means.
//
// Three span kinds make that split structural:
//   Process — compute time inside one component (convert, detect, paint);
//   Queue   — waiting between components (bus queue, paint wait);
//   Flow    — the explicit end-to-end of one branch (capture -> shown,
//             capture -> result). Flow is derived; it is never added to
//             the union of the segments (that would double-count).
//
// Aggregation modes per node:
//   Sample  — percentile of the node's own spans (a leaf);
//   Union   — measure of the UNION of all descendant spans per frame
//             (parallel children overlap -> max, sequential -> sum, and
//             never more than the wall-clock the frame actually spent);
//   Flow    — the node's own Flow span (a branch end-to-end).
//
// The monitor only STORES and AGGREGATES (no widgets): one short mutex,
// a bounded ring, percentiles sorted on demand from the GUI (~2 Hz).
// Validation counters expose measurement reliability: stamp order,
// flow-vs-segment consistency, clock-domain sanity, subscriber
// accounting, duplicate/orphan spans, abandoned frames.
// ------------------------------------------------------------------ #

using TraceNodeId = quint32;
inline constexpr TraceNodeId kInvalidTraceNode = 0;

enum class SpanKind : quint8 { Flow = 0, Process = 1, Queue = 2 };
enum class AggMode : quint8 { Sample = 0, Union = 1, Flow = 2 };
enum class TraceSortKey : quint8 {
    Pipeline = 0,   // declaration order (stable, no jitter)
    Name,
    P50,
    P95,
    P99,
    Max,
    Fps,
    Dropped
};

// One measured interval: one frame, one node.
struct TraceSpan {
    quint64 busSequence = 0;
    quint64 sourceSequence = 0;
    quint64 sourceEpoch = 0;
    TraceNodeId node = kInvalidTraceNode;
    SpanKind kind = SpanKind::Process;
    qint64 startMs = 0;    // monotonic clock (monoMsNow)
    qint64 endMs = 0;
    // Content-dedupe: no compute happened, the result was reused. The
    // span stays in the ring (so the frame counts as completed) but is
    // excluded from Process/Union percentiles.
    bool reused = false;
};

// The source-side stamps captured at publish time. `framePublished`
// creates the per-frame record from this; later spans attach to it.
struct FrameMetaTrace {
    quint64 busSequence = 0;
    quint64 sourceSequence = 0;
    quint64 sourceEpoch = 0;
    qint64 captureMs = 0;
    qint64 dequeuedMs = 0;
    qint64 convertedMs = 0;
    qint64 grabMs = 0;
    qint64 publishedMs = 0;
};

// Cumulative subscriber counters, sampled by the host ~1 Hz. The identity
// published == delivered + filtered + dropped is what the monitor checks.
struct SubscriberCounters {
    quint64 published = 0;
    quint64 delivered = 0;
    quint64 filtered = 0;
    quint64 dropped = 0;
};

// The seam the video layer calls. Lives here (not in the concrete
// monitor) so FrameBusBridge stays independent of the metrics module.
class ITraceSink {
public:
    virtual ~ITraceSink() = default;
    virtual void framePublished(const FrameMetaTrace& meta) = 0;
    virtual void frameDelivered(quint64 busSequence, qint64 deliveredMs) = 0;
};

struct TraceIssue {
    quint64 busSequence = 0;
    QString kind;
    QString detail;
};

struct ValidationSummary {
    // Lifetime counters (since reset()).
    quint64 nonMonotonic = 0;       // capture..publish stamps out of order
    quint64 clockSkew = 0;          // capture/publish in different domains
    quint64 accountingMismatch = 0; // completed > published, or counters regressed
    quint64 duplicateSpans = 0;     // same (frame, node) recorded twice
    quint64 orphanSpans = 0;        // span arrived after its frame left the ring
    quint64 overflowSpans = 0;      // frame exceeded maxSpans
    // Counted over the window of the snapshot that produced this copy.
    quint64 e2eMismatch = 0;        // flow span != union of its segments (±2 ms)
    quint64 abandonedFrames = 0;    // no flow span and older than TTL
    QVector<TraceIssue> issues;     // first kMaxIssues, newest dropped

    [[nodiscard]] quint64 total() const
    {
        return nonMonotonic + e2eMismatch + clockSkew + accountingMismatch
               + duplicateSpans + orphanSpans + overflowSpans;
    }
    [[nodiscard]] bool ok() const { return total() == 0; }
};

class FrameTraceMonitor : public ITraceSink {
public:
    struct Config {
        int frameRing = 2048;   // per-frame records kept (≈ 33 s at 60 fps)
        int maxSpans = 32;      // spans per frame
        qint64 ttlMs = 3000;    // no flow span by then -> abandoned
        qint64 maxAgeMs = 5000; // capture -> publish sanity bound
    };

    struct Stats {
        int n = 0;              // frames contributing to this window
        double p50 = 0.0;
        double p95 = 0.0;
        double p99 = 0.0;
        double maxV = 0.0;
        double mean = 0.0;
        double fps = 0.0;       // contributing frames / window seconds
        quint64 dropped = 0;    // subscriber drops attributed to this branch
    };

    struct NodeRow {
        TraceNodeId id = kInvalidTraceNode;
        TraceNodeId parent = kInvalidTraceNode;
        int depth = 0;
        QString label;
        SpanKind kind = SpanKind::Process;
        AggMode mode = AggMode::Sample;
        double budgetMs = 0.0;   // 0 = no budget, Health stays 0
        int health = 0;          // 0 ok, 1 warn (<=2x), 2 critical (>2x)
        bool hasChildren = false;
        Stats stats;
    };

    struct Snapshot {
        QVector<NodeRow> rows;   // depth-first, siblings in sort order
        ValidationSummary validation;
        qint64 nowMs = 0;
        qint64 windowMs = 0;
        quint64 framesInWindow = 0;
    };

    // GCC 13 rejects `Config cfg = {}` here: a default member initializer
    // is not usable in a default argument of its own enclosing class. The
    // two-constructor form keeps Config as the single source of defaults.
    FrameTraceMonitor();
    explicit FrameTraceMonitor(Config cfg);

    // ---- graph declaration (setup only; producers cache the id) ------
    TraceNodeId addNode(const QString& label, TraceNodeId parent,
                        SpanKind kind, AggMode mode, double budgetMs = 0.0);
    TraceNodeId nodeByLabel(const QString& label) const;
    int nodeCount() const;

    // ---- hot path (any thread), O(1) under one short mutex ------------
    void framePublished(const FrameMetaTrace& meta) override;
    void frameDelivered(quint64 busSequence, qint64 deliveredMs) override;
    void record(const TraceSpan& span);
    // Per-branch cumulative counters (host sampler, ~1 Hz). `branch` is
    // the branch's Flow node id: Dropped lands on that row.
    void subscriberSample(TraceNodeId branch, const SubscriberCounters& c,
                          qint64 monoMs);
    // Forget one branch's counter history: its subscription was re-created
    // (YOLO pause/resume restarts the bus counters), so the next sample is
    // a fresh baseline rather than a regression.
    void clearSubscriber(TraceNodeId branch);

    // ---- GUI demand (~2 Hz) -------------------------------------------
    Snapshot snapshot(qint64 windowMs, qint64 nowMs,
                      TraceSortKey sort = TraceSortKey::Pipeline,
                      bool ascending = true) const;
    static qint64 nowMs();

    // Diagnostics / tests.
    quint64 frameCount() const;
    bool hasFrame(quint64 busSequence) const;
    ValidationSummary validation() const;
    void reset();   // drop frames, subscriber history and validation

private:
    struct NodeDef {
        TraceNodeId id = kInvalidTraceNode;
        TraceNodeId parent = kInvalidTraceNode;
        QString label;
        SpanKind kind = SpanKind::Process;
        AggMode mode = AggMode::Sample;
        double budgetMs = 0.0;
        int order = 0;
    };

    struct FrameTrace {
        quint64 busSequence = 0;
        quint64 sourceSequence = 0;
        quint64 sourceEpoch = 0;
        qint64 captureMs = 0;
        qint64 dequeuedMs = 0;
        qint64 convertedMs = 0;
        qint64 grabMs = 0;
        qint64 publishedMs = 0;
        qint64 deliveredMs = 0;
        bool closed = false;    // at least one Flow span
        bool expired = false;
        std::vector<TraceSpan> spans;   // capacity pre-reserved
    };

    struct SubSample {
        qint64 monoMs = 0;
        SubscriberCounters c;
    };

    static void clearFrame(FrameTrace& f);
    void addIssueLocked(quint64 busSeq, const QString& kind,
                        const QString& detail);
    FrameTrace* findFrameLocked(quint64 busSeq);
    const NodeDef* nodeDefLocked(TraceNodeId id) const;

    mutable QMutex m_mu;
    Config m_cfg;
    QVector<NodeDef> m_nodes;                  // NodeId == index + 1
    std::vector<FrameTrace> m_frames;          // fixed ring
    QHash<quint64, int> m_slot;                // busSeq -> ring index
    int m_head = 0;
    QHash<TraceNodeId, QVector<SubSample>> m_subs;
    ValidationSummary m_validation;
};

} // namespace evision
