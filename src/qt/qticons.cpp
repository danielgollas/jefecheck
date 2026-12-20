// SPDX-License-Identifier: GPL-2.0-or-later
// qticons.cpp — programmatic icon factory. See qticons.h.
#include "qticons.h"

#include "UiMetrics_qt.h"

#include <cmath>

#include <QColor>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPolygonF>
#include <QPushButton>
#include <QRectF>

namespace jefe {
namespace qticons {

namespace {

constexpr qreal kDpr = 2.0;         // retina-crisp
constexpr int   kIconPx  = 16;      // logical glyph size

// A round-capped/joined stroke pen in the given tint.
QPen stroke(const QColor& c, qreal w = 1.6) {
    QPen p(c, w);
    p.setCapStyle(Qt::RoundCap);
    p.setJoinStyle(Qt::RoundJoin);
    return p;
}

QPixmap render(const PaintFn& paint, int side, const QColor& color) {
    QPixmap pm(int(side * kDpr), int(side * kDpr));
    pm.setDevicePixelRatio(kDpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    paint(p, side, color);
    p.end();
    return pm;
}

// --- glyph painters (logical 16x16 box; usable area ~3..13) -----------------

void pAdd(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.9));
    p.drawLine(QPointF(s*0.16, s*0.5), QPointF(s*0.84, s*0.5));
    p.drawLine(QPointF(s*0.5, s*0.16), QPointF(s*0.5, s*0.84));
}

void pRemove(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.8));
    p.drawLine(QPointF(s*0.26, s*0.26), QPointF(s*0.74, s*0.74));
    p.drawLine(QPointF(s*0.74, s*0.26), QPointF(s*0.26, s*0.74));
}

void pUp(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.9));
    QPolygonF poly({QPointF(s*0.26, s*0.62), QPointF(s*0.5, s*0.34), QPointF(s*0.74, s*0.62)});
    p.drawPolyline(poly);
}

void pDown(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.9));
    QPolygonF poly({QPointF(s*0.26, s*0.4), QPointF(s*0.5, s*0.68), QPointF(s*0.74, s*0.4)});
    p.drawPolyline(poly);
}

void pChevron(QPainter& p, qreal s, const QColor& c, bool expanded) {
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    if (expanded) {  // ▾
        QPolygonF t({QPointF(s*0.32, s*0.42), QPointF(s*0.68, s*0.42), QPointF(s*0.5, s*0.66)});
        p.drawPolygon(t);
    } else {          // ▸
        QPolygonF t({QPointF(s*0.4, s*0.32), QPointF(s*0.64, s*0.5), QPointF(s*0.4, s*0.68)});
        p.drawPolygon(t);
    }
}

void pDragHandle(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.5));
    for (qreal y : {0.34, 0.5, 0.66})
        p.drawLine(QPointF(s*0.24, s*y), QPointF(s*0.76, s*y));
}

void pTrash(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.4));
    // lid + handle
    p.drawLine(QPointF(s*0.22, s*0.3), QPointF(s*0.78, s*0.3));
    p.drawLine(QPointF(s*0.4, s*0.3), QPointF(s*0.42, s*0.2));
    p.drawLine(QPointF(s*0.42, s*0.2), QPointF(s*0.58, s*0.2));
    p.drawLine(QPointF(s*0.58, s*0.2), QPointF(s*0.6, s*0.3));
    // can body
    QPainterPath body;
    body.moveTo(s*0.28, s*0.3);
    body.lineTo(s*0.33, s*0.8);
    body.lineTo(s*0.67, s*0.8);
    body.lineTo(s*0.72, s*0.3);
    p.drawPath(body);
    // vertical ribs
    for (qreal x : {0.42, 0.5, 0.58})
        p.drawLine(QPointF(s*x, s*0.4), QPointF(s*x, s*0.72));
}

void pPlay(QPainter& p, qreal s, const QColor& c) {
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    QPolygonF t({QPointF(s*0.32, s*0.24), QPointF(s*0.32, s*0.76), QPointF(s*0.78, s*0.5)});
    p.drawPolygon(t);
}

void pPause(QPainter& p, qreal s, const QColor& c) {
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawRoundedRect(QRectF(s*0.3, s*0.26, s*0.14, s*0.48), s*0.03, s*0.03);
    p.drawRoundedRect(QRectF(s*0.56, s*0.26, s*0.14, s*0.48), s*0.03, s*0.03);
}

void pStepBack(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.6));
    p.drawLine(QPointF(s*0.28, s*0.26), QPointF(s*0.28, s*0.74));
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    QPolygonF t({QPointF(s*0.74, s*0.26), QPointF(s*0.74, s*0.74), QPointF(s*0.36, s*0.5)});
    p.drawPolygon(t);
}

void pStepForward(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.6));
    p.drawLine(QPointF(s*0.72, s*0.26), QPointF(s*0.72, s*0.74));
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    QPolygonF t({QPointF(s*0.26, s*0.26), QPointF(s*0.26, s*0.74), QPointF(s*0.64, s*0.5)});
    p.drawPolygon(t);
}

void pRewind(QPainter& p, qreal s, const QColor& c) {  // ◀◀
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    QPolygonF a({QPointF(s*0.5, s*0.28), QPointF(s*0.5, s*0.72), QPointF(s*0.16, s*0.5)});
    QPolygonF b({QPointF(s*0.84, s*0.28), QPointF(s*0.84, s*0.72), QPointF(s*0.5, s*0.5)});
    p.drawPolygon(a);
    p.drawPolygon(b);
}

void pFastForward(QPainter& p, qreal s, const QColor& c) {  // ▶▶
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    QPolygonF a({QPointF(s*0.16, s*0.28), QPointF(s*0.16, s*0.72), QPointF(s*0.5, s*0.5)});
    QPolygonF b({QPointF(s*0.5, s*0.28), QPointF(s*0.5, s*0.72), QPointF(s*0.84, s*0.5)});
    p.drawPolygon(a);
    p.drawPolygon(b);
}

void pFilmstrip(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.3));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(s*0.16, s*0.26, s*0.68, s*0.48), s*0.05, s*0.05);
    // sprocket holes top & bottom
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    for (qreal x : {0.26, 0.42, 0.58, 0.74}) {
        p.drawRect(QRectF(s*(x-0.03), s*0.31, s*0.06, s*0.06));
        p.drawRect(QRectF(s*(x-0.03), s*0.63, s*0.06, s*0.06));
    }
}

void pZoomFit(QPainter& p, qreal s, const QColor& c) {   // |<->|
    p.setPen(stroke(c, 1.5));
    p.drawLine(QPointF(s*0.18, s*0.28), QPointF(s*0.18, s*0.72));
    p.drawLine(QPointF(s*0.82, s*0.28), QPointF(s*0.82, s*0.72));
    p.drawLine(QPointF(s*0.28, s*0.5), QPointF(s*0.72, s*0.5));
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawPolygon(QPolygonF({QPointF(s*0.26, s*0.5), QPointF(s*0.40, s*0.38), QPointF(s*0.40, s*0.62)}));
    p.drawPolygon(QPolygonF({QPointF(s*0.74, s*0.5), QPointF(s*0.60, s*0.38), QPointF(s*0.60, s*0.62)}));
}

void pZoomInOut(QPainter& p, qreal s, const QColor& c) {   // [ == ]
    p.setPen(stroke(c, 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawPolyline(QPolygonF({QPointF(s*0.30, s*0.26), QPointF(s*0.18, s*0.26), QPointF(s*0.18, s*0.74), QPointF(s*0.30, s*0.74)}));
    p.drawPolyline(QPolygonF({QPointF(s*0.70, s*0.26), QPointF(s*0.82, s*0.26), QPointF(s*0.82, s*0.74), QPointF(s*0.70, s*0.74)}));
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawRect(QRectF(s*0.32, s*0.44, s*0.36, s*0.12));
}

void pPlayhead(QPainter& p, qreal s, const QColor& c) {   // the timeline playhead
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawPolygon(QPolygonF({QPointF(s*0.30, s*0.18), QPointF(s*0.70, s*0.18), QPointF(s*0.5, s*0.40)}));
    p.setPen(stroke(c, 1.6));
    p.drawLine(QPointF(s*0.5, s*0.36), QPointF(s*0.5, s*0.84));
}

void pFollow(QPainter& p, qreal s, const QColor& c) {   // playhead with an arrow to the right
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawPolygon(QPolygonF({QPointF(s*0.16, s*0.18), QPointF(s*0.48, s*0.18), QPointF(s*0.32, s*0.36)}));
    p.setPen(stroke(c, 1.6));
    p.drawLine(QPointF(s*0.32, s*0.32), QPointF(s*0.32, s*0.84));
    p.drawLine(QPointF(s*0.44, s*0.6), QPointF(s*0.76, s*0.6));
    p.setPen(Qt::NoPen);
    p.drawPolygon(QPolygonF({QPointF(s*0.86, s*0.6), QPointF(s*0.70, s*0.48), QPointF(s*0.70, s*0.72)}));
}

void pRefresh(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.5));
    p.setBrush(Qt::NoBrush);
    QRectF r(s*0.24, s*0.24, s*0.52, s*0.52);
    // arc leaving a gap at the top-right for the arrowhead
    p.drawArc(r, 60 * 16, 280 * 16);
    // arrowhead at the arc's open end (top-right)
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    QPointF tip(s*0.76, s*0.34);
    QPolygonF head({tip, tip + QPointF(-s*0.14, -s*0.02), tip + QPointF(-s*0.02, s*0.14)});
    p.drawPolygon(head);
}

void pFolder(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.4));
    p.setBrush(Qt::NoBrush);
    QPainterPath path;
    path.moveTo(s*0.18, s*0.72);
    path.lineTo(s*0.18, s*0.34);
    path.lineTo(s*0.42, s*0.34);
    path.lineTo(s*0.5, s*0.42);
    path.lineTo(s*0.82, s*0.42);
    path.lineTo(s*0.82, s*0.72);
    path.closeSubpath();
    p.drawPath(path);
}

void pAddFiles(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.4));
    p.setBrush(Qt::NoBrush);
    // document with a folded corner
    QPainterPath doc;
    doc.moveTo(s*0.24, s*0.16);
    doc.lineTo(s*0.56, s*0.16);
    doc.lineTo(s*0.7, s*0.3);
    doc.lineTo(s*0.7, s*0.84);
    doc.lineTo(s*0.24, s*0.84);
    doc.closeSubpath();
    p.drawPath(doc);
    p.drawLine(QPointF(s*0.56, s*0.16), QPointF(s*0.56, s*0.3));
    p.drawLine(QPointF(s*0.56, s*0.3), QPointF(s*0.7, s*0.3));
    // small plus
    p.setPen(stroke(c, 1.5));
    p.drawLine(QPointF(s*0.47, s*0.58), QPointF(s*0.47, s*0.74));
    p.drawLine(QPointF(s*0.39, s*0.66), QPointF(s*0.55, s*0.66));
}

void pSave(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 1.3));
    p.setBrush(Qt::NoBrush);
    // floppy outline with a clipped top-right corner
    QPainterPath body;
    body.moveTo(s*0.2, s*0.2);
    body.lineTo(s*0.66, s*0.2);
    body.lineTo(s*0.8, s*0.34);
    body.lineTo(s*0.8, s*0.8);
    body.lineTo(s*0.2, s*0.8);
    body.closeSubpath();
    p.drawPath(body);
    // label slot (bottom) and shutter (top)
    p.drawRect(QRectF(s*0.34, s*0.52, s*0.32, s*0.28));
    p.setBrush(c);
    p.setPen(Qt::NoPen);
    p.drawRect(QRectF(s*0.34, s*0.24, s*0.24, s*0.12));
}

void pCheck(QPainter& p, qreal s, const QColor& c) {
    p.setPen(stroke(c, 2.0));
    QPolygonF poly({QPointF(s*0.22, s*0.52), QPointF(s*0.42, s*0.72), QPointF(s*0.8, s*0.28)});
    p.drawPolyline(poly);
}

void pSend(QPainter& p, qreal s, const QColor& c) {
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    // simple paper plane
    QPolygonF plane({QPointF(s*0.16, s*0.5), QPointF(s*0.84, s*0.2),
                     QPointF(s*0.56, s*0.82), QPointF(s*0.46, s*0.56)});
    p.drawPolygon(plane);
}

void pSpeaker(QPainter& p, qreal s, const QColor& c, bool muted) {
    // Speaker body (box + cone) on the left; waves on the right, or a cross when muted.
    QPolygonF body;
    body << QPointF(s*0.10, s*0.38) << QPointF(s*0.30, s*0.38) << QPointF(s*0.55, s*0.16)
         << QPointF(s*0.55, s*0.84) << QPointF(s*0.30, s*0.62) << QPointF(s*0.10, s*0.62);
    p.setPen(stroke(c, 1.2));
    p.setBrush(c);
    p.drawPolygon(body);
    p.setBrush(Qt::NoBrush);
    p.setPen(stroke(c, 1.5));
    if (muted) {
        p.drawLine(QPointF(s*0.68, s*0.36), QPointF(s*0.92, s*0.64));
        p.drawLine(QPointF(s*0.92, s*0.36), QPointF(s*0.68, s*0.64));
    } else {
        p.drawArc(QRectF(s*0.50, s*0.34, s*0.24, s*0.32), -60*16, 120*16);
        p.drawArc(QRectF(s*0.46, s*0.18, s*0.44, s*0.64), -60*16, 120*16);
    }
}

void pRecent(QPainter& p, qreal s, const QColor& c) {
    // "history" clock: a full clock face with hands plus a counter-clockwise
    // arrow over the top-left. A FULL circle avoids reading as a power symbol.
    const QPointF ctr(s*0.5, s*0.56);
    const qreal R = s*0.24;
    auto onCircle = [&](qreal deg, qreal rad) {
        const qreal a = deg * M_PI / 180.0;
        return QPointF(ctr.x() + rad*std::cos(a), ctr.y() - rad*std::sin(a));
    };
    p.setPen(stroke(c, 1.4));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(ctr, R, R);                              // clock face
    // hands: to 1 o'clock (short) and ~4 o'clock — angled, never vertical.
    p.setPen(stroke(c, 1.3));
    p.drawLine(ctr, onCircle(70, R*0.62));
    p.drawLine(ctr, onCircle(-40, R*0.82));
    // counter-clockwise arrow arcing over the top, just outside the face.
    const qreal AR = R * 1.32;
    QRectF ar(ctr.x() - AR, ctr.y() - AR, 2*AR, 2*AR);
    p.setPen(stroke(c, 1.4));
    p.drawArc(ar, 55 * 16, 80 * 16);                      // 55°→135° over the top
    // arrowhead at the left end (~135°) pointing down (the CCW travel dir).
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    const QPointF tip = onCircle(135, AR);
    QPolygonF head({tip,
                    tip + QPointF(-s*0.02, s*0.13),
                    tip + QPointF(-s*0.12, s*0.0)});
    p.drawPolygon(head);
}

void pPower(QPainter& p, qreal s, const QColor& c) {
    // IEC power symbol: a ring open at the top with a bar through the gap.
    const QPointF ctr(s*0.5, s*0.54);
    const qreal R = s*0.28;
    p.setPen(stroke(c, 1.7));
    p.setBrush(Qt::NoBrush);
    p.drawArc(QRectF(ctr.x() - R, ctr.y() - R, 2*R, 2*R), 125 * 16, 290 * 16);
    p.drawLine(QPointF(s*0.5, s*0.16), QPointF(s*0.5, s*0.5));
}

void pLock(QPainter& p, qreal s, const QColor& c, bool open) {
    // Padlock: a filled body with a keyhole, and a shackle that is closed, or
    // lifted and swung off to the left when unlocked.
    p.setPen(stroke(c, 1.5));
    p.setBrush(Qt::NoBrush);
    QPainterPath shackle;
    const qreal lift = open ? s*0.08 : 0.0;
    const qreal shift = open ? -s*0.18 : 0.0;
    shackle.moveTo(s*0.34 + shift, s*0.46 - lift);
    shackle.lineTo(s*0.34 + shift, s*0.34 - lift);
    shackle.arcTo(QRectF(s*0.34 + shift, s*0.16 - lift, s*0.32, s*0.32), 180, -180);
    shackle.lineTo(s*0.66 + shift, open ? s*0.36 - lift : s*0.46);
    p.drawPath(shackle);
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    QPainterPath body;
    body.addRoundedRect(QRectF(s*0.24, s*0.46, s*0.52, s*0.38), s*0.05, s*0.05);
    // keyhole cut out of the body
    QPainterPath hole;
    hole.addEllipse(QPointF(s*0.5, s*0.6), s*0.055, s*0.055);
    hole.addRect(QRectF(s*0.475, s*0.6, s*0.05, s*0.13));
    p.drawPath(body.subtracted(hole));
}

void pPencil(QPainter& p, qreal s, const QColor& c) {
    // Freehand: a pencil on a 45-degree slant, tip at the bottom-left.
    p.setPen(stroke(c, 1.4));
    p.setBrush(Qt::NoBrush);
    QPolygonF body({QPointF(s*0.66, s*0.18), QPointF(s*0.82, s*0.34),
                    QPointF(s*0.38, s*0.78), QPointF(s*0.22, s*0.62)});
    p.drawPolygon(body);
    p.drawLine(QPointF(s*0.58, s*0.26), QPointF(s*0.74, s*0.42));    // ferrule
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    QPolygonF tip({QPointF(s*0.22, s*0.62), QPointF(s*0.38, s*0.78), QPointF(s*0.16, s*0.84)});
    p.drawPolygon(tip);
}

void pArrowTool(QPainter& p, qreal s, const QColor& c) {
    // Arrow note tool: a diagonal shaft with a filled head at the top-right.
    p.setPen(stroke(c, 1.7));
    p.drawLine(QPointF(s*0.2, s*0.8), QPointF(s*0.66, s*0.34));
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    QPolygonF head({QPointF(s*0.82, s*0.18), QPointF(s*0.76, s*0.5), QPointF(s*0.5, s*0.24)});
    p.drawPolygon(head);
}

void pBoxTool(QPainter& p, qreal s, const QColor& c) {
    // Box note tool: an outlined rectangle with corner handles.
    p.setPen(stroke(c, 1.5));
    p.setBrush(Qt::NoBrush);
    const QRectF r(s*0.2, s*0.28, s*0.6, s*0.44);
    p.drawRect(r);
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    const qreal h = s*0.12;
    for (const QPointF& pt : {r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight()})
        p.drawRect(QRectF(pt.x() - h/2, pt.y() - h/2, h, h));
}

void pTextTool(QPainter& p, qreal s, const QColor& c) {
    // Text note tool: a serif capital T.
    p.setPen(stroke(c, 1.8));
    p.drawLine(QPointF(s*0.22, s*0.22), QPointF(s*0.78, s*0.22));
    p.drawLine(QPointF(s*0.5, s*0.22), QPointF(s*0.5, s*0.8));
    p.setPen(stroke(c, 1.4));
    p.drawLine(QPointF(s*0.22, s*0.22), QPointF(s*0.22, s*0.32));
    p.drawLine(QPointF(s*0.78, s*0.22), QPointF(s*0.78, s*0.32));
    p.drawLine(QPointF(s*0.4, s*0.8), QPointF(s*0.6, s*0.8));
}

void pCopy(QPainter& p, qreal s, const QColor& c) {
    // Two overlapping sheets: the back one peeks out at the top-left.
    p.setPen(stroke(c, 1.4));
    p.setBrush(Qt::NoBrush);
    QPainterPath back;
    back.moveTo(s*0.3, s*0.72);
    back.lineTo(s*0.2, s*0.72);
    back.lineTo(s*0.2, s*0.18);
    back.lineTo(s*0.6, s*0.18);
    back.lineTo(s*0.6, s*0.3);
    p.drawPath(back);
    p.drawRoundedRect(QRectF(s*0.4, s*0.32, s*0.4, s*0.52), s*0.04, s*0.04);
}

} // namespace

QIcon make(const PaintFn& paint, int side) {
    // The theme's :checked fill is a dark accent tint (#2e2620), so "on" draws the
    // glyph in the accent colour; a dark glyph would vanish into it.
    QIcon icon;
    icon.addPixmap(render(paint, side, QColor(0xE0, 0xE0, 0xE0)), QIcon::Normal, QIcon::Off);
    icon.addPixmap(render(paint, side, QColor(0xD4, 0x77, 0x1E)), QIcon::Normal, QIcon::On);
    return icon;
}

QPushButton* makeIconButton(QWidget* parent, const QIcon& icon,
                            const QString& tooltip, const QString& accessibleName,
                            bool checkable, const QString& text) {
    auto* b = new QPushButton(parent);
    b->setIcon(icon);
    b->setIconSize(QSize(kIconPx, kIconPx));
    b->setCheckable(checkable);
    b->setToolTip(tooltip);
    b->setAccessibleName(accessibleName.isEmpty() ? tooltip : accessibleName);
    if (!text.isEmpty()) {
        b->setText(text);
        b->setStyleSheet("QPushButton { padding: 0 8px; }");
    } else {
        // Same metrics as every other icon-only button (24 x 24, 16 px glyph,
        // real widget rect for layouts): see UiMetrics_qt.h.
        jefe::qt::ui::makeIconButton(b);
        b->setStyleSheet("QPushButton { padding: 0; }");
    }
    return b;
}

QIcon add()          { return make(pAdd); }
QIcon addFiles()     { return make(pAddFiles); }
QIcon remove()       { return make(pRemove); }
QIcon trash()        { return make(pTrash); }
QIcon up()           { return make(pUp); }
QIcon down()         { return make(pDown); }
QIcon chevron(bool e){ return make([e](QPainter& p, qreal s, const QColor& c){ pChevron(p, s, c, e); }); }
QIcon dragHandle()   { return make(pDragHandle); }
QIcon rewind()       { return make(pRewind); }
QIcon stepBack()     { return make(pStepBack); }
QIcon play()         { return make(pPlay); }
QIcon pause()        { return make(pPause); }
QIcon stepForward()  { return make(pStepForward); }
QIcon fastForward()  { return make(pFastForward); }
QIcon filmstrip()    { return make(pFilmstrip); }
QIcon refresh()      { return make(pRefresh); }
QIcon zoomFit()      { return make(pZoomFit); }
QIcon zoomInOut()    { return make(pZoomInOut); }
QIcon playhead()     { return make(pPlayhead); }
QIcon follow()       { return make(pFollow); }
QIcon folder()       { return make(pFolder); }
QIcon save()         { return make(pSave); }
QIcon check()        { return make(pCheck); }
QIcon send()         { return make(pSend); }
QIcon lock()         { return make([](QPainter& p, qreal s, const QColor& c){ pLock(p, s, c, false); }); }
QIcon unlock()       { return make([](QPainter& p, qreal s, const QColor& c){ pLock(p, s, c, true); }); }
QIcon lockToggle() {
    // Unlike make(), the two states draw different glyphs: open when unchecked,
    // closed (in the accent colour) when checked.
    QIcon icon;
    auto open = [](QPainter& p, qreal s, const QColor& c) { pLock(p, s, c, true); };
    auto closed = [](QPainter& p, qreal s, const QColor& c) { pLock(p, s, c, false); };
    icon.addPixmap(render(open, kIconPx, QColor(0xE0, 0xE0, 0xE0)), QIcon::Normal, QIcon::Off);
    icon.addPixmap(render(closed, kIconPx, QColor(0xD4, 0x77, 0x1E)), QIcon::Normal, QIcon::On);
    return icon;
}
QIcon pencil()       { return make(pPencil); }
QIcon arrowTool()    { return make(pArrowTool); }
QIcon boxTool()      { return make(pBoxTool); }
QIcon textTool()     { return make(pTextTool); }
QIcon copy()         { return make(pCopy); }
QIcon recent()       { return make(pRecent); }
QIcon speaker()      { return make([](QPainter& p, qreal s, const QColor& c) { pSpeaker(p, s, c, false); }); }
QIcon speakerMuted() { return make([](QPainter& p, qreal s, const QColor& c) { pSpeaker(p, s, c, true); }); }

QIcon power() {
    // Drawn without a button box, so the glyph alone says on or off: accent when on,
    // a dim grey when off (the bright default would read as "on" at a glance).
    constexpr int side = 14;
    QIcon icon;
    icon.addPixmap(render(pPower, side, QColor(0x80, 0x80, 0x80)), QIcon::Normal, QIcon::Off);
    icon.addPixmap(render(pPower, side, QColor(0xD4, 0x77, 0x1E)), QIcon::Normal, QIcon::On);
    return icon;
}

QIcon resetDot(bool modified) {
    // The FX slider row's reset button. One state per icon (the button is not checkable):
    // a grey ring while the value is at its default, a filled accent dot once it differs.
    const auto paint = [modified](QPainter& p, qreal s, const QColor& c) {
        const QPointF ctr(s * 0.5, s * 0.5);
        if (modified) {
            p.setPen(Qt::NoPen);
            p.setBrush(c);
            p.drawEllipse(ctr, s * 0.19, s * 0.19);
        } else {
            p.setPen(stroke(c, 1.3));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(ctr, s * 0.16, s * 0.16);
        }
    };
    QIcon icon;
    icon.addPixmap(render(paint, kIconPx, modified ? QColor(0xD4, 0x77, 0x1E) : QColor(0x9A, 0x9A, 0x9A)),
                   QIcon::Normal, QIcon::Off);
    return icon;
}

} // namespace qticons
} // namespace jefe
