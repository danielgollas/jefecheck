// SPDX-License-Identifier: GPL-2.0-or-later
#include "NotesPanel_qt.h"
#include "UiMetrics_qt.h"
#include "FlowLayout_qt.h"
#include "qticons.h"
#include "SequenceLoadBridge_qt.h"

#include <QButtonGroup>
#include <QColorDialog>
#include <QDateTime>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSpinBox>
#include <QSignalBlocker>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {

// Item-data roles on each QTreeWidgetItem, beyond the display text.
constexpr int kRoleId         = Qt::UserRole;      // QString: note or revision id
constexpr int kRoleIsRevision = Qt::UserRole + 1;   // bool: true for a round header row
constexpr int kRoleFromFrame  = Qt::UserRole + 2;   // int: note's `from` frame (note rows only)

const QString kSep = QStringLiteral("  ·  ");   // middle dot

QString noteTypeName(int typeIndex) {
    switch (typeIndex) {
        case jefe::qt::NOTETOOL_ARROW: return QStringLiteral("Arrow");
        case jefe::qt::NOTETOOL_BOX:   return QStringLiteral("Box");
        case jefe::qt::NOTETOOL_TEXT:  return QStringLiteral("Text");
        default:                       return QStringLiteral("Freehand");
    }
}

// Frame first: clicking the row jumps there.
QString noteRowLabel(const jefe::qt::NoteRow& nr) {
    const QString frames = nr.always
        ? QStringLiteral("All frames")
        : (nr.from == nr.to ? QStringLiteral("Frame %1").arg(nr.from)
                            : QStringLiteral("Frames %1–%2").arg(nr.from).arg(nr.to));
    QString label = frames + kSep + noteTypeName(nr.typeIndex);
    if (!nr.author.empty()) label += kSep + QString::fromStdString(nr.author);
    return label;
}

QString revisionRowLabel(const jefe::qt::RevisionRow& rr, int roundNumber) {
    const QDateTime when = QDateTime::fromSecsSinceEpoch(rr.created);
    QStringList parts;
    parts << QStringLiteral("Round %1").arg(roundNumber);
    if (!rr.author.empty()) parts << QString::fromStdString(rr.author);
    parts << when.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    parts << (rr.notes.size() == 1 ? QStringLiteral("1 note")
                                   : QStringLiteral("%1 notes").arg(rr.notes.size()));
    return parts.join(kSep);
}

// The note's colour as a small swatch, so the row text keeps the theme's
// readable colour whatever colour the note was drawn in.
QIcon colourSwatch(const QColor& c) {
    const int side = jefe::qt::ui::kIconPx;
    QPixmap pm(side * 2, side * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(0x5a, 0x5a, 0x5a), 1.0));   // keeps a dark colour visible on the dark list
    p.setBrush(c);
    p.drawRoundedRect(QRectF(3.5, 3.5, side - 7, side - 7), 2, 2);
    return QIcon(pm);
}

}  // namespace

NotesPanel_Qt::NotesPanel_Qt(QWidget* parent) : QWidget(parent) {
    setObjectName("notes.panel");

    auto* layout = new QVBoxLayout(this);
    jefe::qt::ui::applyGroupMetrics(layout);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName("notes.status.label");
    statusLabel_->setProperty("listSecondary", true);
    statusLabel_->setWordWrap(true);
    layout->addWidget(statusLabel_);

    // Tool picker: freehand / arrow / box / text, exactly one active.
    auto* toolHost = new QWidget(this);
    auto* toolRow = new FlowLayout_Qt(toolHost, 0, jefe::qt::ui::kGapTight, jefe::qt::ui::kGapTight);
    {
        QSizePolicy sp(QSizePolicy::Preferred, QSizePolicy::Preferred);
        sp.setHeightForWidth(true);
        toolHost->setSizePolicy(sp);
    }
    // Icon-only tool toggles (pencil / arrow / box / T); the checked tool draws its
    // glyph in the accent colour. Accessible names keep the old labels.
    auto makeTool = [this](const char* obj, const QIcon& icon, const QString& name,
                           const QString& tip) {
        auto* tb = new QToolButton(this);
        tb->setObjectName(obj);
        tb->setIcon(icon);
        tb->setCheckable(true);
        tb->setToolTip(tip);
        tb->setAccessibleName(name);
        jefe::qt::ui::makeIconButton(tb);
        return tb;
    };
    toolFreehand_ = makeTool("notes.tool.freehand", jefe::qticons::pencil(),
                             "Freehand note tool", tr("Freehand: drag on the viewport to draw (Esc to stop)"));
    toolArrow_ = makeTool("notes.tool.arrow", jefe::qticons::arrowTool(),
                          "Arrow note tool", tr("Arrow: drag on the viewport to draw an arrow (Esc to stop)"));
    toolBox_ = makeTool("notes.tool.box", jefe::qticons::boxTool(),
                        "Box note tool", tr("Box: drag on the viewport to draw a box (Esc to stop)"));
    toolText_ = makeTool("notes.tool.text", jefe::qticons::textTool(),
                         "Text note tool", tr("Text: click on the viewport to place text (Esc to stop)"));
    for (QToolButton* tb : {toolFreehand_, toolArrow_, toolBox_, toolText_})
        toolRow->addWidget(tb);
    layout->addWidget(toolHost);

    // Not exclusive: an exclusive group can't be clicked back to "no tool", so
    // syncToolButtons() keeps exclusivity instead.
    auto* toolGroup = new QButtonGroup(this);
    toolGroup->setExclusive(false);
    toolGroup->addButton(toolFreehand_, jefe::qt::NOTETOOL_FREEHAND);
    toolGroup->addButton(toolArrow_,    jefe::qt::NOTETOOL_ARROW);
    toolGroup->addButton(toolBox_,      jefe::qt::NOTETOOL_BOX);
    toolGroup->addButton(toolText_,     jefe::qt::NOTETOOL_TEXT);
    connect(toolGroup, &QButtonGroup::idClicked, this,
            [this](int id) {
                // Clicking the armed tool puts the pencil down (back to panning);
                // any other tool arms drawing on the viewport.
                if (jefe::qt::noteDrawingArmed() && jefe::qt::activeNoteTool() == id) {
                    jefe::qt::setNoteDrawingArmed(false);
                } else {
                    jefe::qt::setActiveNoteTool(id);
                    jefe::qt::setNoteDrawingArmed(true);
                }
                syncToolButtons();
                emit viewportRepaintRequested();   // a cancelled stroke disappears
            });
    syncToolButtons();

    // Colour + size: two label/control pairs that wrap in a narrow dock.
    auto* styleHost = new QWidget(this);
    auto* styleRow = new FlowLayout_Qt(styleHost, 0, jefe::qt::ui::kGap, jefe::qt::ui::kGapTight);
    auto makePair = [styleHost](const QString& text, QWidget* field) {
        auto* w = new QWidget(styleHost);
        auto* h = new QHBoxLayout(w);
        jefe::qt::ui::applyRowMetrics(h, jefe::qt::ui::kGapTight);
        auto* label = new QLabel(text, w);
        label->setBuddy(field);
        h->addWidget(label);
        h->addWidget(field);
        return w;
    };
    colorButton_ = new QPushButton(this);
    colorButton_->setObjectName("notes.color.button");
    colorButton_->setFixedSize(40, jefe::qt::ui::kControlH);
    jefe::qt::ui::useWidgetRect(colorButton_);
    colorButton_->setAccessibleName("Note colour");
    colorButton_->setToolTip(tr("Colour for new notes. Click to choose."));
    connect(colorButton_, &QPushButton::clicked, this, &NotesPanel_Qt::onColorButtonClicked);
    styleRow->addWidget(makePair(tr("Colour:"), colorButton_));
    sizeSpin_ = new QSpinBox(this);
    sizeSpin_->setObjectName("notes.size.spin");
    sizeSpin_->setRange(1, 20);
    sizeSpin_->setValue(jefe::qt::activeNoteSize());
    sizeSpin_->setAccessibleName("Note stroke size");
    sizeSpin_->setToolTip(tr("Line width for new notes"));
    connect(sizeSpin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, &NotesPanel_Qt::onSizeChanged);
    styleRow->addWidget(makePair(tr("Size:"), sizeSpin_));
    layout->addWidget(styleHost);
    rebuildColorSwatch();

    // Round / note tree: top-level items are rounds (revisions); children are the
    // notes drawn on THIS plate (notesForPlate() filters out sibling plates' notes).
    tree_ = new jefe::qt::ui::EmptyHintView<QTreeWidget>(this);
    tree_->setObjectName("notes.revision.list");
    tree_->setHeaderHidden(true);
    tree_->setAccessibleName("Rounds and notes");
    tree_->setIconSize(QSize(jefe::qt::ui::kIconPx, jefe::qt::ui::kIconPx));
    tree_->setTextElideMode(Qt::ElideMiddle);
    tree_->installEventFilter(this);
    connect(tree_, &QTreeWidget::itemClicked, this, &NotesPanel_Qt::onTreeItemClicked);
    // Enter (and double-click) jump too, so the list works from the keyboard.
    connect(tree_, &QTreeWidget::itemActivated, this, &NotesPanel_Qt::onTreeItemClicked);
    connect(tree_, &QTreeWidget::itemSelectionChanged,
            this, &NotesPanel_Qt::updateActionButtons);
    layout->addWidget(tree_, 1);

    auto* actionHost = new QWidget(this);
    auto* actionRow = new FlowLayout_Qt(actionHost, 0, jefe::qt::ui::kGapTight, jefe::qt::ui::kGapTight);
    // Lock is a state toggle: checked (accent closed padlock) while the round is locked,
    // open padlock while it is open. updateActionButtons() keeps the check state, tooltip
    // and accessible name ("Lock Round" / "Unlock Round") in step with the model.
    lockButton_ = new QPushButton(this);
    lockButton_->setObjectName("notes.lock.button");
    lockButton_->setIcon(jefe::qticons::lockToggle());
    lockButton_->setCheckable(true);
    jefe::qt::ui::makeIconButton(lockButton_);
    setLockButtonState(false);
    connect(lockButton_, &QPushButton::clicked, this, &NotesPanel_Qt::onLockClicked);
    actionRow->addWidget(lockButton_);
    removeButton_ = jefe::qticons::makeIconButton(this, jefe::qticons::remove(),
        tr("Remove the selected note (Delete)"), tr("Remove Note"));
    removeButton_->setObjectName("notes.remove.button");
    connect(removeButton_, &QPushButton::clicked, this, &NotesPanel_Qt::onRemoveClicked);
    actionRow->addWidget(removeButton_);
    {
        QSizePolicy sp(QSizePolicy::Preferred, QSizePolicy::Preferred);
        sp.setHeightForWidth(true);
        actionHost->setSizePolicy(sp);
    }
    layout->addWidget(actionHost);
    for (QWidget* host : {toolHost, styleHost, actionHost}) jefe::qt::ui::keepMinHeightForWidth(host);

    refresh();
}

void NotesPanel_Qt::rebuildColorSwatch() {
    float r = 1.0f, g = 0.2f, b = 0.2f;
    jefe::qt::getActiveNoteColor(r, g, b);
    QColor c;
    c.setRgbF(r, g, b);
    // The swatch keeps the theme's hover and focus borders; disabled, it drops
    // the colour so a dock with no media does not look ready to draw.
    colorButton_->setStyleSheet(
        QStringLiteral("QPushButton { background:%1; border:1px solid #5a5a5a; border-radius:4px; }"
                       "QPushButton:hover { border-color:#8a5a2a; }"
                       "QPushButton:focus { border-color:#a8631f; }"
                       "QPushButton:disabled { background:#2a2a2a; border-color:#2c2c2c; }")
            .arg(c.name()));
}

void NotesPanel_Qt::syncToolButtons() {
    // A tool button is lit only while drawing is armed with that tool, so
    // the dock never shows a pencil in hand while the viewport pans.
    const bool armed = jefe::qt::noteDrawingArmed();
    const int tool = jefe::qt::activeNoteTool();
    toolFreehand_->setChecked(armed && tool == jefe::qt::NOTETOOL_FREEHAND);
    toolArrow_->setChecked(armed && tool == jefe::qt::NOTETOOL_ARROW);
    toolBox_->setChecked(armed && tool == jefe::qt::NOTETOOL_BOX);
    toolText_->setChecked(armed && tool == jefe::qt::NOTETOOL_TEXT);
}

void NotesPanel_Qt::refresh() {
    syncToolButtons();   // Escape on the viewport disarms, then emits plateStateChanged
    const int plate = jefe::qt::getActivePlate();
    const bool hasMedia = plate >= 0 && jefe::qt::notesAvailableForPlate(plate);

    tree_->clear();
    int noteCount = 0;
    int roundCount = 0;
    if (hasMedia) {
        const auto rounds = jefe::qt::notesForPlate(plate);   // most recent first
        roundCount = int(rounds.size());
        QFont headerFont = tree_->font();
        headerFont.setBold(true);
        for (int i = 0; i < roundCount; ++i) {
            const auto& rr = rounds[i];
            auto* revItem = new QTreeWidgetItem(tree_);
            const QString label = revisionRowLabel(rr, roundCount - i);
            revItem->setText(0, label);
            revItem->setFont(0, headerFont);
            revItem->setToolTip(0, rr.locked ? label + tr(" (locked)") : label);
            if (rr.locked) revItem->setIcon(0, jefe::qticons::lock());
            revItem->setData(0, Qt::AccessibleTextRole, rr.locked ? label + tr(", locked") : label);
            revItem->setData(0, kRoleId, QString::fromStdString(rr.id));
            revItem->setData(0, kRoleIsRevision, true);
            // Round headers are for grouping only -- clicking one has
            // no frame to jump to, and it isn't removable itself.
            revItem->setFlags(revItem->flags() & ~Qt::ItemIsSelectable);
            for (const auto& nr : rr.notes) {
                auto* noteItem = new QTreeWidgetItem(revItem);
                const QString noteLabel = noteRowLabel(nr);
                noteItem->setText(0, noteLabel);
                noteItem->setToolTip(0, noteLabel + tr("\nClick to go to this frame"));
                noteItem->setData(0, kRoleId, QString::fromStdString(nr.id));
                noteItem->setData(0, kRoleIsRevision, false);
                noteItem->setData(0, kRoleFromFrame, nr.from);
                QColor c;
                c.setRgbF(nr.colorR, nr.colorG, nr.colorB);
                noteItem->setIcon(0, colourSwatch(c));
                ++noteCount;
            }
            revItem->setExpanded(true);
        }
    }

    // One line naming the plate and what it holds; the tree's empty hint says
    // what to do next.
    const QString plateName = plate >= 0 ? tr("Plate %1").arg(plate + 1) : tr("No plate");
    QString status;
    if (!hasMedia) {
        status = plateName + kSep + tr("no media");
        tree_->setEmptyHint(tr("Load media on the active plate to add notes to it."));
    } else if (roundCount == 0) {
        status = plateName + kSep + tr("no notes");
        tree_->setEmptyHint(tr("No notes yet.\n\nPick a tool above, then draw on the viewport."));
    } else {
        status = plateName + kSep
               + (noteCount == 1 ? tr("1 note") : tr("%1 notes").arg(noteCount))
               + (roundCount == 1 ? tr(" in 1 round") : tr(" in %1 rounds").arg(roundCount));
        if (jefe::qt::noteLockState(plate) == jefe::qt::NOTELOCK_LOCKED)
            status += kSep + tr("locked");
        tree_->setEmptyHint(QString());
    }
    statusLabel_->setText(status);

    toolFreehand_->setEnabled(hasMedia);
    toolArrow_->setEnabled(hasMedia);
    toolBox_->setEnabled(hasMedia);
    toolText_->setEnabled(hasMedia);
    colorButton_->setEnabled(hasMedia);
    sizeSpin_->setEnabled(hasMedia);
    tree_->setEnabled(hasMedia);

    updateActionButtons();
}

void NotesPanel_Qt::updateActionButtons() {
    const int plate = jefe::qt::getActivePlate();
    const bool hasMedia = plate >= 0 && jefe::qt::notesAvailableForPlate(plate);

    if (!hasMedia) {
        setLockButtonState(false);
        lockButton_->setEnabled(false);
        removeButton_->setEnabled(false);
        return;
    }

    // A locked revision refuses edits in the model; the UI disables the controls too.
    // Lock/Unlock is gated to the session host (or solo use) via isNotesHost().
    const int lockState = jefe::qt::noteLockState(plate);
    const bool isHost = jefe::qt::isNotesHost();
    if (lockState == jefe::qt::NOTELOCK_LOCKED) {
        setLockButtonState(true);
        lockButton_->setEnabled(isHost);
    } else {
        setLockButtonState(false);
        lockButton_->setEnabled(isHost && lockState == jefe::qt::NOTELOCK_OPEN);
    }
    // Say why the button is off (tooltips show on disabled buttons).
    if (!isHost)
        lockButton_->setToolTip(tr("Only the session host can lock or unlock a round"));
    else if (lockState == jefe::qt::NOTELOCK_NONE)
        lockButton_->setToolTip(tr("Lock Round: nothing to lock until a note is drawn"));

    QTreeWidgetItem* sel = tree_->currentItem();
    bool canRemove = false;
    if (sel && !sel->data(0, kRoleIsRevision).toBool()) {
        const std::string id = sel->data(0, kRoleId).toString().toStdString();
        canRemove = jefe::qt::canRemoveNote(plate, id);
    }
    removeButton_->setEnabled(canRemove);
}

void NotesPanel_Qt::onColorButtonClicked() {
    float r = 1.0f, g = 0.2f, b = 0.2f;
    jefe::qt::getActiveNoteColor(r, g, b);
    QColor start;
    start.setRgbF(r, g, b);
    const QColor chosen = QColorDialog::getColor(start, this, tr("Note Colour"));
    if (chosen.isValid()) {
        jefe::qt::setActiveNoteColor(float(chosen.redF()), float(chosen.greenF()),
                                      float(chosen.blueF()));
        rebuildColorSwatch();
    }
}

void NotesPanel_Qt::onSizeChanged(int value) {
    jefe::qt::setActiveNoteSize(value);
}

void NotesPanel_Qt::onTreeItemClicked(QTreeWidgetItem* item, int /*column*/) {
    if (!item || item->data(0, kRoleIsRevision).toBool()) return;
    jefe::qt::seekToFrame(item->data(0, kRoleFromFrame).toInt());
    emit viewportRepaintRequested();
}

void NotesPanel_Qt::onLockClicked() {
    const int plate = jefe::qt::getActivePlate();
    if (plate < 0) return;
    bool ok = false;
    switch (jefe::qt::noteLockState(plate)) {
        case jefe::qt::NOTELOCK_OPEN:   ok = jefe::qt::lockOpenRevision(plate); break;
        case jefe::qt::NOTELOCK_LOCKED: ok = jefe::qt::unlockLatestRevision(plate); break;
        default: break;
    }
    if (ok) {
        refresh();
        emit viewportRepaintRequested();
    } else {
        updateActionButtons();   // undo the click's own check toggle
    }
}

void NotesPanel_Qt::setLockButtonState(bool locked) {
    const QSignalBlocker block(lockButton_);
    lockButton_->setChecked(locked);
    lockButton_->setAccessibleName(locked ? tr("Unlock Round") : tr("Lock Round"));
    lockButton_->setToolTip(locked ? tr("Unlock Round: reopen this round for new notes")
                                   : tr("Lock Round: freeze this round's notes"));
}

void NotesPanel_Qt::onRemoveClicked() {
    const int plate = jefe::qt::getActivePlate();
    QTreeWidgetItem* sel = tree_->currentItem();
    if (plate < 0 || !sel || sel->data(0, kRoleIsRevision).toBool()) return;
    const std::string id = sel->data(0, kRoleId).toString().toStdString();
    if (jefe::qt::removeNoteFromPlate(plate, id)) {
        refresh();
        emit viewportRepaintRequested();
    }
}

bool NotesPanel_Qt::eventFilter(QObject* obj, QEvent* ev) {
    if (obj == tree_ && ev->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(ev)->key();
        if ((key == Qt::Key_Delete || key == Qt::Key_Backspace) && removeButton_->isEnabled()) {
            onRemoveClicked();
            return true;
        }
    }
    return QWidget::eventFilter(obj, ev);
}
