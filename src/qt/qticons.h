// SPDX-License-Identifier: GPL-2.0-or-later
// qticons.h — shared programmatic icon factory (no asset files; icons are painted with
// QPainter, dual-state: light glyph off, accent glyph on the dark :checked tint). See developer_notes.md §29.
#pragma once

#include <QIcon>
#include <functional>

class QPushButton;
class QWidget;
class QPainter;
class QColor;

namespace jefe {
namespace qticons {

// A glyph painter draws into a logical `side` x `side` box using `color` as the
// stroke/fill tint. Coordinates are in logical pixels (0..side).
using PaintFn = std::function<void(QPainter& p, qreal side, const QColor& color)>;

// Build a dual-state icon (Off = light glyph, On = accent #d4771e glyph) from a painter.
QIcon make(const PaintFn& paint, int side = 16);

// Compact icon button (QPushButton). A tooltip is REQUIRED — icon-only buttons
// are unusable without one. `withText` keeps the label beside the icon (for
// wordy primary actions); otherwise the button is icon-only and fixed-width.
QPushButton* makeIconButton(QWidget* parent, const QIcon& icon,
                            const QString& tooltip, const QString& accessibleName,
                            bool checkable = false, const QString& text = QString());

// --- Named glyphs (each returns a fresh dual-state QIcon) -------------------
QIcon add();                 // +
QIcon addFiles();            // document with a +
QIcon remove();              // ✕  (remove one)
QIcon trash();               // trash can (clear all)
QIcon up();                  // chevron up
QIcon down();                // chevron down
QIcon chevron(bool expanded);// ▾ (expanded) / ▸ (collapsed)
QIcon dragHandle();          // ☰
QIcon rewind();              // ◀◀ to start
QIcon stepBack();            // |◀
QIcon play();                // ▶
QIcon pause();               // ⏸
QIcon stepForward();         // ▶|
QIcon fastForward();         // ▶▶ to end
QIcon filmstrip();           // 🎞
QIcon refresh();             // circular arrow
QIcon zoomFit();             // |<->| fit the whole timeline
QIcon zoomInOut();           // [ = ] fit In to Out
QIcon playhead();            // the timeline playhead
QIcon follow();              // playhead with an arrow: follow it while playing
QIcon folder();              // open folder (browse / load)
QIcon save();                // floppy disk
QIcon check();               // ✓ (apply)
QIcon send();                // paper plane
QIcon recent();              // clock
QIcon speaker();             // speaker with sound waves
QIcon speakerMuted();        // speaker with a cross
QIcon power();               // ⏻ on/off; On state is the accent glyph (checked = on)
QIcon lock();                // closed padlock (locked / lock it)
QIcon unlock();              // open padlock (unlocked / unlock it)
QIcon lockToggle();          // state toggle: Off = light open padlock, On = accent closed padlock
QIcon pencil();              // pencil (freehand drawing tool)
QIcon arrowTool();           // diagonal arrow (arrow drawing tool)
QIcon boxTool();             // rectangle with corner handles (box drawing tool)
QIcon textTool();            // serif T (text tool)
QIcon copy();                // two overlapping sheets (copy to clipboard)
QIcon resetDot(bool modified);// reset-to-default marker: grey ring at default, accent dot when modified

} // namespace qticons
} // namespace jefe
