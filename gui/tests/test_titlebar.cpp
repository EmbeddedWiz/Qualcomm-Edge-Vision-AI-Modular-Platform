// ------------------------------------------------------------------ #
// TitleBar drag + move cursor. Reported defect: the main window could
// not be moved — even when the pointer stood on the title bar, the move
// cursor was not shown.
//
// Root cause covered here: the drag guard used childAt(), which reports
// the mouse-TRANSPARENT title label, so a press on the title TEXT never
// started the move. The guard must follow event DELIVERY instead.
//
// Offscreen-safe: events are sent straight to the bar, no real cursor.
// ------------------------------------------------------------------ #
#include <QtTest>
#include <QApplication>
#include <QLabel>
#include <QPushButton>
#include <QMouseEvent>

#include "shell/FramelessWindow.h"
#include "shell/TitleBar.h"

using namespace evision;

namespace {

// Mouse event with an explicit LOCAL position and an optional global
// offset — the drag delta is computed from global positions only, so the
// local position stays put and only the GLOBAL one carries the motion
// (adding the delta to both doubled it: the first test run moved the
// window 2x).
void sendMouse(QWidget* w, QEvent::Type type, const QPoint& local,
               Qt::MouseButton button, Qt::MouseButtons buttons,
               const QPoint& globalOffset = QPoint())
{
    QMouseEvent ev(type, QPointF(local),
                   QPointF(w->mapToGlobal(local) + globalOffset),
                   button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(w, &ev);
}

QLabel* titleLabel(TitleBar* bar)
{
    const auto labels = bar->findChildren<QLabel*>();
    for (QLabel* l : labels)
        if (l->text() == QStringLiteral("Edge Vision") && l->isVisible())
            return l;
    return nullptr;
}

} // namespace

class TitleBarDragTest : public QObject {
    Q_OBJECT

    // Fixture: a real frameless window with a MenuCluster bar, shown.
    struct Fixture {
        FramelessWindow win;
        TitleBar* bar = nullptr;
        explicit Fixture()
        {
            bar = new TitleBar(QStringLiteral("Edge Vision"),
                               unsigned(TitleBar::Btn::MenuCluster), nullptr);
            win.setTitleBar(bar);
            win.setContentWidget(new QWidget);
            win.resize(420, 220);
            win.move(120, 90);
            win.show();
            QApplication::processEvents();
        }
    };

private slots:
    // The reported bug: press on the title TEXT must start the move.
    void pressOnTitleTextMovesWindow()
    {
        Fixture f;
        QLabel* label = titleLabel(f.bar);
        QVERIFY2(label != nullptr, "title label not found");
        const QPoint p = label->geometry().center();
        const QPoint start = f.win.pos();

        sendMouse(f.bar, QEvent::MouseButtonPress, p, Qt::LeftButton, Qt::LeftButton);
        sendMouse(f.bar, QEvent::MouseMove, p, Qt::NoButton,
                  Qt::LeftButton, QPoint(60, 35));
        sendMouse(f.bar, QEvent::MouseButtonRelease, p, Qt::LeftButton,
                  Qt::NoButton, QPoint(60, 35));

        QCOMPARE(f.win.pos(), start + QPoint(60, 35));
    }

    // The empty stretch of the bar keeps working (the pre-fix behaviour).
    void pressOnEmptyBarMovesWindow()
    {
        Fixture f;
        const QPoint start = f.win.pos();
        // Left of the control cluster, below/next to the title: pick a
        // spot with no child at all.
        QPoint p(-1, -1);
        for (int x = f.bar->width() / 2; x < f.bar->width(); ++x) {
            if (f.bar->childAt(QPoint(x, f.bar->height() / 2)) == nullptr) {
                p = QPoint(x, f.bar->height() / 2);
                break;
            }
        }
        QVERIFY(p.x() >= 0);

        sendMouse(f.bar, QEvent::MouseButtonPress, p, Qt::LeftButton, Qt::LeftButton);
        sendMouse(f.bar, QEvent::MouseMove, p, Qt::NoButton,
                  Qt::LeftButton, QPoint(25, 15));
        sendMouse(f.bar, QEvent::MouseButtonRelease, p, Qt::LeftButton,
                  Qt::NoButton, QPoint(25, 15));

        QCOMPARE(f.win.pos(), start + QPoint(25, 15));
    }

    // A maximized window ignores move requests: the press must restore it
    // first (a maximized main window could not be moved).
    void pressOnTitleRestoresMaximizedWindow()
    {
        Fixture f;
        f.win.showMaximized();
        QApplication::processEvents();
        QVERIFY(f.win.isMaximized());

        QLabel* label = titleLabel(f.bar);
        QVERIFY(label != nullptr);
        sendMouse(f.bar, QEvent::MouseButtonPress, label->geometry().center(),
                  Qt::LeftButton, Qt::LeftButton);
        sendMouse(f.bar, QEvent::MouseButtonRelease, label->geometry().center(),
                  Qt::LeftButton, Qt::NoButton);

        QVERIFY(!f.win.isMaximized());
    }

    // A press on a real control must NOT drag the window.
    void pressOnControlDoesNotMoveWindow()
    {
        Fixture f;
        const auto buttons = f.bar->findChildren<QPushButton*>();
        QVERIFY(!buttons.isEmpty());
        QPushButton* b = buttons.first();
        const QPoint p = b->mapTo(f.bar, b->rect().center());
        const QPoint start = f.win.pos();

        sendMouse(f.bar, QEvent::MouseButtonPress, p, Qt::LeftButton, Qt::LeftButton);
        sendMouse(f.bar, QEvent::MouseMove, p, Qt::NoButton,
                  Qt::LeftButton, QPoint(60, 35));
        sendMouse(f.bar, QEvent::MouseButtonRelease, p, Qt::LeftButton,
                  Qt::NoButton, QPoint(60, 35));

        QCOMPARE(f.win.pos(), start);
    }

    // The move pointer appears over draggable spots only.
    void moveCursorOnlyOverDraggableSpots()
    {
        Fixture f;
        QLabel* label = titleLabel(f.bar);
        QVERIFY(label != nullptr);
        const QPoint onTitle = label->geometry().center();

        sendMouse(f.bar, QEvent::MouseMove, onTitle, Qt::NoButton, Qt::NoButton);
        QCOMPARE(f.bar->cursor().shape(), Qt::SizeAllCursor);

        const auto buttons = f.bar->findChildren<QPushButton*>();
        QVERIFY(!buttons.isEmpty());
        QPushButton* b = buttons.first();
        const QPoint onControl = b->mapTo(f.bar, b->rect().center());
        sendMouse(f.bar, QEvent::MouseMove, onControl, Qt::NoButton, Qt::NoButton);
        QVERIFY(f.bar->cursor().shape() != Qt::SizeAllCursor);
    }

    // Pointer leaving the bar drops the move pointer.
    void leaveDropsMoveCursor()
    {
        Fixture f;
        QLabel* label = titleLabel(f.bar);
        QVERIFY(label != nullptr);
        sendMouse(f.bar, QEvent::MouseMove, label->geometry().center(),
                  Qt::NoButton, Qt::NoButton);
        QCOMPARE(f.bar->cursor().shape(), Qt::SizeAllCursor);

        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(f.bar, &leave);
        QVERIFY(f.bar->cursor().shape() != Qt::SizeAllCursor);
    }
};

QTEST_MAIN(TitleBarDragTest)
#include "test_titlebar.moc"
