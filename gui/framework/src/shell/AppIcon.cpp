#include "shell/AppIcon.h"

#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>

namespace evision {

QPixmap appIconPixmap(int px)
{
    px = qMax(16, px);
    QPixmap pm(px, px);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);

    const qreal w = px;
    const qreal h = px;
    const qreal cx = w / 2.0;
    const qreal cy = h / 2.0;

    // Almond eye: upper lid + lower lid meet at the corners.
    QPainterPath eye;
    eye.moveTo(w * 0.06, cy);
    eye.quadTo(cx, h * 0.10, w * 0.94, cy);
    eye.quadTo(cx, h * 0.90, w * 0.06, cy);
    eye.closeSubpath();

    QLinearGradient g(0, h * 0.1, 0, h * 0.9);
    g.setColorAt(0.0, QColor(90, 150, 255));
    g.setColorAt(0.55, QColor(45, 105, 240));
    g.setColorAt(1.0, QColor(28, 70, 190));
    p.setPen(Qt::NoPen);
    p.setBrush(g);
    p.drawPath(eye);

    // Iris + pupil.
    const qreal ir = h * 0.235;
    p.setBrush(QColor(20, 42, 96));
    p.drawEllipse(QPointF(cx, cy), ir, ir);
    p.setBrush(QColor(14, 22, 46));
    p.drawEllipse(QPointF(cx, cy), ir * 0.58, ir * 0.58);

    // Highlight glint.
    p.setBrush(QColor(235, 245, 255, 230));
    p.drawEllipse(QPointF(cx - ir * 0.30, cy - ir * 0.36),
                  ir * 0.20, ir * 0.20);

    // Thin outer keyline so the mark holds on any background.
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(15, 32, 70, 120), qMax(1.0, w * 0.02)));
    p.drawPath(eye);
    return pm;
}

QIcon appIcon(int px)
{
    QIcon icon;
    // Small sizes get the same drawing; the painter is resolution-free
    // enough that one raster per size reads crisp in the title bar and
    // in the window manager.
    for (int s : {16, 24, 32, 48, 64, 128})
        icon.addPixmap(appIconPixmap(s));
    Q_UNUSED(px);
    return icon;
}

} // namespace evision
