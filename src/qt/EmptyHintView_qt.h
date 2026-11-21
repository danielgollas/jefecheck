// SPDX-License-Identifier: GPL-2.0-or-later
// An item view that paints a short hint in its viewport while it has no rows
// ("what goes here, and how to add it"). Painted, not a child label, so it adds
// no accessibility child (UI tests count the view's children) and never takes
// part in layout. The hint is also the view's accessible description.
#pragma once

#include <QColor>
#include <QPaintEvent>
#include <QPainter>
#include <QString>
#include <QAbstractItemModel>

#include "UiMetrics_qt.h"

namespace jefe::qt::ui {

template <class View>
class EmptyHintView : public View {
public:
    using View::View;

    void setEmptyHint(const QString& hint) {
        if (hint == hint_) return;
        hint_ = hint;
        this->setAccessibleDescription(hint);
        this->viewport()->update();
    }

protected:
    void paintEvent(QPaintEvent* e) override {
        View::paintEvent(e);
        if (hint_.isEmpty() || !this->model() || this->model()->rowCount() > 0) return;
        QPainter p(this->viewport());
        // The theme's secondary text (#a0a0a0, 6.7:1 on the #1a1a1a list ground).
        p.setPen(QColor(0xa0, 0xa0, 0xa0));
        const QRect r = this->viewport()->rect().adjusted(kGapGroup, kGapGroup, -kGapGroup, -kGapGroup);
        p.drawText(r, Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextWordWrap, hint_);
    }

private:
    QString hint_;
};

}  // namespace jefe::qt::ui
