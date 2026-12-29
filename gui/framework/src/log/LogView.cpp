#include "log/LogView.h"
#include "theme/Theme.h"
#include "workspace/WorkspaceWindow.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QColor>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QPolygonF>
#include <QPushButton>
#include <QPixmap>
#include <QScrollBar>
#include <QSet>
#include <QStyle>
#include <QTableWidget>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <QThread>
#include <QTime>
#include <algorithm>
#include <cmath>
#include <functional>

namespace evision {

namespace {
// The host bodyless frame: the view's parent chain ends in the
// WorkspaceWindow that reparented it as content (registry swap).
// Null when the view stands alone (tests) or in a headered frame.
WorkspaceWindow* hostFrame(QWidget* w)
{
    for (QWidget* p = w->parentWidget(); p; p = p->parentWidget())
        if (auto* fr = qobject_cast<WorkspaceWindow*>(p))
            return fr;
    return nullptr;
}
// The painted row glyph, 12x12, DPR-scaled: between the Time and the
// Message cells. IconAuto resolves the level preset (dim dot / green
// check / red ×); IconWarning is the amber triangle (the merged
// console carries an icon KIND per row) — PAINTED, no font glyphs
// (the same thin-line discipline as the strip buttons).
QIcon rowIcon(LogView::IconKind kind, LogView::Level lv, qreal dpr)
{
    if (kind == LogView::IconAuto)
        kind = lv == LogView::Success ? LogView::IconCheck
             : lv == LogView::Error   ? LogView::IconCross
             : lv == LogView::Warning ? LogView::IconWarning
                                      : LogView::IconDot;
    if (kind == LogView::IconNone)
        return QIcon();
    const int face = 12;
    const int p = qMax(face, int(qRound(face * dpr)));
    QPixmap pm(p, p);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter q(&pm);
    q.scale(p / face, p / face);
    q.setRenderHint(QPainter::Antialiasing);
    if (kind == LogView::IconCheck) {
        q.setPen(QPen(Theme::Person, 1.5, Qt::SolidLine, Qt::RoundCap));
        q.drawPolyline(QPolygonF{QPointF(2.5, 6.5), QPointF(5.0, 9.0),
                                 QPointF(9.5, 3.5)});
    } else if (kind == LogView::IconCross) {
        q.setPen(QPen(Theme::Alert, 1.5, Qt::SolidLine, Qt::RoundCap));
        q.drawLine(QPointF(3.5, 3.5), QPointF(8.5, 8.5));
        q.drawLine(QPointF(8.5, 3.5), QPointF(3.5, 8.5));
    } else if (kind == LogView::IconWarning) {
        q.setPen(QPen(Theme::FrameActive, 1.3, Qt::SolidLine, Qt::RoundCap));
        q.drawPolyline(QPolygonF{QPointF(6.0, 2.5), QPointF(10.0, 9.5),
                                 QPointF(2.0, 9.5), QPointF(6.0, 2.5)});
        q.drawLine(QPointF(6.0, 5.5), QPointF(6.0, 7.3));
        q.drawPoint(QPointF(6.0, 8.6));
    } else {
        q.setPen(Qt::NoPen);
        q.setBrush(Theme::TextDim);
        q.drawEllipse(QPointF(6.0, 6.0), 1.8, 1.8);
    }
    return QIcon(pm);
}
// Row INSERTs do NOT recompute the table's scrollbar ranges (Qt quirk:
// max stayed 0 after 30 inserts; only a geometry refresh recomputes
// them) — after Clear + re-stream the wheel would die. Re-export the
// protected refresh so append() can force it. The icon column's width:
// 12 px painted glyph + a 2 px air on each side (no item padding — the
// console must pack the time and the message tightly on a narrow
// screen).
constexpr int kIconW = 16;
class LogTable : public QTableWidget {
public:
    using QTableWidget::QTableWidget;
    void refreshRange() { updateGeometries(); }
};
} // namespace

// The overflow-row text LOOP (LogView's doc block): the ACTIVE row's
// value streams LEFTWARD, ONE direction only (the ping-pong motion read
// as jerky), and ENDLESSLY: the tail is followed by a dim " ... "
// separator and then the SAME value loops again. Exactly ONE value is
// involved: the active row's own text. Earlier this was a multi-
// message conveyor (each new event joined the stream), but then the
// active cell kept scrolling OLD messages — the lap grew without bound
// (period 1.1k→11k px measured on the desk) and the row the user was
// looking at showed someone else's text. One row, one value, one lap.
// The loop NEVER drains on its own: it ends only on clear(), a
// selection move, or a resize that makes the value fit.
// PAINTED BY THE MarqueeDelegate ON THE ACTIVE ROW'S CELL — Qt 6.10
// dropped QTableView::setItemWidget, so no item-widget (this also
// bounds the CPU: one cell repaint per tick). 6 px left inset matches
// the QSS item padding.
class Marquee {
public:
    explicit Marquee(const QString& text, const QColor& color)
        : m_text(text), m_color(color)
    {
        m_dim = m_color;
        m_dim.setAlpha(110);   // the separator sits behind the text
    }
    const QString& text() const { return m_text; }
    int offset() const { return int(m_off); }
    // The FULL lap length, px (the value + its separator): the loop
    // phase repeats after this span.
    int period(const QFontMetrics& fm) const
    {
        return fm.horizontalAdvance(m_text) + sepW(fm);
    }
    // One tick: +step px LEFTWARD, phase re-based every lap. A time-
    // based fractional offset (see paint()) — never pixel-quantized.
    void advance(double step, const QFontMetrics& fm)
    {
        const double lap = period(fm);
        if (lap <= 0.0)
            return;
        m_off += step;
        if (m_off >= lap)
            m_off -= lap * std::floor(m_off / lap);   // keep the phase
    }
    // Paint the loop into the cell rect. bg is the cell's background
    // (Theme::Panel, or the selection tint when the user pinned the row
    // — the marquee must not wipe the highlight).
    void paint(QPainter& p, const QRect& cell, const QFont& font,
               const QFontMetrics& fm, const QColor& bg) const
    {
        // The view's painter is REUSED across every cell of one
        // paintEvent and is NOT cell-clipped: the clip MUST be taken
        // (without it the leftward flow bleeds into the icon/time
        // columns) and, more crucially, RESTORED — a leaked clip left
        // the view painting every LATER cell clipped to this marquee
        // rect: rows vanished until the next paintEvent / a mouse-move
        // repaint.
        p.save();
        p.setClipRect(cell);
        p.fillRect(cell, bg);
        p.setFont(font);
        const int y = cell.y() + (cell.height() - fm.height()) / 2 + fm.ascent();
        // SUB-PIXEL SMOOTH: the pixel-quantum 2 px/30 ms tick read as
        // jittery, so a fractional translate + AA'd drawText — the
        // position is time-based, not pixel-quantized. NO left inset:
        // the static rows' 6 px QSS item padding made the loop's
        // leading edge read as shifted. The item padding is gone too,
        // so the static text and the loop start on the same pixel — the
        // cell's own left edge.
        p.translate(cell.x() - m_off, 0.0);
        const double span = cell.width();
        const double w = fm.horizontalAdvance(m_text);
        const double lap = w + sepW(fm);
        if (lap <= 0.0) {
            p.restore();
            return;
        }
        // The value + its separator repeated as many times as the
        // viewport can show. The window after translate is
        // [m_off, m_off + span], so copies must be generated up to
        // span + m_off — bounding the loop at `span` left the cell
        // EMPTY behind the sliding tail (the next copy starts beyond
        // the old bound and never got painted until the phase wrapped).
        for (double x = 0; x < span + m_off; x += lap) {
            if (x + w > 0) {
                p.setPen(m_color);
                p.drawText(x, y, m_text);
            }
            if (x + lap > 0) {
                p.setPen(m_dim);
                p.drawText(x + w, y, QStringLiteral(" ... "));
            }
        }
        p.restore();
    }
private:
    static int sepW(const QFontMetrics& fm)
    {
        return fm.horizontalAdvance(QStringLiteral(" ... "));
    }
    QString m_text;     // the ACTIVE row's value (the only thing looping)
    double m_off = 0;   // px scrolled off the front (fractional)
    QColor m_color;
    QColor m_dim;
};

// The active row's loop painter: column 2 (Message) of the ACTIVE row
// streams; every other cell keeps the view's static item paint. The row
// is held by ITEM, not by index — fresh rows landing above shift the
// index, the item identity does not.
class MarqueeDelegate : public QStyledItemDelegate {
public:
    MarqueeDelegate(QWidget* parent) : QStyledItemDelegate(parent) {}
    void setConveyor(Marquee* m, QTableWidgetItem* item)
    {
        m_mq = m;
        m_item = item;
    }
    void paint(QPainter* p, const QStyleOptionViewItem& opt,
               const QModelIndex& idx) const override
    {
        if (idx.column() == 2 && m_mq && m_item
            && idx.row() == m_item->row()) {
            m_mq->paint(*p, opt.rect, opt.font, opt.fontMetrics,
                        cellBg(opt));
            return;
        }
        // Time + Message are painted HERE, not by the style: the style
        // adds its own text margin (~4 px) inside the cell, so the time
        // could never butt up against the message on a narrow screen.
        // The text now starts on the cell's first pixel — the same
        // pixel the marquee starts on.
        if (idx.column() == 1 || idx.column() == 2) {
            paintTextCell(*p, opt, idx);
            return;
        }
        QStyledItemDelegate::paint(p, opt, idx);
    }
private:
    // The selection tint: a translucent Accent over Panel (the QSS
    // item:selected rule) — re-created here so a full-cell fill does not
    // wipe the pinned row's highlight.
    static QColor cellBg(const QStyleOptionViewItem& opt)
    {
        QColor bg = Theme::Panel;
        if (opt.state & QStyle::State_Selected) {
            const QColor a = Theme::Accent;
            const double f = 0.16;
            bg = QColor(int(bg.red() * (1.0 - f) + a.red() * f),
                        int(bg.green() * (1.0 - f) + a.green() * f),
                        int(bg.blue() * (1.0 - f) + a.blue() * f));
        }
        return bg;
    }
    // Zero-inset single-line text: fill the cell, elide to its width,
    // draw from the left edge. Honors the item's ForegroundRole +
    // FontRole (the per-row color / font of the merged console type).
    static void paintTextCell(QPainter& p, const QStyleOptionViewItem& opt,
                              const QModelIndex& idx)
    {
        p.save();
        p.fillRect(opt.rect, cellBg(opt));
        QFont f = opt.font;
        const QVariant fv = idx.data(Qt::FontRole);
        if (fv.isValid())
            f = fv.value<QFont>();
        p.setFont(f);
        QColor fg = Theme::Text;
        const QVariant cv = idx.data(Qt::ForegroundRole);
        if (cv.isValid()) {
            const QColor c = cv.value<QBrush>().color();
            if (c.isValid())
                fg = c;
        }
        p.setPen(fg);
        const QFontMetrics fm(f);
        const QString text = idx.data(Qt::DisplayRole).toString();
        const QString shown = fm.elidedText(text, Qt::ElideRight,
                                            opt.rect.width());
        const int y = opt.rect.y()
                    + (opt.rect.height() - fm.height()) / 2 + fm.ascent();
        p.drawText(opt.rect.x(), y, shown);
        p.restore();
    }
    Marquee* m_mq = nullptr;
    QTableWidgetItem* m_item = nullptr;
};

// Compact panel top chrome: the header row is 16 px buttons (the row
// itself ~18 px) and the table is FULL-BLEED — no 4 px content gap, no
// table border of its own. The panel edge IS the frame's 1 px ring: one
// thin line, nothing more.
// Row density: pinned Fixed sections at the data font's metric height
// + 2 px air (air <= 1/4 of the row; measured pre-fix pitch ~24 px =
// ~1.5 rows of air).
LogView::LogView(const QString& title, QWidget* parent) : QWidget(parent)
{
    setContentsMargins(0, 0, 0, 0);
    // Hover moves must reach the chrome-forwarding handlers: without
    // mouse tracking Qt delivers moves only while a button is DOWN, so
    // the frame's close-chip hover never fired over this content —
    // the chip stayed invisible after unfreezing while its press path
    // still closed the window.
    setMouseTracking(true);

    Q_UNUSED(title);   // the UNIFIED frame header paints the title
    // UNIFIED HEADER: no own title row and no own collapse button — the
    // host frame's 26 px band carries [title] … [extras] [–][×]. The
    // extras are this console's DATA actions: the All/Info/Warn/Errors
    // filter chips and Clear.

    const QString btnStyle = QStringLiteral(
        "QPushButton { background: %1; border: 1px solid %2; color: %3;"
        " border-radius: 2px; padding: 0px 6px; }"
        "QPushButton:hover { background: %4; }"
        "QPushButton:pressed { background: %5; }")
        .arg(Theme::Panel2.name(), Theme::Border.name(), Theme::Text.name(),
             Theme::Panel.name(), Theme::Bg.name());

    m_clear = new QPushButton(QStringLiteral("Clear"), this);
    m_clear->setObjectName(QStringLiteral("evisionLogClear"));
    m_clear->setFont(Theme::consoleFont(8));
    m_clear->setFixedHeight(16);
    m_clear->setCursor(Qt::PointingHandCursor);
    m_clear->setStyleSheet(btnStyle);

    // Micro-filter chips (the Filter doc in the .h): same 16 px / uiFont(8)
    // language as Clear; the checked chip fills with Accent. The Errors
    // chip text carries the live count ("Errors 3").
    const QString chipStyle = QStringLiteral(
        "QPushButton { background: %1; border: 1px solid %2; color: %3;"
        " border-radius: 2px; padding: 0px 5px; }"
        "QPushButton:hover { background: %4; }"
        "QPushButton:checked { background: %5; border: 1px solid %5;"
        " color: %6; }")
        .arg(Theme::Panel2.name(), Theme::Border.name(), Theme::Text.name(),
             Theme::Panel.name(), Theme::Accent.name(), Theme::Bg.name());
    auto makeChip = [this, &chipStyle](const QString& text,
                                       const QString& name) {
        auto* b = new QPushButton(text, this);
        b->setObjectName(name);
        b->setFont(Theme::consoleFont(8));
        b->setFixedHeight(16);
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setStyleSheet(chipStyle);
        return b;
    };
    m_chipAll = makeChip(QStringLiteral("All"),
                         QStringLiteral("evisionLogFilterAll"));
    m_chipInfo = makeChip(QStringLiteral("Info"),
                          QStringLiteral("evisionLogFilterInfo"));
    m_chipWarn = makeChip(QStringLiteral("Warn"),
                          QStringLiteral("evisionLogFilterWarn"));
    m_chipErr = makeChip(QStringLiteral("Errors"),
                         QStringLiteral("evisionLogFilterErrors"));
    // All = master reset (nothing filtered); the three level chips are
    // independent toggles. All starts lit.
    m_chipAll->setChecked(true);
    m_chipAll->setToolTip(QStringLiteral("Show every level (resets the toggles)"));
    m_chipInfo->setToolTip(QStringLiteral("Info + Success rows"));
    m_chipWarn->setToolTip(QStringLiteral("Warning rows"));
    m_chipErr->setToolTip(QStringLiteral("Error rows"));

    // The header EXTRA ROW handed to the host frame: filter chips +
    // Clear, in one transparent container the frame reparents into its
    // 26 px band (right of the title, left of the –/×). The frame owns
    // its visibility: the whole row disappears in the collapsed band.
    m_extras = new QWidget(this);
    m_extras->setObjectName(QStringLiteral("evisionLogExtras"));
    m_extras->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* ex = new QHBoxLayout(m_extras);
    ex->setContentsMargins(0, 0, 0, 0);
    ex->setSpacing(4);
    ex->addWidget(m_chipAll);
    ex->addWidget(m_chipInfo);
    ex->addWidget(m_chipWarn);
    ex->addWidget(m_chipErr);
    ex->addWidget(m_clear);

    // The entry table: Time (fixed) | Message (stretch), NEWEST FIRST.
    // No row numbers, no grid lines; the column-name band is the
    // MINIMAL 12 px, the rows pinned dense (below).
    m_table = new LogTable(0, 3, this);
    m_table->setObjectName(QStringLiteral("evisionLogTable"));
    m_table->setFont(Theme::consoleFont(9));
    // QTableWidget wraps item text BY DEFAULT (Qt doc): one long log line
    // became a 2-line row = the "stretched rows" look. OFF: rows are
    // always one line, overflow is clipped (the active row's full text
    // streams in the conveyor instead).
    m_table->setWordWrap(false);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    // The message column STRETCHES to the window width: no scroll line,
    // no field growth — an over-long row does not move the columns; the
    // NEWEST row animates inside its field instead (the Marquee,
    // installed in append()).
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    // The column-name band: HIDDEN by default (the frozen-desk state —
    // the names disappear, freeing space for the content);
    // setDeskEditable(true) (the unfrozen desk) shows it + makes the
    // widths user-adjustable.
    m_table->setHorizontalHeaderLabels(
        {QString(), QStringLiteral("Time"), QStringLiteral("Message")});
    auto* hh = m_table->horizontalHeader();
    hh->setVisible(false);
    hh->setFixedHeight(16);
    hh->setFont(Theme::consoleFont(8));
    hh->setSectionsClickable(false);
    hh->setHighlightSections(false);
    hh->setMinimumSectionSize(20);
    // The icon column: 12 px painted glyph + 2 px air each side.
    m_table->setColumnWidth(0, kIconW);
    // The Time column is sized from the FONT: the "HH:mm:ss" advance +
    // a 4 px breathing gap. Cells paint with ZERO inset (see the
    // delegate), so this width IS the visible gap — on a narrow desk the
    // user drags it down and the time sits right against the message.
    const int timeW =
        QFontMetrics(m_table->font()).horizontalAdvance(
            QStringLiteral("HH:mm:ss")) + 4;
    m_table->setColumnWidth(1, timeW);
    m_table->verticalHeader()->setVisible(false);
    // DENSE ROWS: pin the sections in Fixed mode at ascent+descent+1 —
    // the tightest unclipped line (fm.height() carries the leading,
    // which read as stretched rows). A stylesheet-polished view
    // otherwise inflates sections to its style sizeHint (~24 px); only
    // Fixed keeps the pinned value.
    const QFontMetrics fm(m_table->font());
    m_rowH = qMax(13, fm.ascent() + fm.descent() + 1);
    // The style's minimumSectionSize (~22-24 px on polished Win) silently
    // CLAMPS Fixed sections upward — measured minSec=24, so the 16 px
    // pin measured back as 24 px pitch. Lift the floor first.
    m_table->verticalHeader()->setMinimumSectionSize(13);
    m_table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_table->verticalHeader()->setDefaultSectionSize(m_rowH);
    m_table->installEventFilter(this);   // re-pin on font re-polish
    // CHROME-CLAIM on the interactive children: the opaque console's
    // children (the table viewport, its scrollbar,
    // the title label) sit UNDER the frame's 8-zone resize ring + the
    // close-chip corner and would swallow every press/move there —
    // the frame never learned of them, so no resize, no size cursor.
    // The filter (chromeFilter) forwards the frame-owned events and
    // mirrors the ring's cursor. Tracking makes button-down moves keep
    // arriving even though the frame, not the child, owns the drag.
    m_table->viewport()->installEventFilter(this);
    m_table->viewport()->setMouseTracking(true);
    m_table->verticalScrollBar()->installEventFilter(this);
    m_table->verticalScrollBar()->setMouseTracking(true);
    // The extras container follows its QObject through the frame
    // reparent, so the filter keeps working after the move.
    m_extras->installEventFilter(this);
    m_extras->setMouseTracking(true);
    m_table->setShowGrid(false);
    m_table->setFrameShape(QFrame::NoFrame);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setSelectionBehavior(QAbstractItemView::SelectItems);
    // NO PAINTED scroll lines: the bars stay hidden; their ranges still
    // drive the wheel (vertical) and the marquee travel. Default
    // per-ROW vertical stepping.
    m_table->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_table->setFocusPolicy(Qt::ClickFocus);
    // The marquee tick (the class doc): 30 ms, 2 px leftward — a
    // readable ticker; the " ... " separator IS the pause between
    // laps of the one-way loop.
    m_mqTimer = new QTimer(this);
    // 15 ms + PreciseTimer + ~1 px step = 66 px/s, 66 Hz (the coarse
    // 30 ms/2 px tick read as jerky).
    m_mqTimer->setInterval(15);
    m_mqTimer->setTimerType(Qt::PreciseTimer);
    connect(m_mqTimer, &QTimer::timeout, this, [this] { advanceMarquee(); });
    // The conveyor's paint: the active row's message cell streams via
    // a delegate (Qt 6.10 dropped QTableView::setItemWidget).
    m_mqDel = new MarqueeDelegate(m_table);
    m_table->setItemDelegate(m_mqDel);
    // Selection tint: the theme's Accent (steel blue = selection/WORKING
    // semantic) at low alpha over Panel — a quiet highlight that keeps
    // the row's level tint readable. The default Qt highlight (bright
    // blue, or the focus outline around the whole table) reads as the
    // tell-tale "default Qt" look.
    QColor sel = Theme::Accent;
    sel.setAlphaF(0.16f);
    m_table->setStyleSheet(QStringLiteral(
        "QTableWidget { background: %1; border: none; color: %2;"
        " gridline-color: transparent; }"
        "QTableWidget:focus { outline: none; }"
        // No horizontal item padding: the message text starts at the
        // cell's left edge, exactly where the marquee loop starts.
        "QTableWidget::item { padding: 0px; }"
        "QTableWidget::item:selected { background: %3; }"
        "QHeaderView { background: %4; }"
        "QHeaderView::section { background: %4; color: %5; border: none;"
        " border-bottom: 1px solid %6; padding: 0px 6px; }")
        .arg(Theme::Panel.name(), Theme::Text.name(), sel.name(QColor::HexArgb),
             Theme::Panel2.name(), Theme::TextDim.name(),
             Theme::Border.name()));

    // The header row lives in the host frame now: the extras container
    // is reparented into the 26 px band and the frame's [–][×] own the
    // window actions. The content keeps only the table.
    m_headH = 0;

    // ZERO margins: the table runs edge to edge — the frame's 1 px ring
    // is the panel's only border.
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->addWidget(m_table);

    // Clear: the framework only ASKS (clearRequested); the save-log
    // prompt + *.log write + the actual clear() are the host's policy
    // (the demo wires them). No host wiring = no-op button.
    connect(m_clear, &QPushButton::clicked, this, [this] {
        emit clearRequested();
    });
    // Filter chips: All = reset; the level chips are INDEPENDENT
    // toggles — each click flips its own bucket bit, and the last one
    // switched off returns to All (nothing filtered).
    connect(m_chipAll, &QPushButton::clicked, this,
            [this] { setFilter(ShowAll); });
    connect(m_chipInfo, &QPushButton::clicked, this,
            [this] { toggleLevel(FilterInfo); });
    connect(m_chipWarn, &QPushButton::clicked, this,
            [this] { toggleLevel(FilterWarn); });
    connect(m_chipErr, &QPushButton::clicked, this,
            [this] { toggleLevel(FilterError); });
    // ACTIVE ROW: a click pins the selected row as the animation target;
    // an EMPTY selection returns to the head. (selectionChanged is a
    // PROTECTED signal — QTableWidget's public, no-arg
    // itemSelectionChanged fires the same cases.)
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this]() {
        // A rowsInserted shift RE-FIRES this signal with the SAME items
        // (the selection follows its items): re-seeding then reset the
        // running conveyor's offset on every append — track the item
        // set and only re-anchor on a REAL selection change.
        QSet<QTableWidgetItem*> now;
        for (QTableWidgetItem* it : m_table->selectedItems())
            now.insert(it);
        if (now == m_pinned)
            return;
        m_pinned = now;
        // The ACTIVE row is an ITEM identity: the selection, or (when
        // unpinned) the newest row — from here on it slides down with
        // its row as fresh entries land above it.
        if (now.isEmpty())
            m_activeItem = m_table->item(0, 2);
        else
            m_activeItem = m_table->item((*now.begin())->row(), 2);
        repositionMarquee();
    });
    // Clipboard copy: a double-click on a row puts its text on the
    // clipboard; a multi-row selection copies whole.
    connect(m_table, &QTableWidget::cellDoubleClicked, this,
            [this](int row, int) { copyRow(row); });
    // Wire the ingress: every logReceived() — emitted from the GUI
    // thread OR a worker thread (Qt queues it) — lands in dispatchLog()
    // on the GUI thread. This is the whole payload surface a producer
    // has to know about (no widget internals, no direct slot calls).
    connect(this, &LogView::logReceived, this,
            [this](int level, const QString& time, const QString& text) {
        dispatchLog(level, time, text);
    });
    // postLog() coalescer: ONE batched row insert per GUI frame, so a
    // burst can never stall the event loop (see the header doc block:
    // the console must not steal cycles from an NPU/DSP meter).
    m_flushTimer = new QTimer(this);
    m_flushTimer->setSingleShot(true);
    m_flushTimer->setInterval(16);
    connect(m_flushTimer, &QTimer::timeout, this, [this] { flushPending(); });
}

// Producer-side ingress (see the header): never touches a widget off
// the GUI thread and never blocks the caller — the work is posted.
void LogView::postLog(int level, const QString& time, const QString& text)
{
    if (QThread::currentThread() == thread()) {
        dispatchLog(level, time, text);
        return;
    }
    QMetaObject::invokeMethod(
        this, [this, level, time, text] { dispatchLog(level, time, text); },
        Qt::QueuedConnection);
}

void LogView::postNow(int level, const QString& text)
{
    postLog(level, QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
            text);
}

void LogView::dispatchLog(int level, const QString& time, const QString& text)
{
    m_pending.append({ level, time, text });
    // Cap the buffer: a producer flooding faster than the frame rate
    // must not grow the queue without bound between two flushes.
    const int cap = qMax(1, m_maxRows);
    while (m_pending.size() > cap)
        m_pending.removeFirst();
    if (!m_flushTimer->isActive())
        m_flushTimer->start();
}

int LogView::maxRows() const { return m_maxRows; }

void LogView::setMaxRows(int rows)
{
    m_maxRows = qMax(1, rows);
    while (m_table->rowCount() > m_maxRows) {
        const int last = m_table->rowCount() - 1;
        // The trimmed row may be the ACTIVE (or animating) one: release
        // the markers BEFORE the item dies or they would dangle.
        if (m_mqItem && m_mqItem->row() == last)
            demoteMarquee();            // stops the loop + nulls m_mqItem
        if (m_activeItem && m_activeItem->row() == last)
            m_activeItem = nullptr;
        m_table->removeRow(last);
    }
}

// One batched insert per frame: the rows land newest-first, then the
// active row / marquee / scroll range are fixed up ONCE (not per row).
void LogView::flushPending()
{
    if (m_pending.isEmpty())
        return;
    const QVector<PendingRow> batch = std::move(m_pending);
    m_pending.clear();
    m_batching = true;
    // Oldest first: every append lands at row 0, so the batch's LAST
    // (newest) entry ends at the head — the chronological order holds.
    for (int i = 0; i < batch.size(); ++i) {
        const int lv = qBound(0, batch[i].level, int(Level::Warning));
        append(Level(lv), batch[i].time, batch[i].text);
    }
    m_batching = false;

    const auto sel = m_table->selectedItems();
    if (sel.isEmpty()) {
        // Nothing was being read before the burst: the newest VISIBLE
        // row of the batch becomes the active one.
        if (!m_activeItem || m_activeItem->row() < 0) {
            const int vr = firstVisibleRow();
            m_activeItem = vr >= 0 ? m_table->item(vr, 2) : nullptr;
        }
        // A NEW message must not restart the loop (the animation keeps
        // running without jerks as messages arrive). Keep the running
        // Marquee when the active row and its value survived the batch
        // — only re-seed when they changed.
        const bool sameLoop = m_mq && m_mqItem == m_activeItem
            && m_mq->text() == m_activeItem->text();
        if (sameLoop)
            repaintCell(m_activeItem ? m_activeItem->row() : -1);
        else
            repositionMarquee();
        m_table->scrollToTop();
    } else {
        m_activeItem = selMessageItem();
        if (m_mq)
            setConveyorItem(m_activeItem);
        else
            repositionMarquee();
    }
    static_cast<LogTable*>(m_table)->refreshRange();
}

void LogView::append(Level level, const QString& time, const QString& text)
{
    RowSpec row;
    row.level = level;
    row.time = time;
    row.text = text;
    append(row);
}

void LogView::append(const RowSpec& row)
{
    // Newest first: the fresh row lands at row 0, under the column
    // header. Both cells of the row take the level's tint (a log row
    // reads as ONE line, not two cells).
    m_table->insertRow(0);
    m_table->setRowHeight(0, m_rowH);   // keep the dense pin on re-polish
    // RING CAP: drop the oldest rows past the cap (bounded memory and
    // bounded repaint cost on the board). An active row can only be
    // trimmed away when the whole table is tiny — release the marker
    // before the item dies (it would dangle).
    while (m_table->rowCount() > m_maxRows) {
        const int last = m_table->rowCount() - 1;
        // The level counters follow the ring trim (the badge must not
        // count rows that no longer exist).
        const int lv = rowLevel(last);
        if (lv == Error && m_errCount > 0)
            --m_errCount;
        else if (lv == Warning && m_warnCount > 0)
            --m_warnCount;
        if (m_activeItem && m_activeItem->row() == last) {
            demoteMarquee();
            m_activeItem = nullptr;
        }
        if (m_mqItem && m_mqItem->row() == last)
            m_mqItem = nullptr;
        m_table->removeRow(last);
    }
    // Color: the row's OWN color wins (the merged console type carries
    // arbitrary highlight colors); otherwise the level preset.
    const QColor tint = row.color.isValid()       ? row.color
                      : row.level == Error        ? Theme::Alert
                      : row.level == Success      ? Theme::Person
                      : row.level == Warning      ? Theme::FrameActive
                                                  : Theme::Text;
    // The level glyph BETWEEN time and message: painted, 12 px,
    // centered — it carries the level's color, the cells only carry
    // their text tint.
    auto* ico = new QTableWidgetItem();
    const QIcon glyph = rowIcon(row.icon, row.level,
                                qMax(1.0, devicePixelRatioF()));
    if (!glyph.isNull())
        ico->setIcon(glyph);
    ico->setTextAlignment(Qt::AlignCenter);
    // The row's level rides the icon item (the filter reads it back).
    ico->setData(Qt::UserRole, int(row.level));
    ico->setFlags(ico->flags() & ~Qt::ItemIsEditable);
    if (row.level == Error)
        ++m_errCount;
    else if (row.level == Warning)
        ++m_warnCount;
    auto* t = new QTableWidgetItem(row.time);
    auto* msg = new QTableWidgetItem(row.text);
    // Per-row font: family / weight / italic; empty defaults keep the
    // console's data font. Error rows use the SAME size in a slightly
    // thinner weight — the red tint and the × carry the emphasis, not
    // a bolder face.
    const bool light = row.level == Error && row.weight < 0;
    const bool styled = !row.fontFamily.isEmpty() || row.weight >= 0
                     || row.italic || light;
    QFont rowFont;
    if (styled) {
        rowFont = m_table->font();
        if (!row.fontFamily.isEmpty())
            rowFont.setFamily(row.fontFamily);
        if (row.weight >= 0)
            rowFont.setWeight(QFont::Weight(row.weight));
        else if (light)
            rowFont.setWeight(QFont::Light);
        rowFont.setItalic(row.italic);
    }
    for (QTableWidgetItem* cell : {t, msg}) {
        cell->setForeground(QBrush(tint));
        cell->setFlags(cell->flags() & ~Qt::ItemIsEditable);
        // Vertically centered in the dense row (top-aligned text in a
        // tall row is where the "air between lines" look came from).
        cell->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        if (styled)
            cell->setFont(rowFont);
    }
    m_table->setItem(0, 0, ico);
    m_table->setItem(0, 1, t);
    m_table->setItem(0, 2, msg);
    // Micro-filter: a row outside the current view stays in the table
    // (counters, ring cap) but is hidden, and it never becomes the
    // active head — the visible top row keeps the marquee.
    const bool hidden = !matchesFilter(row.level);
    m_table->setRowHidden(0, hidden);
    updateFilterChips();
    // The ACTIVE row: only the active (selected) row animates, and it
    // stays active at the top as new rows arrive.
    //  - the active row is held by ITEM. A pinned selection is that
    //    item; otherwise the row that was already being read stays
    //    active and SLIDES DOWN as fresh rows land above it. Only when
    //    nothing is active does the fresh head become the active row.
    //  - the running loop keeps its phase on its own row (the moved
    //    item). It is re-seeded only when the active ITEM changes.
    const auto sel = m_table->selectedItems();
    if (!sel.isEmpty()) {
        m_activeItem = selMessageItem();
    } else if ((!m_activeItem || m_activeItem->row() < 0) && !hidden) {
        m_activeItem = msg;   // nothing was being read: the fresh head
    }
    if (m_batching)
        return;               // flushPending() fixes up once for the batch

    const int ar = activeRow();
    const bool sameLoop = m_mq && m_mqItem == m_activeItem
        && m_mq->text() == m_activeItem->text();
    if (sameLoop) {
        repaintCell(ar);      // same row, same value: phase continues
    } else {
        repositionMarquee();
    }
    static_cast<LogTable*>(m_table)->refreshRange();
    if (sel.isEmpty()) {
        // The streaming log keeps its head in view; the active row (if
        // it is an older one) slides down by one row per fresh event.
        m_table->scrollToTop();
    } else if (m_table->verticalScrollBar()->value() == 0) {
        // The fresh row landed ABOVE the pinned one: keep it
        // pixel-stable (the eye must not lose the continuation). A
        // pinned read otherwise keeps its scroll.
        m_table->verticalScrollBar()->setValue(m_rowH);
    }
}

void LogView::clear()
{
    demoteMarquee();
    m_activeItem = nullptr;
    m_pinned.clear();
    m_table->setRowCount(0);
    m_errCount = 0;
    m_warnCount = 0;
    updateFilterChips();
}

// ---- Micro-filter (the Filter doc in the .h) ---------------------- #
bool LogView::matchesFilter(Level level) const
{
    // All mode shows everything; otherwise the OR of the lit buckets:
    // Success rides the Info bucket (a green-tinted info line, not a
    // warning).
    if (m_allMode)
        return true;
    int bit = FilterInfo;
    switch (level) {
    case Info:
    case Success: bit = FilterInfo; break;
    case Warning: bit = FilterWarn; break;
    case Error:   bit = FilterError; break;
    }
    return (m_levelMask & bit) != 0;
}

int LogView::rowLevel(int row) const
{
    const QTableWidgetItem* ico = m_table->item(row, 0);
    return ico ? ico->data(Qt::UserRole).toInt() : int(Info);
}

bool LogView::rowVisible(int row) const
{
    return row >= 0 && row < m_table->rowCount()
        && !m_table->isRowHidden(row);
}

int LogView::firstVisibleRow() const
{
    for (int r = 0; r < m_table->rowCount(); ++r)
        if (!m_table->isRowHidden(r))
            return r;
    return -1;
}

QPushButton* LogView::filterChip(Filter f) const
{
    // A preset maps to its own chip; the full mask maps to All.
    if (f == FilterInfo)
        return m_chipInfo;
    if (f == FilterWarn)
        return m_chipWarn;
    if (f == FilterError)
        return m_chipErr;
    return m_chipAll;
}

void LogView::updateFilterChips()
{
    if (!m_chipAll)
        return;
    // All is lit ONLY in All mode; pressing any of the other three
    // level chips dims it.
    m_chipAll->setChecked(m_allMode);
    const bool levelsOn = !m_allMode;
    m_chipInfo->setChecked(levelsOn && (m_levelMask & FilterInfo) != 0);
    m_chipWarn->setChecked(levelsOn && (m_levelMask & FilterWarn) != 0);
    m_chipErr->setChecked(levelsOn && (m_levelMask & FilterError) != 0);
    // Live count badge: a fault stays countable under any filter.
    const QString txt = m_errCount > 0
        ? QStringLiteral("Errors %1").arg(m_errCount)
        : QStringLiteral("Errors");
    if (m_chipErr->text() != txt)
        m_chipErr->setText(txt);
}

void LogView::setFilter(Filter f)
{
    // Programmatic preset: replaces the whole mask ("show exactly this
    // class"). FilterNone (all buckets off) means All.
    const int mask = f == FilterNone ? int(FilterAny) : int(f);
    const bool all = mask == FilterAny;
    if (m_allMode == all && m_levelMask == mask) {
        updateFilterChips();   // a re-click keeps the chips in sync
        return;
    }
    m_allMode = all;
    m_levelMask = mask;
    applyFilter();
    updateFilterChips();
}

void LogView::toggleLevel(Filter bit)
{
    // One chip click: Info/Warn/Errors are toggle buttons; All releases
    // all three. Leaving All mode, the FIRST click selects exactly that
    // bucket (that chip lights, All dims); afterwards the clicks add
    // and remove buckets. Switching the LAST chip off means "nothing
    // filtered" -> back to All.
    if (m_allMode) {
        m_allMode = false;
        m_levelMask = int(bit);
    } else {
        m_levelMask ^= int(bit);
        if ((m_levelMask & FilterAny) == 0) {
            m_allMode = true;
            m_levelMask = FilterAny;
        }
    }
    applyFilter();
    updateFilterChips();
}

void LogView::applyFilter()
{
    for (int r = 0; r < m_table->rowCount(); ++r)
        m_table->setRowHidden(r, !matchesFilter(Level(rowLevel(r))));
    // A pinned row that just vanished cannot stay selected.
    bool selHidden = false;
    for (QTableWidgetItem* it : m_table->selectedItems())
        if (it->row() >= 0 && m_table->isRowHidden(it->row()))
            selHidden = true;
    if (selHidden) {
        m_table->clearSelection();
        m_pinned.clear();
    }
    // Re-anchor the active/marquee row onto the visible set.
    if (m_activeItem && (m_activeItem->row() < 0
                         || m_table->isRowHidden(m_activeItem->row()))) {
        demoteMarquee();
        m_activeItem = nullptr;
    }
    if (!m_activeItem) {
        const int vr = firstVisibleRow();
        m_activeItem = vr >= 0 ? m_table->item(vr, 2) : nullptr;
    }
    repositionMarquee();
    if (m_activeItem)
        m_table->scrollToItem(m_activeItem, QAbstractItemView::PositionAtTop);
    static_cast<LogTable*>(m_table)->refreshRange();
}

// CollapsibleContent (see the .h): the frame hides the whole content
// on collapse, so this only keeps the chip/Clear state consistent.
// The running marquee is KEPT (a collapse must not interrupt the
// animation): the item-widget hides with the table, the timer keeps
// driving it, the unfold resumes the loop from its current offset —
// no reset.
void LogView::fold(bool hidden)
{
    m_table->setVisible(!hidden);
    // Clear and the filter chips are DATA actions whose meaning lives
    // in the (now folded-away) table — safer to hide them in the
    // collapsed view. The frame hides the extras container itself in
    // the collapsed band.
    if (m_clear)
        m_clear->setVisible(!hidden);
    // ALL filter chips fold away together (all filter buttons disappear
    // at once).
    for (QPushButton* c : {m_chipAll, m_chipInfo, m_chipWarn, m_chipErr})
        if (c)
            c->setVisible(!hidden);
}

int LogView::foldedHeight() const
{
    return m_headH;
}

// Stop animating and drop the loop state: the cell falls back to
// its plain item (static, left-clipped).
void LogView::demoteMarquee()
{
    if (!m_mq)
        return;
    m_mqTimer->stop();
    const int r = m_mqItem ? m_mqItem->row() : -1;
    delete m_mq;
    m_mq = nullptr;
    m_mqItem = nullptr;
    m_mqDel->setConveyor(nullptr, nullptr);
    repaintCell(r);
}

// Repaint ONE cell (the marquee's whole tick cost): an out-of-view row
// yields an empty rect — update() is a no-op.
void LogView::repaintCell(int row)
{
    if (row < 0 || row >= m_table->rowCount())
        return;
    m_table->viewport()->update(
        m_table->visualRect(m_table->model()->index(row, 2)));
}

// Re-key the loop to `item` and repaint BOTH cells: the vacated one
// must return to its static item immediately, else it keeps the last
// streamed pixels until an unrelated repaint.
void LogView::setConveyorItem(QTableWidgetItem* item)
{
    const int oldR = m_mqItem ? m_mqItem->row() : -1;
    m_mqItem = item;
    m_mqDel->setConveyor(m_mq, item);
    const int newR = item ? item->row() : -1;
    if (oldR >= 0 && oldR != newR)
        repaintCell(oldR);
    repaintCell(newR);
}

// Does the ACTIVE row's value overflow its message field right now?
bool LogView::activeRowOverflows() const
{
    if (!m_activeItem || m_activeItem->row() < 0
        || m_activeItem->row() >= m_table->rowCount())
        return false;
    const int fieldW = m_table->viewport()->width()
                     - m_table->columnWidth(0) - m_table->columnWidth(1);
    return QFontMetrics(m_table->font()).horizontalAdvance(m_activeItem->text())
           > qMax(0, fieldW - 12);
}

// Viewport resize: the message field changed width — start the loop
// when the active row NOW overflows, demote it when it fits again.
// (Before this, the fit check ran only on append/selection, so a
// resized window kept animating a line already fully visible, or
// showed a clipped long line with no way to read its tail.)
void LogView::reevaluateMarquee()
{
    const bool need = activeRowOverflows();
    if (need && !m_mq)
        repositionMarquee();
    else if (!need && m_mq)
        demoteMarquee();
}

// Seed the loop on the ACTIVE row (m_activeItem: the user's pinned
// selection, else whatever row is being read): install a Marquee on
// that cell when the row's value overflows the field; a value that fits
// stays a static item (no animation). ONE value loops — the active
// row's own text (see Marquee above).
void LogView::repositionMarquee()
{
    if (!m_activeItem || m_activeItem->row() < 0) {
        demoteMarquee();
        m_activeItem = nullptr;
        return;
    }
    if (!activeRowOverflows()) {
        demoteMarquee();   // fits the field: static item, no animation
        return;
    }
    // Same row, same value: the running loop keeps its fraction of the
    // lap — a new log row must not re-seed it at offset 0 (no jerks
    // when messages arrive).
    if (m_mq && m_mqItem == m_activeItem
        && m_mq->text() == m_activeItem->text()) {
        if (!m_mqTimer->isActive())
            m_mqTimer->start();
        repaintCell(m_activeItem->row());
        return;
    }
    demoteMarquee();
    m_mq = new Marquee(m_activeItem->text(),
                       m_activeItem->foreground().color());
    m_mqTimer->start();
    setConveyorItem(m_activeItem);   // installs + repaints the cell
}

bool LogView::hasMarquee() const { return m_mq != nullptr; }

int LogView::marqueeOffset() const { return m_mq ? m_mq->offset() : -1; }

// One conveyor tick (the 15 ms timer, or a direct test call): ~1.05 px
// LEFTWARD, one direction only; the front message ROTATES to the tail
// once fully scrolled out — an endless loop (no reverse, no dwell, no
// visible double copy; the whole line is read by scrolling it one way
// in an endless cycle). The loop ends only via demote (clear /
// resize-to-fit / selection move).
void LogView::advanceMarquee()
{
    if (!m_mq)
        return;
    const QFontMetrics fm(m_table->font());
    // 70 px/s in 15 ms ticks = a fractional 1.05 px step (the smooth
    // algorithm, not the old 2 px pixel-quantum). The loop wraps its
    // own lap forever — nothing to drain.
    const double step = 1.05;
    m_mq->advance(step, fm);
    repaintCell(m_mqItem ? m_mqItem->row() : -1);
}

int LogView::marqueePeriod() const
{
    return m_mq ? m_mq->period(QFontMetrics(m_table->font())) : 0;
}

int LogView::marqueeRow() const
{
    return m_mqItem ? m_mqItem->row() : -1;
}

int LogView::activeRow() const
{
    return m_activeItem ? m_activeItem->row() : -1;
}

QTableWidgetItem* LogView::selMessageItem() const
{
    const auto sel = m_table->selectedItems();
    return sel.isEmpty() ? nullptr : m_table->item(sel.first()->row(), 2);
}

// The tick's whole paint cost: one cell rect, not the view.
void LogView::repaintMqCell()
{
    repaintCell(m_mqItem ? m_mqItem->row() : -1);
}

QString LogView::dump() const
{
    // Chronological: the table is NEWEST-first, so iterate last -> 0.
    // One line per entry, "time<TAB>message" (host writes it to *.log).
    QString out;
    for (int r = m_table->rowCount() - 1; r >= 0; --r) {
        // Columns: 0 = the level icon (no text), 1 = time, 2 = message.
        const auto* t = m_table->item(r, 1);
        const auto* m = m_table->item(r, 2);
        if (t && m)
            out += t->text() + QLatin1Char('\t') + m->text() + QLatin1Char('\n');
    }
    return out;
}

QString LogView::copyRow(int row) const
{
    // A multi-row selection copies WHOLE (time order, one line per row);
    // a plain double-click copies just that row. The level icon column
    // carries no text, so the payload is "time<TAB>message" — the same
    // shape dump() writes, paste-friendly into a report.
    QList<int> rows;
    const auto selected = m_table->selectedItems();
    QSet<int> selectedRows;
    for (const QTableWidgetItem* it : selected)
        selectedRows.insert(it->row());
    if (selectedRows.size() > 1) {
        rows = selectedRows.values();
        // The table is NEWEST-first: descending row index is the
        // chronological (oldest-first) paste order.
        std::sort(rows.begin(), rows.end(), std::greater<int>());
    } else if (row >= 0 && row < m_table->rowCount()) {
        rows = {row};
    }
    QStringList lines;
    for (int r : rows) {
        const auto* t = m_table->item(r, 1);
        const auto* m = m_table->item(r, 2);
        if (!m)
            continue;
        lines.append(t ? t->text() + QLatin1Char('\t') + m->text()
                       : m->text());
    }
    const QString text = lines.join(QLatin1Char('\n'));
    if (text.isEmpty())
        return text;
    QApplication::clipboard()->setText(text);
    return text;
}

// A style/QSS polish (the global QWidget font-size) swaps the table's
// font AFTER construction — recompute the dense pin from the POLISHED
// font and re-apply it to every row + the default section size.
void LogView::repinRows()
{
    const QFontMetrics fm(m_table->font());
    m_rowH = qMax(13, fm.ascent() + fm.descent() + 1);
    m_table->verticalHeader()->setDefaultSectionSize(m_rowH);
    for (int r = 0; r < m_table->rowCount(); ++r)
        m_table->setRowHeight(r, m_rowH);
}

bool LogView::eventFilter(QObject* o, QEvent* e)
{
    if (o == m_table && e->type() == QEvent::StyleChange)
        repinRows();
    else if (o == m_table->viewport() && e->type() == QEvent::Resize)
        reevaluateMarquee();   // the message field changed width
    chromeFilter(o, e);
    return QWidget::eventFilter(o, e);
}

// The chrome claim over the interactive children (the table viewport,
// the vertical scrollbar, the title label — the only widgets the
// filter is installed on): if the frame owns the point (8-zone ring /
// close-chip corner) the event is the FRAME's — forward it and eat it
// here, so the table never selects a row on a ring press and the
// forwarded drag/resize completes even when the button-down moves
// keep flowing over the child. Outside the chrome the event passes
// to the child untouched (row selection, the scrollbar) and only the
// hover cursor is mirrored: the frame's own setCursor never reaches
// the content's pixels — the widget UNDER the mouse shapes it.
// (Without this the cursor did not change shape on the log window's
// corners and sides, and its size did not change at all.)
void LogView::chromeFilter(QObject* o, QEvent* e)
{
    const auto* me = dynamic_cast<const QMouseEvent*>(e);
    QWidget* w = qobject_cast<QWidget*>(o);
    if (!me || !w)
        return;
    WorkspaceWindow* fr = hostFrame(this);
    if (!fr)
        return;   // standalone view: the children claim everything
    const QPoint p = w->mapTo(fr, me->position().toPoint());
    switch (e->type()) {
    case QEvent::MouseButtonPress:
        if (!fr->isChromePoint(p))
            return;      // the child claims (table selection, scrollbar)
        m_chromePress = true;
        fr->forwardChromePress(p);
        e->accept();
        break;
    case QEvent::MouseMove:
        if (m_chromePress) {   // continue the forwarded drag/resize
            fr->forwardChromeMove(p, me->buttons());
            e->accept();
            break;
        }
        // Hover: mirror the frame's cursor (size on the ring, arrow on
        // the chip / body); outside the chrome restore the plain arrow
        // so a stale size shape does not linger after leaving the ring.
        if (fr->isChromePoint(p))
            w->setCursor(fr->chromeCursorAt(p));
        else if (w->cursor().shape() != Qt::ArrowCursor)
            w->setCursor(Qt::ArrowCursor);
        break;
    case QEvent::MouseButtonRelease:
        if (m_chromePress) {
            m_chromePress = false;
            fr->forwardChromeRelease(p);
            e->accept();
        }
        break;
    default:
        break;
    }
}

void LogView::setDeskEditable(bool on)
{
    // The column-name band + the width/reorder controls follow the
    // desk state: frozen = band HIDDEN, the rows free its 16 px for
    // content; unfrozen = band VISIBLE, the user adjusts the column
    // widths (the Message stretch column absorbs the rest; its drag
    // re-distributes the stretch factors). The collapse button is NOT
    // gated here (Collapse works on the frozen desk too, saving space):
    // a window action available on both desks.
    auto* hh = m_table->horizontalHeader();
    hh->setVisible(on);
    hh->setSectionResizeMode(0, on ? QHeaderView::Interactive : QHeaderView::Fixed);
    hh->setSectionResizeMode(1, on ? QHeaderView::Interactive : QHeaderView::Fixed);
    hh->setSectionsMovable(on);
}

int LogView::count() const { return m_table->rowCount(); }

// ------------------------------------------------------------------ #
// Chrome forwarding: these handlers fire ONLY for the regions the
// interactive children did NOT claim (the title row, the corner
// spacing, the table's empty/blank area — the children take their
// own events first). The press is routed to the host frame, whose
// press/move/release/leave logic then does the chip-close, the
// press-and-hold body drag, and the 8-zone resize exactly as if the
// press had landed on the frame.
// ------------------------------------------------------------------ #
void LogView::mousePressEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
}

void LogView::mouseMoveEvent(QMouseEvent* e)
{
    // Button-down moves continue a forwarded press (the frame tracks
    // m_moving/m_resizing); plain moves keep the chip hover + the
    // deterministic body cursor alive over the console.
    if (auto* fr = hostFrame(this)) {
        const QPoint p = mapTo(fr, e->position().toPoint());
        fr->forwardChromeMove(p, e->buttons());
        // Mirror the frame's hover cursor onto the view's own pixels
        // (the header-row gaps) — the frame's setCursor never reaches
        // them.
        setCursor(fr->chromeCursorAt(p));
    }
}

void LogView::mouseReleaseEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeRelease(mapTo(fr, e->position().toPoint()));
}

void LogView::leaveEvent(QEvent* e)
{
    // Leaving the console leaves the frame too (full-bleed content):
    // hand the leave to the frame, which clears its close-chip hover.
    if (auto* fr = hostFrame(this))
        fr->forwardChromeLeave();
    QWidget::leaveEvent(e);
}

} // namespace evision
