#pragma once

class QWidget;

namespace evision {

// Content-side seam for the UNIFIED 26 px frame header (every non-video
// window shows [title] ... [extras] [–][×]; the collapse
// hides only the extras, title and both buttons keep their places).
//
// A content widget may return ONE compact container (chips, dropdowns,
// Clear/Apply) that the host frame reparents into its strip band, right
// of the title and left of the collapse button. The frame owns visibility:
// the container shows while the window is expanded and hides in the
// collapsed band — the content never paints its own title row, "–" or
// close chip. New window types inherit the behaviour by implementing this
// interface; nothing else is required.
class HeaderExtrasProvider {
public:
    virtual ~HeaderExtrasProvider() = default;
    // Created once, owned by the content until the frame reparents it.
    // nullptr = the window has no header extras.
    virtual QWidget* headerExtras() = 0;
};

} // namespace evision
