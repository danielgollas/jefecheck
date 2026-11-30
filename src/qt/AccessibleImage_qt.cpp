// SPDX-License-Identifier: GPL-2.0-or-later
// See AccessibleImage_qt.h.
#include "AccessibleImage_qt.h"

#include <QAccessible>
#include <QAccessibleWidget>
#include <QWidget>

namespace {
const char* const kImageProperty = "jefeAccessibleImage";

QAccessibleInterface* imageFactory(const QString&, QObject* object)
{
    if (!object || !object->isWidgetType() || !object->property(kImageProperty).toBool())
        return nullptr;
    return new QAccessibleWidget(static_cast<QWidget*>(object), QAccessible::Graphic);
}
}  // namespace

namespace jefe::qt {
void exposeAsImage(QWidget* widget)
{
    static const bool installed = [] {
        QAccessible::installFactory(imageFactory);
        return true;
    }();
    (void)installed;
    widget->setProperty(kImageProperty, true);
}
}  // namespace jefe::qt
