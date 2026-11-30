// SPDX-License-Identifier: GPL-2.0-or-later
#include "PlaylistPanel_qt.h"
#include "SequenceLoadBridge_qt.h"
#include "EmptyHintView_qt.h"
#include "FlowLayout_qt.h"
#include "UiMetrics_qt.h"
#include "qticons.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QScrollBar>
#include <QStyle>
#include <QPushButton>
#include <QSettings>
#include <QToolButton>
#include <QVBoxLayout>
#include <QApplication>
#include <QDrag>
#include <QFile>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>

namespace {
constexpr const char* kCompactKey   = "Playlist/compactView";
constexpr const char* kFullPathsKey = "Playlist/showFullPaths";
constexpr const char* kAutoAdvKey   = "Playlist/autoAdvance";
constexpr const char* kLoopKey      = "Playlist/loop";
constexpr const char* kScaleOnKey   = "Playlist/scaleOverrideOn";
constexpr const char* kScaleValKey  = "Playlist/scaleOverridePct";
constexpr const char* kLastDirKey   = "Playlist/lastAddDir";

// Paints its text elided to its width, the full text in the tooltip; it never
// asks the card for more width than the list gives it.
class ElidedLabel : public QLabel {
public:
    ElidedLabel(const QString& text, Qt::TextElideMode mode, QWidget* parent)
        : QLabel(text, parent), mode_(mode) {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setToolTip(text);
        setProperty(jefe::qt::ui::kDensityElidedProperty, true);
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const QRect r = contentsRect();
        style()->drawItemText(&p, r, Qt::AlignLeft | Qt::AlignVCenter, palette(), isEnabled(),
                              fontMetrics().elidedText(text(), mode_, r.width()), foregroundRole());
    }
private:
    Qt::TextElideMode mode_;
};

// The index column fits two digits; the detail rows indent to the name's edge.
int indexColumnWidth(const QFontMetrics& fm) {
    return qMax(jefe::qt::ui::kIconPx, fm.horizontalAdvance(QStringLiteral("00")));
}

QString bitDepthLabel(const std::string& depth) {
    const QString d = QString::fromStdString(depth);
    bool numeric = false;
    d.toInt(&numeric);
    return numeric ? d + QStringLiteral("-bit") : d.toUpper();
}

QString itemCount(int n) {
    return n == 1 ? QStringLiteral("1 item") : QStringLiteral("%1 items").arg(n);
}

// A card drag carries its row and this process's id, so a drag from another
// JefeCheck window or app never reorders this list.
constexpr const char* kRowMime = "application/x-jefecheck-playlist-row";

// The grip at the head of each card: a press and a move past the platform drag
// distance start a drag of the card's row. The panel's viewport event filter
// shows the drop line and makes the move.
class PlaylistDragHandle : public QLabel {
public:
    PlaylistDragHandle(int row, PlaylistItemCard* card)
        : QLabel(card), row_(row), card_(card) {
        using namespace jefe::qt::ui;
        setPixmap(jefe::qticons::dragHandle().pixmap(QSize(kIconPx, kIconPx)));
        setAlignment(Qt::AlignCenter);
        setFixedSize(kIconPx, kControlH);
        setCursor(Qt::OpenHandCursor);
        setToolTip("Drag to reorder (Shift+Up / Shift+Down)");
        setAccessibleName(QString("Reorder item %1").arg(row + 1));
    }

    static QMimeData* mimeFor(int row) {
        auto* mime = new QMimeData;
        mime->setData(kRowMime, QByteArray::number(QCoreApplication::applicationPid()) + ':' +
                                    QByteArray::number(row));
        return mime;
    }
    // The dragged row, or -1 when the payload is not a card drag from this process.
    static int rowFrom(const QMimeData* mime) {
        if (!mime || !mime->hasFormat(kRowMime)) return -1;
        const QList<QByteArray> parts = mime->data(kRowMime).split(':');
        if (parts.size() != 2 || parts[0].toLongLong() != QCoreApplication::applicationPid()) return -1;
        bool ok = false;
        const int row = parts[1].toInt(&ok);
        return ok ? row : -1;
    }

protected:
    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton) { pressPos_ = ev->position().toPoint(); pressed_ = true; }
        ev->accept();   // the list does not select or start its own drag from the grip
    }
    void mouseReleaseEvent(QMouseEvent* ev) override { pressed_ = false; ev->accept(); }
    void mouseMoveEvent(QMouseEvent* ev) override {
        if (!pressed_ || !(ev->buttons() & Qt::LeftButton)) return;
        if ((ev->position().toPoint() - pressPos_).manhattanLength() < QApplication::startDragDistance())
            return;
        pressed_ = false;
        // The drag belongs to the list's viewport, not to this grip: a list refresh
        // during the drag (auto-advance, a peer's playlist) deletes the cards.
        QWidget* owner = card_->parentWidget() ? card_->parentWidget() : card_;
        auto* drag = new QDrag(owner);
        drag->setMimeData(mimeFor(row_));
        drag->setPixmap(card_->grab());
        drag->setHotSpot(mapTo(card_, pressPos_));
        QPointer<PlaylistItemCard> card = card_;
        drag->exec(Qt::MoveAction, Qt::MoveAction);
        if (card) emit card->dragEnded();
    }

private:
    int row_;
    PlaylistItemCard* card_;
    QPoint pressPos_;
    bool pressed_ = false;
};

// The accent line between cards where a dragged card will land.
class DropLine : public QWidget {
public:
    explicit DropLine(QWidget* parent) : QWidget(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setProperty(jefe::qt::ui::kDensityExemptProperty, true);
        setObjectName("playlist.dropIndicator");
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(0xd4, 0x77, 0x1e));   // the theme accent
    }
};
}

// ---- PlaylistItemCard implementation ----

PlaylistItemCard::PlaylistItemCard(int index, const QString& name, bool expanded,
                                   bool fullPaths, QWidget* parent)
    : QWidget(parent), index_(index), expanded_(expanded), fullPaths_(fullPaths) {
    setObjectName(QString("playlist.card.%1").arg(index));
    setToolTip(QString("%1\nDouble-click or press Enter to load").arg(name));

    auto* outer = new QVBoxLayout(this);
    using namespace jefe::qt::ui;
    outer->setContentsMargins(kGapTight, kGapTight, kGapTight, kGapTight);
    outer->setSpacing(kGapTight);

    auto* header = new QHBoxLayout();
    applyRowMetrics(header);

    // The grip drags the card to a new place (developer_notes.md §25).
    auto* handle = new PlaylistDragHandle(index, this);
    handle->setObjectName(QString("playlist.card.%1.handle").arg(index));
    header->addWidget(handle);

    indexLabel_ = new QLabel(this);
    indexLabel_->setObjectName(QString("playlist.card.%1.index").arg(index));
    indexLabel_->setProperty("listSecondary", true);
    indexLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    indexLabel_->setFixedWidth(indexColumnWidth(indexLabel_->fontMetrics()));
    header->addWidget(indexLabel_);
    setLoaded(false);

    auto* nameLab = new ElidedLabel(name, Qt::ElideMiddle, this);   // keeps the frame range end
    nameLab->setObjectName(QString("playlist.card.%1.name").arg(index));
    header->addWidget(nameLab, /*stretch*/ 1);

    chevron_ = new QToolButton(this);
    chevron_->setObjectName(QString("playlist.card.%1.chevron").arg(index));
    chevron_->setAutoRaise(true);
    makeIconButton(chevron_);
    connect(chevron_, &QToolButton::clicked, this,
            [this]() { emit toggleExpandRequested(index_); });
    header->addWidget(chevron_);

    auto* removeBtn = new QToolButton(this);
    removeBtn->setObjectName(QString("playlist.card.%1.remove").arg(index));
    removeBtn->setIcon(jefe::qticons::remove());  // ✕
    makeIconButton(removeBtn);
    removeBtn->setAutoRaise(true);
    removeBtn->setToolTip("Remove from playlist");
    removeBtn->setAccessibleName(QString("Remove item %1").arg(index + 1));
    connect(removeBtn, &QToolButton::clicked, this,
            [this]() { emit removeRequested(index_); });
    header->addWidget(removeBtn);

    outer->addLayout(header);

    detail_ = new QWidget(this);
    detail_->setProperty("cardDetail", true);   // QSS: no theme fill behind the rows
    detailLayout_ = new QVBoxLayout(detail_);
    // Detail rows start at the name's left edge (past the grip and the index).
    detailLayout_->setContentsMargins(kIconPx + kGap + indexColumnWidth(fontMetrics()) + kGap, 0, 0, 0);
    detailLayout_->setSpacing(0);
    outer->addWidget(detail_);

    rebuildDetail();
    setExpanded(expanded_);
}

void PlaylistItemCard::rebuildDetail() {
    // Clear existing rows.
    QLayoutItem* it;
    while ((it = detailLayout_->takeAt(0)) != nullptr) {
        if (it->widget()) it->widget()->deleteLater();
        delete it;
    }
    const QString sep = QStringLiteral("  ·  ");   // middle dot
    for (const auto& d : jefe::qt::getPlaylistItemDetail(index_)) {
        QString path = QString::fromStdString(d.path);
        if (!fullPaths_) path = QFileInfo(path).fileName();
        // Two rows per track: the file (middle-elided, so the frame number and
        // extension stay), then its range and load settings.
        auto* file = new ElidedLabel(QString::fromStdString(d.letter) + QStringLiteral("  ") + path,
                                     Qt::ElideMiddle, detail_);
        detailLayout_->addWidget(file);
        QStringList parts;
        parts << QString("%1–%2 (%3)").arg(d.fromFrame).arg(d.toFrame).arg(d.totalFrames)
              << QString("%1%").arg(d.scalePct)
              << QString::fromStdString(d.filter);
        if (d.crop) parts << QStringLiteral("crop");
        if (!d.bitDepth.empty()) parts << bitDepthLabel(d.bitDepth);
        auto* row = new ElidedLabel(parts.join(sep), Qt::ElideRight, detail_);
        row->setProperty("listSecondary", true);
        row->setContentsMargins(file->fontMetrics().horizontalAdvance(
                                    QString::fromStdString(d.letter) + QStringLiteral("  ")), 0, 0, 0);
        detailLayout_->addWidget(row);
    }
}

void PlaylistItemCard::setExpanded(bool on) {
    expanded_ = on;
    if (chevron_) {
        chevron_->setIcon(jefe::qticons::chevron(on));
        chevron_->setToolTip(on ? "Hide track details" : "Show track details");
        chevron_->setAccessibleName(
            QString("%1 item %2").arg(on ? "Collapse" : "Expand").arg(index_ + 1));
    }
    if (detail_) detail_->setVisible(on);
    updateGeometry();
}

void PlaylistItemCard::setLoaded(bool on) {
    // The loaded item shows the accent play glyph in its index column; the list's
    // own selection (QSS, QListView[cardList]) marks the selected row separately.
    const QString name = on ? QString("Item %1, loaded").arg(index_ + 1)
                            : QString("Item %1").arg(index_ + 1);
    if (on) {
        const int px = jefe::qt::ui::kIconPx;
        indexLabel_->setPixmap(
            jefe::qticons::play().pixmap(QSize(px, px), QIcon::Normal, QIcon::On));
        indexLabel_->setToolTip(name);
    } else {
        indexLabel_->setText(QString::number(index_ + 1));
        indexLabel_->setToolTip(QString());
    }
    indexLabel_->setAccessibleName(name);
}

void PlaylistItemCard::mouseDoubleClickEvent(QMouseEvent* ev) {
    emit loadRequested(index_);
    QWidget::mouseDoubleClickEvent(ev);
}

// ---- PlaylistPanel_Qt implementation ----

PlaylistPanel_Qt::PlaylistPanel_Qt(QWidget* parent) : QWidget(parent) {
    setObjectName("playlist.panel");
    QSettings s;

    auto* hintList = new jefe::qt::ui::EmptyHintView<QListWidget>(this);
    hintList->setEmptyHint(
        "No items yet.\n\nAdd the current tracks or files with the buttons below, "
        "or drop media or a .jpl playlist here.");
    list_ = hintList;
    list_->setObjectName("playlist.list");
    list_->setAccessibleName("Playlist items");
    list_->setProperty("cardList", true);   // QSS: accent-outlined selection behind the cards
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    list_->setDragDropMode(QAbstractItemView::DropOnly);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Re-lay the rows on every resize, so the cards narrow with the dock instead of keeping their old width.
    list_->setResizeMode(QListView::Adjust);
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    list_->setAcceptDrops(true);
    list_->viewport()->setAcceptDrops(true);
    list_->installEventFilter(this);
    list_->viewport()->installEventFilter(this);
    connect(list_, &QListWidget::customContextMenuRequested,
            this, &PlaylistPanel_Qt::showContextMenu);
    connect(list_, &QListWidget::currentRowChanged,
            this, [this](int) { updateActionButtons(); });

    // Icon-only across the board: the dock is too narrow for icon+text without
    // truncating. Tooltips carry the meaning and the shortcut; accessible names
    // keep the old labels.
    auto mkIcon = [this](const QIcon& icon, const char* obj, const QString& tip,
                         const QString& name, void (PlaylistPanel_Qt::*slot)()) {
        auto* b = jefe::qticons::makeIconButton(this, icon, tip, name);
        b->setObjectName(obj);
        connect(b, &QPushButton::clicked, this, slot);
        return b;
    };
    auto* addCurBtn = mkIcon(jefe::qticons::add(), "playlist.button.addcurrent",
        "Add the current tracks as a new item", "Add Current",
        &PlaylistPanel_Qt::onAddCurrent);
    auto* addFilesBtn = mkIcon(jefe::qticons::addFiles(), "playlist.button.addfiles",
        "Add files as a new item…", "Add Files…",
        &PlaylistPanel_Qt::onAddFiles);
    removeBtn_ = mkIcon(jefe::qticons::remove(), "playlist.button.remove",
        "Remove the selected item (Delete)", "Remove", &PlaylistPanel_Qt::onRemoveClicked);
    clearBtn_ = mkIcon(jefe::qticons::trash(), "playlist.button.clear",
        "Remove every item from the playlist (asks first)", "Clear", &PlaylistPanel_Qt::onClearClicked);
    auto* loadBtn = mkIcon(jefe::qticons::folder(), "playlist.button.load",
        "Open a .jpl playlist (replaces this one)…", "Load…", &PlaylistPanel_Qt::onLoadClicked);
    saveBtn_ = mkIcon(jefe::qticons::save(), "playlist.button.save",
        "Save the playlist as a .jpl…", "Save…", &PlaylistPanel_Qt::onSaveClicked);

    compactCheck_ = new QCheckBox("Compact", this);
    compactCheck_->setObjectName("playlist.check.compact");
    compactCheck_->setToolTip("Hide each item's track details");
    compactCheck_->setChecked(s.value(kCompactKey, true).toBool());
    connect(compactCheck_, &QCheckBox::toggled, this, [this](bool on) {
        QSettings st; st.setValue(kCompactKey, on); refreshList();
    });

    fullPathsCheck_ = new QCheckBox("Full paths", this);
    fullPathsCheck_->setObjectName("playlist.check.fullpaths");
    fullPathsCheck_->setToolTip("Show each track's full path instead of its file name");
    fullPathsCheck_->setChecked(s.value(kFullPathsKey, false).toBool());
    connect(fullPathsCheck_, &QCheckBox::toggled, this, [this](bool on) {
        QSettings st; st.setValue(kFullPathsKey, on); refreshList();
    });

    autoAdvanceCheck_ = new QCheckBox("Auto-advance", this);
    autoAdvanceCheck_->setObjectName("playlist.check.autoadvance");
    autoAdvanceCheck_->setToolTip(
        "When an item plays to its end in play-once mode, load and play the next item");
    autoAdvanceCheck_->setChecked(s.value(kAutoAdvKey, false).toBool());

    loopCheck_ = new QCheckBox("Loop playlist", this);
    loopCheck_->setObjectName("playlist.check.loop");
    loopCheck_->setToolTip("After the last item, auto-advance goes back to the first");
    loopCheck_->setChecked(s.value(kLoopKey, false).toBool());
    loopCheck_->setEnabled(autoAdvanceCheck_->isChecked());   // only auto-advance reads it
    connect(loopCheck_, &QCheckBox::toggled, this, [](bool on) {
        QSettings st; st.setValue(kLoopKey, on);
    });
    connect(autoAdvanceCheck_, &QCheckBox::toggled, this, [this](bool on) {
        QSettings st; st.setValue(kAutoAdvKey, on);
        loopCheck_->setEnabled(on);
    });

    scaleOverrideCheck_ = new QCheckBox("Scale override", this);
    scaleOverrideCheck_->setObjectName("playlist.check.scaleoverride");
    scaleOverrideCheck_->setToolTip("Load every item's tracks at this decode scale");
    scaleOverrideCheck_->setChecked(s.value(kScaleOnKey, false).toBool());
    scaleCombo_ = new QComboBox(this);
    scaleCombo_->setObjectName("playlist.combo.scale");
    scaleCombo_->setToolTip("Decode scale for playlist loads");
    scaleCombo_->setAccessibleName("Scale override percentage");
    scaleCombo_->addItem("100%", 100);
    scaleCombo_->addItem("50%", 50);
    scaleCombo_->addItem("25%", 25);
    {
        int idx = scaleCombo_->findData(s.value(kScaleValKey, 100).toInt());
        scaleCombo_->setCurrentIndex(idx < 0 ? 0 : idx);
    }
    scaleCombo_->setEnabled(scaleOverrideCheck_->isChecked());
    connect(scaleOverrideCheck_, &QCheckBox::toggled, this, [this](bool on) {
        QSettings st; st.setValue(kScaleOnKey, on);
        scaleCombo_->setEnabled(on);
        applyScaleOverride();
    });
    connect(scaleCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
        QSettings st; st.setValue(kScaleValKey, scaleCombo_->currentData().toInt());
        applyScaleOverride();
    });

    status_ = new QLabel(this);
    status_->setObjectName("playlist.status.label");
    status_->setProperty("listSecondary", true);

    // Rows wrap (FlowLayout) so narrow docks never overlap controls.
    using namespace jefe::qt::ui;
    // A bare QCheckBox reports its pre-stylesheet size to a FlowLayout, so each
    // is wrapped in a one-item row that positions from the styled size.
    auto wrapped = [](QWidget* host, QWidget* w) {
        auto* box = new QWidget(host);
        auto* h = new QHBoxLayout(box);
        applyRowMetrics(h);
        h->addWidget(w);
        return box;
    };
    // Buttons sit in groups (add | remove | file | clear) that wrap
    // whole: 4 px inside a group, 8 px between groups. Clear, the one action that
    // empties the list, sits last, away from the per-item buttons.
    auto group = [](QWidget* host, std::initializer_list<QWidget*> ws) {
        auto* box = new QWidget(host);
        auto* h = new QHBoxLayout(box);
        applyRowMetrics(h, kGapTight);
        for (QWidget* w : ws) h->addWidget(w);
        return box;
    };
    auto* row1Host = new QWidget(this);
    auto* row1 = new FlowLayout_Qt(row1Host, 0, kGap, kGapTight);
    row1->addWidget(group(row1Host, {addCurBtn, addFilesBtn}));
    row1->addWidget(group(row1Host, {removeBtn_}));
    row1->addWidget(group(row1Host, {loadBtn, saveBtn_}));
    row1->addWidget(group(row1Host, {clearBtn_}));

    // View options, then playback/load options.
    auto* row2Host = new QWidget(this);
    auto* row2 = new FlowLayout_Qt(row2Host, 0, kGap, kGapTight);
    row2->addWidget(wrapped(row2Host, compactCheck_));
    row2->addWidget(wrapped(row2Host, fullPathsCheck_));

    auto* row3Host = new QWidget(this);
    auto* row3 = new FlowLayout_Qt(row3Host, 0, kGap, kGapTight);
    row3->addWidget(wrapped(row3Host, autoAdvanceCheck_));
    row3->addWidget(wrapped(row3Host, loopCheck_));
    {   // The override and its percentage wrap together.
        auto* scalePair = new QWidget(row3Host);
        auto* h = new QHBoxLayout(scalePair);
        applyRowMetrics(h, kGapTight);
        useWidgetRect(scaleOverrideCheck_);   // the native layout rect is narrower than its paint
        h->addWidget(scaleOverrideCheck_);
        h->addWidget(scaleCombo_);
        row3->addWidget(scalePair);
    }

    for (QWidget* host : {row1Host, row2Host, row3Host}) keepMinHeightForWidth(host);

    auto* outer = new QVBoxLayout(this);
    applyGroupMetrics(outer);
    // Summary line over the list, as in the Notes dock.
    outer->addWidget(status_);
    outer->addWidget(list_, 1);
    outer->addWidget(row1Host);
    outer->addSpacing(kGapTight);   // 12 px between the buttons and the options
    outer->addWidget(row2Host);
    outer->addWidget(row3Host);

    applyScaleOverride();   // seed override from restored state
    refreshList();
}

void PlaylistPanel_Qt::applyScaleOverride() {
    const int pct = scaleOverrideCheck_->isChecked()
                    ? scaleCombo_->currentData().toInt() : 0;
    jefe::qt::setPlaylistScaleOverride(pct);
}

int PlaylistPanel_Qt::selectedRow() const {
    return list_ ? list_->currentRow() : -1;
}

void PlaylistPanel_Qt::updateActionButtons() {
    const int r = selectedRow();
    const int n = list_->count();
    removeBtn_->setEnabled(r >= 0);
    clearBtn_->setEnabled(n > 0);
    saveBtn_->setEnabled(n > 0);
}

void PlaylistPanel_Qt::updateStatus() {
    const int n = list_->count();
    const int loaded = jefe::qt::currentContentIsPlaylistItem()
                       ? jefe::qt::getSelectedPlaylistItem() : -1;
    if (n == 0) status_->setText("No items");
    else if (loaded >= 0 && loaded < n)
        status_->setText(QString("%1  ·  item %2 loaded").arg(itemCount(n)).arg(loaded + 1));
    else status_->setText(itemCount(n));
}

void PlaylistPanel_Qt::refreshList() {
    const int prev = list_->currentRow();
    list_->clear();
    const auto names = jefe::qt::getPlaylistItemNames();
    const bool expanded = !compactCheck_->isChecked();
    const bool fullPaths = fullPathsCheck_->isChecked();
    const int selected = jefe::qt::currentContentIsPlaylistItem() ? jefe::qt::getSelectedPlaylistItem() : -1;
    for (int i = 0; i < (int)names.size(); ++i) {
        auto* card = new PlaylistItemCard(
            i, QString::fromStdString(names[i]), expanded, fullPaths, list_);
        card->setLoaded(i == selected);
        connect(card, &PlaylistItemCard::loadRequested,
                this, &PlaylistPanel_Qt::loadRow);
        connect(card, &PlaylistItemCard::removeRequested, this, [this](int r) {
            jefe::qt::removePlaylistItem(r); refreshList();
        });
        connect(card, &PlaylistItemCard::dragEnded, this, &PlaylistPanel_Qt::hideDropIndicator);
        connect(card, &PlaylistItemCard::toggleExpandRequested, this,
                [this](int r) {
            if (auto* it = list_->item(r))
                if (auto* c = qobject_cast<PlaylistItemCard*>(
                        list_->itemWidget(it))) {
                    c->setExpanded(!c->isExpanded());
                    it->setSizeHint(QSize(0, c->sizeHint().height()));
                }
        });
        auto* it = new QListWidgetItem(list_);
        it->setSizeHint(QSize(0, card->sizeHint().height()));
        list_->setItemWidget(it, card);
    }
    if (prev >= 0 && prev < list_->count()) list_->setCurrentRow(prev);
    updateStatus();
    updateActionButtons();
}

void PlaylistPanel_Qt::onAddCurrent() {
    jefe::qt::addCurrentAsPlaylistItem();
    refreshList();
    list_->setCurrentRow(list_->count() - 1);
}

void PlaylistPanel_Qt::onAddFiles() {
    QSettings s;
    const QString seed = s.value(kLastDirKey, QDir::homePath()).toString();
    const QStringList chosen = QFileDialog::getOpenFileNames(
        this, "Add Files to Playlist", seed,
        "Media files (*.exr *.dpx *.png *.jpg *.jpeg *.tif *.tiff *.tga *.bmp *.mov *.mp4 *.mxf);;"
        "Movies (*.mov *.mp4 *.mxf);;"
        "Image files (*.exr *.dpx *.png *.jpg *.jpeg *.tif *.tiff *.tga *.bmp);;"
        "All files (*)");
    if (chosen.isEmpty()) return;
    s.setValue(kLastDirKey, QFileInfo(chosen.first()).absolutePath());
    std::vector<std::string> paths;
    for (const auto& p : chosen) paths.push_back(p.toStdString());
    jefe::qt::addPlaylistFiles(paths);
    refreshList();
    list_->setCurrentRow(list_->count() - 1);
}

void PlaylistPanel_Qt::onRemoveClicked() {
    const int r = selectedRow();
    if (r < 0) return;
    jefe::qt::removePlaylistItem(r);
    refreshList();
}

void PlaylistPanel_Qt::moveItem(int from, int to) {
    const int n = list_->count();
    if (from < 0 || from >= n || to < 0 || to >= n || from == to) return;
    jefe::qt::movePlaylistItemTo(from, to);   // the backing vector first, then the view from it
    refreshList();
    list_->setCurrentRow(to);
}

void PlaylistPanel_Qt::onClearClicked() {
    const int n = list_->count();
    if (n == 0 || !confirmClear(n)) return;
    jefe::qt::clearPlaylist();
    refreshList();
}

bool PlaylistPanel_Qt::confirmClear(int count) {
    if (clearConfirm_) return clearConfirm_(count);
    QMessageBox box(QMessageBox::Question, "Clear Playlist",
                    count == 1 ? QStringLiteral("Clear the playlist? This removes its 1 item.")
                               : QString("Clear the playlist? This removes all %1.").arg(itemCount(count)),
                    QMessageBox::NoButton, this);
    box.setObjectName("playlist.clear.confirm");
    QPushButton* clear = box.addButton("Clear", QMessageBox::DestructiveRole);
    clear->setObjectName("playlist.clear.confirm.clear");
    QPushButton* cancel = box.addButton("Cancel", QMessageBox::RejectRole);
    cancel->setObjectName("playlist.clear.confirm.cancel");
    box.setDefaultButton(cancel);
    box.setEscapeButton(cancel);
    box.exec();
    return box.clickedButton() == clear;
}

int PlaylistPanel_Qt::dropGapAt(const QPoint& viewportPos) const {
    // The gap above the first row whose middle is below the point; past the last row, the end.
    const int n = list_->count();
    for (int r = 0; r < n; ++r)
        if (viewportPos.y() < list_->visualItemRect(list_->item(r)).center().y()) return r;
    return n;
}

void PlaylistPanel_Qt::showDropIndicator(int gap) {
    const int n = list_->count();
    if (n == 0 || gap < 0 || gap > n) { hideDropIndicator(); return; }
    const int y = gap < n ? list_->visualItemRect(list_->item(gap)).top()
                          : list_->visualItemRect(list_->item(n - 1)).bottom() + 1;
    if (!dropIndicator_) dropIndicator_ = new DropLine(list_->viewport());
    using namespace jefe::qt::ui;
    const int h = 2;
    dropIndicator_->setGeometry(kGapTight, qMax(0, y - h / 2),
                                qMax(0, list_->viewport()->width() - 2 * kGapTight), h);
    dropIndicator_->show();
    dropIndicator_->raise();
}

void PlaylistPanel_Qt::hideDropIndicator() {
    // Made per drag and deleted after, so the idle list carries no extra child.
    if (!dropIndicator_) return;
    dropIndicator_->hide();
    dropIndicator_->deleteLater();
    dropIndicator_ = nullptr;
}

void PlaylistPanel_Qt::onSaveClicked() {
    QSettings s;
    const QString seed = s.value(kLastDirKey, QDir::homePath()).toString();
    QString chosen = QFileDialog::getSaveFileName(
        this, "Save Playlist", seed, "JefeCheck playlist (*.jpl)");
    if (chosen.isEmpty()) return;
    s.setValue(kLastDirKey, QFileInfo(chosen).absolutePath());
    jefe::qt::savePlaylistFile(chosen.toStdString());
    status_->setText(QString("Saved %1 to %2")
                         .arg(itemCount(list_->count()), QFileInfo(chosen).fileName()));
}

void PlaylistPanel_Qt::onLoadClicked() {
    QSettings s;
    const QString seed = s.value(kLastDirKey, QDir::homePath()).toString();
    const QString chosen = QFileDialog::getOpenFileName(
        this, "Open Playlist", seed, "JefeCheck playlist (*.jpl);;All files (*)");
    if (chosen.isEmpty()) return;
    s.setValue(kLastDirKey, QFileInfo(chosen).absolutePath());
    jefe::qt::loadPlaylistFile(chosen.toStdString());
    refreshList();
}

void PlaylistPanel_Qt::loadRow(int row) {
    if (row < 0 || row >= list_->count()) return;
    jefe::qt::loadPlaylistItem(row);
    refreshList();   // refresh the loaded marker
}

void PlaylistPanel_Qt::advanceToNext() {
    if (!autoAdvanceCheck_ || !autoAdvanceCheck_->isChecked()) return;
    if (!jefe::qt::currentContentIsPlaylistItem()) return;
    const int cur = jefe::qt::getSelectedPlaylistItem();
    const int count = (int)jefe::qt::getPlaylistItemNames().size();
    if (count <= 0) { jefe::qt::pausePlaybackIfPlaying(); return; }
    int next = cur + 1;
    if (next >= count) {
        if (loopCheck_->isChecked()) next = 0;
        else { jefe::qt::pausePlaybackIfPlaying(); return; }
    }
    if (next < 0) next = 0;
    jefe::qt::loadPlaylistItemAndPlay(next);
    refreshList();
}

void PlaylistPanel_Qt::showContextMenu(const QPoint& pos) {
    // Right-click acts on the row under the pointer, not on an older selection.
    if (QListWidgetItem* under = list_->itemAt(pos)) list_->setCurrentItem(under);
    const int r = list_->currentRow();
    const int n = list_->count();
    QMenu menu(this);
    QAction* load = menu.addAction("Load");
    QAction* append = menu.addAction("Append Tracks…");
    QAction* remove = menu.addAction("Remove");
    menu.addSeparator();
    QAction* up = menu.addAction("Move Up");
    QAction* down = menu.addAction("Move Down");
    menu.addSeparator();
    QAction* full = menu.addAction("Show Full Paths");
    full->setCheckable(true); full->setChecked(fullPathsCheck_->isChecked());
    QAction* compact = menu.addAction("Compact View");
    compact->setCheckable(true); compact->setChecked(compactCheck_->isChecked());
    for (QAction* a : {load, append, remove}) a->setEnabled(r >= 0);
    up->setEnabled(r > 0);
    down->setEnabled(r >= 0 && r < n - 1);
    QAction* picked = menu.exec(list_->viewport()->mapToGlobal(pos));
    if (!picked) return;
    if (picked == load && r >= 0) loadRow(r);
    else if (picked == remove && r >= 0) { jefe::qt::removePlaylistItem(r); refreshList(); }
    else if (picked == up) moveItem(r, r - 1);
    else if (picked == down) moveItem(r, r + 1);
    else if (picked == full) fullPathsCheck_->setChecked(full->isChecked());
    else if (picked == compact) compactCheck_->setChecked(compact->isChecked());
    else if (picked == append && r >= 0) {
        QSettings s;
        const QString seed = s.value(kLastDirKey, QDir::homePath()).toString();
        const QStringList files = QFileDialog::getOpenFileNames(
            this, "Append Tracks", seed, "All files (*)");
        if (files.isEmpty()) return;
        std::vector<std::string> paths;
        for (const auto& p : files) paths.push_back(p.toStdString());
        jefe::qt::appendTracksToPlaylistItem(r, paths);
        refreshList();
    }
}

bool PlaylistPanel_Qt::eventFilter(QObject* obj, QEvent* ev) {
    if (ev->type() == QEvent::KeyPress &&
        (obj == list_ || obj == list_->viewport())) {
        auto* ke = static_cast<QKeyEvent*>(ev);
        const int r = selectedRow();
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
            if (r >= 0) { loadRow(r); return true; }
        } else if (ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace) {
            if (r >= 0) { jefe::qt::removePlaylistItem(r); refreshList(); return true; }
        } else if ((ke->modifiers() & Qt::ShiftModifier) &&
                   ke->key() == Qt::Key_Up) {
            moveItem(r, r - 1); return true;
        } else if ((ke->modifiers() & Qt::ShiftModifier) &&
                   ke->key() == Qt::Key_Down) {
            moveItem(r, r + 1); return true;
        }
    }
    // A card dragged by its grip: the drop line follows the pointer, and the drop
    // moves the backing playlist item, then rebuilds the cards from it.
    if (obj == list_->viewport()) {
        if (ev->type() == QEvent::DragEnter || ev->type() == QEvent::DragMove) {
            auto* de = static_cast<QDragMoveEvent*>(ev);
            if (PlaylistDragHandle::rowFrom(de->mimeData()) >= 0) {
                const QPoint pos = de->position().toPoint();
                showDropIndicator(dropGapAt(pos));
                // Scroll a long list while the pointer sits at its top or bottom edge.
                const int edge = jefe::qt::ui::kControlH;
                QScrollBar* sb = list_->verticalScrollBar();
                if (pos.y() < edge) sb->setValue(sb->value() - sb->singleStep());
                else if (pos.y() > list_->viewport()->height() - edge)
                    sb->setValue(sb->value() + sb->singleStep());
                de->setDropAction(Qt::MoveAction);
                de->accept();
                return true;
            }
        } else if (ev->type() == QEvent::DragLeave) {
            hideDropIndicator();
        } else if (ev->type() == QEvent::Drop) {
            auto* de = static_cast<QDropEvent*>(ev);
            const int from = PlaylistDragHandle::rowFrom(de->mimeData());
            if (from >= 0) {
                hideDropIndicator();
                const int gap = dropGapAt(de->position().toPoint());
                const int to = gap > from ? gap - 1 : gap;   // the gap below `from` closes up
                de->setDropAction(Qt::MoveAction);
                de->accept();
                // After the drag returns: the move rebuilds the cards, the grip included.
                if (to != from)
                    QTimer::singleShot(0, this, [this, from, to]() { moveItem(from, to); });
                return true;
            }
        }
    }
    // DropOnly's model rejects URL mime by default, suppressing the Drop event;
    // accept drag-enter/move for URL payloads so Finder/Explorer drops fire.
    if ((ev->type() == QEvent::DragEnter || ev->type() == QEvent::DragMove) &&
        (obj == list_ || obj == list_->viewport())) {
        auto* de = static_cast<QDragMoveEvent*>(ev);
        if (de->mimeData()->hasUrls()) {
            de->acceptProposedAction();
            return true;
        }
    }
    if (ev->type() == QEvent::Drop &&
        (obj == list_ || obj == list_->viewport())) {
        auto* de = static_cast<QDropEvent*>(ev);
        if (de->mimeData()->hasUrls()) {
            QStringList media;
            QString jpl;
            for (const auto& u : de->mimeData()->urls()) {
                const QString lf = u.toLocalFile();
                if (lf.endsWith(".jpl", Qt::CaseInsensitive)) jpl = lf;
                else if (!lf.isEmpty()) media << lf;
            }
            if (!jpl.isEmpty()) {
                jefe::qt::loadPlaylistFile(jpl.toStdString());
                refreshList(); de->acceptProposedAction(); return true;
            }
            if (!media.isEmpty()) {
                // Drop on a card -> append to that item; else new item.
                QListWidgetItem* it = list_->itemAt(
                    de->position().toPoint());
                std::vector<std::string> paths;
                for (const auto& p : media) paths.push_back(p.toStdString());
                if (it) jefe::qt::appendTracksToPlaylistItem(
                            list_->row(it), paths);
                else jefe::qt::addPlaylistFiles(paths);
                refreshList(); de->acceptProposedAction(); return true;
            }
        }
    }
    return QWidget::eventFilter(obj, ev);
}

// ---- --playlist-test: reorder and Clear through the panel's event paths ----

int PlaylistPanel_Qt::runReorderSelfTest(const QString& imagePath) {
    int fails = 0;
    auto check = [&fails](bool ok, const char* what, const QString& detail = QString()) {
        std::printf("PLAYLIST-REORDER %s %s%s%s\n", ok ? "PASS" : "FAIL", what,
                    detail.isEmpty() ? "" : " ", qPrintable(detail));
        std::fflush(stdout);
        if (!ok) ++fails;
    };
    auto settle = []() { for (int i = 0; i < 4; ++i) QCoreApplication::processEvents(); };

    // Three items whose names tell them apart: copies of the test image.
    QTemporaryDir dir;
    const QString ext = QFileInfo(imagePath).suffix();
    QStringList names;
    jefe::qt::clearPlaylist();
    for (const char* tag : {"a", "b", "c"}) {
        const QString copy = dir.path() + QString("/reorder_%1.%2").arg(tag, ext);
        if (!QFile::copy(imagePath, copy)) { check(false, "seed", copy); return fails; }
        jefe::qt::addPlaylistFile(copy.toStdString());
        names << QFileInfo(copy).fileName();
    }
    auto order = []() {
        QStringList out;
        for (const auto& n : jefe::qt::getPlaylistItemNames()) out << QString::fromStdString(n);
        return out;
    };
    auto tagged = [&names](const char* tags) {
        QStringList want;
        for (const char* t = tags; *t; ++t) want << names[*t - 'a'];
        return want;
    };
    check(order() == tagged("abc"), "seed order", order().join(","));

    PlaylistPanel_Qt panel;
    panel.setAttribute(Qt::WA_DontShowOnScreen);
    panel.resize(320, 600);
    panel.show();
    panel.refreshList();
    settle();

    auto cardNamesMatch = [&]() {
        const QStringList want = order();
        // The list's own row widgets: the replaced cards linger until deleteLater runs.
        for (int i = 0; i < want.size(); ++i) {
            QWidget* card = panel.list_->item(i) ? panel.list_->itemWidget(panel.list_->item(i)) : nullptr;
            auto* lab = card ? card->findChild<QLabel*>(QString("playlist.card.%1.name").arg(i)) : nullptr;
            if (!lab || lab->toolTip() != want[i]) return false;
        }
        return panel.list_->count() == want.size();
    };

    check(!panel.findChild<QPushButton*>("playlist.button.up") &&
          !panel.findChild<QPushButton*>("playlist.button.down"), "no move up/down buttons");
    check(panel.findChild<QWidget*>("playlist.card.0.handle") != nullptr, "card has a drag handle");

    // A drag of card `from`, dropped at viewport point `pos`, through the viewport's events.
    auto dragTo = [&](int from, QPoint pos, bool& indicatorShown) {
        QWidget* vp = panel.list_->viewport();
        QMimeData* mime = PlaylistDragHandle::mimeFor(from);
        QDragEnterEvent enter(pos, Qt::MoveAction, mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(vp, &enter);
        QDragMoveEvent move(pos, Qt::MoveAction, mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(vp, &move);
        indicatorShown = panel.dropIndicator_ && panel.dropIndicator_->isVisible();
        QDropEvent drop(QPointF(pos), Qt::MoveAction, mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(vp, &drop);
        delete mime;
        settle();
    };
    auto rowRect = [&](int r) { return panel.list_->visualItemRect(panel.list_->item(r)); };

    bool shown = false;
    {   // Row 0 onto the lower half of row 2: it lands last.
        const QRect r = rowRect(2);
        dragTo(0, QPoint(r.center().x(), r.bottom() - 2), shown);
        check(shown, "drop indicator shows during the drag");
        check(order() == tagged("bca"), "drag first to last", order().join(","));
        check(cardNamesMatch(), "cards follow the drag");
        check(!panel.dropIndicator_ || !panel.dropIndicator_->isVisible(), "indicator gone after the drop");
    }
    {   // Row 2 onto the upper half of row 0: it lands first.
        const QRect r = rowRect(0);
        dragTo(2, QPoint(r.center().x(), r.top() + 2), shown);
        check(order() == tagged("abc"), "drag last to first", order().join(","));
    }
    {   // Row 0 onto the upper half of row 2: it lands in the middle.
        const QRect r = rowRect(2);
        dragTo(0, QPoint(r.center().x(), r.top() + 2), shown);
        check(order() == tagged("bac"), "drag first to middle", order().join(","));
        check(panel.list_->currentRow() == 1, "moved item is selected",
              QString::number(panel.list_->currentRow()));
    }
    {   // A drop on its own place changes nothing.
        const QRect r = rowRect(1);
        dragTo(1, QPoint(r.center().x(), r.top() + 2), shown);
        check(order() == tagged("bac"), "drop in place is a no-op", order().join(","));
    }
    {   // Shift+Down / Shift+Up go through the same move.
        panel.list_->setCurrentRow(0);
        QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::ShiftModifier);
        QCoreApplication::sendEvent(panel.list_, &down);
        settle();
        check(order() == tagged("abc"), "Shift+Down moves down", order().join(","));
        check(panel.list_->currentRow() == 1, "Shift+Down keeps the selection",
              QString::number(panel.list_->currentRow()));
        QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::ShiftModifier);
        QCoreApplication::sendEvent(panel.list_, &up);
        settle();
        check(order() == tagged("bac"), "Shift+Up moves up", order().join(","));
        check(cardNamesMatch(), "cards follow the keyboard");
    }

    // Clear asks first; Cancel keeps the items.
    auto* clearBtn = panel.findChild<QPushButton*>("playlist.button.clear");
    int asked = -1;
    panel.setClearConfirm([&asked](int n) { asked = n; return false; });
    if (clearBtn) clearBtn->click();
    check(asked == 3 && order().size() == 3, "Clear asks; Cancel keeps the items",
          QString("asked=%1 count=%2").arg(asked).arg(order().size()));
    // The real dialog: it names the count and Cancel is the default.
    panel.setClearConfirm(nullptr);
    QString boxText, defaultText;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&]() {
        if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
            boxText = box->text();
            if (box->defaultButton()) defaultText = box->defaultButton()->text();
            box->reject();
        }
    });
    poll.start(20);
    if (clearBtn) clearBtn->click();
    poll.stop();
    check(boxText.contains("3 items") && defaultText == "Cancel" && order().size() == 3,
          "Clear dialog: count named, Cancel default, Cancel keeps",
          QString("text=\"%1\" default=%2").arg(boxText, defaultText));
    panel.setClearConfirm([&asked](int n) { asked = n; return true; });
    if (clearBtn) clearBtn->click();
    settle();
    check(order().isEmpty() && panel.list_->count() == 0, "Clear on confirm empties the list");
    asked = -1;
    panel.onClearClicked();
    check(asked == -1 && clearBtn && !clearBtn->isEnabled(), "empty list: no question, Clear disabled");

    jefe::qt::clearPlaylist();
    return fails;
}
