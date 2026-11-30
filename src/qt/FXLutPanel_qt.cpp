// SPDX-License-Identifier: GPL-2.0-or-later
#include "FXLutPanel_qt.h"
#include "qticons.h"
#include "SequenceLoadBridge_qt.h"
#include "LUTPreview_qt.h"
#include "UiMetrics_qt.h"
#include "FlowLayout_qt.h"

#include <algorithm>
#include <QCheckBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QHBoxLayout>
#include <QFontMetrics>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMimeData>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QSplitter>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QVBoxLayout>

namespace {
const char* const kDropHint = "Drop .cube, .cub or .lut files here to load them.";

// Roles for sortable/lookup data carried on each LUT row.
constexpr int kGuiIndexRole = Qt::UserRole;       // panel gui index (col 0)
constexpr int kSortIntRole  = Qt::UserRole + 1;    // numeric sort key per column

// QTreeWidgetItem that sorts the Size/Depth columns numerically (by the int
// stashed in kSortIntRole) instead of lexically by display text.
class LutRow : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem& other) const override {
        const int col = treeWidget() ? treeWidget()->sortColumn() : 0;
        const QVariant a = data(col, kSortIntRole);
        const QVariant b = other.data(col, kSortIntRole);
        if (a.isValid() && b.isValid()) return a.toInt() < b.toInt();
        return text(col).localeAwareCompare(other.text(col)) < 0;
    }
};
}  // namespace

LUTPanel_Qt::LUTPanel_Qt(QWidget* parent) : QWidget(parent) {
    setObjectName("lut.panel");
    setAccessibleName("LUT browser");
    setAcceptDrops(true);

    table_ = new QTreeWidget(this);
    table_->setObjectName("lut.list");
    table_->setAccessibleName("LUT list");
    table_->setColumnCount(4);
    table_->setHeaderLabels({"Name", "Type", "Size", "Depth"});
    table_->setRootIsDecorated(false);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setAlternatingRowColors(true);
    table_->setSortingEnabled(true);
    // The numeric columns size to their content and Name takes the rest, never under
    // kNameMinW (fitNameColumn). A global 80 px section minimum made Type/Size/Depth
    // 80 px each, which cut the names to a few letters in a 240-360 px dock.
    table_->header()->setMinimumSectionSize(jefe::qt::ui::kControlH + jefe::qt::ui::kGapGroup);
    table_->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    // Fixed, sized from the text in fitNameColumn: the macOS header hint pads every
    // section to about 80 px, which ResizeToContents honoured.
    for (int c = 1; c < 4; ++c) table_->header()->setSectionResizeMode(c, QHeaderView::Fixed);
    table_->header()->setStretchLastSection(false);
    table_->viewport()->installEventFilter(this);
    connect(table_->header(), &QHeaderView::sectionResized, this, [this](int logical, int, int) {
        if (logical != 0) fitNameColumn();
    });
    // Double-click is "apply"; matches the FLTK LUT browser's UX.
    connect(table_, &QTreeWidget::itemDoubleClicked,
            this, [this](QTreeWidgetItem*, int) { applySelected(); });

    auto* applyBtn = new QPushButton(jefe::qticons::check(),
                                     "Apply to active plate", this);
    applyBtn->setObjectName("lut.apply.button");
    applyBtn->setAccessibleName("Apply LUT to active plate");
    applyBtn->setToolTip("Apply the selected LUT to the active plate (or double-click the LUT)");
    applyBtn->setEnabled(false);   // until a row is selected
    applyBtn_ = applyBtn;
    jefe::qt::ui::useWidgetRect(applyBtn);   // shares a flow line with an icon button
    connect(applyBtn, &QPushButton::clicked, this, [this]() { applySelected(); });

    // Icon-only beside the panel's main action (Apply keeps its label). The accessible
    // name stays "Refresh LUT list": UI tests assert it as the AX title.
    auto* refreshBtn = jefe::qticons::makeIconButton(this, jefe::qticons::refresh(),
        "Rescan the LUT folders and rebuild the list", "Refresh LUT list");
    refreshBtn->setObjectName("lut.refresh.button");
    connect(refreshBtn, &QPushButton::clicked, this, &LUTPanel_Qt::refreshList);

    status_ = new QLabel(kDropHint, this);
    status_->setStyleSheet("color: #888;");
    status_->setWordWrap(true);
    status_->setObjectName("lut.status.label");
    status_->setAccessibleName("LUT status");

    auto* rowHost = new QWidget(this);
    auto* row = new FlowLayout_Qt(rowHost, 0, jefe::qt::ui::kGap, jefe::qt::ui::kGapTight);
    row->addWidget(applyBtn);
    row->addWidget(refreshBtn);

    previewToggle_ = new QCheckBox("Preview", this);
    previewToggle_->setChecked(true);
    previewToggle_->setObjectName("lut.preview.toggle");
    previewToggle_->setAccessibleName("Show LUT preview");
    previewToggle_->setToolTip("Show the selected LUT's curve or cube below the list");

    preview_ = new LUTPreview_Qt(this);

    // Browser part (status + list + buttons) in the top of a vertical splitter,
    // the preview pane below, so the divider can give the cube room.
    auto* browser = new QWidget(this);
    auto* browserL = new QVBoxLayout(browser);
    browser_ = browser;
    browserL_ = browserL;
    browserL->setContentsMargins(0, 0, 0, 0);
    browserL->setSpacing(jefe::qt::ui::kGap);
    browserL->addWidget(status_);
    browserL->addWidget(table_, /*stretch*/ 1);
    browserL->addWidget(rowHost);
    browserL->addWidget(previewToggle_);   // toggle sits under the list/buttons

    table_->setMinimumHeight(4 * jefe::qt::ui::kControlH);  // about 4 rows; the dock scrolls below this

    auto* splitter = new QSplitter(Qt::Vertical, this);
    splitter->setObjectName("lut.splitter");
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(8);   // grabbable handle (macOS default is too thin)
    splitter->addWidget(browser);
    splitter->addWidget(preview_);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);   // bias initial space toward the cube
    splitter->setSizes({160, 320});
    // A visible handle so it's clear the panes are draggable.
    splitter->setStyleSheet(
        "QSplitter::handle { background: #3a3a3a; }"
        "QSplitter::handle:hover { background: #555; }");

    splitter_ = splitter;
    preview_->installEventFilter(this);

    // When the dock is shorter than the content needs, the content scrolls instead of overlapping.
    scroll_ = new QScrollArea(this);
    scroll_->setObjectName("lut.scroll");
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setStyleSheet("QScrollArea { background: transparent; }");
    scroll_->viewport()->setAutoFillBackground(false);
    scroll_->setWidget(splitter);

    auto* outer = new QVBoxLayout(this);
    jefe::qt::ui::applyGroupMetrics(outer);
    outer->addWidget(scroll_, /*stretch*/ 1);

    refreshList();

    connect(previewToggle_, &QCheckBox::toggled, this, [this](bool on) {
        preview_->setVisible(on);   // collapses the preview pane in the splitter
        if (on) updatePreview();
    });
    connect(table_, &QTreeWidget::itemSelectionChanged, this, [this]() {
        if (applyBtn_) applyBtn_->setEnabled(selectedGuiIndex() >= 0);
        updatePreview();
    });
    if (applyBtn_) applyBtn_->setEnabled(selectedGuiIndex() >= 0);
    updatePreview();
}

int LUTPanel_Qt::selectedGuiIndex() const {
    const auto items = table_->selectedItems();
    if (items.isEmpty()) return -1;
    return items.first()->data(0, kGuiIndexRole).toInt();
}

// A QSplitter sizes its panes from minimumSize(), which ignores height-for-width, so the wrapped
// button row and status label would be squeezed into overlap. Give the splitter a minimum height
// that is the sum of its panes' minimums at the current width; the scroll area takes over below it.
// Only setMinimumHeight runs here, and only when the value changes.
void LUTPanel_Qt::updateContentMinHeight() {
    if (!scroll_ || !splitter_ || !browser_ || !browserL_ || !preview_) return;
    // Width the splitter gets, less a scrollbar's extent so the answer holds when one appears.
    const int sb = scroll_->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, scroll_);
    const int w = std::max(0, scroll_->viewport()->width() - sb);
    const bool beside = splitter_->orientation() == Qt::Horizontal;
    // Side by side the browser pane gets its splitter share of the width, not all of it.
    const int bw = beside ? (browser_->width() > 0 ? browser_->width() : w / 2) : w;
    const int bh = browserL_->minimumHeightForWidth(bw);
    if (browser_->minimumHeight() != bh) browser_->setMinimumHeight(bh);   // the pane's own floor
    int h = bh;
    if (preview_->isVisibleTo(this)) {
        const int ph = preview_->minimumSizeHint().height();
        h = beside ? std::max(bh, ph) : bh + splitter_->handleWidth() + ph;
    }
    if (splitter_->minimumHeight() != h) splitter_->setMinimumHeight(h);
}

void LUTPanel_Qt::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    // A wide, short dock (bottom) puts the preview beside the list instead of under it,
    // where it had a sliver of the height. Hysteresis: beside past 2.5:1, back under 1.8:1,
    // and never beside under kBesideMinW.
    if (splitter_) {
        const int w = width(), h = std::max(1, height());
        const bool beside = splitter_->orientation() == Qt::Horizontal;
        bool want = beside;
        if (w < kBesideMinW) want = false;
        else if (w * 10 > h * 25) want = true;
        else if (w * 10 < h * 18) want = false;
        if (want != beside) {
            splitter_->setOrientation(want ? Qt::Horizontal : Qt::Vertical);
            if (want) splitter_->setSizes({w * 2 / 5, w * 3 / 5});
            else splitter_->setSizes({h / 3, h * 2 / 3});
            lastContentWidth_ = -1;   // the browser's width changed: recompute the floor
        }
    }
    if (width() != lastContentWidth_) {
        lastContentWidth_ = width();
        updateContentMinHeight();
    }
}

void LUTPanel_Qt::fitNameColumn() {
    if (!table_) return;
    QHeaderView* h = table_->header();
    // Numeric columns: the widest of the header text and the cells, plus the header's
    // 8 px side padding and 4 px of air. Only written when the width changes.
    const QFontMetrics hfm(h->font()), cfm(table_->font());
    int others = 0;
    for (int c = 1; c < h->count(); ++c) {
        int w = hfm.horizontalAdvance(table_->headerItem()->text(c));
        for (int r = 0; r < table_->topLevelItemCount(); ++r)
            w = std::max(w, cfm.horizontalAdvance(table_->topLevelItem(r)->text(c)));
        w += 2 * jefe::qt::ui::kGap + jefe::qt::ui::kGapTight;
        if (h->sectionSize(c) != w) h->resizeSection(c, w);
        others += w;
    }
    const int w = std::max(kNameMinW, table_->viewport()->width() - others);
    if (h->sectionSize(0) != w) h->resizeSection(0, w);
}

bool LUTPanel_Qt::eventFilter(QObject* watched, QEvent* e) {
    // The preview's own minimum height follows its width, so refresh ours when it resizes or toggles.
    if (watched == preview_ && (e->type() == QEvent::Resize || e->type() == QEvent::Show ||
                                e->type() == QEvent::Hide))
        updateContentMinHeight();
    if (table_ && watched == table_->viewport() && e->type() == QEvent::Resize) fitNameColumn();
    return QWidget::eventFilter(watched, e);
}

void LUTPanel_Qt::refreshList() {
    const bool wasSorting = table_->isSortingEnabled();
    table_->setSortingEnabled(false);    // don't re-sort mid-populate
    table_->clear();

    // Row 0 = the implicit "No LUT" slot (gui index 0). No metadata columns.
    auto* none = new LutRow(table_);
    none->setText(0, "(No LUT)");
    none->setData(0, kGuiIndexRole, 0);

    const auto sums = jefe::qt::getLutSummaries();
    for (int i = 0; i < (int)sums.size(); ++i) {
        const auto& s = sums[i];
        auto* it = new LutRow(table_);
        it->setText(0, QString::fromStdString(s.name));
        it->setText(1, s.is3D ? "3D" : "1D");
        it->setText(2, s.is3D ? QString("%1³").arg(s.size)
                              : QString("%1").arg(s.size));
        it->setText(3, s.fromBits == 0 && s.toBits == 0 ? QString("—")
                                                        : QString("%1→%2").arg(s.fromBits).arg(s.toBits));
        it->setData(0, kGuiIndexRole, i + 1);     // gui index (row 0 was none)
        it->setData(1, kSortIntRole, s.is3D ? 1 : 0);
        it->setData(2, kSortIntRole, s.size);
        it->setData(3, kSortIntRole, s.toBits);
    }
    table_->setSortingEnabled(wasSorting);
    fitNameColumn();

    // Pre-select the LUT currently on the active plate so the user sees
    // what's applied. Match by the stored gui index (row order may be sorted).
    const int active = jefe::qt::getLUTOnActivePlate();
    for (int r = 0; r < table_->topLevelItemCount(); ++r) {
        auto* it = table_->topLevelItem(r);
        if (it->data(0, kGuiIndexRole).toInt() == active) {
            table_->setCurrentItem(it);
            break;
        }
    }
    updatePreview();
}

void LUTPanel_Qt::updatePreview() {
    // Null-guarded: refreshList() runs in the ctor before preview_ exists.
    if (!preview_ || !previewToggle_ || !previewToggle_->isChecked()) return;
    preview_->setLut(jefe::qt::getLutPreview(selectedGuiIndex()));
}

void LUTPanel_Qt::applySelected() {
    const int idx = selectedGuiIndex();
    if (idx < 0) return;
    jefe::qt::applyLUTToActivePlate(idx);
    if (status_) {
        const auto items = table_->selectedItems();
        // Row 0 is "(No LUT)": applying it takes the LUT off the plate.
        status_->setText(idx == 0 || items.isEmpty()
            ? QString("LUT removed from the active plate")
            : QString("Applied %1 to the active plate").arg(items.first()->text(0)));
    }
}

void LUTPanel_Qt::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData()->hasUrls()) {
        e->acceptProposedAction();
    } else {
        e->ignore();
    }
}

void LUTPanel_Qt::dropEvent(QDropEvent* e) {
    if (!e->mimeData()->hasUrls()) {
        e->ignore();
        return;
    }
    int loaded = 0, tried = 0;
    for (const QUrl& u : e->mimeData()->urls()) {
        if (!u.isLocalFile()) continue;
        ++tried;
        if (jefe::qt::loadLUTFile(u.toLocalFile().toStdString())) {
            ++loaded;
        }
    }
    if (loaded > 0) {
        refreshList();
        if (status_) {
            const int failed = tried - loaded;
            QString msg = loaded == 1 ? QString("Loaded 1 LUT") : QString("Loaded %1 LUTs").arg(loaded);
            if (failed > 0)
                msg += failed == 1 ? QString("; 1 file was not a LUT this panel reads")
                                   : QString("; %1 files were not LUTs this panel reads").arg(failed);
            status_->setText(msg);
        }
    } else if (status_ && tried > 0) {
        // Say what failed and what does load, instead of leaving the drop unanswered.
        status_->setText(tried == 1 ? QString("That file is not a LUT this panel reads. %1").arg(kDropHint)
                                    : QString("None of those files is a LUT this panel reads. %1").arg(kDropHint));
    }
    e->acceptProposedAction();
}
