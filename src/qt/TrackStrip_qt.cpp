// SPDX-License-Identifier: GPL-2.0-or-later
#include "TrackStrip_qt.h"
#include "qticons.h"
#include "FlowLayout_qt.h"
#include "UiMetrics_qt.h"

#include "PathHighlightLineEdit_qt.h"
#include "SequenceLoadBridge_qt.h"
#include "../UIConstants.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFileDialog>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QResizeEvent>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace {
constexpr int kMaxFrameNumber = 9'999'999;
constexpr int kStripMinW = 520;

// Captions and the estimates are muted (#a0a0a0 on the strip, 6.5:1). The
// error red is the Remote dock's (#e0836c, 5.9:1; the old #d44 was 4.0:1).
constexpr const char* kErrorColor = "#e0836c";

// A caption and its control as one unit, so a pair never splits across wrapped
// rows. The caption is the field's buddy, so screen readers name the field by it.
QWidget* makePair(QWidget* parent, const QString& text, QWidget* field) {
    auto* w = new QWidget(parent);
    w->setProperty("stripRow", true);
    auto* h = new QHBoxLayout(w);
    jefe::qt::ui::applyRowMetrics(h, jefe::qt::ui::kGapTight);
    auto* caption = new QLabel(text, w);
    caption->setProperty("stripCaption", true);
    caption->setBuddy(field);
    h->addWidget(caption);
    h->addWidget(field);
    return w;
}
}

TrackStrip_Qt::TrackStrip_Qt(int trackIdx, QWidget* parent)
    : QWidget(parent), trackIdx_(trackIdx) {
    setObjectName(QString("dialog.loadwindow.strip.%1").arg(trackIdx_));
    const QString track = QString("Track %1").arg(QChar('A' + trackIdx_));
    // Panel-style background + 1px border so stacked strips don't bleed together;
    // the selector pins the rule to the strip, children inherit the theme palette.
    setAttribute(Qt::WA_StyledBackground, true);
    // Wide enough for the file row's four buttons and for the settings row to
    // wrap onto at most two lines.
    setMinimumWidth(kStripMinW);
    setStyleSheet(
        "TrackStrip_Qt { "
        "  background-color: palette(base); "
        "  border: 1px solid palette(mid); "
        "  border-radius: 4px; "
        "} "
        // Row containers stay transparent so the strip reads as one card.
        "QWidget[stripRow=\"true\"] { background: transparent; } "
        "QLabel[stripCaption=\"true\"] { color: #a0a0a0; }");

    auto* outer = new QVBoxLayout(this);
    jefe::qt::ui::applyGroupMetrics(outer);
    // A dense card: four stacked strips must fit the default dialog height.
    outer->setSpacing(jefe::qt::ui::kGapTight);

    // Header: the track name, and on the same line what loading it will cost.
    auto* headerRow = new QHBoxLayout();
    jefe::qt::ui::applyRowMetrics(headerRow);
    header_ = new QLabel(this);
    header_->setObjectName(QString("dialog.loadwindow.strip.%1.header").arg(trackIdx_));
    header_->setText(track);
    QFont hf = header_->font();
    hf.setBold(true);
    header_->setFont(hf);
    header_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    estimates_ = new QLabel(QStringLiteral("–"), this);
    estimates_->setObjectName(QString("dialog.loadwindow.strip.%1.estimates").arg(trackIdx_));
    estimates_->setProperty("stripCaption", true);
    estimates_->setAlignment(Qt::AlignVCenter | Qt::AlignRight);
    // Takes what the header leaves and elides there, so a long line never widens the strip.
    estimates_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    estimates_->setProperty(jefe::qt::ui::kDensityElidedProperty, true);
    estimates_->installEventFilter(this);
    headerRow->addWidget(header_);
    headerRow->addWidget(estimates_, /*stretch=*/1);
    outer->addLayout(headerRow);

    // File row: the path, then the file actions. Browse and Recent pick a file;
    // Reload and Unload act on the one that is set, a group apart.
    auto* row1 = new QHBoxLayout();
    jefe::qt::ui::applyRowMetrics(row1, jefe::qt::ui::kGapTight);
    filename_ = new PathHighlightLineEdit_Qt(this);
    filename_->setObjectName(QString("dialog.loadwindow.strip.%1.filename").arg(trackIdx_));
    filename_->setPlaceholderText("Path to any frame of the sequence");
    filename_->setToolTip("Path to any frame of the sequence. The frame range is found from it.");
    filename_->setAccessibleName(track + " file");
    // Don't let the line edit grow to fit a long path; we elide to keep the strip width stable.
    filename_->setMinimumWidth(80);
    filename_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    filename_->installEventFilter(this);
    // Icon-only: four strips share the dialog, so the path field gets the width.
    browse_ = jefe::qticons::makeIconButton(this, jefe::qticons::folder(),
        "Choose a frame of the sequence for " + track, "Browse…");
    browse_->setObjectName(QString("dialog.loadwindow.strip.%1.browse").arg(trackIdx_));
    recent_ = new QToolButton(this);
    recent_->setObjectName(QString("dialog.loadwindow.strip.%1.recent").arg(trackIdx_));
    recent_->setIcon(jefe::qticons::recent());
    jefe::qt::ui::makeIconButton(recent_);
    recent_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    recent_->setToolTip("Choose a file this track loaded before");
    recent_->setAccessibleName("Recent files");
    recent_->setPopupMode(QToolButton::InstantPopup);
    // Hide the built-in menu-indicator caret — the history-clock icon is the
    // affordance. Same treatment as the FX "Add FX" button.
    recent_->setStyleSheet("QToolButton::menu-indicator { image: none; }");
    auto* recentMenu = new QMenu(this);
    recentMenu->setToolTipsVisible(true);   // entries elide; the tooltip has the full path
    recent_->setMenu(recentMenu);

    reload_ = jefe::qticons::makeIconButton(this, jefe::qticons::refresh(),
        "Read this track's frames from disk again", "Reload");
    reload_->setObjectName(QString("dialog.loadwindow.strip.%1.reload").arg(trackIdx_));
    unload_ = jefe::qticons::makeIconButton(this, jefe::qticons::trash(),
        "Unload this track and clear its fields", "Unload & Clear");
    unload_->setObjectName(QString("dialog.loadwindow.strip.%1.unload").arg(trackIdx_));

    row1->addWidget(filename_, /*stretch=*/1);
    row1->addSpacing(jefe::qt::ui::kGap - jefe::qt::ui::kGapTight);
    row1->addWidget(browse_);
    row1->addWidget(recent_);
    row1->addSpacing(jefe::qt::ui::kGap - jefe::qt::ui::kGapTight);
    row1->addWidget(reload_);
    row1->addWidget(unload_);
    outer->addLayout(row1);

    // Settings row: the range, then how the frames load. Wraps in narrow
    // strips; each caption+field pair stays together.
    auto* row2Host = new QWidget(this);
    row2Host->setProperty("stripRow", true);
    auto* row2 = new FlowLayout_Qt(row2Host, 0, jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapTight);

    from_ = new QSpinBox(this);
    from_->setObjectName(QString("dialog.loadwindow.strip.%1.from").arg(trackIdx_));
    from_->setRange(0, kMaxFrameNumber);
    from_->setToolTip("First frame to load");
    from_->setAccessibleName(track + " first frame");
    to_ = new QSpinBox(this);
    to_->setObjectName(QString("dialog.loadwindow.strip.%1.to").arg(trackIdx_));
    to_->setRange(0, kMaxFrameNumber);
    to_->setToolTip("Last frame to load");
    to_->setAccessibleName(track + " last frame");
    row2->addWidget(makePair(row2Host, "From", from_));
    row2->addWidget(makePair(row2Host, "To", to_));

    scale_ = new QComboBox(this);
    scale_->setObjectName(QString("dialog.loadwindow.strip.%1.scale").arg(trackIdx_));
    scale_->addItem("100%", 100);
    scale_->addItem("50%",  50);
    scale_->addItem("25%",  25);
    scale_->setToolTip("Size to load the frames at. Smaller uses less memory.");
    scale_->setAccessibleName(track + " scale");
    row2->addWidget(makePair(row2Host, "Scale", scale_));

    bitDepth_ = new QComboBox(this);
    bitDepth_->setObjectName(QString("dialog.loadwindow.strip.%1.bitdepth").arg(trackIdx_));
    bitDepth_->addItem("8-bit",   GFC_8BPC);
    bitDepth_->addItem("16-bit",  GFC_16BPC);
    bitDepth_->addItem("16-half", GFC_16HALF);
    bitDepth_->setToolTip("Bit depth the frames are held at: 8-bit, 16-bit integer or 16-bit half float");
    bitDepth_->setAccessibleName(track + " bit depth");
    row2->addWidget(makePair(row2Host, "Depth", bitDepth_));

    channels_ = new QComboBox(this);
    channels_->setObjectName(QString("dialog.loadwindow.strip.%1.channels").arg(trackIdx_));
    channels_->addItem("(default)");
    channels_->setToolTip("EXR layer to load. The file's layers are listed once a frame is read.");
    channels_->setAccessibleName(track + " layer");
    row2->addWidget(makePair(row2Host, "Layer", channels_));

    crop_ = new QCheckBox("Crop", this);
    crop_->setObjectName(QString("dialog.loadwindow.strip.%1.crop").arg(trackIdx_));
    crop_->setAccessibleName(track + " crop");
    // Wrapped so the row positions from the checkbox's styled size: a bare
    // QCheckBox reports its pre-stylesheet hint to the flow layout.
    {
        auto* cropBox = new QWidget(row2Host);
        cropBox->setProperty("stripRow", true);
        auto* ch = new QHBoxLayout(cropBox);
        jefe::qt::ui::applyRowMetrics(ch);
        ch->addWidget(crop_);
        row2->addWidget(cropBox);
    }
    outer->addWidget(row2Host);

    connect(filename_, &PathHighlightLineEdit_Qt::editingFinished,
            this, &TrackStrip_Qt::onFilenameChanged);
    connect(browse_,   &QPushButton::clicked,
            this, &TrackStrip_Qt::onBrowse);
    connect(from_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, &TrackStrip_Qt::onFromChanged);
    connect(to_,   QOverload<int>::of(&QSpinBox::valueChanged),
            this, &TrackStrip_Qt::onToChanged);
    connect(scale_,    QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &TrackStrip_Qt::onScaleChanged);
    connect(bitDepth_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &TrackStrip_Qt::onBitDepthChanged);
    connect(channels_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &TrackStrip_Qt::onChannelChanged);
    connect(crop_,   &QCheckBox::toggled,    this, &TrackStrip_Qt::onCropToggled);
    connect(reload_, &QPushButton::clicked,  this, &TrackStrip_Qt::onReload);
    connect(unload_, &QPushButton::clicked,  this, &TrackStrip_Qt::onUnload);

    rebuildRecentMenu();
}

QSize TrackStrip_Qt::sizeHint() const {
    const int w = std::max(minimumWidth(), QWidget::sizeHint().width());
    return QSize(w, layout()->totalHeightForWidth(w));
}

void TrackStrip_Qt::refreshFromGUI() {
    refreshing_ = true;
    const auto p = jefe::qt::getTrackParams(trackIdx_);
    // The QLineEdit always holds the LITERAL frame filename, never the foo.####.exr pattern:
    // the loader needs a real path, and #### text would round-trip into setTrackFilename and break detection.
    displayPath_ = QString::fromStdString(p.filename);
    filename_->setText(displayPath_);

    // Digit range of the sequence number to highlight: filenameGeneric has '#'
    // where the digits live; the common prefix locates them in the literal name.
    int hStart = -1;
    int hLen   = 0;
    if (!p.filenameGeneric.empty() && !p.filename.empty()) {
        const QString gen = QString::fromStdString(p.filenameGeneric);
        const QString& lit = displayPath_;
        const int gh = gen.indexOf(QChar('#'));
        if (gh >= 0) {
            int ghEnd = gh;
            while (ghEnd < gen.length() && gen[ghEnd] == QChar('#')) ++ghEnd;
            const int width = ghEnd - gh;
            // Only highlight when the prefix matches and the literal has digits
            // at that offset (otherwise we may be mid-edit with a diverged string).
            if (lit.length() >= gh + width && lit.left(gh) == gen.left(gh)) {
                bool allDigits = true;
                for (int i = 0; i < width; ++i) {
                    if (!lit[gh + i].isDigit()) { allDigits = false; break; }
                }
                if (allDigits) { hStart = gh; hLen = width; }
            }
        }
    }
    filenameHighlightStart_  = hStart;
    filenameHighlightLength_ = hLen;
    if (hLen > 0) filename_->setHighlightRange(hStart, hLen);
    else          filename_->clearHighlight();

    applyElidedFilenameText();
    from_->setValue(p.from);
    to_->setValue(p.to);

    {
        int sIdx = scale_->findData(p.scalePct);
        if (sIdx < 0) sIdx = scale_->findData(100);
        scale_->setCurrentIndex(sIdx);
    }
    {
        int bIdx = bitDepth_->findData(p.compression);
        if (bIdx < 0) bIdx = bitDepth_->findData(GFC_16HALF);
        bitDepth_->setCurrentIndex(bIdx);
    }
    channels_->clear();
    if (p.channelOptions.empty()) {
        channels_->addItem("(default)");
    } else {
        for (const auto& name : p.channelOptions) {
            channels_->addItem(QString::fromStdString(name));
        }
        int chIdx = p.channel;
        if (chIdx < 0 || chIdx >= channels_->count()) chIdx = 0;
        channels_->setCurrentIndex(chIdx);
    }
    crop_->setChecked(p.crop);
    refreshDerivedLabels();
    refreshing_ = false;
}

void TrackStrip_Qt::refreshDerivedLabels() {
    // The seq pattern lives in the filename line edit now; the header
    // is just the track tag. markError repaints this red on demand.
    header_->setText(QString("Track %1").arg(QChar('A' + trackIdx_)));
    header_->setStyleSheet("");
    header_->setToolTip(QString());

    // An empty track still reports a 1..1 range, so the path decides whether
    // there is anything to estimate.
    const auto est = jefe::qt::getTrackEstimates(trackIdx_);
    if (est.frames <= 0 || displayPath_.trimmed().isEmpty()) {
        setEstimatesText(QStringLiteral("–"));
        estimates_->setToolTip("No file yet. Choose a frame to see the frame count, memory and load time.");
        return;
    }
    QStringList parts;
    parts << (est.frames == 1 ? QStringLiteral("1 frame")
                              : QStringLiteral("%1 frames").arg(est.frames));
    if (est.bytes > 0) {
        double b = (double)est.bytes;
        const char* unit = "B";
        if (b > 1024) { b /= 1024; unit = "KB"; }
        if (b > 1024) { b /= 1024; unit = "MB"; }
        if (b > 1024) { b /= 1024; unit = "GB"; }
        parts << QStringLiteral("≈%1 %2").arg(b, 0, 'f', b >= 10 ? 0 : 1).arg(QLatin1String(unit));
    }
    if (est.seconds > 0.0f) parts << QStringLiteral("~%1 s").arg(est.seconds, 0, 'f', 1);
    setEstimatesText(parts.join(QStringLiteral(" · ")));
    estimates_->setToolTip(estimatesFull_ +
                           QStringLiteral("\nFrames to load, the memory they will use, and the estimated load time."));
}

void TrackStrip_Qt::setEstimatesText(const QString& text) {
    estimatesFull_ = text;
    estimates_->setToolTip(text);
    applyElidedEstimates();
}

void TrackStrip_Qt::applyElidedEstimates() {
    if (!estimates_) return;
    const int w = std::max(0, estimates_->width());
    const QString shown = estimates_->fontMetrics().elidedText(estimatesFull_, Qt::ElideRight, w);
    if (shown != estimates_->text()) estimates_->setText(shown);
}

void TrackStrip_Qt::markError(const QString& reason) {
    header_->setText(QString("Track %1: %2")
                         .arg(QChar('A' + trackIdx_))
                         .arg(reason));
    header_->setStyleSheet(QString("color: %1;").arg(QLatin1String(kErrorColor)));
    header_->setToolTip("Check the path, or choose a frame with Browse.");
    setEstimatesText(QStringLiteral("–"));
}

void TrackStrip_Qt::setFilenameFromDrop(const QString& path) {
    displayPath_ = path;
    filename_->setText(path);
    onFilenameChanged();
}

void TrackStrip_Qt::onFilenameChanged() {
    if (refreshing_) return;
    // editingFinished fires before the FocusOut elision pass; elided text
    // contains an ellipsis glyph, in which case keep displayPath_.
    const QString typed = filename_->text();
    if (typed.contains(QChar(0x2026))) {
        // Stale elision — ignore and reuse the cached full path.
    } else {
        displayPath_ = typed;
    }
    jefe::qt::setTrackFilename(trackIdx_, displayPath_.toStdString());
    pushRecentPath(displayPath_);
    emit trackEdited(trackIdx_);
}

void TrackStrip_Qt::onBrowse() {
    if (refreshing_) return;
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Choose sequence frame for Track %1").arg(QChar('A' + trackIdx_)),
        QString(),
        tr("Media files (*.exr *.dpx *.png *.jpg *.jpeg *.tif *.tiff *.tga *.bmp *.mov *.mp4 *.mxf);;"
           "Movies (*.mov *.mp4 *.mxf);;"
           "Image files (*.exr *.dpx *.png *.jpg *.jpeg *.tif *.tiff *.tga *.bmp);;"
           "All files (*)"));
    if (path.isEmpty()) return;
    displayPath_ = path;
    filename_->setText(path);
    onFilenameChanged();
}

void TrackStrip_Qt::onFromChanged(int v) {
    if (refreshing_) return;
    if (v >= to_->value()) {
        refreshing_ = true;
        const int clamped = std::max(0, to_->value() - 1);
        from_->setValue(clamped);
        refreshing_ = false;
        return;
    }
    jefe::qt::setTrackFrom(trackIdx_, v);
    emit trackEdited(trackIdx_);
}

void TrackStrip_Qt::onToChanged(int v) {
    if (refreshing_) return;
    if (v <= from_->value()) {
        refreshing_ = true;
        to_->setValue(from_->value() + 1);
        refreshing_ = false;
        return;
    }
    jefe::qt::setTrackTo(trackIdx_, v);
    emit trackEdited(trackIdx_);
}

void TrackStrip_Qt::onScaleChanged(int idx) {
    if (refreshing_) return;
    jefe::qt::setTrackScalePct(trackIdx_, scale_->itemData(idx).toInt());
    emit trackEdited(trackIdx_);
}

void TrackStrip_Qt::onBitDepthChanged(int idx) {
    if (refreshing_) return;
    jefe::qt::setTrackCompression(trackIdx_, bitDepth_->itemData(idx).toInt());
    emit trackEdited(trackIdx_);
}

void TrackStrip_Qt::onChannelChanged(int idx) {
    if (refreshing_) return;
    jefe::qt::setTrackChannel(trackIdx_, idx);
    emit trackEdited(trackIdx_);
}

void TrackStrip_Qt::onCropToggled(bool on) {
    if (refreshing_) return;
    jefe::qt::setTrackCrop(trackIdx_, on);
    emit trackEdited(trackIdx_);
}

void TrackStrip_Qt::onReload() {
    if (refreshing_) return;
    pushRecentPath(filename_->text());
    // Drive the re-decode directly so the Reload button doesn't depend
    // on the dialog routing trackEdited through reloadTrackPreview.
    jefe::qt::reloadTrackPreview(trackIdx_);
    emit trackEdited(trackIdx_);
}

void TrackStrip_Qt::onUnload() {
    jefe::qt::unloadAndClearTrack(trackIdx_);
    refreshFromGUI();
    emit trackEdited(trackIdx_);
}

void TrackStrip_Qt::onRecentSelected(const QString& path) {
    displayPath_ = path;
    filename_->setText(path);
    onFilenameChanged();
}

void TrackStrip_Qt::pushRecentPath(const QString& path) {
    if (path.isEmpty()) return;
    QStringList recents = loadRecentPaths();
    recents.removeAll(path);
    recents.prepend(path);
    while (recents.size() > 10) recents.removeLast();
    QSettings s;
    s.setValue(QString("loadwindow/recent/%1").arg(trackIdx_), recents);
    rebuildRecentMenu();
}

QStringList TrackStrip_Qt::loadRecentPaths() const {
    QSettings s;
    return s.value(QString("loadwindow/recent/%1").arg(trackIdx_)).toStringList();
}

bool TrackStrip_Qt::eventFilter(QObject* o, QEvent* e) {
    if (o == estimates_ && e->type() == QEvent::Resize) applyElidedEstimates();
    if (o == filename_) {
        if (e->type() == QEvent::FocusIn) {
            // Restore the full path and re-apply the cached digit-range highlight
            // (applyElidedFilenameText clears it: elided columns don't align with literal-text indices).
            QSignalBlocker b(filename_);
            filename_->setText(displayPath_);
            if (filenameHighlightLength_ > 0) {
                filename_->setHighlightRange(filenameHighlightStart_,
                                             filenameHighlightLength_);
            }
        } else if (e->type() == QEvent::FocusOut) {
            applyElidedFilenameText();
        }
    }
    return QWidget::eventFilter(o, e);
}

void TrackStrip_Qt::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    applyElidedFilenameText();
}

void TrackStrip_Qt::applyElidedFilenameText() {
    if (!filename_) return;
    if (filename_->hasFocus()) return;
    QFontMetrics fm(filename_->font());
    const int avail = std::max(40, filename_->width() - 20);
    const QString elided = fm.elidedText(displayPath_, Qt::ElideMiddle, avail);
    QSignalBlocker b(filename_);
    filename_->setText(elided);
    filename_->setCursorPosition(0);
    // Keep the cached digit-range: PathHighlightLineEdit skips painting while it
    // exceeds the (elided) text length, and FocusIn restores the literal text.
}

void TrackStrip_Qt::rebuildRecentMenu() {
    auto* menu = recent_->menu();
    menu->clear();
    const QStringList recents = loadRecentPaths();
    if (recents.isEmpty()) {
        menu->addAction("No recent files")->setEnabled(false);
        return;
    }
    // Long paths elide in the middle, so the frame name stays readable; the
    // tooltip carries the full path.
    const QFontMetrics fm(menu->font());
    const int maxW = fm.averageCharWidth() * 72;
    for (const QString& path : recents) {
        QAction* a = menu->addAction(fm.elidedText(path, Qt::ElideMiddle, maxW));
        a->setToolTip(path);
        connect(a, &QAction::triggered, this, [this, path]() {
            onRecentSelected(path);
        });
    }
}
