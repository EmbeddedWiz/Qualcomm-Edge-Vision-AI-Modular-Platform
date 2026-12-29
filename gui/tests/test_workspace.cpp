#include <QtTest>
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollBar>
#include <QLayout>
#include <QHeaderView>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QWheelEvent>
#include <QThread>
#include <QTimer>
#include <QTemporaryDir>
#include <memory>
#include <mutex>
#include <vector>

#include "core/FrameSource.h"
#include "input/SourceControlView.h"
#include "log/LogView.h"
#include "metrics/FrameTraceMonitor.h"
#include "metrics/PipelineTraceView.h"
#include "models/DetectionsView.h"
#include "monitor/SystemStatusView.h"
#include "theme/Theme.h"
#include "video/FrameBusBridge.h"
#include "video/ImageFileFrameSource.h"
#include "video/VideoView.h"
#include "workspace/HeaderExtrasProvider.h"
#include "workspace/SnapEngine.h"
#include "workspace/Workspace.h"
#include "workspace/WorkspaceWindow.h"
#include "workspace/WindowRegistry.h"

using namespace evision;

// ------------------------------------------------------------------ //
// Synthetic mouse events: the drag/resize tests drive the frame's
// mouse handlers off-screen (no real input needed).
// ------------------------------------------------------------------ //
namespace {
void pressOn(WorkspaceWindow* fr, const QPoint& p)
{
    QMouseEvent ev(QEvent::MouseButtonPress, QPointF(p), QPointF(p), Qt::LeftButton,
                   Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(fr, &ev);
}
void moveOn(WorkspaceWindow* fr, const QPoint& p)
{
    QMouseEvent ev(QEvent::MouseMove, QPointF(p), QPointF(p), Qt::NoButton,
                   Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(fr, &ev);
}
void releaseOn(WorkspaceWindow* fr, const QPoint& p)
{
    QMouseEvent ev(QEvent::MouseButtonRelease, QPointF(p), QPointF(p), Qt::LeftButton,
                   Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(fr, &ev);
}

// Static source for the video-toolbar tests. The library ships no
// synthetic source (a view without input renders NO SIGNAL), so the
// tests that only need SOMETHING for VideoView to hold use this one —
// a single dark frame, no objects, independent of camera and demo code.
class StaticTestSource : public FrameSource {
public:
    bool open(const QString&) override { return true; }
    void close() override {}
    Frame grabFrame() override
    {
        Frame f;
        f.image = QImage(320, 240, QImage::Format_RGB32);
        f.image.fill(QColor(24, 28, 34));
        f.valid = true;
        return f;
    }
};

// FrameSource stub that records the lifecycle calls a VideoView makes.
// Used to pin the resource rule: a view closes the source it exclusively
// owns, but must NOT close a source shared with another view.
class CountingSource : public FrameSource {
public:
    bool open(const QString&) override { opened = true; return true; }
    void close() override
    {
        ++closeCount;
        if (closeCounter)
            ++*closeCounter;
    }
    Frame grabFrame() override { return Frame{}; }

    bool opened = false;
    int closeCount = 0;
    // Optional EXTERNAL observer: a source destroyed BY its sole view
    // cannot be read afterwards (the old count read was a use-after-free
    // that surfaced as 0xDDDDDDDD under the MSVC debug heap); this
    // counter outlives it on the test stack.
    int* closeCounter = nullptr;
};

// Content stub with a header extras row (the unified-header seam): the
// host frame adopts the row into its 26 px band automatically.
class ExtrasContent : public QWidget, public HeaderExtrasProvider {
public:
    explicit ExtrasContent(QWidget* parent = nullptr) : QWidget(parent)
    {
        m_extras = new QWidget;
        auto* lay = new QHBoxLayout(m_extras);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->addWidget(new QPushButton(QStringLiteral("Clear"), m_extras));
    }
    QWidget* headerExtras() override { return m_extras; }

private:
    QWidget* m_extras = nullptr;
};
} // namespace

// ------------------------------------------------------------------ //
// Smoke tests for the workspace core: registry + factory,
// independent child windows, z-order, global lock with guest
// semantics, the edge clamp (spec §3/§5/§7), and the
// custom frame: 26 px title strip, 20x20 controls, per-window pin
// INDEPENDENT of the global lock, live content under freeze.
// ------------------------------------------------------------------ //
class TestWorkspace : public QObject {
    Q_OBJECT
private slots:
    void registerAndCreate();
    void twoInstancesIndependent();
    void closeLastLeavesEmptyWorkspace();
    void lockFreezes();
    void guestWhileLocked();
    void moveClampsToWorkspace();
    void raiseOrdersTop();
    // Frame
    void frameCreated();
    void activeStyling();
    void globalLockFreezesAll();
    void frozenOrderCaptured();
    void collapseHidesContent();
    void frozenWindowContentAlive();
    // Snap + mouse input
    void snapMoveSoft();
    void snapMoveGrid();
    void snapMoveCanvasEdge();
    void snapResizeOppositeEdge();
    void snapResizeCorner();
    void snapNearestWins();
    // Sibling-priority magnet: a SIBLING edge within the 5 px radius must
    // snap even when a GRID LINE is closer — otherwise hand-placed
    // windows would not butt up flush.
    void snapSiblingBeatsGrid();
    void lockedNoDrag();
    void lockMidDragStopsMove();
    void bodylessFrameBodyDrag();
    void videoToolbarGeometry();
    void videoToolbarDeskState();
    void videoToolbarCursor();
    // Selective boxes: every detection stays in memory and clickable
    // (objectAt), but only the chosen Target is painted; all strokes are
    // ONE pixel.
    void videoSelectiveBoxesPaint();
    // The Target is identity-first — it follows the persistent
    // ReID Object ID through a ByteTrack id change (the loop boundary of
    // a repeated video) and through a frame where the person is briefly
    // untracked, instead of dying with the old track number.
    void videoTargetFollowsReIdIdentity();
    void detectionsTargetFollowsReIdIdentity();
    // The reticle is a SELECTOR, not a decoration: the frozen video body
    // shows the host's POINTER cursor (reticle only while selective mode
    // is on and the classifier runs, plain arrow otherwise); the CONFIG
    // desk shows the body hand — nothing is pickable there.
    void videoSelectiveCursorPolicy();
    // AIM CROSSHAIR: the same 32 px cross, painted with
    // CompositionMode_Difference — every hairline pixel is the true
    // inversion of the picture under it, off-cross pixels are untouched,
    // and (-1,-1) hides it.
    void videoAimInvertedCross();
    // End of a file: the [pause] button must show the PLAY triangle
    // (ready to start again) without faking a user click.
    void videoToolbarStreamReady();
    // ⊞ snapshot: the saved file must be the SHOWN composition at the
    // source's NATIVE density — no screen-grab
    // downscale (window smaller than the picture) and no artificial
    // upscale (window larger than the picture).
    void videoSnapshotNativeDensity();
    // Click-to-target: VideoView::objectAt maps the
    // click through the SAME zoom/aspect/letterbox transform the painter
    // uses; overlapping boxes resolve to the smallest; the frame reports
    // a plain body click (no drag) and still moves on a real drag.
    void videoObjectHitZoomAndLetterbox();
    void videoObjectOverlapPicksSmallest();
    void videoBodyClickVsDrag();
    // Zero-copy bus: no memcpy in the pixel path. A still picture must
    // be published by REFERENCE: every tick carries the same
    // pixel pointer and one contentSerial, and a new picture bumps the
    // serial. Regression for the 48 MB/frame copy on the GUI thread that
    // made the picture-as-stream path crawl.
    void videoBusPublishesZeroCopy();
    // The bodyless close chip
    void bodylessCloseChipClosesLiveOnly();
    // Desk-click deselect
    void deskClickClearsActive();
    // Press consumption + live mouse model
    void framePressConsumed();
    void liveContentMouseModel();
    void bottomRingResizeGrowsHeight();
    void liveBodyHoverArrowStripSizeAll();
    // In CONFIG, the strip's min/close buttons show the ARROW (clickable),
    // not the strip's SizeAll move affordance.
    void headeredButtonsArrowInConfig();
    // The arrow must not be a lie: the click must actually REACH the
    // button (the strip is mouse-transparent and Qt skips a transparent
    // widget's whole subtree, so the buttons live on the frame — otherwise
    // the window cannot be minimized or closed from them).
    void headeredStripButtonsClickableInConfig();
    // Frame geometry regressions.
    void themeHeatColorEndpoints();
    void collapseRestoreStaysResizable();
    void videoViewSourceLifetime();
    // An Apply must blank the old picture AT ONCE and say the source is
    // switching; the first valid frame ends the notice.
    void videoViewSwitchingOverlay();
    // The UNCONDITIONAL close channel of the main chrome (the ☰ menu: it
    // must add AND close sub-windows in both desk states — main chrome is
    // lock-independent). The frame's own ×-chip keeps the gated
    // closeWindow.
    void closeWindowForcedUnderLock();
    void closeWindowForcedUnknownId();
    // Log console (Events Log sketch): the "time • text" row format,
    // newest-first order, the three tints
    // (neutral / Person-green accent / alert red), the [title … Clear]
    // header row, and the queued logReceived() ingress.
    void logViewRowsClearIngress();
    // Per-frame kill-switch for the 24 px control band (log consoles: a
    // bodyless NON-video frame must not show the video toolbar): default
    // ON (video), setToolbarVisible(false)
    // keeps it off in every collapse state.
    void toolbarVisibleKillSwitch();
    // The Clear extra of a headered log frame must STAY CLICKABLE in
    // every desk state. Root cause: Qt's hit-test skips a
    // mouse-TRANSPARENT widget AND its whole subtree — the old bodyless
    // default killed the console's Clear + table. Under the unified
    // header Clear rides in the frame band while the content keeps the
    // EXPLICIT opaque policy + chrome forwarding; this test mirrors the
    // demo wiring and asserts the topmost widget at the button's center
    // in BOTH desk states.
    void logClearButtonReachableBodyless();
    // The content-mouse policy matrix: bodyless default = transparent
    // (video), explicit opaque override persists across desk-state
    // switches, and headered frames keep following the desk state.
    void contentMouseTransparentVideoDefault();
    // DENSE ROWS: the global Theme QSS re-polishes the table font, and
    // the style's minimumSectionSize (~24 px) used to clamp the Fixed pin
    // back up. The pin must SURVIVE the polish.
    void logRowPinSurvivesQssPolish();
    // Chrome claim over the opaque console's children: the table
    // viewport sits UNDER the frame's 8-zone ring and must forward the
    // ring's events + mirror the size cursor, while body (non-chrome)
    // presses stay the child's.
    void logRingResizesOverOpaqueContent();
    // The video band covers the frame's bottom/left/right ring (full-
    // bleed): its ArrowCursor and its children's presses must not hide
    // the resize affordance (the resize arrow must still appear on the
    // video window's edges). Same chrome claim as the log console, one
    // level down the tree.
    void videoBandRingResizes();
    // Live-follow: a fresh append must bring the ACTIVE (newest) row
    // back into view — scrolling back to the top even from history.
    void logAppendFollowsActiveRow();
    // Horizontal message field: a row wider than the field overflows it —
    // the slim bar scrolls inside the field; short rows leave no
    // overflow; Clear resets the field to the window width.
    void logActiveRowMarqueeAnimates();
    // The same value across window widths: narrowing starts the loop,
    // widening past the value stops it (no re-append involved).
    void logMarqueeFollowsResize();
    // The loop shows the value's OWN BEGINNING right behind its tail — no
    // blank after the end and no animation restart. Painted check: near
    // the end of the lap the message cell must be inked across its whole
    // width, not blank behind the tail.
    void logMarqueeLoopsWithoutGap();
    // Clipboard: one row copies "time<TAB>message" on a double click; a
    // multi-row selection copies whole, chronological.
    void logDoubleClickCopiesToClipboard();
    // The ACTIVE row slides DOWN with its item as fresh rows land above
    // it (it must not stay pinned at the top); the loop keeps its phase —
    // no jump/restart.
    void logActiveRowSlidesDown();
    // Agent ingress (the Radxa contract): postLog() buffers (coalesced,
    // non-blocking) and is callable from a WORKER thread without touching
    // a widget off-thread; one flush inserts the whole burst.
    void logPostLogCoalesces();
    // Ring cap: old rows drop past maxRows (default 5000), bounded memory
    // on the board; lowering the cap trims immediately.
    void logRingCapDropsOldest();
    // The MERGED console type: one LogView covers every feed; RowSpec
    // adds a per-row color, icon kind and font.
    void logRowSpecStylesRows();
    // ONE console with the level ladder: Info normal, Warning amber,
    // Error red + × in the SAME size but thinner; the
    // header chips filter All / Warn / Errors and the Errors chip
    // carries the live count.
    void logLevelFilterAndBadge();
    // Alias ids stay creatable but do not list in the ☰ menu (the merged
    // Log type is the only visible console entry).
    void registryMenuListing();
    // System Status window: rows first-seen, the value ring cap,
    // unknown-row no-op, the fold keeps the header row.
    void sysStatusRowsHistoryAndFold();
    // Input Source: the opaque content must mirror the frame's ring
    // cursor itself (regression: the resize arrows had vanished).
    void sourceRingCursorOverOpaqueView();
    // Frame Trace: same opaque-content contract — arrow over the table,
    // resize arrows on the 6 px edges, move cursor in the header band
    // (CONFIG); WORKING freezes everything to the arrow. Regression: the
    // view had no mouse tracking, so hover MouseMove never arrived.
    void traceHoverCursorsInConfig();
    void sourceTypeEntriesAndApply();
    // Per-row Scan/Manual chips, the three dependent device mode combos,
    // the remove chip of the selected leaf, and that every one of them
    // is a SIGNAL, not an action.
    void sourceRowChipsAndModeCombos();
    // A SHORT sub-window must still reach every row of the painted tree —
    // the wheel scrolls the tree, the page stays.
    void sourceTreeScrollsWhenShort();
    // Defect: with the page panel open the wheel did nothing — the band
    // ended at the UNSCROLLED list bottom, so scrollMax was always 0 and
    // a short window even lost the panel. The panel is now pinned to the
    // window's bottom edge.
    void sourceTreeScrollsWithPinnedPanel();
    // A COLLAPSED bodyless window must be draggable at once; only a click
    // that never moved unfolds it.
    void collapsedWindowDragsThenClickUnfolds();
    // A collapsed bodyless window (Models / Observed Objects / Detected
    // Objects) was an EMPTY frame — no title, no "–" to unfold, no "×"
    // to close. The folded band must carry the full strip chrome.
    void collapsedBodylessKeepsChrome();
    // A folded window hides ONLY its data-commit buttons (Clear / Apply)
    // — the title and "–" stay put.
    void foldHidesClearAndApply();
    // Under the unified header the band is 26 px in BOTH states;
    // collapsing hides the body and the header extras, while the title
    // and both buttons keep their exact places.
    void headerKeepsHeightOnCollapse();

private:
    struct Fixture {
        WindowRegistry* reg = nullptr;
        Workspace* ws = nullptr;
    };
    Fixture makeFix()
    {
        auto* reg = new WindowRegistry;
        auto* ws = new Workspace(reg);
        ws->resize(1560, 820);
        const auto counter = std::make_shared<int>(0);
        reg->registerType("demo", "Demo", [counter](QObject* parent) -> QWidget* {
            // Factory contract is QObject* (IPC-ready); content is a widget.
            auto* w = qobject_cast<QWidget*>(parent);
            return new QLabel(QStringLiteral("D#%1").arg(*counter + 1), w);
        });
        // A content widget with a live timer: proves content stays alive
        // while the workspace is globally locked.
        reg->registerType("live", "Live", [](QObject* parent) -> QWidget* {
            auto* w = qobject_cast<QWidget*>(parent);
            auto* label = new QLabel(QStringLiteral("0"), w);
            label->setObjectName(QStringLiteral("liveCounter"));
            auto* timer = new QTimer(label);
            timer->setInterval(100);
            QObject::connect(timer, &QTimer::timeout, label, [label] {
                const int n = label->property("n").toInt() + 1;
                label->setProperty("n", n);
                label->setText(QString::number(n));
            });
            timer->start();
            return label;
        });
        return Fixture{reg, ws};
    }
    WorkspaceWindow* frame(Workspace* ws, const QString& id)
    {
        return qobject_cast<WorkspaceWindow*>(ws->window(id));
    }
};

void TestWorkspace::registerAndCreate()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;

    QCOMPARE(ws->createWindow("demo", QRect(10, 10, 300, 200)), QString("demo#1"));
    QCOMPARE(ws->createWindow("demo", QRect(10, 10, 300, 200)), QString("demo#2"));
    QCOMPARE(ws->createWindow("nope", QRect(10, 10, 100, 100)), QString());
    QCOMPARE(f.reg->instancesCreated("demo"), 2);
    QVERIFY(ws->window("demo#1") != nullptr);
    QVERIFY(ws->window("demo#2") != nullptr);
}

void TestWorkspace::twoInstancesIndependent()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    ws->createWindow("demo", QRect(10, 10, 300, 200));
    ws->createWindow("demo", QRect(350, 10, 300, 200));

    const QPoint p1 = ws->window("demo#1")->pos();
    const QPoint p2 = ws->window("demo#2")->pos();
    ws->moveWindow("demo#1", p1 + QPoint(50, 0));

    QCOMPARE(ws->window("demo#1")->pos(), p1 + QPoint(50, 0));
    QCOMPARE(ws->window("demo#2")->pos(), p2);     // #2 untouched

    ws->closeWindow("demo#1");
    const QStringList expect{QString("demo#2")};
    QCOMPARE(ws->windowIds(), expect);
    QVERIFY(ws->window("demo#2") != nullptr);        // #2 still alive
}

void TestWorkspace::closeLastLeavesEmptyWorkspace()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(10, 10, 300, 200));
    QVERIFY(!id.isEmpty());

    ws->closeWindow(id);
    QVERIFY(ws->windowIds().isEmpty());
    QVERIFY(ws->window(id) == nullptr);
    QVERIFY(ws != nullptr);                          // desk still standing
    QVERIFY(ws->innerRect().isValid());
    // Re-adding from an empty desk works (spec §7).
    QCOMPARE(ws->createWindow("demo", QRect(40, 40, 300, 200)), QString("demo#2"));
}

void TestWorkspace::lockFreezes()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(10, 10, 300, 200));

    ws->moveWindow(id, QPoint(60, 10));
    QCOMPARE(ws->window(id)->pos(), QPoint(60, 10));

    ws->setLocked(true);
    ws->moveWindow(id, QPoint(100, 10));
    ws->resizeWindow(id, QSize(400, 200));
    ws->closeWindow(id);
    QCOMPARE(ws->window(id)->pos(), QPoint(60, 10));   // all frozen
    QCOMPARE(ws->window(id)->size(), QSize(300, 200));
    QCOMPARE(ws->windowIds().size(), 1);

    ws->setLocked(false);
    ws->moveWindow(id, QPoint(100, 10));
    QCOMPARE(ws->window(id)->pos(), QPoint(100, 10));  // unfrozen again
}

void TestWorkspace::guestWhileLocked()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    ws->setLocked(true);

    const QString id = ws->createWindow("demo", QRect(10, 10, 300, 200));
    QVERIFY(!id.isEmpty());
    QCOMPARE(ws->isWindowEditable(id), true);          // guest stays editable

    ws->moveWindow(id, QPoint(40, 10));
    QCOMPARE(ws->window(id)->pos(), QPoint(40, 10));

    ws->setLocked(true);                               // re-lock point
    QCOMPARE(ws->isWindowEditable(id), false);         // guest now frozen
    ws->moveWindow(id, QPoint(70, 10));
    QCOMPARE(ws->window(id)->pos(), QPoint(40, 10));
}

void TestWorkspace::moveClampsToWorkspace()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;   // inner ≈ (0,0,1560,820)
    const QString id = ws->createWindow("demo", QRect(400, 400, 300, 200));

    // Top-left overshoot: at least 24 px must stay visible.
    ws->moveWindow(id, QPoint(-500, -500));
    const QPoint tl = ws->window(id)->pos();
    QVERIFY(tl.x() >= -276);       // -(300-24)
    QVERIFY(tl.y() >= -176);       // -(200-24)

    // Bottom-right overshoot: same on the far side.
    ws->moveWindow(id, QPoint(5000, 5000));
    const QPoint tr = ws->window(id)->pos();
    QVERIFY(tr.x() <= 1560 - 24);
    QVERIFY(tr.y() <= 820 - 24);

    // Min window size enforced.
    ws->resizeWindow(id, QSize(50, 50));
    QCOMPARE(ws->window(id)->size(), QSize(240, 120));
}

void TestWorkspace::raiseOrdersTop()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    ws->createWindow("demo", QRect(10, 10, 300, 200));
    ws->createWindow("demo", QRect(350, 10, 300, 200));
    {
        const QStringList expect{QString("demo#1"), QString("demo#2")};
        QCOMPARE(ws->windowIds(), expect);
    }

    ws->raiseWindow("demo#1");
    {
        const QStringList expect{QString("demo#2"), QString("demo#1")};
        QCOMPARE(ws->windowIds(), expect);
    }
}

// ------------------------------------------------------------------ //
// The custom frame
// ------------------------------------------------------------------ //
void TestWorkspace::frameCreated()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(10, 10, 300, 200));

    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr != nullptr);                       // the placeholder was swapped
    QCOMPARE(fr->id(), id);
    // Content is the registry-built widget, inside the frame.
    QLabel* l = qobject_cast<QLabel*>(fr->contentWidget());
    QVERIFY(l != nullptr);
    QCOMPARE(l->text(), QString("D#1"));
    // Persistence hook: Workspace::contentOf mirrors the frame's content.
    QCOMPARE(ws->contentOf(id), static_cast<QWidget*>(l));
}

void TestWorkspace::activeStyling()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    ws->createWindow("demo", QRect(10, 10, 300, 200));
    const QString id2 = ws->createWindow("demo", QRect(350, 10, 300, 200));

    ws->raiseWindow(id2);
    QVERIFY(frame(ws, id2)->isActive());
    QVERIFY(!frame(ws, "demo#1")->isActive());
}

void TestWorkspace::globalLockFreezesAll()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id1 = ws->createWindow("demo", QRect(10, 10, 300, 200));
    const QString id2 = ws->createWindow("demo", QRect(350, 10, 300, 200));

    // ONE global control: frozen -> EVERY window is immutable.
    ws->setLocked(true);
    QCOMPARE(ws->isWindowEditable(id1), false);
    QCOMPARE(ws->isWindowEditable(id2), false);
    ws->moveWindow(id1, QPoint(100, 10));
    ws->resizeWindow(id2, QSize(400, 200));
    ws->closeWindow(id1);
    QCOMPARE(ws->window(id1)->pos(), QPoint(10, 10));
    QCOMPARE(ws->window(id2)->width(), 300);
    QCOMPARE(ws->windowIds().size(), 2);               // nothing closed
    QVERIFY(frame(ws, id1));
    QVERIFY(frame(ws, id2));

    // Unfrozen -> EVERY window is free again.
    ws->setLocked(false);
    QCOMPARE(ws->isWindowEditable(id1), true);
    QCOMPARE(ws->isWindowEditable(id2), true);
    ws->moveWindow(id1, QPoint(50, 10));
    ws->moveWindow(id2, QPoint(400, 10));
    QCOMPARE(ws->window(id1)->pos(), QPoint(50, 10));
    QCOMPARE(ws->window(id2)->pos(), QPoint(400, 10));
}

void TestWorkspace::frozenOrderCaptured()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id1 = ws->createWindow("demo", QRect(10, 10, 300, 200));
    const QString id2 = ws->createWindow("demo", QRect(350, 10, 300, 200));
    ws->raiseWindow(id1);          // reorder before the freeze

    QVERIFY(ws->lastFrozenOrder().isEmpty());            // no freeze yet
    const QStringList order = ws->windowIds();
    ws->setLocked(true);
    QCOMPARE(ws->lastFrozenOrder(), order);              // captured on freeze

    // A later unfreeze + reorder + re-freeze updates the capture.
    ws->setLocked(false);
    ws->raiseWindow(id2);
    ws->setLocked(true);
    const QStringList order2 = ws->windowIds();
    QCOMPARE(ws->lastFrozenOrder(), order2);
    QVERIFY(order2 != order);
    Q_UNUSED(id1);
}

void TestWorkspace::collapseHidesContent()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(10, 10, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    fr->setCollapsed(true);
    QVERIFY(fr->contentWidget()->isHidden());   // hidden, not destroyed
    // CHROME-INNER: layout margins are 0 (content full-
    // bleeds to the frame edge, the ring overlay paints the keyline/
    // state ring OVER the outermost pixels instead of reserving an
    // outer band), so the collapsed headered frame is exactly the
    // 26 px strip. (Before: the 3 px outer band made it 26 + 6 = 32.)
    QCOMPARE(fr->height(), 26);
    QVERIFY(fr->contentWidget() != nullptr);     // still owned

    fr->setCollapsed(false);
    QVERIFY(!fr->contentWidget()->isHidden());
    // UN-COLLAPSE restores the PRE-collapse height (the 300x200 the frame
    // was created at), NOT the kMinH floor — the 26 px squeeze clobbers
    // height(), so the frame must remember where it was.
    QCOMPARE(fr->height(), 200);
}

// A press now arms a DRAG; the folded band travels without unfolding
// first. A click (release within the drag distance) still unfolds; the
// folded bodyless band ALSO shows the strip chrome (title, "–", "×").
void TestWorkspace::collapsedWindowDragsThenClickUnfolds()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    fr->setCollapsed(true);
    QCOMPARE(fr->height(), 26);   // the folded band only

    // DRAG while folded: the window moves, the fold survives.
    pressOn(fr, QPoint(150, 12));
    QVERIFY(fr->isCollapsed());   // a press must NOT unfold any more
    moveOn(fr, QPoint(190, 52));  // global delta (40,40)
    // The snap engine may pull an axis a few pixels to a guide; the
    // point is that the folded frame TRAVELLED (~140,140), not unfolded.
    QVERIFY(qAbs(fr->pos().x() - 140) <= 5);
    QVERIFY(qAbs(fr->pos().y() - 140) <= 5);
    QVERIFY(fr->pos() != QPoint(100, 100));
    QVERIFY(fr->isCollapsed());
    releaseOn(fr, QPoint(190, 52));
    QVERIFY(fr->isCollapsed());   // a real drag is not a click
    QCOMPARE(fr->height(), 26);

    // CLICK (no movement) unfolds, restoring the pre-collapse height.
    pressOn(fr, QPoint(150, 12));
    releaseOn(fr, QPoint(150, 12));
    QVERIFY(!fr->isCollapsed());
    QCOMPARE(fr->height(), 200);
}

// The Models / Observed Objects / Detected Objects windows are BODYLESS
// and their content is NOT CollapsibleContent — the view hides whole on
// collapse and paints its own header, which went with it. The strip was
// hidden as well, leaving an empty frame with no obvious way to manage or
// move it. The folded bodyless band must show the real strip chrome:
// title, the "–" unfold button and the "×" close.
void TestWorkspace::collapsedBodylessKeepsChrome()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    auto* strip = fr->findChild<QWidget*>(QStringLiteral("wsStrip"));
    auto* collapse = fr->findChild<QPushButton*>(QStringLiteral("wsBtnCollapse"));
    auto* close = fr->findChild<QPushButton*>(QStringLiteral("wsBtnClose"));
    QVERIFY(strip && collapse && close);

    fr->setBodyless(true);            // the expanded body is the chrome
    QVERIFY(strip->isHidden());
    QVERIFY(collapse->isHidden());
    QVERIFY(close->isHidden());

    fr->setCollapsed(true);           // the folded band IS the window
    QCOMPARE(fr->height(), 26);
    QVERIFY(!strip->isHidden());      // the title row is back
    QVERIFY(!collapse->isHidden());   // "–" can unfold
    QVERIFY(!close->isHidden());      // "×" can close

    // The "–" button really toggles the fold back.
    collapse->click();
    QVERIFY(!fr->isCollapsed());
    QVERIFY(strip->isHidden());       // expanded bodyless form again

    // A HEADERED frame (the log console) always keeps the strip: hiding
    // it in the collapsed state was the bodyless-only defect.
    fr->setCollapsed(true);
    fr->setBodyless(false);
    QVERIFY(!strip->isHidden());
    QVERIFY(!collapse->isHidden());
    QVERIFY(!close->isHidden());
}

void TestWorkspace::frozenWindowContentAlive()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("live", QRect(10, 10, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    // The "live" content is the label itself (the factory returns it).
    QLabel* counter = qobject_cast<QLabel*>(fr->contentWidget());
    QVERIFY(counter != nullptr);
    QCOMPARE(counter->objectName(), QStringLiteral("liveCounter"));
    QVERIFY(counter->property("n").toInt() == 0);

    // Global lock freezes GEOMETRY only; the content must keep working.
    ws->setLocked(true);
    QTest::qWait(600);
    QVERIFY(counter->property("n").toInt() >= 3);   // timer fired while frozen

    // And the geometry really is frozen while the content runs.
    ws->moveWindow(id, QPoint(99, 10));
    QCOMPARE(ws->window(id)->pos(), QPoint(10, 10));
}

// ------------------------------------------------------------------ //
// Soft snap engine + frame mouse input
// ------------------------------------------------------------------ //
void TestWorkspace::snapMoveSoft()
{
    SnapEngine::Context ctx;
    ctx.canvas = QRect(0, 0, 1559, 819);
    ctx.others << QRect(300, 100, 200, 150);   // L300 R499 T100 B249
    ctx.gridStep = 0;   // pure sibling-edge case: grid lines off
    // Within the 6 px radius -> aligns to the sibling edge.
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(295, 40, 240, 120)).left(), 300);
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(200, 95, 240, 120)).top(), 100);
    // Outside the radius -> passes through unchanged.
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(280, 40, 240, 120)).left(), 280);
}

void TestWorkspace::snapMoveGrid()
{
    SnapEngine::Context ctx;
    ctx.canvas = QRect(0, 0, 1559, 819);
    // No siblings: grid lines are the targets.
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(31, 10, 240, 120)).left(), 32);
    // Outside the radius: W=245 keeps RIGHT=264 at 8 px from grid 256 and
    // 24 px from 288 -> no edge touches a line, the rect passes through.
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(20, 10, 245, 120)).left(), 20);
}

void TestWorkspace::snapMoveCanvasEdge()
{
    // Canvas is 1560x820 so its RIGHT edge == 1559 (QRect right = w-1).
    SnapEngine::Context ctx;
    ctx.canvas = QRect(0, 0, 1560, 820);
    ctx.gridStep = 0;   // canvas-edge case: grid lines off
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(3, 10, 240, 120)).left(), 0);
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(1319, 10, 240, 120)).right(), 1559);
}

void TestWorkspace::snapResizeOppositeEdge()
{
    SnapEngine::Context ctx;
    ctx.canvas = QRect(0, 0, 1559, 819);
    ctx.others << QRect(300, 100, 200, 150);   // sibling right edge = 499
    // Drag the RIGHT edge: raw R=495 snaps to 499; top-left stays fixed.
    const QRect out = SnapEngine::snapResize(ctx, QRect(200, 50, 296, 120),
                                             Qt::RightEdge);
    QCOMPARE(out.left(), 200);
    QCOMPARE(out.top(), 50);
    QCOMPARE(out.right(), 499);
    QCOMPARE(out.width(), 300);
}

void TestWorkspace::snapResizeCorner()
{
    SnapEngine::Context ctx;
    ctx.canvas = QRect(0, 0, 1559, 819);
    ctx.others << QRect(300, 100, 200, 150);   // sibling R499 / B249
    // Drag the BOTTOM-RIGHT corner: both edges align, the opposite
    // (top-left) corner is preserved.
    const QRect out = SnapEngine::snapResize(ctx, QRect(200, 50, 295, 196),
                                             Qt::BottomEdge | Qt::RightEdge);
    QCOMPARE(out.left(), 200);
    QCOMPARE(out.top(), 50);
    QCOMPARE(out.right(), 499);
    QCOMPARE(out.bottom(), 249);
}

void TestWorkspace::snapNearestWins()
{
    SnapEngine::Context ctx;
    ctx.canvas = QRect(0, 0, 1559, 819);
    ctx.others << QRect(300, 0, 50, 50) << QRect(306, 20, 50, 50);
    // Left=304: dist 4 to 300, dist 2 to 306 -> the nearer target wins.
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(304, 40, 250, 130)).left(), 306);
}

void TestWorkspace::snapSiblingBeatsGrid()
{
    SnapEngine::Context ctx;
    ctx.canvas = QRect(0, 0, 1559, 819);
    ctx.others << QRect(100, 100, 213, 150);   // sibling right edge = 312
    ctx.gridStep = 32;   // a grid line runs through x=320

    // Left=317: sibling edge 312 is 5 px away (at the radius limit); the
    // grid line 320 is CLOSER at 3 px. With flat nearest-wins the grid
    // would steal the snap; the sibling-priority cascade must win and
    // flush the window against its neighbor.
    const int left = SnapEngine::snapMove(ctx, QRect(317, 40, 240, 120)).left();
    QCOMPARE(left, 312);

    // A plain flush within the 5 px magnet (no grid interference): a
    // window 4 px from the sibling edge snaps flush to it.
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(316, 40, 240, 120)).left(), 312);

    // Beyond the magnet on BOTH edges (sibling 312 is 12 px off, the
    // nearest grid line 320 is 19 px off): nothing is within 5 px, so the
    // left edge passes through unchanged.
    QCOMPARE(SnapEngine::snapMove(ctx, QRect(300, 40, 40, 40)).left(), 300);
}

void TestWorkspace::lockedNoDrag()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    ws->setLocked(true);   // global freeze: strip press must NOT start a drag
    pressOn(fr, QPoint(150, 5));
    moveOn(fr, QPoint(190, 45));
    releaseOn(fr, QPoint(190, 45));
    QCOMPARE(fr->pos(), QPoint(100, 100));
}

void TestWorkspace::lockMidDragStopsMove()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    pressOn(fr, QPoint(150, 5));      // strip: start moving
    moveOn(fr, QPoint(185, 40));      // delta (35,35) -> TL (135,135)
    QCOMPARE(fr->pos(), QPoint(135, 135));

    ws->setLocked(true);             // freeze MID-drag: the drag goes dead
    moveOn(fr, QPoint(220, 170));
    QCOMPARE(fr->pos(), QPoint(135, 135));

    ws->setLocked(false);            // unfreeze: the held drag continues
    moveOn(fr, QPoint(220, 170));
    QCOMPARE(fr->pos(), QPoint(170, 265));
    releaseOn(fr, QPoint(220, 170));
}

void TestWorkspace::bodylessFrameBodyDrag()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    // HEADERED frame: a press in the body is NOT a drag handle —
    // only the 26 px strip moves the window.
    pressOn(fr, QPoint(150, 100));
    moveOn(fr, QPoint(185, 135));
    releaseOn(fr, QPoint(185, 135));
    QCOMPARE(fr->pos(), QPoint(100, 100));

    // BODYLESS frame (video): the strip is hidden
    // and the whole body is the press-and-hold drag zone; the content
    // goes mouse-transparent so the frame owns the drag.
    fr->setBodyless(true);
    QVERIFY(fr->isBodyless());
    QVERIFY(fr->contentWidget()->testAttribute(Qt::WA_TransparentForMouseEvents));
    pressOn(fr, QPoint(150, 100));   // body: start the drag
    moveOn(fr, QPoint(185, 135));    // delta (35,35) -> TL (135,135)
    QCOMPARE(fr->pos(), QPoint(135, 135));
    releaseOn(fr, QPoint(185, 135));
}

// The bottom control band of a video (bodyless) window: a 24 px
// VideoToolbar in the frame's vertical layout BELOW the content, inside
// the 2 px bodyless inset. The image area (content) shrinks by exactly
// kTBH and the 1-2 px perimeter ring in pixels 0..1 is untouched.
void TestWorkspace::videoToolbarGeometry()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    // HEADERED frame: the band is hidden (video frames only).
    QVERIFY(fr->videoToolbar()->isHidden());

    // BODYLESS frame: CHROME-INNER — layout margins are 0
    // (content full-bleeds), so the band spans the FULL frame width at
    // the bottom row: x=0, width = frame width, bottom row pinned at
    // height-1. The 1-2 px ring overlay paints OVER the outermost
    // pixels on top of everything (it is a raised child widget, not a
    // layout inset — the old 2..w-3 content rule is gone).
    fr->setBodyless(true);
    QVERIFY(!fr->videoToolbar()->isHidden());
    // The frame is never shown in the test, so the layout's geometry
    // cache (g_w) is not refreshed by a resize event. Refresh it and
    // force activation before reading the band's geometry (otherwise it
    // still sits at its (0,0) default).
    fr->layout()->setGeometry(fr->rect());
    fr->layout()->activate();
    const evision::VideoToolbar* tb = fr->videoToolbar();
    const QRect g = tb->geometry();
    QCOMPARE(g.height(), evision::VideoToolbar::kTBH);
    QCOMPARE(g.x(), 0);
    QCOMPARE(g.width(), fr->width());
    QCOMPARE(g.bottom(), fr->height() - 1);

    // The content now stops right above the band (spacing 0): the
    // image is NOT overlapped by the toolbar — the band's top row is
    // the row AFTER the content's bottom row.
    QCOMPARE(fr->contentWidget()->geometry().bottom() + 1,
             tb->geometry().top());

    // Resizing the frame keeps the band glued to the FULL-WIDTH bottom
    // edge (resizeWindow clamps to the canvas, a direct fr->resize()
    // would fight the workspace's geometry ownership).
    ws->resizeWindow(id, QSize(400, 260));
    // Same stale-cache trap as above: refresh the layout's cached
    // geometry, then activate.
    fr->layout()->setGeometry(fr->rect());
    fr->layout()->activate();
    const QRect g2 = fr->videoToolbar()->geometry();
    QCOMPARE(g2.bottom(), fr->height() - 1);
    QCOMPARE(g2.width(), fr->width());
}

// Desk-state rule: the band is ALWAYS visible; the stream controls are
// DISABLED in the CONFIG/unfrozen desk and enabled on the WORKING/frozen
// desk — the host gates them via setStreamControlsEnabled, exactly like
// the sub-window strip buttons.
void TestWorkspace::videoToolbarDeskState()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    evision::VideoToolbar* tb = fr->videoToolbar();
    QVERIFY(tb);

    // A plain VideoToolbar starts with its controls enabled (the band
    // works out of the box); the host then gates them with the desk.
    tb->setStreamControlsEnabled(false);   // CONFIG desk
    QCOMPARE(tb->isEnabled(), true);       // the band stays interactive
    tb->setStreamControlsEnabled(true);    // WORKING desk
    // (The individual button enabled-state is host-observable; the band
    // itself must never be disabled — that is the invariant tested here.)
}

// Band cursor: the band is a control surface that owns the plain ARROW;
// the reticle (WORKING) / hand (CONFIG) body cursor is pinned on the
// frame and stays on the video AREA only.
void TestWorkspace::videoToolbarCursor()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    // A real video content widget (library classes only, no demo code):
    // the toolbar invariants do not depend on the frame's source type.
    f.reg->registerType("video", "Video", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        auto* vv = new evision::VideoView(w);
        vv->setSource(std::make_shared<StaticTestSource>());
        return vv;
    });
    const QString id = ws->createWindow("video", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    evision::VideoToolbar* tb = fr->videoToolbar();
    QVERIFY(tb);

    // The band owns the plain ARROW ...
    QCOMPARE(tb->cursor().shape(), Qt::ArrowCursor);
    // ... and every control on it sets no cursor of its own (Qt 6.10's
    // "unset" state is the default-constructed QCursor — the same check
    // WorkspaceWindow::hoverCursor uses), so they inherit the band's
    // arrow: the frame's reticle / hand body cursor never reaches the
    // control surface.
    const auto kids = tb->findChildren<QWidget*>();
    QVERIFY(!kids.isEmpty());
    for (QWidget* k : kids)
        QCOMPARE(k->cursor(), QCursor());

    // The video content sets no cursor either: the reticle / hand is
    // pinned on the frame (setPointerCursor / setBodyCursor, the host's
    // job) and applies to the video AREA only.
    auto* vv = qobject_cast<evision::VideoView*>(fr->contentWidget());
    QVERIFY(vv);
    QCOMPARE(vv->cursor(), QCursor());
}

// The reticle is a SELECTOR, not a decoration. The frame only mirrors
// the host's pointer cursor on the frozen video body, so the policy
// lives in the host: the demo installs the reticle only when selective
// mode is ON and the model is running; every other state installs the
// plain arrow. This test pins the mechanism underneath.
void TestWorkspace::videoSelectiveCursorPolicy()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 320, 240));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    const QPoint body(160, 100);
    QVERIFY(!fr->isChromePoint(body));

    // Host cursors: pointer = the reticle stand-in, body = the desk hand.
    fr->setPointerCursor(QCursor(Qt::CrossCursor));
    fr->setBodyCursor(QCursor(Qt::OpenHandCursor));

    // WORKING (frozen desk): selective mode ON + classifier running.
    ws->setLocked(true);
    QCOMPARE(fr->chromeCursorAt(body).shape(), Qt::CrossCursor);

    // Selective OFF or the model stopped: the host swaps the pointer
    // cursor to the arrow, so the frozen body shows the arrow — there
    // is no picker and the reticle must not suggest one.
    fr->setPointerCursor(QCursor(Qt::ArrowCursor));
    QCOMPARE(fr->chromeCursorAt(body).shape(), Qt::ArrowCursor);
    QMouseEvent move(QEvent::MouseMove, QPointF(body), QPointF(body),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(fr, &move);
    QCOMPARE(fr->cursor().shape(), Qt::ArrowCursor);

    // CONFIG (unfrozen desk): nothing is pickable — the body hand, no
    // matter what the pointer cursor holds.
    fr->setPointerCursor(QCursor(Qt::CrossCursor));
    ws->setLocked(false);
    QCOMPARE(fr->chromeCursorAt(body).shape(), Qt::OpenHandCursor);
}

void TestWorkspace::videoAimInvertedCross()
{
    VideoView vv;
    vv.setHudOn(false);
    vv.setTrailsOn(false);
    const QRgb bg = qRgb(80, 120, 200);
    const QRgb inv = qRgb(255 - 80, 255 - 120, 255 - 200);
    QImage src(320, 240, QImage::Format_RGB32);
    src.fill(bg);
    Frame f;
    f.image = src;
    f.valid = true;
    f.sequence = 1;
    vv.present(f);
    vv.resize(320, 240);   // view == source: 1:1, no zoom/letterbox

    // Off by default: not a single pixel differs from the picture.
    QVERIFY(!vv.aimCursor());
    QImage plain = vv.grab().toImage();
    QCOMPARE(plain.pixel(160, 120), bg);
    QCOMPARE(plain.pixel(165, 120), bg);

    // ON + pointer at (160,120): the SAME 32 px cross as before, but each
    // hairline pixel is the inversion of the picture under it (white pen
    // in Difference mode) — no white/black dashes, no halo.
    vv.setAimCursor(true);
    QVERIFY(vv.aimCursor());
    vv.setAimPosition(QPoint(160, 120));
    QImage aim = vv.grab().toImage();
    QCOMPARE(aim.pixel(165, 120), inv);   // horizontal arm
    QCOMPARE(aim.pixel(160, 125), inv);   // vertical arm
    QCOMPARE(aim.pixel(160 + 16, 120), inv);   // old extent kept: ±16
    QCOMPARE(aim.pixel(160 + 17, 120), bg);    // one pixel past the tip
    QCOMPARE(aim.pixel(161, 121), bg);    // beside the hairline: untouched

    // (-1,-1) is the hidden state (leave / CONFIG desk).
    vv.setAimPosition(QPoint(-1, -1));
    QImage off = vv.grab().toImage();
    QCOMPARE(off.pixel(165, 120), bg);
    QCOMPARE(off.pixel(160, 125), bg);
}

// End of a video FILE: the source is parked at 0/Stopped, so the band
// must mirror the transport — PLAY triangle, checked — WITHOUT emitting
// streamToggled (that signal means "the user asked for a pause", and the
// source is already stopped).
void TestWorkspace::videoToolbarStreamReady()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    evision::VideoToolbar* tb = fr->videoToolbar();
    QVERIFY(tb);

    // The [pause] button is the FIRST control the band creates.
    const auto buttons = tb->findChildren<QPushButton*>();
    QVERIFY(!buttons.isEmpty());
    QPushButton* pause = buttons.first();
    QVERIFY(pause->isCheckable());
    QSignalSpy toggled(tb, &evision::VideoToolbar::streamToggled);

    // Running: PAUSE bars, unchecked.
    tb->setStreamRunning(true);
    QCOMPARE(pause->isChecked(), false);
    QVERIFY(!pause->icon().isNull());
    QCOMPARE(toggled.count(), 0);

    // Parked at the end / stopped: PLAY triangle, checked — silently.
    tb->setStreamRunning(false);
    QCOMPARE(pause->isChecked(), true);
    QVERIFY(!pause->icon().isNull());
    QCOMPARE(toggled.count(), 0);

    // The next real click resumes: checked -> unchecked emits resume.
    QTest::mouseClick(pause, Qt::LeftButton);
    QCOMPARE(toggled.count(), 1);
    QCOMPARE(toggled.first().first().toBool(), false);   // paused=false
}

// ⊞ snapshot: the saved file is the visible part of the picture at
// 1 source pixel per saved pixel: never a screen grab (which downsamples
// to the window) and never an upscaled window's size.
void TestWorkspace::videoSnapshotNativeDensity()
{
    VideoView vv;
    vv.setHudOn(false);   // HUD pills would paint over the sampled pixels

    QImage src(640, 360, QImage::Format_RGB32);
    src.fill(QColor(10, 20, 30));
    for (int y = 0; y < src.height(); ++y)
        for (int x = 0; x < 160; ++x)
            src.setPixel(x, y, qRgb(200, 100, 50));

    Frame f;
    f.image = src;
    f.valid = true;
    f.sequence = 1;
    vv.present(f);

    // Window SMALLER than the picture: 320x180 fit inside 320x200. The
    // saved image must be the full 640x360 picture, not the 320x180 the
    // screen shows (that would be a screen grab).
    vv.resize(320, 200);
    QImage snap = vv.snapshotImage();
    QCOMPARE(snap.size(), QSize(640, 360));
    // 1:1 pixels: the left band and the right background survive intact
    // (a resample through 0.5x would blend them).
    QCOMPARE(snap.pixel(60, 80), qRgb(200, 100, 50));
    QCOMPARE(snap.pixel(600, 80), qRgb(10, 20, 30));

    // Window LARGER than the picture: no invented pixels — still 640x360.
    vv.resize(1280, 800);
    snap = vv.snapshotImage();
    QCOMPARE(snap.size(), QSize(640, 360));

    // Zoom 2x on the small window shows a 320x200 crop at 1:1, so the
    // file is exactly that native crop.
    vv.setZoom(2.0);
    snap = vv.snapshotImage();
    QCOMPARE(snap.size(), QSize(320, 200));

    // Odd-sized window: the integer-fitted target truncates a fraction of
    // a pixel, so the mapper scales per axis (the board saved 960x539 for
    // a 960x540 picture under one shared ratio).
    vv.setZoom(1.0);
    vv.resize(719, 460);
    snap = vv.snapshotImage();
    QCOMPARE(snap.size(), QSize(640, 360));

    // Nothing on screen -> null; the demo reports the failure instead of
    // writing an empty file.
    VideoView empty;
    QVERIFY(empty.snapshotImage().isNull());
}

// Click-to-target hit test. The point must land on
// the box WHERE IT IS DRAWN: zoom and letterbox are part of the mapping
// (fittedRect — the same transform paintContent uses), so the tests pick
// points whose verdict changes when the transform is ignored.
void TestWorkspace::videoObjectHitZoomAndLetterbox()
{
    VideoView vv;
    vv.setHudOn(false);
    QImage src(640, 360, QImage::Format_RGB32);
    src.fill(QColor(10, 20, 30));
    Frame f;
    f.image = src;
    f.valid = true;
    f.sequence = 1;
    vv.present(f);

    TrackedObject o;
    o.objectId = 7;
    o.box = QRectF(100, 100, 80, 60);   // source pixels
    vv.setDetectionOverlay({o}, 1, evision::monoMsNow());

    // Zoom 1, view == source: the box is at its source coordinates.
    vv.resize(640, 360);
    QCOMPARE(vv.objectAt(QPoint(140, 130)), 7);    // inside
    QCOMPARE(vv.objectAt(QPoint(10, 10)), -1);     // empty picture
    QCOMPARE(vv.objectAt(QPoint(300, 300)), -1);

    // Zoom 2: the picture is 1280x720, centred in the 640x360 view, so
    // the box moves to view x -120..40, y 20..140 — (10, 30) now hits
    // even though it was empty at zoom 1.
    vv.setZoom(2.0);
    QCOMPARE(vv.objectAt(QPoint(10, 30)), 7);
    QCOMPARE(vv.objectAt(QPoint(300, 300)), -1);

    // Letterbox: an 800x360 view fits 640x360 and centres it at x=80.
    // The padding on both sides is NOT the picture — clicks there are
    // empty even though the view rect contains them.
    vv.setZoom(1.0);
    vv.resize(800, 360);
    QCOMPARE(vv.objectAt(QPoint(10, 10)), -1);     // left padding
    QCOMPARE(vv.objectAt(QPoint(790, 100)), -1);   // right padding
    QCOMPARE(vv.objectAt(QPoint(200, 120)), 7);    // box: 180..260 x 100..160
}

void TestWorkspace::videoObjectOverlapPicksSmallest()
{
    VideoView vv;
    vv.setHudOn(false);
    QImage src(640, 360, QImage::Format_RGB32);
    src.fill(QColor(10, 20, 30));
    Frame f;
    f.image = src;
    f.valid = true;
    f.sequence = 1;
    vv.present(f);
    vv.resize(640, 360);

    TrackedObject big;     // the person
    big.objectId = 3;
    big.box = QRectF(0, 0, 400, 300);
    TrackedObject small;   // the bag inside the person
    small.objectId = 9;
    small.box = QRectF(100, 100, 100, 80);
    vv.setDetectionOverlay({big, small}, 1, evision::monoMsNow());

    // Overlap: the smallest containing box is the innermost object.
    QCOMPARE(vv.objectAt(QPoint(120, 120)), 9);
    QCOMPARE(vv.objectAt(QPoint(150, 150)), 9);
    // Big box only.
    QCOMPARE(vv.objectAt(QPoint(50, 50)), 3);
    QCOMPARE(vv.objectAt(QPoint(350, 290)), 3);

    // An untracked detection (objectId 0) can never be the target: the
    // id could not name one row in Detected Objects.
    TrackedObject untracked;
    untracked.objectId = 0;
    untracked.box = QRectF(500, 10, 100, 100);
    vv.setDetectionOverlay({untracked}, 2, evision::monoMsNow());
    QCOMPARE(vv.objectAt(QPoint(550, 50)), -1);
}

// Selective boxes: the picture must stop drowning in boxes. Every
// detection stays in memory and clickable (objectAt), but
// only the chosen Target is painted; with no Target the picture is
// clean. Every stroke — the Target included — is ONE pixel wide.
void TestWorkspace::videoSelectiveBoxesPaint()
{
    VideoView vv;
    vv.setHudOn(false);       // HUD pills would overpaint the sampled rows
    vv.setTrailsOn(false);    // trails are a separate layer
    QImage src(640, 360, QImage::Format_RGB32);
    src.fill(Qt::black);
    Frame f;
    f.image = src;
    f.valid = true;
    f.sequence = 1;
    vv.present(f);
    vv.resize(640, 360);      // view == source: 1:1, no zoom/letterbox

    TrackedObject a;
    a.objectId = 5;
    a.box = QRectF(100, 100, 80, 60);
    a.label = QStringLiteral("Person");
    TrackedObject b;
    b.objectId = 6;
    b.box = QRectF(300, 100, 80, 60);
    b.label = QStringLiteral("Person");
    vv.setDetectionOverlay({a, b}, 1, evision::monoMsNow());

    const QColor accent(Theme::Accent);
    const QColor person(Theme::Person);
    auto count = [](const QImage& img, const QColor& c) {
        const QRgb want = c.rgb();
        int n = 0;
        for (int y = 0; y < img.height(); ++y)
            for (int x = 0; x < img.width(); ++x)
                if (img.pixel(x, y) == want)
                    ++n;
        return n;
    };

    // Default: the mode is OFF, every detection is painted blue (no
    // Target chosen yet, so nothing is green).
    QVERIFY(!vv.selectiveBoxes());
    QImage snap = vv.snapshotImage();
    QVERIFY(count(snap, accent) > 0);
    QCOMPARE(count(snap, person), 0);

    // Mode ON without a Target: both boxes disappear from the picture,
    // yet the hit test still finds them — keeping the detections in
    // memory is the whole point.
    vv.setSelectiveBoxes(true);
    snap = vv.snapshotImage();
    QCOMPARE(count(snap, accent), 0);
    QCOMPARE(count(snap, person), 0);
    QCOMPARE(vv.objectAt(QPoint(140, 130)), 5);
    QCOMPARE(vv.objectAt(QPoint(340, 130)), 6);

    // The chosen Target comes back GREEN and alone; the other detection
    // stays invisible but selectable.
    vv.setTargetTrackId(5);
    snap = vv.snapshotImage();
    QVERIFY(count(snap, person) > 0);
    QCOMPARE(count(snap, accent), 0);
    QCOMPARE(vv.objectAt(QPoint(340, 130)), 6);

    // One-pixel edges: across the box's mid row exactly two coloured
    // columns — left and right edges — and the pixels right
    // inside/outside them stay background. A 2 px pen would paint four.
    const QRgb green = person.rgb();
    QVector<int> cols;
    for (int x = 95; x <= 185; ++x)
        if (snap.pixel(x, 130) == green)
            cols.append(x);
    QCOMPARE(cols.size(), 2);
    QCOMPARE(snap.pixel(cols[0] + 1, 130), qRgb(0, 0, 0));
    QCOMPARE(snap.pixel(cols[1] - 1, 130), qRgb(0, 0, 0));
}

// The Target is identity-first. With selective boxes on, exactly
// one box is painted green. It must stay green when the tracker re-numbers
// the same person (the replay loop boundary) and must not jump to another
// person; while the person carries no Object ID yet, the pick-time track
// id is the fallback.
void TestWorkspace::videoTargetFollowsReIdIdentity()
{
    VideoView vv;
    vv.setHudOn(false);
    vv.setTrailsOn(false);
    vv.setSelectiveBoxes(true);
    QImage src(640, 360, QImage::Format_RGB32);
    src.fill(Qt::black);
    Frame f;
    f.image = src;
    f.valid = true;
    f.sequence = 1;
    vv.present(f);
    vv.resize(640, 360);      // view == source: 1:1

    const QRgb green = QColor(Theme::Person).rgb();
    auto greenCols = [green](const QImage& img, int y, int x0, int x1) {
        QVector<int> cols;
        for (int x = x0; x <= x1; ++x)
            if (img.pixel(x, y) == green)
                cols.append(x);
        return cols;
    };

    // Frame 1: the person is tracked as #5 and already has Object ID 12;
    // the other detection (#6) has no identity yet.
    TrackedObject a;
    a.objectId = 5;
    a.reIdObjectId = 12;
    a.box = QRectF(100, 100, 80, 60);
    a.label = QStringLiteral("Person");
    TrackedObject b;
    b.objectId = 6;
    b.box = QRectF(300, 100, 80, 60);
    b.label = QStringLiteral("Person");
    vv.setDetectionOverlay({a, b}, 1, evision::monoMsNow());
    vv.setTargetIdentity(12, 5);

    QImage snap = vv.snapshotImage();
    QVERIFY(!greenCols(snap, 130, 95, 185).isEmpty());    // box at x 100
    QVERIFY(greenCols(snap, 130, 295, 385).isEmpty());    // other one blue

    // Loop boundary: the tracker numbers the same person #74, the ReID
    // Object ID stays 12 and the box changed place. The Target follows
    // the identity, not the dead track id.
    TrackedObject a2;
    a2.objectId = 74;
    a2.reIdObjectId = 12;
    a2.box = QRectF(300, 100, 80, 60);
    a2.label = QStringLiteral("Person");
    TrackedObject b2;
    b2.objectId = 75;
    b2.box = QRectF(100, 100, 80, 60);
    b2.label = QStringLiteral("Person");
    vv.setDetectionOverlay({a2, b2}, 2, evision::monoMsNow());
    snap = vv.snapshotImage();
    QVERIFY(greenCols(snap, 130, 295, 385).size() > 0);   // same person
    QVERIFY(greenCols(snap, 130, 95, 185).isEmpty());     // other one blue

    // A frame where the person's Object ID is still unassigned: the
    // pick-time track id keeps the Target on the box (no flicker).
    TrackedObject a3;
    a3.objectId = 5;
    a3.box = QRectF(100, 100, 80, 60);
    a3.label = QStringLiteral("Person");
    TrackedObject b3;
    b3.objectId = 75;
    b3.box = QRectF(300, 100, 80, 60);
    b3.label = QStringLiteral("Person");
    vv.setDetectionOverlay({a3, b3}, 3, evision::monoMsNow());
    snap = vv.snapshotImage();
    QVERIFY(greenCols(snap, 130, 95, 185).size() > 0);
    QVERIFY(greenCols(snap, 130, 295, 385).isEmpty());
}

// The Detected Objects table re-applies the same identity-first
// rule each frame: the marked row follows its Object ID to a new track
// id, survives a gap where the person is absent, and a target picked
// before the identity existed dies with its track (old behaviour).
void TestWorkspace::detectionsTargetFollowsReIdIdentity()
{
    DetectionsView dv;
    auto row = [](int id, int objectId) {
        DetectionsView::Row r;
        r.id = id;
        r.objectId = objectId;
        r.className = QStringLiteral("Person");
        r.confidence = 0.9;
        return r;
    };

    dv.setDetections({row(5, 12), row(6, 0)});
    dv.setTarget(12, 5);
    QVERIFY(dv.rows()[0].target);
    QVERIFY(!dv.rows()[1].target);

    // Track id changes, identity does not: the target follows it.
    dv.setDetections({row(74, 12), row(75, 0)});
    QVERIFY(dv.rows()[0].target);
    QVERIFY(!dv.rows()[1].target);

    // The person is missing from this frame: the identity target must
    // NOT be dropped — it comes back with the next sighting.
    dv.setDetections({row(75, 0)});
    QCOMPARE(dv.targetObjectId(), 12);
    dv.setDetections({row(80, 12)});
    QVERIFY(dv.rows()[0].target);

    // Track-only target (picked before ReID assigned an identity) keeps
    // the old contract: it dies with its track id.
    DetectionsView dv2;
    dv2.setDetections({row(5, 0), row(6, 0)});
    dv2.setTarget(0, 5);
    QVERIFY(dv2.rows()[0].target);
    dv2.setDetections({row(7, 0), row(8, 0)});
    QCOMPARE(dv2.targetId(), -1);
    QVERIFY(!dv2.rows()[0].target);
}

// The frame's click channel: a plain body click reports bodyClicked and
// does NOT move the window; a real drag keeps moving it and reports
// nothing; a FROZEN frame (no drag at all) reports the click too.
void TestWorkspace::videoBodyClickVsDrag()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("video", "Video", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        auto* vv = new evision::VideoView(w);
        QImage img(640, 360, QImage::Format_RGB32);
        img.fill(QColor(20, 20, 20));
        Frame fr;
        fr.image = img;
        fr.valid = true;
        fr.sequence = 1;
        vv->present(fr);
        return vv;
    });
    const QString id = ws->createWindow("video", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    // The frame is never shown in the test: refresh the layout's cached
    // geometry (the same stale-cache trap as videoToolbarGeometry), so
    // mapFrom() below sees the real content geometry.
    fr->layout()->setGeometry(fr->rect());
    fr->layout()->activate();
    auto* vv = qobject_cast<evision::VideoView*>(fr->contentWidget());
    QVERIFY(vv);
    // One box covering the whole picture: any body point maps onto it.
    TrackedObject o;
    o.objectId = 5;
    o.box = QRectF(0, 0, 640, 360);
    vv->setDetectionOverlay({o}, 1, evision::monoMsNow());

    QSignalSpy clicks(fr, &evision::WorkspaceWindow::bodyClicked);
    const QPoint start = fr->pos();

    // CLICK (release within the drag distance): reported, no move.
    pressOn(fr, QPoint(150, 80));
    releaseOn(fr, QPoint(150, 80));
    QCOMPARE(clicks.count(), 1);
    QCOMPARE(clicks.first().at(0).toPoint(), QPoint(150, 80));
    QCOMPARE(fr->pos(), start);
    // The reported point maps into the box: the host's hit test.
    QCOMPARE(vv->objectAt(vv->mapFrom(fr, clicks.first().at(0).toPoint())), 5);

    // DRAG: the window moves (snap may trim a few px) and no click fires.
    pressOn(fr, QPoint(150, 80));
    moveOn(fr, QPoint(200, 130));
    releaseOn(fr, QPoint(200, 130));
    QCOMPARE(clicks.count(), 1);
    QVERIFY(qAbs(fr->pos().x() - (start.x() + 50)) <= 6);
    QVERIFY(qAbs(fr->pos().y() - (start.y() + 50)) <= 6);
    QVERIFY(fr->pos() != start);

    // FROZEN desk: geometry is fixed, the body click still works.
    ws->setLocked(true);
    const QPoint frozenPos = fr->pos();
    pressOn(fr, QPoint(150, 80));
    releaseOn(fr, QPoint(150, 80));
    QCOMPARE(clicks.count(), 2);
    QCOMPARE(fr->pos(), frozenPos);
}

void TestWorkspace::videoBusPublishesZeroCopy()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto writeStill = [&dir](const QString& name, const QColor& fill) {
        QImage img(320, 180, QImage::Format_RGB32);
        img.fill(fill);
        const QString path = dir.filePath(name);
        return img.save(path) ? path : QString();
    };
    const QString pathA = writeStill(QStringLiteral("a.png"), QColor(200, 60, 20));
    const QString pathB = writeStill(QStringLiteral("b.png"), QColor(20, 60, 200));
    QVERIFY(!pathA.isEmpty());
    QVERIFY(!pathB.isEmpty());

    // Independent consumer that keeps every published bus frame.
    struct Capture : core::IFrameSink {
        std::mutex m;
        std::vector<std::shared_ptr<const core::Frame>> frames;
        void onFrame(std::shared_ptr<const core::Frame> f) override
        {
            std::lock_guard<std::mutex> lock(m);
            frames.push_back(std::move(f));
        }
        std::shared_ptr<const core::Frame> latest()
        {
            std::lock_guard<std::mutex> lock(m);
            return frames.empty() ? nullptr : frames.back();
        }
        bool empty()
        {
            std::lock_guard<std::mutex> lock(m);
            return frames.empty();
        }
    } cap;

    auto bridge = std::make_shared<FrameBusBridge>();
    VideoView view;
    view.resize(320, 180);
    bridge->addView(&view);

    auto source = std::make_shared<ImageFileFrameSource>();
    QVERIFY(source->open(pathA));
    bridge->setSource(source);
    const core::SubscriptionId sub = bridge->bus().subscribe(&cap);

    // A couple of synthetic 30 fps ticks of the SAME still.
    QTRY_VERIFY_WITH_TIMEOUT(!cap.empty(), 3000);
    const auto first = cap.latest();
    QVERIFY(first != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(cap.frames.size() >= 2, 3000);
    const auto second = cap.latest();
    QVERIFY(second != nullptr);
    QVERIFY(second->sequenceNumber != first->sequenceNumber);  // a new tick
    // Zero-copy: the same QImage pixels travel by reference, no memcpy.
    QVERIFY(first->cpuData() != nullptr);
    QVERIFY(second->cpuData() == first->cpuData());
    QVERIFY(second->cpuSize() == std::size_t(320 * 180 * 4));
    // One content serial: consumers can skip re-analysis on identical pixels.
    QVERIFY(first->contentSerial != 0);
    QVERIFY(second->contentSerial == first->contentSerial);

    // Replace the picture: a NEW image bumps the content serial.
    QVERIFY(source->open(pathB));
    QTRY_VERIFY_WITH_TIMEOUT(
        cap.latest() && cap.latest()->contentSerial != first->contentSerial,
        3000);
    const auto after = cap.latest();
    QVERIFY(after->cpuData() != first->cpuData());
    QVERIFY(after->cpuSize() == std::size_t(320 * 180 * 4));

    bridge->bus().unsubscribe(sub);
    bridge->removeView(&view);
}

void TestWorkspace::bodylessCloseChipClosesLiveOnly()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;

    // LIVE desk: a press inside the 20x20 chip zone (top-right corner,
    // center = (width()-16, 16)) closes the frame:
    // closeRequested -> ws->closeWindow.
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    const QPoint c1 = fr->closeChipZone().center();
    QVERIFY(fr->closeChipZone().contains(c1));
    pressOn(fr, c1);
    releaseOn(fr, c1);
    QVERIFY(ws->window(id) == nullptr);          // gone from the desk

    // FROZEN desk: the chip is a LIVE-only affordance — the same
    // corner press must NOT close the frame (close is disabled under
    // the global lock; the release path is the single unfreeze button).
    const QString id2 = ws->createWindow("demo", QRect(300, 100, 300, 200));
    WorkspaceWindow* fr2 = frame(ws, id2);
    QVERIFY(fr2);
    fr2->setBodyless(true);
    ws->setLocked(true);
    const QPoint c2 = fr2->closeChipZone().center();
    pressOn(fr2, c2);
    releaseOn(fr2, c2);
    QVERIFY(ws->window(id2) != nullptr);         // still on the desk
}

// Desk-click deselect: a click on the bare main-window background (the
// grid area) clears the active state from the current sub-window, so
// none of them is active.
void TestWorkspace::deskClickClearsActive()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id1 = ws->createWindow("demo", QRect(10, 10, 300, 200));
    const QString id2 = ws->createWindow("demo", QRect(350, 10, 300, 200));
    QCOMPARE(ws->activeWindowId(), id2);
    QVERIFY(frame(ws, id2)->isActive());

    // A left click on the BARE DESK (grid area, between the frames).
    QMouseEvent ev(QEvent::MouseButtonPress, QPointF(900, 400), QPointF(900, 400),
                   Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(ws, &ev);
    QCOMPARE(ws->activeWindowId(), QString());
    QVERIFY(!frame(ws, id1)->isActive());
    QVERIFY(!frame(ws, id2)->isActive());

    // Raising a frame restores the highlight (one active at a time).
    ws->raiseWindow(id1);
    QCOMPARE(ws->activeWindowId(), id1);
    QVERIFY(frame(ws, id1)->isActive());
    QVERIFY(!frame(ws, id2)->isActive());
}

// The active highlight ring vanished from a sub-window in live mode. The
// ring's DRAWING was already full-perimeter; the bug: an unaccepted
// frame press walked up to the Workspace, whose bare-desk handler
// clearActive()d on EVERY sub-window click — so m_active never survived
// a click in live mode.
void TestWorkspace::framePressConsumed()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    QMouseEvent ev(QEvent::MouseButtonPress, QPointF(150, 5), QPointF(150, 5),
                   Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(fr, &ev);
    // CONSUMED by the frame -> in production it can no longer bubble to
    // the desk handler -> the active highlight (and its bright ring)
    // survives the click.
    QVERIFY(ev.isAccepted());
    QCOMPARE(ws->activeWindowId(), id);
    releaseOn(fr, QPoint(150, 5));
}

// The cursor in the working field changed unexpectedly, and the window
// could not grow in height. The strip child is always mouse-transparent;
// the content child is transparent on the LIVE desk (the frame owns the
// body: 8-zone resize rings + deterministic cursor) and OPAQUE on the
// FROZEN desk (the working surface).
void TestWorkspace::liveContentMouseModel()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    QWidget* strip = fr->findChild<QWidget*>(QStringLiteral("wsStrip"));
    QVERIFY(strip != nullptr);
    QVERIFY(strip->testAttribute(Qt::WA_TransparentForMouseEvents));

    // LIVE desk: content transparent -> the frame owns the body.
    QVERIFY(fr->contentWidget()->testAttribute(Qt::WA_TransparentForMouseEvents));
    // FROZEN desk: content is the working surface -> opaque again.
    ws->setLocked(true);
    QVERIFY(!fr->contentWidget()->testAttribute(Qt::WA_TransparentForMouseEvents));
    ws->setLocked(false);
    QVERIFY(fr->contentWidget()->testAttribute(Qt::WA_TransparentForMouseEvents));
}

// In the unfrozen desk a window could not grow in height (width and the
// diagonal worked). A press inside the 6 px BOTTOM band grows the window
// downward, the top edge stays put. Delta 30 px: bottom lands on 529,
// >= 15 px away from the 32 px grid lines (512/544) -> no snap, exact
// assertion.
void TestWorkspace::bottomRingResizeGrowsHeight()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(300, 300, 400, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    const int h = fr->height();               // 200
    pressOn(fr, QPoint(200, h - 4));         // bottom band (y > h - 6)
    moveOn(fr, QPoint(200, h - 4 + 30));     // global delta (0, 30)
    QCOMPARE(fr->geometry().top(), 300);     // opposite edge preserved
    QCOMPARE(fr->height(), 230);
    releaseOn(fr, QPoint(200, h + 26));
}

// In the working field the cursor is always the plain arrow (the video
// window has its own logic): a no-button hover in the body interior is
// the PLAIN arrow; the strip band keeps the SizeAll drag affordance
// (live desk).
void TestWorkspace::liveBodyHoverArrowStripSizeAll()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    QMouseEvent body(QEvent::MouseMove, QPointF(150, 100), QPointF(150, 100),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(fr, &body);
    QCOMPARE(fr->cursor().shape(), Qt::ArrowCursor);

    QMouseEvent strip(QEvent::MouseMove, QPointF(150, 10), QPointF(150, 10),
                      Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(fr, &strip);
    QCOMPARE(fr->cursor().shape(), Qt::SizeAllCursor);
}

// In the unfrozen desk the minimize/close buttons were unavailable (the
// move cursor replaced them; the arrow must appear over them, otherwise
// the window cannot be closed during configuration). In the CONFIG desk
// the strip band is a SizeAll drag affordance EXCEPT over the min/close
// buttons, where it is the plain ARROW.
void TestWorkspace::headeredButtonsArrowInConfig()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    // Force the strip's button layout so their geometry (and thus
    // stripButtonZone()) is real before we probe the hover.
    fr->show();
    QApplication::processEvents();
    ws->setLocked(false);   // CONFIG desk: buttons enabled

    // The rightmost strip button is the close button (collapse sits
    // just to its left); probe it directly rather than a guessed x.
    QPushButton* rightmost = nullptr;
    int maxX = -1;
    for (QPushButton* b : fr->findChildren<QPushButton*>()) {
        const int x = b->mapTo(fr, b->rect().topLeft()).x();
        if (x > maxX) { maxX = x; rightmost = b; }
    }
    QVERIFY(rightmost);
    const QPoint c = rightmost->mapTo(fr, rightmost->rect().center());

    QMouseEvent over(QEvent::MouseMove, c, c, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(fr, &over);
    QCOMPARE(fr->cursor().shape(), Qt::ArrowCursor);
}

// Hovering the minimize/close buttons shows the arrow, yet the click does
// not reach them: the window neither minimizes nor closes. Root cause:
// the strip is mouse-TRANSPARENT (the frame owns the 26 px band), and
// Qt's hit test skips a mouse-transparent widget AND its entire
// subtree — buttons parented into the strip were unreachable: the
// native press landed on the frame, which only started a strip-drag
// that a click-without-move ends in nothing. The buttons are now
// FRAME children (layoutStripButtons). This test pins both halves:
// the hit test must route a band point to the button itself, and the
// click must perform the collapse/close.
void TestWorkspace::headeredStripButtonsClickableInConfig()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->show();
    QApplication::processEvents();
    ws->setLocked(false);   // CONFIG desk: buttons enabled

    QPushButton* close = fr->findChild<QPushButton*>(QStringLiteral("wsBtnClose"));
    QPushButton* collapse = fr->findChild<QPushButton*>(QStringLiteral("wsBtnCollapse"));
    QVERIFY(close && collapse);
    QVERIFY(close->isEnabled() && collapse->isEnabled());

    // ROUTING: Qt's hit test (the same traversal native clicks use)
    // must return the button for a point over it — not the frame and
    // not the transparent strip.
    QCOMPARE(fr->childAt(close->mapTo(fr, close->rect().center())), close);
    QCOMPARE(fr->childAt(collapse->mapTo(fr, collapse->rect().center())), collapse);

    // COLLAPSE: a click toggles the body.
    QTest::mouseClick(collapse, Qt::LeftButton);
    QVERIFY(fr->isCollapsed());
    QTest::mouseClick(collapse, Qt::LeftButton);
    QVERIFY(!fr->isCollapsed());

    // CLOSE: a click removes the window from the desk.
    QTest::mouseClick(close, Qt::LeftButton);
    QVERIFY(ws->window(id) == nullptr);

    // WORKING desk (frozen): the buttons are disabled by design (layout
    // is locked; the release path is the single global unfreeze), so
    // the same click must NOT close a second window.
    const QString id2 = ws->createWindow("demo", QRect(400, 100, 300, 200));
    WorkspaceWindow* fr2 = frame(ws, id2);
    QVERIFY(fr2);
    ws->setLocked(true);
    if (auto* c2 = fr2->findChild<QPushButton*>(QStringLiteral("wsBtnClose"))) {
        QVERIFY(!c2->isEnabled());
        QTest::mouseClick(c2, Qt::LeftButton);
        QVERIFY(ws->window(id2) != nullptr);   // stays on the desk
    }
}

// Regression: heatColor(1.0) computed seg=4 and read ramp[5],
// an out-of-bounds std::array access. The ramp must clamp at both ends.
void TestWorkspace::themeHeatColorEndpoints()
{
    QCOMPARE(Theme::heatColor(0.0), QColor(QStringLiteral("#1B2A8A")));
    QCOMPARE(Theme::heatColor(1.0), QColor(QStringLiteral("#FF4D4D")));  // no OOB
    QVERIFY(Theme::heatColor(-1.0).isValid());                           // clamped
    QVERIFY(Theme::heatColor(2.0).isValid());                            // clamped
    QVERIFY(Theme::heatColor(0.5).isValid());
}

// Regression: restoring a collapsed frame used setFixedHeight()
// again, so a window that had been collapsed once could never grow
// vertically afterwards. After restore the frame must be resizable.
void TestWorkspace::collapseRestoreStaysResizable()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    fr->setCollapsed(true);
    fr->setCollapsed(false);
    QVERIFY(fr->maximumHeight() > 200);          // fixed height was cleared
    ws->resizeWindow(id, QSize(400, 300));
    QCOMPARE(fr->size(), QSize(400, 300));       // vertical grow works
}

// Regression: VideoView::setSource() replaced the source without
// closing it, leaking camera/file handles. It must close a source it
// owns exclusively, yet leave a source shared by several views open.
void TestWorkspace::videoViewSourceLifetime()
{
    int closes = 0;
    {
        auto src = std::make_shared<CountingSource>();
        src->closeCounter = &closes;             // survives the source
        {
            VideoView view;
            view.setSource(std::move(src));      // sole owner
        }
        QCOMPARE(closes, 1);                     // destroyed -> closed
    }

    auto shared = std::make_shared<CountingSource>();
    CountingSource* sharedRaw = shared.get();
    {
        VideoView a;
        a.setSource(shared);
        {
            VideoView b;
            b.setSource(shared);                 // two views share it
        }
        QCOMPARE(sharedRaw->closeCount, 0);      // b must not close it
    }
    QCOMPARE(sharedRaw->closeCount, 0);          // test still owns it
}

// On a source switch, immediately after Apply, the old picture must be
// blanked and an interactive notice shown. showSwitching() drops the old
// frame and paints its notice; the next valid frame clears both.
void TestWorkspace::videoViewSwitchingOverlay()
{
    VideoView view;
    view.resize(320, 180);

    Frame f;
    f.valid = true;
    f.image = QImage(64, 48, QImage::Format_RGB32);
    f.image.fill(Qt::red);
    f.sequence = 7;
    view.present(f);
    QVERIFY(view.currentFrame().valid);

    view.showSwitching(QStringLiteral("Switching source…"));
    QCOMPARE(view.switchingText(), QStringLiteral("Switching source…"));
    QVERIFY(!view.currentFrame().valid);   // the old picture is GONE

    // The first frame of the new source ends the notice.
    f.sequence = 8;
    view.present(f);
    QVERIFY(view.switchingText().isEmpty());
    QVERIFY(view.currentFrame().valid);

    // Empty text clears the overlay explicitly too.
    view.showSwitching(QStringLiteral("Switching source…"));
    view.showSwitching(QString());
    QVERIFY(view.switchingText().isEmpty());
}

void TestWorkspace::closeWindowForcedUnderLock()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(10, 10, 300, 200));
    ws->setLocked(true);

    // The gated channel stays a no-op on a frozen host window
    // (the ×-chip path — pinned also by lockFreezes).
    ws->closeWindow(id);
    QCOMPARE(ws->windowIds().size(), 1);

    // The main-chrome channel bypasses the lock: the ☰ menu can close a
    // sub-window in the WORKING state.
    ws->closeWindowForced(id);
    QVERIFY(ws->windowIds().isEmpty());
    QVERIFY(ws->window(id) == nullptr);
    QCOMPARE(ws->activeWindowId(), QString());
}

void TestWorkspace::closeWindowForcedUnknownId()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    ws->createWindow("demo", QRect(10, 10, 300, 200));
    ws->closeWindowForced(QStringLiteral("demo#99"));
    QCOMPARE(ws->windowIds().size(), 1);        // unknown id: no-op
}

void TestWorkspace::logViewRowsClearIngress()
{
    LogView lv(QStringLiteral("Events Log"));
    // Unified header: the view paints NO title row of its own — [title]
    // and [–][×] belong to the host frame. Standalone
    // only the Clear extra exists (it rides into the frame's band).
    QVERIFY(!lv.findChild<QLabel*>());

    // Rows straight from the Events Log sketch; appended chronologically,
    // the list must end up newest-first.
    lv.append(LogView::Info, "14:30:55", "Processing resumed");
    lv.append(LogView::Info, "14:31:20", "Camera: Auto exposure");
    lv.append(LogView::Success, "14:31:52", "Person re-identified (similarity: 0.98)");
    lv.append(LogView::Error, "14:32:01", "NPU request timeout");
    QCOMPARE(lv.count(), 4);

    // The entry table: [icon] | Time | Message (the level glyph BETWEEN
    // time and message; the column-name band is HIDDEN — the headers are
    // redundant), newest first, row tints by level.
    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);
    QCOMPARE(table->columnCount(), 3);
    QVERIFY(table->horizontalHeader()->isHidden());
    QCOMPARE(table->rowCount(), 4);
    // Column 0 = the painted level icon (no text, non-null icon).
    QVERIFY(!table->item(0, 0)->icon().isNull());
    QVERIFY(table->item(0, 0)->text().isEmpty());
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("14:32:01"));
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("NPU request timeout"));
    QCOMPARE(table->item(3, 1)->text(), QStringLiteral("14:30:55"));
    QCOMPARE(table->item(3, 2)->text(), QStringLiteral("Processing resumed"));
    // Tints on the TEXT cells: error → Alert red, success → Person
    // green, info → neutral.
    QCOMPARE(table->item(0, 1)->foreground().color(), Theme::Alert);
    QCOMPARE(table->item(1, 1)->foreground().color(), Theme::Person);
    QCOMPARE(table->item(3, 1)->foreground().color(), Theme::Text);

    // The Clear button (sketch: top-right of the panel). Address it by
    // object name — the header row also has a collapse "–" button
    // (created first), so a bare findChild would grab the collapse.
    auto* clearBtn = lv.findChild<QPushButton*>(QStringLiteral("evisionLogClear"));
    QVERIFY(clearBtn);
    // Contract: the framework only ASKS (clearRequested); the save prompt
    // + the
    // actual clear() are the HOST's policy (the demo wires them).
    // Standalone: the click must fire the signal; the host clears.
    QSignalSpy clearSpy(&lv, &LogView::clearRequested);
    clearBtn->click();
    QCOMPARE(clearSpy.count(), 1);
    lv.clear();                     // host policy
    QCOMPARE(lv.count(), 0);

    // THREAD-SAFE INGRESS: a producer on ANY thread emits logReceived()
    // and the row lands through postLog()'s coalescer — one insert per
    // GUI frame, never inline (a producer is never blocked by the
    // insert). The row appears on the next event-loop turn.
    lv.logReceived(int(LogView::Success), "14:31:52", "Person re-identified (similarity: 0.98)");
    QCOMPARE(lv.count(), 0);
    QTRY_COMPARE(lv.count(), 1);
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("14:31:52"));
    QCOMPARE(table->item(0, 2)->text(),
             QStringLiteral("Person re-identified (similarity: 0.98)"));
    QCOMPARE(table->item(0, 1)->foreground().color(), Theme::Person);
}

void TestWorkspace::logClearButtonReachableBodyless()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("log", "Log", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new LogView(QStringLiteral("Info Log"), w);
    });
    const QString id = ws->createWindow("log", QRect(60, 60, 400, 300));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    // UNIFIED HEADER: the console is a HEADERED
    // window — no bodyless flags; Clear rides in the frame's 26 px band.
    // The demo wires the console exactly like this — an EXPLICIT opaque
    // content (the LIVE-desk default hides the whole subtree from Qt's
    // hit-test).
    fr->setContentMouseTransparent(false);
    auto* lv = qobject_cast<LogView*>(fr->contentWidget());
    QVERIFY(lv);
    lv->append(LogView::Info, "14:30:55", "Processing resumed");
    // The CLEAR button lives in the frame's band now: the view's extras
    // row was reparented by the frame at construction.
    auto* clearBtn =
        fr->findChild<QPushButton*>(QStringLiteral("evisionLogClear"));
    QVERIFY(clearBtn);

    // REAL hit-testing (regression: the Clear button did not press or
    // work): show the chain on-screen (widgetAt
    // only answers for windows actually placed on the virtual desktop
    // — off-screen positions are clamped by the platform, Qt never
    // learns that, so an "off-screen" test window gives <none> for
    // the right reason), ask who is topmost at the button's center
    // in both desk states, then hide it. The window is small (600×450)
    // so the flash on the dev's monitor is a fraction of a second.
    ws->resize(600, 450);
    ws->move(0, 0);
    ws->show();
    ws->raise();
    ws->activateWindow();
    lv->layout()->setGeometry(lv->rect());
    lv->layout()->activate();
    qApp->processEvents();
    // From the BUTTON itself: rect() is button-local, so the button
    // maps it to global on its own (mapping LV-local coords through
    // the frame would land on the title row, not on Clear).
    const QPoint g = clearBtn->mapToGlobal(clearBtn->rect().center());
    for (bool locked : {false, true}) {
        ws->setLocked(locked);
        qApp->processEvents();
        QWidget* top = QApplication::widgetAt(g);
        QVERIFY(top == clearBtn);
    }
    ws->hide();
}

void TestWorkspace::contentMouseTransparentVideoDefault()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    // Headered frame: the content follows the desk state —
    // LIVE (config) = transparent (the frame owns the body),
    // FROZEN (working) = opaque (the content is the working surface).
    QVERIFY(fr->contentMouseTransparent());
    ws->setLocked(true);
    QVERIFY(!fr->contentMouseTransparent());
    ws->setLocked(false);

    // Bodyless VIDEO default: TRANSPARENT (the whole body is the
    // frame's press-and-hold drag zone) and a desk switch must NOT
    // flip it back — the video body behavior is desk-independent.
    fr->setBodyless(true);
    QVERIFY(fr->contentMouseTransparent());
    ws->setLocked(true);
    QVERIFY(fr->contentMouseTransparent());
    ws->setLocked(false);

    // EXPLICIT opaque override (the interactive log console): set ONCE,
    // it survives every desk switch — the console stays clickable in
    // CONFIG, and the video default of another frame is not touched.
    fr->setContentMouseTransparent(false);
    QVERIFY(!fr->contentMouseTransparent());
    ws->setLocked(true);
    ws->setLocked(false);
    ws->setLocked(true);
    QVERIFY(!fr->contentMouseTransparent());
}

void TestWorkspace::toolbarVisibleKillSwitch()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    const QString id = ws->createWindow("demo", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);

    // Default (the video behavior): bodyless → the band is visible.
    fr->setBodyless(true);
    QVERIFY(!fr->videoToolbar()->isHidden());
    // Headered frames never show the band.
    fr->setBodyless(false);
    QVERIFY(fr->videoToolbar()->isHidden());

    // A bodyless NON-video type (log console): kill the band — it stays
    // hidden in the collapsed state too, and back on re-enable.
    fr->setBodyless(true);
    fr->setToolbarVisible(false);
    QVERIFY(fr->videoToolbar()->isHidden());
    fr->setCollapsed(true);
    QVERIFY(fr->videoToolbar()->isHidden());
    fr->setCollapsed(false);
    QVERIFY(fr->videoToolbar()->isHidden());
    fr->setToolbarVisible(true);
    QVERIFY(!fr->videoToolbar()->isHidden());
}

void TestWorkspace::logRowPinSurvivesQssPolish()
{
    LogView lv(QStringLiteral("P"));
    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);
    lv.append(LogView::Info, "00:00:00", "one");
    lv.append(LogView::Info, "00:00:01", "two");
    // Replicate the demo's app-level condition: the global Theme QSS
    // (QWidget font-size) polishes the table font AFTER construction.
    auto* app = qobject_cast<QApplication*>(QCoreApplication::instance());
    QVERIFY(app);
    app->setStyleSheet(Theme::qssSheet());
    lv.resize(320, 240);
    lv.show();
    QCoreApplication::processEvents();
    lv.append(LogView::Info, "00:00:02", "three");
    QCoreApplication::processEvents();
    // Pinned = the polished font height + 2 px of air. The pre-fix
    // defect measured 24 px (the style's minimumSectionSize clamp) —
    // cap at 20 so any clamp regression fails loudly.
    const int h = table->rowHeight(0);
    QVERIFY(h >= 14);
    QVERIFY(h <= 20);
    app->setStyleSheet(QString());   // leave the app clean for the others
}

void TestWorkspace::logRingResizesOverOpaqueContent()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("log", "Log", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new LogView(QStringLiteral("Info Log"), w);
    });
    const QString id = ws->createWindow("log", QRect(60, 60, 400, 300));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    fr->setToolbarVisible(false);
    fr->setContentMouseTransparent(false);   // the demo's console wiring
    auto* lv = qobject_cast<LogView*>(fr->contentWidget());
    QVERIFY(lv);
    for (int i = 0; i < 4; ++i)
        lv->append(LogView::Info, "14:30:55", "Processing resumed");
    ws->resize(600, 450);
    ws->move(0, 0);
    ws->show();
    lv->layout()->setGeometry(lv->rect());
    lv->layout()->activate();
    qApp->processEvents();

    auto* table = lv->findChild<QTableWidget*>();
    QVERIFY(table);
    auto* vp = table->viewport();
    QVERIFY(vp);

    // The viewport's bottom-right pixel sits INSIDE the frame's 6 px
    // ring: under the cursor is the VIEWPORT, not the frame, so both
    // the cursor and the resize must reach the frame through the
    // content's chrome filter.
    const QPoint corner(vp->width() - 3, vp->height() - 3);
    const QPoint fCorner = vp->mapTo(fr, corner);
    QVERIFY(fr->isChromePoint(fCorner));

    // (1) HOVER: the frame's ring cursor is mirrored onto the child.
    QMouseEvent hover(QEvent::MouseMove, QPointF(corner),
                      vp->mapToGlobal(corner), Qt::NoButton, Qt::NoButton,
                      Qt::NoModifier);
    qApp->sendEvent(vp, &hover);
    QCOMPARE(vp->cursor().shape(), Qt::SizeFDiagCursor);

    // (2) RESIZE: press + drag + release, all delivered to the
    // VIEWPORT — the filter forwards each to the frame; it grows.
    const int w0 = fr->width();
    const QPoint g0 = vp->mapToGlobal(corner);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(corner), g0,
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    qApp->sendEvent(vp, &press);
    const QPoint gMove = g0 + QPoint(60, 0);
    QMouseEvent move(QEvent::MouseMove, vp->mapFromGlobal(gMove), gMove,
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    qApp->sendEvent(vp, &move);
    QVERIFY(fr->width() != w0);   // snap may quantize; it still moved
    QMouseEvent release(QEvent::MouseButtonRelease, vp->mapFromGlobal(gMove),
                        gMove, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    qApp->sendEvent(vp, &release);

    // (3) A press OUTSIDE the ring is the child's (table selection):
    // not forwarded, the frame must not move/resize.
    const QPoint body(vp->width() / 2, vp->height() / 2);
    const QPoint gBody = vp->mapToGlobal(body);
    const int w1 = fr->width();
    QMouseEvent bodyPress(QEvent::MouseButtonPress, QPointF(body), gBody,
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    qApp->sendEvent(vp, &bodyPress);
    QMouseEvent bodyMove(QEvent::MouseMove,
                         vp->mapFromGlobal(gBody + QPoint(30, 0)),
                         gBody + QPoint(30, 0), Qt::NoButton, Qt::LeftButton,
                         Qt::NoModifier);
    qApp->sendEvent(vp, &bodyMove);
    QCOMPARE(fr->width(), w1);
    ws->hide();
}

void TestWorkspace::videoBandRingResizes()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("video", "Video", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        auto* vv = new evision::VideoView(w);
        vv->setSource(std::make_shared<StaticTestSource>());
        return vv;
    });
    const QString id = ws->createWindow("video", QRect(100, 100, 300, 200));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    evision::VideoToolbar* tb = fr->videoToolbar();
    QVERIFY(tb);
    ws->show();
    qApp->processEvents();
    QVERIFY(tb->isVisible());

    // (1) HOVER over the band's bottom 3 px — inside the frame's 6 px
    // bottom ring (the band is full-bleed): the frame's SizeVer cursor
    // is mirrored onto the band.
    const QPoint ringPt(tb->width() / 2, tb->height() - 3);
    QVERIFY(fr->isChromePoint(tb->mapTo(fr, ringPt)));
    QMouseEvent hover(QEvent::MouseMove, QPointF(ringPt),
                      tb->mapToGlobal(ringPt), Qt::NoButton, Qt::NoButton,
                      Qt::NoModifier);
    qApp->sendEvent(tb, &hover);
    QCOMPARE(tb->cursor().shape(), Qt::SizeVerCursor);

    // (2) A band CONTROL that also lies in the ring (the leftmost
    // button's bottom edge): a press there is the FRAME's — the filter
    // eats it and forwards, so the frame grows in height.
    QWidget* child = nullptr;
    QPoint childPt;
    for (QWidget* k : tb->findChildren<QWidget*>()) {
        if (!k->isVisible() || k->width() < 8 || k->height() < 8)
            continue;
        const QPoint bottom(k->width() / 2, k->height() - 1);
        if (fr->isChromePoint(k->mapTo(fr, bottom))) {
            child = k;
            childPt = bottom;
            break;
        }
    }
    QVERIFY(child);   // the band really does reach into the ring

    const int h0 = fr->height();
    const QPoint g0 = child->mapToGlobal(childPt);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(childPt), g0,
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    qApp->sendEvent(child, &press);
    const QPoint gMove = g0 + QPoint(0, 60);
    QMouseEvent move(QEvent::MouseMove, child->mapFromGlobal(gMove), gMove,
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    qApp->sendEvent(child, &move);
    QMouseEvent release(QEvent::MouseButtonRelease, child->mapFromGlobal(gMove),
                        gMove, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    qApp->sendEvent(child, &release);
    QVERIFY(fr->height() > h0);   // snap may quantize; it still grew

    // (3) OUTSIDE the ring the band keeps its controls: a press on the
    // band's center row is NOT a frame press (a button may claim it) —
    // either way the frame must not move/resize.
    const QPoint body(tb->width() / 2, tb->height() / 2);
    QVERIFY(!fr->isChromePoint(tb->mapTo(fr, body)));
    const int h1 = fr->height();
    const QPoint gBody = tb->mapToGlobal(body);
    QMouseEvent bodyPress(QEvent::MouseButtonPress, QPointF(body), gBody,
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    qApp->sendEvent(tb, &bodyPress);
    QMouseEvent bodyMove(QEvent::MouseMove, tb->mapFromGlobal(gBody + QPoint(0, 40)),
                         gBody + QPoint(0, 40), Qt::NoButton, Qt::LeftButton,
                         Qt::NoModifier);
    qApp->sendEvent(tb, &bodyMove);
    qApp->sendEvent(tb, &release);
    QCOMPARE(fr->height(), h1);
    ws->hide();
}

void TestWorkspace::logAppendFollowsActiveRow()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(300, 140);
    qApp->processEvents();

    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);
    auto* sb = table->verticalScrollBar();
    QVERIFY(sb);
    // Overflow by CONSTRAINT, not window size: the table is clamped to
    // 80 px against 30 dense rows (~16 px each) — deterministic in
    // every suite context (a WM round-trip on the top-level widget is
    // not).
    table->setFixedHeight(80);

    // 30 rows at the ~16 px dense pin → far more than 80 px tall.
    for (int i = 0; i < 30; ++i)
        lv.append(LogView::Info, "14:30:00",
                  QStringLiteral("stream %1").arg(i, 2, 10, QChar('0')));
    // Qt quirk: row INSERTs do NOT recompute the scrollbar range —
    // append() forces a refresh itself (LogTable in the .cpp), so no
    // resize nudge is needed here.
    qApp->processEvents();
    QVERIFY(sb->maximum() > 0);

    // Reading HISTORY (scrolled to the oldest end).
    sb->setValue(sb->maximum());
    QCOMPARE(sb->value(), sb->maximum());

    // A fresh entry lands at row 0 — the view must FOLLOW it.
    lv.append(LogView::Error, "14:35:00", "NPU request timeout");
    QCOMPARE(sb->value(), 0);
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("NPU request timeout"));

    // Post-Clear (the live-app case: the feed goes on after Clear).
    // Re-stream MORE rows than before — a refreshed range must GROW
    // past the stale one, not merely stay put.
    lv.clear();
    const int staleMax = sb->maximum();
    for (int i = 0; i < 50; ++i)
        lv.append(LogView::Info, "14:41:00",
                  QStringLiteral("after clear %1").arg(i, 2, 10, QChar('0')));
    QVERIFY(sb->maximum() > staleMax);
    sb->setValue(sb->maximum());
    lv.append(LogView::Error, "14:45:00", "follow after clear");
    QCOMPARE(sb->value(), 0);
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("follow after clear"));
}

void TestWorkspace::logActiveRowMarqueeAnimates()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(320, 140);
    qApp->processEvents();

    // A row that FITS: static item, no animation (the marquee is for
    // values that do NOT fit the field).
    lv.append(LogView::Info, "14:30:00", "short entry");
    qApp->processEvents();
    QVERIFY(!lv.hasMarquee());

    // A value WIDER than the field: a CLICK on that row makes it the
    // active one — the marquee drives through the field. (A fresh
    // append does NOT steal activity from the row being read: the
    // active row is item-held — see the slides-down test.)
    lv.append(LogView::Error, "14:31:00", QString(400, QLatin1Char('x')));
    qApp->processEvents();
    QVERIFY(!lv.hasMarquee());          // the short row is still active
    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);
    table->setRangeSelected(QTableWidgetSelectionRange(0, 0, 0, 2), true);
    QVERIFY(lv.hasMarquee());
    const int o0 = lv.marqueeOffset();   // 0: the click seeds the loop
    for (int i = 0; i < 50; ++i)
        lv.advanceMarquee();
    QVERIFY(lv.marqueeOffset() > o0);   // it drives

    // A fresh append slides the active row down; the loop keeps its
    // phase (it must not jump or restart — the item-held row never
    // restarts).
    const int oP = lv.marqueeOffset();
    lv.append(LogView::Info, "14:32:30", "a fresh short entry");
    QVERIFY(lv.hasMarquee());
    QVERIFY(lv.marqueeOffset() >= oP);  // no restart, no jump
    const int oN = lv.marqueeOffset();
    lv.advanceMarquee();
    QCOMPARE(lv.marqueeOffset(), oN + 1);
    // A FOLD never interrupts it either.
    lv.fold(true);
    QVERIFY(lv.hasMarquee());
    QCOMPARE(lv.marqueeOffset(), oN + 1);
    lv.fold(false);
    QVERIFY(lv.hasMarquee());
    QCOMPARE(lv.marqueeOffset(), oN + 1);

    // ENDLESS LOOP: a finished front ROTATES to the tail — the conveyor
    // never drains on its own; the offset wraps inside one lap and the
    // marquee stays installed after many laps.
    const int period = lv.marqueePeriod();
    QVERIFY(period > 0);
    int laps = 0;
    int prev = lv.marqueeOffset();
    for (int i = 0; i < int(3.0 * period / 1.05) + 200; ++i) {
        lv.advanceMarquee();
        const int o = lv.marqueeOffset();
        if (o < prev)
            ++laps;
        prev = o;
        QVERIFY(lv.hasMarquee());
    }
    QVERIFY(laps >= 2);

    // Un-pin: the ACTIVE row is held by ITEM (a row pinned at the top
    // must not stick there when new rows arrive). The previously read
    // row STAYS active and slides down; it fits → static, no loop.
    table->clearSelection();
    lv.append(LogView::Info, "14:32:40", "fresh row");
    qApp->processEvents();
    QVERIFY(!lv.hasMarquee());
    QCOMPARE(lv.count(), 4);
    QCOMPARE(table->item(2, 2)->text().size(), 400);   // the 400x row sits at 2

    // Clear drops any marquee; a SINGLE overflowing value loops forever
    // first (one painted copy, the offset wraps at the end of its lap).
    lv.clear();
    QVERIFY(!lv.hasMarquee());
    lv.append(LogView::Error, "14:33:00", QString(400, QLatin1Char('x')));
    qApp->processEvents();
    QVERIFY(lv.hasMarquee());
    const int p1 = lv.marqueePeriod();
    QVERIFY(p1 > 0);
    bool singleWrapped = false;
    int prev1 = lv.marqueeOffset();
    for (int i = 0; i < int(1.5 * p1 / 1.05) + 100; ++i) {
        lv.advanceMarquee();
        if (lv.marqueeOffset() < prev1)
            singleWrapped = true;
        prev1 = lv.marqueeOffset();
        QVERIFY(lv.hasMarquee());
    }
    QVERIFY(singleWrapped);
    lv.clear();
    QVERIFY(!lv.hasMarquee());
}

void TestWorkspace::logMarqueeFollowsResize()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(900, 140);
    qApp->processEvents();

    // ~70 chars (~400 px in the data font): fits a 900 px window, does
    // NOT fit a 220 px one — the SAME value: no re-append involved.
    const QString mid = QString(70, QLatin1Char('y'));
    lv.append(LogView::Info, "14:30:00", mid);
    qApp->processEvents();
    QVERIFY(!lv.hasMarquee());

    // Narrowing the window starts the loop on the (still active) row.
    lv.resize(220, 140);
    qApp->processEvents();
    qApp->processEvents();
    QVERIFY(lv.hasMarquee());

    // Widening it past the value stops the loop (static clipping is
    // enough again).
    lv.resize(900, 140);
    qApp->processEvents();
    qApp->processEvents();
    QVERIFY(!lv.hasMarquee());
}

void TestWorkspace::logMarqueeLoopsWithoutGap()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(320, 140);
    qApp->processEvents();

    lv.append(LogView::Error, "14:31:00", QString(400, QLatin1Char('x')));
    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);
    table->setRangeSelected(QTableWidgetSelectionRange(0, 0, 0, 2), true);
    QVERIFY(lv.hasMarquee());
    const int period = lv.marqueePeriod();
    QVERIFY(period > 0);

    // Slide until the tail has almost left the field: the SAME value's
    // next copy must already be entering from the left. The old paint
    // loop stopped at the cell width, so this area was blank and the
    // loop only "restarted" after the phase wrapped.
    while (lv.marqueeOffset() < period - 20)
        lv.advanceMarquee();
    qApp->processEvents();

    const QImage img = table->grab().toImage();
    QVERIFY(!img.isNull());
    const double sx = double(img.width()) / double(table->width());
    const double sy = double(img.height()) / double(table->height());
    const QRect cell = table->visualItemRect(table->item(0, 2));
    QVERIFY(cell.isValid() && cell.width() > 100);

    // The cell background (selection tint included) sampled ABOVE the
    // glyph band; ink = any pixel that differs from it.
    const QColor bg = img.pixelColor(int((cell.left() + 2) * sx),
                                     int((cell.top() + 2) * sy));
    const int y0 = int((cell.top() + 4) * sy);
    const int y1 = int((cell.bottom() - 4) * sy);
    QVERIFY(y1 > y0);
    int run = 0;
    int worst = 0;
    for (int x = cell.left() + 1; x <= cell.right(); ++x) {
        const int ix = int(x * sx);
        bool ink = false;
        for (int y = y0; y <= y1 && !ink; ++y)
            ink = img.pixelColor(ix, y) != bg;
        run = ink ? 0 : run + 1;
        worst = qMax(worst, run);
    }
    // Glyph gaps are a few px; a blank RUN of tens of px is the bug.
    QVERIFY2(worst <= 12,
             qPrintable(QStringLiteral("blank run %1 px in the message cell")
                            .arg(worst)));
}

void TestWorkspace::logDoubleClickCopiesToClipboard()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(420, 140);
    qApp->processEvents();
    lv.append(LogView::Info, "14:30:00", QStringLiteral("first entry"));
    lv.append(LogView::Warning, "14:30:05", QStringLiteral("second entry"));
    qApp->processEvents();
    QCOMPARE(lv.count(), 2);
    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);

    // The double-click seam (the SAME signal a real double-click fires):
    // one row lands on the clipboard as "time<TAB>message".
    table->clearSelection();
    QMetaObject::invokeMethod(table, "cellDoubleClicked", Qt::DirectConnection,
                              Q_ARG(int, 0), Q_ARG(int, 2));
    QCOMPARE(QApplication::clipboard()->text(),
             QStringLiteral("14:30:05\tsecond entry"));

    // A multi-row selection copies WHOLE, chronological (oldest first —
    // the table paints newest-first).
    table->setRangeSelected(QTableWidgetSelectionRange(0, 0, 1, 2), true);
    const QString all = lv.copyRow(0);
    QCOMPARE(all, QStringLiteral("14:30:00\tfirst entry\n"
                                 "14:30:05\tsecond entry"));
    QCOMPARE(QApplication::clipboard()->text(), all);
}

void TestWorkspace::logActiveRowSlidesDown()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(320, 140);
    qApp->processEvents();

    // Nothing is being read yet → the fresh long entry becomes active.
    lv.append(LogView::Error, "14:30:00", QString(400, QLatin1Char('x')));
    qApp->processEvents();
    QVERIFY(lv.hasMarquee());
    QCOMPARE(lv.marqueeRow(), 0);

    lv.advanceMarquee();
    lv.advanceMarquee();
    const int phase = lv.marqueeOffset();
    QVERIFY(phase > 0);

    // A fresh row lands at row 0: the active row must SLIDE DOWN and the
    // loop keeps running (the active row must not stick on top; no
    // restart — the offset only ever grows ≤ the 200 ms of timer ticks
    // that a processEvents() may let through).
    lv.append(LogView::Info, "14:30:01", QStringLiteral("a fresh short entry"));
    qApp->processEvents();
    QVERIFY(lv.hasMarquee());
    QCOMPARE(lv.marqueeRow(), 1);
    QVERIFY(lv.marqueeOffset() >= phase);
    QVERIFY(lv.marqueeOffset() - phase < 60);

    // …and keeps following its item down the stack.
    lv.append(LogView::Info, "14:30:02", QStringLiteral("newer still"));
    qApp->processEvents();
    QVERIFY(lv.hasMarquee());
    QCOMPARE(lv.marqueeRow(), 2);
    QVERIFY(lv.marqueeOffset() >= phase);
}

void TestWorkspace::logPostLogCoalesces()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(320, 140);
    qApp->processEvents();

    // GUI thread: postLog only QUEUES (one flush per frame), so the
    // caller is never blocked by the row insert.
    lv.postLog(LogView::Info, "14:00:00", QStringLiteral("gui burst"));
    QCOMPARE(lv.count(), 0);
    QTRY_COMPARE(lv.count(), 1);

    // A WORKER thread: postLog is thread-safe (queued call, no widget
    // touched off-thread). After the thread exits, the events reach the
    // GUI loop and one coalesced flush inserts the whole burst.
    std::unique_ptr<QThread> th(QThread::create([&lv] {
        for (int i = 0; i < 20; ++i)
            lv.postLog(LogView::Error, QStringLiteral("14:00:01"),
                       QStringLiteral("worker %1").arg(i));
    }));
    th->start();
    QVERIFY(th->wait(5000));
    QTRY_COMPARE(lv.count(), 21);

    // Newest first: the LAST worker message is the head.
    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("worker 19"));
}

void TestWorkspace::logRingCapDropsOldest()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(320, 140);
    qApp->processEvents();
    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);

    QCOMPARE(lv.maxRows(), 5000);       // the default cap
    lv.setMaxRows(3);
    QCOMPARE(lv.maxRows(), 3);

    for (int i = 1; i <= 6; ++i)
        lv.append(LogView::Info, QStringLiteral("14:01:00"),
                  QStringLiteral("row %1").arg(i));
    QCOMPARE(lv.count(), 3);
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("row 6"));   // newest first
    QCOMPARE(table->item(2, 2)->text(), QStringLiteral("row 4"));   // oldest dropped

    // Lowering the cap trims what is already there (oldest first) —
    // including the ACTIVE row without leaving a dangling marker.
    lv.setMaxRows(1);
    QCOMPARE(lv.count(), 1);
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("row 6"));
    lv.append(LogView::Info, QStringLiteral("14:01:00"), QStringLiteral("row 7"));
    QCOMPARE(lv.count(), 1);
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("row 7"));

    // A degenerate cap still keeps one row.
    lv.setMaxRows(0);
    QCOMPARE(lv.maxRows(), 1);
}

void TestWorkspace::logRowSpecStylesRows()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(420, 140);
    qApp->processEvents();
    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);

    // The extended row: custom color overrides the level tint, the icon
    // KIND is not tied to the level, the font carries weight/italic.
    LogView::RowSpec r;
    r.time = QStringLiteral("14:00:00");
    r.text = QStringLiteral("custom row");
    r.level = LogView::Info;                 // would be neutral
    r.color = QColor(QStringLiteral("#4DA3FF"));
    r.icon = LogView::IconWarning;
    r.weight = int(QFont::DemiBold);
    r.italic = true;
    lv.append(r);
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("custom row"));
    QCOMPARE(table->item(0, 2)->foreground().color(),
             QColor(QStringLiteral("#4DA3FF")));
    QVERIFY(!table->item(0, 0)->icon().isNull());      // warning glyph
    QVERIFY(table->item(0, 2)->font().italic());
    QCOMPARE(int(table->item(0, 2)->font().weight()), int(QFont::DemiBold));

    // IconNone: an explicit "no glyph" row (no level preset).
    LogView::RowSpec n;
    n.time = QStringLiteral("14:00:01");
    n.text = QStringLiteral("no icon");
    n.icon = LogView::IconNone;
    lv.append(n);
    QVERIFY(table->item(0, 0)->icon().isNull());

    // The plain API still means "the level presets".
    lv.append(LogView::Error, "14:00:02", "plain error");
    QCOMPARE(table->item(0, 2)->foreground().color(), Theme::Alert);
    QVERIFY(!table->item(0, 0)->icon().isNull());
}

void TestWorkspace::logLevelFilterAndBadge()
{
    LogView lv(QStringLiteral("Events Log"));
    lv.show();
    lv.resize(460, 160);
    qApp->processEvents();
    auto* table = lv.findChild<QTableWidget*>();
    QVERIFY(table);

    lv.append(LogView::Info, "14:00:00", "info row");
    lv.append(LogView::Warning, "14:00:01", "warning row");
    lv.append(LogView::Error, "14:00:02", "error row");
    qApp->processEvents();

    // Counters ignore the filter: they follow the held rows.
    QCOMPARE(lv.errorCount(), 1);
    QCOMPARE(lv.warningCount(), 1);
    // Warning tint is the theme amber; the Errors chip shows the count.
    QCOMPARE(table->item(1, 2)->foreground().color(), Theme::FrameActive);
    QVERIFY(lv.filterChip(LogView::ShowErrors)->text().contains(
        QStringLiteral("1")));

    // Errors: only the red row stays visible (row 0 = newest = error).
    lv.setFilter(LogView::ShowErrors);
    QVERIFY(lv.rowVisible(0));
    QVERIFY(!lv.rowVisible(1));
    QVERIFY(!lv.rowVisible(2));
    QVERIFY(lv.filterChip(LogView::ShowErrors)->isChecked());
    QVERIFY(!lv.filterChip(LogView::ShowAll)->isChecked());

    // A row outside the current view lands hidden and never steals the
    // active slot; the counters keep counting it.
    lv.append(LogView::Info, "14:00:03", "filtered-out info");
    QCOMPARE(lv.count(), 4);
    QVERIFY(!lv.rowVisible(0));
    QCOMPARE(lv.errorCount(), 1);

    // Warn = the Warning bucket ONLY (the three level chips are
    // independent buckets, no threshold semantics any more).
    lv.setFilter(LogView::ShowWarnings);
    QVERIFY(!lv.rowVisible(0));  // the fresh info row stays hidden
    QVERIFY(!lv.rowVisible(1));  // an error is NOT a warning bucket
    QVERIFY(lv.rowVisible(2));   // warning
    QVERIFY(!lv.rowVisible(3));  // info

    // All: every row is back, and the Error row keeps the SAME font
    // size in the thinner (Light) weight (same point size, slightly
    // lighter).
    lv.setFilter(LogView::ShowAll);
    for (int r = 0; r < 4; ++r)
        QVERIFY(lv.rowVisible(r));
    const QFont errFont = table->item(1, 2)->font();
    QCOMPARE(int(errFont.weight()), int(QFont::Light));
    QCOMPARE(errFont.pointSize(), table->font().pointSize());

    // ---- Toggle model: the All button un-presses the 3 level buttons
    // and becomes active; pressing any of the other 3 makes that button
    // active and dims All. Info/Warn/Errors are tri-state buttons --------
    // A level click lights that chip, dims All, and hides the other
    // buckets.
    QTest::mouseClick(lv.filterChip(LogView::FilterInfo), Qt::LeftButton);
    QVERIFY(lv.filterChip(LogView::FilterInfo)->isChecked());
    QVERIFY(!lv.filterChip(LogView::ShowAll)->isChecked());
    QVERIFY(lv.rowVisible(0));   // info
    QVERIFY(!lv.rowVisible(1));  // error hidden
    QVERIFY(!lv.rowVisible(2));  // warning hidden
    // The buckets are ADDITIVE: a second lit chip widens the view.
    QTest::mouseClick(lv.filterChip(LogView::FilterWarn), Qt::LeftButton);
    QVERIFY(lv.rowVisible(0));   // info
    QVERIFY(!lv.rowVisible(1));  // error still hidden
    QVERIFY(lv.rowVisible(2));   // warning now visible too
    // Success rides the Info bucket.
    lv.append(LogView::Success, "14:00:04", "success row");
    QVERIFY(lv.rowVisible(0));   // Success, Info bucket is lit
    // Lighting all three shows everything, yet All STAYS DIM (All goes
    // out whenever a level chip is pressed).
    QTest::mouseClick(lv.filterChip(LogView::FilterError), Qt::LeftButton);
    QVERIFY(!lv.filterChip(LogView::ShowAll)->isChecked());
    QVERIFY(lv.filterChip(LogView::FilterError)->isChecked());
    for (int r = 0; r < lv.count(); ++r)
        QVERIFY(lv.rowVisible(r));
    // Un-pressing the LAST lit level chip also returns to All.
    QTest::mouseClick(lv.filterChip(LogView::FilterInfo), Qt::LeftButton);
    QTest::mouseClick(lv.filterChip(LogView::FilterWarn), Qt::LeftButton);
    QTest::mouseClick(lv.filterChip(LogView::FilterError), Qt::LeftButton);
    QVERIFY(lv.filterChip(LogView::ShowAll)->isChecked());
    QVERIFY(!lv.filterChip(LogView::FilterInfo)->isChecked());
    for (int r = 0; r < lv.count(); ++r)
        QVERIFY(lv.rowVisible(r));

    // The Info preset keeps Success visible and hides the fault rows.
    lv.setFilter(LogView::ShowInfo);
    QVERIFY(lv.rowVisible(0));   // Success (newest)
    QVERIFY(!lv.rowVisible(2));  // error
    QVERIFY(!lv.rowVisible(3));  // warning
    lv.setFilter(LogView::ShowAll);

    // Clear resets the counters and the badge text.
    lv.clear();
    QCOMPARE(lv.errorCount(), 0);
    QCOMPARE(lv.warningCount(), 0);
    QCOMPARE(lv.filterChip(LogView::ShowErrors)->text(),
             QStringLiteral("Errors"));
}

void TestWorkspace::registryMenuListing()
{
    WindowRegistry reg;
    reg.registerType("a", "A", [](QObject* p) -> QWidget* {
        return new QWidget(qobject_cast<QWidget*>(p));
    });
    reg.registerType("hidden", "Hidden", [](QObject* p) -> QWidget* {
        return new QWidget(qobject_cast<QWidget*>(p));
    }, false);

    QCOMPARE(reg.menuTypeIds(), QStringList{QStringLiteral("a")});
    QVERIFY(reg.typeIds().contains(QStringLiteral("hidden")));
    QVERIFY(reg.hasType(QStringLiteral("hidden")));
    QWidget* w = reg.createContent(QStringLiteral("hidden"), nullptr);
    QVERIFY(w);
    delete w;
}

void TestWorkspace::sysStatusRowsHistoryAndFold()
{
    SystemStatusView sv(QStringLiteral("System Status"));
    sv.show();
    qApp->processEvents();

    // FIRST-SEEN order: the client declares its metrics; a re-ensure
    // keeps the row in place (no duplicate).
    sv.ensureRow(QStringLiteral("FPS"), SystemStatusView::GEye,
                 QColor(QStringLiteral("#FF9A3C")));
    sv.ensureRow(QStringLiteral("Latency"), SystemStatusView::GClock,
                 QColor(QStringLiteral("#3DDC6E")));
    sv.ensureRow(QStringLiteral("FPS"), SystemStatusView::GEye,
                 QColor(QStringLiteral("#FF9A3C")));
    QCOMPARE(sv.rowCount(), 2);

    // Values + the row's sample ring (oldest drops at the cap).
    for (int i = 1; i <= 5; ++i)
        sv.setRowValue(QStringLiteral("FPS"),
                       QString::number(i * 1.0, 'f', 1), i);
    QCOMPARE(sv.rowValue(QStringLiteral("FPS")), QStringLiteral("5.0"));
    QCOMPARE(sv.rowHistory(QStringLiteral("FPS")), 5);

    sv.setHistoryCapacity(3);
    QCOMPARE(sv.rowHistory(QStringLiteral("FPS")), 3);

    // Unknown row: a no-op (the client must ensureRow() first).
    sv.setRowValue(QStringLiteral("Nope"), QStringLiteral("x"), 1.0);
    QCOMPARE(sv.rowCount(), 2);
    QCOMPARE(sv.rowHistory(QStringLiteral("Nope")), 0);

    // The fold: the row stack hides; the unified 26 px frame header
    // stays — the view itself owns no header row.
    QVERIFY(sv.workAreaVisible());
    QCOMPARE(sv.foldedHeight(), 0);
    sv.fold(true);
    qApp->processEvents();
    QVERIFY(!sv.workAreaVisible());
    sv.fold(false);
    qApp->processEvents();
    QVERIFY(sv.workAreaVisible());
}

// In the collapsed state Clear and Apply are safer hidden (the window
// context is not visible) — only those buttons, other elements stay.
// Under the UNIFIED header they are the views' header EXTRAS: the extras
// row folds away with the work area (the frame hides the container in
// the collapsed band), the frame's title + "–" + "×" stay.
void TestWorkspace::foldHidesClearAndApply()
{
    LogView lv(QStringLiteral("Log"));
    auto* clearBtn =
        lv.findChild<QPushButton*>(QStringLiteral("evisionLogClear"));
    QVERIFY(clearBtn);
    QVERIFY(clearBtn->isVisibleTo(&lv));
    lv.fold(true);
    QVERIFY(!clearBtn->isVisibleTo(&lv));      // Clear folded away
    lv.fold(false);
    QVERIFY(clearBtn->isVisibleTo(&lv));
    // No own collapse button any more: the frame owns [–][×].
    QVERIFY(!lv.findChild<QPushButton*>(
        QStringLiteral("evisionLogCollapse")));

    SourceControlView sc(QStringLiteral("Input Source"));
    auto* applyBtn =
        sc.findChild<QPushButton*>(QStringLiteral("evisionSourceApply"));
    QVERIFY(applyBtn);
    QVERIFY(applyBtn->isVisibleTo(&sc));
    sc.fold(true);
    QVERIFY(!applyBtn->isVisibleTo(&sc));      // Apply folded away
    sc.fold(false);
    QVERIFY(applyBtn->isVisibleTo(&sc));
    QVERIFY(!sc.findChild<QPushButton*>(
        QStringLiteral("evisionSourceCollapse")));
}

// The header height must not change on collapse/un-collapse — only the
// work area of the window disappears. The band is 26 px in BOTH states;
// a collapse hides the body and the header extras, while the title and
// the –/× buttons keep their exact places.
void TestWorkspace::headerKeepsHeightOnCollapse()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("hdr", "Header", [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new ExtrasContent(w);
    });
    const QString id = ws->createWindow("hdr", QRect(60, 60, 360, 300));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    ws->show();
    qApp->processEvents();

    auto* strip = fr->findChild<QWidget*>(QStringLiteral("wsStrip"));
    QVERIFY(strip);
    auto* title = strip->findChild<QLabel*>();
    QVERIFY(title);
    auto* collapse =
        fr->findChild<QPushButton*>(QStringLiteral("wsBtnCollapse"));
    auto* closeBtn =
        fr->findChild<QPushButton*>(QStringLiteral("wsBtnClose"));
    QVERIFY(collapse && closeBtn);
    QWidget* extras = fr->headerExtras();
    QVERIFY(extras);

    // Expanded: the body is there, the band is 26 px, everything shows.
    QCOMPARE(fr->height(), 300);
    QCOMPARE(fr->headerHeight(), 26);
    QCOMPARE(strip->height(), 26);
    QVERIFY(strip->isVisibleTo(fr));
    QVERIFY(title->isVisibleTo(fr));
    QVERIFY(collapse->isVisibleTo(fr));
    QVERIFY(closeBtn->isVisibleTo(fr));
    QVERIFY(extras->isVisibleTo(fr));
    const QPoint titlePos = title->pos();
    const QPoint collapsePos = collapse->pos();
    const QPoint closePos = closeBtn->pos();

    // Collapsed: only the body goes away; the band is the SAME 26 px.
    fr->setCollapsed(true);
    qApp->processEvents();
    QCOMPARE(fr->height(), 26);
    QCOMPARE(fr->headerHeight(), 26);
    QCOMPARE(strip->height(), 26);
    QVERIFY(strip->isVisibleTo(fr));
    QVERIFY(title->isVisibleTo(fr));
    QVERIFY(collapse->isVisibleTo(fr));
    QVERIFY(closeBtn->isVisibleTo(fr));
    QVERIFY(!extras->isVisibleTo(fr));            // extras hide
    QCOMPARE(title->pos(), titlePos);
    QCOMPARE(collapse->pos(), collapsePos);
    QCOMPARE(closeBtn->pos(), closePos);
    QVERIFY(!fr->contentWidget()->isVisibleTo(fr));

    // Unfold: the pre-collapse height comes back, extras included.
    fr->setCollapsed(false);
    qApp->processEvents();
    QCOMPARE(fr->height(), 300);
    QVERIFY(fr->contentWidget()->isVisibleTo(fr));
    QVERIFY(extras->isVisibleTo(fr));
    QCOMPARE(collapse->pos(), collapsePos);
    QCOMPARE(closeBtn->pos(), closePos);
}

void TestWorkspace::sourceRingCursorOverOpaqueView()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("source", "Input Source",
                        [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new SourceControlView(QStringLiteral("Input Source"), w);
    });
    const QString id = ws->createWindow("source", QRect(60, 60, 360, 300));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    fr->setToolbarVisible(false);
    fr->setContentMouseTransparent(false);   // the demo's source wiring
    auto* sc = qobject_cast<SourceControlView*>(fr->contentWidget());
    QVERIFY(sc);
    ws->resize(600, 450);
    ws->move(0, 0);
    ws->show();
    qApp->processEvents();

    // Opaque content owns every body pixel: the frame's hover cursor is
    // mirrored in SourceControlView::mouseMoveEvent, and that handler
    // only runs without a pressed button when tracking is ON (the
    // LogView rule). A dead tracking = dead resize arrows over the body.
    QVERIFY(sc->hasMouseTracking());

    const QPoint corner(sc->width() - 3, sc->height() - 3);
    QVERIFY(fr->isChromePoint(sc->mapTo(fr, corner)));
    QMouseEvent hover(QEvent::MouseMove, QPointF(corner),
                      sc->mapToGlobal(corner), Qt::NoButton, Qt::NoButton,
                      Qt::NoModifier);
    QApplication::sendEvent(sc, &hover);
    QCOMPARE(sc->cursor().shape(), Qt::SizeFDiagCursor);

    // Bottom-edge middle: the pure height-resize arrow.
    const QPoint bottomMid(sc->width() / 2, sc->height() - 3);
    QMouseEvent hoverEdge(QEvent::MouseMove, QPointF(bottomMid),
                          sc->mapToGlobal(bottomMid), Qt::NoButton,
                          Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(sc, &hoverEdge);
    QCOMPARE(sc->cursor().shape(), Qt::SizeVerCursor);

    // Body middle: no stuck ring cursor — the LIVE desk body carries the
    // drag affordance (SizeAll); FROZEN reads as a plain arrow.
    const QPoint body(sc->width() / 2, sc->height() / 2);
    QMouseEvent hoverBody(QEvent::MouseMove, QPointF(body),
                          sc->mapToGlobal(body), Qt::NoButton,
                          Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(sc, &hoverBody);
    QCOMPARE(sc->cursor().shape(), Qt::SizeAllCursor);
    ws->setLocked(true);
    QApplication::sendEvent(sc, &hoverBody);
    QCOMPARE(sc->cursor().shape(), Qt::ArrowCursor);
    ws->setLocked(false);
}

void TestWorkspace::traceHoverCursorsInConfig()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    // Heap-owned like makeFix's workspace (which it outlives): the view's
    // 500 ms refresh timer keeps running, so a stack monitor would dangle
    // after this test returns and crash a later test that pumps events.
    auto* mon = new FrameTraceMonitor;
    f.reg->registerType("trace", "Frame Trace",
                        [mon](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new PipelineTraceView(mon, w);
    });
    const QString id = ws->createWindow("trace", QRect(60, 60, 400, 320));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setContentMouseTransparent(false);   // the demo's trace wiring
    auto* tv = qobject_cast<PipelineTraceView*>(fr->contentWidget());
    QVERIFY(tv);
    ws->resize(600, 450);
    ws->move(0, 0);
    ws->show();
    qApp->processEvents();

    // The body owns every pixel (opaque content), so the hover cursor is
    // mirrored by PipelineTraceView::mouseMoveEvent — which only runs
    // without a button when tracking is ON. Regression: tracking was
    // missing, the hover never arrived and the cursor stayed stale.
    QVERIFY(tv->hasMouseTracking());

    auto hoverView = [tv](const QPoint& p) {
        QMouseEvent ev(QEvent::MouseMove, QPointF(p), tv->mapToGlobal(p),
                       Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(tv, &ev);
    };

    // CONFIG: bottom-right ring -> diagonal resize arrow.
    const QPoint corner(tv->width() - 3, tv->height() - 3);
    QVERIFY(fr->isChromePoint(tv->mapTo(fr, corner)));
    hoverView(corner);
    QCOMPARE(tv->cursor().shape(), Qt::SizeFDiagCursor);

    // Bottom-edge middle: the pure height-resize arrow.
    const QPoint bottomMid(tv->width() / 2, tv->height() - 3);
    hoverView(bottomMid);
    QCOMPARE(tv->cursor().shape(), Qt::SizeVerCursor);

    // Body middle: a HEADERED window moves by its strip, so the body
    // reads as the plain arrow (no stuck ring cursor).
    const QPoint body(tv->width() / 2, tv->height() / 2);
    hoverView(body);
    QCOMPARE(tv->cursor().shape(), Qt::ArrowCursor);

    // Free header band: the move affordance. Sent to the frame itself
    // (the strip widgets are mouse-transparent).
    const QPoint head(20, 8);
    QMouseEvent hoverHead(QEvent::MouseMove, QPointF(head),
                          fr->mapToGlobal(head), Qt::NoButton,
                          Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(fr, &hoverHead);
    QCOMPARE(fr->cursor().shape(), Qt::SizeAllCursor);

    // WORKING (frozen): the window is immobile — the arrow everywhere.
    ws->setLocked(true);
    hoverView(corner);
    QCOMPARE(tv->cursor().shape(), Qt::ArrowCursor);
    QApplication::sendEvent(fr, &hoverHead);
    QCOMPARE(fr->cursor().shape(), Qt::ArrowCursor);
    ws->setLocked(false);
}

// Many files in many places, switched from the tree; every change goes
// through the header Apply (next to Close); the pane below follows the
// tree selection.
void TestWorkspace::sourceTypeEntriesAndApply()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("source", "Input Source",
                        [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new SourceControlView(QStringLiteral("Input Source"), w);
    });
    const QString id = ws->createWindow("source", QRect(60, 60, 360, 400));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    // UNIFIED HEADER: headered frame; Apply rides in the frame's 26 px
    // band (HeaderExtrasProvider), the content stays OPAQUE with chrome
    // forwarding — the demo's exact wiring.
    fr->setContentMouseTransparent(false);
    auto* sc = qobject_cast<SourceControlView*>(fr->contentWidget());
    QVERIFY(sc);
    ws->resize(600, 500);
    ws->move(0, 0);
    ws->show();
    qApp->processEvents();

    QSignalSpy applySpy(sc, &SourceControlView::applyRequested);
    QSignalSpy selSpy(sc, &SourceControlView::selectionChanged);

    // FILE leaves: the first listed is active when nothing was chosen
    // yet, an explicit switch survives a list refresh that keeps it.
    const QVector<SourceControlView::DeviceEntry> videos{
        {QStringLiteral("C:/media/a.mp4"), QStringLiteral("a.mp4"),
         SourceControlView::Running},
        {QStringLiteral("C:/media/b.mp4"), QStringLiteral("b.mp4"),
         SourceControlView::Ready}};
    // selectedTypeEntry() is the active file of the SELECTED type.
    sc->setSelection(SourceControlView::Video);
    sc->setTypeEntries(SourceControlView::Video, videos);
    QCOMPARE(sc->typeEntries(SourceControlView::Video).size(), 2);
    QCOMPARE(sc->selectedTypeEntry(), QStringLiteral("C:/media/a.mp4"));
    QCOMPARE(selSpy.count(), 1);
    QCOMPARE(selSpy.at(0).at(0).toInt(), int(SourceControlView::Video));
    sc->selectTypeEntry(QStringLiteral("C:/media/b.mp4"));
    QCOMPARE(sc->selectedTypeEntry(), QStringLiteral("C:/media/b.mp4"));
    sc->setTypeEntries(SourceControlView::Video, videos);
    QCOMPARE(sc->selectedTypeEntry(), QStringLiteral("C:/media/b.mp4"));

    // Per-subtype device keys: an IP registration must not steal the
    // USB selection (the IP page feeds its own list).
    sc->setSubDevices(SourceControlView::Usb,
                      {{QStringLiteral("/dev/video0"),
                        QStringLiteral("UVC cam"),
                        SourceControlView::Ready}});
    sc->setSubDevices(SourceControlView::Ip,
                      {{QStringLiteral("rtsp://cam1/stream"),
                        QStringLiteral("cam1"), SourceControlView::Ready},
                       {QStringLiteral("rtsp://cam2/stream"),
                        QStringLiteral("cam2"), SourceControlView::Ready}});
    sc->setSelection(SourceControlView::Online, SourceControlView::Usb);
    QCOMPARE(sc->selectedDeviceKey(), QStringLiteral("/dev/video0"));
    sc->setSelection(SourceControlView::Online, SourceControlView::Ip);
    QCOMPARE(sc->selectedDeviceKey(), QStringLiteral("rtsp://cam1/stream"));
    sc->setSelection(SourceControlView::Online, SourceControlView::Usb);
    QCOMPARE(sc->selectedDeviceKey(), QStringLiteral("/dev/video0"));

    // The header Apply (in the FRAME band now): disabled until a page
    // installs an action, then a click is a signal only (the host owns
    // what applying means).
    auto* apply =
        fr->findChild<QPushButton*>(QStringLiteral("evisionSourceApply"));
    QVERIFY(apply);
    QVERIFY(!apply->isEnabled());
    apply->click();
    QCOMPARE(applySpy.count(), 0);
    sc->setApplyEnabled(true);
    QVERIFY(apply->isEnabled());
    apply->click();
    QCOMPARE(applySpy.count(), 1);

    // The pane is PINNED to the window's bottom edge (the "panel under
    // the last row" rule made scrollMax always 0 and lost the panel in a
    // short window). Growing the row list (a discovered camera, a
    // remembered file) must NOT move the pane — the tree scrolls in the
    // band ABOVE it and the paint clip keeps rows from bleeding under it
    // (regression stays fixed).
    auto* panel = new QWidget(sc);
    sc->setExtraPanel(panel);
    const int panelY = panel->y();
    QCOMPARE(panel->y() + panel->height(), sc->height() - 6);
    sc->setSubDevices(SourceControlView::Csi2,
                      {{QStringLiteral("/dev/video9"),
                        QStringLiteral("CSI cam"),
                        SourceControlView::Ready}});
    QCOMPARE(panel->y(), panelY);
    sc->setTypeEntries(SourceControlView::Picture,
                       {{QStringLiteral("C:/media/p.png"),
                         QStringLiteral("p.png"), SourceControlView::Ready}});
    QCOMPARE(panel->y(), panelY);
    QCOMPARE(panel->y() + panel->height(), sc->height() - 6);
}

// The scan lives IN the rows (USB: Scan; IP: Scan + Manual), a
// discovered device carries three DEPENDENT combos (format / resolution /
// rate) left of its name, and only the SELECTED leaf shows the remove
// cross. Everything is a signal — the view never scans, never opens a
// stream and never drops a row by itself.
void TestWorkspace::sourceRowChipsAndModeCombos()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("source", "Input Source",
                        [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new SourceControlView(QStringLiteral("Input Source"), w);
    });
    const QString id = ws->createWindow("source", QRect(40, 40, 560, 520));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    fr->setToolbarVisible(false);
    fr->setContentMouseTransparent(false);
    auto* sc = qobject_cast<SourceControlView*>(fr->contentWidget());
    QVERIFY(sc);
    ws->resize(700, 640);
    ws->move(0, 0);
    ws->show();
    qApp->processEvents();

    using V = SourceControlView;
    auto clickAt = [sc](const QRect& r) {
        QVERIFY(r.isValid());
        const QPoint p = r.center();
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(p), QPointF(p),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(sc, &press);
        QMouseEvent rel(QEvent::MouseButtonRelease, QPointF(p), QPointF(p),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(sc, &rel);
        qApp->processEvents();
    };

    // ---- per-row action chips --------------------------------------
    QSignalSpy subSpy(sc, &V::subActionRequested);
    sc->setSubState(V::Usb, V::NotFound, QStringLiteral("not found"));
    sc->setSubState(V::Ip, V::NotFound, QStringLiteral("not found"));
    qApp->processEvents();
    // USB and CSI-2 carry Scan only; IP carries Scan + Manual (the CSI-2
    // connector is scanned like USB).
    QVERIFY(sc->subActionRect(V::Usb, V::Scan).isValid());
    QVERIFY(!sc->subActionRect(V::Usb, V::Manual).isValid());
    QVERIFY(sc->subActionRect(V::Ip, V::Scan).isValid());
    QVERIFY(sc->subActionRect(V::Ip, V::Manual).isValid());
    QVERIFY(sc->subActionRect(V::Csi2, V::Scan).isValid());
    QVERIFY(!sc->subActionRect(V::Csi2, V::Manual).isValid());
    // The two IP chips do not overlap (6 px gap in the paint code).
    QVERIFY(!sc->subActionRect(V::Ip, V::Scan)
                 .intersects(sc->subActionRect(V::Ip, V::Manual)));

    clickAt(sc->subActionRect(V::Ip, V::Manual));
    QCOMPARE(subSpy.count(), 1);
    QCOMPARE(subSpy.at(0).at(0).toInt(), int(V::Ip));
    QCOMPARE(subSpy.at(0).at(1).toInt(), int(V::Manual));

    clickAt(sc->subActionRect(V::Csi2, V::Scan));
    QCOMPARE(subSpy.count(), 2);
    QCOMPARE(subSpy.at(1).at(0).toInt(), int(V::Csi2));
    QCOMPARE(subSpy.at(1).at(1).toInt(), int(V::Scan));

    // A busy chip is inert (a scan is running): no second request.
    sc->setSubBusy(V::Ip, true);
    qApp->processEvents();
    clickAt(sc->subActionRect(V::Ip, V::Scan));
    QCOMPARE(subSpy.count(), 2);
    sc->setSubBusy(V::Ip, false);
    qApp->processEvents();
    clickAt(sc->subActionRect(V::Ip, V::Scan));
    QCOMPARE(subSpy.count(), 3);
    QCOMPARE(subSpy.at(2).at(1).toInt(), int(V::Scan));

    // Online -> Social: the row exists only while the host enables it
    // (the EVISION_BUILD_SOCIAL rollback hides it); it carries Manual
    // only — a live web link is pasted, never scanned.
    QVERIFY(!sc->subActionRect(V::Social, V::Manual).isValid());
    sc->setSocialAvailable(true);
    qApp->processEvents();
    QVERIFY(!sc->subActionRect(V::Social, V::Scan).isValid());
    QVERIFY(sc->subActionRect(V::Social, V::Manual).isValid());
    clickAt(sc->subActionRect(V::Social, V::Manual));
    QCOMPARE(subSpy.count(), 4);
    QCOMPARE(subSpy.at(3).at(0).toInt(), int(V::Social));
    QCOMPARE(subSpy.at(3).at(1).toInt(), int(V::Manual));
    sc->setSocialAvailable(false);
    qApp->processEvents();
    QVERIFY(!sc->subActionRect(V::Social, V::Manual).isValid());
    sc->setSocialAvailable(true);
    qApp->processEvents();

    // ---- device row: three dependent combos ------------------------
    const QString node = QStringLiteral("/dev/video0");
    V::DeviceEntry cam;
    cam.key = node;
    cam.name = QStringLiteral("HP HD Camera (usb-0000:03:00.0-1)");
    cam.modes = {
        {QStringLiteral("MJPG"), QSize(1280, 720), 30},
        {QStringLiteral("MJPG"), QSize(640, 480), 30},
        {QStringLiteral("YUYV"), QSize(640, 480), 30},
        {QStringLiteral("YUYV"), QSize(320, 240), 15}};
    sc->setSelection(V::Online, V::Usb);
    sc->setSubDevices(V::Usb, {cam});
    qApp->processEvents();
    // The list holds the saved pick: default = first mode.
    QCOMPARE(sc->selectedDeviceKey(), node);
    QVERIFY(sc->deviceComboRect(V::Usb, node, 0).isValid());
    QVERIFY(sc->deviceComboRect(V::Usb, node, 1).isValid());
    QVERIFY(sc->deviceComboRect(V::Usb, node, 2).isValid());
    QVERIFY(!sc->deviceComboRect(V::Usb, QStringLiteral("/dev/video9"), 0)
                 .isValid());
    // Combos sit LEFT of the row name and never overlap each other.
    QVERIFY(sc->deviceComboRect(V::Usb, node, 0).right()
            < sc->deviceComboRect(V::Usb, node, 1).left());
    QVERIFY(sc->deviceComboRect(V::Usb, node, 1).right()
            < sc->deviceComboRect(V::Usb, node, 2).left());

    // CSI-2 modes carry no frame rate (the driver advertises none), so
    // the rate combo is not painted and the row spends its width on
    // format + size.
    V::DeviceEntry csiCam;
    csiCam.key = QStringLiteral("/dev/video9");
    csiCam.name = QStringLiteral("imx219 20-0010 (video9)");
    csiCam.modes = {{QStringLiteral("SRGGB8"), QSize(1920, 1080), 0},
                    {QStringLiteral("SRGGB8"), QSize(640, 480), 0}};
    sc->setSubDevices(V::Csi2, {csiCam});
    qApp->processEvents();
    QVERIFY(sc->deviceComboRect(V::Csi2, csiCam.key, 0).isValid());
    QVERIFY(sc->deviceComboRect(V::Csi2, csiCam.key, 1).isValid());
    QVERIFY(!sc->deviceComboRect(V::Csi2, csiCam.key, 2).isValid());

    // Resolution pick: the menu lists only the CURRENT format's sizes;
    // a pick emits the full stream, nothing else.
    QSignalSpy modeSpy(sc, &V::deviceModeSelected);
    clickAt(sc->deviceComboRect(V::Usb, node, 1));
    const auto menus = sc->findChildren<QMenu*>();
    QVERIFY(!menus.isEmpty());
    QMenu* resMenu = menus.last();
    QAction* pick480 = nullptr;
    for (QAction* a : resMenu->actions()) {
        if (a->text() == QLatin1String("640x480"))
            pick480 = a;
    }
    QVERIFY(pick480);
    pick480->trigger();
    resMenu->close();
    qApp->processEvents();
    QCOMPARE(modeSpy.count(), 1);
    QCOMPARE(modeSpy.at(0).at(0).toInt(), int(V::Usb));
    QCOMPARE(modeSpy.at(0).at(1).toString(), node);
    QCOMPARE(modeSpy.at(0).at(2).toString(), QStringLiteral("MJPG"));
    QCOMPARE(modeSpy.at(0).at(3).toSize(), QSize(640, 480));
    QCOMPARE(modeSpy.at(0).at(4).toInt(), 30);

    // Format pick keeps the nearest resolution: YUYV also has 640x480.
    clickAt(sc->deviceComboRect(V::Usb, node, 0));
    const auto menus2 = sc->findChildren<QMenu*>();
    QMenu* fmtMenu = menus2.last();
    QAction* pickYuyv = nullptr;
    for (QAction* a : fmtMenu->actions()) {
        if (a->text() == QLatin1String("YUYV"))
            pickYuyv = a;
    }
    QVERIFY(pickYuyv);
    pickYuyv->trigger();
    fmtMenu->close();
    qApp->processEvents();
    QCOMPARE(modeSpy.count(), 2);
    QCOMPARE(modeSpy.at(1).at(2).toString(), QStringLiteral("YUYV"));
    QCOMPARE(modeSpy.at(1).at(3).toSize(), QSize(640, 480));
    QCOMPARE(modeSpy.at(1).at(4).toInt(), 30);

    // ---- remove chip of the SELECTED leaf --------------------------
    QSignalSpy removeSpy(sc, &V::removeEntryRequested);
    qApp->processEvents();   // paint: the selected USB leaf carries it
    QVERIFY(sc->closeChipRect().isValid());
    clickAt(sc->closeChipRect());
    QCOMPARE(removeSpy.count(), 1);
    QCOMPARE(removeSpy.at(0).at(0).toInt(), int(V::Online));
    QCOMPARE(removeSpy.at(0).at(1).toInt(), int(V::Usb));
    QCOMPARE(removeSpy.at(0).at(2).toString(), node);

    // A file leaf: no mode combos, and its own cross names the type.
    const QVector<V::DeviceEntry> videos{
        {QStringLiteral("C:/media/a.mp4"), QStringLiteral("a.mp4"),
         V::Running},
        {QStringLiteral("C:/media/b.mp4"), QStringLiteral("b.mp4"),
         V::Ready}};
    sc->setTypeEntries(V::Video, videos);
    sc->setSelection(V::Video);
    qApp->processEvents();
    QVERIFY(!sc->deviceComboRect(V::Video, QStringLiteral("C:/media/a.mp4"),
                                 0).isValid());
    QVERIFY(sc->closeChipRect().isValid());
    clickAt(sc->closeChipRect());
    QCOMPARE(removeSpy.count(), 2);
    QCOMPARE(removeSpy.at(1).at(0).toInt(), int(V::Video));
    QCOMPARE(removeSpy.at(1).at(1).toInt(), -1);
    QCOMPARE(removeSpy.at(1).at(2).toString(),
             QStringLiteral("C:/media/a.mp4"));
}

// At a small window size not all parts of the work area are reachable:
// the painted tree scrolls with the wheel; the bottom page is PINNED;
// the offset clamps at both ends.
void TestWorkspace::sourceTreeScrollsWhenShort()
{
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("source", "Input Source",
                        [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new SourceControlView(QStringLiteral("Input Source"), w);
    });
    const QString id = ws->createWindow("source", QRect(40, 40, 420, 380));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    fr->setToolbarVisible(false);
    fr->setContentMouseTransparent(false);
    auto* sc = qobject_cast<SourceControlView*>(fr->contentWidget());
    QVERIFY(sc);
    ws->resize(560, 460);
    ws->move(0, 0);
    ws->show();
    qApp->processEvents();

    using V = SourceControlView;
    // Enough discovered devices to overrun the band.
    QVector<V::DeviceEntry> cams;
    for (int i = 0; i < 8; ++i) {
        V::DeviceEntry d;
        d.key = QStringLiteral("/dev/video%1").arg(i);
        d.name = QStringLiteral("Camera %1 (usb-0000:03:00.0-1)").arg(i);
        cams.append(d);
    }
    sc->setSubDevices(V::Usb, cams);
    sc->setSubDevices(V::Ip, cams.mid(0, 4));
    for (int t = V::Video; t < V::TypeCount; ++t) {
        QVector<V::DeviceEntry> files;
        for (int i = 0; i < 4; ++i) {
            V::DeviceEntry d;
            d.key = QStringLiteral("C:/media/%1_%2.mp4").arg(t).arg(i);
            d.name = QStringLiteral("clip %1.mp4").arg(i);
            files.append(d);
        }
        sc->setTypeEntries(static_cast<V::Type>(t), files);
    }
    sc->resize(sc->width(), 240);   // force the short-window case
    qApp->processEvents();
    QVERIFY(sc->scrollMax() > 0);

    auto wheel = [sc](int dy) {
        QWheelEvent ev(QPointF(30, 60), sc->mapToGlobal(QPointF(30, 60)),
                       QPoint(), QPoint(0, dy), Qt::NoButton,
                       Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(sc, &ev);
        qApp->processEvents();
    };

    QCOMPARE(sc->scrollOffset(), 0);
    wheel(-120);   // wheel toward the user = go down the list
    QVERIFY(sc->scrollOffset() > 0);
    const int mid = sc->scrollOffset();
    wheel(-120);
    QVERIFY(sc->scrollOffset() > mid);
    wheel(-12000);   // clamp at the end
    QCOMPARE(sc->scrollOffset(), sc->scrollMax());
    wheel(12000);    // and back to the top
    QCOMPARE(sc->scrollOffset(), 0);
}

void TestWorkspace::sourceTreeScrollsWithPinnedPanel()
{
    // Exact reproduction of the reported case: the Input Source window
    // ALWAYS has a page panel under the tree (the demo opens one per
    // selection), so the panel-present branch is the only one that
    // matters in the app.
    Fixture f = makeFix();
    Workspace* ws = f.ws;
    f.reg->registerType("source", "Input Source",
                        [](QObject* parent) -> QWidget* {
        auto* w = qobject_cast<QWidget*>(parent);
        return new SourceControlView(QStringLiteral("Input Source"), w);
    });
    const QString id = ws->createWindow("source", QRect(40, 40, 420, 380));
    WorkspaceWindow* fr = frame(ws, id);
    QVERIFY(fr);
    fr->setBodyless(true);
    fr->setToolbarVisible(false);
    fr->setContentMouseTransparent(false);
    auto* sc = qobject_cast<SourceControlView*>(fr->contentWidget());
    QVERIFY(sc);
    ws->resize(560, 460);
    ws->move(0, 0);
    ws->show();
    qApp->processEvents();

    using V = SourceControlView;
    QVector<V::DeviceEntry> cams;
    for (int i = 0; i < 8; ++i) {
        V::DeviceEntry d;
        d.key = QStringLiteral("/dev/video%1").arg(i);
        d.name = QStringLiteral("Camera %1 (usb-0000:03:00.0-1)").arg(i);
        cams.append(d);
    }
    sc->setSubDevices(V::Usb, cams);
    sc->setSubDevices(V::Ip, cams.mid(0, 4));

    // The pinned page panel, as the demo builds it: 96 px, always there.
    auto* panel = new QWidget;
    panel->setFixedHeight(96);
    sc->setExtraPanel(panel);

    sc->resize(sc->width(), 240);   // short window: list overruns the band
    qApp->processEvents();
    QVERIFY(sc->scrollMax() > 0);            // was 0 before the fix
    QVERIFY(panel->height() > 0);            // panel must not vanish
    QVERIFY(panel->isVisible());
    QCOMPARE(panel->y() + panel->height(), sc->height() - 6);   // pinned

    auto wheel = [sc](int dy) {
        QWheelEvent ev(QPointF(30, 60), sc->mapToGlobal(QPointF(30, 60)),
                       QPoint(), QPoint(0, dy), Qt::NoButton,
                       Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(sc, &ev);
        qApp->processEvents();
    };
    QCOMPARE(sc->scrollOffset(), 0);
    wheel(-120);
    QVERIFY(sc->scrollOffset() > 0);
    wheel(-12000);
    QCOMPARE(sc->scrollOffset(), sc->scrollMax());
    wheel(12000);
    QCOMPARE(sc->scrollOffset(), 0);

    // Very short window: the panel is squeezed but stays visible and the
    // tree still scrolls.
    sc->resize(sc->width(), 150);
    qApp->processEvents();
    QVERIFY(panel->height() > 0);
    QVERIFY(sc->scrollMax() > 0);
    QCOMPARE(panel->y() + panel->height(), sc->height() - 6);

    // Tall window: everything fits — no scroll, panel pinned anyway.
    sc->resize(sc->width(), 560);
    qApp->processEvents();
    QCOMPARE(sc->scrollMax(), 0);
    QVERIFY(panel->height() > 0);
    QCOMPARE(panel->y() + panel->height(), sc->height() - 6);
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    TestWorkspace tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_workspace.moc"
