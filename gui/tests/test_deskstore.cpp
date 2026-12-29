// DeskLayoutStore round-trip + rejection tests: the persistence primitive
// behind remembering a window's position and size on close and restoring
// them on open.

#include <QApplication>
#include <QTest>

#include "workspace/DeskLayoutStore.h"
#include <QTemporaryDir>

using evision::DeskLayoutStore;
using evision::SavedDesk;
using evision::SavedWindow;

static SavedWindow makeWin(const QString& type, int x, int y, int w, int h,
                           bool collapsed = false)
{
    SavedWindow s;
    s.type = type;
    s.rect = QRect(x, y, w, h);
    s.collapsed = collapsed;
    return s;
}

class TestDeskStore : public QObject {
    Q_OBJECT
private slots:
    void roundTrip();
    void mainWindowState();
    void legacyFileHasNoWindowState();
    void emptyDeskRoundTrip();
    void overwriteKeepsValidFile();
    void missingFileIsInvalid();
    void corruptFileIsInvalid();
    void foreignVersionIsInvalid();
    void windowsOf();
};

void TestDeskStore::roundTrip()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("desk.json"));

    SavedDesk d;
    d.valid = true;
    d.locked = true;
    d.mainRect = QRect(12, 34, 1560, 842);
    d.windows = {
        makeWin(QStringLiteral("demo"), 40, 48, 520, 300),
        makeWin(QStringLiteral("video"), 424, 420, 600, 338, true),
        makeWin(QStringLiteral("live"), 40, 420, 360, 180),
    };

    QVERIFY(DeskLayoutStore::save(path, d));

    const SavedDesk back = DeskLayoutStore::load(path);
    QVERIFY(back.valid);
    QCOMPARE(back.locked, d.locked);
    QCOMPARE(back.mainRect, d.mainRect);
    QCOMPARE(back.windows.size(), 3);
    QCOMPARE(back.windows[0].type, d.windows[0].type);
    QCOMPARE(back.windows[0].rect, d.windows[0].rect);
    QCOMPARE(back.windows[0].collapsed, d.windows[0].collapsed);
    QCOMPARE(back.windows[1].type, QStringLiteral("video"));
    QCOMPARE(back.windows[1].collapsed, true);
    QCOMPARE(back.windows[2].rect, d.windows[2].rect);
}

void TestDeskStore::mainWindowState()
{
    // The main window's max/min/normal state survives a restart together
    // with the normal rect it returns to.
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("state.json"));

    SavedDesk d;
    d.valid = true;
    d.mainRect = QRect(100, 80, 1280, 720);
    d.mainMaximized = true;
    d.mainMinimized = false;
    QVERIFY(DeskLayoutStore::save(path, d));

    const SavedDesk back = DeskLayoutStore::load(path);
    QVERIFY(back.valid);
    QVERIFY(back.mainMaximized);
    QVERIFY(!back.mainMinimized);
    QCOMPARE(back.mainRect, d.mainRect);

    d.mainMaximized = false;
    d.mainMinimized = true;
    QVERIFY(DeskLayoutStore::save(path, d));
    const SavedDesk min = DeskLayoutStore::load(path);
    QVERIFY(min.valid);
    QVERIFY(!min.mainMaximized);
    QVERIFY(min.mainMinimized);
}

void TestDeskStore::legacyFileHasNoWindowState()
{
    // A legacy desk written before window-state support has no state keys:
    // it must load normally with the normal state (additive JSON, version
    // untouched).
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("legacy.json"));
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral(R"({"version": 1, "locked": false,
            "main": {"x": 10, "y": 20, "w": 800, "h": 600},
            "windows": []})").toUtf8());
    }
    const SavedDesk back = DeskLayoutStore::load(path);
    QVERIFY(back.valid);
    QVERIFY(!back.mainMaximized);
    QVERIFY(!back.mainMinimized);
    QCOMPARE(back.mainRect, QRect(10, 20, 800, 600));
}

void TestDeskStore::emptyDeskRoundTrip()
{
    // Closing every window is a legitimate desk state: the demo must reload
    // an EMPTY desk instead of silently re-creating the default windows.
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("empty.json"));

    SavedDesk d;
    d.valid = true;
    d.locked = false;
    d.mainRect = QRect(0, 0, 1024, 600);
    QVERIFY(DeskLayoutStore::save(path, d));

    const SavedDesk back = DeskLayoutStore::load(path);
    QVERIFY(back.valid);
    QVERIFY(back.windows.isEmpty());
    QCOMPARE(back.mainRect, d.mainRect);
}

void TestDeskStore::overwriteKeepsValidFile()
{
    // QSaveFile commits atomically; a second save must leave a complete,
    // loadable file (the old QFile::Truncate path could lose the desk).
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("desk.json"));

    SavedDesk a;
    a.valid = true;
    a.windows = {makeWin(QStringLiteral("demo"), 1, 2, 300, 200)};
    QVERIFY(DeskLayoutStore::save(path, a));

    SavedDesk b;
    b.valid = true;
    b.windows = {makeWin(QStringLiteral("video"), 5, 6, 600, 338),
                 makeWin(QStringLiteral("live"), 7, 8, 360, 180)};
    QVERIFY(DeskLayoutStore::save(path, b));

    const SavedDesk back = DeskLayoutStore::load(path);
    QVERIFY(back.valid);
    QCOMPARE(back.windows.size(), 2);
    QCOMPARE(back.windows[0].type, QStringLiteral("video"));
    QCOMPARE(back.windows[1].rect, b.windows[1].rect);
}

void TestDeskStore::missingFileIsInvalid()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const SavedDesk d =
        DeskLayoutStore::load(tmp.filePath(QStringLiteral("no-such.json")));
    QVERIFY(!d.valid);
}

void TestDeskStore::corruptFileIsInvalid()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("bad.json"));
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral("{ this is not json").toUtf8());
    }
    const SavedDesk d = DeskLayoutStore::load(path);
    QVERIFY(!d.valid);
}

void TestDeskStore::foreignVersionIsInvalid()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("v9.json"));
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral(R"({"version": 9, "windows": []})").toUtf8());
    }
    const SavedDesk d = DeskLayoutStore::load(path);
    QVERIFY(!d.valid);   // unknown version: never mixed into a new desk
}

void TestDeskStore::windowsOf()
{
    SavedDesk d;
    d.valid = true;
    d.windows = {
        makeWin(QStringLiteral("demo"), 1, 1, 100, 100),
        makeWin(QStringLiteral("video"), 2, 2, 200, 200),
        makeWin(QStringLiteral("demo"), 3, 3, 150, 120),
    };
    const auto demos = d.windowsOf(QStringLiteral("demo"));
    QCOMPARE(demos.size(), 2);
    QCOMPARE(demos[0].rect.x(), 1);
    QCOMPARE(demos[1].rect.x(), 3);
    QCOMPARE(d.windowsOf(QStringLiteral("video")).size(), 1);
    QCOMPARE(d.windowsOf(QStringLiteral("nope")).size(), 0);
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    TestDeskStore tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_deskstore.moc"

