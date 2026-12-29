#pragma once

namespace evision {

class FrameTraceMonitor;

// ------------------------------------------------------------------ #
// TraceAttachable — the WINDOW-side trace connector seam (future
// compute modules — DSP, ISP, GPU, etc. — have connectors to this
// module, so the base window classes expose virtual methods).
//
// Any window content whose component produces per-frame measurements
// (the frame-trace table today; DSP / ISP / GPU panels later) implements
// this interface. WorkspaceWindow picks it up automatically — no factory,
// registry or workspace-engine change is needed for a new module window:
// the host installs the monitor ONCE on the Workspace and every frame
// (including windows created later) forwards it here. When the monitor
// goes away, traceAttach(nullptr) is called before it is destroyed.
//
// MONITOR MAY BE NULL (tracing off): implementations must stay
// null-safe — the same rule as every producer hook.
//
// The module-side half is metrics/TraceConnector.h (TraceConnector +
// TraceScope): a content that owns a compute module builds its connector
// on this monitor and declares its nodes once.
// ------------------------------------------------------------------ #
class TraceAttachable {
public:
    virtual ~TraceAttachable() = default;
    // Bind (monitor != nullptr) or unbind (nullptr) the trace monitor.
    virtual void traceAttach(FrameTraceMonitor* monitor) = 0;
};

} // namespace evision
