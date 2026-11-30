// SPDX-License-Identifier: GPL-2.0-or-later
#include "CollapsibleSection_qt.h"
#include "UiMetrics_qt.h"
#include "qticons.h"

#include <QIcon>
#include <QPixmap>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

// Self-contained dark styling: a subtle header bar with hover state and divider,
// a slightly inset content area, and the shared qticons chevron (the same glyph the
// FX cards collapse with). The header takes Tab focus; focus shows as the accent
// underline the theme uses for focused fields.
const char* kSectionStyle = R"(
QToolButton#collapsible_header {
    background: #26262b;
    border: none;
    border-top: 1px solid #34343a;
    border-bottom: 1px solid #17171a;
    color: #b8b8be;
    font-weight: 600;
    padding: 0 8px;
    text-align: left;
}
QToolButton#collapsible_header:hover  { background: #2e2e34; color: #d6d6db; }
QToolButton#collapsible_header:checked { color: #e4e4e8; background: #26262b; }
QToolButton#collapsible_header:focus { border-bottom: 1px solid #a8631f; }
QWidget#collapsible_content { background: transparent; }
)";

}  // namespace

CollapsibleSection::CollapsibleSection(const QString& title, QWidget* parent)
    : QWidget(parent) {
    setStyleSheet(kSectionStyle);

    header_ = new QToolButton(this);
    header_->setObjectName("collapsible_header");
    header_->setText(title);
    header_->setCheckable(true);
    header_->setChecked(false);
    header_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    header_->setIconSize(QSize(jefe::qt::ui::kIconPx, jefe::qt::ui::kIconPx));
    header_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    header_->setCursor(Qt::PointingHandCursor);
    // Keyboard reach: Tab lands on the header, Space toggles it (QAbstractButton).
    header_->setFocusPolicy(Qt::StrongFocus);
    header_->setToolTip(tr("Show or hide this section"));
    applyArrow(false);

    content_ = new QWidget(this);
    content_->setObjectName("collapsible_content");
    contentLayout_ = new QVBoxLayout(content_);
    contentLayout_->setContentsMargins(jefe::qt::ui::kGapGroup, jefe::qt::ui::kGap,
                                       jefe::qt::ui::kGapGroup, jefe::qt::ui::kGap);
    contentLayout_->setSpacing(0);
    content_->setVisible(false);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(header_);
    outer->addWidget(content_);

    connect(header_, &QToolButton::toggled, this, [this](bool on) {
        content_->setVisible(on);
        applyArrow(on);
        emit toggled(on);
    });
}

void CollapsibleSection::setContentWidget(QWidget* w) {
    if (contentWidget_) {
        contentLayout_->removeWidget(contentWidget_);
        contentWidget_->deleteLater();
    }
    contentWidget_ = w;
    if (w) {
        w->setParent(content_);
        contentLayout_->addWidget(w);
    }
}

void CollapsibleSection::setExpanded(bool expanded) {
    header_->setChecked(expanded);   // toggled() slot handles visibility + arrow
}

bool CollapsibleSection::isExpanded() const {
    return header_->isChecked();
}

void CollapsibleSection::setTitle(const QString& title) {
    header_->setText(title);
}

void CollapsibleSection::applyArrow(bool expanded) {
    // The light glyph in both states: the header is checkable only to hold the open state,
    // and the accent "on" glyph would mark every open section as a selection.
    const QPixmap glyph = jefe::qticons::chevron(expanded).pixmap(
        QSize(jefe::qt::ui::kIconPx, jefe::qt::ui::kIconPx), 2.0, QIcon::Normal, QIcon::Off);
    QIcon icon;
    icon.addPixmap(glyph, QIcon::Normal, QIcon::Off);
    icon.addPixmap(glyph, QIcon::Normal, QIcon::On);
    header_->setIcon(icon);
}
