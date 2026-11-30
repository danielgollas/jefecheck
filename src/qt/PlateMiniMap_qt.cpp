// SPDX-License-Identifier: GPL-2.0-or-later
#include "PlateMiniMap_qt.h"

#include "../gfcPlateLayout.h"

#include <QColor>
#include <QMouseEvent>
#include <QPainter>

namespace {
// The theme's checked-button vocabulary: an inactive cell is a control (field fill,
// control border), the active one a checked control (accent-tinted fill, accent
// border), so the title bar never carries a solid orange slab.
const QColor kInactiveFill(0x2a, 0x2a, 0x2a);
const QColor kInactiveBorder(0x6a, 0x6a, 0x6a);
const QColor kActiveFill(0x5a, 0x3a, 0x1c);
const QColor kActiveBorder(0xd4, 0x77, 0x1e);
}

PlateMiniMap_Qt::PlateMiniMap_Qt(QWidget* parent) : QWidget(parent) {
    setObjectName("platemanager.minimap");
    setAccessibleName("Active plate map");
    setFixedSize(44, 24);
    setCursor(Qt::PointingHandCursor);
}

void PlateMiniMap_Qt::setState(int framingMode, int activePlate) {
    if (framingMode == framing_ && activePlate == active_) return;
    framing_ = framingMode;
    if (activePlate != active_) {
        active_ = activePlate;
        setToolTip(QString("Plate %1 is active. Click a cell to make that plate active").arg(active_ + 1));
    }
    update();
}

void PlateMiniMap_Qt::paintEvent(QPaintEvent*) {
    if (framing_ < 0) return;
    QPainter p(this);
    for (const auto& c : jefe::platelayout::cellsFor(framing_, width(), height())) {
        const bool on = c.plate == active_;
        const QRect cell(c.x + 1, c.y + 1, c.w - 2, c.h - 2);
        p.fillRect(cell, on ? kActiveBorder : kInactiveBorder);  // the 1 px border
        p.fillRect(cell.adjusted(1, 1, -1, -1), on ? kActiveFill : kInactiveFill);
    }
}

void PlateMiniMap_Qt::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || framing_ < 0) { QWidget::mousePressEvent(e); return; }
    const QPoint at = e->position().toPoint();
    const int plate = jefe::platelayout::plateAtPoint(framing_, at.x(), at.y(), width(), height());
    if (plate >= 0) emit plateClicked(plate);
    e->accept();
}
