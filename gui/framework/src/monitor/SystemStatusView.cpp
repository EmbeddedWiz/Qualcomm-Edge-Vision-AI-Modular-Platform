#include "monitor/SystemStatusView.h"
#include "theme/Theme.h"
#include "workspace/WorkspaceWindow.h"

#include <QAbstractTableModel>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPolygonF>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QVBoxLayout>

namespace evision {

namespace {
using SysGlyph = SystemStatusView::Glyph;
// The delegate's custom roles: the pictogram, its accent, the ring
// buffer — painted per cell (the model stays a thin data view).
const int GlyphRole = Qt::UserRole + 1;
const int AccentRole = Qt::UserRole + 2;
const int HistRole = Qt::UserRole + 3;
enum Col { C_ICON = 0, C_NAME, C_VALUE, C_GRAPH, C_N };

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
// The painted pictogram: the accent ring + the thin-line glyph
// (the mockup's icons, no fonts — the log level-glyphs discipline).
// Geometry is ring-RELATIVE so a compact row keeps the glyph size.
void drawGlyph(QPainter& p, const QPointF& c, SysGlyph g, const QColor& accent,
               qreal ring)
{
    p.setPen(QPen(accent, 1.4, Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(c, ring, ring);
    const qreal s = ring / 7.0;   // the 26 px row's 7.0 px ring
    p.setPen(QPen(accent, 1.3 * s, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    switch (g) {
    case SysGlyph::GEye:   // the frame-rate "eye" (the mockup)
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QRectF(c.x() - 4.2 * s, c.y() - 2.4 * s, 8.4 * s, 4.8 * s));
        p.setBrush(accent);
        p.setPen(Qt::NoPen);
        p.drawEllipse(c, 1.4 * s, 1.4 * s);
        break;
    case SysGlyph::GClock:  // the ring IS the face: hands only
        p.drawLine(c, QPointF(c.x(), c.y() - 4.2 * s));
        p.drawLine(c, QPointF(c.x() + 3.0 * s, c.y() + 1.2 * s));
        break;
    case SysGlyph::GBars:   // three usage bars
        p.setPen(QPen(accent, 1.6 * s, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(c.x() - 3.4 * s, c.y() + 3.4 * s),
                   QPointF(c.x() - 3.4 * s, c.y() + 0.6 * s));
        p.drawLine(QPointF(c.x(), c.y() + 3.4 * s), QPointF(c.x(), c.y() - 3.4 * s));
        p.drawLine(QPointF(c.x() + 3.4 * s, c.y() + 3.4 * s),
                   QPointF(c.x() + 3.4 * s, c.y() - 1.0 * s));
        break;
    case SysGlyph::GChip:   // rounded die + 2 pins per side
        p.setPen(QPen(accent, 1.2 * s, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(c.x() - 2.8 * s, c.y() - 2.8 * s, 5.6 * s, 5.6 * s),
                          1.2 * s, 1.2 * s);
        for (qreal dy : {-1.2 * s, 1.2 * s}) {
            p.drawLine(QPointF(c.x() - 4.4 * s, c.y() + dy),
                       QPointF(c.x() - 2.8 * s, c.y() + dy));
            p.drawLine(QPointF(c.x() + 2.8 * s, c.y() + dy),
                       QPointF(c.x() + 4.4 * s, c.y() + dy));
        }
        break;
    case SysGlyph::GThermo:  // stem + the filled bulb
        p.setPen(QPen(accent, 1.3 * s, Qt::SolidLine, Qt::RoundCap));
        p.setBrush(Qt::NoBrush);
        p.drawLine(QPointF(c.x(), c.y() - 4.4 * s), QPointF(c.x(), c.y() + 0.6 * s));
        p.setBrush(accent);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(c.x(), c.y() + 2.2 * s), 1.8 * s, 1.8 * s);
        break;
    case SysGlyph::GDot:
    default:
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawEllipse(c, 2.2 * s, 2.2 * s);
        break;
    }
}
// The sparkline: the row's samples as an area (accent @ 25%) under
// a THIN 1.2 px accent line (the 1.8 px envelope read as a heavy
// bar), normalized to the row's own min..max.
void drawSpark(QPainter& p, const QRectF& f, const QVector<double>& hist,
               const QColor& accent)
{
    if (hist.isEmpty())
        return;
    if (hist.size() == 1) {
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawEllipse(QPointF(f.center().x(), f.center().y()), 2.0, 2.0);
        return;
    }
    double lo = hist.first(), hi = hist.first();
    for (double v : hist) {
        lo = qMin(lo, v);
        hi = qMax(hi, v);
    }
    const double span = qMax(hi - lo, 1e-9);
    const int n = hist.size();
    const qreal pad = f.height() * 0.15;
    QPolygonF line;
    line.reserve(n);
    for (int i = 0; i < n; ++i) {
        const qreal x = f.left() + (f.width() * i) / (n - 1);
        const qreal y = f.bottom() - pad - (f.height() - 2 * pad)
                        * (hist[i] - lo) / span;
        line.append(QPointF(x, y));
    }
    QPolygonF area = line;   // the fill under the curve (the mockup)
    area.append(QPointF(line.last().x(), f.bottom()));
    area.append(QPointF(line.first().x(), f.bottom()));
    QColor fill = accent;
    fill.setAlphaF(0.25f);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawPolygon(area);
    p.setPen(QPen(accent, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPolyline(line);
}

// The 4-column model: [icon | parameter | value | graph]. The cell
// DATA is the view's m_rowsData (friend); the icon and graph are
// PAINTED by the delegate (custom roles), the text columns are plain.
class StatusTableModel : public QAbstractTableModel {
public:
    explicit StatusTableModel(SystemStatusView* view) : QAbstractTableModel(), m_view(view) {}
    int rowCount(const QModelIndex&) const override { return m_view->rowCount(); }
    int columnCount(const QModelIndex&) const override { return C_N; }
    QVariant data(const QModelIndex& ix, int role) const override
    {
        if (!ix.isValid() || ix.row() >= m_view->rowCount())
            return {};
        const auto& d = m_view->rowAt(ix.row());
        switch (role) {
        case Qt::DisplayRole:
            if (ix.column() == C_NAME)
                return d.label;
            if (ix.column() == C_VALUE)
                return d.valueText;
            return {};   // the painted columns carry no text
        case GlyphRole:
            return int(d.glyph);
        case AccentRole:   // the QColor itself (the delegate reads
            return QVariant(d.accent);   // .value<QColor>())
        case HistRole:
            return QVariant::fromValue(d.hist);
        default:
            return {};
        }
    }
    // The insert/refresh forwards: beginInsertRows/endInsertRows/
    // dataChanged are PROTECTED on QAbstractItemModel, the view
    // drives them through these (the only public surface).
    void insertRow()
    {
        const int r = m_view->rowCount();
        beginInsertRows(QModelIndex(), r, r);
        endInsertRows();
    }
    void refreshIcon(int r) { dataChanged(index(r, C_ICON), index(r, C_ICON)); }
    void refreshName(int r) { dataChanged(index(r, C_NAME), index(r, C_NAME)); }
    void refreshValue(int r) { dataChanged(index(r, C_VALUE), index(r, C_GRAPH)); }
    void refreshGraph(int r) { dataChanged(index(r, C_GRAPH), index(r, C_GRAPH)); }
    QVariant headerData(int col, Qt::Orientation o, int role) const override
    {
        if (o != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (col) {
        case C_ICON:  return QString();
        case C_NAME:  return QStringLiteral("Parameter");
        case C_VALUE: return QStringLiteral("Value");
        case C_GRAPH: return QStringLiteral("Graph");
        }
        return {};
    }

private:
    SystemStatusView* m_view;
};

// One compact cell: Panel ground (the continuous row, no Bg gap),
// then the column's own content. The INFO SIZES (the 9 pt fonts,
// the ring, the sparkline) are kept — the compactness is the
// margins that shrink, not the text.
class StatusDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* p, const QStyleOptionViewItem& opt,
               const QModelIndex& ix) const override
    {
        p->setRenderHint(QPainter::Antialiasing);
        const QRect r = opt.rect;
        p->fillRect(r, Theme::Panel);   // dense: one continuous ground
        const auto accent = ix.data(AccentRole).value<QColor>();
        if (ix.column() == C_ICON) {
            drawGlyph(*p, QPointF(r.center().x(), r.center().y()),
                      static_cast<SysGlyph>(ix.data(GlyphRole).toInt()), accent, 7.0);
        } else if (ix.column() == C_GRAPH) {
            drawSpark(*p, QRectF(r.left() + 6.0, r.center().y() - 9.0,
                                  r.width() - 12.0, 18.0),
                      ix.data(HistRole).value<QVector<double>>(), accent);
        } else {
            const bool value = ix.column() == C_VALUE;
            // Thin console face (the normal/bold pair read as too
            // heavy).
            p->setFont(Theme::consoleFont(9));
            p->setPen(Theme::Text);
            const int pad = value ? 6 : 8;   // the value cell tight
            p->drawText(r.adjusted(pad, 0, -pad, 0),
                        Qt::AlignVCenter | (value ? Qt::AlignRight : Qt::AlignLeft),
                        ix.data(Qt::DisplayRole).toString());
        }
    }
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override
    {
        return QSize(60, 26);   // the dense row (the info sizes held)
    }
};
} // namespace

// ------------------------------------------------------------------ #
SystemStatusView::SystemStatusView(const QString& title, QWidget* parent)
    : QWidget(parent)
{
    Q_UNUSED(title);   // the UNIFIED frame header paints the title
    setContentsMargins(0, 0, 0, 0);
    // Hover moves must reach the chrome-forwarding handlers (the log
    // console's ruling): without mouse tracking the frame's close-chip
    // hover never fires over this content.
    setMouseTracking(true);

    // UNIFIED HEADER: no own title row and no own collapse button — the
    // host frame's 26 px band carries [title] and the –/× at fixed
    // places, both in the expanded and the collapsed state. This view
    // has no header extras.

    // The work area: the 4-column TABLE (the .h doc). DENSE: no frame,
    // no grid lines, Panel ground under the rows (the NoFrame +
    // Base=Panel kill the dark Bg outline); the column header is THIN
    // and RESIZABLE (the widths are user-adjustable).
    m_model = new StatusTableModel(this);
    m_table = new QTableView(this);
    m_table->setModel(m_model);
    m_table->setFrameShape(QFrame::NoFrame);
    m_table->setShowGrid(false);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setWordWrap(false);
    m_table->setFocusPolicy(Qt::NoFocus);
    m_table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_table->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_table->viewport()->setAutoFillBackground(true);
    // The app's global "QWidget { background: Bg }" QSS makes
    // QStyleSheetStyle paint the viewport's SLACK (below the last
    // row) opaque Bg — a palette change can never beat a QSS rule.
    // A view-scoped objectName rule does, and it owns the slack.
    m_table->setObjectName(QStringLiteral("evisionStatusTable"));
    m_table->setStyleSheet(QStringLiteral("#evisionStatusTable { background: %1; }")
                              .arg(Theme::Panel.name()));

    auto* hh = m_table->horizontalHeader();
    hh->setFixedHeight(16);
    hh->setFont(Theme::consoleFont(8));
    hh->setSectionsClickable(false);      // no column-select; drag stays
    hh->setHighlightSections(false);
    hh->setSortIndicatorShown(false);
    hh->setStretchLastSection(true);
    hh->setMinimumSectionSize(24);
    hh->setSectionResizeMode(QHeaderView::Interactive);   // resizable
    hh->setSectionsMovable(true);   // columns are movable: drag the
                                    // header to reorder; setDeskEditable
                                    // gates it OFF on the FROZEN desk
    hh->setStyleSheet(QStringLiteral(
        "QHeaderView::section { background: %1; color: %2; border: none;"
        " border-right: 1px solid %3; border-bottom: 1px solid %3;"
        " padding: 0px 6px; }")
        .arg(Theme::Panel2.name(), Theme::TextDim.name(), Theme::Border.name()));
    hh->resizeSection(C_ICON, 30);
    hh->resizeSection(C_NAME, 110);
    hh->resizeSection(C_VALUE, 90);   // the graph takes the rest

    m_table->setItemDelegate(new StatusDelegate(m_table));

    m_headH = 0;   // the header lives in the host frame now

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->addWidget(m_table, 1);

    // The ingress wire (the .h doc): metricReceived() — emitted from
    // the GUI thread OR a worker thread (Qt queues it) — lands in
    // ensureRow + setRowValue on the GUI thread. The whole payload
    // surface a metrics agent has to know about.
    connect(this, &SystemStatusView::metricReceived, this,
            [this](const QString& name, int glyph, const QString& accent,
                   const QString& valueText, double sample) {
        ensureRow(name, static_cast<Glyph>(glyph), QColor(accent));
        setRowValue(name, valueText, sample);
    });
    // CHROME-CLAIM on the table's VIEWPORT and the thin column header
    // (like the log's table viewport): forward the frame-owned
    // press/move/release (8-zone ring + chip corner) and mirror the
    // frame's hover cursor.
    m_table->viewport()->installEventFilter(this);
    m_table->viewport()->setMouseTracking(true);
    hh->installEventFilter(this);
    hh->setMouseTracking(true);
}

void SystemStatusView::ensureRow(const QString& name, Glyph glyph, const QColor& accent)
{
    for (int i = 0; i < m_rowsData.size(); ++i) {
        if (m_rowsData[i].name == name) {
            m_rowsData[i].glyph = glyph;
            m_rowsData[i].accent = accent;
            static_cast<StatusTableModel*>(m_model)->refreshIcon(i);
            return;   // the row keeps its position (the .h doc)
        }
    }
    const int r = m_rowsData.size();
    m_rowsData.append(RowData{name, name, glyph, accent, {}, {}});
    static_cast<StatusTableModel*>(m_model)->insertRow();   // FIRST-SEEN
}   // order: the row is appended

void SystemStatusView::setRowLabel(const QString& name, const QString& label)
{
    for (int i = 0; i < m_rowsData.size(); ++i) {
        if (m_rowsData[i].name != name)
            continue;
        if (m_rowsData[i].label == label)
            return;   // unchanged: no repaint
        m_rowsData[i].label = label;
        static_cast<StatusTableModel*>(m_model)->refreshName(i);
        return;
    }
}

void SystemStatusView::setRowValue(const QString& name, const QString& valueText,
                                   double sample)
{
    int idx = -1;
    for (int i = 0; i < m_rowsData.size(); ++i)
        if (m_rowsData[i].name == name)
            idx = i;
    if (idx < 0)
        return;   // unknown row: the client must ensureRow() first
    RowData& d = m_rowsData[idx];
    d.valueText = valueText;
    d.hist.append(sample);
    while (d.hist.size() > m_cap)
        d.hist.removeFirst();   // the ring: the oldest drops out
    static_cast<StatusTableModel*>(m_model)->refreshValue(idx);

    // The value column auto-fits its content: a fixed 90 px clipped the
    // head of long readings ("2.0 / 7.4 GB" -> ".0 / 7.4 GB").
    // Right-aligned text loses its head, so widen until the longest
    // value fits; the graph keeps the rest.
    if (m_table != nullptr) {
        const QFontMetrics fm(Theme::consoleFont(9));
        int needed = 90;
        for (const RowData& row : m_rowsData)
            needed = qMax(needed, fm.horizontalAdvance(row.valueText) + 14);
        needed = qMin(needed, 170);   // the graph keeps ~1/3 of the panel
        auto* hh = m_table->horizontalHeader();
        if (hh->sectionSize(C_VALUE) != needed)
            hh->resizeSection(C_VALUE, needed);
    }
}

int SystemStatusView::rowCount() const { return m_rowsData.size(); }

QString SystemStatusView::rowValue(const QString& name) const
{
    for (const RowData& d : m_rowsData)
        if (d.name == name)
            return d.valueText;
    return QString();
}

int SystemStatusView::rowHistory(const QString& name) const
{
    for (const RowData& d : m_rowsData)
        if (d.name == name)
            return d.hist.size();
    return 0;
}

bool SystemStatusView::workAreaVisible() const { return m_table->isVisible(); }

void SystemStatusView::setHistoryCapacity(int n)
{
    m_cap = qMax(2, n);
    auto* m = static_cast<StatusTableModel*>(m_model);
    for (int i = 0; i < m_rowsData.size(); ++i) {
        while (m_rowsData[i].hist.size() > m_cap)
            m_rowsData[i].hist.removeFirst();
        m->refreshGraph(i);
    }
}

void SystemStatusView::setDeskEditable(bool on)
{
    // The collapse button is a SPACE-SAVING window action — LIVE on
    // both desks (the frozen desk can reserve just the header-row space
    // and unfold back). Column REORDER + RESIZE follow the desk lock,
    // and the COLUMN-NAME BAND hides on the frozen desk to free its
    // 16 px for the rows (the log console's ruling): allowed + visible
    // in the default and the UNFROZEN (CONFIG) desk, off + hidden on
    // the frozen desk.
    if (m_table) {
        auto* hh = m_table->horizontalHeader();
        hh->setVisible(on);
        hh->setSectionsMovable(on);
        hh->setSectionResizeMode(on ? QHeaderView::Interactive : QHeaderView::Fixed);
    }
}

void SystemStatusView::fold(bool hidden)
{
    m_table->setVisible(!hidden);
}

int SystemStatusView::foldedHeight() const { return m_headH; }

// ------------------------------------------------------------------ #
// Event filter: the CHROME CLAIM over the children (the log's
// chromeFilter, verbatim): forward the frame-owned press/move/release
// (8-zone ring + chip corner) and mirror the frame's hover cursor
// onto the child under the mouse (the frame's setCursor never reaches
// content pixels).
bool SystemStatusView::eventFilter(QObject* o, QEvent* e)
{
    chromeFilter(o, e);
    return QWidget::eventFilter(o, e);
}

void SystemStatusView::chromeFilter(QObject* o, QEvent* e)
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
            return;      // the child claims its own pixels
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

// ------------------------------------------------------------------ #
// Chrome forwarding (the LogView handlers, verbatim): fire ONLY for
// the regions the children did NOT claim — the title row, the corner
// gap, the table slack. The press routes to the host frame, whose
// press/move/release/leave logic does the chip-close, the
// press-and-hold body drag and the 8-zone resize.
void SystemStatusView::mousePressEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
}

void SystemStatusView::mouseMoveEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this)) {
        const QPoint p = mapTo(fr, e->position().toPoint());
        fr->forwardChromeMove(p, e->buttons());
        setCursor(fr->chromeCursorAt(p));
    }
}

void SystemStatusView::mouseReleaseEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeRelease(mapTo(fr, e->position().toPoint()));
}

void SystemStatusView::leaveEvent(QEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeLeave();
    QWidget::leaveEvent(e);
}

} // namespace evision
