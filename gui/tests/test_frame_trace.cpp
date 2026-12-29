#include <QApplication>
#include <QtTest>

#include <thread>

#include "metrics/FrameTraceMonitor.h"
#include "metrics/LatencyMonitor.h"
#include "metrics/TraceConnector.h"
#include "workspace/TraceAttachable.h"
#include "workspace/WindowRegistry.h"
#include "workspace/Workspace.h"

using namespace evision;

// ------------------------------------------------------------------ #
// FrameTraceMonitor — per-frame trace model, tree aggregation
// (Sample / Union / Flow), queue-vs-process split, non-mixing of frames
// and branches, dropped attribution and measurement validation.
// ------------------------------------------------------------------ #
namespace {

void publish(FrameTraceMonitor& m, quint64 seq, qint64 t, qint64 capture = -1,
             qint64 deq = -1, qint64 conv = -1, qint64 grab = -1)
{
    FrameMetaTrace meta;
    meta.busSequence = seq;
    meta.sourceSequence = seq;
    meta.sourceEpoch = 1;
    meta.publishedMs = t;
    meta.captureMs = capture < 0 ? t : capture;
    meta.dequeuedMs = deq;
    meta.convertedMs = conv;
    meta.grabMs = grab;
    m.framePublished(meta);
}

void addSpan(FrameTraceMonitor& m, quint64 seq, TraceNodeId node, SpanKind kind,
             qint64 s, qint64 e, bool reused = false)
{
    TraceSpan sp;
    sp.busSequence = seq;
    sp.sourceSequence = seq;
    sp.sourceEpoch = 1;
    sp.node = node;
    sp.kind = kind;
    sp.startMs = s;
    sp.endMs = e;
    sp.reused = reused;
    m.record(sp);
}

const FrameTraceMonitor::NodeRow*
rowOf(const FrameTraceMonitor::Snapshot& snap, const QString& label)
{
    for (const auto& r : snap.rows)
        if (r.label == label)
            return &r;
    return nullptr;
}

QStringList labelsOf(const FrameTraceMonitor::Snapshot& snap)
{
    QStringList out;
    for (const auto& r : snap.rows)
        out << r.label;
    return out;
}

// A stand-in for a future DSP/ISP/GPU panel: the only thing a module
// window content must do to join the trace hub is implement the
// TraceAttachable seam (the workspace forwards the monitor to it).
class ProbeContent : public QWidget, public TraceAttachable {
public:
    explicit ProbeContent(QWidget* parent = nullptr) : QWidget(parent) {}
    void traceAttach(FrameTraceMonitor* monitor) override
    {
        this->monitor = monitor;
        ++calls;
    }
    FrameTraceMonitor* monitor = nullptr;
    int calls = 0;
};

} // namespace

class FrameTraceTests : public QObject {
    Q_OBJECT
private slots:
    // --- tree shape, aggregation modes ------------------------------ //
    void hierarchyDepthAndUnion()
    {
        FrameTraceMonitor m;
        const auto root = m.addNode(QStringLiteral("pipeline"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Union);
        const auto src = m.addNode(QStringLiteral("source"), root, SpanKind::Process,
                                   AggMode::Union);
        const auto deq = m.addNode(QStringLiteral("dequeue"), src, SpanKind::Queue,
                                   AggMode::Sample);
        const auto conv = m.addNode(QStringLiteral("convert"), src, SpanKind::Process,
                                    AggMode::Sample);
        const auto disp = m.addNode(QStringLiteral("display"), root, SpanKind::Process,
                                    AggMode::Union);
        const auto paint = m.addNode(QStringLiteral("paint"), disp, SpanKind::Process,
                                     AggMode::Sample);

        publish(m, 1, 1010, 1000);
        addSpan(m, 1, deq, SpanKind::Queue, 1000, 1002);
        addSpan(m, 1, conv, SpanKind::Process, 1002, 1006);
        addSpan(m, 1, paint, SpanKind::Process, 1020, 1024);

        // now is close to the frame: an old frame without a Flow span is
        // abandoned after ttlMs (checked in windowAndTtl), not sampled here.
        const auto snap = m.snapshot(60000, 1500);
        QCOMPARE(labelsOf(snap),
                 (QStringList{ QStringLiteral("pipeline"),
                               QStringLiteral("source"),
                               QStringLiteral("dequeue"),
                               QStringLiteral("convert"),
                               QStringLiteral("display"),
                               QStringLiteral("paint") }));
        QCOMPARE(snap.rows.size(), 6);
        QCOMPARE(snap.rows[0].depth, 0);
        QCOMPARE(snap.rows[1].depth, 1);
        QCOMPARE(snap.rows[2].depth, 2);
        QVERIFY(snap.rows[0].hasChildren);
        QVERIFY(!snap.rows[2].hasChildren);

        // Source union: two sequential children = 2 + 4 = 6 ms.
        QCOMPARE(rowOf(snap, QStringLiteral("source"))->stats.p50, 6.0);
        // Root union: source 6 + paint 4 (gap 1006..1020 is idle) = 10 ms.
        QCOMPARE(rowOf(snap, QStringLiteral("pipeline"))->stats.p50, 10.0);
        QCOMPARE(rowOf(snap, QStringLiteral("pipeline"))->stats.n, 1);
        // Leaves keep their own spans, kinds stay distinct.
        QCOMPARE(rowOf(snap, QStringLiteral("dequeue"))->stats.p50, 2.0);
        QCOMPARE(int(rowOf(snap, QStringLiteral("dequeue"))->kind),
                 int(SpanKind::Queue));
        QCOMPARE(rowOf(snap, QStringLiteral("convert"))->stats.p50, 4.0);
        QCOMPARE(int(rowOf(snap, QStringLiteral("convert"))->kind),
                 int(SpanKind::Process));
    }

    // Durations of different frames must never be mixed. Two frames with
    // very different durations must aggregate per frame (mean 20), never
    // as one merged interval or a cross-frame sum.
    void framesNeverMixed()
    {
        FrameTraceMonitor m;
        const auto root = m.addNode(QStringLiteral("pipeline"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Union);
        const auto a = m.addNode(QStringLiteral("a"), root, SpanKind::Process,
                                 AggMode::Sample);
        const auto b = m.addNode(QStringLiteral("b"), root, SpanKind::Process,
                                 AggMode::Sample);
        const auto flow = m.addNode(QStringLiteral("flow"), root, SpanKind::Flow,
                                    AggMode::Flow);

        publish(m, 1, 10, 0);
        addSpan(m, 1, a, SpanKind::Process, 0, 5);
        addSpan(m, 1, b, SpanKind::Process, 5, 10);
        addSpan(m, 1, flow, SpanKind::Flow, 0, 10);

        publish(m, 2, 130, 100);
        addSpan(m, 2, a, SpanKind::Process, 100, 120);
        addSpan(m, 2, b, SpanKind::Process, 120, 130);
        addSpan(m, 2, flow, SpanKind::Flow, 100, 130);

        const auto snap = m.snapshot(60000, 20000);
        const auto* r = rowOf(snap, QStringLiteral("pipeline"));
        QVERIFY(r);
        QCOMPARE(r->stats.n, 2);
        QCOMPARE(r->stats.mean, 20.0);   // (10 + 30) / 2, not a merged 40
        QCOMPARE(r->stats.maxV, 30.0);
        const auto* f = rowOf(snap, QStringLiteral("flow"));
        QCOMPARE(f->stats.mean, 20.0);
        QCOMPARE(f->stats.maxV, 30.0);
        // Each flow equals the union of its own segments -> no mismatch.
        QCOMPARE(snap.validation.e2eMismatch, quint64(0));
    }

    void unionParallelAndSequential()
    {
        FrameTraceMonitor m;
        const auto par = m.addNode(QStringLiteral("parallel"), kInvalidTraceNode,
                                   SpanKind::Process, AggMode::Union);
        const auto p1 = m.addNode(QStringLiteral("p1"), par, SpanKind::Process,
                                  AggMode::Sample);
        const auto p2 = m.addNode(QStringLiteral("p2"), par, SpanKind::Process,
                                  AggMode::Sample);
        const auto p3 = m.addNode(QStringLiteral("p3"), par, SpanKind::Process,
                                  AggMode::Sample);
        const auto p4 = m.addNode(QStringLiteral("p4"), par, SpanKind::Process,
                                  AggMode::Sample);

        // Overlapping children: union = 15, not the 20 ms sum.
        publish(m, 1, 100, 0);
        addSpan(m, 1, p1, SpanKind::Process, 0, 10);
        addSpan(m, 1, p2, SpanKind::Process, 5, 15);
        QCOMPARE(m.snapshot(60000, 200).rows[0].stats.p50, 15.0);

        // Disjoint children: union = the sum. A 1 ms window isolates
        // frame 2 from frame 1 (published at t=100).
        publish(m, 2, 200, 100);
        addSpan(m, 2, p1, SpanKind::Process, 100, 104);
        addSpan(m, 2, p2, SpanKind::Process, 104, 110);
        QCOMPARE(m.snapshot(1, 200).rows[0].stats.p50, 10.0);

        // Four parallel leaves: union = 13.
        publish(m, 3, 300, 200);
        addSpan(m, 3, p1, SpanKind::Process, 200, 210);
        addSpan(m, 3, p2, SpanKind::Process, 202, 205);
        addSpan(m, 3, p3, SpanKind::Process, 208, 212);
        addSpan(m, 3, p4, SpanKind::Process, 211, 213);
        const auto one = m.snapshot(1, 300);   // only frame 3 (t=300)
        QCOMPARE(one.rows[0].stats.n, 1);
        QCOMPARE(one.rows[0].stats.p50, 13.0);
    }

    // Reused (content-dedupe) spans do not feed Process/Union percentiles
    // but still close their Flow.
    void reusedExcludedFromProcess()
    {
        FrameTraceMonitor m;
        const auto leaf = m.addNode(QStringLiteral("detect"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Sample);
        const auto flow = m.addNode(QStringLiteral("flow"), kInvalidTraceNode,
                                    SpanKind::Flow, AggMode::Flow);

        publish(m, 1, 10, 0);
        addSpan(m, 1, leaf, SpanKind::Process, 0, 20);
        addSpan(m, 1, flow, SpanKind::Flow, 0, 20);

        publish(m, 2, 40, 30);
        addSpan(m, 2, leaf, SpanKind::Process, 30, 60, true);   // reused
        addSpan(m, 2, flow, SpanKind::Flow, 30, 60);

        const auto snap = m.snapshot(60000, 20000);
        QCOMPARE(rowOf(snap, QStringLiteral("detect"))->stats.n, 1);
        QCOMPARE(rowOf(snap, QStringLiteral("detect"))->stats.p50, 20.0);
        QCOMPARE(rowOf(snap, QStringLiteral("flow"))->stats.n, 2);
    }

    // --- windows, TTL, dropped ------------------------------------ //
    void windowAndTtl()
    {
        FrameTraceMonitor::Config cfg;
        cfg.ttlMs = 3000;
        FrameTraceMonitor m(cfg);
        const auto flow = m.addNode(QStringLiteral("flow"), kInvalidTraceNode,
                                    SpanKind::Flow, AggMode::Flow);

        publish(m, 1, 1000, 900);   // old, closed
        addSpan(m, 1, flow, SpanKind::Flow, 900, 1000);
        publish(m, 2, 5000, 4900);  // new, closed
        addSpan(m, 2, flow, SpanKind::Flow, 4900, 5000);
        publish(m, 3, 5100, 5000);  // young, no flow span yet

        auto snap = m.snapshot(2000, 6000);   // [4000 .. 6000]
        QCOMPARE(snap.framesInWindow, quint64(2));   // frames 2 and 3
        QCOMPARE(rowOf(snap, QStringLiteral("flow"))->stats.n, 1);   // frame 2

        // Young unclosed frame is not abandoned yet; old one is outside
        // the window. Push now past TTL of frame 3 -> abandoned.
        snap = m.snapshot(60000, 9000);
        QCOMPARE(snap.validation.abandonedFrames, quint64(1));
        QCOMPARE(rowOf(snap, QStringLiteral("flow"))->stats.n, 2);
    }

    void droppedDeltaAndAccounting()
    {
        FrameTraceMonitor m;
        const auto flow = m.addNode(QStringLiteral("flow"), kInvalidTraceNode,
                                    SpanKind::Flow, AggMode::Flow);
        SubscriberCounters c1;
        c1.published = 100;
        c1.delivered = 90;
        c1.filtered = 5;
        c1.dropped = 5;
        m.subscriberSample(flow, c1, 1000);

        SubscriberCounters c2;
        c2.published = 200;
        c2.delivered = 180;
        c2.filtered = 10;
        c2.dropped = 10;
        m.subscriberSample(flow, c2, 2000);

        const auto snap = m.snapshot(2000, 2000);
        QCOMPARE(rowOf(snap, QStringLiteral("flow"))->stats.dropped, quint64(5));
        QCOMPARE(m.validation().accountingMismatch, quint64(0));

        // completed > published is impossible -> flagged. The sample keeps
        // every counter non-decreasing so this is ONE defect, not two.
        SubscriberCounters bad;
        bad.published = 200;
        bad.delivered = 200;
        bad.filtered = 10;
        bad.dropped = 10;   // completed 220 > 200
        m.subscriberSample(flow, bad, 3000);
        QCOMPARE(m.validation().accountingMismatch, quint64(1));

        // A cumulative counter going backwards -> flagged.
        m.subscriberSample(flow, c1, 4000);   // published 100 < 200
        QCOMPARE(m.validation().accountingMismatch, quint64(2));
    }

    // --- validation injections ------------------------------------ //
    void validationInjections()
    {
        FrameTraceMonitor::Config cfg;
        cfg.maxSpans = 4;
        cfg.maxAgeMs = 5000;
        FrameTraceMonitor m(cfg);
        const auto leaf = m.addNode(QStringLiteral("leaf"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Sample);

        // Non-monotonic chain: grab before published & capture.
        publish(m, 1, 100, 200, 0, 0, 150);
        QVERIFY(m.validation().nonMonotonic >= 1);

        // Clock domain skew: capture 20 s behind publish.
        publish(m, 2, 30000, 10000);
        QVERIFY(m.validation().clockSkew >= 1);

        // Duplicate (frame, node, kind).
        addSpan(m, 2, leaf, SpanKind::Process, 30000, 30010);
        addSpan(m, 2, leaf, SpanKind::Process, 30000, 30012);
        QCOMPARE(m.validation().duplicateSpans, quint64(1));

        // Orphan span: frame not in the ring.
        addSpan(m, 999, leaf, SpanKind::Process, 0, 5);
        QCOMPARE(m.validation().orphanSpans, quint64(1));

        // Span with end < start.
        addSpan(m, 2, leaf, SpanKind::Process, 50, 40);
        QVERIFY(m.validation().nonMonotonic >= 2);

        // Overflow: maxSpans = 4; frame 2 already holds one span.
        for (int i = 0; i < 6; ++i) {
            const auto n = m.addNode(QStringLiteral("n%1").arg(i),
                                     kInvalidTraceNode, SpanKind::Process,
                                     AggMode::Sample);
            addSpan(m, 2, n, SpanKind::Process, 30000, 30001);
        }
        QVERIFY(m.validation().overflowSpans >= 1);
        QVERIFY(!m.validation().ok());
    }

    void cleanDataValidates()
    {
        FrameTraceMonitor m;
        const auto root = m.addNode(QStringLiteral("pipeline"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Union);
        const auto leaf = m.addNode(QStringLiteral("leaf"), root,
                                    SpanKind::Process, AggMode::Sample);
        const auto flow = m.addNode(QStringLiteral("flow"), root, SpanKind::Flow,
                                    AggMode::Flow);
        for (int i = 0; i < 10; ++i) {
            const qint64 t = i * 100;
            publish(m, quint64(i + 1), t + 10, t);
            addSpan(m, quint64(i + 1), leaf, SpanKind::Process, t, t + 10);
            addSpan(m, quint64(i + 1), flow, SpanKind::Flow, t, t + 10);
        }
        SubscriberCounters c;
        c.published = 10;
        c.delivered = 10;
        m.subscriberSample(flow, c, 1000);
        const auto snap = m.snapshot(60000, 5000);
        QVERIFY(snap.validation.ok());
        QCOMPARE(snap.validation.e2eMismatch, quint64(0));
    }

    // --- e2e consistency ------------------------------------------ //
    void e2eMismatchCaught()
    {
        FrameTraceMonitor m;
        const auto leaf = m.addNode(QStringLiteral("leaf"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Sample);
        const auto flow = m.addNode(QStringLiteral("flow"), kInvalidTraceNode,
                                    SpanKind::Flow, AggMode::Flow);
        publish(m, 1, 20, 0);
        addSpan(m, 1, leaf, SpanKind::Process, 0, 6);
        addSpan(m, 1, flow, SpanKind::Flow, 0, 10);   // 4 ms unexplained
        const auto snap = m.snapshot(60000, 5000);
        QCOMPARE(snap.validation.e2eMismatch, quint64(1));
        QVERIFY(!snap.validation.issues.isEmpty());
        QCOMPARE(snap.validation.issues.first().kind, QStringLiteral("e2e"));
    }

    // --- percentiles, sorting, budget ----------------------------- //
    void percentilesExactAndParityWithLatencyMonitor()
    {
        // The 60 s window makes frames up to 60 s old; the default 3 s TTL
        // would abandon every one of them (no Flow span in this test).
        FrameTraceMonitor::Config cfg;
        cfg.ttlMs = 120000;
        FrameTraceMonitor m(cfg);
        const auto leaf = m.addNode(QStringLiteral("leaf"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Sample, 60);

        LatencyMonitor lm;
        const qint64 now = lm.nowMs();
        const qint64 cur = now - (now % 60000);
        for (int i = 0; i <= 99; ++i) {
            const qint64 t = cur + i * 10;
            publish(m, quint64(i + 1), t);
            addSpan(m, quint64(i + 1), leaf, SpanKind::Process, t, t + i);
            lm.recordAt(QStringLiteral("s"), t, i);
        }

        const auto snap = m.snapshot(60000, cur + 60000);
        const auto* r = rowOf(snap, QStringLiteral("leaf"));
        QVERIFY(r);
        QCOMPARE(r->stats.n, 100);
        QCOMPARE(r->stats.p50, 50.0);
        QCOMPARE(r->stats.p95, 95.0);
        QCOMPARE(r->stats.p99, 99.0);
        QCOMPARE(r->stats.maxV, 99.0);

        // One 60 s bar ending with the slot that CONTAINS the last stamp
        // (candles() buckets by endMs/interval, inclusive).
        const auto cs = lm.candles(QStringLiteral("s"), 60000, 1, cur + 59999);
        QCOMPARE(cs.size(), 1);
        QCOMPARE(cs[0].count, 100);
        // Same nearest-rank rule as the flat meter: numbers match exactly.
        QCOMPARE(r->stats.p50, cs[0].p50);
        QCOMPARE(r->stats.p95, cs[0].p95);

        // Budget 60 -> p95 95 is within 2x: amber.
        QCOMPARE(r->health, 1);
    }

    void budgetHealthLevels()
    {
        FrameTraceMonitor m;
        const auto ok = m.addNode(QStringLiteral("ok"), kInvalidTraceNode,
                                  SpanKind::Process, AggMode::Sample, 10);
        const auto warn = m.addNode(QStringLiteral("warn"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Sample, 10);
        const auto crit = m.addNode(QStringLiteral("crit"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Sample, 10);
        publish(m, 1, 100, 0);
        addSpan(m, 1, ok, SpanKind::Process, 0, 5);
        addSpan(m, 1, warn, SpanKind::Process, 0, 15);
        addSpan(m, 1, crit, SpanKind::Process, 0, 30);
        const auto snap = m.snapshot(60000, 1500);
        QCOMPARE(rowOf(snap, QStringLiteral("ok"))->health, 0);
        QCOMPARE(rowOf(snap, QStringLiteral("warn"))->health, 1);
        QCOMPARE(rowOf(snap, QStringLiteral("crit"))->health, 2);
    }

    void sortingWithinParent()
    {
        FrameTraceMonitor m;
        const auto root = m.addNode(QStringLiteral("root"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Union);
        const auto papa = m.addNode(QStringLiteral("papa"), root, SpanKind::Process,
                                    AggMode::Union);
        // declaration order: b, a, c (c has no data)
        const auto b = m.addNode(QStringLiteral("b"), papa, SpanKind::Process,
                                 AggMode::Sample);
        const auto a = m.addNode(QStringLiteral("a"), papa, SpanKind::Process,
                                 AggMode::Sample);
        const auto c = m.addNode(QStringLiteral("c"), papa, SpanKind::Process,
                                 AggMode::Sample);
        publish(m, 1, 100, 0);
        addSpan(m, 1, b, SpanKind::Process, 0, 10);
        addSpan(m, 1, a, SpanKind::Process, 0, 5);

        // now stays near the frame (default ttl 3 s would abandon it).
        QCOMPARE(labelsOf(m.snapshot(60000, 1500, TraceSortKey::Pipeline)),
                 (QStringList{ QStringLiteral("root"), QStringLiteral("papa"),
                               QStringLiteral("b"), QStringLiteral("a"),
                               QStringLiteral("c") }));
        QCOMPARE(labelsOf(m.snapshot(60000, 1500, TraceSortKey::Name)),
                 (QStringList{ QStringLiteral("root"), QStringLiteral("papa"),
                               QStringLiteral("a"), QStringLiteral("b"),
                               QStringLiteral("c") }));
        QCOMPARE(labelsOf(m.snapshot(60000, 1500, TraceSortKey::P50, true)),
                 (QStringList{ QStringLiteral("root"), QStringLiteral("papa"),
                               QStringLiteral("a"), QStringLiteral("b"),
                               QStringLiteral("c") }));
        // Descending: bigger first, rows without data still sink.
        QCOMPARE(labelsOf(m.snapshot(60000, 1500, TraceSortKey::P50, false)),
                 (QStringList{ QStringLiteral("root"), QStringLiteral("papa"),
                               QStringLiteral("b"), QStringLiteral("a"),
                               QStringLiteral("c") }));
        Q_UNUSED(c);
    }

    // --- lifecycle -------------------------------------------------- //
    void bookkeepingAndReset()
    {
        FrameTraceMonitor m;
        QCOMPARE(m.nodeCount(), 0);
        const auto n = m.addNode(QStringLiteral("n"), kInvalidTraceNode,
                                 SpanKind::Process, AggMode::Sample);
        QVERIFY(n != kInvalidTraceNode);
        QCOMPARE(m.nodeByLabel(QStringLiteral("n")), n);
        QCOMPARE(m.nodeByLabel(QStringLiteral("missing")), kInvalidTraceNode);
        publish(m, 7, 100, 90);
        QCOMPARE(m.frameCount(), quint64(1));
        QVERIFY(m.hasFrame(7));
        m.reset();
        QCOMPARE(m.frameCount(), quint64(0));
        QVERIFY(!m.hasFrame(7));
        QVERIFY(m.validation().ok());
    }

    void evictedFrameStaysOut()
    {
        FrameTraceMonitor::Config cfg;
        cfg.frameRing = 16;   // minimum
        cfg.ttlMs = 100000;
        FrameTraceMonitor m(cfg);
        const auto leaf = m.addNode(QStringLiteral("leaf"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Sample);
        for (int i = 0; i < 20; ++i)
            publish(m, quint64(i + 1), 100 + i);
        QCOMPARE(m.frameCount(), quint64(16));
        QVERIFY(!m.hasFrame(1));
        QVERIFY(m.hasFrame(20));
        // A late span for the evicted frame is an orphan, not attached.
        addSpan(m, 1, leaf, SpanKind::Process, 100, 105);
        QCOMPARE(m.validation().orphanSpans, quint64(1));
    }

    // --- thread safety ---------------------------------------------- //
    void concurrentWriters()
    {
        FrameTraceMonitor m;
        const auto a = m.addNode(QStringLiteral("a"), kInvalidTraceNode,
                                 SpanKind::Process, AggMode::Sample);
        const auto b = m.addNode(QStringLiteral("b"), kInvalidTraceNode,
                                 SpanKind::Process, AggMode::Sample);
        constexpr int kFrames = 500;
        for (int i = 0; i < kFrames; ++i)
            publish(m, quint64(i + 1), 1000 + i);

        std::thread t1([&] {
            for (int i = 0; i < kFrames; ++i)
                addSpan(m, quint64(i + 1), a, SpanKind::Process, 1000 + i,
                        1005 + i);
        });
        std::thread t2([&] {
            for (int i = 0; i < kFrames; ++i)
                addSpan(m, quint64(i + 1), b, SpanKind::Process, 1000 + i,
                        1010 + i);
        });
        t1.join();
        t2.join();

        QCOMPARE(m.frameCount(), quint64(kFrames));
        QCOMPARE(m.validation().orphanSpans, quint64(0));
        QCOMPARE(m.validation().duplicateSpans, quint64(0));
        const auto snap = m.snapshot(100000, 2000);
        QCOMPARE(rowOf(snap, QStringLiteral("a"))->stats.n, kFrames);
        QCOMPARE(rowOf(snap, QStringLiteral("b"))->stats.p50, 10.0);
    }

    // --- connectors for future compute modules ----------------------- //
    void connectorScopeRecordsOneSpan()
    {
        FrameTraceMonitor m;
        const auto root = m.addNode(QStringLiteral("pipeline"), kInvalidTraceNode,
                                    SpanKind::Process, AggMode::Union);
        TraceConnector dsp(&m, root);
        QVERIFY(dsp.connected());
        QCOMPARE(dsp.parent(), root);
        const auto node = dsp.addNode(QStringLiteral("dsp"), SpanKind::Process,
                                      AggMode::Sample, 5.0);
        QVERIFY(node != kInvalidTraceNode);

        // The scope stamps real monotonic time, so the frame must be
        // published on the same clock and must fall inside the query window.
        const qint64 base = FrameTraceMonitor::nowMs();
        publish(m, 1, base, base - 10);
        {
            auto scope = dsp.scope(node, TraceFrameKey::of(1, 1, 1));
            QVERIFY(scope.active());
        }
        const auto snap = m.snapshot(60000, FrameTraceMonitor::nowMs());
        const auto* r = rowOf(snap, QStringLiteral("dsp"));
        QVERIFY(r != nullptr);
        QCOMPARE(r->stats.n, 1);
        QCOMPARE(snap.validation.total(), quint64(0));

        // cancel() records nothing: the frame stays unmeasured.
        publish(m, 2, base + 1, base - 9);
        {
            auto scope = dsp.scope(node, TraceFrameKey::of(2, 2, 1));
            scope.cancel();
            QVERIFY(!scope.active());
        }
        const auto* r2 = rowOf(m.snapshot(60000, FrameTraceMonitor::nowMs()),
                               QStringLiteral("dsp"));
        QVERIFY(r2 != nullptr);
        QCOMPARE(r2->stats.n, 1);
    }

    void connectorExplicitIntervalAndNullSafety()
    {
        // Explicit stamps: the queue-wait form (published -> delivered).
        FrameTraceMonitor m;
        TraceConnector c(&m, kInvalidTraceNode);
        const auto q = c.addNode(QStringLiteral("q"), SpanKind::Queue);
        const qint64 base = FrameTraceMonitor::nowMs();
        publish(m, 3, base, base - 10);
        c.record(q, TraceFrameKey::of(3), base, base + 7, SpanKind::Queue);
        const auto* r = rowOf(m.snapshot(60000, FrameTraceMonitor::nowMs()),
                              QStringLiteral("q"));
        QVERIFY(r != nullptr);
        QCOMPARE(r->stats.p50, 7.0);
        QVERIFY(m.validation().ok());

        // A disconnected connector is inert: no node, no span, no crash.
        TraceConnector off;
        QVERIFY(!off.connected());
        QCOMPARE(off.addNode(QStringLiteral("x"), SpanKind::Process),
                 kInvalidTraceNode);
        {
            auto scope = off.scope(99, TraceFrameKey::of(3));
            QVERIFY(!scope.active());
        }
        off.record(99, TraceFrameKey::of(3), 0, 1);
        QVERIFY(m.validation().ok());
    }

    void workspaceAttachSeam()
    {
        WindowRegistry reg;
        reg.registerType(QStringLiteral("probe"), QStringLiteral("Probe"),
                         [](QObject* parent) -> QWidget* {
                             auto* w = qobject_cast<QWidget*>(parent);
                             return new ProbeContent(w);
                         });
        FrameTraceMonitor m;
        Workspace ws(&reg);
        ws.setTraceMonitor(&m);
        const QString id =
            ws.createWindow(QStringLiteral("probe"), QRect(0, 0, 240, 120));
        QVERIFY(!id.isEmpty());
        auto* c = dynamic_cast<ProbeContent*>(ws.contentOf(id));
        QVERIFY(c != nullptr);
        QCOMPARE(c->monitor, &m);

        // Re-install reaches an EXISTING window; nullptr detaches.
        FrameTraceMonitor m2;
        ws.setTraceMonitor(&m2);
        QCOMPARE(c->monitor, &m2);
        ws.setTraceMonitor(nullptr);
        QCOMPARE(c->monitor, nullptr);
        QVERIFY(ws.traceMonitor() == nullptr);
    }
};

QTEST_MAIN(FrameTraceTests)
#include "test_frame_trace.moc"
