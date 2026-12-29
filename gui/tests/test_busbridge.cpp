// FrameBusBridge teardown ("double free or corruption" / Aborted when the
// main window closes while a capture is still active).
//
// Root cause, proven with gdb: the bridge's QtExecutor was BOTH
// a QObject child of the bridge AND owned by shared_ptr (the bridge member
// plus the bus Entry's copy, which queued pump tasks keep alive). The
// QObject parent deleted it in deleteChildren() while ~FrameBusBridge ran;
// later the bus Entry's shared_ptr released the last reference and
// _M_dispose() destroyed the same object a second time -> fasttop abort.
//
// The repro below walks the exact aboutToQuit path of the demo
// (main.cpp: bridge.reset() while a pump task is still queued): publish one
// frame, do NOT process events, destroy the bridge, then drain the queued
// task. With two owners this aborts; with one owner it exits cleanly.

#include <QCoreApplication>
#include <QTest>

#include "evision/core/FrameBus.h"
#include "video/FrameBusBridge.h"

#include <memory>

class TestBusBridge : public QObject {
    Q_OBJECT
private slots:
    void queuedPumpSurvivesBridgeDestruction();
};

void TestBusBridge::queuedPumpSurvivesBridgeDestruction()
{
    auto bridge = std::make_shared<evision::FrameBusBridge>();

    // One publish => one pump task queued on the GUI-subscription
    // QtExecutor; its lambda holds a shared_ptr to the bus Entry, and the
    // Entry holds the executor. The payload is irrelevant (the sink drops
    // the frame without metadata) — only the queued hand-off matters.
    auto frame = std::make_shared<evision::core::Frame>();
    bridge->bus().publish(frame);

    // The demo's aboutToQuit path: reset the last bridge owner while the
    // pump task is still in the event queue.
    bridge.reset();

    // Releasing the queued lambda drops the Entry and with it the last
    // executor reference. Before the fix this ran the destructor on the
    // already-freed object and aborted (fasttop / invalid pointer).
    QCoreApplication::processEvents();

    QVERIFY(true);
}

QTEST_GUILESS_MAIN(TestBusBridge)
#include "test_busbridge.moc"
