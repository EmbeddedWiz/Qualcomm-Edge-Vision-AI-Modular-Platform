#pragma once

#include <QColor>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>
#include <QWidget>

#include "workspace/CollapsibleContent.h"
#include "workspace/HeaderExtrasProvider.h"

class QPushButton;
class QMouseEvent;
class QWheelEvent;

namespace evision {
class WorkspaceWindow;   // the host bodyless frame (chrome forwarding)

// ------------------------------------------------------------------ #
// SourceControlView — the input-source control (framework, DATA-AGNOSTIC).
// PRIMARY PURPOSE: this control defines the video stream FED TO THE AI
// MODELS — it is the ingress of the pipeline
// (source -> FrameBus -> inference), not a preview device picker.
// Therefore: exactly one ACTIVE source at a time (D-028); the video
// windows' Start/Pause/Stop govern the FEED to the models, not a local
// player; this control only SELECTS (the host stops the old source and
// starts the new one on a switch); a leaf is "live" only when frames
// actually flow to the consumers; the frame path must stay zero-copy/DMA
// (no per-frame CPU memcpy) once the real backends and QtFrameAdapter
// land.
// The type model keeps the three kinds apart:
//   Online  — live sources: CSI-2 / USB / IP (RTSP, ONVIF candidates)
//   Video   — a previously recorded video file
//   Picture — a still image fed into the shared video stream
//             (ImageSource SingleShot / FrameHold, no animation)
// The three TYPES are always visible; Online expands into its three
// subtypes. Captions like "Not found" / "Not configured" / "Not
// implemented" / "No file selected" describe a SLOT's state — they are
// never registry rows: InputManager reports only real devices (D-025),
// a discovered device becomes an INSTANCE of a subtype after the user
// adds it (ONVIF candidate -> stream URI + credentials; D-046).
//
// The framework only DISPLAYS states and ASKS for actions (signals):
// per-row Scan/Manual chips (the scan lives INSIDE the rows; the header
// Search was removed), browse (Video/Picture), device/mode selection,
// the selected leaf's remove chip, transport (start/pause/stop) and the
// header Apply (selecting a source does NOT open it — Apply connects the
// windows and starts).
// The host — InputController in the integration step — runs every
// command OFF the GUI thread and feeds the states back queued (D-042:
// the UI never blocks on control-plane calls).
//
// Chrome (unified): the host frame's 26 px band carries
// [title] … [Apply] [–][×]; Apply is the only header extra
// (HeaderExtrasProvider). The content is OPAQUE and forwards unclaimed
// mouse events to the frame (WorkspaceWindow::forwardChrome*) so drag /
// ring resize / the chip stay alive over the painted surface. A
// collapse hides the whole body — the header band stays with the title
// and both buttons (CollapsibleContent).
// ------------------------------------------------------------------ #
class SourceControlView : public QWidget, public CollapsibleContent,
                          public HeaderExtrasProvider {
    Q_OBJECT
public:
    // The three source TYPES (kept apart on purpose: live, recorded,
    // synthesized-from-a-still). Same order as the painted list.
    enum Type { Online = 0, Video, Picture, TypeCount };
    // Online subtypes only (Social is appended: it exists only when the
    // host enables it via setSocialAvailable — the build-time rollback).
    enum Sub { Csi2 = 0, Usb, Ip, Social, SubCount };
    // A leaf slot's state. Display captions, not registry records.
    // Undef is APPENDED (existing numeric values stay put) and means
    // "not verified in THIS run": a remembered source starts Undef and
    // becomes Ready only after it really opened once — its working state
    // for this run has not been verified yet.
    enum State { NotImplemented, NotFound, NotConfigured, NoFile,
                 Ready, Running, Paused, Ended, Error, Undef };
    // Per-subtype row actions: USB carries Scan, IP carries Scan + Manual;
    // the status word sits between the name and the chips (subState
    // detail).
    enum SubAction { Scan = 0, Manual = 1, SubActionCount };

    // One DISCOVERED device under an Online subtype. key = the node
    // (/dev/videoN); name = card + bus, e.g.
    // "HP HD Camera (usb-0000:03:00.0-1)". modes = every stream the
    // driver advertises; the row paints FORMAT / RESOLUTION / RATE as
    // three dependent combos LEFT of the name when more than one mode
    // exists. The list is the host's — the view only paints, filters and
    // hit-tests it.
    struct DeviceEntry {
        struct Mode {
            QString format;   // "MJPG", "YUYV", ...
            QSize size;       // 1280x720
            int fps = 0;
        };
        QString key;
        QString name;
        State state = Ready;
        QVector<Mode> modes;
        int modeIndex = 0;    // index into modes
        // A protected channel (https/rtsps): a painted padlock leads the
        // name.
        bool secure = false;
    };

    explicit SourceControlView(const QString& title, QWidget* parent = nullptr);

    // Online subtypes.
    void setSubState(Sub sub, State state, const QString& detail = QString());
    // Discovered devices painted under the subtype row (USB today).
    // Keeps the current key when it survives, otherwise selects the
    // first entry (or clears when the list is empty).
    void setSubDevices(Sub sub, const QVector<DeviceEntry>& entries);
    QString selectedDeviceKey() const { return m_deviceKeys[m_sub]; }
    void selectDevice(const QString& key);
    // Video / Picture rows.
    void setTypeState(Type type, State state, const QString& detail = QString());
    // FILE leaves under a Video/Picture type row: there may be many video
    // files, and after a choice the file appears as a subordinate
    // sub-branch, so one can switch between files. key = absolute path,
    // name = file name, state = the leaf state of THAT file. The selected
    // root row paints the "Choose file…" chip; a click on it asks for a
    // new file, a click on a child switches the active one.
    void setTypeEntries(Type type, const QVector<DeviceEntry>& entries);
    QVector<DeviceEntry> typeEntries(Type type) const;
    QString selectedTypeEntry() const;          // active file path
    void selectTypeEntry(const QString& key);   // silent (host-driven)
    State subState(Sub sub) const;
    State typeState(Type type) const;
    // A scan/Manual is running: the chip is dimmed and stops taking clicks.
    void setSubBusy(Sub sub, bool busy);
    // Shows the Social subtype row (public live web streams). Default
    // OFF: without the social module the tree looks exactly as before.
    void setSocialAvailable(bool on);

    // Test/host geometry of the painted interactive bits (recomputed on
    // every paint): the sub-row action chip, one of the three device
    // combos (0 = format, 1 = resolution, 2 = rate), and the remove chip
    // of the currently selected leaf.
    QRect subActionRect(Sub sub, SubAction action) const;
    QRect deviceComboRect(int sub, const QString& key, int which) const;
    QRect closeChipRect() const { return m_closeChip; }

    // Column band (the Models contract): 16 px of desk chrome that exists
    // only in CONFIG — two columns Name | State with ONE draggable
    // separator; the width persists in QSettings ("source/colState").
    void setDeskEditable(bool on);
    bool deskEditable() const { return m_deskEditable; }
    int contentTop() const;               // list start (band while editable)
    QRect columnRect(int col) const;      // col 0 = Name, 1 = State

    // Vertical scroll of the painted tree, so a narrow or short sub-window
    // can still reach every row. The bottom panel is PINNED: only the
    // tree scrolls; offset 0 = top, max = last row visible just above the
    // panel.
    int scrollOffset() const { return m_scroll; }
    int scrollMax() const { return m_scrollMax; }
    void setScrollOffset(int px);

    // Selection drives the page below and Apply.
    Type selectedType() const { return m_type; }
    Sub selectedSub() const { return m_sub; }
    void setSelection(Type type, Sub sub = Csi2);

    // Header Apply: all changes go through one Apply button, next to
    // Close (like the Clear button in the log windows). The framework
    // only ASKS (applyRequested) — the host reads the CURRENT page's
    // editors and applies them. Enabled per page (a read-only page leaves
    // it disabled).
    void setApplyEnabled(bool on);

    // Host-owned panel under the list (the live source settings: device,
    // format, capture size, UVC controls). The view only reserves the
    // space and forwards geometry — it stays data-agnostic. Pass nullptr
    // to drop the previous panel.
    void setExtraPanel(QWidget* panel);

    // CollapsibleContent: the frame hides the whole view; the header
    // band stays.
    void fold(bool hidden) override;
    int foldedHeight() const override;

    // HeaderExtrasProvider: Apply moved into the frame's 26 px band.
    QWidget* headerExtras() override { return m_extras; }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void browseRequested(int type);        // Video / Picture
    // Selection-only control: the transport toolbar is gone.
    // Start/Pause/Stop live in the video windows; choosing another
    // leaf switches the feed (the host stops the old source, starts the new).
    // A sub-row action chip was pressed (Scan / Manual).
    void subActionRequested(int sub, int action);
    // A discovered device row was clicked: the host shows its details
    // (the special panel) and arms Start for it.
    void deviceSelected(int sub, const QString& key);
    // A device mode combo picked a stream: format + resolution + rate.
    // The host maps it onto its own source config (and persists it).
    void deviceModeSelected(int sub, const QString& key,
                            const QString& format, const QSize& size,
                            int fps);
    // The remove chip of the SELECTED leaf (level 3) was pressed:
    // USB -> hide until the next Scan; IP/file -> drop from history.
    void removeEntryRequested(int type, int sub, const QString& key);
    // A FILE leaf under Video/Picture was clicked: the host switches
    // the active file to `key` (the same open seam as a fresh browse).
    void typeEntrySelected(int type, const QString& key);
    // The header Apply was pressed: the host applies the current page.
    void applyRequested();
    // The tree selection moved (type/subtype row clicked or setSelection
    // from the host). The bottom pane is per-selection (choose at the top
    // in the tree, configure at the bottom): the host swaps the config
    // page and shrinks the sub-window to the page's height.
    void selectionChanged(int type, int sub);

protected:
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void leaveEvent(QEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    struct Leaf {
        State state = NotFound;
        QString detail;
    };

    // One painted list row: a type row (sub == -1), an Online
    // subtype row, a discovered device, or a FILE leaf under Video/
    // Picture. Geometry is shared by paint and hit-test so a click
    // lands exactly where the eye sees it.
    struct Row {
        int type = 0;
        int sub = -1;
        int device = -1;   // >= 0: index into m_devices[sub]
        int file = -1;     // >= 0: index into m_typeEntries[type]
        QRect rect;
        QRect modeRects[3];   // device combos (format / resolution / rate)
    };

    QVector<Row> rowsGeometryAt(int scroll) const;
    QVector<Row> rowsGeometry() const { return rowsGeometryAt(m_scroll); }
    // State column width: the longest caption + pad is the floor; the
    // remembered width is capped at half the window.
    int stateWMin() const;
    int effectiveStateW() const;
    int columnEdgeX() const;              // the Name|State separator x
    int edgeAt(const QPoint& pos) const;  // separator grab, else -1
    int listBottom() const;
    // The tree's content bottom with scroll pinned to 0.
    int listBottomUnscrolled() const;
    // Panel heights: the panel's own wish (capped) and the room actually
    // granted in this window — the panel is PINNED to the window's bottom
    // edge and always visible.
    int extraPanelWant() const;
    int extraPanelHeight() const;
    // Visible band of the tree: from under the header to the pinned panel.
    int listTopPx() const;
    int listBottomPx() const;
    void layoutExtraPanel();
    void chromeFilter(QObject* o, QEvent* e);
    // Opens the value menu of one device combo (which: 0 format,
    // 1 resolution, 2 rate) and applies the pick to the entry.
    void openModeMenu(int sub, const QString& key, int which,
                      const QRect& anchor);

    QWidget* m_extra = nullptr;         // host panel under the list
    QWidget* m_extras = nullptr;        // header altitude row (frame band)

    QPushButton* m_apply = nullptr;
    int m_headH = 0;                    // own header row gone (the frame band)
    bool m_folded = false;

    Leaf m_subs[SubCount];
    Leaf m_types[TypeCount];            // only Video / Picture are read
    QVector<DeviceEntry> m_devices[SubCount];
    // FILE leaves per type (Video / Picture) + the active file per type
    // (an index into m_typeEntries[type], not an offset from the top).
    QVector<DeviceEntry> m_typeEntries[TypeCount];
    QString m_typeKeys[TypeCount];
    Type m_type = Online;
    Sub m_sub = Csi2;
    // Selected discovered device PER SUBTYPE: USB and IP keep their own
    // active leaf, so registering an IP camera must not steal the USB
    // selection (the IP page registers cameras from the panel).
    QString m_deviceKeys[SubCount];
    bool m_subBusy[SubCount] = {false, false, false, false};
    bool m_socialAvailable = false;

    // Chip rectangles recomputed on every paint (the per-root "Choose
    // file…" chips, the sub-row Scan/Manual chips, the selected leaf's
    // remove chip, the transport chips).
    QRect m_fileChips[TypeCount];
    QRect m_subChips[SubCount][SubActionCount];
    QRect m_closeChip;
    bool m_chromePress = false;
    int m_scroll = 0;        // tree scroll offset in px (0 = top)
    int m_scrollMax = 0;     // recomputed on every paint

    // Column band (CONFIG chrome, the Models pattern): m_stateW is the
    // remembered State column width (0 = minimum).
    bool m_deskEditable = false;
    int m_stateW = 0;
    int m_dragEdge = 0;      // 1 = Name|State separator drag in flight
    int m_dragX = 0;
    int m_dragW = 0;
    bool m_hoverSplit = false;
};

} // namespace evision
