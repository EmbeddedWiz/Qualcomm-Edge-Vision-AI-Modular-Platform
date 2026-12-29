#pragma once

#include <QRect>
#include <QString>
#include <QVector>

namespace evision {

// ------------------------------------------------------------------ #
// JSON persistence of the desk (remember a window's position and size
// on close and restore them on open): the main window's rect + every
// sub-window's type/rect/collapsed + the desk's lock state, in
// bottom-to-top z-order.
//
// The file is a plain JSON document — hand-inspectable, versioned
// (an unknown version is rejected, never half-mixed into a new desk).
// A missing or corrupt file is NOT an error: load() returns
// valid=false and the host falls back to its default desk.
// ------------------------------------------------------------------ #
struct SavedWindow {
    QString type;       // registry type id ("demo", "video", ...)
    QRect rect;         // geometry in workspace coordinates
    bool collapsed = false;
};

struct SavedDesk {
    bool valid = false;             // false = missing/corrupt file
    bool locked = false;            // the desk's freeze state at save time
    // The main window's NORMAL geometry: valid even when the window was
    // saved maximized or minimized (a minimized window's geometry() is
    // the -32000 sentinel on Windows, so the host must save
    // normalGeometry() instead).
    QRect mainRect;                // empty = keep the host's default size
    // Window state at save time (restore the same state — max/min/normal).
    bool mainMaximized = false;
    bool mainMinimized = false;
    QVector<SavedWindow> windows;   // bottom -> top z-order

    // The saved windows of one registry type, in z-order.
    QVector<SavedWindow> windowsOf(const QString& type) const;
};

class DeskLayoutStore
{
public:
    // Writes `desk` to `path` (parent dirs created). Returns false on
    // an I/O failure (the desk state is not lost silently).
    static bool save(const QString& path, const SavedDesk& desk);
    // Reads `path`. valid=false when the file is missing, unreadable,
    // or not the expected JSON version.
    static SavedDesk load(const QString& path);
};

} // namespace evision
