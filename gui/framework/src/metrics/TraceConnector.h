#pragma once

#include "metrics/FrameTraceMonitor.h"

namespace evision {

// ------------------------------------------------------------------ #
// TraceConnector — the CONNECTOR seam a computing module holds to the
// per-frame trace hub. Future compute modules (DSP, ISP, GPU, etc.) have
// connectors to this hub. The module never builds TraceSpan keys
// by hand: at setup it declares its nodes once through the connector and
// caches the returned ids; on the hot path it opens one TraceScope per
// frame and the span is recorded on scope end.
//
// The monitor is shared and process-wide; a connector only binds a
// module's SUBTREE to it. Several modules can hold separate connectors
// under the same parent, and a module can nest its own children.
//
// A connector created from nullptr is DISCONNECTED: addNode() returns
// kInvalidTraceNode and every scope/record is a no-op, so a module needs
// no `if (trace)` on its hot path and the exact same code runs with the
// instrument off (EVISION_TRACE_OFF).
//
// Setup (host side, once — the module caches these ids):
//   TraceConnector dsp(monitor, root);
//   const TraceNodeId kDsp   = dsp.addNode("dsp", SpanKind::Process,
//                                          AggMode::Sample, 12.0);
//   const TraceNodeId kDspQ  = dsp.addNode("bus queue wait",
//                                          SpanKind::Queue);
//
// Hot path (module side, any thread, same frame key as the producers):
//   void DspModule::onFrame(const core::Frame& f) {
//       auto scope = dsp.scope(kDsp, TraceFrameKey::of(
//           f.busSequence, f.sequenceNumber, f.sourceEpoch));
//       ... compute ...
//   }   // ~TraceScope -> one Process span on (frame, kDsp)
//
// A queue wait or an already-stamped interval uses record() with the two
// monotonic stamps (e.g. publishedMs -> deliveredMs of a bus hand-off).
// ------------------------------------------------------------------ #

// The identity of one frame as every producer sees it. busSequence is the
// process-global FrameBus number assigned in publishFrame; sourceEpoch
// marks the source instance (0 = unknown).
struct TraceFrameKey {
    quint64 busSequence = 0;
    quint64 sourceSequence = 0;
    quint64 sourceEpoch = 0;

    static TraceFrameKey of(quint64 bus, quint64 src = 0, quint64 epoch = 0)
    {
        TraceFrameKey k;
        k.busSequence = bus;
        k.sourceSequence = src;
        k.sourceEpoch = epoch;
        return k;
    }
};

// RAII interval on ONE node for ONE frame. Destruction records the span;
// close() records earlier, cancel() records nothing (early exit — no
// compute happened, the frame must not be charged for it). A scope built
// without a monitor (or with an invalid node) is inert, so the same
// module code runs with tracing off.
class TraceScope {
public:
    TraceScope() = default;
    TraceScope(FrameTraceMonitor* monitor, TraceNodeId node, TraceFrameKey key,
               SpanKind kind = SpanKind::Process, bool reused = false)
        : m_mon(monitor)
        , m_node(node)
        , m_key(key)
        , m_kind(kind)
        , m_reused(reused)
        , m_startMs(FrameTraceMonitor::nowMs())
    {
    }

    ~TraceScope() { close(); }

    TraceScope(const TraceScope&) = delete;
    TraceScope& operator=(const TraceScope&) = delete;

    // Record the span now; the destructor then does nothing.
    void close()
    {
        if (m_done)
            return;
        m_done = true;
        if (!m_mon || m_node == kInvalidTraceNode || m_cancelled)
            return;
        TraceSpan sp;
        sp.busSequence = m_key.busSequence;
        sp.sourceSequence = m_key.sourceSequence;
        sp.sourceEpoch = m_key.sourceEpoch;
        sp.node = m_node;
        sp.kind = m_kind;
        sp.startMs = m_startMs;
        sp.endMs = FrameTraceMonitor::nowMs();
        sp.reused = m_reused;
        m_mon->record(sp);
    }

    // The compute was skipped (reused result, error path): record nothing.
    void cancel() { m_cancelled = true; }

    bool active() const { return m_mon && !m_cancelled && !m_done; }

private:
    FrameTraceMonitor* m_mon = nullptr;
    TraceNodeId m_node = kInvalidTraceNode;
    TraceFrameKey m_key;
    SpanKind m_kind = SpanKind::Process;
    bool m_reused = false;
    bool m_cancelled = false;
    bool m_done = false;
    qint64 m_startMs = 0;
};

// One module's handle on the shared monitor: a fixed parent node plus the
// helpers to declare children and to measure this frame's work.
class TraceConnector {
public:
    TraceConnector() = default;
    TraceConnector(FrameTraceMonitor* monitor, TraceNodeId parent)
        : m_mon(monitor)
        , m_parent(parent)
    {
    }

    bool connected() const { return m_mon != nullptr; }
    FrameTraceMonitor* monitor() const { return m_mon; }
    TraceNodeId parent() const { return m_parent; }

    // Declare one node under this connector's parent. Call at setup and
    // cache the id; with tracing off it returns kInvalidTraceNode.
    TraceNodeId addNode(const QString& label, SpanKind kind,
                        AggMode mode = AggMode::Sample,
                        double budgetMs = 0.0)
    {
        if (!m_mon)
            return kInvalidTraceNode;
        return m_mon->addNode(label, m_parent, kind, mode, budgetMs);
    }

    // One explicit interval: queue waits and pre-stamped compute.
    void record(TraceNodeId node, const TraceFrameKey& key, qint64 startMs,
                qint64 endMs, SpanKind kind = SpanKind::Process,
                bool reused = false)
    {
        if (!m_mon || node == kInvalidTraceNode)
            return;
        TraceSpan sp;
        sp.busSequence = key.busSequence;
        sp.sourceSequence = key.sourceSequence;
        sp.sourceEpoch = key.sourceEpoch;
        sp.node = node;
        sp.kind = kind;
        sp.startMs = startMs;
        sp.endMs = endMs;
        sp.reused = reused;
        m_mon->record(sp);
    }

    // RAII interval starting now (the usual module hot path).
    TraceScope scope(TraceNodeId node, const TraceFrameKey& key,
                     SpanKind kind = SpanKind::Process, bool reused = false)
    {
        return TraceScope(m_mon, node, key, kind, reused);
    }

private:
    FrameTraceMonitor* m_mon = nullptr;
    TraceNodeId m_parent = kInvalidTraceNode;
};

} // namespace evision
