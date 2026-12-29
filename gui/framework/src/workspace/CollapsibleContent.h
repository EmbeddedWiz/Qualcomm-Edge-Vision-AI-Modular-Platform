#pragma once

// Content that FOLDS its own bookkeeping on host-frame collapse (the
// log console: collapse should only shrink the work area to zero).
// Under the UNIFIED header the frame does the geometry itself: it
// hides the whole
// content and keeps its 26 px band in BOTH states, so fold() only hides
// the work-area children (table, chips, Clear/Apply) and foldedHeight()
// no longer decides the frame height — it is reported as 0 by every
// content and kept for compatibility.
class CollapsibleContent {
public:
    virtual ~CollapsibleContent() = default;
    // Hide (hidden=true) / show (false) the widget's work area.
    virtual void fold(bool hidden) = 0;
    // Legacy hook: the old pre-unified collapse height. The frame no
    // longer resizes to it (always its own 26 px band); contents return
    // 0.
    virtual int foldedHeight() const = 0;
};
