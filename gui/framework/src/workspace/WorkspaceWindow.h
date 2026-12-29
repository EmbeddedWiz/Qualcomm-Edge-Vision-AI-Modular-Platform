#pragma once

#include <QWidget>

#include <QCursor>
#include <Qt>
#include <QString>

#include "workspace/SnapEngine.h"
#include "video/VideoToolbar.h"

class QLabel;
class QPushButton;

namespace evision {

class Workspace;
class RingOverlay;       // the frame's perimeter ring overlay (chrome-inner)
class FrameTraceMonitor; // the per-frame trace hub (virtual connector seam)

// ------------------------------------------------------------------ #
// The custom frame of one functional window. Never an OS
// window: a plain child of the Workspace. 26 px title strip,
// right-aligned 20x20 controls [collapse][close], 8-zone edge resize.
// No context menu. The 3 px activity tab at the strip's left edge was
// REMOVED; the "selected" read is the full-perimeter ring INCLUDING the
// header (the 26 px strip is transparent and the frame's paintEvent
// fills the band itself, so all 4 sides show — the opaque strip never
// swallows the top/side ring lines). BRIGHT (FrameActive lime, 2 px;
// 3 px while dragged) ONLY on the LIVE desk as a positioning
// affordance; on the FROZEN (working) desk every frame shows the plain
// 1 px Border, no highlight — the bright ring is reserved for the
// unfrozen mode to aid window positioning.
//
// Freeze model: there is ONE global freeze button. When the workspace is unfrozen every window can be
// moved/resized/closed/collapsed; when frozen the frame's close/collapse
// are disabled and geometry is no-op — the content (m_content) keeps
// running untouched. The current z-order (occlusion) is captured by
// the Workspace when the freeze activates (persistence anchor, Plan 2).
//
// PERIMETER / OVERLAP INVARIANTS — CHROME-INNER (the snap-flush "gap of
// several pixels" between adjacent windows was the OLD outer clear
// band: 2 px bodyless / 3 px headered, desk-bg showing through + the
// 1 px keyline — read as a dark seam. The band is gone; the ring is an
// OVERLAY painted on top of the content):
//   - CONTENT IS FULL-BLEED: layout margins are 0 on every frame; the
//     content (VideoView / 26 px strip / toolbar) runs to the frame
//     edge. Two snapped-flush windows therefore butt up pixel to
//     pixel — no desk gap between them.
//   - The 1 px keyline (bodyless) + 1-3 px state ring (the bright
//     live-active ring, the 3 px drag ring, the plain 1 px frozen
//     border) are painted by `m_ring` — a mouse-TRANSPARENT RingOverlay
//     raised ABOVE the content at pixels 0..(bw-1). A parent paints
//     UNDER its children, so the frame's own paintEvent can NOT draw
//     the ring; the overlay is the only correct place (same pattern as
//     the CloseChipWidget z-order fix).
//   - The 2 px bodyless ring cap is kept (a 3 px ring would cover 3 px
//     of the video image); dragging shows the 2 px ring, not 3.
//   - CONFIG-desk close chip: a 20x20 semi-transparent × overlay at
//     (w-26, 6) raised ABOVE the content; keep critical affordances
//     out of that corner.
//   - The 8-zone resize ring owns the outermost 6 px (kEdgeZone) on
//     the LIVE desk; on the FROZEN desk the content is the opaque,
//     interactive working surface. (The zones are mouse geometry, not
//     paint — they are unchanged by the chrome-inner move.)
//   - Minimums: kMinW/kMinH = 240/120 (VideoView's own minimum is
//     240x135); the workspace clamp keeps 24 px of a window on canvas.
// ------------------------------------------------------------------ #
class WorkspaceWindow : public QWidget {
    Q_OBJECT
public:
    static constexpr int kStripH = 26;
    static constexpr int kBtnPx = 20;
    static constexpr int kMinW = 240;
    static constexpr int kMinH = 120;
    static constexpr int kEdgeZone = 6;   // 8-zone edge-resize ring

    WorkspaceWindow(Workspace* ws, const QString& id, const QString& typeTitle,
                    QWidget* content);

    QString id() const { return m_id; }
    Workspace* workspace() const { return m_ws; }
    QWidget* contentWidget() const { return m_content; }
    // Rename the strip while running (the "Detected Objects (N)" live
    // counter in the title).
    void setTitleText(const QString& text);

    // UNIFIED HEADER: every non-video window shares
    // the 26 px band [title] ... [extras] [–][×]. The content hands its
    // action row (filter chips, stage/frame dropdown, Clear/Apply) here;
    // the frame reparents it into the band, right of the title and left
    // of the collapse button. Visibility is the FRAME's: extras show
    // while the window is expanded and hide in the collapsed band. The
    // content must not paint a title row of its own. A content
    // implementing HeaderExtrasProvider is picked up automatically when
    // the frame is constructed.
    void setHeaderExtras(QWidget* extras);
    QWidget* headerExtras() const { return m_extras; }

    // ---- per-frame trace connector ----------------------------------
    // The host installs the process-wide monitor ONCE on the Workspace
    // (Workspace::setTraceMonitor); every frame — existing and born
    // later — receives it here and forwards it to a content implementing
    // TraceAttachable. The default traceAttach() below does exactly that
    // forwarding; a future compute-module FRAME subclass (DSP/ISP/GPU)
    // overrides the virtual hook instead of touching the workspace
    // engine. monitor == nullptr = tracing off (unbind).
    void setTraceMonitor(FrameTraceMonitor* monitor);
    FrameTraceMonitor* traceMonitor() const { return m_trace; }

    void setActive(bool on);
    bool isActive() const { return m_active; }

    void setCollapsed(bool on);
    bool isCollapsed() const { return m_collapsed; }

    // Per-window strip height (the Models window asks for a slightly
    // taller band, not unlike the rest). Default 26 (kStripH); the
    // host may ask for a slightly taller band. Everything the strip owns
    // (band paint, drag zone, buttons, collapse height) follows it.
    void setHeaderHeight(int px);
    int headerHeight() const { return m_stripH; }

    // false = workspace frozen (global lock); content stays live.
    // LIVE: the content goes mouse-TRANSPARENT — the frame owns the
    // body (8-zone resize + deterministic cursor; the 6 px edge rings
    // grab reliably, the body keeps the plain arrow, and vertical resize
    // works). FROZEN: the content is the working surface and stays
    // opaque.
    void setEditable(bool on);
    bool isEditable() const { return m_editable; }

    // Video-window variant (video windows only, no header): no 26 px
    // strip, no close/collapse chips, the
    // whole body is the press-and-hold drag zone, and the body's
    // cursor follows the desk state:
    //   LIVE desk    = config mode: the body shows m_bodyCursor — a
    //                   HAND, press-and-hold to arrange the layout.
    //   FROZEN desk  = working/functional state: the body shows
    //                   m_pointerCursor — the RETICLE the host installs
    //                   (the demo installs makeReticleCursor(); the
    //                   body shows a reticle, superseding the earlier
    //                   plain-arrow behavior). Unset, the body falls
    //                   back to the plain arrow; every OTHER
    //                   (non-bodyless) frame shows the plain arrow on a
    //                   frozen desk.
    // Close affordance: in the CONFIG state (desk unfrozen, the LAYOUT is
    // being arranged and the video is NOT running) a hover in the
    // top-right corner reveals a small SEMI-TRANSPARENT pictogram — a
    // rounded square with a cross inside, drawn EXACTLY like the strip's
    // close button: 20x20, Panel2 fill, 1 px Border keyline, × glyph,
    // 2 px radius, at 85% opacity. It is INVISIBLE otherwise (leaving the
    // corner hides it again). The hover cursor in the zone is the plain
    // ARROW; a click closes the window.
    //
    // The pictogram is a mouse-TRANSPARENT overlay widget raised ABOVE the
    // video content (z-order fix: the frame-painted chip was covered by
    // the opaque VideoView, so it never appeared). The frame
    // still owns the press/move; it only shows/hides the overlay.
    void setBodyless(bool on);
    bool isBodyless() const { return m_bodyless; }

    // Per-frame kill-switch for the 24 px control band (log consoles: a
    // bodyless frame that is not a video must not show the video
    // toolbar). Default ON (the video behavior); the host
    // turns it off for its bodyless non-video types.
    void setToolbarVisible(bool on);

    // Per-frame CONTENT mouse policy (log consoles — the Clear button was
    // unreachable: Qt's hit-test skips a WA_TransparentForMouseEvents
    // widget AND its ENTIRE subtree, so a bodyless frame's interactive
    // content (the Clear button, table selection) was dead and every
    // press fell to the frame as a body drag — the Clear button does
    // not respond).
    // Default: a bodyless frame keeps the transparent content (the
    // video behavior — the whole body is the drag zone, the canvas has
    // no interactive children). A frame hosting INTERACTIVE content
    // sets it opaque and its content forwards the unclaimed mouse
    // events back to the frame via forwardChrome* below, so the close
    // chip / press-and-hold body drag / 8-zone ring stay frame-owned.
    // The override is EXPLICIT: it survives the desk-state switches
    // (an interactive console must stay clickable in CONFIG too).
    void setContentMouseTransparent(bool on);
    bool contentMouseTransparent() const { return m_contentTransparent; }

    // Chrome forwarding (the opaque-console half of the policy above):
    // the content owns the body's pixels, so the frame's chrome zones
    // run on SYNTHESIZED events routed here by the content's unclaimed
    // mouse handlers instead of reaching the frame through the
    // hit-test. p = frame-local coordinates.
    void forwardChromePress(const QPoint& p);
    void forwardChromeMove(const QPoint& p, Qt::MouseButtons buttons);
    void forwardChromeRelease(const QPoint& p);
    void forwardChromeLeave();

    // The 24 px control band at the bottom of a video (bodyless) window
    // (a horizontal toolbar below the video that does not cover the
    // image): part of the frame's vertical layout BELOW the content —
    // the image area shrinks by exactly kTBH; the ring overlay draws its
    // 1-2 px lines over the outermost pixels on top of everything
    // (chrome-inner).
    // Visible ONLY on
    // bodyless frames; headered frames keep the band hidden. The band's
    // SIGNALS are the customization seam: the host wires them to its
    // VideoView/FrameSource (framework stays host-agnostic — no demo
    // logic inside the library). The desk-
    // state rule (controls disabled in CONFIG) is the host's call via
    // videoToolbar()->setStreamControlsEnabled().
    // ACCEPTED OVERLAP: on the LIVE desk the 8-zone bottom resize ring
    // owns the outermost 6 px — its innermost 4 px sit on the band's
    // bottom edge; the ring is grabbed first (frame-level press), the
    // band buttons live well inside that edge.
    VideoToolbar* videoToolbar() const { return m_toolbar; }
    // Body cursor for the FROZEN desk — the video reticle
    // (unset -> plain arrow fallback).
    void setPointerCursor(const QCursor& c) { m_pointerCursor = c; }
    // Hand (or any) cursor, shown on the body ONLY while the desk is
    // live (config mode). Unset (default) falls back to SizeAll —
    // the legacy press-and-hold drag affordance.
    void setBodyCursor(const QCursor& c) { m_bodyCursor = c; }

    // The bodyless close-chip hit zone (top-right corner, 20x20). The
    // pictogram itself is the `m_closeChip` overlay widget (raised above
    // the content); this zone drives its geometry + the ARROW hover
    // cursor + the click-to-close in mousePressEvent.
    QRect closeChipZone() const;
    bool closeChipHovered() const { return m_closeHover; }
    // Stable chip (log frames: otherwise shown unstably, depending on
    // mouse travel): shown in the CONFIG desk WITHOUT waiting for the
    // corner hover. m_editable still gates it — frozen desk = no chip.
    void setCloseChipAlways(bool on) { m_chipAlways = on; syncCloseChip(); }
    // Chip top Y (default 6): log frames raise it onto their own
    // header band (it also sits lower on that band).
    void setCloseChipTopY(int y) { m_chipTopY = y; syncCloseChip(); }
    // Chip edge length (default 15; the 20 px chip reads too big — at
    // least 20% smaller): a SQUARE m_chipH x m_chipH zone. The
    // header-band frames size it onto their own title row (the fixed
    // 20 px box centered its cross ~3 px BELOW the 16 px status title
    // row — the cross sits below the title/collapse level) — e.g. 14 px
    // = the row's collapse-button height, topY=1 clears the 1 px ring
    // keyline.
    void setCloseChipHeight(int h) { m_chipH = h; syncCloseChip(); }

    // Opaque-content chrome queries (log frames: the console owns its
    // body pixels, so its event filter must CLAIM the frame's chrome
    // zones itself — otherwise the table/labels under the 8-zone ring
    // swallow every edge press and resize, and the ring's size cursor
    // never appears — the pointer does not change on corners/sides and
    // the size does not change):
    //   isChromePoint(p) — frame-local p is inside the 8-zone resize
    //     ring or the close-chip zone (the content MUST forward those
    //     events to the frame; its children must not claim them);
    //   chromeCursorAt(p) — the frame's hover cursor at p, to mirror
    //     onto the child under the mouse (the frame's own setCursor
    //     never reaches the content's pixels).
    bool isChromePoint(const QPoint& p) const;
    QCursor chromeCursorAt(const QPoint& p) const { return hoverCursor(p); }

signals:
    void activateRequested();
    void collapseToggled(bool collapsed);
    void closeRequested();
    // A plain CLICK (press + release without travelling past
    // QApplication::startDragDistance()) inside the body of an EXPANDED
    // bodyless frame — the video area (click a YOLO box to pick the ROI
    // target). `pos` is FRAME-local. It fires on
    // BOTH desk states: a frozen frame has no drag at all, a live one
    // discriminates against the drag distance. The 6 px ring, the close
    // chip and the toolbar are not body clicks; a collapsed band is not
    // one either (that press is the unfold gesture).
    void bodyClicked(const QPoint& pos);

protected:
    // Virtual connector seam: called by setTraceMonitor() with the new
    // pointer (nullptr = detach). Default: forward to the content if it
    // implements TraceAttachable. Override in a future module window to
    // bind its own TraceConnector subtree.
    virtual void traceAttach(FrameTraceMonitor* monitor);

    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;             // hides the close chip
    void resizeEvent(QResizeEvent* e) override;       // repositions the close chip

    // The ring overlay reads the drag/active state (m_moving/m_resizing/
    // m_active) — friend access, it is a pure visual child.
    friend class RingOverlay;

private:
    void applyUi();
    // The inverted aim cross on a FROZEN bodyless body (color inversion
    // or XOR so it stands out against the image): forwards the hover
    // position to the
    // VideoView content, which paints its reticle inverted. A negative
    // position clears it (leave, CONFIG desk).
    void updateAimOverlay(const QPoint& framePos);
    // Show/hide + reposition the bodyless close-chip overlay (top-right
    // corner): visible only in the CONFIG desk while the corner is
    // hovered; hidden on leave / on freeze / on the headered frames.
    void syncCloseChip();
    QPushButton* makeButton(const QString& glyph, const QString& tip,
                            bool danger = false);
    // Glue the frame-parented min/close buttons to the 26 px band's
    // top-right corner (a strip-parented button is unreachable for
    // native clicks: Qt skips a mouse-transparent widget and its whole
    // subtree — native clicks never reach a strip-parented button).
    void layoutStripButtons();
    // Glue the content's action row (HeaderExtrasProvider) into the
    // 26 px band, right-aligned before the collapse button. The widget
    // is a FRAME child (the strip is mouse-transparent and its subtree
    // is skipped by Qt's hit-test — a strip-parented button is dead).
    void layoutHeaderExtras();
    // Strip/title/"–"/"×" visibility for the current bodyless/collapsed
    // pair: a headered frame shows them expanded AND collapsed, a
    // bodyless frame only while collapsed (the folded band is the whole
    // window — without chrome it is an unmanageable empty frame; e.g.
    // Models / Observed Objects / Detected Objects).
    void syncStripVisibility();
    // 8-zone hit test: corners / edges = resize, strip = move.
    Qt::Edges zoneAt(const QPoint& p) const;
    // Union of the strip's collapse + close button rects in frame coords
    // (the top-right corner of the 26 px band). Over it the hover cursor
    // is the ARROW, not the strip's SizeAll drag affordance.
    QRect stripButtonZone() const;
    QCursor cursorFor(const QPoint& p) const;
    // Final hover cursor: FROZEN desk -> plain arrow on every frame,
    // except the bodyless body, which shows m_pointerCursor (reticle)
    // when installed; LIVE desk -> cursorFor (strip = SizeAll, rings =
    // size, video body = hand, other bodies = arrow).
    QCursor hoverCursor(const QPoint& p) const;
    SnapEngine::Context snapCtx() const;

    Workspace* m_ws = nullptr;
    QString m_id;
    QWidget* m_content = nullptr;
    VideoToolbar* m_toolbar = nullptr;   // bodyless-only bottom band (kTBH)
    FrameTraceMonitor* m_trace = nullptr;  // trace connector seam

    QWidget* m_strip = nullptr;
    int m_stripH = kStripH;     // per-window band height (setHeaderHeight)
    QLabel* m_title = nullptr;
    QPushButton* m_collapse = nullptr;
    QPushButton* m_close = nullptr;
    QWidget* m_extras = nullptr;   // content action row in the 26 px band

    bool m_active = false;
    bool m_collapsed = false;
    bool m_editable = true;
    int m_unfoldH = -1;         // height BEFORE the last collapse; restore target

    // drag / resize state.
    // m_pressGlobal: the GLOBAL press point — drag deltas MUST come from
    // global coordinates: the frame moves/resizes under the cursor while
    // dragging, so LOCAL positions shift with the window and a local-
    // delta feedback loop makes the frame shake while being dragged.
    bool m_moving = false;
    Qt::Edges m_resizing = {};
    // True while the mouse hovers the bodyless close-chip zone (CONFIG
    // desk only): the semi-transparent square+× appears in the top-right
    // corner; leaving the zone (or the frame) hides it again.
    bool m_closeHover = false;
    bool m_chipAlways = false;  // chip shown in CONFIG without hover
    int m_chipTopY = 6;        // chip zone top (log frames: header band)
    int m_chipH = 15;         // chip square edge (header frames: button box)
    QPoint m_pressPos;       // local (zone/cursor hit tests only)
    QPoint m_pressGlobal;    // drag-delta base
    QRect m_dragStartRect;
    // A press on a COLLAPSED bodyless frame (a collapsed window must be
    // DRAGGABLE at once; it used to unfold on press). The press starts a
    // normal drag; a release that never
    // moved (<= drag distance) still unfolds — the click affordance a
    // collapsed bodyless frame has no strip button for.
    bool m_unfoldClick = false;

    // Click-to-target arm (see bodyClicked): set by a left press in an
    // expanded bodyless body (not a ring edge, not the close chip) and
    // resolved on release by the drag distance. Armed on BOTH desk
    // states — a frozen frame has no drag, so its click fires at once.
    bool m_bodyClickArmed = false;
    QPoint m_bodyClickPos;       // frame-local press point (the emitted pos)
    QPoint m_bodyClickGlobal;    // drag-distance base

    // Bodyless (video) variant: strip hidden, whole body is the
    // press-and-hold drag zone (live desk) and the m_pointerCursor
    // (reticle) body zone (frozen desk) wherever not an 8-zone ring.
    bool m_bodyless = false;
    bool m_toolbarOn = true;   // 24 px band only for the types that have it
    // Content mouse policy (see setContentMouseTransparent): the
    // EFFECTIVE attribute value + whether the host overrode it
    // EXPLICITLY (explicit survives the desk-state switches).
    bool m_contentTransparent = false;
    bool m_contentTransparentExplicit = false;
    QCursor m_pointerCursor;   // body cursor, FROZEN/WORKING desk (reticle)
    QCursor m_bodyCursor;      // body cursor, CONFIG desk (hand); unset -> SizeAll
    // The bodyless close pictogram: a mouse-transparent overlay raised
    // ABOVE the video content so it is not covered (z-order fix).
    QWidget* m_closeChip = nullptr;
    // The perimeter ring/keyline overlay (chrome-inner): a
    // mouse-transparent child raised ABOVE all content, painting the
    // 1 px keyline (bodyless) + 1-3 px state ring over the outermost
    // pixels — see the PERIMETER/OVERLAP INVARIANTS block up top.
    QWidget* m_ring = nullptr;
};

} // namespace evision
