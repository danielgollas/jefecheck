// SPDX-License-Identifier: GPL-2.0-or-later
#include "PreferencesWindow_qt.h"
#include "qticons.h"

#include "../gfcStructures.h"
#include "../gfcTextRenderer.h"
#include "../UIConstants.h"
#include "qt_prefs_persist.h"
#include "ShortcutsPage_qt.h"

#include <QCheckBox>
#include <QTimer>
#include <QColorDialog>

#include <algorithm>
#include <functional>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGuiApplication>
#include <QScreen>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QProcessEnvironment>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QString>
#include <QVBoxLayout>
#include "UiMetrics_qt.h"
#include <QWidget>

extern gfcSettings sett;

void PreferencesWindow_Qt::onDone() {
    writeTextPrefs();                // Text/* (deferred persistence — see header)
    jefe::qt::writePreferences();    // everything else, shortcut preset and overrides included
    accept();
}

void PreferencesWindow_Qt::reject() {
    sett = *sett_backup_;            // revert live mutations
    jefe::shortcuts::Registry::instance().restore(*shortcuts_backup_);
    jefe::qt::applyTextPrefs();      // revert live text-renderer edits (Text/* QSettings are
                                     // untouched; this reapplies the pre-dialog state)
    emit viewportRepaintRequested(); // paint the reverted state before closing
    QDialog::reject();
}

QSize PreferencesWindow_Qt::initialSize(const QSize& available, int contentHeight) {
    // 940 wide: room for the Shortcuts page's keyboard map above its list.
    const QSize preferred(940, std::max(660, contentHeight));
    if (!available.isValid() || available.isEmpty()) return preferred;
    // 40 x 60 spare for the window frame and title bar.
    return preferred.boundedTo(available - QSize(40, 60)).expandedTo(QSize(320, 240));
}

PreferencesWindow_Qt::PreferencesWindow_Qt(QWidget* parent) : QDialog(parent) {
    setWindowTitle("Preferences");
    setObjectName("preferences.dialog");
    // The section list reads as navigation beside the page panel: no box of its own,
    // rows padded to the 24 px control rhythm. Form headings come from the theme
    // (QLabel[formSection]).
    setStyleSheet(R"(
        QListWidget[prefsSidebar="true"] { background: transparent; border: none; }
        QListWidget[prefsSidebar="true"]::item { padding: 4px 8px; border-radius: 4px; }
        QListWidget[prefsSidebar="true"]::item:hover:!selected { background: #262626; }
        QListWidget[prefsSidebar="true"]::item:selected { background: #2e2620; color: #e8b884; }
    )");
    setAccessibleName("Preferences");
    setModal(true);

    // Snapshot the live settings on open so Cancel can restore them verbatim
    // — pages below mutate `sett` directly as the user edits.
    sett_backup_ = std::make_unique<gfcSettings>(sett);
    shortcuts_backup_ = std::make_unique<jefe::shortcuts::Registry::Snapshot>(
        jefe::shortcuts::Registry::instance().snapshot());

    sidebar_ = new QListWidget(this);
    sidebar_->setFixedWidth(140);
    sidebar_->setObjectName("preferences.sidebar");
    sidebar_->setProperty("prefsSidebar", true);
    sidebar_->setAccessibleName("Preferences sections");
    sidebar_->setToolTip(QStringLiteral("Preferences sections"));
    pages_ = new QStackedWidget(this);
    pages_->setObjectName("preferences.pages");

    // The stacked widget only changes pages when the sidebar selection
    // does — Qt gives us currentRowChanged for free.
    connect(sidebar_, &QListWidget::currentRowChanged,
            pages_, &QStackedWidget::setCurrentIndex);

    // Sidebar order mirrors page-build order below. Playback & Engine controls
    // are folded into the General page (no separate section).
    buildGeneralPage();
    buildTextPage();
    buildFormatsPage();
    buildSearchPathsPage();
    buildRemotePage();
    addPage(tr("Shortcuts"), new ShortcutsPage_Qt(this));  // objectName prefs.shortcuts.page

    sidebar_->setCurrentRow(0);

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    buttons->setObjectName("preferences.buttons");
    buttons->button(QDialogButtonBox::Save)->setText("Done");
    buttons->button(QDialogButtonBox::Save)->setObjectName("preferences.done.button");
    buttons->button(QDialogButtonBox::Cancel)->setObjectName("preferences.cancel.button");
    connect(buttons, &QDialogButtonBox::accepted, this, &PreferencesWindow_Qt::onDone);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    // Live preview: repaint the viewport at ~30 Hz while this modal dialog is open
    // (a modal exec() still processes the parent's paint events).
    liveTimer_ = new QTimer(this);
    liveTimer_->setInterval(33);
    connect(liveTimer_, &QTimer::timeout, this,
            [this]() { emit viewportRepaintRequested(); });
    liveTimer_->start();

    auto* split = new QHBoxLayout();
    split->setContentsMargins(0, 0, 0, 0);
    split->setSpacing(jefe::qt::ui::kGap);
    split->addWidget(sidebar_);
    split->addWidget(pages_, /*stretch*/ 1);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup);
    outer->setSpacing(jefe::qt::ui::kGapGroup);
    outer->addLayout(split, /*stretch*/ 1);
    outer->addWidget(buttons);

    // Open tall enough that the longest page needs no scrolling, but never larger than
    // the screen: each page scrolls (addPage) when the window is shorter than it.
    int tallest = 0;
    for (QScrollArea* s : pageScrolls_)
        if (s->widget()) tallest = std::max(tallest, s->widget()->sizeHint().height());
    const int chrome = 2 * jefe::qt::ui::kGapGroup + jefe::qt::ui::kGapGroup +
                       buttons->sizeHint().height() + 2;
    // The parent's screen (this dialog has no window yet), else the primary one.
    QScreen* scr = parent ? parent->screen() : screen();
    if (!scr) scr = QGuiApplication::primaryScreen();
    const QSize size = initialSize(scr ? scr->availableGeometry().size() : QSize(), tallest + chrome);
    setMinimumHeight(std::min(360, size.height()));
    resize(size);
}

// Out-of-line so the unique_ptr<gfcSettings> destructor sees the complete
// type from gfcStructures.h (the header only forward-declares it).
PreferencesWindow_Qt::~PreferencesWindow_Qt() = default;

bool PreferencesWindow_Qt::showSection(const QString& pageObjectName) {
    // By the page's objectName, not the sidebar text (which is translated).
    // Each page sits in a scroll area, so match the page inside it too.
    for (int i = 0; i < pages_->count(); ++i) {
        QWidget* w = pages_->widget(i);
        const auto* scroll = qobject_cast<QScrollArea*>(w);
        if (w->objectName() == pageObjectName || (scroll && scroll->widget() && scroll->widget()->objectName() == pageObjectName))
            return showSection(i);
    }
    return false;
}

bool PreferencesWindow_Qt::showSection(int index) {
    if (index < 0 || index >= sidebar_->count()) return false;
    sidebar_->setCurrentRow(index);
    return true;
}

void PreferencesWindow_Qt::addPage(const QString& title, QWidget* page) {
    sidebar_->addItem(title);
    // A page scrolls vertically when the window is shorter than its form (a small
    // screen, or a large UI scale); at its default size nothing scrolls.
    auto* scroll = new QScrollArea(pages_);
    scroll->setObjectName(QStringLiteral("preferences.page.%1").arg(title.toLower().remove(' ')));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(page);
    // No horizontal scrolling, so never narrower than the form itself.
    scroll->setMinimumWidth(page->minimumSizeHint().width() +
                            scroll->verticalScrollBar()->sizeHint().width());
    pageScrolls_.push_back(scroll);
    pages_->addWidget(scroll);
}

namespace {
// The viewport background is a full RGB color (sett.bgColorR/G/B). bgColor is
// kept as its luminance for legacy readers.
QColor bgColorToQ() {
    return QColor::fromRgbF(std::clamp(sett.bgColorR, 0.0f, 1.0f),
                            std::clamp(sett.bgColorG, 0.0f, 1.0f),
                            std::clamp(sett.bgColorB, 0.0f, 1.0f));
}
void qToBgColor(const QColor& c) {
    sett.bgColorR = float(c.redF());
    sett.bgColorG = float(c.greenF());
    sett.bgColorB = float(c.blueF());
    sett.bgColor  = (sett.bgColorR + sett.bgColorG + sett.bgColorB) / 3.0f;
}

// Style a small button as a pure color swatch (no text) showing `c`. The border is
// #6a6a6a (3:1 on the page) so a swatch close to the page colour still reads as a
// control; the hex value goes in the accessible description.
void styleSwatch(QPushButton* btn, const QColor& c) {
    btn->setText(QString());
    btn->setStyleSheet(QString("QPushButton { background:%1; border:1px solid #6a6a6a; border-radius:4px; }"
                               "QPushButton:hover, QPushButton:focus { border-color:#a8631f; }"
                               "QPushButton:disabled { border-color:#333333; }")
                           .arg(c.name()));
    btn->setAccessibleDescription(c.name(c.alpha() < 255 ? QColor::HexArgb : QColor::HexRgb));
}

// A heading that starts a group of rows in a form (style: QLabel[formSection] in the theme).
QLabel* sectionHeader(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setProperty("formSection", true);
    l->setIndent(0);   // the theme's margin would otherwise give it a frame indent off the label column
    return l;
}

// Every value field on a page shares one minimum width, so their right edges line
// up in the field column instead of following each field's own range.
void alignFieldWidth(QWidget* field) { field->setMinimumWidth(112); }

// Runs a color dialog that applies each intermediate color live (via
// `apply`); reverts to `start` if cancelled. Returns the accepted color.
QColor liveColorDialog(QWidget* parent, const QColor& start, const QString& title,
                       bool withAlpha, const std::function<void(const QColor&)>& apply) {
    QColorDialog dlg(start, parent);
    dlg.setWindowTitle(title);
    dlg.setOption(QColorDialog::ShowAlphaChannel, withAlpha);
    QObject::connect(&dlg, &QColorDialog::currentColorChanged, parent,
                     [&apply](const QColor& c) { if (c.isValid()) apply(c); });
    if (dlg.exec() == QDialog::Accepted && dlg.selectedColor().isValid()) {
        apply(dlg.selectedColor());
        return dlg.selectedColor();
    }
    apply(start);
    return start;
}

// Uniform look for every Preferences page's form: left-aligned labels, compact
// top-left layout, consistent margins/spacing.
void configureForm(QFormLayout* form) {
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setContentsMargins(jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup);
    form->setHorizontalSpacing(jefe::qt::ui::kGapGroup);
    form->setVerticalSpacing(jefe::qt::ui::kGap);
    form->setRowWrapPolicy(QFormLayout::DontWrapRows);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
}
}  // namespace

void PreferencesWindow_Qt::buildGeneralPage() {
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);
    configureForm(form);

    // Background color — a pure color swatch that opens a live RGB picker
    // (the viewport repaint timer previews each intermediate color).
    auto* bgBtn = new QPushButton(page);
    bgBtn->setFixedSize(60, jefe::qt::ui::kControlH);
    bgBtn->setObjectName("preferences.general.bgcolor.button");
    bgBtn->setToolTip(QStringLiteral("The viewport background color, shown behind and around image plates. Opens a color picker with live preview."));
    bgBtn->setAccessibleName("Background color");
    auto applyBg = [bgBtn]() { styleSwatch(bgBtn, bgColorToQ()); };
    applyBg();
    connect(bgBtn, &QPushButton::clicked, page, [page, applyBg]() {
        liveColorDialog(page, bgColorToQ(), "Background color", /*withAlpha*/ false,
                        [applyBg](const QColor& c) { qToBgColor(c); applyBg(); });
    });

    auto* checker = new QCheckBox("Checkerboard background", page);
    checker->setChecked(sett.bgCheckerboard != 0);
    checker->setObjectName("preferences.general.checkerboard.check");
    checker->setToolTip(QStringLiteral("Draw a two-tone checkerboard, based on the background color, instead of a flat fill. Useful for judging image edges and alpha."));
    checker->setAccessibleName("Checkerboard background");
    connect(checker, &QCheckBox::toggled, page, [](bool on){ sett.bgCheckerboard = on ? 1 : 0; });

    auto* browseRow = new QWidget(page);
    auto* browseLay = new QHBoxLayout(browseRow);
    browseLay->setContentsMargins(0, 0, 0, 0);
    browseLay->setSpacing(jefe::qt::ui::kGap);
    auto* browsePath = new QLineEdit(QString::fromStdString(sett.defaultBrowsePath), browseRow);
    browsePath->setObjectName("preferences.general.browsepath.edit");
    browsePath->setToolTip(QStringLiteral("The folder file dialogs open in when there is no more recent location."));
    browsePath->setAccessibleName("Default folder");
    browsePath->setMinimumWidth(280);
    connect(browsePath, &QLineEdit::editingFinished, page, [browsePath]() {
        sett.defaultBrowsePath = browsePath->text().toStdString();
    });
    auto* browseBtn = new QPushButton(jefe::qticons::folder(), "Browse…", browseRow);
    browseBtn->setObjectName("preferences.general.browsepath.button");
    jefe::qt::ui::useWidgetRect(browseBtn);   // centred with the path field
    browseBtn->setToolTip(QStringLiteral("Choose the folder file dialogs open in."));
    browseBtn->setAccessibleName("Choose default folder");
    connect(browseBtn, &QPushButton::clicked, page, [browsePath]() {
        const QString start = browsePath->text().isEmpty()
            ? QString::fromStdString(sett.defaultBrowsePath) : browsePath->text();
        const QString dir = QFileDialog::getExistingDirectory(
            browsePath->window(), "Default folder", start);
        if (!dir.isEmpty()) {
            browsePath->setText(dir);
            sett.defaultBrowsePath = dir.toStdString();
        }
    });
    browseLay->addWidget(browsePath, /*stretch*/ 1);
    browseLay->addWidget(browseBtn);

    auto* fullscreen = new QCheckBox("Start in fullscreen", page);
    fullscreen->setChecked(sett.startFullscreen != 0);
    fullscreen->setObjectName("preferences.general.fullscreen.check");
    fullscreen->setToolTip(QStringLiteral("Open the main window in fullscreen when JefeCheck starts."));
    fullscreen->setAccessibleName("Start in fullscreen");
    connect(fullscreen, &QCheckBox::toggled, page,
            [](bool on) { sett.startFullscreen = on ? 1 : 0; });

    auto* showLoad = new QCheckBox("Open the Load Sequence Manager at startup", page);
    showLoad->setChecked(sett.openLoadWindowAtStartup != 0);
    showLoad->setObjectName("preferences.general.openloadatstart.check");
    showLoad->setToolTip(QStringLiteral("Open the Load Sequence Manager when JefeCheck starts."));
    showLoad->setAccessibleName("Open the Load Sequence Manager at startup");
    connect(showLoad, &QCheckBox::toggled, page,
            [](bool on) { sett.openLoadWindowAtStartup = on ? 1 : 0; });

    auto* recovery = new QCheckBox("Keep a crash-recovery session", page);
    recovery->setChecked(sett.enableCrashRecoverySession != 0);
    recovery->setObjectName("preferences.general.recovery.check");
    recovery->setToolTip(QStringLiteral("Save a snapshot of the current session as you work, so it can be restored after an unexpected exit."));
    recovery->setAccessibleName("Keep a crash-recovery session");
    connect(recovery, &QCheckBox::toggled, page,
            [](bool on) { sett.enableCrashRecoverySession = on ? 1 : 0; });

    // On launch: what to do with the previous session. Persisted under
    // Session/startupBehavior; the MainWindow constructor seeds sett from it.
    auto* startup = new QComboBox(page);
    alignFieldWidth(startup);
    startup->addItem("Start empty");          // 0
    startup->addItem("Reopen last session");  // 1
    startup->addItem("Ask");                  // 2
    startup->setObjectName("preferences.general.startup.combo");
    startup->setToolTip(QStringLiteral("What to do with the previous session on launch: start empty, reopen the last session, or ask each time."));
    startup->setAccessibleName("On launch session behavior");
    startup->setCurrentIndex(sett.startupSessionBehavior);
    connect(startup, QOverload<int>::of(&QComboBox::currentIndexChanged),
            page, [](int idx) {
        sett.startupSessionBehavior = idx;
    });

    auto* aspect = new QDoubleSpinBox(page);
    alignFieldWidth(aspect);
    aspect->setRange(0.0, 1.0);
    aspect->setSingleStep(0.05);
    aspect->setValue(sett.aspectBarsOpacity);
    aspect->setObjectName("preferences.general.aspectopacity.spin");
    aspect->setToolTip(QStringLiteral("Opacity of the letterbox and pillarbox bars drawn over the image: 0 is invisible, 1 is solid."));
    aspect->setAccessibleName("Aspect-bar opacity");
    connect(aspect, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            page, [](double v) { sett.aspectBarsOpacity = float(v); });

    auto* thumbs = new QCheckBox("Show timeline thumbnails", page);
    thumbs->setChecked(sett.showThumbnails);
    thumbs->setObjectName("preferences.general.thumbnails.check");
    thumbs->setToolTip(QStringLiteral("Show filmstrip thumbnails in the timeline."));
    thumbs->setAccessibleName("Show timeline thumbnails");
    connect(thumbs, &QCheckBox::toggled, page, [](bool on){ sett.showThumbnails = on; });

    auto* fbSize = new QSpinBox(page);
    alignFieldWidth(fbSize);
    fbSize->setRange(6, 72);
    fbSize->setValue(sett.feedbackMessageSize);
    fbSize->setObjectName("preferences.general.feedbacksize.spin");
    fbSize->setToolTip(QStringLiteral("Text size, in pixels, of the messages shown over the viewport (load and playback notices)."));
    fbSize->setAccessibleName("Message size");
    connect(fbSize, QOverload<int>::of(&QSpinBox::valueChanged), page,
            [](int v){ sett.feedbackMessageSize = v; });

    auto* fbFade = new QDoubleSpinBox(page);
    alignFieldWidth(fbFade);
    fbFade->setRange(0.0, 30.0);
    fbFade->setSingleStep(0.5);
    fbFade->setValue(sett.feedbackMessageFadeDelay);
    fbFade->setObjectName("preferences.general.feedbackfade.spin");
    fbFade->setToolTip(QStringLiteral("How long messages over the viewport stay before they fade, in seconds."));
    fbFade->setAccessibleName("Message fade delay");
    connect(fbFade, QOverload<double>::of(&QDoubleSpinBox::valueChanged), page,
            [](double v){ sett.feedbackMessageFadeDelay = float(v); });

    // ---- Playback & Engine (folded into General) -----------------------------
    // renderingEngine, vsync, numOfPartitions and forcePBO are inert or gate an unfinished PBO path; not exposed (1 / 0).

    auto* memLimit = new QSpinBox(page);
    alignFieldWidth(memLimit);
    memLimit->setRange(50, 100);
    memLimit->setSuffix(" %");
    memLimit->setValue(sett.memoryLimitPercent);
    memLimit->setObjectName("preferences.engine.memorylimit.spin");
    memLimit->setAccessibleName("Memory limit (% of RAM)");
    const QString memTip = "Frames load while the whole machine's memory use stays under this share of RAM; above it, a frame is unloaded for each one that loads.";
    memLimit->setToolTip(memTip);
    connect(memLimit, QOverload<int>::of(&QSpinBox::valueChanged),
            page, [](int v) { sett.memoryLimitPercent = v; });
    auto* memLimitLabel = new QLabel("Memory limit (% of RAM)", page);
    memLimitLabel->setToolTip(memTip);

    auto* lagCombo = new QComboBox(page);
    alignFieldWidth(lagCombo);
    lagCombo->setObjectName("preferences.engine.lagpolicy.combo");
    lagCombo->setAccessibleName("When loading can't keep up");
    lagCombo->addItem("Automatic", 0);
    lagCombo->setItemData(0, "Keep time when a track has sound, show every frame when none has.", Qt::ToolTipRole);
    lagCombo->addItem("Keep time (skip frames)", 1);
    lagCombo->addItem("Show every frame (slow down)", 2);
    lagCombo->setCurrentIndex(std::clamp(sett.lagPolicy, 0, 2));
    connect(lagCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            page, [lagCombo](int i) { sett.lagPolicy = lagCombo->itemData(i).toInt(); });

    auto* oiioThreads = new QSpinBox(page);
    alignFieldWidth(oiioThreads);
    oiioThreads->setRange(0, 64);
    oiioThreads->setValue(sett.oiioThreads);
    oiioThreads->setSpecialValueText("auto");   // 0 shows as "auto"
    oiioThreads->setObjectName("preferences.engine.oiiothreads.spin");
    oiioThreads->setAccessibleName("OIIO decode threads");
    const QString oiioTip =
        "Size of OpenImageIO's internal worker-thread pool (0 = auto / all cores), "
        "used for image resize and some decoders (e.g. EXR decompression).\n\n"
        "This is separate from, and stacks on top of, JefeCheck's per-track loader "
        "threads (one per active track). A high value speeds up loading a single "
        "sequence, but can oversubscribe the CPU when several tracks load at once. "
        "If you routinely load many tracks together, try a low value (1–2); for a "
        "single heavy sequence, leave it on auto.";
    oiioThreads->setToolTip(oiioTip);
    connect(oiioThreads, QOverload<int>::of(&QSpinBox::valueChanged),
            page, [](int v) { sett.oiioThreads = v; });
    auto* oiioThreadsLabel = new QLabel("OIIO decode threads", page);
    oiioThreadsLabel->setToolTip(oiioTip);

    auto* hwCombo = new QComboBox(page);
    alignFieldWidth(hwCombo);
    hwCombo->setObjectName("preferences.engine.hardwaredecoding.combo");
    hwCombo->setAccessibleName("Hardware decoding");
    hwCombo->addItem("Auto", true);
    hwCombo->addItem("Off", false);
    hwCombo->setCurrentIndex(sett.hardwareDecoding ? 0 : 1);
    const QString hwTip =
        "Movies: Auto decodes on the graphics hardware when it can decode the file (VideoToolbox on macOS, "
        "D3D11VA on Windows, VAAPI or NVDEC on Linux) and in software otherwise, or if the hardware fails. "
        "Files with alpha always decode in software. Off always decodes in software.\n\n"
        "Applies to movies loaded after Done.";
    hwCombo->setToolTip(hwTip);
    connect(hwCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            page, [hwCombo](int i) { sett.hardwareDecoding = hwCombo->itemData(i).toBool(); });
    auto* hwLabel = new QLabel("Hardware decoding", page);
    hwLabel->setToolTip(hwTip);

    // Default decode filter — shared by all tracks via the OIIO loader's
    // Filter2D resize path. In-memory only; persisted centrally on Done.
    auto* filterCombo = new QComboBox(page);
    alignFieldWidth(filterCombo);
    filterCombo->setObjectName("preferences.engine.decodefilter.combo");
    filterCombo->setToolTip(QStringLiteral("Resampling filter used when a sequence is loaded at a reduced decode scale. nearest = fastest and blockiest; lanczos3 = sharpest and slowest."));
    filterCombo->setAccessibleName("Default decode filter");
    filterCombo->addItem("nearest",   FILTERBOX_ID);
    filterCombo->addItem("triangle",  FILTERTRIANGLE_ID);
    filterCombo->addItem("mitchell",  FILTERMITCHELL_ID);
    filterCombo->addItem("lanczos3",  FILTERLANCZOS_ID);
    int fidx = filterCombo->findData(sett.defaultDecodeFilter);
    if (fidx < 0) fidx = filterCombo->findData(FILTERLANCZOS_ID);
    filterCombo->setCurrentIndex(fidx);
    connect(filterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [filterCombo](int i) {
        sett.defaultDecodeFilter = filterCombo->itemData(i).toInt();
    });

    // Default bit depth for new loads (Quick Load / drag-drop). Existing plates
    // keep their depth until reloaded. In-memory only; persisted on Done.
    auto* depthCombo = new QComboBox(page);
    alignFieldWidth(depthCombo);
    depthCombo->setObjectName("preferences.engine.bitdepth.combo");
    depthCombo->setToolTip(QStringLiteral("Texture bit depth for newly loaded sequences (drag-drop / Quick Load). Higher depth keeps more tonal precision but uses more memory. Existing plates keep their depth until reloaded."));
    depthCombo->setAccessibleName("Default bit depth for new loads");
    depthCombo->addItem("8",        GFC_8BPC);
    depthCombo->addItem("16",       GFC_16BPC);
    depthCombo->addItem("16-half",  GFC_16HALF);
    depthCombo->addItem("32-float", GFC_4BPC);
    int didx = depthCombo->findData(sett.defaultTextureFormat);
    if (didx < 0) didx = depthCombo->findData(GFC_16HALF);
    depthCombo->setCurrentIndex(didx);
    connect(depthCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [depthCombo](int i) {
        sett.defaultTextureFormat = depthCombo->itemData(i).toInt();
    });

    // Rows in four groups: the viewport, on-screen messages and the timeline,
    // what happens at startup, then playback and decoding.
    form->addRow(sectionHeader("Viewport", page));
    form->addRow("Background color", bgBtn);
    form->addRow(checker);
    form->addRow("Aspect-bar opacity", aspect);

    form->addRow(sectionHeader("Interface", page));
    form->addRow("Default folder", browseRow);
    form->addRow(thumbs);
    form->addRow("Message size", fbSize);
    form->addRow("Message fade delay (s)", fbFade);

    form->addRow(sectionHeader("Startup", page));
    form->addRow("On launch", startup);
    form->addRow(fullscreen);
    form->addRow(showLoad);
    form->addRow(recovery);

    form->addRow(sectionHeader("Playback & Engine", page));
    form->addRow(memLimitLabel, memLimit);
    form->addRow("When loading can't keep up", lagCombo);
    form->addRow(oiioThreadsLabel, oiioThreads);
    form->addRow(hwLabel, hwCombo);
    form->addRow("Default decode filter", filterCombo);
    form->addRow("Default bit depth", depthCombo);

    addPage("General", page);
}

namespace {
QColor floatsToQColor(float r, float g, float b, float a) {
    const auto c01 = [](float v) { return std::clamp(v, 0.0f, 1.0f); };
    return QColor::fromRgbF(c01(r), c01(g), c01(b), c01(a));
}
}  // namespace

// Text page binds to the GfcTextRenderer singleton, not `sett`: QSettings ("Text/*")
// is written on Done and reapplied on Cancel (applyTextPrefs()). See developer_notes.md §27.
void PreferencesWindow_Qt::buildTextPage() {
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);
    configureForm(form);

    // Seed every control from persisted Text/* QSettings, falling back to the
    // shared GfcTextDefaults so a first run matches the renderer's live state.
    using namespace GfcTextDefaults;
    QSettings s;
    const float initSize          = s.value("Text/size", kLabelSize).toFloat();
    textColor_ = floatsToQColor(s.value("Text/colorR", kColorR).toFloat(),
                                 s.value("Text/colorG", kColorG).toFloat(),
                                 s.value("Text/colorB", kColorB).toFloat(),
                                 1.0f);   // text label color has no alpha
    const int initHintMode        = s.value("Text/hintMode", kHintMode).toInt();
    const bool initFilterNearest  = s.value("Text/filterNearest", kFilterNearest).toBool();
    const float initGamma         = s.value("Text/gamma", kGamma).toFloat();
    const bool initShadowEnabled  = s.value("Text/shadowEnabled", kShadowEnabled).toBool();
    const float initShadowOffX    = s.value("Text/shadowOffX", kShadowOffX).toFloat();
    const float initShadowOffY    = s.value("Text/shadowOffY", kShadowOffY).toFloat();
    const float initShadowBlur    = s.value("Text/shadowBlur", kShadowBlur).toFloat();
    textShadowColor_ = floatsToQColor(s.value("Text/shadowColorR", kShadowColorR).toFloat(),
                                       s.value("Text/shadowColorG", kShadowColorG).toFloat(),
                                       s.value("Text/shadowColorB", kShadowColorB).toFloat(),
                                       s.value("Text/shadowColorA", kShadowColorA).toFloat());

    // Size.
    textSizeSpin_ = new QSpinBox(page);
    alignFieldWidth(textSizeSpin_);
    textSizeSpin_->setRange(6, 72);
    textSizeSpin_->setValue(qRound(initSize));
    textSizeSpin_->setObjectName("preferences.text.size.spin");
    textSizeSpin_->setToolTip(QStringLiteral("Text size, in pixels, of the label drawn on each plate (file name and frame info)."));
    textSizeSpin_->setAccessibleName("Text size");
    connect(textSizeSpin_, QOverload<int>::of(&QSpinBox::valueChanged), page,
            [](int v) { textRenderer().setLabelSize(float(v)); });
    form->addRow(sectionHeader("Plate label", page));
    form->addRow("Size", textSizeSpin_);

    // Color.
    textColorBtn_ = new QPushButton(page);
    textColorBtn_->setFixedSize(60, jefe::qt::ui::kControlH);
    textColorBtn_->setObjectName("preferences.text.color.button");
    textColorBtn_->setToolTip(QStringLiteral("Color of the on-plate label text. Live preview."));
    textColorBtn_->setAccessibleName("Text color");
    auto applyTextColorSwatch = [this]() { styleSwatch(textColorBtn_, textColor_); };
    applyTextColorSwatch();
    connect(textColorBtn_, &QPushButton::clicked, page, [this, page, applyTextColorSwatch]() {
        textColor_ = liveColorDialog(page, textColor_, "Text color", /*withAlpha*/ false,
            [this, applyTextColorSwatch](const QColor& c) {
                textColor_ = c;
                textRenderer().setLabelColor(float(c.redF()), float(c.greenF()), float(c.blueF()));
                applyTextColorSwatch();
            });
    });
    form->addRow("Color", textColorBtn_);

    // Hint mode.
    textHintCombo_ = new QComboBox(page);
    alignFieldWidth(textHintCombo_);
    textHintCombo_->addItem("Light",          int(GfcTextRenderer::HINT_LIGHT));
    textHintCombo_->addItem("Normal",         int(GfcTextRenderer::HINT_NORMAL));
    textHintCombo_->addItem("Force autohint", int(GfcTextRenderer::HINT_AUTO));
    textHintCombo_->setObjectName("preferences.text.hint.combo");
    textHintCombo_->setToolTip(QStringLiteral("FreeType hinting. Light is smoothest (best for diagonals), Normal gives crisper stems, Force autohint uses FreeType's own hinter."));
    textHintCombo_->setAccessibleName("Text hinting");
    {
        int idx = textHintCombo_->findData(initHintMode);
        if (idx < 0) idx = textHintCombo_->findData(int(GfcTextRenderer::HINT_LIGHT));
        textHintCombo_->setCurrentIndex(idx);
    }
    connect(textHintCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            page, [this](int i) {
        textRenderer().setHintMode(
            static_cast<GfcTextRenderer::HintMode>(textHintCombo_->itemData(i).toInt()));
    });
    form->addRow("Hinting", textHintCombo_);

    // Filter — atlas texture sampling. true=GL_NEAREST (pixel-exact, default).
    textFilterCombo_ = new QComboBox(page);
    alignFieldWidth(textFilterCombo_);
    textFilterCombo_->addItem("Nearest (pixel-exact)", true);
    textFilterCombo_->addItem("Linear",                false);
    textFilterCombo_->setObjectName("preferences.text.filter.combo");
    textFilterCombo_->setToolTip(QStringLiteral("How glyphs are sampled. Nearest is pixel-exact and crisp; Linear is smoother when scaled."));
    textFilterCombo_->setAccessibleName("Text atlas filter");
    {
        int idx = textFilterCombo_->findData(initFilterNearest);
        if (idx < 0) idx = 0;
        textFilterCombo_->setCurrentIndex(idx);
    }
    connect(textFilterCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            page, [this](int i) {
        textRenderer().setFilterNearest(textFilterCombo_->itemData(i).toBool());
    });
    form->addRow("Filter", textFilterCombo_);

    // Gamma — atlas coverage correction (0.5-1.0).
    textGammaSpin_ = new QDoubleSpinBox(page);
    alignFieldWidth(textGammaSpin_);
    textGammaSpin_->setRange(0.5, 1.0);
    textGammaSpin_->setSingleStep(0.05);
    textGammaSpin_->setValue(initGamma);
    textGammaSpin_->setObjectName("preferences.text.gamma.spin");
    textGammaSpin_->setToolTip(QStringLiteral("Gamma correction applied to glyph edge coverage. Lower values render text bolder and darker at the edges (0.5–1.0)."));
    textGammaSpin_->setAccessibleName("Text gamma");
    connect(textGammaSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), page,
            [](double v) { textRenderer().setGamma(float(v)); });
    form->addRow("Gamma", textGammaSpin_);

    // Shadow.
    textShadowEnabledCheck_ = new QCheckBox("Drop shadow", page);
    textShadowEnabledCheck_->setChecked(initShadowEnabled);
    textShadowEnabledCheck_->setObjectName("preferences.text.shadowenabled.check");
    textShadowEnabledCheck_->setToolTip(QStringLiteral("Draw a drop shadow behind text so it stays legible over bright images."));
    textShadowEnabledCheck_->setAccessibleName("Text drop shadow");
    connect(textShadowEnabledCheck_, &QCheckBox::toggled, page,
            [](bool on) { textRenderer().setShadowEnabled(on); });
    form->addRow(sectionHeader("Shadow", page));
    form->addRow(textShadowEnabledCheck_);

    textShadowOffXSpin_ = new QDoubleSpinBox(page);
    alignFieldWidth(textShadowOffXSpin_);
    textShadowOffXSpin_->setRange(-20.0, 20.0);
    textShadowOffXSpin_->setSingleStep(0.5);
    textShadowOffXSpin_->setValue(initShadowOffX);
    textShadowOffXSpin_->setObjectName("preferences.text.shadowoffx.spin");
    textShadowOffXSpin_->setToolTip(QStringLiteral("Horizontal offset of the text shadow, in pixels."));
    textShadowOffXSpin_->setAccessibleName("Text shadow X offset");

    textShadowOffYSpin_ = new QDoubleSpinBox(page);
    alignFieldWidth(textShadowOffYSpin_);
    textShadowOffYSpin_->setRange(-20.0, 20.0);
    textShadowOffYSpin_->setSingleStep(0.5);
    textShadowOffYSpin_->setValue(initShadowOffY);
    textShadowOffYSpin_->setObjectName("preferences.text.shadowoffy.spin");
    textShadowOffYSpin_->setToolTip(QStringLiteral("Vertical offset of the text shadow, in pixels."));
    textShadowOffYSpin_->setAccessibleName("Text shadow Y offset");

    auto applyShadowOffset = [this](double) {
        textRenderer().setShadowOffset(float(textShadowOffXSpin_->value()),
                                        float(textShadowOffYSpin_->value()));
    };
    connect(textShadowOffXSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            page, applyShadowOffset);
    connect(textShadowOffYSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            page, applyShadowOffset);
    form->addRow("Offset X", textShadowOffXSpin_);
    form->addRow("Offset Y", textShadowOffYSpin_);

    textShadowBlurSpin_ = new QDoubleSpinBox(page);
    alignFieldWidth(textShadowBlurSpin_);
    textShadowBlurSpin_->setRange(0.0, 10.0);
    textShadowBlurSpin_->setSingleStep(0.5);
    textShadowBlurSpin_->setValue(initShadowBlur);
    textShadowBlurSpin_->setObjectName("preferences.text.shadowblur.spin");
    textShadowBlurSpin_->setToolTip(QStringLiteral("Blur radius of the text shadow, in pixels (0 = hard shadow)."));
    textShadowBlurSpin_->setAccessibleName("Text shadow blur radius");
    connect(textShadowBlurSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            page, [](double v) { textRenderer().setShadowBlur(float(v)); });
    form->addRow("Blur radius", textShadowBlurSpin_);

    textShadowColorBtn_ = new QPushButton(page);
    textShadowColorBtn_->setFixedSize(60, jefe::qt::ui::kControlH);
    textShadowColorBtn_->setObjectName("preferences.text.shadowcolor.button");
    textShadowColorBtn_->setToolTip(QStringLiteral("Color and opacity of the text shadow. Live preview."));
    textShadowColorBtn_->setAccessibleName("Text shadow color");
    auto applyShadowColorSwatch = [this]() { styleSwatch(textShadowColorBtn_, textShadowColor_); };
    applyShadowColorSwatch();
    connect(textShadowColorBtn_, &QPushButton::clicked, page,
            [this, page, applyShadowColorSwatch]() {
        textShadowColor_ = liveColorDialog(page, textShadowColor_, "Text shadow color",
            /*withAlpha*/ true, [this, applyShadowColorSwatch](const QColor& c) {
                textShadowColor_ = c;
                textRenderer().setShadowColor(float(c.redF()), float(c.greenF()),
                                              float(c.blueF()), float(c.alphaF()));
                applyShadowColorSwatch();
            });
    });
    form->addRow("Color", textShadowColorBtn_);

    // The shadow settings only matter with the shadow on: grey them (and their labels)
    // out while it is off. Their values are still kept and saved.
    auto syncShadowRows = [this, form](bool on) {
        for (QWidget* w : std::initializer_list<QWidget*>{textShadowOffXSpin_, textShadowOffYSpin_,
                                                          textShadowBlurSpin_, textShadowColorBtn_}) {
            w->setEnabled(on);
            if (QWidget* label = form->labelForField(w)) label->setEnabled(on);
        }
    };
    connect(textShadowEnabledCheck_, &QCheckBox::toggled, page, syncShadowRows);
    syncShadowRows(initShadowEnabled);

    addPage("Text", page);
}

// Persists the Text page widgets to `Text/*` QSettings on Done; live edits only
// touch the renderer.
void PreferencesWindow_Qt::writeTextPrefs() {
    QSettings s;
    s.setValue("Text/size", textSizeSpin_->value());
    s.setValue("Text/colorR", textColor_.redF());
    s.setValue("Text/colorG", textColor_.greenF());
    s.setValue("Text/colorB", textColor_.blueF());
    s.setValue("Text/hintMode", textHintCombo_->currentData().toInt());
    s.setValue("Text/filterNearest", textFilterCombo_->currentData().toBool());
    s.setValue("Text/gamma", textGammaSpin_->value());
    s.setValue("Text/shadowEnabled", textShadowEnabledCheck_->isChecked());
    s.setValue("Text/shadowOffX", textShadowOffXSpin_->value());
    s.setValue("Text/shadowOffY", textShadowOffYSpin_->value());
    s.setValue("Text/shadowBlur", textShadowBlurSpin_->value());
    s.setValue("Text/shadowColorR", textShadowColor_.redF());
    s.setValue("Text/shadowColorG", textShadowColor_.greenF());
    s.setValue("Text/shadowColorB", textShadowColor_.blueF());
    s.setValue("Text/shadowColorA", textShadowColor_.alphaF());
}

void PreferencesWindow_Qt::buildFormatsPage() {
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);
    configureForm(form);

    form->addRow(sectionHeader("OpenEXR", page));

    auto* exrIgnoreDisplay = new QCheckBox("Ignore the display window", page);
    exrIgnoreDisplay->setChecked(sett.exrIgnoreDisplayWindow != 0);
    exrIgnoreDisplay->setObjectName("preferences.formats.exrignoredisplay.check");
    exrIgnoreDisplay->setToolTip(QStringLiteral("Show only the data (pixel) window instead of placing it inside the full display window. Takes effect on the next load."));
    exrIgnoreDisplay->setAccessibleName("EXR: ignore display window");
    connect(exrIgnoreDisplay, &QCheckBox::toggled, page,
            [](bool on) { sett.exrIgnoreDisplayWindow = on ? 1 : 0; });
    form->addRow(exrIgnoreDisplay);

    auto* exrIgnoreAspect = new QCheckBox("Ignore the pixel aspect ratio in the header", page);
    exrIgnoreAspect->setChecked(sett.exrIgnoreHeadersAspectRatio != 0);
    exrIgnoreAspect->setObjectName("preferences.formats.exrignoreaspect.check");
    exrIgnoreAspect->setToolTip(QStringLiteral("Show pixels square instead of stretching them to the header's pixel aspect ratio. Takes effect on the next load."));
    exrIgnoreAspect->setAccessibleName("EXR: ignore header aspect ratio");
    connect(exrIgnoreAspect, &QCheckBox::toggled, page,
            [](bool on) { sett.exrIgnoreHeadersAspectRatio = on ? 1 : 0; });
    form->addRow(exrIgnoreAspect);

    form->addRow(sectionHeader("All formats", page));

    auto* straightAlpha = new QCheckBox("Read straight (unassociated) alpha", page);
    straightAlpha->setChecked(sett.oiioUnassociatedAlpha != 0);
    straightAlpha->setObjectName("preferences.formats.straightalpha.check");
    straightAlpha->setToolTip(QStringLiteral("Read alpha as straight (not premultiplied) instead of OIIO's default premultiplied alpha. Match how the images were made. Takes effect on the next load."));
    straightAlpha->setAccessibleName("Read straight (unassociated) alpha");
    connect(straightAlpha, &QCheckBox::toggled, page,
            [](bool on) { sett.oiioUnassociatedAlpha = on ? 1 : 0; });
    form->addRow(straightAlpha);

    auto* applyOrient = new QCheckBox("Apply embedded orientation", page);
    applyOrient->setChecked(sett.applyExifOrientation != 0);
    applyOrient->setObjectName("preferences.formats.applyorientation.check");
    applyOrient->setToolTip(QStringLiteral("Rotate or flip JPEG and TIFF stills to match their Orientation metadata so they display upright. Does not affect EXR or DPX sequences. Takes effect on the next load."));
    applyOrient->setAccessibleName("Apply embedded orientation");
    connect(applyOrient, &QCheckBox::toggled, page,
            [](bool on) { sett.applyExifOrientation = on ? 1 : 0; });
    form->addRow(applyOrient);

    addPage("Formats", page);
}

// Consumer: findFileInSearchPaths (gfcStructures.cpp) honors sett.searchPaths and
// searchPathsRecursive; this page only binds the widgets to `sett`.
void PreferencesWindow_Qt::buildSearchPathsPage() {
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);
    configureForm(form);

    auto* enable = new QCheckBox("Use search paths", page);
    enable->setChecked(sett.useSearchPaths);
    enable->setObjectName("preferences.search.enable.check");
    enable->setToolTip(QStringLiteral("When a sequence is not at its saved path, look for it in the folders below."));
    enable->setAccessibleName("Use search paths");
    connect(enable, &QCheckBox::toggled, page, [](bool on){ sett.useSearchPaths = on; });
    form->addRow(enable);

    auto* recursive = new QCheckBox("Search subfolders too", page);
    recursive->setChecked(sett.searchPathsRecursive);
    recursive->setObjectName("preferences.search.recursive.check");
    recursive->setToolTip(QStringLiteral("Also look inside the subfolders of each search path."));
    recursive->setAccessibleName("Search subfolders too");
    connect(recursive, &QCheckBox::toggled, page, [](bool on){ sett.searchPathsRecursive = on; });
    form->addRow(recursive);

    // Review-package relink (ReviewPackage_qt.h resolveMedia): off by default; on,
    // the slower fingerprint search (reads candidate pixels) also runs.
    auto* fingerprintRelink = new QCheckBox("Also match moved media by fingerprint (slower)", page);
    fingerprintRelink->setChecked(sett.relinkByFingerprint);
    fingerprintRelink->setObjectName("preferences.search.fingerprintRelink.check");
    fingerprintRelink->setToolTip(QStringLiteral(
        "Off: moved footage is found by its file name inside the search paths. "
        "On: JefeCheck also reads pixels from candidate sequences to recognise footage that was renamed."));
    fingerprintRelink->setAccessibleName("Also match moved media by fingerprint");
    connect(fingerprintRelink, &QCheckBox::toggled, page, [](bool on){ sett.relinkByFingerprint = on; });
    form->addRow(fingerprintRelink);

    form->addRow(sectionHeader("Folders", page));

    // Empty state: says what the list is for and how to fill it.
    auto* emptyHint = new QLabel(
        QStringLiteral("No search paths yet. Add the folders to look in when a sequence has moved."), page);
    emptyHint->setObjectName("preferences.search.paths.empty");
    emptyHint->setProperty("tone", "hint");
    emptyHint->setWordWrap(true);
    form->addRow(emptyHint);

    auto* list = new QListWidget(page);
    list->setObjectName("preferences.search.paths.list");
    list->setAccessibleName("Search paths");
    list->setToolTip(QStringLiteral("Folders searched, in order, for missing sequences."));
    list->setTextElideMode(Qt::ElideMiddle);   // a long path keeps its start and its last folder
    auto addPathItem = [list](const QString& path) {
        auto* item = new QListWidgetItem(path, list);
        item->setToolTip(path);
    };
    for (const auto& p : sett.searchPaths) addPathItem(QString::fromStdString(p));
    form->addRow(list);

    auto* row = new QHBoxLayout();
    auto* add = new QPushButton(jefe::qticons::add(), "Add…", page);
    add->setObjectName("preferences.search.add.button");
    add->setToolTip(QStringLiteral("Add a folder to the search paths."));
    add->setAccessibleName("Add search path");
    jefe::qt::ui::useWidgetRect(add);
    auto* rem = new QPushButton(jefe::qticons::remove(), "Remove", page);
    rem->setObjectName("preferences.search.remove.button");
    rem->setToolTip(QStringLiteral("Remove the selected folder from the search paths."));
    rem->setAccessibleName("Remove search path");
    jefe::qt::ui::useWidgetRect(rem);
    row->addWidget(add); row->addWidget(rem); row->addStretch(1);
    auto* buttonRow = new QWidget(page);
    buttonRow->setLayout(row);
    jefe::qt::ui::applyRowMetrics(row);
    form->addRow(buttonRow);

    // Remove needs a selection; the hint shows only while the list is empty.
    auto syncState = [list, rem, emptyHint]() {
        rem->setEnabled(!list->selectedItems().isEmpty());
        emptyHint->setVisible(list->count() == 0);
    };
    syncState();
    connect(list, &QListWidget::itemSelectionChanged, page, syncState);

    auto syncToSett = [list]() {
        sett.searchPaths.clear();
        for (int i = 0; i < list->count(); ++i)
            sett.searchPaths.push_back(list->item(i)->text().toStdString());
    };
    connect(add, &QPushButton::clicked, page, [page, list, addPathItem, syncToSett, syncState]() {
        const QString d = QFileDialog::getExistingDirectory(page, "Add search path");
        if (d.isEmpty()) return;
        if (!list->findItems(d, Qt::MatchExactly).isEmpty()) return;  // no duplicates
        addPathItem(d);
        syncToSett();
        syncState();
    });
    connect(rem, &QPushButton::clicked, page, [list, syncToSett, syncState]() {
        qDeleteAll(list->selectedItems()); syncToSett(); syncState();
    });

    addPage("Search Paths", page);
}

namespace {
// remotePointerColor packs (r<<24)|(g<<16)|(b<<8), low (alpha) byte zero; 0 means
// "unset -> default gray 0.6" (see gfcUnpackPointerColor in gfcPlate.cpp).
QColor pointerColorToQ() {
    if (sett.remotePointerColor == 0) return QColor(153, 153, 153);
    const int r = (sett.remotePointerColor >> 24) & 0xff;
    const int g = (sett.remotePointerColor >> 16) & 0xff;
    const int b = (sett.remotePointerColor >> 8) & 0xff;
    return QColor(r, g, b);
}
void qToPointerColor(const QColor& c) {
    int packed = (c.red() << 24) | (c.green() << 16) | (c.blue() << 8);
    // 0 is the "unset -> default gray" sentinel (see pointerColorToQ), so a
    // picked pure black is nudged to a near-black that isn't the sentinel.
    if (packed == 0) packed = (1 << 8);   // B=1/255 ≈ black, non-zero
    sett.remotePointerColor = packed;
}
}  // namespace

// This page only binds widgets to `sett`; gfcnetworkclient/manager, gfcPlate and
// gfcTrackManager read the values at connect/render time.
void PreferencesWindow_Qt::buildRemotePage() {
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);
    configureForm(form);

    auto* nickname = new QLineEdit(QString::fromStdString(sett.nickName), page);
    nickname->setObjectName("preferences.remote.nickname.edit");
    nickname->setToolTip(QStringLiteral("The name other participants see in a remote session."));
    nickname->setAccessibleName("Nickname");
    connect(nickname, &QLineEdit::editingFinished, page, [nickname]() {
        sett.nickName = nickname->text().toStdString();
    });
    form->addRow("Nickname", nickname);

    // --- JefeCheck Cloud --------------------------------------------------
    // The coordinator URL is per machine: written straight to QSettings, not `sett`.
    form->addRow(sectionHeader("JefeCheck Cloud", page));

    auto* coordUrl = new QLineEdit(
        QSettings().value("Remote/coordinatorUrl").toString(), page);
    coordUrl->setObjectName("preferences.remote.coordinatorurl.edit");
    coordUrl->setPlaceholderText("wss://coordinator.example/…");
    coordUrl->setAccessibleName("Coordinator URL");
    coordUrl->setToolTip(QStringLiteral(
        "WebSocket URL of the session coordinator used by the Cloud tab.\n"
        "The JEFECHECK_COORDINATOR_URL environment variable overrides this."));
    connect(coordUrl, &QLineEdit::editingFinished, page, [coordUrl]() {
        QSettings().setValue("Remote/coordinatorUrl", coordUrl->text().trimmed());
    });
    form->addRow("Coordinator", coordUrl);

    // Surface the override rather than letting it silently win: an operator who
    // exported the variable would otherwise edit this field and see no effect.
    const QString envUrl = QProcessEnvironment::systemEnvironment().value(
        "JEFECHECK_COORDINATOR_URL");
    if (!envUrl.isEmpty()) {
        auto* envNote = new QLabel(
            QStringLiteral("Overridden by JEFECHECK_COORDINATOR_URL (%1)")
                .arg(envUrl.toHtmlEscaped()), page);
        envNote->setObjectName("preferences.remote.coordinatorurl.envnote");
        envNote->setWordWrap(true);
        envNote->setProperty("tone", "warning");
        form->addRow(QString(), envNote);
    }

    // Send / auto-accept remote-load-request toggles removed — loads come only
    // through playlists, so these are not user-configurable.

    // Chat group.
    form->addRow(sectionHeader("Chat", page));

    auto* chatFade = new QDoubleSpinBox(page);
    alignFieldWidth(chatFade);
    chatFade->setRange(0.0, 60.0);
    chatFade->setSingleStep(0.5);
    chatFade->setValue(sett.chatFadeDelay);
    chatFade->setObjectName("preferences.remote.chatfade.spin");
    chatFade->setToolTip(QStringLiteral("How long chat messages stay before fading out, in seconds."));
    chatFade->setAccessibleName("Chat fade delay");
    connect(chatFade, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            page, [](double v) { sett.chatFadeDelay = float(v); });
    form->addRow("Fade delay (s)", chatFade);

    auto* chatAutoFade = new QCheckBox("Auto-fade chat", page);
    chatAutoFade->setChecked(sett.chatAutoFade != 0);
    chatAutoFade->setObjectName("preferences.remote.chatautofade.check");
    chatAutoFade->setToolTip(QStringLiteral("Automatically fade chat messages after the fade delay (off = keep them visible)."));
    chatAutoFade->setAccessibleName("Auto-fade chat");
    connect(chatAutoFade, &QCheckBox::toggled, page,
            [](bool on) { sett.chatAutoFade = on ? 1 : 0; });
    form->addRow(chatAutoFade);

    auto* chatTextBG = new QCheckBox("Chat text background", page);
    chatTextBG->setChecked(sett.chatTextBG != 0);
    chatTextBG->setObjectName("preferences.remote.chattextbg.check");
    chatTextBG->setToolTip(QStringLiteral("Draw a semi-opaque background behind chat text for legibility."));
    chatTextBG->setAccessibleName("Chat text background");
    connect(chatTextBG, &QCheckBox::toggled, page,
            [](bool on) { sett.chatTextBG = on ? 1 : 0; });
    form->addRow(chatTextBG);

    auto* chatFontSize = new QSpinBox(page);
    alignFieldWidth(chatFontSize);
    chatFontSize->setRange(6, 72);
    chatFontSize->setValue(sett.chatFontSize);
    chatFontSize->setObjectName("preferences.remote.chatfontsize.spin");
    chatFontSize->setToolTip(QStringLiteral("Text size, in pixels, of chat messages shown over the viewport."));
    chatFontSize->setAccessibleName("Chat font size");
    connect(chatFontSize, QOverload<int>::of(&QSpinBox::valueChanged),
            page, [](int v) { sett.chatFontSize = v; });
    form->addRow("Font size", chatFontSize);

    auto* chatOpacity = new QDoubleSpinBox(page);
    alignFieldWidth(chatOpacity);
    chatOpacity->setRange(0.0, 1.0);
    chatOpacity->setSingleStep(0.05);
    chatOpacity->setValue(sett.chatOpacity);
    chatOpacity->setObjectName("preferences.remote.chatopacity.spin");
    chatOpacity->setToolTip(QStringLiteral("Opacity of the chat shown over the viewport: 0 is invisible, 1 is solid."));
    chatOpacity->setAccessibleName("Chat opacity");
    connect(chatOpacity, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            page, [](double v) { sett.chatOpacity = float(v); });
    form->addRow("Opacity", chatOpacity);

    auto* chatLines = new QSpinBox(page);
    alignFieldWidth(chatLines);
    chatLines->setRange(1, 50);
    chatLines->setValue(sett.chatDisplayLines);
    chatLines->setObjectName("preferences.remote.chatlines.spin");
    chatLines->setToolTip(QStringLiteral("Maximum number of chat lines shown on screen at once."));
    chatLines->setAccessibleName("Chat display lines");
    connect(chatLines, QOverload<int>::of(&QSpinBox::valueChanged),
            page, [](int v) { sett.chatDisplayLines = v; });
    form->addRow("Display lines", chatLines);

    // Remote pointer group.
    form->addRow(sectionHeader("Remote pointer", page));

    auto* pointerFade = new QDoubleSpinBox(page);
    alignFieldWidth(pointerFade);
    pointerFade->setRange(0.0, 60.0);
    pointerFade->setSingleStep(0.5);
    pointerFade->setValue(sett.remotePointerFadeDelay);
    pointerFade->setObjectName("preferences.remote.pointerfade.spin");
    pointerFade->setToolTip(QStringLiteral("How long a remote participant's pointer stays visible after they stop moving it, in seconds."));
    pointerFade->setAccessibleName("Remote pointer fade delay");
    connect(pointerFade, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            page, [](double v) { sett.remotePointerFadeDelay = float(v); });
    form->addRow("Fade delay (s)", pointerFade);

    auto* pointerColorBtn = new QPushButton(page);
    pointerColorBtn->setFixedSize(60, jefe::qt::ui::kControlH);
    pointerColorBtn->setObjectName("preferences.remote.pointercolor.button");
    pointerColorBtn->setToolTip(QStringLiteral("The color of your pointer as seen by other participants. Live preview."));
    pointerColorBtn->setAccessibleName("Remote pointer color");
    auto applyPointerColor = [pointerColorBtn]() { styleSwatch(pointerColorBtn, pointerColorToQ()); };
    applyPointerColor();
    connect(pointerColorBtn, &QPushButton::clicked, page,
            [page, applyPointerColor]() {
        liveColorDialog(page, pointerColorToQ(), "Remote pointer color",
                        /*withAlpha*/ false,
                        [applyPointerColor](const QColor& c) {
            qToPointerColor(c);
            applyPointerColor();
        });
    });
    form->addRow("Color", pointerColorBtn);

    addPage("Remote", page);
}
