#include "models/ModelsView.h"
#include "theme/Theme.h"
#include "workspace/WorkspaceWindow.h"

#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QTimer>

namespace evision {
namespace {

constexpr int kPadX = 16;
// Row height: the rows were airy at 44 px; 34 px keeps the 20 px
// icon/toggle centered with a 7 px pad.
constexpr int kRowH = 34;
constexpr int kTopPad = 6;
constexpr int kToggleW = 36;
constexpr int kToggleH = 20;
constexpr int kGap = 12;          // icon -> label
constexpr int kIcon = 20;
// Column band (the same principle as the Log window header): 16 px,
// CONFIG chrome only, columns [Model][Enabled][Backend] with draggable
// separators.
constexpr int kBandH = 16;
constexpr int kMinCol0 = 90;
constexpr int kMinCol1 = 56;
constexpr int kMinCol2 = 40;
constexpr int kEdgeGrab = 3;      // +/- px accepted around a separator

WorkspaceWindow* hostFrame(QWidget* w)
{
    for (QWidget* p = w->parentWidget(); p; p = p->parentWidget())
        if (auto* fr = qobject_cast<WorkspaceWindow*>(p))
            return fr;
    return nullptr;
}

// The per-row backend cell is a SHORT tag: the full provider name lives
// in the combo below; the cell mirrors which backend the live model runs.
QString shortBackend(const QString& name)
{
    if (name.contains(QStringLiteral("HTP"))
        || name.contains(QStringLiteral("QNN")))
        return QStringLiteral("QNN/HTP");
    if (name.contains(QStringLiteral("CPU")))
        return QStringLiteral("CPU");
    return name;
}

QString settingsKey(evision::ModelsView::ModelId id)
{
    switch (id) {
    case evision::ModelsView::ObjectDetection:
        return QStringLiteral("models/objectDetection");
    case evision::ModelsView::Tracking:
        return QStringLiteral("models/tracking");
    case evision::ModelsView::PersonReId:
        return QStringLiteral("models/personReId");
    case evision::ModelsView::PoseEstimation:
        return QStringLiteral("models/poseEstimation");
    case evision::ModelsView::FaceRecognition:
        return QStringLiteral("models/faceRecognition");
    case evision::ModelsView::ActionRecognition:
        return QStringLiteral("models/actionRecognition");
    default:
        return QStringLiteral("models/unknown");
    }
}

} // namespace

ModelsView::ModelsView(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("evisionModelsView"));
    setMinimumSize(300, 306);
    setMouseTracking(true);
    QSettings s;
    for (int i = 0; i < ModelCount; ++i) {
        m_enabled[i] = s.value(settingsKey(ModelId(i)), m_enabled[i]).toBool();
        // Unimplemented models are temporarily disabled: a persisted ON
        // must not leave a greyed row that claims a running stage. The
        // stored value is kept for the day the model lands.
        if (!isImplemented(ModelId(i)))
            m_enabled[i] = false;
    }
    m_backend = s.value(QStringLiteral("models/backend"),
                        m_backends.first()).toString();
    // Column widths are part of the remembered desk (the Log window
    // persists its header the same way).
    m_colW[0] = qMax(kMinCol0,
                     s.value(QStringLiteral("models/colModel"), m_colW[0]).toInt());
    m_colW[1] = qMax(kMinCol1,
                     s.value(QStringLiteral("models/colEnabled"), m_colW[1]).toInt());
}

QString ModelsView::modelName(ModelId id) const
{
    switch (id) {
    case ObjectDetection: return QStringLiteral("Object Detection (YOLO)");
    case Tracking:        return QStringLiteral("Object Tracking (ByteTrack)");
    case PersonReId:      return QStringLiteral("Person Re-ID");
    case PoseEstimation:  return QStringLiteral("Pose Estimation");
    case FaceRecognition: return QStringLiteral("Face Recognition");
    case ActionRecognition: return QStringLiteral("Action Recognition");
    default: return QString();
    }
}

bool ModelsView::isImplemented(ModelId id)
{
    // TEMPORARY: only the three live models can be toggled; Pose / Face /
    // Action are painted disabled and inert.
    return id == ObjectDetection || id == Tracking || id == PersonReId;
}

ModelsView::Glyph ModelsView::glyphOf(ModelId id) const { return glyphFor(id); }

ModelsView::Glyph ModelsView::glyphFor(ModelId id)
{
    switch (id) {
    case ObjectDetection: return GDetector;
    case Tracking:        return GTrack;
    case PersonReId:      return GPerson;
    case PoseEstimation:  return GPose;
    case FaceRecognition: return GFace;
    default:              return GAction;
    }
}

bool ModelsView::modelEnabled(ModelId id) const
{
    return id >= 0 && id < ModelCount ? m_enabled[id] : false;
}

void ModelsView::setModelEnabled(ModelId id, bool on)
{
    if (id < 0 || id >= ModelCount || m_enabled[id] == on)
        return;
    // An unimplemented model cannot be turned on.
    if (on && !isImplemented(id))
        return;
    m_enabled[id] = on;
    QSettings().setValue(settingsKey(id), on);
    update();
}

QString ModelsView::backend() const { return m_backend; }

void ModelsView::setBackend(const QString& name)
{
    if (name.isEmpty() || m_backend == name)
        return;
    m_backend = name;
    QSettings().setValue(QStringLiteral("models/backend"), name);
    update();
}

void ModelsView::setBackendOptions(const QStringList& options)
{
    if (!options.isEmpty())
        m_backends = options;
    update();
}

int ModelsView::contentTop() const
{
    // The column band is desk chrome: it exists only in CONFIG, so the
    // rows sit below it there and start right at the top in WORKING.
    return m_deskEditable ? kBandH : 0;
}

void ModelsView::effectiveColumnWidths(int* w0, int* w1) const
{
    // Chrome-resize rule (Log/Status header parity): the two leading
    // columns keep at least their minimums and leave the Backend column
    // its own minimum; a too-narrow window squeezes the middle column
    // first, then the name.
    const int inner = qMax(0, width() - 2 * kPadX);
    int a = qMax(kMinCol0, m_colW[0]);
    int b = qMax(kMinCol1, m_colW[1]);
    if (a + b + kMinCol2 > inner) {
        b = qMax(kMinCol1, inner - a - kMinCol2);
        if (a + b + kMinCol2 > inner)
            a = qMax(kMinCol0, inner - b - kMinCol2);
    }
    if (w0)
        *w0 = a;
    if (w1)
        *w1 = b;
}

int ModelsView::edgeX(int edge) const
{
    int w0 = 0, w1 = 0;
    effectiveColumnWidths(&w0, &w1);
    return kPadX + (edge <= 1 ? w0 : w0 + w1);
}

QRect ModelsView::columnRect(int col) const
{
    const int left = col <= 0 ? kPadX : edgeX(col);
    const int right = col >= 2 ? width() - kPadX : edgeX(col + 1);
    return QRect(left, 0, qMax(0, right - left), kBandH);
}

QRect ModelsView::rowRect(ModelId id) const
{
    if (id < 0 || id >= ModelCount)
        return {};
    return QRect(kPadX, contentTop() + kTopPad + int(id) * kRowH,
                 qMax(0, width() - 2 * kPadX), kRowH);
}

QRect ModelsView::toggleRect(ModelId id) const
{
    const QRect row = rowRect(id);
    if (row.isEmpty())
        return {};
    // The toggle owns the Enabled column, centred in it.
    int w0 = 0, w1 = 0;
    effectiveColumnWidths(&w0, &w1);
    const int cx = kPadX + w0 + w1 / 2;
    return QRect(cx - kToggleW / 2, row.center().y() - kToggleH / 2,
                 kToggleW, kToggleH);
}

QRect ModelsView::backendComboRect() const
{
    // Bottom row, right-aligned combo like the mockup.
    const int w = qMin(210, qMax(120, width() - 2 * kPadX - 100));
    return QRect(width() - kPadX - w,
                 contentTop() + kTopPad + ModelCount * kRowH + 12, w, 24);
}

int ModelsView::edgeAt(const QPoint& pos) const
{
    if (!m_deskEditable || pos.y() >= kBandH)
        return -1;
    for (int edge = 1; edge <= 2; ++edge)
        if (qAbs(pos.x() - edgeX(edge)) <= kEdgeGrab)
            return edge;
    return -1;
}

void ModelsView::setDeskEditable(bool on)
{
    if (m_deskEditable == on)
        return;
    m_deskEditable = on;
    if (!on) {
        m_dragEdge = -1;
        unsetCursor();
    }
    update();
}

void ModelsView::openBackendMenu()
{
    QMenu menu(this);
    for (const QString& name : m_backends) {
        auto* act = menu.addAction(name);
        act->setCheckable(true);
        act->setChecked(name == m_backend);
        QObject::connect(act, &QAction::triggered, this, [this, name] {
            // This is the user gesture: the choice is explicit, so boot
            // must honor it without retrying the other backend. The
            // automatic NPU->CPU fallback writes the same string with this
            // marker cleared, and boot re-probes the NPU in that case.
            QSettings().setValue(QStringLiteral("models/backendExplicit"),
                                 true);
            setBackend(name);
            emit backendChanged(name);
        });
    }
    menu.exec(mapToGlobal(backendComboRect().bottomLeft()));
}

int ModelsView::rowAt(const QPoint& pos) const
{
    for (int i = 0; i < ModelCount; ++i)
        if (rowRect(ModelId(i)).contains(pos))
            return i;
    return -1;
}

void ModelsView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), Theme::Bg);

    // No own TITLE band: the host frame's 26 px band paints [title] and
    // the –/× buttons (unified chrome). The COLUMN band below is desk
    // chrome: it appears only while the desk is unfrozen, exactly like
    // the Log/System Status headers.
    if (m_deskEditable) {
        p.fillRect(QRect(0, 0, width(), kBandH), QColor(Theme::Panel2));
        p.setFont(Theme::consoleFont(8));
        p.setPen(QColor(Theme::TextDim));
        const QFontMetrics hfm(p.font());
        const QString titles[3] = {QStringLiteral("Model"),
                                   QStringLiteral("Enabled"),
                                   QStringLiteral("Backend")};
        for (int c = 0; c < 3; ++c) {
            const QRect cr = columnRect(c);
            p.drawText(cr.adjusted(4, 0, -2, 0),
                       Qt::AlignVCenter | Qt::AlignLeft,
                       hfm.elidedText(titles[c], Qt::ElideRight,
                                      qMax(0, cr.width() - 6)));
        }
        p.setPen(QPen(Theme::Border, 1));
        p.drawLine(0, kBandH - 1, width(), kBandH - 1);
        p.drawLine(edgeX(1), 0, edgeX(1), kBandH - 1);
        p.drawLine(edgeX(2), 0, edgeX(2), kBandH - 1);
    }
    const QFontMetrics fm(Theme::uiFont(9));
    for (int i = 0; i < ModelCount; ++i) {
        const ModelId id = ModelId(i);
        const QRect row = rowRect(id);
        if (m_hoverRow == i)
            p.fillRect(row, Theme::Panel);

        // Thin separator between rows.
        if (i > 0) {
            p.setPen(QPen(Theme::Border, 1));
            p.drawLine(row.left(), row.top(), row.right(), row.top());
        }

        // Unimplemented models (temporary) are drawn at 40 % opacity
        // across the whole row — the standard "greyed out, not clickable"
        // reading, no extra legend needed.
        const bool avail = isImplemented(id);
        p.setOpacity(avail ? 1.0 : 0.4);
        const bool on = avail && m_enabled[i];
        const QColor tone = on ? QColor(Theme::Person) : QColor(Theme::TextDim);
        const QRect iconRect(row.left() + 2, row.center().y() - kIcon / 2,
                             kIcon, kIcon);
        paintGlyph(p, glyphFor(id), QRectF(iconRect), tone);

        p.setFont(Theme::uiFont(9));
        p.setPen(QColor(on ? Theme::Text : Theme::TextDim));
        // The name is clipped by its COLUMN, not by the toggle: the
        // column band is what gets resized in CONFIG.
        const int textX = iconRect.right() + kGap;
        const int textW = qMax(0, edgeX(1) - kGap - textX);
        p.drawText(QRect(textX, row.top(), textW, row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   fm.elidedText(modelName(id), Qt::ElideRight, textW));

        // iOS-style toggle: track + knob.
        const QRect t = toggleRect(id);
        const QRectF track(t);
        const QColor trackOn(Theme::Person);
        const QColor trackOff = QColor(Theme::Panel2);
        p.setPen(QPen(on ? trackOn.darker(120) : QColor(Theme::Border), 1));
        p.setBrush(on ? trackOn : trackOff);
        p.drawRoundedRect(track.adjusted(0.5, 0.5, -0.5, -0.5),
                          track.height() / 2.0, track.height() / 2.0);
        const qreal kr = track.height() / 2.0 - 2.5;
        const qreal kx = on ? track.right() - kr - 3.0
                            : track.left() + kr + 3.0;
        p.setPen(Qt::NoPen);
        p.setBrush(on ? QColor(Qt::white) : QColor(Theme::TextDim));
        p.drawEllipse(QPointF(kx, track.center().y()), kr, kr);

        // Backend column: the provider the model runs on — a short tag;
        // the combo below carries the full name.
        p.setFont(Theme::uiFont(9));
        p.setPen(QColor(Theme::TextDim));
        const int bx = edgeX(2) + 6;
        const int bw = qMax(0, width() - kPadX - bx);
        p.drawText(QRect(bx, row.top(), bw, row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   fm.elidedText(avail ? shortBackend(m_backend)
                                       : QStringLiteral("—"),
                                 Qt::ElideRight, bw));
        p.setOpacity(1.0);   // separators/backend row paint normally
    }

    // Backend row: label + dropdown.
    const int y = contentTop() + kTopPad + ModelCount * kRowH;
    p.setPen(QPen(Theme::Border, 1));
    p.drawLine(kPadX, y + 6, width() - kPadX, y + 6);
    const QRect combo = backendComboRect();
    p.setFont(Theme::uiFont(9));
    p.setPen(QColor(Theme::TextDim));
    p.drawText(QRect(kPadX, combo.top(), combo.left() - kPadX - kGap,
                     combo.height()),
               Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("Backend"));

    // Painted combo: Panel2 face, current value, chevron.
    p.setPen(QPen(m_backendHover ? QColor(Theme::Accent)
                                 : QColor(Theme::Border), 1));
    p.setBrush(QColor(Theme::Panel2));
    p.drawRoundedRect(QRectF(combo).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
    p.setPen(QColor(Theme::Text));
    const QFontMetrics cfm(p.font());
    const int chevW = 12;
    p.drawText(QRect(combo.left() + 8, combo.top(), combo.width() - 8 - chevW,
                     combo.height()),
               Qt::AlignVCenter | Qt::AlignLeft,
               cfm.elidedText(m_backend, Qt::ElideRight,
                              combo.width() - 8 - chevW));
    QPainterPath chev;
    const QPointF cc(combo.right() - 10, combo.center().y());
    chev.moveTo(cc.x() - 4, cc.y() - 2);
    chev.lineTo(cc.x(), cc.y() + 2);
    chev.lineTo(cc.x() + 4, cc.y() - 2);
    p.setPen(QPen(QColor(Theme::TextDim), 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawPath(chev);
}

void ModelsView::paintGlyph(QPainter& p, Glyph g, const QRectF& r,
                            const QColor& c)
{
    QPen pen(c, 1.4);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    const QRectF f = r.adjusted(1.5, 1.5, -1.5, -1.5);

    switch (g) {
    case GDetector: {
        // Detection frame + scan dot.
        p.drawRoundedRect(f, 2, 2);
        p.setBrush(c);
        p.drawEllipse(f.center(), 2.2, 2.2);
        p.setBrush(Qt::NoBrush);
        break;
    }
    case GTrack: {
        // Two linked boxes: the tracker's chain of detections.
        const QRectF a(f.left(), f.top() + 1, f.width() * 0.38,
                       f.height() * 0.42);
        const QRectF b(f.right() - f.width() * 0.38, f.bottom() - 1
                           - f.height() * 0.42,
                       f.width() * 0.38, f.height() * 0.42);
        p.drawRoundedRect(a, 1.5, 1.5);
        p.drawRoundedRect(b, 1.5, 1.5);
        QPen link(c, 1.1, Qt::DashLine);
        p.setPen(link);
        p.drawLine(QPointF(a.right(), a.center().y()),
                   QPointF(b.left(), b.center().y()));
        break;
    }
    case GPerson: {
        // Person inside a frame (Re-ID).
        p.drawRoundedRect(f, 2, 2);
        const QPointF ctr(f.center().x(), f.top() + f.height() * 0.34);
        p.setBrush(c);
        p.drawEllipse(ctr, f.width() * 0.13, f.width() * 0.13);
        p.setBrush(Qt::NoBrush);
        QPainterPath body;
        body.moveTo(f.center().x() - f.width() * 0.2, f.bottom() - 2);
        body.quadTo(f.center().x(), f.top() + f.height() * 0.52,
                    f.center().x() + f.width() * 0.2, f.bottom() - 2);
        p.drawPath(body);
        break;
    }
    case GPose: {
        // Stick figure (pose keypoints).
        const QPointF ctr = f.center();
        p.setBrush(c);
        p.drawEllipse(QPointF(ctr.x(), f.top() + f.height() * 0.2),
                      1.8, 1.8);
        p.setBrush(Qt::NoBrush);
        p.drawLine(QPointF(ctr.x(), f.top() + f.height() * 0.3),
                   QPointF(ctr.x(), f.top() + f.height() * 0.62));
        p.drawLine(QPointF(ctr.x() - f.width() * 0.24,
                           f.top() + f.height() * 0.8),
                   QPointF(ctr.x(), f.top() + f.height() * 0.62));
        p.drawLine(QPointF(ctr.x() + f.width() * 0.24,
                           f.top() + f.height() * 0.8),
                   QPointF(ctr.x(), f.top() + f.height() * 0.62));
        p.drawLine(QPointF(ctr.x() - f.width() * 0.26,
                           f.top() + f.height() * 0.44),
                   QPointF(ctr.x() + f.width() * 0.26,
                           f.top() + f.height() * 0.44));
        break;
    }
    case GFace: {
        // Face circle + eyes.
        p.drawEllipse(f.adjusted(1, 1, -1, -1));
        p.setBrush(c);
        p.drawEllipse(QPointF(f.center().x() - f.width() * 0.15,
                              f.center().y() - f.height() * 0.08), 1.1, 1.1);
        p.drawEllipse(QPointF(f.center().x() + f.width() * 0.15,
                              f.center().y() - f.height() * 0.08), 1.1, 1.1);
        p.setBrush(Qt::NoBrush);
        break;
    }
    case GAction: {
        // Rounded action chip with a motion line.
        p.drawRoundedRect(f, 4, 4);
        p.drawLine(QPointF(f.left() + f.width() * 0.25, f.center().y()),
                   QPointF(f.right() - f.width() * 0.2, f.center().y()));
        p.drawLine(QPointF(f.left() + f.width() * 0.35, f.center().y() - 3),
                   QPointF(f.right() - f.width() * 0.3,
                           f.center().y() - 3));
        break;
    }
    }
}

void ModelsView::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) {
        if (auto* fr = hostFrame(this))
            fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
        return;
    }
    const QPoint pos = e->position().toPoint();
    // Column separators (CONFIG only): a press starts a width drag and
    // is NOT forwarded to the frame — the window must not start moving.
    const int edge = edgeAt(pos);
    if (edge > 0) {
        int w0 = 0, w1 = 0;
        effectiveColumnWidths(&w0, &w1);
        m_dragEdge = edge;
        m_dragX = pos.x();
        m_dragW[0] = w0;
        m_dragW[1] = w1;
        setCursor(Qt::SplitHCursor);
        return;
    }
    if (backendComboRect().adjusted(-2, -2, 2, 2).contains(pos)) {
        openBackendMenu();
        return;
    }
    const int row = rowAt(pos);
    if (row >= 0) {
        // Unimplemented rows are inert (temporary): the greyed toggle
        // must not flip and must not emit.
        if (!isImplemented(ModelId(row))) {
            update();
            return;
        }
        m_enabled[row] = !m_enabled[row];
        QSettings().setValue(settingsKey(ModelId(row)), m_enabled[row]);
        update();
        emit toggled(row, m_enabled[row]);
        return;
    }
    if (auto* fr = hostFrame(this))
        fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
}

void ModelsView::mouseMoveEvent(QMouseEvent* e)
{
    const QPoint pos = e->position().toPoint();
    if (m_dragEdge > 0) {
        if (e->buttons() & Qt::LeftButton) {
            const int inner = qMax(0, width() - 2 * kPadX);
            const int dx = pos.x() - m_dragX;
            if (m_dragEdge == 1)
                m_colW[0] = qBound(kMinCol0, m_dragW[0] + dx,
                                   qMax(kMinCol0, inner - m_dragW[1] - kMinCol2));
            else
                m_colW[1] = qBound(kMinCol1, m_dragW[1] + dx,
                                   qMax(kMinCol1, inner - m_dragW[0] - kMinCol2));
            update();
            return;
        }
        m_dragEdge = -1;   // the button was lost without a release event
    }
    // The separator grip is the standard horizontal split cursor; the
    // rest of the view keeps whatever the frame handed down.
    const bool split = edgeAt(pos) > 0;
    if (split && !m_hoverSplit)
        setCursor(Qt::SplitHCursor);
    else if (!split && m_hoverSplit)
        unsetCursor();
    m_hoverSplit = split;
    int row = rowAt(pos);
    // No hover highlight on an unimplemented row: the panel must not
    // suggest the row is clickable.
    if (row >= 0 && !isImplemented(ModelId(row)))
        row = -1;
    const bool combo = backendComboRect().adjusted(-1, -1, 1, 1).contains(pos);
    if (row != m_hoverRow || combo != m_backendHover) {
        m_hoverRow = row;
        m_backendHover = combo;
        update();
    }
    if (auto* fr = hostFrame(this))
        fr->forwardChromeMove(mapTo(fr, pos), e->buttons());
    QWidget::mouseMoveEvent(e);
}

void ModelsView::mouseReleaseEvent(QMouseEvent* e)
{
    if (m_dragEdge > 0 && e->button() == Qt::LeftButton) {
        m_dragEdge = -1;
        QSettings s;
        s.setValue(QStringLiteral("models/colModel"), m_colW[0]);
        s.setValue(QStringLiteral("models/colEnabled"), m_colW[1]);
        const QPoint pos = e->position().toPoint();
        m_hoverSplit = edgeAt(pos) > 0;
        if (!m_hoverSplit)
            unsetCursor();
        update();
        return;
    }
    if (auto* fr = hostFrame(this))
        fr->forwardChromeRelease(mapTo(fr, e->position().toPoint()));
    QWidget::mouseReleaseEvent(e);
}

void ModelsView::leaveEvent(QEvent* e)
{
    m_hoverRow = -1;
    m_backendHover = false;
    if (m_dragEdge <= 0) {
        m_hoverSplit = false;
        unsetCursor();
    }
    update();
    if (auto* fr = hostFrame(this))
        fr->forwardChromeLeave();
    QWidget::leaveEvent(e);
}

} // namespace evision
