// SPDX-License-Identifier: GPL-2.0-or-later
// Painted widgets (the viewport, the Shortcuts keyboard map) get Qt's generic Client role,
// which the macOS accessibility bridge leaves out of the tree entirely: VoiceOver skips them
// and UI tests cannot find them by object name. exposeAsImage gives such a widget the Graphic
// role, so it shows as one image element carrying its accessible name.
#pragma once

class QWidget;

namespace jefe::qt {
// Call from the widget's constructor before setAccessibleName/Description: those fire an
// accessibility event that creates and caches the widget's interface with the old role.
void exposeAsImage(QWidget* widget);
}  // namespace jefe::qt
