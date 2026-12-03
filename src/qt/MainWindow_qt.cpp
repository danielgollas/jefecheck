// SPDX-License-Identifier: GPL-2.0-or-later
#include "MainWindow_qt.h"

#include "FXLutPanel_qt.h"
#include "LUTPreview_qt.h"
#include <QHeaderView>
#include "FXParamPanel_qt.h"
#include "GlViewport_qt.h"
#include "NotesPanel_qt.h"
#include "PlaylistPanel_qt.h"
#include "RemotePanel_qt.h"
#include "ImageLoadBridge_qt.h"
#include "LoadWindowDialog_qt.h"
#include "PlateManager_qt.h"
#include "PlateCard_qt.h"
#include "PlateMiniMap_qt.h"
#include "PlateDockTitleBar_qt.h"
#include "MinSpecsDialog_qt.h"
#include "PreferencesWindow_qt.h"
#include "qt_prefs_persist.h"
#include "RenderBridge_qt.h"
#include "RenderDialog_qt.h"
#include "ReviewPackageDialog_qt.h"
#include "ReviewSummaryPdf_qt.h"
#include "VideoEncoder_qt.h"
#include "MovieTestMedia_qt.h"

#include <QEventLoop>
#include "SequenceLoadBridge_qt.h"
#include "Shortcuts_qt.h"
#include "ShortcutsBanner_qt.h"
#include "TimelinePanel_qt.h"
#include "UiDensityCheck_qt.h"
#include "UiMetrics_qt.h"
#include <QAbstractButton>
#include <QListWidget>
#include <QMap>
#include <QMouseEvent>
#include <QPointer>
#include <QSet>
#include <QRegularExpression>

#include "../UIConstants.h"
#include "../gfcPlateLayout.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QResizeEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDesktopServices>
#include <QCoreApplication>
#include <QDockWidget>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include "TrackStrip_qt.h"
#include <QScrollBar>
#include <QScrollArea>
#include <QPushButton>
#include <QMenu>
#include <QMenuBar>
#include <QSet>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>
#include <QUuid>
#include <QDir>
#include <QShortcut>
#include <QContextMenuEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QThread>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <cmath>
#include <cstdint>

#include "../gfcReviewSummary.h"
#include "../gfcNoteStore.h"
#include "../gfcreview.h"
#include "../gfcrevision.h"
#include "../gfcnotestroke.h"
#include "../gfcnotetext.h"
#include "../gfcMediaFingerprint.h"
#include "../gfcMovieReader.h"
#include "../gfcSessionPaths.h"
#include "../gfcTarArchive.h"
#include "../gfcUtf8.h"
#include "../xmlParser.h"

#include <ctime>

namespace {
// Status-bar wording for a framing mode ("Layout: quad").
const char* layoutName(int framingMode) {
    switch (framingMode) {
        case FRAMINGSINGLE_ID:     return "single";
        case FRAMINGDOUBLE_ID:     return "double-horizontal";
        case FRAMINGDOUBLEVERT_ID: return "double-vertical";
        case FRAMINGQUAD_ID:       return "quad";
        default:                   return "unknown";
    }
}

// The registry's action for `id`, dressed as a menu item: the menu's own text and objectName
// (UI tests resolve menu items by their menu.* name). The key comes from the registry.
// A mistyped id is a programming error: stop at startup naming it, rather than crash later.
QAction* registryMenuAction(const char* id, const QString& text, const char* objectName) {
    QAction* a = jefe::shortcuts::Registry::instance().action(id);
    if (!a) qFatal("registryMenuAction: no registered shortcut command \"%s\" (menu item %s)", id, objectName);
    a->setText(text);
    a->setObjectName(QString::fromLatin1(objectName));
    return a;
}

constexpr const char* kSettingsGeometry = "MainWindow/geometry";
// Layout key version: older layouts saved while the timeline forced an
// over-tall bottom dock row (hiding the Plate Manager) are ignored.
constexpr const char* kSettingsState    = "MainWindow/state_v2";

// Sets *flag true for the scope and false again on every return path, so an
// early `return` can't leave a guarded function looking still running.
struct ScopedFlag {
    bool* flag;
    explicit ScopedFlag(bool* f) : flag(f) { *flag = true; }
    ~ScopedFlag() { *flag = false; }
};

// Snapshots Recent Sessions and restores it on every return path: saving/loading a session pushes its path
// onto the list, which a temporary or extracted session must not leave behind.
struct RecentSessionsGuard {
    const std::vector<std::string> saved = jefe::qt::getRecentSessions();
    ~RecentSessionsGuard() { jefe::qt::setRecentSessions(saved); }
};
}

MainWindow_Qt::MainWindow_Qt(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle("JefeCheck");
    resize(1280, 800);

    viewport_ = new GlViewport_Qt(this);
    // The viewport sits in a zero-margin column under the first-launch shortcuts bar (hidden
    // unless maybeShowShortcutsBanner shows it), so the bar pushes the viewport down instead of
    // covering it.
    auto* central = new QWidget(this);
    central->setObjectName("central.container");
    auto* centralLayout = new QVBoxLayout(central);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);
    shortcutsBanner_ = new ShortcutsBanner_Qt(central);
    shortcutsBanner_->hide();
    centralLayout->addWidget(shortcutsBanner_);
    centralLayout->addWidget(viewport_, 1);
    setCentralWidget(central);
    connect(shortcutsBanner_, &ShortcutsBanner_Qt::customizeRequested, this,
            [this]() { openPreferences(QStringLiteral("prefs.shortcuts.page")); });

    // Initialize the rendering pipeline's GUI bridges before paintGL runs.
    // Routed through a Qt-free TU: glad can't share a TU with QOpenGLWidget on macOS.
    jefe::qt::initializeRenderingChain();

    // Wire the JefeCheck rendering chain into the Qt viewport. The bridge
    // forwards onDraw/onResize to plateManager.draw().
    renderBridge_ = std::make_unique<jefe::qt::RenderBridge_Qt>();
    viewport_->setListener(renderBridge_.get());

    // First-run hint: the two ways in, with the platform's own shortcut text (Cmd on macOS).
    statusBar()->showMessage(
        tr("Drop images onto the viewport, or press %1 to load a file and %2 for the Load Sequence Manager.")
            .arg(QKeySequence(Qt::CTRL | Qt::Key_O).toString(QKeySequence::NativeText),
                 QKeySequence(Qt::CTRL | Qt::Key_L).toString(QKeySequence::NativeText)));

    // Apply persisted engine load defaults (texture bit depth, OIIO decode filter) at startup;
    // glad-free (developer_notes.md §1).
    jefe::qt::loadPreferences();

    // Permanent right-aligned framing-mode label: status-bar text exposes via NSAccessibility (the QOpenGLWidget doesn't),
    // and a permanent widget isn't clobbered by transient messages.
    layoutStatusLabel_ = new QLabel(this);
    layoutStatusLabel_->setObjectName("statusbar.layout.label");
    statusBar()->addPermanentWidget(layoutStatusLabel_);

    // Active plate's bound track, refreshed each tick; shows what gfcPlate::track is rendering,
    // so a mismatch with the plate-card combo means the bridge regressed.
    trackStatusLabel_ = new QLabel(this);
    trackStatusLabel_->setObjectName("statusbar.track.label");
    statusBar()->addPermanentWidget(trackStatusLabel_);

    // Source timecode of the active plate's movie ("TC 01:00:02:13"); empty for image sequences.
    timecodeStatusLabel_ = new QLabel(this);
    timecodeStatusLabel_->setObjectName("status.timecode");
    statusBar()->addPermanentWidget(timecodeStatusLabel_);

    // "Loaded: <name>" for the active plate. A permanent widget, so transient status
    // messages don't clobber it; UI tests read it to assert load state.
    loadedStatusLabel_ = new QLabel(this);
    loadedStatusLabel_->setObjectName("statusbar.loaded.label");
    statusBar()->addPermanentWidget(loadedStatusLabel_);

    // "Startup:" tracks the LUT/FX autoload phase ('Loading…' -> 'Ready (<N> FX, <M> LUT)' -> 'Errors (<details>)');
    // an AX-stable surface for tests to poll.
    startupStatusLabel_ = new QLabel(this);
    startupStatusLabel_->setObjectName("statusbar.startup.label");
    startupStatusLabel_->setText("Startup: Loading…");
    statusBar()->addPermanentWidget(startupStatusLabel_);

    // Drag-drop reports a load-time scale (Shift = 0.5, Shift+Cmd = 0.25); wire
    // to the scale-aware slot. The fileDropped signal is not connected.
    connect(viewport_, &GlViewport_Qt::fileDroppedWithScale,
            this, &MainWindow_Qt::onFileDropped);

    setDockOptions(QMainWindow::AnimatedDocks
                   | QMainWindow::AllowNestedDocks
                   | QMainWindow::AllowTabbedDocks);

    // Every key binding is a registry command (Shortcuts_qt.h). Register them before the menus
    // take their actions; window-level commands get their run from bindRun in buildMenuBar /
    // buildDocks, and attach() puts the actions on this window and the Player widgets.
    auto& shortcuts = jefe::shortcuts::Registry::instance();
    if (shortcuts.commands().isEmpty()) {
        jefe::shortcuts::registerAllCommands(shortcuts);
        // The saved preset and overrides need the commands to exist, so they load here and not in
        // loadPreferences() (which runs before registration); this precedes the menus and help text.
        QSettings savedShortcuts;
        shortcuts.load(savedShortcuts);
    }

    buildMenuBar();
    buildDocks();
    restoreLayout();
    shortcuts.attach(this, {viewport_, timelinePanelWidget_->scrubber(), timelinePanelWidget_->tracks()});
    // The on-screen help (H) reads its keys from the registry and follows every change.
    auto refreshHelp = [&shortcuts] {
        jefe::qt::setHelpMessage(jefe::shortcuts::buildHelpText(shortcuts).toStdString());
    };
    refreshHelp();
    connect(&shortcuts, &jefe::shortcuts::Registry::changed, this, refreshHelp);

    // Seed session state from QSettings + capture last-run clean-exit flag.
    {
        QSettings s;
        std::vector<std::string> recents;
        for (const QString& p : s.value("Session/recent").toStringList())
            recents.push_back(p.toStdString());
        jefe::qt::setRecentSessions(recents);
        std::vector<std::string> recentPlaylists;
        for (const QString& p : s.value("Playlist/recent").toStringList())
            recentPlaylists.push_back(p.toStdString());
        jefe::qt::setRecentPlaylists(recentPlaylists);
        jefe::qt::setStartupSessionBehavior(
            s.value("Session/startupBehavior", 2).toInt());
        lastExitWasClean_ = s.value("Session/cleanExit", true).toBool();
        s.setValue("Session/cleanExit", false);   // unclean until proven otherwise
    }
    // App-global colour favourites (persist across launches). FX favourites load after the
    // FX autoload (autoloadStep), since they need the loaded effects.
    jefe::qt::loadCCFavoritesFile(jefe::qt::getFavoritesFilePath());

    // After a keyboard (or menu) command: what each old handler did besides its bridge call.
    // Player keys behave as the viewport's own key handler did; Global plate, colour and layout
    // commands repaint and refresh the plate cards; layouts also update the status-bar label.
    connect(&shortcuts, &jefe::shortcuts::Registry::commandRan, this,
            [this](const QString& id, jefe::shortcuts::Category category) {
        using jefe::shortcuts::Category;
        const auto& reg = jefe::shortcuts::Registry::instance();
        // Colour favourites (key or View menu): what the menu items used to do besides the bridge call.
        static const QRegularExpression ccFav(QStringLiteral("^color\\.cc-fav-(save|apply)-(\\d)$"));
        if (const QRegularExpressionMatch m = ccFav.match(id); m.hasMatch()) {
            const bool save = m.captured(1) == QLatin1String("save");
            if (!save && plateManagerWidget_) plateManagerWidget_->refreshAllCards();
            statusBar()->showMessage(save ? tr("Saved color correction to favorite %1").arg(m.captured(2))
                                          : tr("Loaded color correction favorite %1").arg(m.captured(2)),
                                     3000);
        }
        for (const jefe::shortcuts::Command& c : reg.commands()) {
            if (id != QLatin1String(c.id)) continue;
            if (c.scope == jefe::shortcuts::Scope::Player) {
                if (viewport_) viewport_->commandApplied();
                return;
            }
            break;
        }
        if (category != Category::Plate && category != Category::Color && category != Category::Layout) return;
        if (viewport_) viewport_->update();
        if (plateManagerWidget_) plateManagerWidget_->refreshAllCards();
        if (category == Category::Layout && layoutStatusLabel_)
            layoutStatusLabel_->setText(QStringLiteral("Layout: %1").arg(layoutName(jefe::qt::getFramingMode())));
    });
    if (layoutStatusLabel_)
        layoutStatusLabel_->setText(QStringLiteral("Layout: %1").arg(layoutName(FRAMINGSINGLE_ID)));

    // LUT + FX autoload runs after show. The 250ms delay matters: at 0ms the load fires before AppKit registers the window and WDA's handshake gets a 404.
    // Each step loads ONE file and re-posts via singleShot(0) so paints and AX queries are serviced between shader compiles.
    QTimer::singleShot(250, this, [this]() { startAutoload(); });

    // Session recovery runs after the GL context is alive (loadSession uploads
    // preview textures) — deferred past the autoload kick.
    QTimer::singleShot(400, this, [this]() { maybeRestoreSessionAtStartup(); });

    // Apply "start fullscreen" / "open Load window" once loadPreferences() has populated `sett`; deferred via singleShot(0) so the event loop is pumping.
    // Bridged so this TU stays glad-free (developer_notes.md §1).
    QTimer::singleShot(0, this, [this]() {
        if (jefe::qt::getStartFullscreen()) showFullScreen();
        if (jefe::qt::getOpenLoadWindowAtStartup() && !suppressStartupLoadWindow_) openLoadWindow();
    });

    // Fast playback tick (~250Hz): frame advance accumulates wall-clock time, so a fine tick lands within a few ms (a 16ms grid made 24fps wobble).
    // Per-tick cost stays low: makeCurrent/doneCurrent only runs when a decoded frame is waiting to upload.
    playbackTimer_ = new QTimer(this);
    playbackTimer_->setTimerType(Qt::PreciseTimer);
    playbackTimer_->setInterval(4);
    connect(playbackTimer_, &QTimer::timeout, this, [this]() {
        if (!viewport_) return;
        // update() on every 250Hz tick starves the macOS paint loop and freezes the viewport: collect repaint intent
        // and flush through a ~60Hz coalescing throttle; a skipped repaint stays pending.
        bool wantRepaint = false;

        // Service the RakNet sockets every tick so inbound messages arrive while idle.
        // Returns true when state changed or mirrored state applied: refresh the panel and repaint.
        if (jefe::qt::pumpNetwork()) {
            onRemoteStateApplied();
            wantRepaint = true;
        }
        // Skip everything when nothing is playing and no raw frames are pending.
        const bool needsTick = jefe::qt::needsPlaybackTick();
        // Time-based animations (pointer trail, flip/flop settle, overlay fade) repaint on their own; macOS does NOT service an
        // async QOpenGLWidget::update() posted from a timer while idle, so flush with a synchronous repaint().
        const bool animActive = jefe::qt::hasActiveViewportAnimation();
        bool dirty = false;
        if (needsTick) {
            // No-GL timing step: advances currentFrame at the target FPS and
            // updates animations; cheap enough for the full tick rate.
            dirty = jefe::qt::tickPlaybackTiming();
            // Enter the GL context only when a decoded frame is queued for
            // upload, so the fast tick doesn't thrash makeCurrent/doneCurrent.
            if (jefe::qt::hasPendingTextureUploads()) {
                viewport_->makeCurrent();
                jefe::qt::uploadPendingTextures();
                viewport_->doneCurrent();
                dirty = true;
            }
            // Repaint on a new frame OR while a time-based animation settles:
            // updateAnimations() advances flip/flop and fades without always flipping the changed flag.
            if (dirty || animActive) {
                wantRepaint = true;
            }
        } else if (jefe::qt::consumePlateChanged()) {
            // Stopped and idle, but a bare setChanged() landed (e.g. a mirrored remote change): honor it.
            // Drained here exactly once (tickPlaybackTiming drains it when needsTick).
            wantRepaint = true;
        }

        // Give back upload-pool memory nothing has used for a while; runs
        // when stopped too, which is when the pools sit idle.
        if (jefe::qt::uploadPoolsNeedTrim()) {
            viewport_->makeCurrent();
            jefe::qt::trimUploadPools();
            viewport_->doneCurrent();
        }

        // ~60 Hz repaint coalescing: at most one update() in flight, so paintGL is
        // never starved, and a pending repaint flushes within ~16 ms.
        static QElapsedTimer repaintThrottle;
        static bool repaintPending = false;
        if (!repaintThrottle.isValid()) repaintThrottle.start();
        if (wantRepaint) repaintPending = true;
        if (repaintPending && repaintThrottle.elapsed() >= 16) {
            // Synchronous repaint for idle animations (macOS drops async timer
            // updates when idle); async update() elsewhere stays vsync-friendly.
            if (animActive)
                viewport_->repaint();
            else
                viewport_->update();
            repaintPending = false;
            repaintThrottle.restart();
        }
        // The timeline/status read-back only needs ~60Hz, so run it every 4th
        // tick (about 16ms) instead of at the full 250Hz.
        if (++uiRefreshCounter_ < 4) return;
        uiRefreshCounter_ = 0;
        // Playlist auto-advance: the bridge latches a one-shot when forward
        // ONCE-mode playback hits the end; the panel decides what "next" is.
        if (jefe::qt::consumePlaylistAdvanceSignal() && playlistPanelWidget_) {
            playlistPanelWidget_->advanceToNext();
        }
        // Pull playback state into the timeline widgets (the only path that animates the playhead).
        if (timelinePanelWidget_) {
            timelinePanelWidget_->refreshFromPlayback();
        }
        // Active-plate track readout, read through the bridge so it reflects
        // gfcPlate::track (post-`updateValuesFromGUI`), not the GUI's `trackChoice_`.
        if (trackStatusLabel_) {
            const int active = jefe::qt::getActivePlate();
            const int track = active >= 0
                ? jefe::qt::getTrackOnPlate(active) : -1;
            QString label;
            if (active < 0 || track < 0 || track > 3) {
                label = QStringLiteral("Track: -");
            } else {
                const QChar letter = QChar('A' + track);
                label = QStringLiteral("Track: %1").arg(letter);
            }
            if (trackStatusLabel_->text() != label) {
                trackStatusLabel_->setText(label);
            }
        }
        if (timecodeStatusLabel_) {
            QString label;
            const std::string tc = jefe::qt::activeTrackSourceTimecode();
            if (!tc.empty()) {
                label = QStringLiteral("TC %1").arg(QString::fromStdString(tc));
                if (jefe::qt::activeTrackIsVariableRate())
                    label += QStringLiteral(" \u00b7 VFR (avg %1)")
                                 .arg((double)jefe::qt::activeTrackMovieAverageFPS(), 0, 'f', 2);
            }
            if (timecodeStatusLabel_->text() != label)
                timecodeStatusLabel_->setText(label);
        }
        // Read through the bridge each tick: it shows gfcSequence's real state, and
        // no load path needs to signal a change.
        if (loadedStatusLabel_) {
            const int active = jefe::qt::getActivePlate();
            const std::string name = active >= 0
                ? jefe::qt::getLoadedSequenceName(active)
                : std::string{};
            const QString label = name.empty()
                ? QStringLiteral("Loaded: -")
                : QStringLiteral("Loaded: %1")
                      .arg(QString::fromStdString(name));
            if (loadedStatusLabel_->text() != label) {
                loadedStatusLabel_->setText(label);
            }
        }
    });
    playbackTimer_->start();
}

// Out-of-line destructor: lets the unique_ptr<RenderBridge_Qt> see the full
// definition when generating the deleter.
MainWindow_Qt::~MainWindow_Qt() = default;

void MainWindow_Qt::buildMenuBar() {
    auto* mb = menuBar();
    mb->setObjectName("menubar");

    auto* fileMenu = mb->addMenu("&File");
    fileMenu->setObjectName("menu.file");
    // Routes one QFileDialog pick into the active plate like drag-drop (loadFileIntoPlate);
    // opens at the most recently loaded file's directory (QSettings).
    auto& reg = jefe::shortcuts::Registry::instance();
    fileMenu->addAction(registryMenuAction("file.quick-load", "&Quick Load…", "menu.file.load"));
    reg.bindRun("file.quick-load", [this]() {
        QSettings settings;
        // Prefer the most-recently-used load directory; fall back to the
        // General-prefs default browse path, then the platform Pictures folder.
        QString lastDir = settings.value("MainWindow/lastLoadDir", QString()).toString();
        if (lastDir.isEmpty()) {
            lastDir = QString::fromStdString(jefe::qt::getDefaultBrowsePath());
        }
        if (lastDir.isEmpty()) {
            lastDir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
        }
        const QString filter = tr(
            "Media files (*.exr *.dpx *.png *.jpg *.jpeg *.tif *.tiff *.tga *.bmp *.mov *.mp4 *.mxf);;"
            "Movies (*.mov *.mp4 *.mxf);;"
            "Image files (*.exr *.dpx *.png *.jpg *.jpeg *.tif *.tiff *.tga *.bmp);;"
            "All files (*)");
        const QString chosen = QFileDialog::getOpenFileName(
            this, tr("Load Sequence"), lastDir, filter);
        if (chosen.isEmpty()) return;
        settings.setValue("MainWindow/lastLoadDir",
                          QFileInfo(chosen).absolutePath());
        const int plate = jefe::qt::getActivePlate();
        // Active plate is 0-based and getActivePlate clamps to a valid
        // index (default 0) — no out-of-range path to guard.
        loadFileIntoPlate(plate, chosen);
    });

    fileMenu->addAction(registryMenuAction("file.load-manager", tr("Load Sequence Manager…"), "menu.file.loadmgr"));
    reg.bindRun("file.load-manager", [this]() { openLoadWindow(); });

    fileMenu->addSeparator();
    fileMenu->addAction(registryMenuAction("file.save-session", tr("&Save Session"), "menu.file.savesession"));
    reg.bindRun("file.save-session", [this]() { doSaveSession(false); });
    auto* saveAsAction = fileMenu->addAction(tr("Save Session &As…"),
        this, [this]() { doSaveSession(true); });
    saveAsAction->setObjectName("menu.file.savesessionas");
    fileMenu->addAction(registryMenuAction("file.open-session", tr("&Open Session…"), "menu.file.opensession"));
    reg.bindRun("file.open-session", [this]() { doOpenSession(); });
    recentMenu_ = fileMenu->addMenu(tr("Recent Sessions"));
    recentMenu_->setObjectName("menu.file.recent");
    recentMenu_->setToolTipsVisible(true);   // each item's tooltip is its full path

    // Playlist open + recent list, parallel to the Session pair above.
    fileMenu->addSeparator();
    fileMenu->addAction(tr("Open &Playlist…"), this, [this]() { doOpenPlaylist(); })
        ->setObjectName("menu.file.openplaylist");
    recentPlaylistMenu_ = fileMenu->addMenu(tr("Recent Playlists"));
    recentPlaylistMenu_->setObjectName("menu.file.recentplaylists");
    recentPlaylistMenu_->setToolTipsVisible(true);

    // Attach the active frame's notes to a copy of its EXR.
    fileMenu->addSeparator();
    fileMenu->addAction(tr("Stamp Notes into EXR…"), this, [this]() {
        const QString out = QFileDialog::getSaveFileName(
            this, tr("Stamp Notes into EXR"), QString(), tr("OpenEXR (*.exr)"));
        if (out.isEmpty()) return;
        QString message;
        stampActiveFrameNotes(out, &message);
        statusBar()->showMessage(message, 8000);
    })->setObjectName("menu.file.stampnotes");

    fileMenu->addAction(tr("Export Review Summary…"), this, [this]() {
        QString filter;
        QString out = QFileDialog::getSaveFileName(
            this, tr("Export Review Summary"), QString(),
            tr("PDF (*.pdf);;Text (*.txt);;CSV (*.csv)"), &filter);
        if (out.isEmpty()) return;
        if (QFileInfo(out).suffix().isEmpty()) {
            out += filter.startsWith("Text") ? ".txt" : filter.startsWith("CSV") ? ".csv" : ".pdf";
        }
        ReviewSummaryStats stats;
        QString message;
        if (exportReviewSummary(out, &stats, &message)) {
            statusBar()->showMessage(message, 8000);
        } else {
            QMessageBox::warning(this, tr("Export Review Summary"), message);
        }
    })->setObjectName("menu.file.exportsummary");

    fileMenu->addAction(tr("Export Review Package…"), this, [this]() {
        ReviewPackageDialog_Qt dialog(
            [this](const QString& out, bool includeMedia, jefe::qt::package::ExportInput& input, QString* message) {
                return gatherPackageInput(out, includeMedia, input, message);
            },
            packageMediaBytes(), this);
        dialog.exec();
        if (!dialog.lastMessage().isEmpty()) statusBar()->showMessage(dialog.lastMessage(), 8000);
    })->setObjectName("menu.file.exportpackage");

    fileMenu->addAction(tr("Open Review Package…"), this, [this]() {
        const QString path = QFileDialog::getOpenFileName(this, tr("Open Review Package"), QString(),
                                                          tr("JefeCheck Review Package (*.jcreview)"));
        if (path.isEmpty()) return;
        PackageStats stats;
        QString message;
        if (!openReviewPackage(path, true, &stats, &message)) {
            QMessageBox::warning(this, tr("Open Review Package"), message);
            return;
        }
        statusBar()->showMessage(message, 8000);
        QStringList problems;
        if (!stats.missingMedia.isEmpty()) problems << tr("Media not found: %1").arg(stats.missingMedia.join(", "));
        if (!stats.missingFx.isEmpty()) problems << tr("FX not installed: %1").arg(stats.missingFx.join(", "));
        if (!stats.notesProblems.isEmpty()) problems << tr("Notes not merged:\n%1").arg(stats.notesProblems.join("\n"));
        if (!stats.lutsNotLoaded.isEmpty()) {
            problems << tr("LUTs not loaded (a different LUT with the same name is already loaded, "
                           "or the file could not be read): %1").arg(stats.lutsNotLoaded.join(", "));
        }
        if (!problems.isEmpty()) {
            QMessageBox::information(this, tr("Open Review Package"), problems.join("\n"));
        }
    })->setObjectName("menu.file.openpackage");

    // Rebuild both recent submenus each time the File menu opens.
    connect(fileMenu, &QMenu::aboutToShow, this, [this]() {
        rebuildRecentSessionsMenu();
        rebuildRecentPlaylistsMenu();
    });

    // Render… and Remote Session… live in the Window menu, not File.
    fileMenu->addSeparator();
    // Cmd+P and Cmd+, both open Preferences (one command, two keys): macOS's system Print handler
    // intercepts synthesized Cmd+P in some contexts (Appium / Mac2), so tests prefer Cmd+,.
    auto* prefsAction = registryMenuAction("file.preferences", "&Preferences…", "menu.file.preferences");
    fileMenu->addAction(prefsAction);
    reg.bindRun("file.preferences", [this]() {
        openPreferences();
    });
    // Suppress Qt's "Preferences..." auto-detection: it moves the action into the
    // macOS Application menu and steals Cmd+, .
    prefsAction->setMenuRole(QAction::NoRole);
    fileMenu->addSeparator();
    fileMenu->addAction(registryMenuAction("file.quit", "&Quit", "menu.file.quit"));
    reg.bindRun("file.quit", []() { QApplication::quit(); });

    auto* viewMenu = mb->addMenu("&View");
    viewMenu->setObjectName("menu.view");
    // Fullscreen toggle: F11 (cross-platform) + Cmd+Ctrl+F (macOS standard);
    // Cmd+F is conventionally Find on macOS.
    auto* fullscreenAction = registryMenuAction("view.toggle-fullscreen", "&Fullscreen", "menu.view.fullscreen");
    viewMenu->addAction(fullscreenAction);
    fullscreenAction->setCheckable(true);
    reg.bindRun("view.toggle-fullscreen", [this, fullscreenAction]() {
        if (isFullScreen()) {
            showNormal();
        } else {
            showFullScreen();
        }
        // Keep the checkmark in sync with the window state, which the macOS green
        // zoom button or system menu can also change.
        fullscreenAction->setChecked(isFullScreen());
    });
    viewMenu->addSeparator();
    // Histogram overlay (gfcPlate's in-viewport draggable sub-window): Ctrl+H on
    // the active quad, Ctrl+Alt+H on all plates.
    viewMenu->addAction(registryMenuAction("view.toggle-histogram", tr("Show &Histogram"), "menu.view.histogram"));
    viewMenu->addAction(registryMenuAction("view.toggle-histogram-all", tr("Show Histogram (All Plates)"),
                                           "menu.view.histogramall"));
    // Bare N toggles note-overlay visibility (a Global command: fires whichever widget has focus).
    auto* notesVisibleAction = registryMenuAction("view.toggle-note-overlay", tr("Show &Notes"),
                                                  "menu.view.notesvisible");
    viewMenu->addAction(notesVisibleAction);
    notesVisibleAction->setCheckable(true);
    notesVisibleAction->setChecked(jefe::qt::notesVisible());
    reg.bindRun("view.toggle-note-overlay", []() { jefe::qt::toggleNotesVisible(); });
    viewMenu->addSeparator();
    // Toggle actions for each dock. createDockWidget() exposes a built-in
    // toggleViewAction() that flips visibility and tracks state for us.
    auto rememberDockToggle = [viewMenu](QDockWidget* d) {
        if (!d) return;
        viewMenu->addAction(d->toggleViewAction());
    };
    // Filled in after buildDocks() runs, see below.
    (void)rememberDockToggle;

    // Status bar show/hide. Checkable, persisted in QSettings; the saved
    // state is applied to the status bar at startup just below.
    {
        QSettings settings;
        const bool visible =
            settings.value("UI/statusBarVisible", true).toBool();
        statusBar()->setVisible(visible);
        auto* sbAction = viewMenu->addAction(tr("Show Status &Bar"));
        sbAction->setObjectName("menu.view.statusbar");
        sbAction->setCheckable(true);
        sbAction->setChecked(visible);
        connect(sbAction, &QAction::toggled, this, [this](bool on) {
            statusBar()->setVisible(on);
            QSettings s;
            s.setValue("UI/statusBarVisible", on);
        });
    }

    // View → Plate Manager Shows: Active / Visible / All. The actions belong to the
    // Plate Manager (its context menu shows the same ones); buildDocks fills this in.
    plateModeMenu_ = viewMenu->addMenu(tr("Plate Manager Shows"));
    plateModeMenu_->setObjectName("menu.view.platemanager");

    // View → Color Correction Favorites: 5 save/load slots on the active plate. The items are
    // the registry's colour-favourite commands, so they show the keys (Shift+1-5 apply; save is
    // Control+Shift+1-5 on macOS, Ctrl+Shift+1-5 elsewhere). The save command also writes the
    // favourites file; the commandRan slot (ctor) shows the status message and refreshes.
    viewMenu->addSeparator();
    auto* ccFavMenu = viewMenu->addMenu(tr("Color Correction Favorites"));
    ccFavMenu->setObjectName("menu.view.ccfavorites");
    for (int i = 0; i < 5; ++i) {
        const QByteArray id = "color.cc-fav-save-" + QByteArray::number(i + 1);
        const QByteArray name = "menu.view.ccfav.save." + QByteArray::number(i);
        ccFavMenu->addAction(registryMenuAction(id.constData(), tr("Save to Slot %1").arg(i + 1), name.constData()));
    }
    ccFavMenu->addSeparator();
    for (int i = 0; i < 5; ++i) {
        const QByteArray id = "color.cc-fav-apply-" + QByteArray::number(i + 1);
        const QByteArray name = "menu.view.ccfav.load." + QByteArray::number(i);
        ccFavMenu->addAction(registryMenuAction(id.constData(), tr("Load Slot %1").arg(i + 1), name.constData()));
    }

    // Active-plate transforms. The all-plates variants (Shift+F, Alt+T, ...) are registry
    // commands with no menu item; the commandRan slot (ctor) repaints and refreshes the cards.
    viewMenu->addSeparator();
    viewMenu->addAction(registryMenuAction("plate.fit", tr("Fit to Screen"), "menu.view.fit"));
    viewMenu->addAction(registryMenuAction("plate.flip", tr("Flip Vertical"), "menu.view.flip"));
    viewMenu->addAction(registryMenuAction("plate.flop", tr("Flop Horizontal"), "menu.view.flop"));
    viewMenu->addAction(registryMenuAction("plate.text-mode", tr("Text Overlay Mode"), "menu.view.textmode"));
    viewMenu->addSeparator();
    viewMenu->addAction(registryMenuAction("plate.reset", tr("Reset Plate"), "menu.view.resetplate"));
    viewMenu->addAction(registryMenuAction("color.reset", tr("Reset Color Correction"), "menu.view.resetcc"));

    // Window: created empty between View and Help; populated in buildDocks() once the docks exist.
    windowMenu_ = mb->addMenu(tr("&Window"));
    windowMenu_->setObjectName("menu.window");

    auto* helpMenu = mb->addMenu("&Help");
    helpMenu->setObjectName("menu.help");
    helpMenu->addAction(registryMenuAction("help.manual", tr("User &Manual"), "menu.help.manual"));
    reg.bindRun("help.manual", []() {
        QDesktopServices::openUrl(QUrl(
            "https://github.com/danielgollas/jefecheck/blob/main/docs/manual.md"));
    });
    helpMenu->addAction(tr("&Quick Start Guide"), this, []() {
        QDesktopServices::openUrl(QUrl(
            "https://github.com/danielgollas/jefecheck/blob/main/docs/quick-start.md"));
    })->setObjectName("menu.help.quickstart");
    // Support goes to the GitHub issue tracker; there are no video tutorials to link.
    helpMenu->addAction(tr("&Report an Issue…"), this, []() {
        QDesktopServices::openUrl(QUrl(
            "https://github.com/danielgollas/jefecheck/issues"));
    })->setObjectName("menu.help.issues");
    helpMenu->addSeparator();
    // On-screen help overlay. Bare H is a Global command, so it fires
    // regardless of which widget or floating dock has focus.
    helpMenu->addAction(registryMenuAction("help.toggle-overlay", tr("Toggle On-Screen &Help"), "menu.help.onscreen"));
    helpMenu->addSeparator();
    auto* aboutAction = helpMenu->addAction("&About JefeCheck",
        this, [this]() {
            QMessageBox* box = makeAboutBox();
            box->exec();
            delete box;
        });
    aboutAction->setObjectName("menu.help.about");
    // Suppress Qt's macOS auto-promotion of "About …" into the application menu.
    aboutAction->setMenuRole(QAction::NoRole);

    auto* specsAction = helpMenu->addAction("&System Specs…",
        this, [this]() {
            // Modal read-only snapshot, captured once on first paintGL
            // (RenderBridge_Qt::onGLInit); before that it shows a "not yet captured" warning.
            MinSpecsDialog_Qt dlg(this);
            dlg.exec();
        });
    specsAction->setObjectName("menu.help.specs");
    specsAction->setMenuRole(QAction::NoRole);
}

int MainWindow_Qt::timelineMinWidth() const {
    // The Timeline's real floor is its explicit minimum width (360) when that exceeds the
    // layout's minimumSizeHint (~250); the hint alone let two cards claim width the
    // Timeline cannot give up, which widened the window.
    if (!timelinePanelWidget_) return 0;
    return std::max(timelinePanelWidget_->minimumWidth(), timelinePanelWidget_->minimumSizeHint().width());
}

void MainWindow_Qt::pinPlateDock(bool restoreWidth) {
    if (!plateDock_ || plateDock_->isFloating()) return;
    QTimer::singleShot(0, this, [this, restoreWidth]() { pinPlateDockNow(restoreWidth ? 2 : -1); });
}

void MainWindow_Qt::pinPlateDockNow(int retries) {
    if (!plateDock_ || plateDock_->isFloating()) return;
    const QSize hint = plateManagerWidget_->sizeHint();
    const Qt::DockWidgetArea area = dockWidgetArea(plateDock_);
    if (area == Qt::LeftDockWidgetArea || area == Qt::RightDockWidgetArea) {
        resizeDocks({plateDock_}, {hint.width()}, Qt::Horizontal);
        return;
    }
    resizeDocks({plateDock_}, {hint.height()}, Qt::Vertical);
    if (retries < 0) return;   // height only: a reflow must not undo a separator the user dragged
    // A row may shrink below its width (so the window can narrow); give it the full width
    // back when there is room, taking it from a Timeline beside it. resizeDocks spreads the
    // pair's total by weight, so pass exact widths that add up to what the two hold now.
    if (!timelineDock_ || !timelineDock_->isVisible() || timelineDock_->isFloating() ||
        dockWidgetArea(timelineDock_) != area) {
        resizeDocks({plateDock_}, {hint.width()}, Qt::Horizontal);
        return;
    }
    const int pair = plateDock_->width() + timelineDock_->width();
    const int plateW = std::min(hint.width(), pair - timelineMinWidth());
    if (plateW <= plateDock_->width()) return;
    resizeDocks({plateDock_, timelineDock_}, {plateW, pair - plateW}, Qt::Horizontal);
    // Mid-transition the two widths can be stale (their sum off the real strip), so the
    // result lands a few px short; look again next tick.
    if (retries > 0)
        QTimer::singleShot(0, this, [this, retries]() { pinPlateDockNow(retries - 1); });
}

void MainWindow_Qt::buildDocks() {
    // Plate Manager — bottom-left of the bottom dock area.
    plateDock_ = new QDockWidget("Plate Manager", this);
    plateDock_->setObjectName("dock.platemanager");
    plateDock_->setAccessibleName("Plate Manager dock");
    plateManagerWidget_ = new PlateManager_Qt(plateDock_);
    plateDock_->setWidget(plateManagerWidget_);
    plateDock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    // Custom title bar: close/float buttons, title, and the viewport mini-map at the right
    // (the panel has no header row). It also replaces the frame title when floating.
    plateDock_->setTitleBarWidget(new PlateDockTitleBar_Qt(plateDock_, plateManagerWidget_->miniMap()));
    if (plateModeMenu_)
        for (QAction* a : plateManagerWidget_->modeActions()) plateModeMenu_->addAction(a);
    addDockWidget(Qt::BottomDockWidgetArea, plateDock_);

    // Mirror viewport-driven plate edits back into the plate cards. Queued so the slot runs after mouseMoveEvent returns and posts coalesce;
    // mouseReleaseEvent fires it so inactive cards and the FX panel get their one-shot sync.
    connect(viewport_, &GlViewport_Qt::plateStateChanged,
            plateManagerWidget_, &PlateManager_Qt::refreshAllCards,
            Qt::QueuedConnection);

    // Lightweight per-frame drag signal: refreshes only the dragged plate's four
    // transform spinboxes (queued so it doesn't block mouseMoveEvent).
    connect(viewport_, &GlViewport_Qt::plateTransformChanged,
            plateManagerWidget_, &PlateManager_Qt::refreshPlateTransform,
            Qt::QueuedConnection);

    // Sibling of plateTransformChanged for the W/E/Q/D/S color-correction drags:
    // refreshes only the BCS/gamma/exposure spinboxes on the affected plate.
    connect(viewport_, &GlViewport_Qt::plateColorChanged,
            plateManagerWidget_, &PlateManager_Qt::refreshPlateColor,
            Qt::QueuedConnection);

    // The Plate Manager fixes its size to the card grid, so beside the Timeline QMainWindow pads it to the taller neighbor;
    // pinPlateDock() pulls the shared extent down to the sizeHint. Deferred a tick so the sizeHint is post-arrange.
    // Shape follows the dock edge: left/right gives the narrow-tall column,
    // top/bottom the wide-short row, floating the viewport-shaped map.
    auto shapeForArea = [](Qt::DockWidgetArea area) {
        return (area == Qt::LeftDockWidgetArea || area == Qt::RightDockWidgetArea)
                   ? jefe::platelayout::DockShape::Column : jefe::platelayout::DockShape::Row;
    };
    connect(plateDock_, &QDockWidget::dockLocationChanged,
            plateManagerWidget_, [this, shapeForArea](Qt::DockWidgetArea area) {
                // Floating also reports a location change (no area); topLevelChanged owns that case.
                if (area == Qt::NoDockWidgetArea || plateDock_->isFloating()) return;
                plateManagerWidget_->setDockShape(shapeForArea(area));
                pinPlateDock();
                updatePlateRowBudget(true);
            });
    // Re-docking into the area it left does not always emit dockLocationChanged,
    // so the shape is re-read from the area here too.
    connect(plateDock_, &QDockWidget::topLevelChanged,
            plateManagerWidget_, [this, shapeForArea](bool floating) {
                if (floating) {
                    plateManagerWidget_->setDockShape(jefe::platelayout::DockShape::Floating);
                } else {
                    plateManagerWidget_->setDockShape(shapeForArea(dockWidgetArea(plateDock_)));
                    pinPlateDock();
                }
                updatePlateRowBudget(true);
            });
    // A new arrangement changes the panel's extent: a floating dock resizes its
    // window to it (shrinking too, e.g. 2x2 -> 1x1), a docked one re-pins its
    // strip. Deferred a tick so the sizeHint is the settled one (§11).
    connect(plateManagerWidget_, &PlateManager_Qt::arrangementChanged, this, [this]() {
        // A reflow that came from the panel's own resize (the user squeezing or widening the
        // dock) re-pins only the height, so the drag sticks; any other reflow (layout, mode,
        // budget) also gives the row its full width back when there is room.
        if (!plateDock_->isFloating()) {
            const bool fromResize = plateManagerWidget_->lastReflowFromResize();
            // A resize reflow while the window kept its width is the user dragging the separator.
            rowSqueezedByUser_ = fromResize && width() == budgetWindowW_;
            pinPlateDock(!fromResize);
            return;
        }
        QTimer::singleShot(0, this, [this]() {
            if (plateDock_ && plateDock_->isFloating()) plateDock_->adjustSize();
        });
    });
    // Initial edge is Bottom => row.
    plateManagerWidget_->setDockShape(jefe::platelayout::DockShape::Row);
    pinPlateDock();

    // Timeline + Transport — bottom-right; split alongside the plate dock.
    timelineDock_ = new QDockWidget("Timeline", this);
    timelineDock_->setObjectName("dock.timeline");
    timelineDock_->setAccessibleName("Timeline dock");
    timelinePanelWidget_ = new TimelinePanel_Qt(timelineDock_);
    timelineDock_->setWidget(timelinePanelWidget_);
    {
        auto& reg = jefe::shortcuts::Registry::instance();
        reg.bindRun("timeline.zoom-in", [this] { timelinePanelWidget_->zoomStep(1.5); });
        reg.bindRun("timeline.zoom-out", [this] { timelinePanelWidget_->zoomStep(1.0 / 1.5); });
        reg.bindRun("timeline.zoom-fit", [this] { timelinePanelWidget_->zoomToFit(); });
        reg.bindRun("timeline.zoom-inout", [this] { timelinePanelWidget_->zoomToInOut(); });
    }
    timelineDock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    addDockWidget(Qt::BottomDockWidgetArea, timelineDock_);

    // Place the timeline to the right of the plate manager so they share the
    // bottom strip side-by-side.
    splitDockWidget(plateDock_, timelineDock_, Qt::Horizontal);
    // The Timeline beside or away from the Plate Manager changes the row budget.
    connect(timelineDock_, &QDockWidget::dockLocationChanged, this, [this]() { updatePlateRowBudget(true); });
    connect(timelineDock_, &QDockWidget::topLevelChanged, this, [this]() { updatePlateRowBudget(true); });
    // Floating, the Timeline is its own window and its scrubber/tracks need focus for Player
    // keys; docked, the viewport keeps focus (TimelinePanel_Qt::setTakesKeyFocus).
    auto timelineFocus = [this](bool floating) {
        timelinePanelWidget_->setTakesKeyFocus(floating);
        if (!floating && (timelinePanelWidget_->scrubber()->hasFocus() ||
                          timelinePanelWidget_->tracks()->hasFocus()))
            viewport_->setFocus(Qt::OtherFocusReason);
    };
    connect(timelineDock_, &QDockWidget::topLevelChanged, this, timelineFocus);
    timelineFocus(timelineDock_->isFloating());
    connect(timelineDock_, &QDockWidget::visibilityChanged, this, [this]() { updatePlateRowBudget(true); });
    updatePlateRowBudget(true);

    // LUTs — right side.
    lutDock_ = new QDockWidget("LUTs", this);
    lutDock_->setObjectName("dock.luts");
    lutDock_->setAccessibleName("LUT browser dock");
    lutPanelWidget_ = new LUTPanel_Qt(lutDock_);
    lutPanelWidget_->setMinimumWidth(240);
    lutDock_->setWidget(lutPanelWidget_);
    lutDock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    addDockWidget(Qt::RightDockWidgetArea, lutDock_);

    // FX dock on the left so it doesn't compete with the LUT dock and value text propagates to AX
    // (Mac's AX bridge can elide AXValue for 0-sized labels in tab-overflowed docks). See developer_notes §23.
    fxParamsDock_ = new QDockWidget("FX", this);
    fxParamsDock_->setObjectName("dock.fxparams");
    fxParamsDock_->setAccessibleName("FX parameters dock");
    fxParamPanelWidget_ = new FXParamPanel_Qt(fxParamsDock_);
    fxParamsDock_->setWidget(fxParamPanelWidget_);
    fxParamsDock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    // Both dimensions needed: left-area docks default to zero height when no other dock claims the area, collapsing the scroll viewport and pruning editors from the Mac AX tree.
    // The width floor keeps the per-FX header fully visible.
    fxParamPanelWidget_->setMinimumWidth(240);
    fxParamPanelWidget_->setMinimumHeight(240);
    addDockWidget(Qt::LeftDockWidgetArea, fxParamsDock_);

    // Playlist: left side, split below FX Params. Tabifying with FX Params destabilized the AX bridge's view of the editors
    // (Mac2 couldn't resolve fxparams.fx0.param.*.spin), so split instead.
    playlistDock_ = new QDockWidget("Playlist", this);
    playlistDock_->setObjectName("dock.playlist");
    playlistDock_->setAccessibleName("Playlist dock");
    playlistPanelWidget_ = new PlaylistPanel_Qt(playlistDock_);
    playlistDock_->setWidget(playlistPanelWidget_);
    playlistDock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    playlistPanelWidget_->setMinimumWidth(220);   // width only: a set minimum height would override the wrapped rows' height
    addDockWidget(Qt::LeftDockWidgetArea, playlistDock_);
    splitDockWidget(fxParamsDock_, playlistDock_, Qt::Vertical);

    // Remote Session dock, tabified with LUTs on the right; remoteDialog_ is the widget the network pump refreshes.
    remoteDock_ = new QDockWidget("Remote Session", this);
    remoteDock_->setObjectName("dock.remote");
    remoteDock_->setAccessibleName("Remote session dock");
    remoteDialog_ = new RemoteDialog_Qt(remoteDock_);
    remoteDock_->setWidget(remoteDialog_);
    remoteDock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    remoteDialog_->setMinimumWidth(300);
    addDockWidget(Qt::RightDockWidgetArea, remoteDock_);
    if (lutDock_) tabifyDockWidget(lutDock_, remoteDock_);
    remoteDock_->hide();   // hidden until the user opens it from a menu

    // Notes dock, right side. Qt tabifies it with the LUT (and hidden Remote) group instead of honoring a plain vertical split, so request that explicitly;
    // toggleViewAction()'s raise() brings its tab forward on F7.
    notesDock_ = new QDockWidget("Notes", this);
    notesDock_->setObjectName("dock.notes");
    notesDock_->setAccessibleName("Notes dock");
    notesPanelWidget_ = new NotesPanel_Qt(notesDock_);
    notesDock_->setWidget(notesPanelWidget_);
    notesDock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    notesPanelWidget_->setMinimumWidth(220);
    addDockWidget(Qt::RightDockWidgetArea, notesDock_);
    if (lutDock_) tabifyDockWidget(lutDock_, notesDock_);

    // Refresh the FX param panel on viewport-driven plate edits (this also
    // catches active-plate changes). Queued to stay off the mouseMove hot path.
    connect(viewport_, &GlViewport_Qt::plateStateChanged,
            fxParamPanelWidget_, &FXParamPanel_Qt::refresh,
            Qt::QueuedConnection);
    // Repaint the viewport when the FX panel mutates the active plate's stack;
    // the idle playback tick skips repaints, so it would otherwise not show.
    connect(fxParamPanelWidget_, &FXParamPanel_Qt::viewportRepaintRequested,
            this, [this]() { if (viewport_) viewport_->update(); });

    // Same two triggers as the FX panel: an active-plate switch refreshes the
    // Notes dock, and its actions (jump/lock/unlock/remove) request a repaint.
    connect(viewport_, &GlViewport_Qt::plateStateChanged,
            notesPanelWidget_, &NotesPanel_Qt::refresh,
            Qt::QueuedConnection);
    connect(notesPanelWidget_, &NotesPanel_Qt::viewportRepaintRequested,
            this, [this]() { if (viewport_) viewport_->update(); });

    // Populate the Window menu now that docks exist: each panel contributes its registry command (an F-key), a
    // checkable action mirroring the dock's toggleViewAction(); "show" also raises the dock to the front of its tab group.
    if (windowMenu_) {
        auto& reg = jefe::shortcuts::Registry::instance();
        // The registry action mirrors the dock's toggleViewAction(): its run triggers that
        // action, and its checkmark follows the dock's visibility.
        auto addDockToggle = [this, &reg](QDockWidget* dock, const char* id, const char* objName) {
            if (!dock) return;
            QAction* toggle = dock->toggleViewAction();
            QAction* a = registryMenuAction(id, dock->windowTitle(), objName);
            a->setCheckable(true);
            a->setChecked(toggle->isChecked());
            connect(toggle, &QAction::toggled, a, &QAction::setChecked);
            connect(dock, &QDockWidget::windowTitleChanged, a, &QAction::setText);
            reg.bindRun(id, [toggle]() { toggle->trigger(); });
            // Bringing a hidden/tabbed dock back should also raise it forward.
            connect(toggle, &QAction::toggled, this,
                    [dock](bool on) { if (on) dock->raise(); });
            windowMenu_->addAction(a);
        };
        addDockToggle(plateDock_,    "panels.toggle-plate-manager", "menu.window.platemanager");
        addDockToggle(fxParamsDock_, "panels.toggle-fx",            "menu.window.fxparams");
        addDockToggle(lutDock_,      "panels.toggle-luts",          "menu.window.lut");
        addDockToggle(notesDock_,    "panels.toggle-notes",         "menu.window.notes");
        addDockToggle(timelineDock_, "panels.toggle-timeline",      "menu.window.timeline");
        addDockToggle(playlistDock_, "panels.toggle-playlist",      "menu.window.playlist");

        windowMenu_->addSeparator();
        // Remote Session… (F5): the modeless persistent dock, lazy-created;
        // show()/raise() brings it forward.
        windowMenu_->addAction(registryMenuAction("panels.open-remote", tr("Remote Session…"), "menu.window.remote"));
        reg.bindRun("panels.open-remote", [this]() {
            if (remoteDock_) { remoteDock_->show(); remoteDock_->raise(); }
            if (remoteDialog_) remoteDialog_->refreshConnectionState();
        });
        // Render… (F6): modal RenderDialog_Qt.
        windowMenu_->addAction(registryMenuAction("panels.open-render", tr("Render…"), "menu.window.render"));
        reg.bindRun("panels.open-render", [this]() {
            RenderDialog_Qt dlg(this);
            dlg.exec();
        });
        windowMenu_->addSeparator();
        windowMenu_->addAction(registryMenuAction("panels.hide-controls", tr("Hide Controls"), "menu.window.hidecontrols"));
        reg.bindRun("panels.hide-controls", [this]() { toggleHideControls(); });
#ifdef Q_OS_MACOS
        // The standard macOS Window-menu commands, so the title promises nothing we lack.
        // Qt::CTRL is Cmd on macOS.
        windowMenu_->addSeparator();
        windowMenu_->addAction(registryMenuAction("panels.minimize", tr("Minimize"), "menu.window.minimize"));
        reg.bindRun("panels.minimize", [this]() { showMinimized(); });
        windowMenu_->addAction(tr("Zoom"), this, [this]() {
            if (isMaximized()) showNormal(); else showMaximized();
        })->setObjectName("menu.window.zoom");
        windowMenu_->addAction(tr("Bring All to Front"), this, []() {
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (!w->isVisible()) continue;
                w->raise();
                w->activateWindow();
            }
        })->setObjectName("menu.window.bringalltofront");
#endif
    }
}

void MainWindow_Qt::showRemoteUiPreview(bool knocking) {
    if (remoteDock_) { remoteDock_->show(); remoteDock_->raise(); }
    if (!remoteDialog_) return;
    if (knocking) remoteDialog_->applyUiPreviewKnocking();
    else          remoteDialog_->applyUiPreview();
}

void MainWindow_Qt::autoCloudHost() {
    if (remoteDock_) { remoteDock_->show(); remoteDock_->raise(); }
    if (remoteDialog_) remoteDialog_->clickHostOnCloud();
}

void MainWindow_Qt::autoCloudJoin(const QString& code) {
    if (remoteDock_) { remoteDock_->show(); remoteDock_->raise(); }
    if (remoteDialog_) remoteDialog_->clickJoinWithCode(code);
}

QWidget* MainWindow_Qt::remotePanelWidget() const {
    return remoteDialog_;
}

int MainWindow_Qt::autoAdmitPending() {
    if (remoteDialog_ == nullptr) return 0;
    int pressed = 0;
    const auto buttons = remoteDialog_->findChildren<QPushButton*>();
    for (QPushButton* b : buttons) {
        if (b->objectName().endsWith(QStringLiteral(".admit"))) {
            b->click();
            ++pressed;
        }
    }
    return pressed;
}

QString MainWindow_Qt::cloudSessionCode() const {
    return QString::fromStdString(jefe::qt::remoteSessionCode());
}

void MainWindow_Qt::onRemoteStateApplied() {
    if (remoteDialog_) remoteDialog_->refreshConnectionState();
    // pumpNetwork() also drains inbound note add/remove/lock events into
    // the review store; refresh the dock so a remote peer's markup shows up.
    if (notesPanelWidget_) notesPanelWidget_->refresh();
    // A peer can change the viewport layout (gfcnetworkclient sets the framing
    // mode); costs a few int compares when nothing changed.
    if (plateManagerWidget_) plateManagerWidget_->syncToViewport();
}

int MainWindow_Qt::plateRowBudget() const {
    if (!plateDock_ || !timelineDock_ || !timelinePanelWidget_) return width();
    if (plateDock_->isFloating() || timelineDock_->isFloating() || timelineDock_->isHidden() ||
        dockWidgetArea(timelineDock_) != dockWidgetArea(plateDock_))
        return width();
    // Same area: side by side when their vertical extents overlap (stacked docks don't).
    const QRect p = plateDock_->geometry(), t = timelineDock_->geometry();
    const bool sideBySide = p.top() < t.bottom() && t.top() < p.bottom();
    if (!sideBySide) return width();
    return width() - (timelineMinWidth() + jefe::qt::ui::kGap);
}

void MainWindow_Qt::updatePlateRowBudget(bool dockMoved) {
    // Dock geometry settles a tick after a move or a resize (§11). A burst of resize events
    // schedules one update.
    budgetDockMoved_ = budgetDockMoved_ || dockMoved;
    if (budgetUpdatePending_) return;
    budgetUpdatePending_ = true;
    QTimer::singleShot(0, this, [this]() {
        budgetUpdatePending_ = false;
        const bool moved = budgetDockMoved_;
        budgetDockMoved_ = false;
        if (!plateManagerWidget_) return;
        const int before = plateManagerWidget_->budgetCols();
        plateManagerWidget_->setRowBudget(plateRowBudget());
        budgetWindowW_ = width();
        // Give a row its full width back when the dock moved, when the window's budget now holds
        // a different number of columns, or when the window (not the user) squeezed it; a plain
        // resize keeps a separator the user dragged. Nothing to do when it is already full.
        const bool wanted = moved || plateManagerWidget_->budgetCols() != before || !rowSqueezedByUser_;
        if (wanted && plateDock_ && plateDock_->width() < plateManagerWidget_->sizeHint().width()) pinPlateDock(true);
    });
}

void MainWindow_Qt::resizeEvent(QResizeEvent* e) {
    QMainWindow::resizeEvent(e);
    updatePlateRowBudget();
}

void MainWindow_Qt::restoreLayout() {
    QSettings s;
    bool restored = false;
    if (s.contains(kSettingsGeometry)) {
        restoreGeometry(s.value(kSettingsGeometry).toByteArray());
    }
    if (s.contains(kSettingsState)) {
        restored = restoreState(s.value(kSettingsState).toByteArray());
    }
    if (!restored) {
        // First-launch defaults: shrink the bottom dock strip to its minimum (Qt otherwise splits vertical space ~half/half);
        // run after the event loop starts so docks have real geometry.
        QMetaObject::invokeMethod(this, [this]() {
            // Exact sizes summing to the strip: resizeDocks spreads a list's total by weight.
            const int plateW = plateManagerWidget_->sizeHint().width();
            resizeDocks({plateDock_, timelineDock_}, {plateW, std::max(1, width() - plateW)},
                        Qt::Horizontal);
            resizeDocks({plateDock_}, {plateDock_->minimumHeight()}, Qt::Vertical);
        }, Qt::QueuedConnection);
    }
}

void MainWindow_Qt::doSaveSession(bool forceDialog) {
    QString path = currentSessionPath_;
    if (forceDialog || path.isEmpty()) {
        path = QFileDialog::getSaveFileName(this, tr("Save Session"),
                   path.isEmpty() ? QString() : path,
                   tr("JefeCheck Session (*.jcs)"));
        if (path.isEmpty()) return;
    }
    if (jefe::qt::saveSession(path.toStdString())) {
        currentSessionPath_ = path;
        updateSessionTitle();
        statusBar()->showMessage(
            tr("Saved session: %1").arg(QFileInfo(path).fileName()), 4000);
    } else {
        QMessageBox::warning(this, tr("Save Session"),
                             tr("Could not save the session."));
    }
}

void MainWindow_Qt::doOpenSession() {
    const QString path = QFileDialog::getOpenFileName(this, tr("Open Session"),
                             QString(), tr("JefeCheck Session (*.jcs)"));
    if (path.isEmpty()) return;
    openSessionPath(path);
}

void MainWindow_Qt::openSessionPath(const QString& path) {
    if (!viewport_) return;
    viewport_->makeCurrent();          // loadSession uploads preview textures
    const bool ok = jefe::qt::loadSession(path.toStdString());
    if (ok) jefe::qt::startLoadingAllTracks();   // loadSession restores params +
                                                 // a preview but doesn't kick the
                                                 // full decode — do it (= "Load All")
    viewport_->doneCurrent();
    if (ok) {
        currentSessionPath_ = path;
        packageTitle_.clear();
        updateSessionTitle();
        refreshAfterSessionLoad();
        statusBar()->showMessage(
            tr("Opened session: %1").arg(QFileInfo(path).fileName()), 4000);
    } else {
        QMessageBox::warning(this, tr("Open Session"),
                             tr("Could not open the session."));
    }
}

void MainWindow_Qt::refreshAfterSessionLoad() {
    // loadSession sets plate/track params synchronously but sequences re-decode asynchronously:
    // refresh the not-per-tick widgets now AND shortly after.
    auto refresh = [this]() {
        if (plateManagerWidget_)   plateManagerWidget_->refreshAllCards();
        if (lutPanelWidget_)       lutPanelWidget_->refreshList();
        if (timelinePanelWidget_)  timelinePanelWidget_->refreshFromPlayback();
        if (layoutStatusLabel_)    // the session sets the layout; keep the status bar honest
            layoutStatusLabel_->setText(QStringLiteral("Layout: %1").arg(layoutName(jefe::qt::getFramingMode())));
        // Deliberately inside the deferred lambda: this path decodes asynchronously, so the first call can run
        // before the preview frame exists; the 250/750ms repeats below catch it.
        refreshNotesForLoadedMedia();
        if (viewport_)             viewport_->update();
    };
    refresh();
    QTimer::singleShot(250, this, refresh);
    QTimer::singleShot(750, this, refresh);
}

void MainWindow_Qt::rebuildRecentSessionsMenu() {
    if (!recentMenu_) return;
    recentMenu_->clear();
    const auto recents = jefe::qt::getRecentSessions();
    bool any = false;
    for (auto it = recents.rbegin(); it != recents.rend(); ++it) {  // newest first
        const QString p = QString::fromStdString(*it);
        if (!QFileInfo::exists(p)) continue;                        // prune missing
        any = true;
        QAction* a = recentMenu_->addAction(QFileInfo(p).fileName());
        a->setToolTip(p);
        connect(a, &QAction::triggered, this, [this, p]() { openSessionPath(p); });
    }
    if (!any) recentMenu_->addAction(tr("No Recent Sessions"))->setEnabled(false);
}

void MainWindow_Qt::rebuildRecentPlaylistsMenu() {
    if (!recentPlaylistMenu_) return;
    recentPlaylistMenu_->clear();
    const auto recents = jefe::qt::getRecentPlaylists();
    bool any = false;
    for (auto it = recents.rbegin(); it != recents.rend(); ++it) {  // newest first
        const QString p = QString::fromStdString(*it);
        if (!QFileInfo::exists(p)) continue;                        // prune missing
        any = true;
        QAction* a = recentPlaylistMenu_->addAction(QFileInfo(p).fileName());
        a->setToolTip(p);
        connect(a, &QAction::triggered, this, [this, p]() { openPlaylistPath(p); });
    }
    if (!any) recentPlaylistMenu_->addAction(tr("No Recent Playlists"))->setEnabled(false);
}

void MainWindow_Qt::openPlaylistPath(const QString& path) {
    // loadPlaylistFile clears + reloads the playlist and pushes the path onto
    // the recent-playlists list (bridge). Refresh the panel and surface it.
    jefe::qt::loadPlaylistFile(path.toStdString());
    if (playlistPanelWidget_) playlistPanelWidget_->refreshList();
    if (playlistDock_) { playlistDock_->show(); playlistDock_->raise(); }
    statusBar()->showMessage(
        tr("Opened playlist: %1").arg(QFileInfo(path).fileName()), 4000);
}

void MainWindow_Qt::doOpenPlaylist() {
    QSettings s;
    // Reuse the Playlist panel's last-directory key so menu + panel agree.
    const QString seed = s.value("Playlist/lastAddDir").toString();
    const QString chosen = QFileDialog::getOpenFileName(
        this, tr("Open Playlist"), seed,
        tr("JefeCheck playlist (*.jpl);;All files (*)"));
    if (chosen.isEmpty()) return;
    s.setValue("Playlist/lastAddDir", QFileInfo(chosen).absolutePath());
    openPlaylistPath(chosen);
}

int MainWindow_Qt::runHeadlessVideoTest(const QString& dir) {
    if (!viewport_) return 0;
    const int from = jefe::qt::getFromFrame();
    const int to   = jefe::qt::getToFrame();
    const QString tmp = QDir(QDir::tempPath()).filePath("jefecheck_vidtest_frames");
    QDir(tmp).removeRecursively();
    QDir().mkpath(tmp);

    viewport_->makeCurrent();
    for (int f = from; f <= to; ++f) {
        jefe::qt::RenderParams p;
        p.quadrant = 0; p.format = 5; p.formatString = "png";
        p.from = f; p.to = f; p.padding = 4; p.scale = 1.0f;
        p.path = tmp.toStdString(); p.prefix = "f_";
        jefe::qt::triggerSyncRender(p);
    }
    viewport_->doneCurrent();

    VideoEncoder_Qt enc;
    VideoEncoder_Qt::Params ep;
    ep.framePattern = tmp + "/f_%04d.png";
    ep.startNumber  = from;
    ep.frameCount   = to - from + 1;
    ep.fps          = 24;
    ep.codec        = VideoEncoder_Qt::Codec::H264;
    ep.quality      = 80;
    ep.outFile      = QDir(dir).filePath("videotest.mp4");

    QEventLoop loop;
    int result = 0;
    QObject::connect(&enc, &VideoEncoder_Qt::finished, &loop,
                     [&](bool ok, const QString& msg) {
        result = ok ? 1 : 0;
        printf("VIDEO-TEST: %s%s\n", ok ? "OK " : "FAILED: ",
               ok ? ep.outFile.toLocal8Bit().constData()
                  : msg.toLocal8Bit().constData());
        fflush(stdout);
        loop.quit();
    });
    enc.start(ep);
    loop.exec();
    QDir(tmp).removeRecursively();
    return result;
}

void MainWindow_Qt::toggleHideControls() {
    // Hide/show the menu bar, status bar and all docks so only the viewport
    // remains; the Ctrl+Alt+F registry action lives on the main window, so it still fires while hidden.
    controlsHidden_ = !controlsHidden_;
    const bool vis = !controlsHidden_;
    menuBar()->setVisible(vis);
    statusBar()->setVisible(vis);
    const QList<QDockWidget*> docks = findChildren<QDockWidget*>();
    for (QDockWidget* d : docks) d->setVisible(vis);
}

int MainWindow_Qt::runHeadlessRenderTest(const QString& dir) {
    if (!viewport_) return 0;
    // Exercise every output format so the smoke test covers both the
    // 8-bit (JPEG/PNG/TIFF/TGA/BMP) and float/half (EXR) saver paths.
    struct Fmt { int format; const char* ext; };
    static const Fmt kFmts[] = {
        {0, "jpg"}, {1, "exr"}, {2, "tif"},
        {3, "tga"}, {4, "bmp"}, {5, "png"},
    };
    // Plates must show their tracks' content or every render draws nothing and lands no file while still counting frames
    // (a headless run with the Load Window off needs this said explicitly, as --cc-test and --fx-test do).
    jefe::qt::setAllPlatesShowPreview(true);
    const int frame = jefe::qt::getCurrentFrame();
    int total = 0;
    viewport_->makeCurrent();
    for (const auto& f : kFmts) {
        jefe::qt::RenderParams p;
        p.quadrant     = 0;
        p.format       = f.format;
        p.formatString = f.ext;
        p.from         = frame;
        p.to           = frame;
        p.padding      = 4;
        p.scale        = 1.0f;
        p.path         = dir.toStdString();
        p.prefix       = QString("rendertest_%1_").arg(f.ext).toStdString();
        total += jefe::qt::triggerSyncRender(p);
    }
    // Extra low-quality JPEG so the quality plumbing is observable: this
    // file should be markedly smaller than rendertest_jpg_*.jpg above.
    {
        jefe::qt::RenderParams p;
        p.quadrant     = 0;
        p.format       = 0;      // JPEG
        p.formatString = "jpg";
        p.from         = frame;
        p.to           = frame;
        p.padding      = 4;
        p.scale        = 1.0f;
        p.path         = dir.toStdString();
        p.prefix       = "rendertest_jpglowq_";
        p.jpegQuality  = 5;
        total += jefe::qt::triggerSyncRender(p);
    }
    // Full in/out sequence as a numbered PNG run (seq_0001.png …) so the
    // multi-frame render path is exercised, not just one frame in N formats.
    {
        jefe::qt::RenderParams p;
        p.quadrant     = 0;
        p.format       = 5;      // PNG
        p.formatString = "png";
        p.from         = jefe::qt::getFromFrame();
        p.to           = jefe::qt::getToFrame();
        p.padding      = 4;
        p.scale        = 1.0f;
        p.path         = dir.toStdString();
        p.prefix       = "seq_";
        const int n = jefe::qt::triggerSyncRender(p);
        printf("RENDER-TEST seq: %d frame(s) [%d..%d]\n", n, p.from, p.to);
        fflush(stdout);
        total += n;
    }
    viewport_->doneCurrent();
    return total;
}

int MainWindow_Qt::runHeadlessFXTest(const QString& imagePath) {
    if (!viewport_) {
        printf("FX-TEST FAIL: no viewport\n");
        fflush(stdout);
        return 2;
    }

    // 1. Load the image into plate 0 and make it the active plate, so
    // addFXToActivePlate() targets the plate the renderer reads from.
    loadFileIntoPlate(0, imagePath);
    jefe::qt::setActivePlate(0);

    // A single still only populates each track's preview frame: put every plate in showPreview mode
    // or the render path sees an unloaded frame and writes nothing.
    jefe::qt::setAllPlatesShowPreview(true);

    // FX parameter metadata reaches the UI (style, soft range, label colour).
    if (!jefe::qt::fxMetaSelfTest()) {
        printf("FX-TEST FAIL: FX-META self-test failed\n");
        fflush(stdout);
        return 5;
    }

    // FX instance ids: copies, reorders and save/load keep parameter references.
    if (!jefe::qt::fxParamIdentitySelfTest()) {
        printf("FX-TEST FAIL: FX-ID self-test failed\n");
        fflush(stdout);
        return 6;
    }

    const QString outDir = QDir::tempPath() + "/jefecheck_fxtest";
    QDir().mkpath(outDir);

    // Render one PNG of plate 0's current frame via the same triggerSyncRender
    // path as the Render dialog; returns the absolute path written.
    auto renderOne = [&](const char* prefix) -> QString {
        jefe::qt::RenderParams p;
        p.quadrant     = 0;
        p.format       = 5;        // PNG (8-bit FBO)
        p.formatString = "png";
        const int frame = jefe::qt::getCurrentFrame();
        p.from = frame;
        p.to   = frame;
        p.padding = 4;
        p.scale   = 1.0f;
        p.path    = outDir.toStdString();
        p.prefix  = prefix;
        const QString fname =
            QString::fromStdString(jefe::qt::previewRenderFilename(p));
        // triggerSyncRender → renderPlate → gfcPlate::draw issues GL calls,
        // so the viewport context must be current (we're outside paintGL).
        viewport_->makeCurrent();
        jefe::qt::triggerSyncRender(p);
        viewport_->doneCurrent();
        return fname;
    };

    // On-screen capture: grabFramebuffer() forces paintGL, the real forRender=false draw() path (unlike renderOne()'s FBO readback).
    // Reports the mean channel value so a black screen is obvious.
    auto screenStats = [&](const char* tag) {
        QImage img = viewport_->grabFramebuffer();
        if (img.isNull()) { printf("FX-SCREEN %s: grab null\n", tag); fflush(stdout); return; }
        img = img.convertToFormat(QImage::Format_RGBA8888);
        double sum = 0.0; long long n = 0;
        for (int y = 0; y < img.height(); ++y) {
            const uchar* r = img.constScanLine(y);
            for (int x = 0; x < img.width() * 4; ++x) { sum += r[x]; ++n; }
        }
        printf("FX-SCREEN %s: meanChannel=%.3f (0-255) over %dx%d\n",
               tag, n ? sum / double(n) : 0.0, img.width(), img.height());
        fflush(stdout);
    };

    // 2. Baseline render (empty FX stack; forRender still routes through
    // draw3DrectWithFX as a pass-through).
    const QString beforePath = renderOne("fxtest_before_");
    printf("FX-SCREEN: --- grab BEFORE adding FX ---\n"); fflush(stdout);
    screenStats("before-fx");

    // 3. Add a visually-obvious FX through the same bridge call the UI uses:
    // Flip Horizontal is parameterless and mirrors the input unmistakably.
    const std::vector<std::string> names = jefe::qt::getAvailableFXNames();
    int fxIndex = -1;
    for (int i = 0; i < (int)names.size(); ++i) {
        if (names[i].find("Flip Horizontal") != std::string::npos) {
            fxIndex = i;
            break;
        }
    }
    if (fxIndex < 0) {
        printf("FX-TEST FAIL: 'Flip Horizontal' FX not found among %zu loaded FX\n",
               names.size());
        fflush(stdout);
        return 3;
    }
    jefe::qt::addFXToActivePlate(fxIndex);
    const int stackN = (int)jefe::qt::getFXStackOnPlate(0).size();
    printf("FX-TEST: added FX index %d (\"%s\"); plate 0 stack size now %d\n",
           fxIndex, names[fxIndex].c_str(), stackN);
    fflush(stdout);

    printf("FX-SCREEN: --- grab AFTER adding FX ---\n"); fflush(stdout);
    screenStats("after-fx");

    // 4. Render again with the FX in the stack.
    const QString afterPath = renderOne("fxtest_after_");

    // 5. Compute mean absolute pixel difference between the two PNGs.
    QImage before(beforePath);
    QImage after(afterPath);
    if (before.isNull() || after.isNull()) {
        printf("FX-TEST FAIL: could not read rendered PNGs\n  before=%s (%s)\n  after=%s (%s)\n",
               beforePath.toLocal8Bit().constData(),
               before.isNull() ? "null" : "ok",
               afterPath.toLocal8Bit().constData(),
               after.isNull() ? "null" : "ok");
        fflush(stdout);
        return 4;
    }
    before = before.convertToFormat(QImage::Format_RGBA8888);
    after  = after.convertToFormat(QImage::Format_RGBA8888);

    const int w = std::min(before.width(),  after.width());
    const int h = std::min(before.height(), after.height());
    double sum = 0.0;
    long long count = 0;
    for (int y = 0; y < h; ++y) {
        const uchar* ra = before.constScanLine(y);
        const uchar* rb = after.constScanLine(y);
        for (int x = 0; x < w * 4; ++x) {
            sum += std::abs(int(ra[x]) - int(rb[x]));
            ++count;
        }
    }
    const double meanAbsDiff = count ? (sum / double(count)) : 0.0;

    const bool pass = meanAbsDiff > 1.0;
    printf("FX-TEST %s: meanAbsPixelDiff=%.4f (0-255 scale) over %dx%d\n",
           pass ? "PASS" : "FAIL", meanAbsDiff, w, h);
    printf("  before=%s\n  after =%s\n",
           beforePath.toLocal8Bit().constData(),
           afterPath.toLocal8Bit().constData());
    fflush(stdout);
    if (!pass) return 1;
    return runOldFXSessionCheck(outDir) ? 0 : 7;
}

namespace {

// A session saved before the bundled effects gained control styles and slider ranges:
// no instanceId, and the content hashes of BCS.jfx, PCC.jfx and CONVOLUTION_3x3.jfx (with
// their shaders) as they were then. Every value differs from the effect's default.
const char* const kOldFXSession = R"XML(<?xml version="1.0"?>
<root comment="This is a JefeCheck XML formated Session File">
	<settings framingMode="0" bgColor="48" filtering="-9728" loopMode="1" loopPriority="0" targetFPS="24" from="1" to="1"/>
	<plates>
		<plate plateID="0" trackID="0" tX="0" tY="0" rZ="0" scale="1" flip="0" flop="0" crop="0" aspect="original" r="1" g="1" b="1" a="0" gamma="1" exposure="0" brightness="1" contrast="1" saturation="1" lut="No LUT">
			<stack>
				<FXS>
					<FX name="Brightness, Contrast, Saturation" menuName="Color/Brightness, Contrast, Saturation" hash="1f2788ffc7dbc69d" active="1.0">
						<widget varName="Brightness" type="float" value="1.250000" group="Parameters"/>
						<widget varName="Contrast" type="float" value="0.800000" group="Parameters"/>
						<widget varName="AvgLuminance" type="float" value="0.400000" group="Parameters"/>
						<widget varName="Saturation" type="float" value="1.500000" group="Parameters"/>
					</FX>
					<FX name="Primary Color Correction" menuName="Color/Primary Color Correction" hash="7770d72d4c08ec6f" active="1.0">
						<widget varName="BrightnessR" type="float" value="1.100000" group="Parameters"/>
						<widget varName="BrightnessG" type="float" value="0.900000" group="Parameters"/>
						<widget varName="BrightnessB" type="float" value="1.050000" group="Parameters"/>
						<widget varName="ContrastR" type="float" value="1.200000" group="Parameters"/>
						<widget varName="ContrastG" type="float" value="1.300000" group="Parameters"/>
						<widget varName="ContrastB" type="float" value="0.850000" group="Parameters"/>
						<widget varName="AvgLuminance" type="float" value="0.450000" group="Parameters"/>
						<widget varName="SaturationR" type="float" value="1.300000" group="Parameters"/>
						<widget varName="SaturationG" type="float" value="0.700000" group="Parameters"/>
						<widget varName="SaturationB" type="float" value="1.400000" group="Parameters"/>
					</FX>
					<FX name="Convolution 3x3" menuName="Special/Convolution 3x3" hash="5241dba13f2d73c2" active="0.0">
						<widget varName="presets" type="choice" value="5.000000" group="Options"/>
						<widget varName="k00" type="float" value="-1.000000" group="Options"/>
						<widget varName="k01" type="float" value="0.500000" group="Options"/>
						<widget varName="k02" type="float" value="0.250000" group="Options"/>
						<widget varName="k10" type="float" value="2.000000" group="Options"/>
						<widget varName="k11" type="float" value="-0.250000" group="Options"/>
						<widget varName="k12" type="float" value="1.000000" group="Options"/>
						<widget varName="k20" type="float" value="0.125000" group="Options"/>
						<widget varName="k21" type="float" value="0.750000" group="Options"/>
						<widget varName="k22" type="float" value="-1.500000" group="Options"/>
					</FX>
				</FXS>
			</stack>
		</plate>
	</plates>
	<tracks>
		<track trackID="0" filename="" from="1" to="1" mode="0" scale="100" filter="0" crop="0" aoiX="-1" aoiY="-1" aoiW="-1" aoiH="-1" depth="0" offset="0" holdMode="0" holdFrame="0"/>
	</tracks>
	<playlist/>
	<ccFavorites/>
</root>
)XML";

}  // namespace

bool MainWindow_Qt::runOldFXSessionCheck(const QString& outDir) {
    int fails = 0;
    auto check = [&](const QString& name, bool ok) {
        printf("FX-OLD-SESSION %s %s\n", ok ? "PASS" : "FAIL", qPrintable(name));
        if (!ok) ++fails;
    };
    const QString path = outDir + "/old-fx-session.jcs";
    {
        QFile f(path);
        const bool written = f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(kOldFXSession) > 0;
        check("fixture written to " + path, written);
        if (!written) return false;
    }
    viewport_->makeCurrent();
    jefe::qt::loadSession(path.toStdString());
    viewport_->doneCurrent();

    struct Want { const char* menuName; const char* savedHash; bool active; std::vector<std::pair<const char*, float>> values; };
    const std::vector<Want> wants = {
        {"Color/Brightness, Contrast, Saturation", "1f2788ffc7dbc69d", true,
         {{"Brightness", 1.25f}, {"Contrast", 0.8f}, {"AvgLuminance", 0.4f}, {"Saturation", 1.5f}}},
        {"Color/Primary Color Correction", "7770d72d4c08ec6f", true,
         {{"BrightnessR", 1.1f}, {"BrightnessG", 0.9f}, {"BrightnessB", 1.05f}, {"ContrastR", 1.2f},
          {"ContrastG", 1.3f}, {"ContrastB", 0.85f}, {"AvgLuminance", 0.45f}, {"SaturationR", 1.3f},
          {"SaturationG", 0.7f}, {"SaturationB", 1.4f}}},
        {"Special/Convolution 3x3", "5241dba13f2d73c2", false,
         {{"presets", 5.f}, {"k00", -1.f}, {"k01", 0.5f}, {"k02", 0.25f}, {"k10", 2.f}, {"k11", -0.25f},
          {"k12", 1.f}, {"k20", 0.125f}, {"k21", 0.75f}, {"k22", -1.5f}}},
    };
    const std::vector<jefe::qt::FXMeta> stack = jefe::qt::getFXStackMetaOnPlate(0);
    check(QString("plate 0 has the 3 saved effects (got %1)").arg(stack.size()), stack.size() == wants.size());
    for (size_t i = 0; i < wants.size() && i < stack.size(); ++i) {
        const Want& want = wants[i];
        const jefe::qt::FXMeta& fx = stack[i];
        check(QString("fx%1 is %2 (got %3)").arg(i).arg(want.menuName, QString::fromStdString(fx.menuName)),
              fx.menuName == want.menuName);
        // The effect file changed since the session was saved, so it loaded by menu name.
        check(QString("fx%1 file changed since saved (hash %2 -> %3)")
                  .arg(i).arg(want.savedHash, QString::fromStdString(fx.hash)),
              fx.hash != want.savedHash);
        check(QString("fx%1 active %2").arg(i).arg(want.active), fx.active == want.active);
        QStringList wrong;
        for (const auto& [varName, value] : want.values) {
            auto p = std::find_if(fx.params.begin(), fx.params.end(),
                                  [&](const jefe::qt::FXParamMeta& m) { return m.varName == varName; });
            if (p == fx.params.end()) wrong << QString("%1 missing").arg(varName);
            else if (std::fabs(p->value - value) > 1e-5f) wrong << QString("%1 %2 != %3").arg(varName).arg(p->value).arg(value);
        }
        check(QString("fx%1 keeps its saved values %2").arg(i).arg(wrong.join(", ")), wrong.isEmpty());
    }
    jefe::qt::clearFXStackOnPlate(0);
    fflush(stdout);
    return fails == 0;
}

int MainWindow_Qt::runHeadlessFXPanelTest(const QString& imagePath, const QString& shotDir) {
    int fails = 0;
    auto check = [&](const char* name, bool ok, const QString& detail = QString()) {
        printf("FX-PANEL %s %s%s%s\n", ok ? "PASS" : "FAIL", name, detail.isEmpty() ? "" : " ",
               qPrintable(detail));
        if (!ok) ++fails;
    };
    // Item views lay out on a zero-timer; cards removed by a rebuild go through deleteLater.
    auto settle = []() {
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
    };

    loadFileIntoPlate(0, imagePath);
    jefe::qt::setActivePlate(0);
    jefe::qt::clearFXStackOnPlate(0);

    auto fxIndexOf = [](const std::string& menuName) {
        for (const auto& entry : jefe::qt::getAvailableFXMenu())
            if (entry.second == menuName) return entry.first;
        return -1;
    };
    const std::vector<std::string> wanted = {"Color/Brightness, Contrast, Saturation", "Fun/Fun",
                                             "Special/Convolution 3x3", "Comp/Chroma Key (Blue)"};
    for (const std::string& m : wanted) {
        const int idx = fxIndexOf(m);
        if (idx < 0) {
            printf("FX-PANEL FAIL setup: '%s' not loaded\n", m.c_str());
            fflush(stdout);
            return 7;
        }
        jefe::qt::addFXToActivePlate(idx);
    }

    FXParamPanel_Qt panel;
    panel.resize(360, 900);
    panel.show();
    panel.refresh();
    settle();

    auto child = [&panel](const QString& name) { return panel.findChild<QWidget*>(name); };
    auto yOf = [&panel](QWidget* w) { return w ? w->mapTo(&panel, QPoint(0, 0)).y() : -1; };
    auto textColour = [](QWidget* w) {
        if (!w) return QColor();
        w->ensurePolished();
        return w->palette().color(w->foregroundRole());
    };

    // bcs sliders
    {
        QStringList missing;
        QSet<int> ys;
        for (const char* n : {"Brightness", "Contrast", "AvgLuminance", "Saturation"}) {
            QWidget* s = child(QString("fxparams.fx0.param.%1.slider").arg(n));
            if (!s) missing << n;
            else ys.insert(yOf(s));
        }
        check("bcs sliders", missing.isEmpty() && ys.size() == 4,
              QString("missing [%1] distinct rows %2").arg(missing.join(",")).arg(ys.size()));
    }

    // no type hints
    {
        QStringList hints;
        for (QLabel* l : panel.findChildren<QLabel*>())
            if (l->text().contains(QRegularExpression("^\\((float|bool|choice|texture|cube|lut|other)")) ||
                l->text().contains("<span style='color:#666'>("))
                hints << l->text();
        check("no type hints", hints.isEmpty(), hints.join(" | "));
    }

    // knobs share a row (FUN's Control 1 / Control 2 are varNames zoom / curve)
    QWidget* knob1 = child("fxparams.fx1.param.zoom.knob");
    QWidget* knob2 = child("fxparams.fx1.param.curve.knob");
    check("knobs share a row", knob1 && knob2 && yOf(knob1) == yOf(knob2),
          knob1 && knob2 ? QString("y %1 vs %2").arg(yOf(knob1)).arg(yOf(knob2)) : QString("no FUN zoom/curve knobs"));

    // Every param row in a card, in card coordinates.
    auto cardRows = [&panel](int fx) {
        QList<QWidget*> rows;
        auto* card = panel.findChild<QWidget*>(QString("fxparams.fx%1.card").arg(fx));
        if (!card) return rows;
        for (QWidget* w : card->findChildren<QWidget*>())
            if (w->objectName().endsWith(".row") && w->isVisible()) rows << w;
        return rows;
    };
    auto overlaps = [&](int width) {
        QStringList bad;
        for (int fx = 0; fx < int(wanted.size()); ++fx) {
            auto* card = panel.findChild<QWidget*>(QString("fxparams.fx%1.card").arg(fx));
            const QList<QWidget*> rows = cardRows(fx);
            for (int a = 0; a < rows.size(); ++a)
                for (int b = a + 1; b < rows.size(); ++b) {
                    const QRect ra(rows[a]->mapTo(card, QPoint(0, 0)), rows[a]->size());
                    const QRect rb(rows[b]->mapTo(card, QPoint(0, 0)), rows[b]->size());
                    if (ra.intersects(rb)) bad << rows[a]->objectName() + " x " + rows[b]->objectName();
                }
        }
        if (!bad.isEmpty()) bad.prepend(QString("at %1 px:").arg(width));
        return bad;
    };

    // narrow wraps, never overlaps
    {
        QStringList bad = overlaps(360);
        const int chromaRows360 = int(cardRows(3).size());
        panel.resize(150, 900);
        settle();
        bad += overlaps(150);
        QSet<int> boolYs;
        for (const char* n : {"ShowMatte", "ShowClean", "spillSupress"})
            if (QWidget* w = child(QString("fxparams.fx3.param.%1.row").arg(n))) boolYs.insert(yOf(w));
        if (boolYs.size() < 2) bad << QString("Chroma Key bools did not wrap (%1 rows)").arg(boolYs.size());
        if (chromaRows360 == 0) bad << "no Chroma Key rows";
        check("narrow wraps, never overlaps", bad.isEmpty(), bad.join("; "));

        // Narrow knobs wrap. The panel's own minimum width (about 200 px) still fits both
        // FUN knobs, so ask their row's flow layout directly: with room to spare they share
        // one line; given less than the two knobs need side by side, they take two.
        QStringList knobBad;
        QWidget* e1 = child("fxparams.fx1.param.zoom.row");
        QWidget* e2 = child("fxparams.fx1.param.curve.row");
        QLayout* flow = e1 && e1->parentWidget() ? e1->parentWidget()->layout() : nullptr;
        if (!knob1 || !knob2 || !e1 || !e2 || !flow || e2->parentWidget() != e1->parentWidget())
            knobBad << "no FUN zoom/curve knobs in one row";
        else {
            const QMargins m = flow->contentsMargins();
            const int sideBySide = m.left() + e1->width() + jefe::qt::ui::kGap + e2->width() + m.right();
            const int roomy = sideBySide + jefe::qt::ui::kGap;
            const int oneLine = flow->heightForWidth(roomy);
            const int squeezed = flow->heightForWidth(sideBySide - 1);
            if (!(squeezed > oneLine)) knobBad << QString("height %1 at %2 px, %3 at %4 px").arg(oneLine).arg(roomy)
                                                      .arg(squeezed).arg(sideBySide - 1);
            printf("FX-PANEL narrow knobs: %d px tall at %d px wide, %d px tall at %d px\n", oneLine, roomy,
                   squeezed, sideBySide - 1);
        }
        check("narrow knobs wrap", knobBad.isEmpty(), knobBad.join("; "));
        panel.resize(360, 900);
        settle();
    }

    // dimmed label kept
    {
        const QColor c = textColour(child("fxparams.fx0.param.AvgLuminance.label"));
        check("dimmed label kept", c == QColor(150, 150, 150), c.isValid() ? c.name() : QString("no label"));
    }

    // value refresh keeps widgets
    {
        QPointer<QWidget> before = child("fxparams.fx0.param.Brightness.slider");
        jefe::qt::setFXParamValueOnPlate(0, 0, "Parameters", "Brightness", 1.5f);
        panel.refresh();
        settle();
        auto* field = qobject_cast<QLineEdit*>(child("fxparams.fx0.param.Brightness.field"));
        const QString text = field ? field->text() : QString("no field");
        check("value refresh keeps widgets",
              before && before == child("fxparams.fx0.param.Brightness.slider") && text == "1.500",
              QString("same %1 field '%2'").arg(bool(before) && before == child("fxparams.fx0.param.Brightness.slider")).arg(text));
    }

    // modified label
    {
        const QColor edited = textColour(child("fxparams.fx0.param.Brightness.label"));
        jefe::qt::setFXParamValueOnPlate(0, 0, "Parameters", "Brightness", 1.0f);
        panel.refresh();
        settle();
        const QColor reset = textColour(child("fxparams.fx0.param.Brightness.label"));
        check("modified label", edited == QColor("#d4771e") && reset.isValid() && reset != QColor("#d4771e"),
              QString("edited %1 reset %2").arg(edited.name(), reset.name()));
    }

    // height
    {
        QStringList bad;
        for (int fx = 0; fx < int(wanted.size()); ++fx) {
            QWidget* header = child(QString("fxparams.fx%1.header").arg(fx));
            if (!header) bad << QString("fx%1 no header").arg(fx);
            else if (header->height() != 24) bad << QString("fx%1.header h=%2").arg(fx).arg(header->height());
            for (QWidget* row : cardRows(fx)) {
                const bool knobRow = row->findChild<QWidget*>(row->objectName().chopped(4) + ".knob") != nullptr;
                if (!knobRow && row->height() != 24) bad << QString("%1 h=%2").arg(row->objectName()).arg(row->height());
            }
        }
        check("height", bad.isEmpty(), bad.join("; "));
    }

    // collapse: the card shrinks to its header, stays collapsed through a rebuild, expands back
    {
        auto* chevron = qobject_cast<QToolButton*>(child("fxparams.fx0.collapse.button"));
        QWidget* card = child("fxparams.fx0.card");
        const int open = card ? card->height() : -1;
        if (chevron) chevron->click();
        settle();
        card = child("fxparams.fx0.card");
        QWidget* body = child("fxparams.fx0.body");
        const int shut = card ? card->height() : -1;
        const bool hidden = body && !body->isVisible();
        // A stack change rebuilds every card (a values-only refresh would keep them).
        const int fun = fxIndexOf("Fun/Fun");
        jefe::qt::addFXToActivePlate(fun);
        panel.refresh();
        settle();
        body = child("fxparams.fx0.body");
        const bool keptAfterRebuild = body && !body->isVisible();
        if (!shotDir.isEmpty()) panel.grab().save(shotDir + "/fx-collapsed.png");
        jefe::qt::removeFXFromPlate(0, int(wanted.size()));
        panel.refresh();
        settle();
        chevron = qobject_cast<QToolButton*>(child("fxparams.fx0.collapse.button"));
        if (chevron) chevron->click();
        settle();
        card = child("fxparams.fx0.card");
        body = child("fxparams.fx0.body");
        const int reopened = card ? card->height() : -1;
        check("collapse", chevron && hidden && shut > 0 && shut <= 24 + 2 * 4 + 4 && keptAfterRebuild &&
                              body && body->isVisible() && reopened == open,
              QString("open %1 shut %2 rebuilt-collapsed %3 reopened %4")
                  .arg(open).arg(shut).arg(keptAfterRebuild).arg(reopened));
    }

    // editors take their own presses, so dragging one never starts a card drag
    {
        QStringList bad;
        for (const QString& n : {QString("fxparams.fx0.param.Brightness.slider"),
                                 QString("fxparams.fx0.param.Brightness.field")}) {
            QWidget* w = child(n);
            if (!w) { bad << n + " missing"; continue; }
            const QPointF at(4, w->height() / 2.0);
            QMouseEvent press(QEvent::MouseButtonPress, at, w->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            press.setAccepted(false);
            QCoreApplication::sendEvent(w, &press);
            if (!press.isAccepted()) bad << n + " ignored the press";
            QMouseEvent release(QEvent::MouseButtonRelease, at, w->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w, &release);
        }
        settle();
        jefe::qt::setFXParamValueOnPlate(0, 0, "Parameters", "Brightness", 1.0f);
        panel.refresh();
        settle();
        check("editors take their presses", bad.isEmpty(), bad.join("; "));
    }

    // refresh while dragging: no write into the dragged editor, no rebuild until release
    {
        QPointer<QWidget> slider = child("fxparams.fx0.param.Brightness.slider");
        auto* field = qobject_cast<QLineEdit*>(child("fxparams.fx0.param.Brightness.field"));
        QStringList bad;
        if (!slider || !field) bad << "no Brightness slider/field";
        else {
            const qreal y = slider->height() / 2.0;
            auto send = [&](QEvent::Type t, qreal x) {
                const QPointF at(x, y);
                QMouseEvent e(t, at, slider->mapToGlobal(at), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                              t == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(Qt::LeftButton), Qt::NoModifier);
                QCoreApplication::sendEvent(slider, &e);
            };
            send(QEvent::MouseButtonPress, slider->width() * 0.2);
            send(QEvent::MouseMove, slider->width() * 0.3);
            const QString during = field->text();
            jefe::qt::setFXParamValueOnPlate(0, 0, "Parameters", "Brightness", 1.75f);
            panel.refresh();
            settle();
            if (!slider) bad << "slider deleted by a value refresh mid-drag";
            else if (field->text() != during) bad << QString("field written mid-drag '%1' -> '%2'").arg(during, field->text());
            jefe::qt::addFXToActivePlate(fxIndexOf("Fun/Fun"));   // the stack changes mid-drag
            panel.refresh();
            settle();
            if (!slider) bad << "cards rebuilt mid-drag";
            if (slider) send(QEvent::MouseButtonRelease, slider->width() * 0.3);
            QElapsedTimer t;
            t.start();
            while (slider && t.elapsed() < 1000) settle();
            if (slider) bad << "cards not rebuilt after the drag ended";
            if (!child("fxparams.fx4.card")) bad << "no card for the FX added mid-drag";
        }
        jefe::qt::removeFXFromPlate(0, 4);
        jefe::qt::setFXParamValueOnPlate(0, 0, "Parameters", "Brightness", 1.0f);
        panel.refresh();
        settle();
        check("refresh while dragging", bad.isEmpty(), bad.join("; "));
    }

    // A drag writes to the effect it started on, even when another copy is inserted
    // before it mid-drag (the stack index the card was built with is stale by then).
    {
        QStringList bad;
        auto brightnessOf = [](std::uint32_t id) -> float {
            for (const auto& fx : jefe::qt::getFXStackMetaOnPlate(0))
                if (fx.instanceId == id)
                    for (const auto& p : fx.params)
                        if (p.varName == "Brightness") return p.value;
            return -1.f;
        };
        const auto before = jefe::qt::getFXStackMetaOnPlate(0);
        QWidget* slider = child("fxparams.fx0.param.Brightness.slider");
        if (before.empty() || before[0].menuName != wanted[0] || !slider) bad << "setup: no BCS card at fx0";
        else {
            const std::uint32_t a = before[0].instanceId;
            const qreal y = slider->height() / 2.0;
            auto send = [&](QEvent::Type t, qreal x) {
                const QPointF at(x, y);
                QMouseEvent e(t, at, slider->mapToGlobal(at), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                              t == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(Qt::LeftButton), Qt::NoModifier);
                QCoreApplication::sendEvent(slider, &e);
            };
            send(QEvent::MouseButtonPress, slider->width() * 0.2);
            send(QEvent::MouseMove, slider->width() * 0.3);
            jefe::qt::addFXToActivePlate(fxIndexOf(wanted[0]));
            const int last = int(jefe::qt::getFXStackMetaOnPlate(0).size()) - 1;
            jefe::qt::moveFXOnPlate(0, last, 0);
            panel.refresh();
            settle();
            send(QEvent::MouseMove, slider->width() * 0.6);
            send(QEvent::MouseButtonRelease, slider->width() * 0.6);
            const auto now = jefe::qt::getFXStackMetaOnPlate(0);
            if (now.size() != before.size() + 1 || now[1].instanceId != a)
                bad << "setup: the new BCS is not in front of BCS#A";
            else {
                const std::uint32_t inserted = now[0].instanceId;
                const float onA = brightnessOf(a), onNew = brightnessOf(inserted);
                if (!(onA > 1.05f)) bad << QString("BCS#A Brightness %1 (the drag did not land on it)").arg(onA);
                if (onNew != 1.f) bad << QString("inserted BCS Brightness %1 (the drag wrote to it)").arg(onNew);
            }
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 300) settle();
            jefe::qt::removeFXFromPlate(0, 0);
            jefe::qt::setFXParamValueOnPlate(0, 0, "Parameters", "Brightness", 1.0f);
            panel.refresh();
            settle();
        }
        check("drag writes follow the instance", bad.isEmpty(), bad.join("; "));
    }

    // Bool and choice rows: the label turns the accent colour when changed, and the
    // row's "Reset to default" action puts the value and the label back.
    {
        QStringList bad;
        auto resetRow = [&](const QString& row) {
            QWidget* w = child(row);
            QAction* reset = w ? w->findChild<QAction*>(row + ".resetDefault") : nullptr;
            if (!reset) { bad << row + " has no reset action"; return; }
            reset->trigger();
            settle();
        };
        const QColor accent("#d4771e");
        auto* matte = qobject_cast<QCheckBox*>(child("fxparams.fx3.param.ShowMatte.check"));
        if (!matte) bad << "no ShowMatte check";
        else {
            matte->click();
            settle();
            const QColor on = textColour(child("fxparams.fx3.param.ShowMatte.label"));
            if (on != accent) bad << "bool label after change " + on.name();
            resetRow("fxparams.fx3.param.ShowMatte.row");
            matte = qobject_cast<QCheckBox*>(child("fxparams.fx3.param.ShowMatte.check"));
            const QColor off = textColour(child("fxparams.fx3.param.ShowMatte.label"));
            if (!matte || matte->isChecked()) bad << "bool not reset";
            if (!off.isValid() || off == accent) bad << "bool label after reset " + off.name();
        }
        auto* combo = qobject_cast<QComboBox*>(child("fxparams.fx2.param.presets.combo"));
        if (!combo) bad << "no Convolution presets combo";
        else {
            combo->setCurrentIndex(3);
            settle();
            const QColor on = textColour(child("fxparams.fx2.param.presets.label"));
            if (on != accent) bad << "choice label after change " + on.name();
            resetRow("fxparams.fx2.param.presets.row");
            combo = qobject_cast<QComboBox*>(child("fxparams.fx2.param.presets.combo"));
            const QColor off = textColour(child("fxparams.fx2.param.presets.label"));
            if (!combo || combo->currentIndex() != 0) bad << "choice not reset";
            if (!off.isValid() || off == accent) bad << "choice label after reset " + off.name();
        }
        check("bool and choice modified and reset", bad.isEmpty(), bad.join("; "));
    }

    // An FX switched off outside the panel (peer, favourite, bridge) shows it on the
    // values-only refresh: same power button, now unchecked, no rebuild.
    {
        QStringList bad;
        QPointer<QAbstractButton> power = qobject_cast<QAbstractButton*>(child("fxparams.fx2.active.check"));
        if (!power || !power->isChecked()) bad << "setup: no checked power toggle on fx2";
        else {
            jefe::qt::setFXActiveOnPlate(0, 2, false);
            panel.refresh();
            settle();
            if (!power) bad << "power button rebuilt";
            else if (power->isChecked()) bad << "still checked after the FX was switched off";
            jefe::qt::setFXActiveOnPlate(0, 2, true);
            panel.refresh();
            settle();
            if (power && !power->isChecked()) bad << "not checked again after the FX was switched on";
            if (!jefe::qt::getFXStackMetaOnPlate(0)[2].active) bad << "the button wrote the state back";
        }
        check("power toggle follows the stack", bad.isEmpty(), bad.join("; "));
    }

    // Dock screenshots for the PR, before the stack is changed below.
    if (!shotDir.isEmpty() && fxParamsDock_) {
        QDir().mkpath(shotDir);
        fxParamPanelWidget_->refresh();
        const QList<QDockWidget*> others = findChildren<QDockWidget*>();
        for (QDockWidget* d : others) if (d != fxParamsDock_) d->hide();
        resize(1600, 1000);
        struct Shot { const char* name; Qt::DockWidgetArea area; bool floating; int size; };
        const QList<Shot> shots = {{"left-250", Qt::LeftDockWidgetArea, false, 250},
                                   {"left-360", Qt::LeftDockWidgetArea, false, 360},
                                   {"bottom", Qt::BottomDockWidgetArea, false, 420},
                                   {"floating-600", Qt::NoDockWidgetArea, true, 600}};
        for (const Shot& sh : shots) {
            fxParamsDock_->setFloating(false);
            if (sh.floating) {
                fxParamsDock_->setFloating(true);
                fxParamsDock_->resize(sh.size, 900);
            } else {
                addDockWidget(sh.area, fxParamsDock_);
            }
            fxParamsDock_->show();
            settle();
            if (!sh.floating)
                resizeDocks({fxParamsDock_}, {sh.size}, sh.area == Qt::BottomDockWidgetArea ? Qt::Vertical : Qt::Horizontal);
            for (int i = 0; i < 3; ++i) settle();
            const QString path = shotDir + "/fx-" + sh.name + ".png";
            const bool ok = fxParamsDock_->grab().save(path);
            printf("FX-PANEL SHOT %s %dx%d ok=%d\n", qPrintable(path), fxParamsDock_->width(), fxParamsDock_->height(), ok);
        }
        fxParamsDock_->setFloating(false);
        addDockWidget(Qt::LeftDockWidgetArea, fxParamsDock_);

        // One card per loaded effect, with its defaults, in a 300 px left dock.
        const std::string stackBefore = jefe::qt::getFXStackXmlOnPlate(0);
        QDir().mkpath(shotDir + "/effects");
        for (const auto& [idx, menuName] : jefe::qt::getAvailableFXMenu()) {
            jefe::qt::clearFXStackOnPlate(0);
            jefe::qt::addFXToActivePlate(idx);
            fxParamPanelWidget_->refresh();
            fxParamsDock_->show();
            settle();
            resizeDocks({fxParamsDock_}, {300}, Qt::Horizontal);
            for (int i = 0; i < 3; ++i) settle();
            QString file = QString::fromStdString(menuName);
            file.replace(QRegularExpression("[^A-Za-z0-9._-]+"), "_");
            const QString path = shotDir + "/effects/" + file + ".png";
            const bool ok = fxParamsDock_->grab().save(path);
            printf("FX-PANEL SHOT %s %dx%d ok=%d\n", qPrintable(path), fxParamsDock_->width(), fxParamsDock_->height(), ok);
        }
        jefe::qt::setFXStackXmlOnPlate(0, stackBefore);
        fxParamPanelWidget_->refresh();
        settle();
    }

    // fingerprint: a stack that reuses an instance id with a different effect rebuilds
    {
        QStringList bad;
        jefe::qt::clearFXStackOnPlate(0);
        jefe::qt::addFXToActivePlate(fxIndexOf("Special/Average Blur"));
        const std::string blurXml = jefe::qt::getFXStackXmlOnPlate(0);
        jefe::qt::clearFXStackOnPlate(0);
        jefe::qt::addFXToActivePlate(fxIndexOf(wanted[0]));
        panel.refresh();
        settle();
        const auto bcs = jefe::qt::getFXStackMetaOnPlate(0);
        QPointer<QWidget> bcsSlider = child("fxparams.fx0.param.Brightness.slider");
        if (bcs.size() != 1 || !bcsSlider) bad << "setup: no BCS card";
        else {
            const QString id = QString::number(bcs[0].instanceId);
            const QString reused = QString::fromStdString(blurXml)
                                       .replace(QRegularExpression("instanceId=\"[0-9]+\""), "instanceId=\"" + id + "\"");
            jefe::qt::setFXStackXmlOnPlate(0, reused.toStdString());
            const auto now = jefe::qt::getFXStackMetaOnPlate(0);
            if (now.size() != 1 || now[0].instanceId != bcs[0].instanceId || now[0].menuName != "Special/Average Blur")
                bad << QString("setup: replacement stack is not [Average Blur#%1]").arg(id);
            panel.refresh();
            settle();
            if (bcsSlider) bad << "old BCS slider still there";
            if (child("fxparams.fx0.param.Brightness.row")) bad << "BCS rows still shown";
            if (!child("fxparams.fx0.param.amount.row")) bad << "no Average Blur amount row";
        }
        check("fingerprint by id and hash", bad.isEmpty(), bad.join("; "));
    }

    jefe::qt::clearFXStackOnPlate(0);
    printf("FX-PANEL RESULT %s %d\n", fails == 0 ? "PASS" : "FAIL", fails);
    fflush(stdout);
    return fails == 0 ? 0 : 7;
}

int MainWindow_Qt::runHeadlessUploadBench(const QString& dir) {
    if (!viewport_) { printf("UPLOAD-BENCH FAIL no viewport\n"); fflush(stdout); return 2; }
    viewport_->makeCurrent();
    const int code = jefe::qt::runUploadBench(dir.toStdString());
    viewport_->doneCurrent();
    fflush(stdout);
    return code;
}

int MainWindow_Qt::runHeadlessCCTest(const QString& imagePath) {
    // Proves rendered frames carry the super-shader colour pipeline (gamma/exposure/BCS + LUT);
    // the FX-stack test can't catch it because FX are baked into the FBO earlier.
    if (!viewport_) { printf("CC-TEST FAIL: no viewport\n"); fflush(stdout); return 2; }

    loadFileIntoPlate(0, imagePath);
    jefe::qt::setActivePlate(0);
    jefe::qt::setAllPlatesShowPreview(true);

    const QString outDir = QDir::tempPath() + "/jefecheck_cctest";
    QDir().mkpath(outDir);

    auto renderOne = [&](const char* prefix, bool bakeCropBars = false) -> QString {
        jefe::qt::RenderParams p;
        p.quadrant = 0;
        p.format = 5;               // PNG (8-bit FBO)
        p.formatString = "png";
        const int frame = jefe::qt::getCurrentFrame();
        p.from = frame; p.to = frame;
        p.padding = 4; p.scale = 1.0f;
        p.path = outDir.toStdString();
        p.prefix = prefix;
        p.bakeCropBars = bakeCropBars;
        const QString fname =
            QString::fromStdString(jefe::qt::previewRenderFilename(p));
        viewport_->makeCurrent();
        jefe::qt::triggerSyncRender(p);
        viewport_->doneCurrent();
        return fname;
    };
    auto loadRGBA = [](const QString& path) {
        return QImage(path).convertToFormat(QImage::Format_RGBA8888);
    };
    // Mean abs per-channel diff between two images over rows [y0,y1).
    auto bandDiff = [](const QImage& a, const QImage& b, double f0, double f1) {
        const int h = std::min(a.height(), b.height());
        const int w = std::min(a.width(),  b.width());
        const int y0 = int(f0 * h), y1 = int(f1 * h);
        double sum = 0; long long n = 0;
        for (int y = y0; y < y1; ++y) {
            const uchar* ra = a.constScanLine(y);
            const uchar* rb = b.constScanLine(y);
            for (int x = 0; x < w * 4; ++x) { sum += std::abs(int(ra[x]) - int(rb[x])); ++n; }
        }
        return n ? sum / double(n) : 0.0;
    };

    // Baseline render (no colour correction).
    const QString beforePath = renderOne("cctest_before_");

    // Apply a strong, unmistakable colour correction through the super-shader
    // path — exactly what was dropped from renders before the fix.
    jefe::qt::adjustPlateExposure(0, 3.0f);
    jefe::qt::adjustPlateGamma(0, 1.5f);
    if (plateManagerWidget_) plateManagerWidget_->refreshAllCards();

    const QString afterPath = renderOne("cctest_after_");

    QImage before(beforePath), after(afterPath);
    if (before.isNull() || after.isNull()) {
        printf("CC-TEST FAIL: could not read rendered PNGs\n  before=%s (%s)\n  after=%s (%s)\n",
               beforePath.toLocal8Bit().constData(), before.isNull() ? "null" : "ok",
               afterPath.toLocal8Bit().constData(),  after.isNull()  ? "null" : "ok");
        fflush(stdout);
        return 4;
    }
    before = before.convertToFormat(QImage::Format_RGBA8888);
    after  = after.convertToFormat(QImage::Format_RGBA8888);
    const int w = std::min(before.width(),  after.width());
    const int h = std::min(before.height(), after.height());
    double sum = 0.0; long long count = 0;
    for (int y = 0; y < h; ++y) {
        const uchar* ra = before.constScanLine(y);
        const uchar* rb = after.constScanLine(y);
        for (int x = 0; x < w * 4; ++x) { sum += std::abs(int(ra[x]) - int(rb[x])); ++count; }
    }
    const double meanAbsDiff = count ? (sum / double(count)) : 0.0;
    const bool ccPass = meanAbsDiff > 1.0;
    printf("CC-TEST %s: meanAbsPixelDiff=%.4f (0-255) over %dx%d — render %s colour correction\n",
           ccPass ? "PASS" : "FAIL", meanAbsDiff, w, h, ccPass ? "reflects" : "IGNORES");
    printf("  before=%s\n  after =%s\n",
           beforePath.toLocal8Bit().constData(), afterPath.toLocal8Bit().constData());
    fflush(stdout);

    // ---- Crop-bar bake verification ----
    // Render a 2:1 letterbox (aspect 0.5 on the square source) with "Bake aspect/crop bars" OFF and ON; top/bottom bands should change, centre not.
    jefe::qt::setPlateAspect(0, 0.5f);
    jefe::qt::setPlateCrop(0, true);
    if (plateManagerWidget_) plateManagerWidget_->refreshAllCards();
    const QString cropOffPath = renderOne("cctest_cropoff_", /*bake*/ false);
    const QString cropOnPath  = renderOne("cctest_cropon_",  /*bake*/ true);
    const QImage cOff = loadRGBA(cropOffPath), cOn = loadRGBA(cropOnPath);
    bool cropPass = false;
    if (!cOff.isNull() && !cOn.isNull()) {
        const double borderDiff = 0.5 * (bandDiff(cOff, cOn, 0.00, 0.12) +
                                         bandDiff(cOff, cOn, 0.88, 1.00));
        const double centreDiff = bandDiff(cOff, cOn, 0.35, 0.65);
        // Bars must land in the top/bottom letterbox, not the centre.
        cropPass = borderDiff > 5.0 && borderDiff > centreDiff * 3.0;
        printf("CROP-TEST %s: borderDiff=%.4f centreDiff=%.4f (bake-off vs bake-on)\n",
               cropPass ? "PASS" : "FAIL", borderDiff, centreDiff);
        printf("  cropOff=%s\n  cropOn =%s\n",
               cropOffPath.toLocal8Bit().constData(), cropOnPath.toLocal8Bit().constData());
    } else {
        printf("CROP-TEST FAIL: could not read crop PNGs\n");
    }
    fflush(stdout);

    return (ccPass && cropPass) ? 0 : 1;
}

namespace {

// Waits (pumping the event loop, so the idle tick keeps uploading frames)
// until pred() holds or ms elapse. Returns pred()'s last value.
bool waitUntilLoaded(const std::function<bool()>& pred, int ms) {
    QElapsedTimer t;
    t.start();
    while (!pred()) {
        if (t.elapsed() > ms) return false;
        QEventLoop loop;
        QTimer::singleShot(10, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return true;
}

// Per-channel 16-bit RGB of an image, top row first.
struct Rgb16Image {
    int w = 0, h = 0;
    std::vector<quint16> px;  // w*h*3
    quint16 at(int x, int y, int c) const { return px[(size_t(y) * w + x) * 3 + c]; }
};

Rgb16Image loadRgb16(const QString& path) {
    Rgb16Image out;
    QImage img(path);
    if (img.isNull()) return out;
    img = img.convertToFormat(QImage::Format_RGBA64);
    out.w = img.width();
    out.h = img.height();
    out.px.resize(size_t(out.w) * out.h * 3);
    for (int y = 0; y < out.h; ++y) {
        const quint16* row = reinterpret_cast<const quint16*>(img.constScanLine(y));
        for (int x = 0; x < out.w; ++x)
            for (int c = 0; c < 3; ++c) out.px[(size_t(y) * out.w + x) * 3 + c] = row[x * 4 + c];
    }
    return out;
}

// Truth pixels that equal all 8 neighbours within one 8-bit code: away from
// bar edges and the chroma blur around them.
std::vector<char> interiorMask(const Rgb16Image& t) {
    std::vector<char> m(size_t(t.w) * t.h, 0);
    for (int y = 1; y + 1 < t.h; ++y)
        for (int x = 1; x + 1 < t.w; ++x) {
            bool ok = true;
            for (int dy = -1; dy <= 1 && ok; ++dy)
                for (int dx = -1; dx <= 1 && ok; ++dx)
                    for (int c = 0; c < 3 && ok; ++c)
                        ok = std::abs(int(t.at(x, y, c) >> 8) - int(t.at(x + dx, y + dy, c) >> 8)) <= 1;
            m[size_t(y) * t.w + x] = ok ? 1 : 0;
        }
    return m;
}

// Reference RGB for a planar clip known to be Rec.709 video range, co-sited, in double precision
// from the software decoder's planes: independent of gfcYuvConverter, of the file's tags and of
// hardware decoding (which the app's own load uses).
Rgb16Image decodedReference709Video(const QString& path, int64_t index, QString& err) {
    Rgb16Image out;
    gfcMovieReader reader;
    std::string e;
    gfcMovieFrame f;
    const bool hardware = gfcMovieReader::hardwareDecodingAllowed();
    gfcMovieReader::setHardwareDecodingAllowed(false);
    const bool read = reader.open(path.toStdString(), &e) && reader.readFrame(index, f, &e);
    gfcMovieReader::setHardwareDecodingAllowed(hardware);
    if (!read) {
        err = QString::fromStdString(e);
        return out;
    }
    if (!f.planarYuv || f.planeCount < 3 || f.bitDepth <= 8) { err = "not planar high-bit-depth YUV"; return out; }
    const int subX = std::max(1, reader.info().subX), subY = std::max(1, reader.info().subY);
    auto sample = [&](int p, int x, int y) {
        const gfcMoviePlane& pl = f.plane[p];
        x = std::clamp(x, 0, pl.width - 1);
        y = std::clamp(y, 0, pl.height - 1);
        return double(reinterpret_cast<const uint16_t*>(pl.data + size_t(y) * pl.strideBytes)[x]);
    };
    auto chroma = [&](int p, double cs, double ct) {  // bilinear, texel centres at i + 0.5
        const double fs = cs - 0.5, ft = ct - 0.5;
        const int x0 = int(std::floor(fs)), y0 = int(std::floor(ft));
        const double ax = fs - x0, ay = ft - y0;
        return (sample(p, x0, y0) * (1 - ax) + sample(p, x0 + 1, y0) * ax) * (1 - ay) +
               (sample(p, x0, y0 + 1) * (1 - ax) + sample(p, x0 + 1, y0 + 1) * ax) * ay;
    };
    const double k = double(1 << (f.bitDepth - 8));
    const double kr = 0.2126, kb = 0.0722, kg = 1.0 - kr - kb;
    out.w = f.width;
    out.h = f.height;
    out.px.resize(size_t(out.w) * out.h * 3);
    for (int y = 0; y < out.h; ++y)
        for (int x = 0; x < out.w; ++x) {
            const double s = x + 0.5, t = y + 0.5;
            const double cs = (s - 0.5) / subX + 0.5;  // horizontally co-sited
            const double ct = t / subY;                // vertically centred
            const double Y = (sample(0, x, y) - 16 * k) / (219 * k);
            const double cb = (chroma(1, cs, ct) - 128 * k) / (224 * k);
            const double cr = (chroma(2, cs, ct) - 128 * k) / (224 * k);
            const double rgb[3] = {Y + 2 * (1 - kr) * cr, Y - 2 * (1 - kb) * kb / kg * cb - 2 * (1 - kr) * kr / kg * cr,
                                   Y + 2 * (1 - kb) * cb};
            for (int c = 0; c < 3; ++c)
                out.px[(size_t(y) * out.w + x) * 3 + c] = quint16(std::lround(std::clamp(rgb[c], 0.0, 1.0) * 65535.0));
        }
    return out;
}

}  // namespace

int MainWindow_Qt::runHeadlessVideoColourTest(const QString& dir) {
    if (!viewport_) { printf("VIDEO-COLOUR-TEST FAIL: no viewport\n"); fflush(stdout); return 2; }
    QString err;
    if (!jefe::qt::testmedia::generate(dir, &err)) {
        printf("VIDEO-COLOUR-TEST FAIL: cannot generate media: %s\n", err.toLocal8Bit().constData());
        fflush(stdout);
        return 2;
    }
    const QString outDir = QDir(dir).filePath("colour_renders");
    QDir(outDir).removeRecursively();
    QDir().mkpath(outDir);
    const int savedDepth = jefe::qt::getDefaultTextureFormat();
    const bool savedThumbs = jefe::qt::getThumbnailsEnabled();
    jefe::qt::setThumbnailsEnabled(true);
    jefe::qt::setActivePlate(0);

    struct Clip { const char* name; const char* truth; bool sixteen; int w, h; };
    const Clip clips[] = {
        {"bars_709tv.mov", "bars_truth.0003.png", true, 320, 180},
        {"bars_601full.mp4", "bars_truth.0003.png", false, 320, 180},
        {"bars_untagged.mp4", "bars_truth.0003.png", false, 320, 180},
        {"bars_709tv_odd.mp4", "bars_odd_truth.0003.png", false, 321, 181},
    };
    int failures = 0;
    for (const Clip& clip : clips) {
        const QString path = QDir(dir).filePath(clip.name);
        jefe::qt::setDefaultTextureFormat(clip.sixteen ? GFC_16HALF : GFC_8BPC);
        loadFileIntoPlate(0, path);
        const bool loaded = waitUntilLoaded(
            [&] {
                const jefe::qt::TrackTimelineState st = jefe::qt::getTrackTimelineState(0);
                return st.loadedCount == 8 && QString::fromStdString(st.label).contains(clip.name);
            }, 10000);
        if (!loaded) {
            printf("VIDEO-COLOUR-TEST %s: FAIL only %d of 8 frames loaded\n", clip.name,
                   jefe::qt::getTrackTimelineState(0).loadedCount);
            ++failures;
            continue;
        }
        jefe::qt::seekToFrame(3);

        jefe::qt::RenderParams p;
        p.quadrant = 0;
        p.format = 5;  // PNG
        p.formatString = "png";
        p.from = 3;
        p.to = 3;
        p.padding = 4;
        p.scale = 1.0f;
        p.bitsPerChannel = clip.sixteen ? 16 : 8;
        p.path = outDir.toStdString();
        p.prefix = QString(clip.name).replace('.', '_').toStdString() + "_";
        const QString renderPath = QString::fromStdString(jefe::qt::previewRenderFilename(p));
        viewport_->makeCurrent();
        jefe::qt::triggerSyncRender(p);
        viewport_->doneCurrent();

        const Rgb16Image truth = loadRgb16(QDir(dir).filePath(clip.truth));
        const Rgb16Image got = loadRgb16(renderPath);
        if (truth.w == 0 || got.w == 0) {
            printf("VIDEO-COLOUR-TEST %s: FAIL cannot read %s or %s\n", clip.name, clip.truth,
                   renderPath.toLocal8Bit().constData());
            ++failures;
            continue;
        }
        bool ok = true;
        if (got.w != clip.w || got.h != clip.h || truth.w != clip.w || truth.h != clip.h) {
            printf("  %s: rendered %dx%d, truth %dx%d, expected %dx%d\n", clip.name, got.w, got.h,
                   truth.w, truth.h, clip.w, clip.h);
            ok = false;
        }
        int maxD = 0;
        double sumD = 0;
        long long n = 0;
        // 16-bit: compare with the clip's own decoded planes, so ProRes compression loss cancels out
        // and the limit measures the GPU path alone.
        Rgb16Image ref;
        if (ok && clip.sixteen) {
            QString refErr;
            ref = decodedReference709Video(path, 2, refErr);  // timeline frame 3
            if (ref.w != got.w || ref.h != got.h) {
                printf("  %s: FAIL no decoded-plane reference (%s)\n", clip.name, refErr.toLocal8Bit().constData());
                ok = false;
            } else {
                // Sanity that the clip really is the bars: encoder loss on the
                // interiors (max reported only; it moves with the encoder).
                const std::vector<char> m = interiorMask(truth);
                int encMax = 0;
                double encSum = 0;
                long long encN = 0;
                for (int y = 0; y < truth.h; ++y)
                    for (int x = 0; x < truth.w; ++x) {
                        if (!m[size_t(y) * truth.w + x]) continue;
                        for (int c = 0; c < 3; ++c) {
                            const int d = std::abs(int(ref.at(x, y, c)) - int(truth.at(x, y, c)));
                            encMax = std::max(encMax, d);
                            encSum += d;
                            ++encN;
                        }
                    }
                const double encMean = encN ? encSum / double(encN) : 1e9;
                const bool encOk = encMean <= 64.0;
                printf("  %s: %s encoded clip vs RGB truth: mean |d| %.3f (<= 64.0), max |d| %d (not gated)\n",
                       clip.name, encOk ? "ok" : "FAIL", encMean, encMax);
                ok = encOk;
            }
        }
        if (ok) {
            const std::vector<char> mask = interiorMask(truth);
            for (int y = 0; y < truth.h; ++y)
                for (int x = 0; x < truth.w; ++x) {
                    if (!mask[size_t(y) * truth.w + x]) continue;
                    for (int c = 0; c < 3; ++c) {
                        const int d = clip.sixteen
                                          ? std::abs(int(got.at(x, y, c)) - int(ref.at(x, y, c)))
                                          : std::abs(int(got.at(x, y, c) >> 8) - int(truth.at(x, y, c) >> 8));
                        maxD = std::max(maxD, d);
                        sumD += d;
                        ++n;
                    }
                }
            const double mean = n ? sumD / double(n) : 0.0;
            const int maxAllowed = clip.sixteen ? 256 : 2;
            const double meanAllowed = clip.sixteen ? 64.0 : 0.5;
            ok = n > 0 && maxD <= maxAllowed && mean <= meanAllowed;
            printf("  %s: %s %d interior samples, max |d| %d (<= %d), mean |d| %.3f (<= %.1f) [%s]\n",
                   clip.name, ok ? "ok" : "FAIL", int(n), maxD, maxAllowed, mean, meanAllowed,
                   clip.sixteen ? "16-bit" : "8-bit");

            if (clip.sixteen) {
                // Grey ramp rows: > 16 distinct values off the 8-bit grid (v % 257 != 0), >= 75% of the reference's
                // levels and mean |d| <= 32, which catches an 8-bit texture behind the 16F FBO (developer_notes.md §38).
                std::set<int> distinct, refDistinct;
                int offGrid = 0;
                double rampSum = 0;
                long long rampN = 0;
                for (int y = 0; y < truth.h; ++y) {
                    std::set<int> rowLevels;
                    for (int x = 0; x < truth.w; ++x)
                        if (truth.at(x, y, 0) == truth.at(x, y, 1) && truth.at(x, y, 1) == truth.at(x, y, 2))
                            rowLevels.insert(truth.at(x, y, 0));
                    if (rowLevels.size() < 32) continue;
                    for (int x = 0; x < truth.w; ++x) {
                        const int t0 = truth.at(x, y, 0);
                        if (t0 <= 0 || t0 >= 65535 || truth.at(x, y, 1) != t0) continue;
                        const int v = got.at(x, y, 1);
                        if (distinct.insert(v).second && v % 257 != 0) ++offGrid;
                        refDistinct.insert(ref.at(x, y, 1));
                        for (int c = 0; c < 3; ++c) {
                            rampSum += std::abs(int(got.at(x, y, c)) - int(ref.at(x, y, c)));
                            ++rampN;
                        }
                    }
                }
                const double rampMean = rampN ? rampSum / double(rampN) : 1e9;
                const bool precise = distinct.size() > 16 && offGrid > 16 &&
                                     distinct.size() * 4 >= refDistinct.size() * 3 && rampMean <= 32.0;
                printf("  %s: %s ramp has %d distinct values (reference %d, need >= 75%%), %d not on the 8-bit grid "
                       "(> 16), mean |d| %.3f vs reference (<= 32)\n",
                       clip.name, precise ? "ok" : "FAIL", int(distinct.size()), int(refDistinct.size()), offGrid,
                       rampMean);
                ok = ok && precise;
            } else {
                // Filmstrip thumbnail vs the 8-bit render at the thumbnail's
                // grid. Timeline frame 3 is thumbnail index 2 (0-based).
                const jefe::qt::ThumbPixels th = jefe::qt::getTrackThumbnail(0, 2);
                bool thumbOk = th.present && th.w > 0 && th.h > 0;
                int tMax = 0, tN = 0;
                if (thumbOk) {
                    for (int y = 0; y < th.h; ++y)
                        for (int x = 0; x < th.w; ++x) {
                            const int sx = x * got.w / th.w, sy = y * got.h / th.h;
                            if (!mask[size_t(sy) * truth.w + sx]) continue;
                            for (int c = 0; c < 3; ++c) {
                                const int d = std::abs(int(th.rgba[(size_t(y) * th.w + x) * 4 + c]) -
                                                       int(got.at(sx, sy, c) >> 8));
                                tMax = std::max(tMax, d);
                            }
                            ++tN;
                        }
                    thumbOk = tN > 0 && tMax <= 2;
                }
                printf("  %s: %s thumbnail %dx%d, %d interior samples, max |d| %d (<= 2)\n", clip.name,
                       thumbOk ? "ok" : "FAIL", th.w, th.h, tN, tMax);
                ok = ok && thumbOk;
            }
        }
        if (!ok) ++failures;
    }
    jefe::qt::setDefaultTextureFormat(savedDepth);
    jefe::qt::setThumbnailsEnabled(savedThumbs);
    printf("VIDEO-COLOUR-TEST %s (%d of 4 clips failed)\n", failures ? "FAIL" : "PASS", failures);
    fflush(stdout);
    return failures ? 2 : 0;
}

int MainWindow_Qt::runHeadlessVideoPerfTest(const QString& movie) {
    if (!viewport_) { printf("VIDEO-PERF FAIL: no viewport\n"); fflush(stdout); return 2; }
    if (!QFileInfo(movie).isFile()) {
        printf("VIDEO-PERF FAIL: no such movie %s\n", movie.toLocal8Bit().constData());
        fflush(stdout);
        return 2;
    }
    jefe::qt::setActivePlate(0);
    QElapsedTimer t;
    t.start();
    loadFileIntoPlate(0, movie);  // starts the track's sequence load
    const int frameCount = jefe::qt::getTrackTimelineState(0).numFrames;
    // Done when every frame is in, or when loading stops short (memory limit):
    // no new frame for 3 s.
    int lastCount = -1;
    qint64 lastChange = 0;
    waitUntilLoaded([&] {
        const int c = jefe::qt::getTrackTimelineState(0).loadedCount;
        if (c != lastCount) { lastCount = c; lastChange = t.elapsed(); }
        return (frameCount > 0 && c >= frameCount) || t.elapsed() - lastChange > 3000;
    }, 600000);
    const int loadedCount = std::max(lastCount, 0);
    const double secs = (loadedCount >= frameCount ? t.elapsed() : lastChange) / 1000.0;
    const double fps = secs > 0 ? loadedCount / secs : 0.0;
    printf("VIDEO-PERF decode+upload: %d frames in %.2f s = %.1f fps (%d of %d frames in the track)\n",
           loadedCount, secs, fps, loadedCount, frameCount);
    fflush(stdout);

    // Play the loaded frames for 5 s and read the on-screen (EMA) FPS.
    const float target = jefe::qt::getTargetFPS();
    jefe::qt::setLoopMode(1);
    jefe::qt::seekToFrame(1);
    if (!jefe::qt::isPlaying()) jefe::qt::togglePlayFwd();
    waitUntilLoaded([&t, start = t.elapsed()] { return t.elapsed() - start >= 5000; }, 6000);
    const float played = jefe::qt::getMeasuredFPS();
    if (jefe::qt::isPlaying()) jefe::qt::togglePlayFwd();
    const bool rateOk = target > 0 && std::abs(played - target) <= 0.02f * target;
    printf("VIDEO-PERF playback: %.2f fps measured (EMA), target %.3f fps\n", played, target);

    // Reference: the decoder alone, sequentially (no conversion, no upload),
    // so the numbers above can be read against the decode ceiling.
    {
        gfcMovieReader reader;
        std::string rerr;
        if (reader.open(movie.toStdString(), &rerr)) {
            const int64_t n = std::min<int64_t>(reader.info().frameCount, loadedCount);
            QElapsedTimer d;
            d.start();
            int64_t decoded = 0;
            for (int64_t i = 0; i < n; ++i) {
                gfcMovieFrame f;
                if (!reader.readFrame(i, f, &rerr)) break;
                ++decoded;
            }
            const double ds = d.elapsed() / 1000.0;
            printf("VIDEO-PERF decode only: %lld frames in %.2f s = %.1f fps\n", (long long)decoded, ds,
                   ds > 0 ? decoded / ds : 0.0);
        }
    }
    const bool pass = fps >= 24.0 && rateOk && loadedCount > 0;
    printf("VIDEO-PERF %s\n", pass ? "PASS" : "FAIL");
    fflush(stdout);
    return pass ? 0 : 2;
}

int MainWindow_Qt::runHeadlessFXMultiTest(const QString& imagePath) {
    if (!viewport_) { printf("FX-MULTI FAIL: no viewport\n"); fflush(stdout); return 2; }

    loadFileIntoPlate(0, imagePath);
    loadFileIntoPlate(1, imagePath);
    jefe::qt::setAllPlatesShowPreview(true);
    jefe::qt::setFramingMode(FRAMINGDOUBLE_ID);   // side-by-side: plate 0 = left, plate 1 = right

    auto grab = [&]() -> QImage {
        QImage img = viewport_->grabFramebuffer();
        return img.isNull() ? img : img.convertToFormat(QImage::Format_RGBA8888);
    };
    // Mean per-channel value of a half ("brightness"): ~0 means a black plate.
    auto halfMean = [](const QImage& img, bool leftHalf) -> double {
        if (img.isNull()) return -1.0;
        const int W = img.width(), H = img.height(), midx = W / 2;
        double sum = 0; long long n = 0;
        for (int y = 0; y < H; ++y) {
            const uchar* r = img.constScanLine(y);
            const int x0 = leftHalf ? 0 : midx, x1 = leftHalf ? midx : W;
            for (int x = x0; x < x1; ++x) { sum += (r[x*4]+r[x*4+1]+r[x*4+2])/3.0; ++n; }
        }
        return n ? sum/double(n) : 0.0;
    };
    // Mean abs per-channel diff of a half between two grabs.
    auto halfDiff = [](const QImage& a, const QImage& b, bool leftHalf) -> double {
        if (a.isNull() || b.isNull() || a.size() != b.size()) return -1.0;
        const int W = a.width(), H = a.height(), midx = W / 2;
        double sum = 0; long long n = 0;
        for (int y = 0; y < H; ++y) {
            const uchar* ra = a.constScanLine(y); const uchar* rb = b.constScanLine(y);
            const int x0 = leftHalf ? 0 : midx, x1 = leftHalf ? midx : W;
            for (int x = x0*4; x < x1*4; ++x) { sum += std::abs(int(ra[x])-int(rb[x])); ++n; }
        }
        return n ? sum/double(n) : 0.0;
    };

    const QImage baseline = grab();
    printf("FX-MULTI baseline: leftHalf(plate0)=%.2f  rightHalf(plate1)=%.2f\n",
           halfMean(baseline, true), halfMean(baseline, false)); fflush(stdout);

    // Add an FX to plate 0 (left) ONLY.
    jefe::qt::setActivePlate(0);
    const std::vector<std::string> names = jefe::qt::getAvailableFXNames();
    int fxIndex = -1;
    for (int i = 0; i < (int)names.size(); ++i)
        if (names[i].find("Flip Horizontal") != std::string::npos) { fxIndex = i; break; }
    if (fxIndex < 0) { printf("FX-MULTI FAIL: 'Flip Horizontal' not found\n"); fflush(stdout); return 3; }
    jefe::qt::addFXToActivePlate(fxIndex);

    const QImage afterFx = grab();
    const double rightMean = halfMean(afterFx, false);
    const double leftDiff  = halfDiff(baseline, afterFx, true);   // plate 0: flip → should change
    const double rightDiff = halfDiff(baseline, afterFx, false);  // plate 1: no FX → should NOT change
    printf("FX-MULTI after-fx: leftHalf(plate0)=%.2f  rightHalf(plate1)=%.2f\n",
           halfMean(afterFx, true), rightMean); fflush(stdout);
    printf("FX-MULTI diff vs baseline: leftHalf(flip)=%.3f  rightHalf(sibling)=%.3f\n",
           leftDiff, rightDiff); fflush(stdout);

    // PASS: sibling plate 1 is NOT black (no FBO-leak) AND barely changed,
    // while plate 0 visibly changed (the flip actually applied on screen).
    const bool siblingOk   = rightMean > 1.0 && rightDiff < 1.0;
    const bool fxApplied   = leftDiff   > 1.0;
    const bool pass = siblingOk && fxApplied;
    printf("FX-MULTI %s: siblingNotBlack&Stable=%d  fxAppliedOnScreen=%d\n",
           pass ? "PASS" : "FAIL", (int)siblingOk, (int)fxApplied); fflush(stdout);
    return pass ? 0 : 1;
}

int MainWindow_Qt::runHeadlessPlateFrameTest() {
    namespace pl = jefe::platelayout;
    if (!viewport_) { printf("PLATE-FRAME-TEST FAIL: no viewport\n"); fflush(stdout); return 2; }

    QTemporaryDir tmp;
    if (!tmp.isValid()) { printf("PLATE-FRAME-TEST FAIL: no temp dir\n"); fflush(stdout); return 2; }
    const QString grey = tmp.path() + "/grey.png";
    QImage greyImg(256, 256, QImage::Format_RGB888);
    greyImg.fill(QColor(128, 128, 128));
    if (!greyImg.save(grey)) { printf("PLATE-FRAME-TEST FAIL: cannot write %s\n", grey.toLocal8Bit().constData()); fflush(stdout); return 2; }
    for (int i = 0; i < 4; ++i) loadFileIntoPlate(i, grey);
    jefe::qt::setAllPlatesShowPreview(true);

    auto isAccent = [](const uchar* px) {
        return std::abs(int(px[0]) - pl::kAccentR) <= 16 && std::abs(int(px[1]) - pl::kAccentG) <= 16
            && std::abs(int(px[2]) - pl::kAccentB) <= 16;
    };
    // Repaint at the current framing/active plate, then grab (device pixels, top-down).
    auto grabAt = [&](int framing, int active) -> QImage {
        jefe::qt::setFramingMode(framing);
        jefe::qt::setActivePlate(active);
        viewport_->update();
        QCoreApplication::processEvents();
        viewport_->repaint();
        QCoreApplication::processEvents();
        QImage img = viewport_->grabFramebuffer();
        return img.isNull() ? img : img.convertToFormat(QImage::Format_RGBA8888);
    };
    // Fraction of accent pixels along a horizontal run [x0,x1) at row y, or a vertical run [y0,y1) at column x.
    auto rowFrac = [&](const QImage& img, int y, int x0, int x1) {
        int n = 0, hit = 0;
        if (y < 0 || y >= img.height()) return -1.0;
        const uchar* r = img.constScanLine(y);
        for (int x = std::max(0, x0); x < std::min(img.width(), x1); ++x, ++n) hit += isAccent(r + x * 4);
        return n ? double(hit) / n : -1.0;
    };
    auto colFrac = [&](const QImage& img, int x, int y0, int y1) {
        int n = 0, hit = 0;
        if (x < 0 || x >= img.width()) return -1.0;
        for (int y = std::max(0, y0); y < std::min(img.height(), y1); ++y, ++n) hit += isAccent(img.constScanLine(y) + x * 4);
        return n ? double(hit) / n : -1.0;
    };
    auto cellOf = [](const std::vector<pl::Cell>& cells, int plate) {
        for (const pl::Cell& c : cells) if (c.plate == plate) return c;
        return pl::Cell{-1, 0, 0, 0, 0};
    };
    const int t = pl::activeFrameThicknessPx(float(viewport_->devicePixelRatioF()));
    bool allPass = true;
    auto report = [&](const char* name, bool pass, const QString& detail) {
        printf("PLATE-FRAME-TEST %s: %s (%s)\n", name, pass ? "PASS" : "FAIL", detail.toLocal8Bit().constData());
        fflush(stdout);
        allPass = allPass && pass;
    };

    {   // 2x2, active plate 1: top row of plate 1's cell is accent, plate 0's is not.
        const QImage img = grabAt(FRAMINGQUAD_ID, 1);
        const auto cells = pl::cellsFor(FRAMINGQUAD_ID, img.width(), img.height());
        const pl::Cell a = cellOf(cells, 1), o = cellOf(cells, 0);
        const double fa = rowFrac(img, a.y, a.x + t, a.x + a.w - t);
        const double fo = rowFrac(img, o.y, o.x + t, o.x + o.w - t);
        report("FRAME 2x2", !img.isNull() && a.plate == 1 && o.plate == 0 && fa >= 0.9 && fo >= 0.0 && fo <= 0.01,
               QString("fraction=%1 other=%2 t=%3 %4x%5").arg(fa).arg(fo).arg(t).arg(img.width()).arg(img.height()));
    }
    {   // 2x1, active plate 0: left column of the left cell is accent, right column of the right cell is not.
        const QImage img = grabAt(FRAMINGDOUBLE_ID, 0);
        const auto cells = pl::cellsFor(FRAMINGDOUBLE_ID, img.width(), img.height());
        const pl::Cell a = cellOf(cells, 0), o = cellOf(cells, 1);
        const double fa = colFrac(img, 0, a.y + t, a.y + a.h - t);
        const double fo = colFrac(img, o.x + o.w - 1, o.y + t, o.y + o.h - t);
        report("FRAME 2x1", !img.isNull() && a.plate == 0 && o.plate == 1 && fa >= 0.9 && fo >= 0.0 && fo <= 0.01,
               QString("fraction=%1 other=%2").arg(fa).arg(fo));
    }
    {   // 1x1: no accent on the outer 3-pixel border.
        const QImage img = grabAt(FRAMINGSINGLE_ID, 0);
        int hits = 0;
        for (int y = 0; y < img.height(); ++y) {
            const uchar* r = img.constScanLine(y);
            for (int x = 0; x < img.width(); ++x) {
                const bool border = x < 3 || y < 3 || x >= img.width() - 3 || y >= img.height() - 3;
                if (border && isAccent(r + x * 4)) ++hits;
            }
        }
        report("FRAME 1x1", !img.isNull() && hits == 0, QString("accentBorderPixels=%1").arg(hits));
    }
    {   // render: the frame is screen-only; a rendered frame of the active plate carries none.
        grabAt(FRAMINGQUAD_ID, 1);
        jefe::qt::RenderParams p;
        p.quadrant     = 1;
        p.format       = 5;        // PNG (8-bit FBO)
        p.formatString = "png";
        const int frame = jefe::qt::getCurrentFrame();
        p.from = frame; p.to = frame;
        p.padding = 4; p.scale = 1.0f;
        p.path   = tmp.path().toStdString();
        p.prefix = "plateframe_";
        const QString fname = QString::fromStdString(jefe::qt::previewRenderFilename(p));
        viewport_->makeCurrent();
        jefe::qt::triggerSyncRender(p);
        viewport_->doneCurrent();
        QImage img(fname);
        int hits = 0;
        if (!img.isNull()) {
            img = img.convertToFormat(QImage::Format_RGBA8888);
            for (int y = 0; y < img.height(); ++y) {
                const uchar* r = img.constScanLine(y);
                for (int x = 0; x < img.width(); ++x) hits += isAccent(r + x * 4);
            }
        }
        report("FRAME render", !img.isNull() && hits == 0,
               QString("accentPixels=%1 %2x%3").arg(hits).arg(img.width()).arg(img.height()));
    }

    printf("PLATE-FRAME-TEST %s\n", allPass ? "PASS" : "FAIL");
    fflush(stdout);
    return allPass ? 0 : 2;
}

void MainWindow_Qt::openPreferences(const QString& section) {
    // Modal — settings persist on Done via jefe::qt::writePreferences() inside the dialog.
    // Live preview: repaint the viewport as viewport-affecting settings change.
    PreferencesWindow_Qt dlg(this);
    if (!section.isEmpty()) dlg.showSection(section);
    connect(&dlg, &PreferencesWindow_Qt::viewportRepaintRequested,
            this, [this]() { if (viewport_) viewport_->update(); });
    // Done saves the shortcut preset, so the first-launch banner has had its answer.
    if (dlg.exec() == QDialog::Accepted && shortcutsBanner_) shortcutsBanner_->hide();
}

void MainWindow_Qt::maybeShowShortcutsBanner(bool isTestRun) {
    if (shortcutsBanner_ && ShortcutsBanner_Qt::shouldShow(QSettings(), isTestRun))
        shortcutsBanner_->show();
}

int MainWindow_Qt::runHeadlessPlateManagerTest(const QString& shotsDir) {
    if (!plateDock_ || !plateManagerWidget_) {
        printf("PLATEMANAGER-TEST FAIL: no plate dock\n"); fflush(stdout); return 2;
    }
    // Bottom dock area, 1x1: the wide-short card form.
    auto settle = []() { for (int i = 0; i < 4; ++i) QCoreApplication::processEvents(); };
    // Sizes are right only a tick or two after a dock move or resize (§11).
    auto settleFor = [](int ms) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    };
    jefe::qt::setFramingMode(FRAMINGSINGLE_ID);
    plateDock_->setFloating(false);
    addDockWidget(Qt::BottomDockWidgetArea, plateDock_);
    plateDock_->show();
    settle();
    auto* card = plateDock_->findChild<PlateCard_Qt*>("plate.0.card");
    if (!card) { printf("PLATEMANAGER-TEST FAIL: no plate.0.card\n"); fflush(stdout); return 2; }
    // Measured on fa7b182, before the card moved to two 24 px rows (cardH=84).
    constexpr int kBaselineDockH = 202;
    // The spec asks for "about today's height": a few px of header, theme or font drift
    // must not fail the Timeline checks below, but a third card row (+78) must.
    constexpr int kDockHTolerance = 4;
    printf("PLATEMANAGER-TEST current cardH=%d dockH=%d (baseline dockH=%d)\n", card->sizeHint().height(),
           plateDock_->height(), kBaselineDockH);

    namespace ui = jefe::qt::ui;
    bool allPass = true;
    auto report = [&](const char* name, bool pass, const QString& detail) {
        printf("PLATEMANAGER-TEST %s: %s (%s)\n", name, pass ? "PASS" : "FAIL", qPrintable(detail));
        fflush(stdout);
        allPass = allPass && pass;
    };

    {   // Two rows of controls, a row gap and the card margins, plus a 1 px frame each side;
        // every card, so the active (bordered) and inactive cards are both measured.
        plateManagerWidget_->refreshAllCards();
        settle();
        const int budget = 2 * ui::kControlH + ui::kGapTight + 2 * ui::kGap + 2;
        int h = 0;
        QStringList each;
        for (auto* c : plateDock_->findChildren<PlateCard_Qt*>()) {
            h = std::max(h, c->sizeHint().height());
            each << QString("%1:%2%3").arg(c->id()).arg(c->sizeHint().height()).arg(c->property("active").toBool() ? "*" : "");
        }
        report("CARD height", h > 0 && h <= budget, QString("max sizeHint %1 <= %2 [%3]").arg(h).arg(budget).arg(each.join(" ")));
    }
    {   // Every named control is 24 px tall and sits on one of exactly two rows.
        QStringList wrong;
        QList<int> rows;
        int n = 0;
        for (QWidget* w : card->findChildren<QWidget*>()) {
            if (!w->objectName().startsWith("plate.0.") || qobject_cast<QLabel*>(w) || !w->isVisibleTo(card)) continue;
            ++n;
            const int y = w->mapTo(card, QPoint(0, 0)).y();
            if (!rows.contains(y)) rows.append(y);
            if (w->height() != ui::kControlH) wrong << QString("%1=%2").arg(w->objectName()).arg(w->height());
        }
        std::sort(rows.begin(), rows.end());
        QStringList ys;
        for (int y : rows) ys << QString::number(y);
        report("CARD rows", n > 0 && wrong.isEmpty() && rows.size() == 2,
               QString("%1 controls, rows y=[%2]%3").arg(n).arg(ys.join(",")).arg(wrong.isEmpty() ? QString() : " height " + wrong.join(" ")));
    }
    {   // Two cards side by side beside the Timeline in a 1280 window: the card limit is the
        // 1280 row budget less the grid's side margins and one gap, halved. Zoom/X/Y/Rot live
        // in the Transform popup, Con/Bri/Sat in the Color popup.
        const int timelineMin = timelineMinWidth();
        const int budget1280 = 1280 - (timelineMin + ui::kGap);
        const int maxCardW = (budget1280 - 2 * ui::kGapTight - ui::kGap) / 2;
        const int w = card->sizeHint().width();
        QStringList wrong;
        QStringList shownPopups;
        const struct { const char* leaf; std::vector<const char*> spins; } popups[] = {
            {"transform", {"zoom.spin", "panx.spin", "pany.spin", "rotation.spin"}},
            {"color", {"contrast.spin", "brightness.spin", "saturation.spin"}}};
        for (const auto& pp : popups) {
            auto* btn = card->findChild<QToolButton*>(QString("plate.0.%1.button").arg(pp.leaf));
            auto* popup = card->findChild<QWidget*>(QString("plate.0.%1.popup").arg(pp.leaf));
            if (!btn || !popup) { wrong << QString("%1 missing").arg(pp.leaf); continue; }
            btn->click();
            settle();
            if (popup->isVisible()) shownPopups << pp.leaf;
            else wrong << QString("%1 popup not shown").arg(pp.leaf);
            for (const char* leaf : pp.spins) {
                auto* sp = card->findChild<QWidget*>(QString("plate.0.%1").arg(leaf));
                if (!sp || !popup->isAncestorOf(sp) || !sp->isVisible() || sp->height() != ui::kControlH)
                    wrong << QString("%1=%2").arg(leaf).arg(sp ? sp->height() : -1);
            }
            const auto v = ui::checkDensity(popup);
            for (const auto& x : v) wrong << QString("%1:%2").arg(x.rule, x.widgetPath);
            popup->hide();
            settle();
        }
        report("CARD width", w <= maxCardW && wrong.isEmpty(),
               QString("sizeHint %1 <= %2 (1280 budget %3), popups shown [%4]%5").arg(w).arg(maxCardW).arg(budget1280)
                   .arg(shownPopups.join(",")).arg(wrong.isEmpty() ? QString(", spins 24 px") : " bad " + wrong.join(" ")));
        // Diagnostic: the wide-short rows' widths, control by control.
        QStringList parts;
        for (QWidget* x : card->findChildren<QWidget*>()) {
            if (!x->isVisibleTo(card) || x->parentWidget() == card || (!qobject_cast<QLabel*>(x) && !x->objectName().startsWith("plate.0."))) continue;
            if (x->parentWidget() && x->parentWidget()->parentWidget() != card) continue;
            parts << QString("%1@%2+%3").arg(qobject_cast<QLabel*>(x) ? qobject_cast<QLabel*>(x)->text() : x->objectName().mid(8))
                         .arg(x->mapTo(card, QPoint(0, 0)).x()).arg(x->width());
        }
        printf("PLATEMANAGER-TEST card parts: %s\n", qPrintable(parts.join(" ")));
    }
    {   // UI-test locators keep resolving.
        const char* leaves[] = {"track.combo", "track.label", "layer.combo", "aspect.combo", "flip.button", "flop.button",
                                "rgba.button", "zoom.spin", "panx.spin", "pany.spin", "rotation.spin", "lut.combo",
                                "gamma.spin", "exposure.spin", "contrast.spin", "brightness.spin", "saturation.spin"};
        QStringList missing;
        for (const char* leaf : leaves)
            if (!card->findChild<QWidget*>(QString("plate.0.%1").arg(leaf))) missing << leaf;
        report("CARD locators", missing.isEmpty(), missing.isEmpty() ? QString("all %1 found").arg(int(std::size(leaves)))
                                                                     : "missing " + missing.join(" "));
    }
    {   // The active cue is a dynamic property, never a stylesheet on the card.
        // A repeat call must not re-polish: refreshAllCards runs it on every viewport event.
        // Under the style sheet style a re-polish sends neither StyleChange nor Polish, so the
        // property write that precedes it (DynamicPropertyChange) is counted too.
        struct StyleEventCounter : QObject {
            int n = 0;
            bool eventFilter(QObject*, QEvent* e) override {
                if (e->type() == QEvent::StyleChange || e->type() == QEvent::Polish ||
                    e->type() == QEvent::DynamicPropertyChange) ++n;
                return false;
            }
        } counter;
        card->setActiveHighlight(true);
        card->installEventFilter(&counter);
        card->setActiveHighlight(true);
        QCoreApplication::processEvents();
        card->removeEventFilter(&counter);
        const bool active = card->property("active").toBool();
        const bool noSheet = card->styleSheet().isEmpty();
        report("CARD highlight", active && noSheet && counter.n == 0,
               QString("active=%1 styleSheet=%2 chars, style events on repeat=%3")
                   .arg(active).arg(card->styleSheet().size()).arg(counter.n));
        plateManagerWidget_->refreshAllCards();
    }
    printf("PLATEMANAGER-TEST card size %dx%d\n", card->sizeHint().width(), card->sizeHint().height());
    {   // Narrow-tall form (side dock): every control 24 px tall and no density violations.
        PlateCard_Qt narrow(0);
        narrow.setVertical(true);
        narrow.show();
        settle();
        QStringList wrong;
        int n = 0;
        for (QWidget* w : narrow.findChildren<QWidget*>()) {
            if (!w->objectName().startsWith("plate.0.") || qobject_cast<QLabel*>(w) || !w->isVisibleTo(&narrow)) continue;
            ++n;
            if (w->height() != ui::kControlH) wrong << QString("%1=%2").arg(w->objectName()).arg(w->height());
        }
        const auto v = ui::checkDensity(&narrow);
        report("CARD narrow", n > 0 && wrong.isEmpty() && v.isEmpty(),
               QString("%1 controls, size %2x%3, %4 density violation(s)%5").arg(n)
                   .arg(narrow.sizeHint().width()).arg(narrow.sizeHint().height()).arg(int(v.size()))
                   .arg(wrong.isEmpty() ? QString() : " height " + wrong.join(" ")));
        for (const auto& x : v) printf("    %s %s: %s\n", qPrintable(x.rule), qPrintable(x.widgetPath), qPrintable(x.detail));
        narrow.hide();
    }
    {   // Informational: the density checker's view of the card (the dock-wide gate comes later).
        const auto v = ui::checkDensity(card);
        printf("PLATEMANAGER-TEST density %d violation(s)\n", int(v.size()));
        for (const auto& x : v) printf("    %s %s: %s\n", qPrintable(x.rule), qPrintable(x.widgetPath), qPrintable(x.detail));
    }

    // ---- Modes and arrangement. Bottom dock (Row shape); framing changes go
    // through the bridge and then refreshAllCards, never through a shortcut.
    namespace pl = jefe::platelayout;
    PlateManager_Qt* pm = plateManagerWidget_;
    auto ids = [](std::initializer_list<int> l) { return QList<int>(l); };
    auto idStr = [](const QList<int>& l) {
        QStringList out;
        for (int i : l) out << QString::number(i);
        return "{" + out.join(",") + "}";
    };
    auto layout = [&](int framing) {
        jefe::qt::setFramingMode(framing);
        pm->refreshAllCards();
        settle();
    };
    report("MODE default", pm->mode() == pl::PlateMode::Visible,
           QString("mode=%1 (want 1 Visible on a fresh config)").arg(int(pm->mode())));
    {
        pm->setMode(pl::PlateMode::Visible);
        const struct { int framing; const char* name; QList<int> want; } cases[] = {
            {FRAMINGSINGLE_ID, "S", ids({0})}, {FRAMINGDOUBLE_ID, "D", ids({0, 1})},
            {FRAMINGDOUBLEVERT_ID, "V", ids({0, 1})}, {FRAMINGQUAD_ID, "Q", ids({0, 1, 2, 3})}};
        bool ok = true;
        QStringList got;
        for (const auto& c : cases) {
            layout(c.framing);
            ok = ok && pm->shownPlateIds() == c.want;
            got << QString("%1=%2").arg(c.name, idStr(pm->shownPlateIds()));
        }
        report("MODE visible", ok, got.join(" "));
    }
    {
        pm->setMode(pl::PlateMode::Active);
        layout(FRAMINGQUAD_ID);
        jefe::qt::setActivePlate(3);
        pm->refreshAllCards();
        settle();
        const QList<int> first = pm->shownPlateIds();
        const pl::Cell c2 = pl::cellsFor(FRAMINGQUAD_ID, pm->miniMap()->width(), pm->miniMap()->height())[2];
        const QPointF at(c2.x + c2.w / 2.0, c2.y + c2.h / 2.0);
        QMouseEvent press(QEvent::MouseButtonPress, at, pm->miniMap()->mapToGlobal(at),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(pm->miniMap(), &press);
        const int activeAfter = jefe::qt::getActivePlate();
        pm->refreshAllCards();
        settle();
        report("MODE active", first == ids({3}) && activeAfter == 2 && pm->shownPlateIds() == ids({2}),
               QString("Q active 3 -> %1; minimap click cell 2 -> active %2, shown %3")
                   .arg(idStr(first)).arg(activeAfter).arg(idStr(pm->shownPlateIds())));
    }
    {
        pm->setMode(pl::PlateMode::All);
        layout(FRAMINGDOUBLE_ID);
        const bool off = pm->cardOffscreen(2) && pm->cardOffscreen(3) && !pm->cardOffscreen(0) && !pm->cardOffscreen(1);
        report("MODE all", pm->shownPlateIds() == ids({0, 1, 2, 3}) && off,
               QString("D -> %1, offscreen 0..3 = %2%3%4%5").arg(idStr(pm->shownPlateIds()))
                   .arg(pm->cardOffscreen(0)).arg(pm->cardOffscreen(1)).arg(pm->cardOffscreen(2)).arg(pm->cardOffscreen(3)));
        const int stored = QSettings().value("PlateManager/mode", -1).toInt();
        report("MODE persisted", stored == 2, QString("PlateManager/mode=%1").arg(stored));
    }
    {
        pm->setMode(pl::PlateMode::Visible);
        layout(FRAMINGQUAD_ID);
        jefe::qt::setActivePlate(2);
        pm->refreshAllCards();
        settle();
        layout(FRAMINGDOUBLE_ID);
        auto* card0 = plateDock_->findChild<PlateCard_Qt*>("plate.0.card");
        auto* card2 = plateDock_->findChild<PlateCard_Qt*>("plate.2.card");
        const bool hl = card0 && card0->property("active").toBool() && card2 && !card2->property("active").toBool();
        report("ACTIVE follows layout",
               jefe::qt::getActivePlate() == 0 && pm->miniMap()->activePlate() == 0 && hl,
               QString("Q active 2 -> D: active %1, minimap %2, card0 active=%3")
                   .arg(jefe::qt::getActivePlate()).arg(pm->miniMap()->activePlate())
                   .arg(card0 ? card0->property("active").toBool() : false));
    }
    {   // Cards per row follow the budget. Two cards (2x1): a docked four-card row would widen
        // the window past the screen and its resize would reset the budget; the four-wide
        // row is covered by the platelayout model test.
        // At 1280 the window's own budget fits two cards, so the panel is wide enough for the
        // two-column case (a row also caps its columns at the panel's actual width).
        resize(1280, 800);
        pm->setMode(pl::PlateMode::Visible);
        layout(FRAMINGDOUBLE_ID);
        settleFor(300);   // let pending budget updates from earlier resizes land first
        int cardW = 0;
        for (auto* c : plateDock_->findChildren<PlateCard_Qt*>()) cardW = std::max(cardW, c->sizeHint().width());
        // setRowBudget reflows synchronously; read the cells before the event loop runs, or a
        // pending budget update from the window would overwrite the test budget.
        const int panelW = pm->width();
        pm->setRowBudget(4000);
        const QPoint wide1 = pm->cardCell(1);
        const int oneCard = cardW + 2 * ui::kGapTight;   // card plus the grid's side margins
        pm->setRowBudget(oneCard);
        const QPoint narrow1 = pm->cardCell(1);
        report("ROW cells", pm->cardCell(0) == QPoint(0, 0) && wide1 == QPoint(1, 0) && narrow1 == QPoint(0, 1),
               QString("2x1: budget 4000 cell1=(%1,%2); budget %3 (cardW %4) cell1=(%5,%6); panel %7 px wide (window %8)")
                   .arg(wide1.x()).arg(wide1.y()).arg(oneCard).arg(cardW).arg(narrow1.x()).arg(narrow1.y())
                   .arg(panelW).arg(width()));
        // Balanced wrap, in a window wide enough for three cards per row beside the Timeline:
        // four shown go 2+2, never 3+1.
        updatePlateRowBudget(true);
        resize(1920, 1080);
        layout(FRAMINGQUAD_ID);
        settleFor(400);
        const QPoint want[4] = {QPoint(0, 0), QPoint(1, 0), QPoint(0, 1), QPoint(1, 1)};
        bool balanced = true;
        QStringList cells;
        for (int i = 0; i < 4; ++i) {
            balanced = balanced && pm->cardCell(i) == want[i];
            cells << QString("%1:(%2,%3)").arg(i).arg(pm->cardCell(i).x()).arg(pm->cardCell(i).y());
        }
        const int fit3 = 3 * cardW + 2 * ui::kGap + 2 * ui::kGapTight;
        report("ROW balanced", balanced && plateRowBudget() >= fit3,
               QString("2x2 in a %1 px window (budget %2, three cards need %3) -> [%4]")
                   .arg(width()).arg(plateRowBudget()).arg(fit3).arg(cells.join(" ")));
        resize(1280, 800);
        updatePlateRowBudget(true);   // back to the window's own budget
        settleFor(300);
    }
    auto cellStr = [&]() {
        QStringList out;
        for (int i = 0; i < 4; ++i) out << QString("%1:(%2,%3)").arg(i).arg(pm->cardCell(i).x()).arg(pm->cardCell(i).y());
        return out.join(" ");
    };
    auto bottomStrip = [&]() {   // the first-launch layout: Plate Manager left of the Timeline
        plateDock_->setFloating(false);
        addDockWidget(Qt::BottomDockWidgetArea, plateDock_);
        splitDockWidget(plateDock_, timelineDock_, Qt::Horizontal);
        settleFor(300);
    };
    // ---- Title bar (close, float, title, mini-map) and the mode menus. The panel has no header row.
    auto* titleBar = plateDock_->titleBarWidget();
    auto* closeBtn = plateDock_->findChild<QAbstractButton*>("platemanager.close");
    auto* floatBtn = plateDock_->findChild<QAbstractButton*>("platemanager.float");
    {
        auto* mm = plateDock_->findChild<QWidget*>("platemanager.minimap");
        QStringList bad;
        if (!titleBar || titleBar->objectName() != "platemanager.titlebar") bad << "no platemanager.titlebar";
        if (!closeBtn || !closeBtn->isVisible()) bad << "close";
        if (!floatBtn || !floatBtn->isVisible()) bad << "float";
        if (!mm || !titleBar || !titleBar->isAncestorOf(mm) || mm->width() < 36 || mm->height() < 20 ||
            !titleBar->rect().contains(QRect(mm->mapTo(titleBar, QPoint(0, 0)), mm->size())))
            bad << QString("minimap %1x%2").arg(mm ? mm->width() : -1).arg(mm ? mm->height() : -1);
        if (pm->findChild<QWidget*>("platemanager.header")) bad << "header row still present";
        if (titleBar && mm && closeBtn && floatBtn) {
            const int mapRight = mm->mapTo(titleBar, QPoint(mm->width(), 0)).x();
            const int closeX = closeBtn->mapTo(titleBar, QPoint(0, 0)).x();
            const int floatX = floatBtn->mapTo(titleBar, QPoint(0, 0)).x();
            const int gapRight = titleBar->width() - mapRight;
            if (gapRight < ui::kGapTight || gapRight > ui::kGap + ui::kGapTight)
                bad << QString("map not at right with a gap (%1 px)").arg(gapRight);
            if (!(closeX < floatX && floatX < titleBar->width() / 4)) bad << "buttons not at left";
        }
        // The title area must match a native dock's: compare where each dock's content starts.
        bottomStrip();
        const int plateTop = plateManagerWidget_->mapTo(plateDock_, QPoint(0, 0)).y();
        const int timelineTop = timelinePanelWidget_->mapTo(timelineDock_, QPoint(0, 0)).y();
        if (std::abs(plateTop - timelineTop) > 1)
            bad << QString("title area %1 px vs native Timeline %2 px").arg(plateTop).arg(timelineTop);
        report("TITLEBAR layout", bad.isEmpty(),
               bad.isEmpty() ? QString("bar %1x%2 (title area %3 px, native Timeline %4 px), minimap %5x%6 at right, "
                                       "close/float at left, no header row")
                                   .arg(titleBar->width()).arg(titleBar->height()).arg(plateTop).arg(timelineTop)
                                   .arg(mm->width()).arg(mm->height())
                             : bad.join("; "));
    }
    {   // Float button floats and re-docks; the title bar stays on the floating window; close hides.
        QStringList got;
        bool ok = closeBtn && floatBtn;
        if (ok) {
            floatBtn->click();
            settleFor(300);
            const bool floated = plateDock_->isFloating() && titleBar->isVisible();
            floatBtn->click();
            settleFor(300);
            const bool docked = !plateDock_->isFloating();
            closeBtn->click();
            settleFor(100);
            const bool closed = !plateDock_->isVisible();
            plateDock_->show();
            bottomStrip();
            ok = floated && docked && closed && plateDock_->isVisible();
            got << QString("float %1, re-dock %2, close %3").arg(floated ? "ok" : "FAIL").arg(docked ? "ok" : "FAIL")
                       .arg(closed ? "ok" : "FAIL");
        }
        report("TITLEBAR buttons", ok, got.isEmpty() ? QString("buttons missing") : got.join(", "));
    }
    {   // The bar leaves presses on its title to the dock, which drags and (double-click) floats.
        bool ok = titleBar != nullptr;
        QString detail = "no title bar";
        if (titleBar) {
            const QPoint at = titleBar->rect().center();   // the centred title, not a button or the map
            // Count the presses that reach the dock itself (an ignored press propagates to the parent).
            struct PressCounter : QObject {
                int n = 0;
                bool eventFilter(QObject*, QEvent* e) override {
                    if (e->type() == QEvent::MouseButtonPress) ++n;
                    return false;
                }
            } counter;
            plateDock_->installEventFilter(&counter);
            QMouseEvent press(QEvent::MouseButtonPress, at, titleBar->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(titleBar, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, at, titleBar->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(titleBar, &release);
            plateDock_->removeEventFilter(&counter);
            const bool passedOn = counter.n == 1;
            // Everything below goes to the title bar (points in its coordinates), so the bar's
            // pass-through is what is tested, not QDockWidget alone.
            auto toBar = [&](QEvent::Type t, const QPoint& local, Qt::MouseButton b, Qt::MouseButtons bs) {
                QMouseEvent e(t, local, titleBar->mapToGlobal(local), b, bs, Qt::NoModifier);
                QCoreApplication::sendEvent(titleBar, &e);
            };
            auto dbl = [&]() {
                toBar(QEvent::MouseButtonDblClick, titleBar->rect().center(), Qt::LeftButton, Qt::LeftButton);
                settleFor(300);
            };
            dbl();
            const bool floated = plateDock_->isFloating();
            dbl();
            const bool redocked = !plateDock_->isFloating();
            // A press-and-drag on the title undocks the dock. Well into the viewport: a release
            // near the dock area's edge would plug it straight back.
            const QPoint at2 = titleBar->rect().center();
            const QPoint g0 = titleBar->mapToGlobal(at2);
            toBar(QEvent::MouseButtonPress, at2, Qt::LeftButton, Qt::LeftButton);
            for (int k = 1; k <= 6; ++k) {
                const QPoint g = g0 + QPoint(0, -k * 50);
                // Once the drag starts the dock grabs the mouse; until then the bar gets the moves.
                QWidget* target = QWidget::mouseGrabber() ? QWidget::mouseGrabber() : titleBar;
                QMouseEvent mv(QEvent::MouseMove, target->mapFromGlobal(g), g, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(target, &mv);
                settleFor(20);
            }
            {
                const QPoint g = g0 + QPoint(0, -300);
                QWidget* target = QWidget::mouseGrabber() ? QWidget::mouseGrabber() : titleBar;
                QMouseEvent dr(QEvent::MouseButtonRelease, target->mapFromGlobal(g), g, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(target, &dr);
            }
            settleFor(300);
            const bool dragged = plateDock_->isFloating();
            // Floating (frameless with a custom title bar): dragging the title moves the window.
            plateDock_->setFloating(true);
            settleFor(300);
            const QPoint before = plateDock_->pos();
            const QPoint fl = titleBar->rect().center();
            const QPoint fg = titleBar->mapToGlobal(fl);
            toBar(QEvent::MouseButtonPress, fl, Qt::LeftButton, Qt::LeftButton);
            for (int k = 1; k <= 6; ++k) {
                const QPoint g = fg + QPoint(k * 10, k * 10);
                QWidget* target = QWidget::mouseGrabber() ? QWidget::mouseGrabber() : titleBar;
                QMouseEvent mv(QEvent::MouseMove, target->mapFromGlobal(g), g, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(target, &mv);
                settleFor(20);
            }
            {
                const QPoint g = fg + QPoint(60, 60);
                QWidget* target = QWidget::mouseGrabber() ? QWidget::mouseGrabber() : titleBar;
                QMouseEvent fr(QEvent::MouseButtonRelease, target->mapFromGlobal(g), g, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(target, &fr);
            }
            settleFor(300);
            const QPoint moved = plateDock_->pos() - before;
            const bool movable = plateDock_->isFloating() && moved.manhattanLength() > 0;
            bottomStrip();
            ok = passedOn && floated && redocked && dragged && movable;
            detail = QString("press on title passed to dock %1; double-click float %2, again re-dock %3; drag undocks %4; "
                             "floating window moved by (%5,%6)")
                         .arg(passedOn ? "yes" : "NO").arg(floated ? "ok" : "FAIL").arg(redocked ? "ok" : "FAIL")
                         .arg(dragged ? "ok" : "FAIL").arg(moved.x()).arg(moved.y());
        }
        report("TITLEBAR drag", ok, detail);
    }
    {   // View > Plate Manager Shows and the context menu share the three mode actions.
        QStringList bad;
        auto* sub = menuBar()->findChild<QMenu*>("menu.view.platemanager");
        QList<QAction*> acts;
        for (const char* leaf : {"active", "visible", "all"}) {
            QAction* a = nullptr;
            if (sub) for (QAction* x : sub->actions()) if (x->objectName() == QString("menu.view.platemanager.%1").arg(leaf)) a = x;
            if (!a || !a->isCheckable()) bad << QString("menu.view.platemanager.%1").arg(leaf);
            acts << a;
        }
        if (bad.isEmpty()) {
            acts[2]->trigger();
            const bool all = pm->mode() == pl::PlateMode::All && acts[2]->isChecked() && !acts[1]->isChecked() &&
                             QSettings().value("PlateManager/mode").toInt() == 2;
            pm->setMode(pl::PlateMode::Active);   // the API path must update the menu too
            const bool follows = acts[0]->isChecked() && !acts[2]->isChecked();
            acts[1]->trigger();
            const bool back = pm->mode() == pl::PlateMode::Visible && QSettings().value("PlateManager/mode").toInt() == 1;
            if (!all) bad << "All action did not switch/persist";
            if (!follows) bad << "menu did not follow setMode";
            if (!back) bad << "Visible action did not switch/persist";
            QMenu* ctx = pm->buildContextMenu(this);
            int shared = 0;
            for (QAction* a : acts) if (ctx->actions().contains(a)) ++shared;
            if (shared != 3) bad << QString("context menu has %1 of the 3 actions").arg(shared);
            delete ctx;
        }
        // Right-click: the mode menu over a card's background, not over its editors.
        {
            int shown = 0;
            pm->setContextMenuTestHook([&shown]() { ++shown; });
            layout(FRAMINGSINGLE_ID);
            auto* card0 = plateDock_->findChild<PlateCard_Qt*>("plate.0.card");
            auto* combo = card0 ? card0->findChild<QWidget*>("plate.0.layer.combo") : nullptr;
            auto rightClick = [&](QWidget* w, const QPoint& local) {
                QContextMenuEvent e(QContextMenuEvent::Mouse, local, w->mapToGlobal(local));
                QCoreApplication::sendEvent(w, &e);
            };
            if (combo && card0) {
                rightClick(combo, combo->rect().center());
                const int overCombo = shown;
                rightClick(card0, QPoint(2, card0->height() / 2));   // inside the card's side margin
                const int overCard = shown - overCombo;
                if (overCombo != 0) bad << "context menu shown over a combo";
                if (overCard != 1) bad << "no context menu on the card background";
            } else {
                bad << "no plate.0 card/combo for the right-click check";
            }
            pm->setContextMenuTestHook({});
        }
        report("TITLEBAR mode menus", bad.isEmpty(),
               bad.isEmpty() ? QString("View > Plate Manager Shows: 3 exclusive actions switch and persist the mode; "
                                       "context menu shares them, shows over a card background and not over a combo")
                             : bad.join("; "));
    }
    {   // Row -> Floating -> Row with the swapped-out card content deleted in between
        // (a floating map re-forms cards narrow-tall): every control must survive. The Color
        // popup is left open across the first swap: the swap must close it.
        auto flushDeletes = []() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); };
        auto* colorBtn0 = plateDock_->findChild<QToolButton*>("plate.0.color.button");
        auto* colorPopup0 = plateDock_->findChild<QWidget*>("plate.0.color.popup");
        if (colorBtn0) colorBtn0->click();
        settle();
        const bool openedBefore = colorPopup0 && colorPopup0->isVisible();
        pm->setDockShape(pl::DockShape::Floating);
        const bool closedBySwap = colorPopup0 && !colorPopup0->isVisible();
        flushDeletes();
        pm->setDockShape(pl::DockShape::Row);
        flushDeletes();
        settle();
        QStringList state;
        bool ok = pm->dockShape() == pl::DockShape::Row && openedBefore && closedBySwap;
        for (const char* leaf : {"transform", "color"}) {
            auto* btn = plateDock_->findChild<QToolButton*>(QString("plate.0.%1.button").arg(leaf));
            ok = ok && btn && btn->isVisibleTo(pm);
            state << QString("%1 button %2").arg(leaf, btn ? (btn->isVisibleTo(pm) ? "shown" : "hidden") : "missing");
        }
        report("SHAPE round trip", ok,
               QString("%1; open Color popup %2 by the swap").arg(state.join(", "))
                   .arg(!openedBefore ? "never opened" : closedBySwap ? "closed" : "left open"));
    }
    {   // Informational: density checker over the whole panel, in each mode at 2x2.
        layout(FRAMINGQUAD_ID);
        for (pl::PlateMode m : {pl::PlateMode::Active, pl::PlateMode::Visible, pl::PlateMode::All}) {
            pm->setMode(m);
            settle();
            const auto v = ui::checkDensity(pm);
            printf("PLATEMANAGER-TEST panel density mode %d: %d violation(s)\n", int(m), int(v.size()));
            for (const auto& x : v) printf("    %s %s: %s\n", qPrintable(x.rule), qPrintable(x.widgetPath), qPrintable(x.detail));
        }
    }
    // ---- Dock integration. Sizes are right only a tick or two after a dock move (§11),
    // so each move is followed by settleFor(300).
    {
        pm->setMode(pl::PlateMode::Visible);
        addDockWidget(Qt::LeftDockWidgetArea, plateDock_);
        settleFor(300);
        layout(FRAMINGQUAD_ID);
        settleFor(300);
        bool column = pm->dockShape() == pl::DockShape::Column;
        for (int i = 0; i < 4; ++i) column = column && pm->cardCell(i) == QPoint(0, i);
        jefe::qt::setActivePlate(3);
        pm->refreshAllCards();
        settleFor(300);
        auto* card3 = plateDock_->findChild<PlateCard_Qt*>("plate.3.card");
        const bool seen = card3 && !card3->visibleRegion().isEmpty();
        report("DOCK side", column && seen,
               QString("shape %1 [%2]; active 3 card visible region %3")
                   .arg(int(pm->dockShape())).arg(cellStr()).arg(seen ? "non-empty" : "empty"));
    }
    {
        plateDock_->setFloating(true);
        settleFor(300);
        pm->setMode(pl::PlateMode::Visible);
        layout(FRAMINGSINGLE_ID);
        settleFor(300);
        layout(FRAMINGQUAD_ID);
        settleFor(300);
        const QPoint want[4] = {QPoint(0, 0), QPoint(1, 0), QPoint(0, 1), QPoint(1, 1)};
        bool map = pm->dockShape() == pl::DockShape::Floating;
        for (int i = 0; i < 4; ++i) map = map && pm->cardCell(i) == want[i];
        const QSize hint = pm->sizeHint();
        const bool fits = plateDock_->width() >= hint.width() && plateDock_->height() >= hint.height() &&
                          pm->width() >= hint.width() && pm->height() >= hint.height();
        report("DOCK floating", map && fits,
               QString("shape %1 [%2]; dock %3x%4, panel %5x%6, hint %7x%8").arg(int(pm->dockShape())).arg(cellStr())
                   .arg(plateDock_->width()).arg(plateDock_->height()).arg(pm->width()).arg(pm->height())
                   .arg(hint.width()).arg(hint.height()));
        // Back to 1x1: the floating window shrinks to the one card.
        const QSize quad = plateDock_->size();
        layout(FRAMINGSINGLE_ID);
        settleFor(300);
        report("DOCK floating shrink", plateDock_->width() < quad.width() && plateDock_->height() < quad.height() &&
                                           plateDock_->height() >= pm->sizeHint().height(),
               QString("2x2 dock %1x%2 -> 1x1 dock %3x%4 (hint %5x%6)").arg(quad.width()).arg(quad.height())
                   .arg(plateDock_->width()).arg(plateDock_->height())
                   .arg(pm->sizeHint().width()).arg(pm->sizeHint().height()));
    }
    {
        bottomStrip();
        report("DOCK redock", pm->dockShape() == pl::DockShape::Row && pm->height() >= 2 * ui::kControlH,
               QString("shape %1, panel %2x%3").arg(int(pm->dockShape())).arg(pm->width()).arg(pm->height()));
    }
    auto timelineOk = [&]() {
        return timelinePanelWidget_->height() >= timelinePanelWidget_->minimumSizeHint().height();
    };
    // Every shown card lies wholly inside the scroll viewport (nothing needs scrolling).
    auto allInView = [&]() {
        auto* scroll = pm->findChild<QScrollArea*>("platemanager.scroll");
        if (!scroll) return false;
        const QRect view = scroll->viewport()->rect();
        for (int p : pm->shownPlateIds()) {
            auto* c = plateDock_->findChild<PlateCard_Qt*>(QString("plate.%1.card").arg(p));
            if (!c || !view.contains(QRect(c->mapTo(scroll->viewport(), QPoint(0, 0)), c->size()))) return false;
        }
        return true;
    };
    {   // Four plates beside the Timeline in a 1280 window: a 2x2 block, no scrolling, the
        // strip at about the old bottom-dock height, the Timeline at its full height.
        resize(1280, 800);
        settleFor(300);
        const QPoint grid[4] = {QPoint(0, 0), QPoint(1, 0), QPoint(0, 1), QPoint(1, 1)};
        QStringList got;
        bool ok = width() == 1280;
        for (pl::PlateMode m : {pl::PlateMode::Visible, pl::PlateMode::All}) {
            pm->setMode(m);
            layout(FRAMINGQUAD_ID);
            settleFor(300);
            bool cells = true;
            for (int i = 0; i < 4; ++i) cells = cells && pm->cardCell(i) == grid[i];
            const bool inView = allInView();
            ok = ok && cells && inView && timelineOk() && plateDock_->height() <= kBaselineDockH + kDockHTolerance;
            got << QString("%1: [%2] %3, dock %4x%5").arg(m == pl::PlateMode::All ? "All" : "Visible").arg(cellStr())
                       .arg(inView ? "all in view" : "SCROLLS").arg(plateDock_->width()).arg(plateDock_->height());
        }
        report("TIMELINE height", ok,
               QString("window %1x%2, budget %3; timeline %4 (min %5); dock <= %6+%7; %8")
                   .arg(width()).arg(height()).arg(plateRowBudget())
                   .arg(timelinePanelWidget_->height()).arg(timelinePanelWidget_->minimumSizeHint().height())
                   .arg(kBaselineDockH).arg(kDockHTolerance).arg(got.join("; ")));
    }
    {   // Dragging the Plate Manager / Timeline separator: a row squeezed to one card's width
        // re-places its cards in one column (scrolling) with nothing past the viewport's right
        // edge, and widening it again restores two columns.
        resize(1280, 800);
        pm->setMode(pl::PlateMode::Visible);
        layout(FRAMINGQUAD_ID);
        settleFor(300);
        const QPoint before = pm->cardCell(1);
        auto* scroll = pm->findChild<QScrollArea*>("platemanager.scroll");
        auto split = [&](int plateW) {
            const int pair = plateDock_->width() + timelineDock_->width();
            resizeDocks({plateDock_, timelineDock_}, {plateW, pair - plateW}, Qt::Horizontal);
            settleFor(300);
        };
        const int fullW = plateDock_->width();
        split(pm->minimumWidth());
        const QPoint squeezed = pm->cardCell(1);
        const int squeezedW = plateDock_->width();
        bool inside = scroll != nullptr;
        if (scroll) {
            const int right = scroll->viewport()->width();
            for (int p : pm->shownPlateIds()) {
                auto* c = plateDock_->findChild<PlateCard_Qt*>(QString("plate.%1.card").arg(p));
                if (!c || c->mapTo(scroll->viewport(), QPoint(c->width(), 0)).x() > right) inside = false;
            }
        }
        split(fullW);
        const QPoint restored = pm->cardCell(1);
        report("ROW squeeze", before == QPoint(1, 0) && squeezed == QPoint(0, 1) && inside && restored == QPoint(1, 0),
               QString("2x2 at 1280: cell1=(%1,%2); dock squeezed to %3 px -> cell1=(%4,%5), cards inside viewport %6; "
                       "back to %7 px -> cell1=(%8,%9)")
                   .arg(before.x()).arg(before.y()).arg(squeezedW).arg(squeezed.x()).arg(squeezed.y())
                   .arg(inside ? "yes" : "NO").arg(plateDock_->width()).arg(restored.x()).arg(restored.y()));

        // A squeeze survives a window resize that keeps the budget's column count (1400 -> 1350:
        // two columns either way), and a layout change gives the row its full width back.
        resize(1400, 800);
        settleFor(300);
        split(pm->minimumWidth());
        const int keptBefore = plateDock_->width();
        resize(1350, 800);
        settleFor(300);
        const int keptAfter = plateDock_->width();
        bool stillInside = scroll != nullptr;
        if (scroll) {
            const int right = scroll->viewport()->width();
            for (int p : pm->shownPlateIds()) {
                auto* c = plateDock_->findChild<PlateCard_Qt*>(QString("plate.%1.card").arg(p));
                if (!c || c->mapTo(scroll->viewport(), QPoint(c->width(), 0)).x() > right) stillInside = false;
            }
        }
        const QPoint keptCell = pm->cardCell(1);
        layout(FRAMINGDOUBLE_ID);
        settleFor(300);
        const QPoint afterLayout = pm->cardCell(1);
        const int afterLayoutW = plateDock_->width();
        report("ROW squeeze kept", std::abs(width() - 1350) <= 1 &&   // 1.5x rounds the window to whole device px keptAfter <= keptBefore + 1 && keptCell == QPoint(0, 1) && stillInside &&
                                       afterLayout == QPoint(1, 0) && afterLayoutW >= pm->sizeHint().width(),
               QString("squeezed %1 px at 1400 -> %2 px at %3 (cell1=(%4,%5), inside %6); 2x1 layout -> %7 px "
                       "(full %8), cell1=(%9,%10)")
                   .arg(keptBefore).arg(keptAfter).arg(width()).arg(keptCell.x()).arg(keptCell.y())
                   .arg(stillInside ? "yes" : "NO").arg(afterLayoutW).arg(pm->sizeHint().width())
                   .arg(afterLayout.x()).arg(afterLayout.y()));
        resize(1280, 800);
        settleFor(300);
    }
    {   // Narrowing the window wraps the row from two columns to one: plate 1 moves from
        // beside plate 0 to below it, nothing overlaps, and the Timeline keeps its height.
        pm->setMode(pl::PlateMode::Visible);
        layout(FRAMINGDOUBLE_ID);
        resize(1280, 800);
        settleFor(300);
        const QPoint wide = pm->cardCell(1);
        constexpr int kNarrowW = 1100;
        resize(kNarrowW, 800);
        settleFor(300);
        const QPoint narrow = pm->cardCell(1);
        bool apart = true;
        QList<PlateCard_Qt*> shownCards;
        for (int p : pm->shownPlateIds()) shownCards << plateDock_->findChild<PlateCard_Qt*>(QString("plate.%1.card").arg(p));
        for (int a = 0; a < shownCards.size(); ++a)
            for (int b = a + 1; b < shownCards.size(); ++b)
                if (!shownCards[a] || !shownCards[b] || shownCards[a]->geometry().intersects(shownCards[b]->geometry())) apart = false;
        report("TIMELINE narrow", width() == kNarrowW && wide == QPoint(1, 0) && narrow == QPoint(0, 1) && apart && timelineOk(),
               QString("2x1: 1280 cell1=(%1,%2) -> window %3x%4 budget %5 cell1=(%6,%7); overlap %8; timeline %9 (min %10)")
                   .arg(wide.x()).arg(wide.y()).arg(width()).arg(height()).arg(plateRowBudget()).arg(narrow.x()).arg(narrow.y())
                   .arg(apart ? "none" : "yes")
                   .arg(timelinePanelWidget_->height()).arg(timelinePanelWidget_->minimumSizeHint().height()));
        resize(1280, 800);
        settleFor(300);
    }
    {
        pm->setMode(pl::PlateMode::Visible);
        layout(FRAMINGSINGLE_ID);
        jefe::qt::setFramingMode(FRAMINGDOUBLE_ID);   // as a remote peer's layout change lands
        onRemoteStateApplied();
        report("SYNC remote", pm->shownPlateIds() == ids({0, 1}), QString("shown %1").arg(idStr(pm->shownPlateIds())));
    }
    if (!shotsDir.isEmpty()) {
        // Screenshot matrix: dock placement x window size x layout x mode. Docked shots grab the
        // whole window, floating ones the dock window. Each shot also checks that no shown card
        // overlaps another or spills out of the card area, that the panel gets its full extent,
        // and that a Timeline sharing the strip keeps its minimum height.
        QDir().mkpath(shotsDir);
        const struct { const char* name; Qt::DockWidgetArea area; bool floating; } places[] = {
            {"bottom", Qt::BottomDockWidgetArea, false}, {"left", Qt::LeftDockWidgetArea, false},
            {"right", Qt::RightDockWidgetArea, false}, {"floating", Qt::BottomDockWidgetArea, true}};
        const QSize sizes[] = {QSize(1280, 800), QSize(1920, 1080)};
        const struct { int framing; const char* name; } framings[] = {
            {FRAMINGSINGLE_ID, "1x1"}, {FRAMINGDOUBLE_ID, "2x1"}, {FRAMINGDOUBLEVERT_ID, "1x2"}, {FRAMINGQUAD_ID, "2x2"}};
        const struct { pl::PlateMode m; const char* name; } modes[] = {
            {pl::PlateMode::Active, "active"}, {pl::PlateMode::Visible, "visible"}, {pl::PlateMode::All, "all"}};
        int bad = 0, total = 0;
        for (const auto& pc : places) {
            bottomStrip();
            if (pc.floating) plateDock_->setFloating(true);
            else if (pc.area != Qt::BottomDockWidgetArea) addDockWidget(pc.area, plateDock_);
            settleFor(300);
            for (const QSize& sz : sizes) {
                resize(sz);
                settleFor(300);
                for (const auto& fr : framings) {
                    for (const auto& md : modes) {
                        pm->setMode(md.m);
                        layout(fr.framing);
                        settleFor(250);
                        QStringList why;
                        QList<PlateCard_Qt*> cs;
                        for (int p : pm->shownPlateIds())
                            if (auto* c = plateDock_->findChild<PlateCard_Qt*>(QString("plate.%1.card").arg(p))) cs << c;
                        for (int a = 0; a < cs.size(); ++a) {
                            if (!cs[a]->parentWidget()->rect().contains(cs[a]->geometry())) why << QString("card%1 spills").arg(cs[a]->id());
                            for (int b = a + 1; b < cs.size(); ++b)
                                if (cs[a]->geometry().intersects(cs[b]->geometry()))
                                    why << QString("cards %1/%2 overlap").arg(cs[a]->id()).arg(cs[b]->id());
                        }
                        const QSize hint = pm->sizeHint();
                        if (pm->width() < hint.width() || (pc.area != Qt::LeftDockWidgetArea && pc.area != Qt::RightDockWidgetArea &&
                                                           pm->height() < hint.height()))
                            why << QString("panel %1x%2 < hint %3x%4").arg(pm->width()).arg(pm->height()).arg(hint.width()).arg(hint.height());
                        if (!plateDock_->rect().contains(pm->geometry())) why << "panel outside dock";
                        if (!pc.floating && pc.area == Qt::BottomDockWidgetArea && !timelineOk())
                            why << QString("timeline %1 < min %2").arg(timelinePanelWidget_->height())
                                       .arg(timelinePanelWidget_->minimumSizeHint().height());
                        const QString path = QString("%1/pm-%2-%3x%4-%5-%6.png").arg(shotsDir, pc.name).arg(sz.width()).arg(sz.height())
                                                 .arg(fr.name, md.name);
                        (pc.floating ? plateDock_->grab() : grab()).save(path);
                        ++total;
                        if (!why.isEmpty()) ++bad;
                        printf("PLATEMANAGER-TEST shot %s window %dx%d dock %dx%d %s%s\n", qPrintable(QFileInfo(path).fileName()),
                               width(), height(), plateDock_->width(), plateDock_->height(), why.isEmpty() ? "ok" : "BAD ",
                               qPrintable(why.join("; ")));
                        fflush(stdout);
                    }
                }
            }
        }
        report("SHOTS checked", bad == 0, QString("%1 of %2 shots with a problem").arg(bad).arg(total));
        bottomStrip();
        resize(1280, 800);
        settleFor(300);
    }
    // The key checks below assert the Editing keys; the preset is put back afterwards (in memory
    // only, nothing is written to QSettings).
    // JEFE_TEST_SEED_OVERRIDE=1 plays a user who rebound Play/Pause to P: the checks must not notice.
    const bool seeded = qEnvironmentVariableIsSet("JEFE_TEST_SEED_OVERRIDE");
    if (seeded) jefe::shortcuts::Registry::instance().setOverride("playback.play-pause", QKeySequence("P"));
    const jefe::shortcuts::Registry::Snapshot keysBefore = jefe::shortcuts::Registry::instance().snapshot();
    jefe::shortcuts::Registry::instance().pinPreset(QStringLiteral("editing"));
    {   // Window menu: every panel has a shortcut, and no two menu-bar actions share one.
        QStringList bad;
        auto* wm = menuBar()->findChild<QMenu*>("menu.window");
        if (!wm || wm->title() != tr("&Window")) bad << "no menu.window titled Window";
        const char* panels[] = {"platemanager", "fxparams", "lut", "remote", "render", "notes", "timeline", "playlist"};
        QStringList keys;
        for (const char* leaf : panels) {
            QAction* a = nullptr;
            if (wm) for (QAction* x : wm->actions()) if (x->objectName() == QString("menu.window.%1").arg(leaf)) a = x;
            if (!a) { bad << QString("menu.window.%1 missing").arg(leaf); continue; }
            if (a->shortcut().isEmpty()) bad << QString("menu.window.%1 has no shortcut").arg(leaf);
            keys << QString("%1=%2").arg(leaf, a->shortcut().toString());
        }
        QMap<QString, QString> seen;
        QSet<QAction*> visited;
        std::function<void(QMenu*)> walk = [&](QMenu* m) {
            for (QAction* a : m->actions()) {
                if (visited.contains(a)) continue;
                visited.insert(a);
                if (a->menu()) { walk(a->menu()); continue; }
                for (const QKeySequence& k : a->shortcuts()) {
                    const QString key = k.toString();
                    if (key.isEmpty()) continue;
                    const QString name = a->objectName().isEmpty() ? a->text() : a->objectName();
                    if (seen.contains(key)) bad << QString("%1 shared by %2 and %3").arg(key, seen[key], name);
                    else seen[key] = name;
                }
            }
        };
        for (QAction* top : menuBar()->actions()) if (top->menu()) walk(top->menu());
        // No standalone QShortcut is left to compare against: REGISTRY keys asserts that.
        report("WINDOW menu", bad.isEmpty(),
               bad.isEmpty() ? QString("8 panel shortcuts [%1]; %2 menu-bar keys, all distinct")
                                   .arg(keys.join(" ")).arg(seen.size())
                             : bad.join("; "));
    }
    {   // Every key lives in the registry: no standalone QShortcut, every command runs, no clashes,
        // and every menu item that has a key is the registry's action for it.
        namespace sc = jefe::shortcuts;
        const sc::Registry& reg = sc::Registry::instance();
        QStringList bad;
        if (reg.commands().isEmpty()) bad << "registry is empty";
        for (const sc::Command& c : reg.commands()) {
            // timeline.* are reserved for the timeline project, which binds their runs.
            if (!c.run && !QString::fromUtf8(c.id).startsWith(QLatin1String("timeline.")))
                bad << QString("%1 has no run").arg(c.id);
            for (const QKeySequence& k : reg.keys(c.id)) {
                const QStringList other = reg.conflicts(c.id, k);
                if (!other.isEmpty())
                    bad << QString("%1 (%2) clashes with %3").arg(c.id, k.toString(), other.join(","));
            }
        }
        const QList<QShortcut*> stray = findChildren<QShortcut*>();
        for (QShortcut* s : stray) bad << QString("standalone QShortcut %1").arg(s->key().toString());
        QSet<QAction*> regActions;
        for (const sc::Command& c : reg.commands()) regActions.insert(reg.action(c.id));
        QSet<QAction*> seenMenu;
        std::function<void(QMenu*)> walkKeys = [&](QMenu* m) {
            for (QAction* a : m->actions()) {
                if (seenMenu.contains(a)) continue;
                seenMenu.insert(a);
                if (a->menu()) { walkKeys(a->menu()); continue; }
                if (!a->shortcuts().isEmpty() && !regActions.contains(a))
                    bad << QString("menu key %1 on %2 not from the registry")
                               .arg(a->shortcut().toString(), a->objectName().isEmpty() ? a->text() : a->objectName());
            }
        };
        for (QAction* top : menuBar()->actions()) if (top->menu()) walkKeys(top->menu());
        report("REGISTRY keys", bad.isEmpty(),
               bad.isEmpty() ? QString("%1 commands, all bound, no clashes, no standalone QShortcut").arg(reg.commands().size())
                             : bad.join("; "));
    }
    {   // Hold keys survive auto-repeat release/press pairs and clear on focus-out.
        QStringList bad;
        auto send = [this](QEvent::Type t, Qt::Key k, bool autoRep, const QString& text) {
            QKeyEvent ev(t, k, Qt::NoModifier, text, autoRep);
            QApplication::sendEvent(viewport_, &ev);
        };
        send(QEvent::KeyPress, Qt::Key_W, false, "w");
        if (!viewport_->isHolding("color.drag-gamma")) bad << "W press not held";
        send(QEvent::KeyRelease, Qt::Key_W, true, "w");
        if (!viewport_->isHolding("color.drag-gamma")) bad << "auto-repeat release dropped the hold";
        send(QEvent::KeyPress, Qt::Key_W, true, "w");
        if (!viewport_->isHolding("color.drag-gamma")) bad << "auto-repeat press lost the hold";
        QFocusEvent out(QEvent::FocusOut, Qt::OtherFocusReason);
        QApplication::sendEvent(viewport_, &out);
        if (viewport_->isHolding("color.drag-gamma")) bad << "focus-out left W held";
        send(QEvent::KeyPress, Qt::Key_E, false, "e");
        send(QEvent::KeyRelease, Qt::Key_E, false, "e");
        if (viewport_->isHolding("color.drag-exposure")) bad << "E release left E held";
        report("HOLD-KEYS", bad.isEmpty(), bad.isEmpty() ? QString("W held through auto-repeat, cleared on focus-out") : bad.join("; "));
    }
    {   // Player keys reach the focused viewport. A real US-layout '<' press (Shift+,) offers the
        // shortcut map both Shift+Less and bare Less (the platform key mapper strips the Shift the
        // glyph needs; Windows offers only bare Less), so '<' / '>' are bound bare. A synthetic
        // event carries no native key, so Qt offers only its literal key+modifiers: send bare Less.
        QStringList bad;
        raise();
        activateWindow();
        settleFor(200);
        // Launched from a terminal, macOS may refuse to activate the app; WidgetShortcut needs an
        // active window, so force Qt's notion of it (test only).
        if (!isActiveWindow()) {
            QT_WARNING_PUSH
            QT_WARNING_DISABLE_DEPRECATED
            QApplication::setActiveWindow(this);
            QT_WARNING_POP
        }
        viewport_->setFocus(Qt::OtherFocusReason);
        settleFor(100);
        if (QApplication::focusWidget() != viewport_) bad << "viewport has no focus";
        auto press = [this](Qt::Key k, Qt::KeyboardModifiers m, const QString& text) {
            QKeyEvent ev(QEvent::KeyPress, k, m, text);
            QApplication::sendEvent(viewport_, &ev);
            QKeyEvent up(QEvent::KeyRelease, k, m, text);
            QApplication::sendEvent(viewport_, &up);
        };
        jefe::qt::setPlayDirection(+1);
        press(Qt::Key_Less, Qt::NoModifier, "<");
        if (jefe::qt::getPlayDirection() != -1) bad << "< did not reverse";
        press(Qt::Key_Greater, Qt::NoModifier, ">");
        if (jefe::qt::getPlayDirection() != +1) bad << "> did not go forward";
        press(Qt::Key_Comma, Qt::NoModifier, ",");
        if (jefe::qt::getPlayDirection() != -1) bad << ", did not reverse";
        press(Qt::Key_Period, Qt::NoModifier, ".");
        if (jefe::qt::getPlayDirection() != +1) bad << ". did not go forward";
        const int loopBefore = jefe::qt::getLoopMode();
        press(Qt::Key_9, Qt::NoModifier, "9");
        if (jefe::qt::getLoopMode() != 1) bad << "9 did not set loop";
        press(Qt::Key_8, Qt::NoModifier, "8");
        if (jefe::qt::getLoopMode() != 0) bad << "8 did not set loop-once";
        jefe::qt::setLoopMode(loopBefore);
        // The LUT cube claims bare F (frame the cube) over the Global Fit while it has focus.
        if (auto* cube = findChild<LutCloudWidget*>()) {
            QKeyEvent ov(QEvent::ShortcutOverride, Qt::Key_F, Qt::NoModifier, "f");
            ov.ignore();
            QApplication::sendEvent(cube, &ov);
            if (!ov.isAccepted()) bad << "LUT cube does not claim F";
            QKeyEvent ovShift(QEvent::ShortcutOverride, Qt::Key_F, Qt::ShiftModifier, "F");
            ovShift.ignore();
            QApplication::sendEvent(cube, &ovShift);
            if (ovShift.isAccepted()) bad << "LUT cube claims Shift+F";
        } else {
            bad << "no LUT cube";
        }
        report("PLAYER keys", bad.isEmpty(), bad.isEmpty() ? QString("< > , . 9 8 on the viewport; LUT cube claims F only") : bad.join("; "));
    }
    {   // Preset keys on the focused viewport: Editing's J / K / L and Return, then the 1.7 preset's
        // '<' (play reverse) and hold L + Down / Up (next / previous LUT, not the track).
        namespace sc = jefe::shortcuts;
        sc::Registry& reg = sc::Registry::instance();
        QStringList bad, ran;
        const QMetaObject::Connection spy = connect(&reg, &sc::Registry::commandRan, this,
                [&ran](const QString& id, sc::Category) { ran << id; });
        viewport_->setFocus(Qt::OtherFocusReason);
        settleFor(50);
        auto send = [this](QEvent::Type t, Qt::Key k, const QString& text) {
            QKeyEvent ev(t, k, Qt::NoModifier, text);
            QApplication::sendEvent(viewport_, &ev);
        };
        auto press = [&](Qt::Key k, const QString& text) {
            send(QEvent::KeyPress, k, text);
            send(QEvent::KeyRelease, k, text);
        };
        if (jefe::qt::isPlaying()) jefe::qt::pausePlayback();
        jefe::qt::setPlayDirection(-1);
        ran.clear();
        press(Qt::Key_L, "l");
        if (!ran.contains("playback.jkl-forward") || !jefe::qt::isPlaying() || jefe::qt::getPlayDirection() != 1)
            bad << QString("L: ran [%1] playing=%2 dir=%3").arg(ran.join(",")).arg(jefe::qt::isPlaying()).arg(jefe::qt::getPlayDirection());
        press(Qt::Key_K, "k");
        if (jefe::qt::isPlaying()) bad << "K did not pause";
        ran.clear();
        press(Qt::Key_Return, "\r");
        if (!ran.contains("remote.chat-type")) bad << "Return did not run remote.chat-type";
        if (!jefe::qt::isRemoteConnected() && jefe::qt::remoteChatModeActive()) bad << "Return started chat while not connected";
        jefe::qt::remoteChatCancel();
        // Composing: the viewport claims Return (it sends the message) instead of the command.
        jefe::qt::remoteChatBegin();
        QKeyEvent ovReturn(QEvent::ShortcutOverride, Qt::Key_Return, Qt::NoModifier, "\r");
        ovReturn.ignore();
        QApplication::sendEvent(viewport_, &ovReturn);
        if (!ovReturn.isAccepted()) bad << "chat mode does not claim Return";
        jefe::qt::remoteChatCancel();

        reg.pinPreset(QStringLiteral("classic"));
        press(Qt::Key_Less, "<");
        if (!jefe::qt::isPlaying() || jefe::qt::getPlayDirection() != -1) bad << "classic < did not play reverse";
        press(Qt::Key_Less, "<");
        if (jefe::qt::isPlaying()) bad << "classic < again did not stop";
        jefe::qt::setPlayDirection(+1);
        const int track0 = jefe::qt::getTrackOnPlate(jefe::qt::getActivePlate());
        const int lut0 = jefe::qt::getLUTOnActivePlate();
        ran.clear();
        send(QEvent::KeyPress, Qt::Key_L, "l");
        if (!viewport_->isHolding("plate.lut-hold")) bad << "L not held";
        press(Qt::Key_Down, QString());
        const int lutDown = jefe::qt::getLUTOnActivePlate();
        press(Qt::Key_Up, QString());
        send(QEvent::KeyRelease, Qt::Key_L, "l");
        if (!jefe::qt::getLutNames().empty() && lutDown == lut0) bad << "L+Down did not change the LUT";
        if (jefe::qt::getLUTOnActivePlate() != lut0) bad << "L+Down, L+Up did not return to the LUT";
        if (jefe::qt::getTrackOnPlate(jefe::qt::getActivePlate()) != track0) bad << "L+Up/Down changed the track";
        if (ran.contains("plate.track-prev") || ran.contains("plate.track-next")) bad << "L+Up/Down ran " + ran.join(",");
        jefe::qt::applyLUTToActivePlate(lut0);
        ran.clear();
        press(Qt::Key_Up, QString());
        if (!ran.contains("plate.track-prev")) bad << "Up without L did not run plate.track-prev";
        jefe::qt::showTrackOnActive(track0 < 0 ? 0 : track0);
        disconnect(spy);
        reg.pinPreset(QStringLiteral("editing"));
        report("PRESET keys", bad.isEmpty(), bad.isEmpty() ? QString("J/K/L, Return; classic < and hold L + Down/Up (%1 LUTs)").arg(jefe::qt::getLutNames().size()) : bad.join("; "));
    }
    jefe::shortcuts::Registry::instance().restore(keysBefore);
    if (seeded)
        report("SEED restored", jefe::shortcuts::Registry::instance().key("playback.play-pause") == QKeySequence("P"),
               "the seeded Play/Pause override is back after the pinned checks");
    {   // Bridge calls behind the brought-back 1.7 keys; every changed state is put back.
        QStringList bad;
        // R is a solo toggle (R alone, or back to RGB), so one press flips G and B, not R.
        const bool g0 = jefe::qt::getChannelOnActive(1);
        const bool b0 = jefe::qt::getChannelOnActive(2);
        jefe::qt::toggleChannelOnActive(0);
        const bool g1 = jefe::qt::getChannelOnActive(1);
        const bool soloR = jefe::qt::getChannelOnActive(0) && !g1 && !jefe::qt::getChannelOnActive(2) && !jefe::qt::getChannelOnActive(3);
        jefe::qt::toggleChannelOnActive(0);
        if (g1 == g0 && !soloR) bad << "R toggle changed nothing";
        if (!soloR && g0) bad << "R toggle did not solo R";
        if (jefe::qt::getChannelOnActive(1) != g0 || jefe::qt::getChannelOnActive(2) != b0) bad << "R toggle twice did not return";
        const int track0 = jefe::qt::getTrackOnPlate(jefe::qt::getActivePlate());
        jefe::qt::showTrackOnActive(2);
        if (jefe::qt::getTrackOnPlate(jefe::qt::getActivePlate()) != 2) bad << "showTrackOnActive(2)";
        jefe::qt::showTrackOnActive(track0 < 0 ? 0 : track0);
        const int lut0 = jefe::qt::getLUTOnActivePlate();
        jefe::qt::scrollLUTOnActive(+1);
        const int lutUp = jefe::qt::getLUTOnActivePlate();
        jefe::qt::scrollLUTOnActive(-1);
        if (jefe::qt::getLutNames().size() > 1 && lutUp == lut0) bad << "LUT did not scroll";
        if (jefe::qt::getLUTOnActivePlate() != lut0) bad << "LUT scroll +1 -1 did not return";
        jefe::qt::applyLUTToActivePlate(lut0);
        const int plate = jefe::qt::getActivePlate();
        const auto stack0 = jefe::qt::getFXStackXmlOnPlate(plate);
        jefe::qt::clearFXStackOnPlate(plate);
        if (!jefe::qt::getAvailableFXNames().empty()) {
            jefe::qt::addFXToActivePlate(0);
            const size_t one = jefe::qt::getFXStackOnPlate(plate).size();
            jefe::qt::saveFXFavoriteFromActive(4);
            jefe::qt::clearFXStackOnPlate(plate);
            jefe::qt::loadFXFavoriteToActive(4);
            const size_t loaded = jefe::qt::getFXStackOnPlate(plate).size();
            jefe::qt::appendFXFavoriteToActive(4);
            const size_t appended = jefe::qt::getFXStackOnPlate(plate).size();
            if (one != 1 || loaded != 1 || appended != 2)
                bad << QString("FX favourite sizes %1/%2/%3, wanted 1/1/2").arg(one).arg(loaded).arg(appended);
            jefe::qt::clearFXStackOnPlate(plate);
            jefe::qt::saveFXFavoriteFromActive(4);   // slot 4 back to empty (in-memory only)
        } else {
            bad << "no FX loaded";
        }
        jefe::qt::setFXStackXmlOnPlate(plate, stack0);
        report("BROUGHT-BACK", bad.isEmpty(), bad.isEmpty() ? QString("channel toggle, show track, LUT scroll, FX favourites") : bad.join("; "));
    }
    {   // CC-FAV-FILE: saving a colour favourite (key or View menu, the same registry action) writes
        // the favourites file. The file path points at a temp dir and the in-memory favourites
        // are put back from a copy, so the user's favourites file is never read or written here.
        namespace sc = jefe::shortcuts;
        QStringList bad;
        QTemporaryDir favDir;
        const std::string before = (favDir.path() + "/before.jcs").toStdString();
        const QString path = favDir.path() + "/favorites.jcs";
        if (!favDir.isValid() || !jefe::qt::saveFavoritesFile(before)) {
            bad << "cannot snapshot the favourites";
        } else {
            jefe::qt::setFavoritesFilePathForTest(path.toStdString());
            // The registry owns the actions, so look in the menu rather than among our children.
            QMenu* favMenu = findChild<QMenu*>(QStringLiteral("menu.view.ccfavorites"));
            auto inMenu = [favMenu](const char* name) -> QAction* {
                if (favMenu)
                    for (QAction* a : favMenu->actions())
                        if (a->objectName() == QLatin1String(name)) return a;
                return nullptr;
            };
            QAction* menuSave = inMenu("menu.view.ccfav.save.4");
            QAction* regSave = sc::Registry::instance().action("color.cc-fav-save-5");
            QAction* menuLoad = inMenu("menu.view.ccfav.load.0");
            if (!menuSave || menuSave != regSave) bad << "Save to Slot 5 is not the registry's color.cc-fav-save-5";
            if (!menuLoad || menuLoad != sc::Registry::instance().action("color.cc-fav-apply-1"))
                bad << "Load Slot 1 is not the registry's color.cc-fav-apply-1";
            if (regSave && regSave->shortcut().isEmpty()) bad << "save action has no key";
            if (regSave) regSave->trigger();
            settle();
            if (!QFile::exists(path) || QFileInfo(path).size() == 0) bad << "favourites file not written";
            if (!statusBar()->currentMessage().contains("favorite 5")) bad << "no status message: " + statusBar()->currentMessage();
            jefe::qt::setFavoritesFilePathForTest(std::string());
            jefe::qt::loadCCFavoritesFile(before);   // in-memory favourites as they were
        }
        report("CC-FAV-FILE", bad.isEmpty(), bad.isEmpty() ? QString("save action wrote the file; menu items are the registry actions") : bad.join("; "));
    }
    {   // FX-FAV-FILE: saving an FX favourite writes it to the favourites file, and reading the
        // file back (what startup does after the FX autoload) restores it. Temp file and a
        // snapshot of the in-memory favourites, as in CC-FAV-FILE.
        QStringList bad;
        QTemporaryDir favDir;
        const std::string before = (favDir.path() + "/before.jcs").toStdString();
        const QString path = favDir.path() + "/favorites.jcs";
        const int plate = jefe::qt::getActivePlate();
        const auto stack0 = jefe::qt::getFXStackXmlOnPlate(plate);
        QAction* fxSave = jefe::shortcuts::Registry::instance().action("fx.fav-save-5");
        if (!favDir.isValid() || !jefe::qt::saveFavoritesFile(before)) {
            bad << "cannot snapshot the favourites";
        } else if (jefe::qt::getAvailableFXNames().empty()) {
            bad << "no FX loaded";
        } else if (!fxSave) {
            bad << "no fx.fav-save-5 action";
        } else {
            jefe::qt::setFavoritesFilePathForTest(path.toStdString());
            jefe::qt::clearFXStackOnPlate(plate);
            jefe::qt::addFXToActivePlate(0);
            fxSave->trigger();
            settle();
            QFile f(path);
            const QString text = f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
            if (text.count("<favoriteStack") != 5) bad << QString("file has %1 FX favourites, wanted 5").arg(text.count("<favoriteStack"));
            jefe::qt::clearFXStackOnPlate(plate);
            jefe::qt::saveFXFavoriteFromActive(4);          // slot 5 empty in memory only
            if (!jefe::qt::loadFXFavoritesFile(path.toStdString())) bad << "file did not load";
            jefe::qt::loadFXFavoriteToActive(4);
            if (jefe::qt::getFXStackOnPlate(plate).size() != 1)
                bad << QString("slot 5 after reload has %1 FX, wanted 1").arg(jefe::qt::getFXStackOnPlate(plate).size());
            jefe::qt::setFavoritesFilePathForTest(std::string());
            jefe::qt::loadCCFavoritesFile(before);
            jefe::qt::loadFXFavoritesFile(before);         // in-memory favourites as they were
        }
        jefe::qt::setFXStackXmlOnPlate(plate, stack0);
        report("FX-FAV-FILE", bad.isEmpty(), bad.isEmpty() ? QString("save key wrote slot 5; reading the file restored it") : bad.join("; "));
    }
    {   // BANNER: the first-launch keyboard-preset bar. QSettings goes to a temp ini and the registry
        // is snapshotted, so the user's own Shortcuts/preset and keys are untouched.
        namespace sc = jefe::shortcuts;
        sc::Registry& reg = sc::Registry::instance();
        const sc::Registry::Snapshot snap = reg.snapshot();
        const QString dir = QDir::tempPath() + QStringLiteral("/jefe-banner-test-") +
                            QUuid::createUuid().toString(QUuid::Id128);
        QDir().mkpath(dir);
        const QSettings::Format oldFmt = QSettings::defaultFormat();
        const QString oldIniPath = sc::iniUserScopePath();
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir);
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QStringList bad;
        auto stored = []() { return QSettings().value("Shortcuts/preset").toString(); };
        auto clear = []() { QSettings s; s.remove("Shortcuts/preset"); s.sync(); };
        clear();
        if (!ShortcutsBanner_Qt::shouldShow(QSettings(), false)) bad << "unset preset should show";
        if (ShortcutsBanner_Qt::shouldShow(QSettings(), true)) bad << "test run should not show";
        for (const char* name : {"classic", "keep", "customize"}) {
            clear();
            reg.setPreset(QStringLiteral("editing"));
            {   // A stored custom key: a switch to 1.7 drops it, and it must not come back next launch.
                reg.setOverride("playback.play-pause", QKeySequence("Ctrl+Alt+Q"));
                QSettings s;
                reg.save(s);
                s.remove("Shortcuts/preset");   // still a first launch
                s.sync();
            }
            ShortcutsBanner_Qt banner;
            banner.show();
            bool customized = false;
            connect(&banner, &ShortcutsBanner_Qt::customizeRequested, &banner, [&]() { customized = true; });
            auto* b = banner.findChild<QPushButton*>(QStringLiteral("shortcuts.banner.") + name);
            if (!b) { bad << QStringLiteral("no %1 button").arg(name); continue; }
            b->click();
            const QString want = QString::fromLatin1(name) == "classic" ? "classic" : "editing";
            if (stored() != want) bad << QStringLiteral("%1 stored '%2'").arg(name, stored());
            if (reg.preset() != want) bad << QStringLiteral("%1 registry '%2'").arg(name, reg.preset());
            if (banner.isVisible()) bad << QStringLiteral("%1 left the bar visible").arg(name);
            if (customized != (QString::fromLatin1(name) == "customize")) bad << QStringLiteral("%1 customizeRequested=%2").arg(name).arg(customized);
            if (ShortcutsBanner_Qt::shouldShow(QSettings(), false)) bad << QStringLiteral("%1 still asks").arg(name);
            const bool keptStored = QSettings().contains("Shortcuts/overrides/playback.play-pause");
            if (keptStored != (QString::fromLatin1(name) != "classic"))
                bad << QStringLiteral("%1 stored override present=%2").arg(name).arg(keptStored);
            reg.clearOverride("playback.play-pause");
        }
        {   // Preferences can open on the Shortcuts section.
            PreferencesWindow_Qt dlg(this);
            QListWidget* sidebar = dlg.findChild<QListWidget*>();
            if (!dlg.showSection("prefs.shortcuts.page") || !sidebar || sidebar->currentItem()->text() != "Shortcuts")
                bad << "showSection(Shortcuts) did not select the page";
            dlg.cancelForTest();
        }
        QSettings::setDefaultFormat(oldFmt);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, oldIniPath);
        if (sc::iniUserScopePath() != oldIniPath) bad << "QSettings ini path not restored";
        reg.restore(snap);
        QDir(dir).removeRecursively();
        report("BANNER", bad.isEmpty(), bad.isEmpty() ? QString("shouldShow, 3 buttons write+apply the preset, Preferences opens on Shortcuts") : bad.join("; "));
    }
    pm->setMode(pl::PlateMode::Visible);
    layout(FRAMINGSINGLE_ID);

    printf("PLATEMANAGER-TEST %s\n", allPass ? "PASS" : "FAIL");
    fflush(stdout);
    return allPass ? 0 : 2;
}

void MainWindow_Qt::updateSessionTitle() {
    if (!currentSessionPath_.isEmpty()) {
        setWindowTitle(QString("JefeCheck — %1").arg(QFileInfo(currentSessionPath_).fileName()));
    } else if (!packageTitle_.isEmpty()) {
        setWindowTitle(QString("JefeCheck — %1").arg(packageTitle_));
    } else {
        setWindowTitle("JefeCheck");
    }
}

void MainWindow_Qt::saveLayout() {
    QSettings s;
    s.setValue(kSettingsGeometry, saveGeometry());
    s.setValue(kSettingsState, saveState());
}

void MainWindow_Qt::closeEvent(QCloseEvent* e) {
    saveLayout();
    // Write the recovery session and mark a clean exit so the next launch can
    // distinguish a crash from a normal close. Persist recent sessions.
    jefe::qt::writeRecoverySession();
    {
        QSettings s;
        s.setValue("Session/cleanExit", true);
        QStringList rs;
        for (const auto& p : jefe::qt::getRecentSessions())
            rs << QString::fromStdString(p);
        s.setValue("Session/recent", rs);
        QStringList rp;
        for (const auto& p : jefe::qt::getRecentPlaylists())
            rp << QString::fromStdString(p);
        s.setValue("Playlist/recent", rp);
    }
    QMainWindow::closeEvent(e);
}

void MainWindow_Qt::maybeRestoreSessionAtStartup() {
    if (!viewport_) return;
    if (!jefe::qt::getHasRecoverableSession()) return;
    const int mode = jefe::qt::getStartupSessionBehavior();  // 0 empty,1 reopen,2 ask
    auto doLoad = [this]() {
        viewport_->makeCurrent();
        if (jefe::qt::loadRecoverySession())
            jefe::qt::startLoadingAllTracks();   // kick the full decode (= Load All)
        viewport_->doneCurrent();
        refreshAfterSessionLoad();
    };
    if (mode == 1) { doLoad(); return; }                     // Reopen
    if (mode == 0 && lastExitWasClean_) return;              // Empty + clean → nothing
    // Ask (mode 2), or Empty after an unclean exit → prompt.
    const QString msg = lastExitWasClean_
        ? tr("Reopen your last session?")
        : tr("JefeCheck didn't close normally last time. "
             "Recover the previous session?");
    if (QMessageBox::question(this, tr("Session"), msg) == QMessageBox::Yes)
        doLoad();
}

void MainWindow_Qt::hideControlsForDemo() {
    if (!controlsHidden_) toggleHideControls();
}

void MainWindow_Qt::repaintViewportNow() {
    if (viewport_) viewport_->repaint();
}

bool MainWindow_Qt::stampActiveFrameNotes(const QString& outPath, QString* message) {
    auto say = [&](const QString& m) { if (message) *message = m; };
    if (!viewport_) {
        say(tr("Stamp failed: no viewport"));
        return false;
    }

    const int plate = jefe::qt::getActivePlate();
    jefe::qt::NoteStampResult r;

    // The notes layer is rasterised on the GPU, so the viewport's context must
    // be current -- the same requirement a render has (developer_notes.md §18).
    viewport_->makeCurrent();
    const bool ok = jefe::qt::stampNotesIntoExr(plate < 0 ? 0 : plate,
                                                outPath.toStdString(),
                                                /*writeHeader*/ true,
                                                /*writeLayer*/ true, r);
    viewport_->doneCurrent();

    if (!ok) {
        say(tr("Stamp failed: %1").arg(QString::fromStdString(r.error)));
        return false;
    }
    say(tr("Stamped %1 note(s) from %2 into %3 — %4 marked texels in the notes layer")
            .arg(r.noteCount)
            .arg(QFileInfo(QString::fromStdString(r.sourcePath)).fileName())
            .arg(QFileInfo(outPath).fileName())
            .arg(r.markedTexels));
    return true;
}

bool MainWindow_Qt::exportReviewSummary(const QString& outPath, ReviewSummaryStats* stats, QString* message) {
    auto say = [&](const QString& m) { if (message) *message = m; };
    if (summaryExportInProgress_) {
        say(tr("An export is already running"));
        return false;
    }
    ScopedFlag exportGuard(&summaryExportInProgress_);
    const QString suffix = QFileInfo(outPath).suffix().toLower();
    if (suffix != "txt" && suffix != "csv" && suffix != "pdf") {
        say(tr("Unsupported summary format \"%1\": use .pdf, .txt or .csv").arg(suffix));
        return false;
    }
    const std::vector<jefe::qt::SessionMedia> media = jefe::qt::getSessionMediaSet();
    if (media.empty()) {
        say(tr("Nothing to summarise: the session has no media"));
        return false;
    }
    {
        // Refuse an unwritable destination before any rendering starts.
        QFile probe(outPath + ".partial");
        if (!probe.open(QIODevice::WriteOnly)) {
            say(tr("Cannot write %1").arg(outPath));
            return false;
        }
        probe.close();
        probe.remove();
    }
    const QString title = currentSessionPath_.isEmpty()
                          ? tr("Untitled session")
                          : QFileInfo(currentSessionPath_).completeBaseName();
    gfcReviewSummary::Doc doc = jefe::qt::buildReviewSummary(media, title.toStdString());

    ReviewSummaryStats s;
    s.media = int(doc.media.size());
    s.rounds = gfcReviewSummary::roundCount(doc);
    s.notes = gfcReviewSummary::noteCount(doc);

    if (suffix == "pdf") {
        // Thumbnails and the session saved to restore a playlist item's tracks
        // live in a temporary directory removed when this block ends.
        QTemporaryDir tempDir(QDir::tempPath() + "/jefecheck_summary_XXXXXX");
        if (!tempDir.isValid()) {
            say(tr("Cannot create a temporary directory for the thumbnails"));
            return false;
        }
        s.tempDir = tempDir.path();
        renderSummaryThumbnails(media, doc, tempDir.path(), &s);
        int pages = 0;
        QString err;
        if (!jefe::qt::writeReviewSummaryPdf(doc, outPath, &pages, &err)) {
            say(err);
            return false;
        }
    } else {
        const std::string contents = (suffix == "txt") ? gfcReviewSummary::toText(doc)
                                                       : gfcReviewSummary::toCsv(doc);
        std::string err;
        if (!gfcReviewSummary::writeFileAtomically(outPath.toStdString(), contents, &err)) {
            say(QString::fromStdString(err));
            return false;
        }
    }

    if (stats) *stats = s;
    say(tr("Summary written: %1 %2 %3 media, %4 rounds, %5 notes")
            .arg(QFileInfo(outPath).fileName(), QString::fromUtf8("\xE2\x80\x94"))
            .arg(s.media).arg(s.rounds).arg(s.notes));
    return true;
}

void MainWindow_Qt::renderSummaryThumbnails(const std::vector<jefe::qt::SessionMedia>& media,
                                            gfcReviewSummary::Doc& doc, const QString& dir,
                                            ReviewSummaryStats* stats) {
    // What the export changes, put back when it is done.
    const int savedFrame = jefe::qt::getCurrentFrame();
    const int savedIn = jefe::qt::getInPoint();
    const int savedOut = jefe::qt::getOutPoint();
    const int savedPlaylistItem = jefe::qt::getSelectedPlaylistItem();
    const bool savedFromPlaylist = jefe::qt::currentContentIsPlaylistItem();
    // Saving or opening a session pushes it onto Recent Sessions; the
    // export's own temporary session must not stay there.
    const std::vector<std::string> savedRecents = jefe::qt::getRecentSessions();
    // Pause playback for the duration (playbackTimer_ would keep advancing
    // frames while notes/frames are swapped out for rendering); resume at the end.
    const bool wasPlaying = jefe::qt::isPlaying();

    // In a live remote session loads, seeks and play/pause are sent to peers, so the export must send nothing: no playlist-item load, no announcing track load,
    // and notifications muted around each shared-state step (no events pump there, so an inbound message can't unmute them halfway).
    const bool remote = jefe::qt::isRemoteConnected();
    auto quietly = [remote](const std::function<void()>& step) {
        if (remote) jefe::qt::setRemoteBroadcastsMuted(true);
        step();
        if (remote) jefe::qt::setRemoteBroadcastsMuted(false);
    };

    if (wasPlaying) quietly([] { jefe::qt::pausePlayback(); });

    // A playlist item replaces every track, so the session is saved first and
    // reopened at the end -- only when an item is going to be loaded.
    bool needsPlaylistItem = false;
    for (const jefe::qt::SessionMedia& m : media) {
        if (m.track < 0 && m.playlistItem >= 0) needsPlaylistItem = true;
    }
    const QString restore = dir + "/restore.jcs";
    const bool saved = needsPlaylistItem && !remote && jefe::qt::saveSession(restore.toStdString());

    // gfcSequence::forceLoad only works once the async loader thread has reached the frame, so the export waits (bounded, draining the GL upload queue) pumping the event loop minus user input.
    // summaryExportInProgress_ blocks a second export; the excluded input queues clicks instead of touching a half-restored session.
    auto waitUntil = [this](const std::function<bool()>& done, int timeoutMs) {
        QElapsedTimer waitTimer;
        waitTimer.start();
        while (!done() && waitTimer.elapsed() < timeoutMs) {
            if (jefe::qt::hasPendingTextureUploads()) {
                viewport_->makeCurrent();
                jefe::qt::uploadPendingTextures();
                viewport_->doneCurrent();
            } else {
                // Nothing to drain yet: a tiny sleep avoids busy-spinning while the
                // loader thread works.
                QThread::msleep(2);
            }
            // Exclude user input so a queued click/keystroke can't re-enter
            // export mid-wait; timers, paints and accessibility still run.
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        }
        return done();
    };
    // A track is ready once it has its frame list: a render force-loads any frame, resident or not.
    // One event-loop turn per track keeps the GUI responsive.
    auto waitForTrackFrame = [&](int track) {
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        return waitUntil([track] { return jefe::qt::getTrackTimelineState(track).numFrames > 0; }, 5000);
    };
    // Whether @a frame of @a track can be rendered: a frame the loader hasn't reached gets the load restarted at it, and a wait,
    // except where that restart would be announced to remote peers.
    auto frameReady = [&](int track, int frame) {
        if (jefe::qt::isTrackFrameReady(track, frame)) return true;
        bool started = false;
        viewport_->makeCurrent();   // restarting deletes the track's frame textures
        quietly([&] { started = jefe::qt::restartTrackLoadAtFrame(track, frame, !remote); });
        viewport_->doneCurrent();
        return started &&
               waitUntil([track, frame] { return jefe::qt::isTrackFrameReady(track, frame); }, 5000);
    };

    int loadedPlaylistItem = -1;
    for (size_t mi = 0; mi < media.size() && mi < doc.media.size(); ++mi) {
        const jefe::qt::SessionMedia& m = media[mi];
        gfcReviewSummary::Media& entry = doc.media[mi];
        int track = m.track;
        bool available = true;
        if (track < 0 && m.playlistItem >= 0) {
            track = m.playlistTrack;
            if (!saved) {
                // A remote session, or no saved session to put the tracks
                // back from: leave the tracks alone.
                available = false;
            } else if (loadedPlaylistItem != m.playlistItem) {
                // Loads the item's tracks, FX stacks and program state (its reviewed look);
                // replacing tracks deletes their textures, so the GL context must be current.
                viewport_->makeCurrent();
                jefe::qt::loadPlaylistItem(m.playlistItem);
                viewport_->doneCurrent();
                loadedPlaylistItem = m.playlistItem;
            }
        }
        const int plate = available ? jefe::qt::plateShowingTrack(track) : -1;
        bool ready = false;
        if (plate >= 0) {
            if (remote) {
                // A track's first load is announced to the peers: use only
                // a track that already has its frame list.
                ready = jefe::qt::getTrackTimelineState(track).numFrames > 0;
            } else {
                viewport_->makeCurrent();   // starting a load clears the track's textures
                ready = jefe::qt::prepareTrackForRender(track);
                viewport_->doneCurrent();
            }
        }
        if (ready) ready = waitForTrackFrame(track);
        const int firstFrame = ready ? jefe::qt::getTrackTimelineState(track).rangeStart : 1;

        for (size_t ri = 0; ri < entry.rounds.size(); ++ri) {
            for (size_t fi = 0; fi < entry.rounds[ri].frames.size(); ++fi) {
                gfcReviewSummary::Frame& f = entry.rounds[ri].frames[fi];
                const int frame = (f.frame == gfcReviewSummary::kAllFrames) ? firstFrame : f.frame;
                // frameReady() may pump events, so point the plate at this
                // round's notes only after it, right before the render.
                if (!ready || !frameReady(track, frame) ||
                    !jefe::qt::setPlateNotesToRound(plate, m.mediaPath, int(ri))) {
                    ++stats->thumbFail;
                    continue;
                }
                jefe::qt::RenderParams p;
                p.quadrant = plate;
                p.format = 5;               // PNG
                p.formatString = "png";
                p.from = p.to = frame;
                p.padding = 4;
                p.scale = 1.0f;
                p.path = dir.toStdString();
                p.prefix = QString("thumb_m%1_r%2_f%3_").arg(mi).arg(ri).arg(fi).toStdString();
                int sw = 0, sh = 0;
                jefe::qt::getRenderSourceSize(plate, sw, sh);
                if (sw > 0 && sh > 0) {
                    p.outWidth = 960;
                    p.outHeight = std::max(1, int(960.0 * sh / sw + 0.5));
                }
                p.burnInNotes = true;
                const QString file = QString::fromStdString(jefe::qt::previewRenderFilename(p));
                int rendered = 0;
                viewport_->makeCurrent();
                quietly([&] { rendered = jefe::qt::triggerSyncRender(p); });   // renders read their frame without moving the playhead
                viewport_->doneCurrent();
                const QImage thumb(file);
                if (rendered == 1 && !thumb.isNull()) {
                    f.thumbnailPath = file.toStdString();
                    ++stats->thumbs;
                    if (stats->firstThumbnail.isNull()) stats->firstThumbnail = thumb;
                } else {
                    ++stats->thumbFail;
                }
            }
        }
    }

    // Put back what the export changed: the plates' real notes, then (only if a
    // playlist item replaced the tracks) the saved session, via File -> Open Session.
    jefe::qt::syncPlateNotes();
    if (loadedPlaylistItem >= 0) {
        viewport_->makeCurrent();
        if (jefe::qt::loadSession(restore.toStdString())) jefe::qt::startLoadingAllTracks();
        viewport_->doneCurrent();
        refreshAfterSessionLoad();
        // startLoadingAllTracks() is async: wait for each track with media to land
        // its first frame so a caller rendering right after doesn't see a blank plate.
        for (int t = 0; t < 4; ++t) {
            if (!jefe::qt::getTrackParams(t).filename.empty()) waitForTrackFrame(t);
        }
    }
    // A session reopen restores neither the playlist selection nor the in/out points (every track load resets them),
    // so they go back explicitly, with Recent Sessions, the frame and playback.
    jefe::qt::setRecentSessions(savedRecents);
    quietly([&] {
        jefe::qt::restorePlaylistSelection(savedPlaylistItem, savedFromPlaylist);
        // Out first: setOutPoint pulls a later in point down to it, and the
        // saved in point is never after the saved out point.
        jefe::qt::setOutPoint(savedOut);
        jefe::qt::setInPoint(savedIn);
        jefe::qt::seekToFrame(savedFrame);
        // togglePlayFwd() starts forward playback from the paused state
        // pausePlayback() left at the start.
        if (wasPlaying) jefe::qt::togglePlayFwd();
    });
}

int MainWindow_Qt::runHeadlessSummaryTest(const QString& imagePath) {
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        printf("SUMMARY-TEST %s %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) ++failures;
    };
    auto readBytes = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    if (!viewport_) { printf("SUMMARY-TEST FAIL no viewport\n"); fflush(stdout); return 2; }

    // A private copy of the image, so the sidecar next to it is this test's alone.
    const QString work = QDir::tempPath() + "/jefecheck_summarytest_" +
                         QString::number(QDateTime::currentMSecsSinceEpoch());
    QDir().mkpath(work);
    const QString media = work + "/" + QFileInfo(imagePath).fileName();
    if (!QFile::copy(imagePath, media)) {
        printf("SUMMARY-TEST FAIL cannot copy %s\n", qPrintable(imagePath));
        fflush(stdout);
        return 2;
    }

    // One locked round with a stroke on frame 1 and a text note on every
    // frame, then an open round with no notes.
    {
        gfcReview review;
        review.mediaPath = gfcNoteStore::normalisePath(media.toStdString());
        gfcRevision& r1 = review.beginRevision("Supervisor");
        auto stroke = std::make_unique<gfcNoteStroke>();
        stroke->author = "Supervisor";
        stroke->quadID = 0;
        stroke->from = 1;
        stroke->to = 1;
        stroke->colorR = 1.0f; stroke->colorG = 0.0f; stroke->colorB = 0.0f;
        stroke->size = 12;
        stroke->pts = { gfcNotePoint{0.1f, 0.1f}, gfcNotePoint{0.9f, 0.9f}, gfcNotePoint{0.1f, 0.9f} };
        r1.addNote(std::move(stroke));
        auto text = std::make_unique<gfcNoteText>();
        text->author = "Supervisor";
        text->quadID = 0;
        text->always = true;
        text->anchor = gfcNotePoint{0.5f, 0.5f};
        text->text = "too warm, \"here\"";
        r1.addNote(std::move(text));
        r1.locked = true;
        review.beginRevision("Artist");
        check(gfcNoteStore::save(review), "fixture sidecar saved");
    }

    loadFileIntoPlate(0, media);
    jefe::qt::setActivePlate(0);

    ReviewSummaryStats stats;
    QString msg;
    const QString txt = work + "/summary.txt";
    check(exportReviewSummary(txt, &stats, &msg), "text summary exported");
    check(stats.media == 1 && stats.rounds == 2 && stats.notes == 2,
          "counts: one media, two rounds, two notes");
    const QString text = QString::fromUtf8(readBytes(txt));
    check(text.contains("== " + QFileInfo(media).fileName() + " =="), "text names the media");
    check(text.contains(QString::fromUtf8("Round 1 \xE2\x80\x94 Supervisor")) && text.contains("locked"),
          "text has the locked Supervisor round");
    check(text.contains(QString::fromUtf8("Round 2 \xE2\x80\x94 Artist")) && text.contains("  No notes"),
          "text keeps the empty Artist round");
    check(text.contains("\"too warm, \"here\"\""), "text quotes the text note");

    const QString csv = work + "/summary.csv";
    check(exportReviewSummary(csv, &stats, &msg), "CSV summary exported");
    const QByteArray csvBytes = readBytes(csv);
    check(csvBytes.startsWith("media,round_id,round_author,"), "CSV starts with the header");
    check(csvBytes.count("\r\n") == 3, "CSV has the header and one row per note");
    check(csvBytes.contains("\"too warm, \"\"here\"\"\""), "CSV quotes the text note");
    check(!QFile::exists(txt + ".partial") && !QFile::exists(csv + ".partial"), "no partial files left");
    check(!exportReviewSummary(work + "/summary.doc", &stats, &msg), "an unknown extension is refused");

    // A second media whose sidecar is valid XML but not a notes document: buildReviewSummary() should report "Notes unreadable", not "No notes".
    // Track 1, so track 0 stays the first media for the checks below.
    const QString media2 = work + "/unreadable_" + QFileInfo(media).fileName();
    if (!QFile::copy(imagePath, media2)) {
        printf("SUMMARY-TEST FAIL cannot copy %s\n", qPrintable(imagePath));
        fflush(stdout);
        return 2;
    }
    const std::string sidecar2 = gfcNoteStore::sidecarPathFor(
        gfcNoteStore::normalisePath(media2.toStdString()));
    {
        QFile f(QString::fromStdString(sidecar2));
        check(f.open(QIODevice::WriteOnly) && f.write("<other/>") > 0,
              "unreadable-notes sidecar written");
    }

    loadFileIntoPlate(1, media2);

    const QString txt2 = work + "/summary2.txt";
    check(exportReviewSummary(txt2, &stats, &msg), "third text summary exported");
    const QString text2 = QString::fromUtf8(readBytes(txt2));
    check(text2.contains("== " + QFileInfo(media2).fileName() + " ==\n  Notes unreadable\n"),
          "unreadable notes are reported for the second media");
    check(text2.contains(QString::fromUtf8("Round 1 \xE2\x80\x94 Supervisor")),
          "first media's round is still in the summary");

    // PDF: thumbnails through the plate pipeline with the round's notes burned
    // in, and what the export touched put back afterwards.

    // Pumps events (excluding user input) and drains texture uploads until
    // done() holds, the way the export itself waits for frames.
    auto pumpUntil = [this](const std::function<bool()>& done, int timeoutMs) {
        QElapsedTimer waited;
        waited.start();
        while (!done() && waited.elapsed() < timeoutMs) {
            if (jefe::qt::hasPendingTextureUploads()) {
                viewport_->makeCurrent();
                jefe::qt::uploadPendingTextures();
                viewport_->doneCurrent();
            } else {
                QThread::msleep(2);
            }
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        }
        return done();
    };
    // A numbered PNG sequence of `count` frames in its own directory; returns frame 1.
    auto writeSequence = [](const QString& dir, const QString& stem, int count, int hue) {
        QDir().mkpath(dir);
        for (int i = 1; i <= count; ++i) {
            QImage img(64, 64, QImage::Format_RGB32);
            img.fill(QColor::fromHsv(hue, 200, 60 + 30 * i));
            img.save(dir + "/" + stem + QString(".%1.png").arg(i, 4, 10, QChar('0')));
        }
        return dir + "/" + stem + ".0001.png";
    };
    // One round by `author` with a stroke on each of `frames`.
    auto saveStrokes = [](const QString& framePath, const char* author, std::initializer_list<int> frames) {
        gfcReview review;
        review.mediaPath = gfcNoteStore::normalisePath(framePath.toStdString());
        gfcRevision& r = review.beginRevision(author);
        for (int frame : frames) {
            auto stroke = std::make_unique<gfcNoteStroke>();
            stroke->author = author;
            stroke->quadID = 0;
            stroke->from = frame;
            stroke->to = frame;
            stroke->colorR = 0.0f; stroke->colorG = 1.0f; stroke->colorB = 0.0f;
            stroke->size = 8;
            stroke->pts = { gfcNotePoint{0.2f, 0.2f}, gfcNotePoint{0.8f, 0.8f} };
            r.addNote(std::move(stroke));
        }
        return gfcNoteStore::save(review);
    };

    // A six-frame sequence on track 2, with notes on frames 2 and 5.
    const QString seqFirst = writeSequence(work + "/seq", "shot", 6, 210);
    check(saveStrokes(seqFirst, "Lead", {2, 5}), "sequence sidecar saved");
    loadFileIntoPlate(2, seqFirst);
    // The whole sequence loads: frames outside the shortest-track loop limits
    // (frame 1 here, the image tracks are one frame) still load when they fit.
    check(pumpUntil([] { return jefe::qt::getTrackTimelineState(2).loadedCount >= 6; }, 5000),
          "the sequence loads");

    // The user's playlist state: the current tracks kept as playlist item 0
    // and loaded from it, so item 0 is selected and armed for auto-advance.
    jefe::qt::addCurrentAsPlaylistItem();
    viewport_->makeCurrent();
    jefe::qt::loadPlaylistItem(0);
    viewport_->doneCurrent();
    check(pumpUntil([] {
              return jefe::qt::getTrackTimelineState(0).loadedCount >= 1 &&
                     jefe::qt::getTrackTimelineState(2).loadedCount >= 6;
          }, 5000),
          "the tracks reload from playlist item 0");

    // Frames the cache doesn't hold still render; a frame outside the track never does, and the
    // export must not wait for it.
    check(jefe::qt::isTrackFrameReady(2, 2) && jefe::qt::restartTrackLoadAtFrame(2, 2, true),
          "a frame of the sequence can be rendered whether or not it is resident");
    QElapsedTimer outside;
    outside.start();
    check(!jefe::qt::isTrackFrameReady(2, 9) && !jefe::qt::restartTrackLoadAtFrame(2, 9, true) &&
              outside.elapsed() < 100,
          "a frame outside the sequence is refused at once");

    // What the export must put back: a frame other than the first, an in/out
    // range inside the sequence, the playlist selection, Recent Sessions and the tracks.
    auto setUserState = []() {
        jefe::qt::setOutPoint(5);
        jefe::qt::setInPoint(2);
        jefe::qt::seekToFrame(3);
    };
    jefe::qt::setRecentSessions({ (work + "/earlier.jcs").toStdString() });
    const std::vector<std::string> beforeRecents = jefe::qt::getRecentSessions();
    const std::string beforeFiles[3] = { jefe::qt::getTrackParams(0).filename,
                                         jefe::qt::getTrackParams(1).filename,
                                         jefe::qt::getTrackParams(2).filename };
    auto checkRestored = [&](const std::string& when, const ReviewSummaryStats& st) {
        printf("SUMMARY-TEST %s state: frame=%d in=%d out=%d item=%d fromPlaylist=%d recents=%zu tempDirExists=%d\n",
               when.c_str(), jefe::qt::getCurrentFrame(), jefe::qt::getInPoint(), jefe::qt::getOutPoint(),
               jefe::qt::getSelectedPlaylistItem(), jefe::qt::currentContentIsPlaylistItem() ? 1 : 0,
               jefe::qt::getRecentSessions().size(), QFileInfo::exists(st.tempDir) ? 1 : 0);
        auto what = [&](const char* s) { return when + ": " + s; };
        check(jefe::qt::getCurrentFrame() == 3, what("the current frame is restored").c_str());
        check(jefe::qt::getInPoint() == 2 && jefe::qt::getOutPoint() == 5,
              what("the in/out points are restored").c_str());
        check(jefe::qt::getSelectedPlaylistItem() == 0 && jefe::qt::currentContentIsPlaylistItem(),
              what("the playlist selection and its auto-advance arming are restored").c_str());
        check(jefe::qt::getRecentSessions() == beforeRecents, what("Recent Sessions is unchanged").c_str());
        check(!st.tempDir.isEmpty() && !QFileInfo::exists(st.tempDir),
              what("the export's temporary directory is removed").c_str());
        bool sameMedia = true;
        for (int t = 0; t < 3; ++t) {
            if (jefe::qt::getTrackParams(t).filename != beforeFiles[t]) sameMedia = false;
        }
        check(sameMedia, what("the tracks' media is restored").c_str());
    };

    const QString pdf = work + "/summary.pdf";

    // Re-entrancy: the frame-decode wait pumps the event loop (minus user input), so schedule a second export from that pump,
    // the only way to land inside the first call stack, and confirm it is refused.
    bool reentrantFired = false;
    bool reentrantResult = true;
    QString reentrantMsg;
    const QString reentrantPdf = work + "/reentrant.pdf";
    QTimer::singleShot(0, this, [&]() {
        reentrantFired = true;
        ReviewSummaryStats reentrantStats;
        reentrantResult = exportReviewSummary(reentrantPdf, &reentrantStats, &reentrantMsg);
    });

    setUserState();
    // As if the cache evicted everything: the export waits for each track's first frame (pumping
    // events, where the re-entrant export lands) and still renders every note's frame.
    viewport_->makeCurrent();
    int evicted = 0;
    for (int t = 0; t < 3; ++t) evicted += jefe::qt::evictTrackFrames(t);
    viewport_->doneCurrent();
    check(evicted >= 3 && jefe::qt::getTrackTimelineState(0).loadedCount == 0 &&
              jefe::qt::getTrackTimelineState(2).loadedCount == 0,
          "fixture: every track's frames evicted");
    check(exportReviewSummary(pdf, &stats, &msg), "PDF summary exported");
    printf("SUMMARY-TEST pdf: %s thumbs=%d thumbfail=%d\n", qPrintable(msg), stats.thumbs, stats.thumbFail);
    // Two entries on the image (all frames, frame 1) and frames 2 and 5 of the
    // sequence, none of them resident when the export started.
    check(stats.thumbs == 4 && stats.thumbFail == 0,
          "one thumbnail per frame entry, including frames that were not resident; none failed");
    const QByteArray pdfBytes = readBytes(pdf);
    check(pdfBytes.startsWith("%PDF-") && pdfBytes.trimmed().endsWith("%%EOF"), "PDF file is complete");
    check(!QFile::exists(pdf + ".partial"), "no partial PDF left");
    checkRestored("tracks-only PDF", stats);

    if (!reentrantFired) {
        check(false, "re-entrant export timer never fired during the export (test inconclusive -- the wait pump was not exercised)");
    } else {
        check(!reentrantResult, "a re-entrant export while one is running is refused");
        check(reentrantMsg.contains("already running"), "re-entrant export message says already running");
        check(!QFile::exists(reentrantPdf), "the re-entrant export wrote nothing");
    }

    // Burn-in reached the thumbnail: the same frame rendered with the empty
    // round (no notes) must differ from it.
    const QImage withNotes = stats.firstThumbnail;
    check(!withNotes.isNull(), "first thumbnail readable");
    const std::vector<jefe::qt::SessionMedia> set = jefe::qt::getSessionMediaSet();
    if (!withNotes.isNull() && !set.empty()) {
        check(jefe::qt::setPlateNotesToRound(0, set[0].mediaPath, 1), "plate shows the empty round");
        jefe::qt::RenderParams p;
        p.quadrant = 0;
        p.format = 5;
        p.formatString = "png";
        p.from = p.to = jefe::qt::getTrackTimelineState(0).rangeStart;
        p.padding = 4;
        p.scale = 1.0f;
        p.path = work.toStdString();
        p.prefix = "nonotes_";
        p.outWidth = withNotes.width();
        p.outHeight = withNotes.height();
        p.burnInNotes = true;
        const QString file = QString::fromStdString(jefe::qt::previewRenderFilename(p));
        viewport_->makeCurrent();
        jefe::qt::triggerSyncRender(p);
        viewport_->doneCurrent();
        jefe::qt::syncPlateNotes();
        QImage without(file);
        double diff = 0.0;
        if (!without.isNull()) {
            const QImage a = withNotes.convertToFormat(QImage::Format_RGBA8888);
            const QImage b = without.convertToFormat(QImage::Format_RGBA8888);
            const int w = std::min(a.width(), b.width());
            const int h = std::min(a.height(), b.height());
            double sum = 0.0;
            long long n = 0;
            for (int y = 0; y < h; ++y) {
                const uchar* ra = a.constScanLine(y);
                const uchar* rb = b.constScanLine(y);
                for (int x = 0; x < w * 4; ++x) { sum += std::abs(int(ra[x]) - int(rb[x])); ++n; }
            }
            diff = n ? sum / double(n) : 0.0;
        }
        printf("SUMMARY-TEST burn-in mean abs diff: %.3f\n", diff);
        check(!without.isNull() && diff > 0.0, "notes are burned into the thumbnail");
    }

    // Media only in a playlist item: a three-frame clip with a note on frame 2.
    // Rendering loads the item (replacing the tracks), so the export reopens its temporary session afterwards.
    const QString clipFirst = writeSequence(work + "/playlist", "clip", 3, 30);
    check(saveStrokes(clipFirst, "Client", {2}), "playlist clip sidecar saved");
    jefe::qt::addPlaylistFiles({ clipFirst.toStdString() });
    {
        bool playlistOnly = false;
        for (const jefe::qt::SessionMedia& m : jefe::qt::getSessionMediaSet()) {
            if (m.track < 0 && m.playlistItem == 1) playlistOnly = true;
        }
        check(playlistOnly, "the clip is playlist-only media (item 1, on no track)");
    }
    // Watches track 0 while an export runs: a loaded playlist item shows up
    // as track 0 holding the clip.
    bool sawPlaylistLoad = false;
    QTimer watch;
    watch.setInterval(1);
    connect(&watch, &QTimer::timeout, this, [&]() {
        if (jefe::qt::getTrackParams(0).filename != beforeFiles[0]) sawPlaylistLoad = true;
    });

    setUserState();
    watch.start();
    ReviewSummaryStats playlistStats;
    const bool playlistOk = exportReviewSummary(work + "/summary_playlist.pdf", &playlistStats, &msg);
    watch.stop();
    printf("SUMMARY-TEST playlist pdf: %s thumbs=%d thumbfail=%d\n", qPrintable(msg),
           playlistStats.thumbs, playlistStats.thumbFail);
    check(playlistOk, "PDF summary with playlist-only media exported");
    check(playlistStats.thumbs == 5 && playlistStats.thumbFail == 0,
          "the playlist-only media's frame entry gets a thumbnail too");
    check(sawPlaylistLoad, "the playlist item was loaded to render it");
    checkRestored("playlist PDF", playlistStats);

    // In a live remote session a playlist load would be sent to the peers, so the
    // export loads none: the clip's entry counts as thumbfail and the PDF is still written.
    jefe::qt::RemoteServerParams server;
    server.serverName = "summary-test";
    server.port = 47913;
    server.password = "";
    jefe::qt::connectAsServer(server);
    check(jefe::qt::isRemoteConnected(), "a remote session is live");
    check(pumpUntil([] {
              return jefe::qt::isTrackFrameReady(0, 1) && jefe::qt::isTrackFrameReady(2, 2) &&
                     jefe::qt::isTrackFrameReady(2, 5);
          }, 5000),
          "the reopened tracks have the frames the remote export renders");
    sawPlaylistLoad = false;
    setUserState();
    watch.start();
    ReviewSummaryStats remoteStats;
    const QString remotePdf = work + "/summary_remote.pdf";
    const bool remoteOk = exportReviewSummary(remotePdf, &remoteStats, &msg);
    watch.stop();
    printf("SUMMARY-TEST remote pdf: %s thumbs=%d thumbfail=%d\n", qPrintable(msg),
           remoteStats.thumbs, remoteStats.thumbFail);
    check(remoteOk && readBytes(remotePdf).startsWith("%PDF-"), "remote: the PDF is still written");
    check(remoteStats.thumbs == 4 && remoteStats.thumbFail == 1,
          "remote: the playlist-only entry counts as thumbfail, the tracks' entries render");
    check(!sawPlaylistLoad, "remote: no playlist item is loaded");
    checkRestored("remote PDF", remoteStats);
    jefe::qt::disconnectRemote();

    printf("SUMMARY-TEST: %s\n", failures == 0 ? "PASS" : "FAIL");
    fflush(stdout);
    return failures == 0 ? 0 : 2;
}

bool MainWindow_Qt::gatherPackageInput(const QString& outPath, bool includeMedia,
                                       jefe::qt::package::ExportInput& input, QString* message) {
    auto say = [&](const QString& m) { if (message) *message = m; };
    const std::vector<jefe::qt::SessionMedia> media = jefe::qt::getSessionMediaSet();
    if (media.empty()) {
        say(tr("Nothing to package: the session has no media"));
        return false;
    }

    // A QTemporaryDir removes itself and the session copy on every return path;
    // the session only passes through disk because saveSession() writes a file.
    QTemporaryDir tempDir;
    if (!tempDir.isValid()) {
        say(tr("Cannot create a temporary directory"));
        return false;
    }
    const QString sessionFile = tempDir.filePath("session.jcs");
    const RecentSessionsGuard keepRecents;   // the temp session must not stay on Recent Sessions
    if (!jefe::qt::saveSession(sessionFile.toStdString())) {
        say(tr("Cannot save the session"));
        return false;
    }
    QFile saved(sessionFile);
    if (!saved.open(QIODevice::ReadOnly)) {
        say(tr("Cannot read the saved session"));
        return false;
    }

    input = jefe::qt::package::ExportInput{};
    input.outPath = outPath.toStdString();
    input.includeMedia = includeMedia;
    input.sessionXml = saved.readAll().toStdString();
    input.appVersion = jefe::qt::appVersion();
    input.createdIso = gfcReviewSummary::isoUtc(time(nullptr));

    for (const jefe::qt::SessionMedia& m : media) {
        jefe::qt::package::ExportMedia em;
        em.mediaPath = m.mediaPath;
        em.frames = jefe::qt::listSequenceFrames(m.anyFramePath);
        if (em.frames.empty()) {
            say(tr("Cannot find the frames of %1").arg(QString::fromStdString(m.anyFramePath)));
            return false;
        }
        std::string err;
        gfcMediaFingerprint::Probe probe;
        if (!gfcMediaFingerprint::probe(em.frames.front(), probe, &err)) {
            say(QString::fromStdString(err));
            return false;
        }
        em.width = probe.width;
        em.height = probe.height;
        // An already-stored fingerprint is always packaged; a missing one is computed (and saved back)
        // only when the preference is on, so export otherwise never reads pixels.
        em.fingerprint = jefe::qt::reviewFingerprint(m.mediaPath);
        if (em.fingerprint.empty() && jefe::qt::getRelinkByFingerprint()) {
            em.fingerprint = gfcMediaFingerprint::compute(em.frames, &err);
            if (em.fingerprint.empty()) {
                say(QString::fromStdString(err));
                return false;
            }
            // Best effort: an unwritable sidecar keeps the value in memory, and
            // the packaged notes below carry it either way.
            jefe::qt::setReviewFingerprint(m.mediaPath, em.fingerprint);
        }
        em.notesXml = jefe::qt::reviewXmlForMedia(m.mediaPath);
        input.media.push_back(std::move(em));
    }

    std::vector<std::string> lutNames;
    std::string perr;
    if (!gfcSessionPaths::listLutNames(input.sessionXml, lutNames, &perr)) {
        say(QString::fromStdString(perr));
        return false;
    }
    for (const std::string& name : lutNames) {
        const std::string source = jefe::qt::lutSourcePath(name);
        if (!source.empty() && !jefe::qt::isInstallLutPath(source)) input.luts.emplace_back(name, source);
    }
    return true;
}

qint64 MainWindow_Qt::packageMediaBytes() {
    qint64 total = 0;
    for (const jefe::qt::SessionMedia& m : jefe::qt::getSessionMediaSet()) {
        for (const std::string& frame : jefe::qt::listSequenceFrames(m.anyFramePath)) {
            total += QFileInfo(QString::fromStdString(frame)).size();
        }
    }
    return total;
}

bool MainWindow_Qt::exportReviewPackage(const QString& outPath, bool includeMedia, PackageStats* stats, QString* message) {
    auto say = [&](const QString& m) { if (message) *message = m; };
    jefe::qt::package::ExportInput input;
    if (!gatherPackageInput(outPath, includeMedia, input, message)) return false;

    jefe::qt::package::Exporter exporter;
    QString err;
    if (!exporter.begin(input, &err)) {
        say(err);
        return false;
    }
    using State = jefe::qt::package::Exporter::State;
    State state = State::Running;
    while ((state = exporter.step(&err)) == State::Running) {}
    if (state != State::Done) {
        say(err.isEmpty() ? tr("Export failed") : err);
        return false;
    }

    PackageStats s;
    s.media = int(input.media.size());
    s.mediaIncluded = includeMedia;
    s.bytes = QFileInfo(outPath).size();
    if (stats) *stats = s;
    say(tr("Review package written: %1 (%2 media, %3)")
            .arg(QFileInfo(outPath).fileName())
            .arg(s.media)
            .arg(includeMedia ? tr("media included") : tr("media referenced")));
    return true;
}

QString MainWindow_Qt::makePackageFixture(const QString& imagePath, const QString& work) {
    const QString srcDir = work + "/src";
    QDir().mkpath(srcDir);
    const QString media = srcDir + "/" + QFileInfo(imagePath).fileName();
    if (!QFile::copy(imagePath, media)) return QString();
    gfcReview review;
    review.mediaPath = gfcNoteStore::normalisePath(media.toStdString());
    gfcRevision& round = review.beginRevision("Supervisor");
    auto stroke = std::make_unique<gfcNoteStroke>();
    stroke->author = "Supervisor";
    stroke->quadID = 0;
    stroke->from = 1;
    stroke->to = 1;
    stroke->pts = { gfcNotePoint{0.2f, 0.2f}, gfcNotePoint{0.8f, 0.8f} };
    round.addNote(std::move(stroke));
    round.locked = true;
    return gfcNoteStore::save(review) ? media : QString();
}

int MainWindow_Qt::runHeadlessPackageTest(const QString& imagePath) {
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        printf("PACKAGE-TEST %s %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) ++failures;
    };
    auto readBytes = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    if (!viewport_) { printf("PACKAGE-TEST FAIL no viewport\n"); fflush(stdout); return 2; }

    // relinkByFingerprint defaults off; the checks below expect export to compute and store a fingerprint, so turn it on
    // (the preference-off path has its own check further down).
    jefe::qt::setRelinkByFingerprint(true);

    const QString work = QDir::tempPath() + "/jefecheck_packagetest_" +
                         QString::number(QDateTime::currentMSecsSinceEpoch());
    const QString media = makePackageFixture(imagePath, work);
    if (media.isEmpty()) { printf("PACKAGE-TEST FAIL fixture\n"); fflush(stdout); return 2; }
    loadFileIntoPlate(0, media);
    jefe::qt::setActivePlate(0);
    jefe::qt::adjustPlateExposure(0, 1.5f);
    const std::string mediaKey = gfcNoteStore::normalisePath(media.toStdString());
    const std::string imageName = QFileInfo(media).fileName().toStdString();

    // A LUT outside the install path on plate 0, so the with-media export also proves LUT packaging.
    // Minimal valid Truelight Cube v2.0 (the only format loadLUT's ".cube" branch reads): header, "# width", "# Cube" marker, then edge^3 RGB triads.
    const QString lutPath = work + "/review_test.cube";
    {
        QFile f(lutPath);
        check(f.open(QIODevice::WriteOnly) &&
              f.write("# Truelight Cube v2.0\n"
                      "# width 2 2 2\n"
                      "# Cube\n"
                      "0.0 0.0 0.0\n"
                      "1.0 0.0 0.0\n"
                      "0.0 1.0 0.0\n"
                      "1.0 1.0 0.0\n"
                      "0.0 0.0 1.0\n"
                      "1.0 0.0 1.0\n"
                      "0.0 1.0 1.0\n"
                      "1.0 1.0 1.0\n") > 0,
              "test LUT written");
    }
    const std::string lutName = QFileInfo(lutPath).fileName().toStdString();
    // gfcLUTManager::loadLUT() calls CubeLUT::create3DTexture(), which needs
    // a current GL context (same requirement stampNotesIntoExr documents).
    viewport_->makeCurrent();
    jefe::qt::loadLUTFile(lutPath.toStdString());
    viewport_->doneCurrent();
    const std::vector<std::string> lutNames = jefe::qt::getLutNames();
    const auto lutPos = std::find(lutNames.begin(), lutNames.end(), lutName);
    check(lutPos != lutNames.end(), "test LUT loaded");
    if (lutPos != lutNames.end()) {
        // applyLUTToPlate() takes the GUI row index: 0 = "(No LUT)", row r>=1 =
        // lutManager entry r-1, so the raw lutManager index needs +1.
        jefe::qt::applyLUTToPlate(0, int(lutPos - lutNames.begin()) + 1);
    }

    // Export saves the session to a temp file and open loads the extracted one; neither may leave its path on Recent Sessions.
    // A known, non-empty list makes the comparison meaningful.
    const std::vector<std::string> knownRecents = { (work + "/earlier.jcs").toStdString(),
                                                    (work + "/earliest.jcs").toStdString() };
    jefe::qt::setRecentSessions(knownRecents);

    PackageStats stats;
    QString msg;
    const QString withMedia = work + "/with.jcreview";
    check(exportReviewPackage(withMedia, true, &stats, &msg), "package with media exported");
    printf("PACKAGE-TEST export: %s\n", qPrintable(msg));
    check(jefe::qt::getRecentSessions() == knownRecents, "exporting leaves Recent Sessions unchanged");
    check(stats.media == 1 && stats.mediaIncluded && stats.bytes > QFileInfo(media).size(),
          "stats: one media, included, larger than the image");

    gfcTar::Reader reader;
    std::string terr;
    std::string bytes;
    check(reader.open(withMedia.toStdString(), &terr), "the package is a valid archive");
    check(!reader.entries().empty() && reader.entries()[0].name == "manifest.json", "manifest.json is the first entry");
    const gfcTar::Entry* image = reader.find("media/000/" + imageName);
    check(image && reader.readBytes(*image, bytes, &terr) && QByteArray::fromStdString(bytes) == readBytes(media),
          "the image is packaged byte for byte");
    const gfcTar::Entry* session = reader.find("session.jcs");
    check(session && reader.readBytes(*session, bytes, &terr) &&
          bytes.find("filename=\"media/000/" + imageName + "\"") != std::string::npos,
          "the session points at the packaged image");
    gfcReview packagedNotes;
    const gfcTar::Entry* notes = reader.find("notes/000.jnotes");
    check(notes && reader.readBytes(*notes, bytes, &terr) && gfcNoteStore::fromXmlString(bytes, packagedNotes) &&
          packagedNotes.revisions.size() == 1,
          "the notes are packaged");
    jefe::qt::package::Manifest manifest;
    QString merr;
    std::string manifestBytes;
    check(!reader.entries().empty() && reader.readBytes(reader.entries()[0], manifestBytes, &terr) &&
          jefe::qt::package::manifestFromJson(QByteArray::fromStdString(manifestBytes), manifest, &merr) &&
          manifest.mediaIncluded && manifest.media.size() == 1 &&
          manifest.media[0].fingerprint.rfind("fp1:", 0) == 0 &&
          manifest.media[0].frames == std::vector<std::string>{imageName} && manifest.media[0].width > 0,
          "the manifest describes the media");
    gfcReview onDisk;
    check(gfcNoteStore::load(mediaKey, onDisk) && !manifest.media.empty() &&
          onDisk.fingerprint == manifest.media[0].fingerprint,
          "the source sidecar now records the fingerprint");
    const gfcTar::Entry* lut = reader.find("luts/" + lutName);
    check(lut && reader.readBytes(*lut, bytes, &terr) && !bytes.empty(), "the LUT is packaged");
    check(!manifest.luts.empty() && manifest.luts[0].name == lutName &&
          manifest.luts[0].file == "luts/" + lutName,
          "the manifest lists the packaged LUT");

    const QString withoutMedia = work + "/without.jcreview";
    check(exportReviewPackage(withoutMedia, false, &stats, &msg), "package without media exported");
    gfcTar::Reader lean;
    bool anyMedia = false;
    const bool leanOpened = lean.open(withoutMedia.toStdString(), &terr);
    if (leanOpened) {
        for (const gfcTar::Entry& e : lean.entries()) {
            if (e.name.rfind("media/", 0) == 0) anyMedia = true;
        }
    }
    const gfcTar::Entry* leanSession = leanOpened ? lean.find("session.jcs") : nullptr;
    check(leanOpened && !anyMedia && leanSession && lean.readBytes(*leanSession, bytes, &terr) &&
          bytes.find(media.toStdString()) != std::string::npos,
          "the lean package has no media and keeps the absolute path");
    check(!QFile::exists(withMedia + ".partial") && !QFile::exists(withoutMedia + ".partial"), "no partial files left");

    // Round trip: open the package with media.
    const QString before = work + "/before.jcs";
    jefe::qt::saveSession(before.toStdString());
    jefe::qt::setRecentSessions(knownRecents);   // the save above pushed before.jcs
    check(openReviewPackage(withMedia, false, &stats, &msg), "the package with media opens");
    printf("PACKAGE-TEST open: %s\n", qPrintable(msg));
    check(jefe::qt::getRecentSessions() == knownRecents, "opening leaves Recent Sessions unchanged");
    check(stats.lutsNotLoaded.isEmpty(), "an identical LUT already loaded under the same name counts as loaded");
    check(stats.resolved == 1 && stats.missing == 0, "media resolved from the package");
    const QString loaded = QString::fromStdString(jefe::qt::getTrackParams(0).filename);
    check(!stats.extractDir.isEmpty() &&
          QFileInfo(loaded).canonicalFilePath().startsWith(QFileInfo(stats.extractDir).canonicalFilePath()),
          "the track loads media from the extraction directory");
    check(readBytes(loaded) == readBytes(media), "the extracted media is byte-identical");
    gfcReview original;
    gfcReview reopened;
    const bool bothLoaded = gfcNoteStore::load(mediaKey, original) &&
                            gfcNoteStore::load(gfcNoteStore::normalisePath(loaded.toStdString()), reopened);
    original.mediaPath.clear();
    reopened.mediaPath.clear();
    check(bothLoaded && gfcNoteStore::toJsonString(original) == gfcNoteStore::toJsonString(reopened),
          "notes are identical after the round trip");
    const QString after = work + "/after.jcs";
    jefe::qt::saveSession(after.toStdString());
    auto plateAttr = [&readBytes](const QString& jcs, const char* name) {
        const QByteArray xml = readBytes(jcs);
        // A saved .jcs always starts with a UTF-8 BOM (gfcSessionManager
        // writes one); XMLNode::parseString, unlike parseFile, does not skip it.
        XMLResults results;
        XMLNode top = XMLNode::parseString(skipUtf8Bom(xml.constData()), NULL, &results);
        XMLNode plate = top.getChildNode("root").getChildNode("plates").getChildNode("plate", 0);
        XMLCSTR value = plate.isEmpty() ? nullptr : plate.getAttribute(name);
        return QString(value ? value : "");
    };
    check(!plateAttr(before, "exposure").isEmpty() &&
          plateAttr(before, "exposure") == plateAttr(after, "exposure") &&
          plateAttr(before, "gamma") == plateAttr(after, "gamma") &&
          plateAttr(before, "lut") == plateAttr(after, "lut"),
          "plate colour correction and LUT survive the round trip");
    check(openReviewPackage(withMedia, false, &stats, &msg), "opening the same package again works");

    // The loaded LUT's source changes on disk: the packaged LUT of the same
    // name is now a different grade, which must be reported, not shadowed.
    {
        QFile f(lutPath);
        check(f.open(QIODevice::Append) && f.write("# changed after export\n") > 0, "the loaded LUT's source is changed");
    }
    check(openReviewPackage(withMedia, false, &stats, &msg) && stats.lutsNotLoaded.size() == 1,
          "a different LUT already loaded under the same name is reported as not loaded");

    // With the preference off, exporting a media whose sidecar has no fingerprint
    // writes no sidecar beside it, and the manifest's fingerprint is empty.
    {
        jefe::qt::setRelinkByFingerprint(false);
        const QString noFpDir = work + "/nofp";
        QDir().mkpath(noFpDir);
        const QString noFpMedia = noFpDir + "/" + QFileInfo(imagePath).fileName();
        check(QFile::copy(imagePath, noFpMedia), "no-fingerprint fixture copied");
        const std::string noFpKey = gfcNoteStore::normalisePath(noFpMedia.toStdString());
        const std::string noFpSidecar = gfcNoteStore::sidecarPathFor(noFpKey);
        check(!QFile::exists(QString::fromStdString(noFpSidecar)), "no sidecar exists yet for the no-fingerprint fixture");
        loadFileIntoPlate(0, noFpMedia);
        jefe::qt::setActivePlate(0);
        PackageStats noFpStats;
        QString noFpMsg;
        const QString noFpPkg = work + "/nofingerprint.jcreview";
        check(exportReviewPackage(noFpPkg, true, &noFpStats, &noFpMsg),
              "a media with no existing fingerprint is exported with the preference off");
        gfcTar::Reader noFpReader;
        std::string noFpErr, noFpManifestBytes;
        jefe::qt::package::Manifest noFpManifest;
        QString noFpMerr;
        check(noFpReader.open(noFpPkg.toStdString(), &noFpErr) && !noFpReader.entries().empty() &&
              noFpReader.readBytes(noFpReader.entries()[0], noFpManifestBytes, &noFpErr) &&
              jefe::qt::package::manifestFromJson(QByteArray::fromStdString(noFpManifestBytes), noFpManifest, &noFpMerr) &&
              noFpManifest.media.size() == 1 && noFpManifest.media[0].fingerprint.empty(),
              "the manifest's fingerprint for it is empty");
        check(!QFile::exists(QString::fromStdString(noFpSidecar)), "no sidecar is written beside it");
        jefe::qt::setRelinkByFingerprint(true);   // restore: unrelated checks below don't exercise this preference
    }

    const QByteArray packageBytes = readBytes(withMedia);
    const QString truncated = work + "/truncated.jcreview";
    {
        QFile t(truncated);
        if (t.open(QIODevice::WriteOnly)) t.write(packageBytes.left(packageBytes.size() / 2));
    }
    const std::string trackBefore = jefe::qt::getTrackParams(0).filename;
    const QString titleBefore = windowTitle();
    const int lutCountBefore = jefe::qt::getLoadedLUTCount();
    check(!openReviewPackage(truncated, false, &stats, &msg) && msg.contains("truncated"),
          "a truncated package is refused");
    check(jefe::qt::getTrackParams(0).filename == trackBefore &&
          windowTitle() == titleBefore &&
          jefe::qt::getLoadedLUTCount() == lutCountBefore,
          "a refused package changes nothing");
    if (!stats.extractDir.isEmpty()) QDir(stats.extractDir).removeRecursively();

    printf("PACKAGE-TEST: %s\n", failures == 0 ? "PASS" : "FAIL");
    fflush(stdout);
    return failures == 0 ? 0 : 2;
}

bool MainWindow_Qt::openReviewPackage(const QString& packagePath, bool interactive, PackageStats* stats, QString* message) {
    namespace pkg = jefe::qt::package;
    auto say = [&](const QString& m) { if (message) *message = m; };
    if (!viewport_) {
        say(tr("No viewport"));
        return false;
    }

    pkg::OpenServices services;
    services.loadLut = [this](const std::string& path) {
        viewport_->makeCurrent();   // loading a LUT creates GL textures
        const jefe::qt::LutLoadOutcome outcome = jefe::qt::loadLUTFileReportingConflict(path);
        viewport_->doneCurrent();
        // A different LUT already loaded under this name would silently
        // shadow the packaged grade, so it lands in lutsNotLoaded.
        return outcome == jefe::qt::LutLoadOutcome::Loaded || outcome == jefe::qt::LutLoadOutcome::SameAlreadyLoaded;
    };
    services.reloadReview = [](const std::string& mediaPath) { jefe::qt::reloadReviewFromDisk(mediaPath); };
    services.searchPaths = jefe::qt::getSearchPaths();
    services.searchRecursive = jefe::qt::getSearchPathsRecursive();
    services.fingerprintRelink = jefe::qt::getRelinkByFingerprint();
    services.interactive = interactive;
    services.locate = [this](const pkg::ManifestMedia& media) {
        const QString name = QString::fromStdString(std::filesystem::path(media.originalPath).filename().string());
        return QFileDialog::getOpenFileName(this, tr("Locate %1").arg(name)).toStdString();
    };
    services.confirmMismatch = [this](const pkg::ManifestMedia&, const std::string& chosen) {
        return QMessageBox::question(
                   this, tr("Media does not match"),
                   tr("%1 does not match the media recorded in the package. Use it anyway?")
                       .arg(QString::fromStdString(chosen))) == QMessageBox::Yes;
    };

    const QString cacheRoot = !packageCacheRoot_.isEmpty()
        ? packageCacheRoot_
        : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/packages";
    QDir().mkpath(cacheRoot);
    pkg::OpenResult result;
    QString err;
    if (!pkg::openPackage(packagePath.toStdString(), cacheRoot.toStdString(), services, result, &err)) {
        say(err);
        return false;
    }

    bool loaded = false;
    {
        const RecentSessionsGuard keepRecents;   // the extracted session is not one the user chose
        viewport_->makeCurrent();   // loadSession uploads preview textures
        loaded = jefe::qt::loadSession(result.sessionPath);
        if (loaded) jefe::qt::startLoadingAllTracks();
        viewport_->doneCurrent();
    }
    if (!loaded) {
        // The package's LUTs are loaded and its notes merged by openPackage;
        // only the session failed to load, so say so.
        say(tr("The package's notes and LUTs were applied, but its session could not be loaded: %1")
                .arg(QString::fromStdString(result.sessionPath)));
        return false;
    }

    // The extracted session is not a file the user chose: Save Session asks where.
    currentSessionPath_.clear();
    packageTitle_ = QFileInfo(packagePath).fileName();
    updateSessionTitle();
    refreshAfterSessionLoad();

    PackageStats s;
    s.media = int(result.manifest.media.size());
    s.mediaIncluded = result.manifest.mediaIncluded;
    s.bytes = QFileInfo(packagePath).size();
    s.resolved = result.resolved;
    s.missing = result.missing;
    s.extractDir = QString::fromStdString(result.extractDir);
    for (const std::string& name : result.missingMedia) s.missingMedia << QString::fromStdString(name);
    for (const std::string& fx : result.fxNames) {
        if (!jefe::qt::isFxLoaded(fx)) s.missingFx << QString::fromStdString(fx);
    }
    for (const std::string& problem : result.notesProblems) s.notesProblems << QString::fromStdString(problem);
    for (const std::string& lut : result.lutsNotLoaded) s.lutsNotLoaded << QString::fromStdString(lut);
    if (stats) *stats = s;
    QString msg = tr("Opened review package %1: %2 of %3 media found")
                      .arg(QFileInfo(packagePath).fileName())
                      .arg(s.resolved)
                      .arg(s.media);
    if (!s.notesProblems.isEmpty() || !s.lutsNotLoaded.isEmpty()) {
        QStringList extras;
        if (!s.notesProblems.isEmpty()) {
            extras << (s.notesProblems.size() == 1 ? tr("1 notes problem")
                                                    : tr("%1 notes problems").arg(s.notesProblems.size()));
        }
        if (!s.lutsNotLoaded.isEmpty()) {
            extras << (s.lutsNotLoaded.size() == 1 ? tr("1 LUT not loaded")
                                                    : tr("%1 LUTs not loaded").arg(s.lutsNotLoaded.size()));
        }
        msg += "; " + extras.join("; ");
    }
    say(msg);
    return true;
}

int MainWindow_Qt::runHeadlessRelinkTest(const QString& imagePath) {
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        printf("RELINK-TEST %s %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) ++failures;
    };
    if (!viewport_) { printf("RELINK-TEST FAIL no viewport\n"); fflush(stdout); return 2; }

    const QString work = QDir::tempPath() + "/jefecheck_relinktest_" +
                         QString::number(QDateTime::currentMSecsSinceEpoch());

    // Pass 1, mode=fingerprint (relinkByFingerprint on): the media is moved AND renamed,
    // so the always-on file-name match cannot find it; only the fingerprint search can.
    {
        const QString media = makePackageFixture(imagePath, work);
        if (media.isEmpty()) { printf("RELINK-TEST FAIL fixture\n"); fflush(stdout); return 2; }
        loadFileIntoPlate(0, media);
        jefe::qt::setActivePlate(0);
        jefe::qt::setRelinkByFingerprint(true);

        PackageStats stats;
        QString msg;
        const QString lean = work + "/lean.jcreview";
        check(exportReviewPackage(lean, false, &stats, &msg), "pass 1: package without media exported");

        const QString movedDir = work + "/moved/deep";
        QDir().mkpath(movedDir);
        const QString moved = movedDir + "/renamed_" + QFileInfo(media).fileName();
        check(QFile::rename(media, moved), "pass 1: the media is moved AND renamed away from its recorded path");
        // "use search paths" off: the fingerprint relink must not depend on it.
        jefe::qt::setSearchPaths({(work + "/moved").toStdString()}, true, false);

        check(openReviewPackage(lean, false, &stats, &msg), "pass 1: the package opens");
        printf("RELINK-TEST pass 1 mode=fingerprint open: %s resolved=%d missing=%d\n",
               qPrintable(msg), stats.resolved, stats.missing);
        check(stats.resolved == 1 && stats.missing == 0, "pass 1: the renamed media is resolved by fingerprint");
        check(QFileInfo(QString::fromStdString(jefe::qt::getTrackParams(0).filename)).canonicalFilePath() ==
              QFileInfo(moved).canonicalFilePath(),
              "pass 1: the track loads the moved, renamed media");
        gfcReview relinked;
        check(gfcNoteStore::load(gfcNoteStore::normalisePath(moved.toStdString()), relinked) &&
              relinked.revisions.size() == 1,
              "pass 1: the notes follow the media");
        if (!stats.extractDir.isEmpty()) QDir(stats.extractDir).removeRecursively();
    }

    // Pass 2, mode=name (relinkByFingerprint off): the media keeps its name and
    // is only moved, so the always-on file-name match resolves it.
    {
        const QString media = makePackageFixture(imagePath, work + "/pass2");
        if (media.isEmpty()) { printf("RELINK-TEST FAIL fixture (pass 2)\n"); fflush(stdout); return 2; }
        loadFileIntoPlate(0, media);
        jefe::qt::setActivePlate(0);
        jefe::qt::setRelinkByFingerprint(false);

        PackageStats stats;
        QString msg;
        const QString lean = work + "/pass2/lean.jcreview";
        check(exportReviewPackage(lean, false, &stats, &msg), "pass 2: package without media exported");

        const QString movedDir = work + "/pass2/moved/deep";
        QDir().mkpath(movedDir);
        const QString moved = movedDir + "/" + QFileInfo(media).fileName();   // same name, only moved
        check(QFile::rename(media, moved), "pass 2: the media is moved, keeping its recorded name");
        jefe::qt::setSearchPaths({(work + "/pass2/moved").toStdString()}, true, false);

        check(openReviewPackage(lean, false, &stats, &msg), "pass 2: the package opens");
        printf("RELINK-TEST pass 2 mode=name open: %s resolved=%d missing=%d\n",
               qPrintable(msg), stats.resolved, stats.missing);
        check(stats.resolved == 1 && stats.missing == 0, "pass 2: the moved media is found by name with the preference off");
        check(QFileInfo(QString::fromStdString(jefe::qt::getTrackParams(0).filename)).canonicalFilePath() ==
              QFileInfo(moved).canonicalFilePath(),
              "pass 2: the track loads the moved media");
        gfcReview relinked;
        check(gfcNoteStore::load(gfcNoteStore::normalisePath(moved.toStdString()), relinked) &&
              relinked.revisions.size() == 1,
              "pass 2: the notes follow the media");
        if (!stats.extractDir.isEmpty()) QDir(stats.extractDir).removeRecursively();
    }

    printf("RELINK-TEST: %s\n", failures == 0 ? "PASS" : "FAIL");
    fflush(stdout);
    return failures == 0 ? 0 : 2;
}

int MainWindow_Qt::runHeadlessPackageDialogTest(const QString& imagePath) {
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        printf("PACKAGE-DIALOG-TEST %s %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) ++failures;
    };
    const QString work = QDir::tempPath() + "/jefecheck_packagedialogtest_" +
                         QString::number(QDateTime::currentMSecsSinceEpoch());
    const QString media = makePackageFixture(imagePath, work);
    if (media.isEmpty()) { printf("PACKAGE-DIALOG-TEST FAIL fixture\n"); fflush(stdout); return 2; }
    loadFileIntoPlate(0, media);
    jefe::qt::setActivePlate(0);

    check(ReviewPackageDialog_Qt::formatBytes(0) == "0 B" &&
          ReviewPackageDialog_Qt::formatBytes(1536) == "1.5 KB" &&
          ReviewPackageDialog_Qt::formatBytes(5LL * 1024 * 1024 * 1024) == "5.0 GB" &&
          ReviewPackageDialog_Qt::formatBytes(1023) == "1023 B" &&
          ReviewPackageDialog_Qt::formatBytes(1048525) == "1.0 MB",
          "sizes are formatted for people");

    ReviewPackageDialog_Qt dialog(
        [this](const QString& out, bool includeMedia, jefe::qt::package::ExportInput& input, QString* message) {
            return gatherPackageInput(out, includeMedia, input, message);
        },
        packageMediaBytes(), this);
    auto waitUntilIdle = [&dialog]() {
        QElapsedTimer clock;
        clock.start();
        while (dialog.isRunning() && clock.elapsed() < 60000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }
    };

    const QString out = work + "/dialog.jcreview";
    dialog.setOutputPath(out);
    dialog.setIncludeMedia(true);
    dialog.startExport();
    check(dialog.isRunning(), "the export starts");
    waitUntilIdle();
    printf("PACKAGE-DIALOG-TEST message: %s\n", qPrintable(dialog.lastMessage()));
    check(!dialog.isRunning() && QFileInfo::exists(out) && dialog.progressPercent() == 100,
          "the export finishes with progress at 100%");

    // A path without the .jcreview suffix gets it appended, and the file the
    // path named is neither created nor overwritten.
    const QString txtOut = work + "/out.txt";
    dialog.setOutputPath(txtOut);
    dialog.setIncludeMedia(false);
    dialog.startExport();
    waitUntilIdle();
    check(!dialog.isRunning() && QFileInfo::exists(txtOut + ".jcreview") && !QFileInfo::exists(txtOut),
          "out.txt is written as out.txt.jcreview and out.txt is not created");
    const QString keepOut = work + "/keep.txt";
    {
        QFile keep(keepOut);
        if (keep.open(QIODevice::WriteOnly)) keep.write("keep me");
    }
    dialog.setOutputPath(keepOut);
    dialog.startExport();
    waitUntilIdle();
    {
        QFile keep(keepOut);
        check(!dialog.isRunning() && QFileInfo::exists(keepOut + ".jcreview") && keep.open(QIODevice::ReadOnly) &&
              keep.readAll() == "keep me",
              "an existing keep.txt is left untouched; the package goes to keep.txt.jcreview");
    }
    dialog.setIncludeMedia(true);

    const QString cancelled = work + "/cancelled.jcreview";
    dialog.setOutputPath(cancelled);
    dialog.startExport();
    {
        QPushButton* cancelButton = dialog.findChild<QPushButton*>("dialog.package.cancel.button");
        check(cancelButton && cancelButton->text() == tr("Cancel"), "a new export shows Cancel, not Close");
    }
    dialog.cancelExport();
    QCoreApplication::processEvents();
    check(!dialog.isRunning() && !QFileInfo::exists(cancelled) && !QFileInfo::exists(cancelled + ".partial"),
          "cancel leaves neither package nor partial file");

    dialog.setOutputPath(QString());
    dialog.startExport();
    check(!dialog.isRunning() && !dialog.lastMessage().isEmpty(), "an empty path is refused with a message");

    printf("PACKAGE-DIALOG-TEST: %s\n", failures == 0 ? "PASS" : "FAIL");
    fflush(stdout);
    return failures == 0 ? 0 : 2;
}

void MainWindow_Qt::setPackageCacheRoot(const QString& dir) {
    packageCacheRoot_ = dir;
}

void MainWindow_Qt::refreshNotesForLoadedMedia() {
    // Two halves: syncPlateNotes() lazily loads the sidecar and hands notes to the plate so footage shows its markup on open;
    // refresh() updates the dock, which otherwise waits for plateStateChanged and claims no media is loaded.
    jefe::qt::syncPlateNotes();
    if (notesPanelWidget_) notesPanelWidget_->refresh();
}

void MainWindow_Qt::loadFileIntoPlate(int plateIdx, const QString& path) {
    loadFileIntoPlate(plateIdx, path, 1.0f);
}

void MainWindow_Qt::loadFileIntoPlate(int plateIdx, const QString& path,
                                      float scale) {
    if (!viewport_ || path.isEmpty()) return;
    if (plateIdx < 0 || plateIdx > 3) return;

    QString resolved = path;

    // Folder drop: pick the first image-like file (alpha-sorted); findSequenceFiles discovers the rest.
    // Accept anything OIIO probably handles plus DPX/EXR; leave real checks to the loader.
    if (QFileInfo(resolved).isDir()) {
        static const QStringList kImageFilters{
            "*.exr", "*.EXR",
            "*.dpx", "*.DPX",
            "*.png", "*.PNG",
            "*.jpg", "*.JPG", "*.jpeg", "*.JPEG",
            "*.tif", "*.TIF", "*.tiff", "*.TIFF",
            "*.tga", "*.TGA",
            "*.bmp", "*.BMP",
            "*.mov", "*.MOV", "*.mp4", "*.MP4", "*.mxf", "*.MXF",
        };
        QDir dir(resolved);
        const QStringList entries =
            dir.entryList(kImageFilters, QDir::Files, QDir::Name);
        if (entries.isEmpty()) {
            statusBar()->showMessage(
                QString("No image or movie files in %1").arg(resolved), 5000);
            return;
        }
        resolved = dir.absoluteFilePath(entries.first());
    }

    const QString name = QFileInfo(resolved).fileName();

    // GL texture uploads happen inside loadPreview, so the viewport's
    // context must be current on the calling thread.
    viewport_->makeCurrent();
    const bool ok =
        jefe::qt::loadFileIntoPlate(resolved.toStdString(), plateIdx,
                                    /*kickOffSequenceLoad=*/true,
                                    scale);
    viewport_->doneCurrent();

    if (!ok) {
        statusBar()->showMessage(
            QString("Load failed: %1").arg(resolved), 5000);
        return;
    }

    viewport_->update();
    // The preview frame is loaded: refresh the plate cards so frame-derived
    // widgets (e.g. the Aspect control's native ratio) update immediately.
    if (plateManagerWidget_) plateManagerWidget_->refreshAllCards();
    refreshNotesForLoadedMedia();
    static const char kPlateNames[4] = {'A', 'B', 'C', 'D'};
    if (scale < 0.999f) {
        // Flash a 3-second message so the Shift / Shift+Cmd modifier is visible.
        statusBar()->showMessage(
            QString("%1 loaded into Track %2 at %3% scale")
                .arg(name)
                .arg(QChar(kPlateNames[plateIdx]))
                .arg(int(scale * 100.0f + 0.5f)),
            3000);
    } else {
        statusBar()->showMessage(
            QString("%1 loaded into Track %2")
                .arg(name)
                .arg(QChar(kPlateNames[plateIdx])));
    }
}

void MainWindow_Qt::onFileDropped(const QString& path, float scale) {
    // Drag always goes to plate 0.
    loadFileIntoPlate(0, path, scale);
}

void MainWindow_Qt::openLoadWindow() {
    // Non-modal: the user keeps working while sequences are prepped. show() not exec():
    // the drop-forwarding signal/slot chain needs the main event loop pumping.
    if (!loadWindowDialog_) {
        loadWindowDialog_ = new LoadWindowDialog_Qt(viewport_, this);
        connect(viewport_, &GlViewport_Qt::fileDroppedWhileLoadWindowOpen,
                this, &MainWindow_Qt::onLoadWindowDropForwarded);
        // When the Load Sequence Manager closes the tracks' preview frames are
        // decoded; refresh the plate cards so frame-derived state reflects them.
        connect(loadWindowDialog_, &QDialog::finished, this, [this](int) {
            if (plateManagerWidget_) plateManagerWidget_->refreshAllCards();
            refreshNotesForLoadedMedia();
        });
    }
    loadWindowDialog_->show();
    loadWindowDialog_->raise();
    loadWindowDialog_->activateWindow();
}

void MainWindow_Qt::onLoadWindowDropForwarded(int plateIdx,
                                              const QString& path) {
    if (loadWindowDialog_) loadWindowDialog_->setTrackFilename(plateIdx, path);
}

void MainWindow_Qt::startAutoload() {
    if (!viewport_) return;

    // Text renderer init runs once before LUT/FX autoload (cheap: ~170KB FreeType read, no atlas bake yet).
    // It needs the viewport's GL context current, or gfc_gl_draw calls from gfcPlate silently early-return (fontLoaded stays false).
    viewport_->makeCurrent();
    jefe::qt::initializeTextRenderer(viewport_->devicePixelRatioF());
    viewport_->doneCurrent();

    const std::string dir = jefe::qt::resolveInstallPath();
    if (dir.empty()) {
        if (startupStatusLabel_) {
            startupStatusLabel_->setText(
                "Startup: No FX/LUT directory found");
        }
        autoloadPhase_ = AutoloadPhase::Done;
        return;
    }
    lutPaths_ = jefe::qt::getInstallLUTPaths(dir);
    fxPaths_ = jefe::qt::getInstallFXPaths(dir);
    autoloadIdx_ = 0;
    autoloadPhase_ = AutoloadPhase::LUTs;
    if (startupStatusLabel_) {
        startupStatusLabel_->setText(
            QStringLiteral("Startup: Loading LUTs (0/%1)…")
                .arg(lutPaths_.size()));
    }
    QTimer::singleShot(0, this, [this]() { autoloadStep(); });
}

void MainWindow_Qt::autoloadStep() {
    if (!viewport_) return;

    auto setStatus = [this](const QString& text) {
        if (startupStatusLabel_) startupStatusLabel_->setText(text);
    };

    // Make the GL context current per step (not once around the whole autoload)
    // so the viewport's paintGL runs cleanly between slot invocations.
    viewport_->makeCurrent();

    if (autoloadPhase_ == AutoloadPhase::LUTs) {
        if (autoloadIdx_ < (int)lutPaths_.size()) {
            jefe::qt::loadOneLUTFile(lutPaths_[autoloadIdx_]);
            ++autoloadIdx_;
            setStatus(QStringLiteral("Startup: Loading LUTs (%1/%2)…")
                          .arg(autoloadIdx_).arg(lutPaths_.size()));
            viewport_->doneCurrent();
            QTimer::singleShot(0, this, [this]() { autoloadStep(); });
            return;
        }
        // LUTs done — refresh visible LUT widgets so the panel and
        // plate-card combos pick up everything loaded so far.
        if (lutPanelWidget_) lutPanelWidget_->refreshList();
        if (plateManagerWidget_) plateManagerWidget_->refreshAllCards();
        autoloadPhase_ = AutoloadPhase::FXs;
        autoloadIdx_ = 0;
        setStatus(QStringLiteral("Startup: Loading FXs (0/%1)…")
                      .arg(fxPaths_.size()));
        viewport_->doneCurrent();
        QTimer::singleShot(0, this, [this]() { autoloadStep(); });
        return;
    }

    if (autoloadPhase_ == AutoloadPhase::FXs) {
        if (autoloadIdx_ < (int)fxPaths_.size()) {
            jefe::qt::loadOneFXFile(fxPaths_[autoloadIdx_]);
            ++autoloadIdx_;
            setStatus(QStringLiteral("Startup: Loading FXs (%1/%2)…")
                          .arg(autoloadIdx_).arg(fxPaths_.size()));
            viewport_->doneCurrent();
            QTimer::singleShot(0, this, [this]() { autoloadStep(); });
            return;
        }
        // FX list fully populated — sortFXs + rebuildFXHashMap once,
        // then health-check counts.
        jefe::qt::finalizeFXLoad();
        jefe::qt::loadFXFavoritesFile(jefe::qt::getFavoritesFilePath());
        viewport_->doneCurrent();
        autoloadPhase_ = AutoloadPhase::Done;

        const int wantFX  = jefe::qt::getExpectedFXCount();
        const int gotFX   = jefe::qt::getLoadedFXCount();
        const int wantLUT = jefe::qt::getExpectedLUTCount();
        const int gotLUT  = jefe::qt::getLoadedLUTCount();
        if (gotFX == wantFX && gotLUT == wantLUT) {
            setStatus(QStringLiteral("Startup: Ready (%1 FX, %2 LUT)")
                          .arg(gotFX).arg(gotLUT));
        } else {
            setStatus(QStringLiteral(
                "Startup: Errors (%1/%2 FX, %3/%4 LUT)")
                .arg(gotFX).arg(wantFX)
                .arg(gotLUT).arg(wantLUT));
        }

        // FX autoload finished: rebuild the FX panel so the "+ Add FX" menu and
        // the rest of the panel reflect the loaded effects.
        if (fxParamPanelWidget_) fxParamPanelWidget_->refresh();
        if (plateManagerWidget_) plateManagerWidget_->refreshAllCards();
    }
}

// Surfaces whose owning plan has not landed yet: violations print but never fail the run.
static const QStringList kDensityDeferred = {};

QMessageBox* MainWindow_Qt::makeAboutBox() {
    auto* box = new QMessageBox(this);
    box->setWindowTitle(tr("About JefeCheck"));
    box->setObjectName("dialog.about");
    box->setTextFormat(Qt::RichText);
    box->setIconPixmap(windowIcon().pixmap(64, 64));
    // Only the name and version go in the main text: macOS sets a message box's main
    // text in bold, which made the whole paragraph bold. The rest is the regular-weight
    // informative text.
    // Hardcoded copy of JEFE_VERSION (gfcStructures.h pulls glad, which can't share a TU with QtGui on macOS);
    // keep in sync with that define and CMakeLists.txt's project() VERSION.
    box->setText(tr("JefeCheck %1").arg(QStringLiteral("2.0.0")));
    box->setInformativeText(
        tr("<p>Frame review, playback and color correction for film and TV.</p>"
           "<p>By Daniel Gollas<br>"
           "Written 2006 to 2014, released as open source in 2026 under the "
           "GNU GPL, version 2 or later.</p>"
           "<p><a href='https://github.com/danielgollas/jefecheck'>"
           "github.com/danielgollas/jefecheck</a></p>"
           "<p style='color:#a0a0a0'>Built %1 %2</p>")
            .arg(QStringLiteral(__DATE__))
            .arg(QStringLiteral(__TIME__)));
    return box;
}

int MainWindow_Qt::runHeadlessUiDensityTest(const QString& outDir) {
    // A failing self-test still lets the surfaces run, so one run shows everything.
    const bool lutDirOk = LUTPreview_Qt::runDirectionSelfTest();
    const bool selfTestOk = jefe::qt::ui::runDensityCheckerSelfTest() && lutDirOk;
    if (!outDir.isEmpty()) QDir().mkpath(outDir);

    int failures = 0;
    if (!selfTestOk) {
        printf("UI-DENSITY selftest FAIL\n");
        ++failures;
    }
    // Several passes: item views lay out on a zero-timer and only then move their index widgets.
    auto settle = []() { for (int i = 0; i < 4; ++i) QCoreApplication::processEvents(); };
    auto fileSafe = [](QString s) { return s.replace(QRegularExpression("[^A-Za-z0-9._-]+"), "_"); };

    // One surface: check, print, optionally save a PNG. `label` is the line text after UI-DENSITY.
    auto record = [&](const QString& name, const QString& label, QWidget* root, const QString& pngBase, QWidget* grabWidget = nullptr) {
        const auto v = jefe::qt::ui::checkDensity(root);
        const bool deferred = kDensityDeferred.contains(name);
        const char* verdict = v.isEmpty() ? "PASS" : (deferred ? "DEFERRED" : "FAIL");
        printf("UI-DENSITY %s %s\n", qPrintable(label), verdict);
        for (const auto& x : v)
            printf("    %s %s: %s\n", qPrintable(x.rule), qPrintable(x.widgetPath), qPrintable(x.detail));
        if (!v.isEmpty() && !deferred) failures += int(v.size());
        if (!outDir.isEmpty() && !pngBase.isEmpty())
            (grabWidget ? grabWidget : root)->grab().save(outDir + "/" + fileSafe(pngBase) + ".png");
    };

    const QList<QDockWidget*> docks = {timelineDock_, lutDock_, playlistDock_, notesDock_,
                                       plateDock_, fxParamsDock_, remoteDock_};
    QMap<QDockWidget*, bool> wasVisible;
    for (auto* d : docks) wasVisible[d] = d->isVisible();

    // One playlist item with its cards expanded, so the cards the list hosts are checked.
    QTemporaryDir seedDir;
    const int playlistBefore = int(jefe::qt::getPlaylistItemNames().size());
    QCheckBox* compactCheck = playlistPanelWidget_ ? playlistPanelWidget_->findChild<QCheckBox*>("playlist.check.compact") : nullptr;
    const bool compactWas = compactCheck && compactCheck->isChecked();
    {
        const QString seed = seedDir.path() + "/density_seed_plate_with_a_long_name.0001.png";
        QImage img(64, 36, QImage::Format_RGB32);
        img.fill(Qt::darkGray);
        if (!seedDir.isValid() || !img.save(seed)) {
            printf("    playlist-seed could not write %s\n", qPrintable(seed));
            ++failures;
        } else {
            jefe::qt::addPlaylistFile(seed.toStdString());
            if (compactCheck) compactCheck->setChecked(false);   // expanded cards: header and detail rows
            if (playlistPanelWidget_) playlistPanelWidget_->refreshList();
            if (int(jefe::qt::getPlaylistItemNames().size()) != playlistBefore + 1) {
                printf("    playlist-seed item was not added\n");
                ++failures;
            }
        }
    }

    const QList<QSize> windowSizes = {{1280, 800}, {1920, 1080}};
    for (const QSize& ws : windowSizes) {
        resize(ws);
        settle();
        for (QDockWidget* dock : docks) {
            if (!dock || !dock->widget()) continue;
            const QString name = dock->objectName();
            // Only the dock under test is visible, so the others do not squeeze it.
            for (auto* d : docks) if (d != dock) d->hide();

            if (name == "dock.luts") {
                // Select a 3D LUT so the (otherwise hidden) 3D controls are exercised.
                auto* list = dock->widget()->findChild<QTreeWidget*>("lut.list");
                QTreeWidgetItem* pick3D = nullptr;
                QTreeWidgetItem* pickLong = nullptr;
                if (list) {
                    for (int r = 0; r < list->topLevelItemCount(); ++r) {
                        auto* it = list->topLevelItem(r);
                        if (it->text(1) != "3D") continue;
                        if (!pick3D) pick3D = it;
                        if (!pickLong && it->text(0).size() > 40) pickLong = it;
                    }
                }
                if (!pick3D) printf("UI-DENSITY LUT-3D SKIPPED (no 3D LUT loaded)\n");
                else {
                    if (pickLong) { list->setCurrentItem(pickLong); printf("UI-DENSITY LUT-3D long-name selected: %s\n", qPrintable(pickLong->text(0))); }
                    else { list->setCurrentItem(pick3D); printf("UI-DENSITY LUT-3D selected: %s (no name > 40 chars available)\n", qPrintable(pick3D->text(0))); }
                }
            }
            if (name == "dock.luts") {
                // Synthetic 120-char name through the same path setLut uses: must elide, not widen.
                auto* pv = dock->widget()->findChild<LUTPreview_Qt*>();
                auto* list = dock->widget()->findChild<QTreeWidget*>("lut.list");
                if (pv && list && !list->selectedItems().isEmpty()) {
                    auto d = jefe::qt::getLutPreview(list->selectedItems().first()->data(0, Qt::UserRole).toInt());
                    if (d.valid) { d.name = std::string(120, 'n'); pv->setLut(d); }
                }
            }
            // The FX dock is checked with real cards: sliders, knobs, a field grid, bools and pickers.
            int fxPlateBefore = -1;
            std::string fxStackBefore;
            if (name == "dock.fxparams") {
                fxPlateBefore = jefe::qt::getActivePlate();
                jefe::qt::setActivePlate(0);
                fxStackBefore = jefe::qt::getFXStackXmlOnPlate(0);
                jefe::qt::clearFXStackOnPlate(0);
                QStringList missing;
                for (const char* menuName : {"Color/Brightness, Contrast, Saturation", "Fun/Fun",
                                             "Special/Convolution 3x3", "Comp/Chroma Key (Blue)"}) {
                    int idx = -1;
                    for (const auto& entry : jefe::qt::getAvailableFXMenu())
                        if (entry.second == menuName) idx = entry.first;
                    if (idx < 0) missing << menuName;
                    else jefe::qt::addFXToActivePlate(idx);
                }
                if (!missing.isEmpty()) {
                    printf("    fx-seed effects not loaded: %s\n", qPrintable(missing.join(", ")));
                    ++failures;
                }
                if (fxParamPanelWidget_) fxParamPanelWidget_->refresh();
                printf("UI-DENSITY dock.fxparams seeded with %d FX on plate 0\n",
                       int(jefe::qt::getFXStackMetaOnPlate(0).size()));
            }
            // shared: a second side dock split below this one; height: a short dock.
            struct Cfg { const char* area; Qt::DockWidgetArea qtArea; bool floating; int width; bool shared = false; int height = 0; };
            int minW = std::max({dock->minimumWidth(), dock->widget()->minimumWidth(),
                                 dock->widget()->minimumSizeHint().width()});
            if (name == "dock.luts" && minW > 300) {
                printf("    lut-longname dock minimum width %d > 300 (long name widened it)\n", minW);
                ++failures;
            }
            QList<Cfg> cfgs = {
                {"Bottom", Qt::BottomDockWidgetArea, false, 0},
                {"Left", Qt::LeftDockWidgetArea, false, minW},
                {"Left", Qt::LeftDockWidgetArea, false, minW * 3 / 2},
                {"Left", Qt::LeftDockWidgetArea, false, 120},
                {"Floating", Qt::NoDockWidgetArea, true, 0},
                {"LeftShared", Qt::LeftDockWidgetArea, false, minW, true},
                {"LeftShort", Qt::LeftDockWidgetArea, false, minW, true, 240},
            };
            QDockWidget* partner = dock == notesDock_ ? playlistDock_ : notesDock_;
            for (const Cfg& c : cfgs) {
                dock->setFloating(false);
                if (c.floating) {
                    dock->setFloating(true);
                    dock->resize(std::max(minW, 300), 400);
                } else {
                    addDockWidget(c.qtArea, dock);
                }
                dock->show();
                if (c.shared && partner) {
                    partner->setFloating(false);
                    addDockWidget(c.qtArea, partner);
                    splitDockWidget(dock, partner, Qt::Vertical);
                    partner->show();
                }
                dock->raise();
                settle();
                if (!c.floating && c.width > 0) {
                    resizeDocks({dock}, {c.width}, Qt::Horizontal);
                    settle();
                }
                if (c.height > 0) {
                    resizeDocks({dock}, {c.height}, Qt::Vertical);
                    settle();
                }
                if (name == "dock.luts") {
                    // Short dock: the content scrolls rather than overlapping, so the button row
                    // must never sit on top of the list (the checker's rules cover the rest).
                    auto* list = dock->widget()->findChild<QTreeWidget*>("lut.list");
                    auto* lutScroll = dock->widget()->findChild<QScrollArea*>("lut.scroll");
                    if (lutScroll && lutScroll->widget() && lutScroll->widget()->width() > lutScroll->viewport()->width()) {
                        printf("    lut-content wider than its viewport (%d > %d; horizontal scrollbar is off)\n",
                               lutScroll->widget()->width(), lutScroll->viewport()->width());
                        ++failures;
                    }
                    auto* applyBtn = dock->widget()->findChild<QWidget*>("lut.apply.button");
                    if (list && applyBtn && applyBtn->isVisible()) {
                        const QRect lr(list->mapTo(dock->widget(), QPoint(0, 0)), list->size());
                        const QRect br(applyBtn->mapTo(dock->widget(), QPoint(0, 0)), applyBtn->size());
                        if (lr.intersects(br)) {
                            printf("    lut-row overlaps list (list %d,%d %dx%d; button %d,%d %dx%d)\n",
                                   lr.x(), lr.y(), lr.width(), lr.height(), br.x(), br.y(), br.width(), br.height());
                            ++failures;
                        }
                    }
                }
                if (name == "dock.luts") {
                    auto* list = dock->widget()->findChild<QTreeWidget*>("lut.list");
                    if (!list || !list->isVisible()) {
                        printf("    lut-list %s\n", list ? "hidden" : "not found");
                        ++failures;
                    } else {
                        const int nameW = list->header()->sectionSize(0);
                        const int typeRight = list->header()->sectionViewportPosition(1) + list->header()->sectionSize(1);
                        if (nameW < 80 || list->header()->sectionViewportPosition(0) < 0 ||
                            typeRight > list->viewport()->width()) {
                            printf("    lut-list name width %d, type right edge %d of viewport %d (Name/Type must fit without scrolling)\n",
                                   nameW, typeRight, list->viewport()->width());
                            ++failures;
                        }
                    }
                }
                const int dockW = dock->width();
                // Shared and short docks also name their height (the variable under test).
                const QString hTag = c.shared ? QString(" h%1").arg(dock->height()) : QString();
                const QString label = QString("%1 %2 %3x%4 %5").arg(name, c.area)
                                          .arg(ws.width()).arg(ws.height()).arg(dockW) + hTag;
                record(name, label, dock->widget(),
                       QString("%1-%2-%3x%4-%5").arg(name, c.area).arg(ws.width()).arg(ws.height()).arg(dockW) + hTag,
                       dock);
                if (c.shared && c.height > 0 && dock->height() > c.height + 40)
                    printf("UI-DENSITY %s short-dock note: asked for %d px, got %d (the content's minimum height)\n",
                           qPrintable(name), c.height, dock->height());
                if (name == "dock.timeline") {
                    // Transport expectations: spins never overlap a visible sibling,
                    // and the tracks area keeps its 96 px floor in a dock >= 200 px tall.
                    QWidget* root = dock->widget();
                    for (const char* spinName : {"transport.frame.spin", "transport.in.spin", "transport.out.spin"}) {
                        auto* spin = root->findChild<QWidget*>(spinName);
                        if (!spin || !spin->isVisible()) {
                            printf("    transport-missing %s %s\n", spinName, spin ? "hidden" : "not found");
                            ++failures;
                            continue;
                        }
                        const QRect r(spin->mapTo(root, QPoint(0, 0)), spin->size());
                        for (auto* sib : root->findChildren<QWidget*>()) {
                            if (sib == spin || !sib->isVisible() || sib->isAncestorOf(spin) || spin->isAncestorOf(sib)) continue;
                            if (!qobject_cast<QLabel*>(sib) && !qobject_cast<QAbstractButton*>(sib) &&
                                !qobject_cast<QAbstractSpinBox*>(sib) && !qobject_cast<QComboBox*>(sib)) continue;
                            if (r.intersects(QRect(sib->mapTo(root, QPoint(0, 0)), sib->size()))) {
                                printf("    transport-overlap %s overlaps %s\n", spinName, qPrintable(sib->objectName()));
                                ++failures;
                            }
                        }
                    }
                    auto* tracks = root->findChild<QWidget*>("timeline.tracks");
                    if (tracks && dock->height() >= 200 && tracks->height() < 96) {
                        printf("    transport-tracks-height %d < 96\n", tracks->height());
                        ++failures;
                    }
                }
                if (c.shared && partner) partner->hide();
            }
            dock->setFloating(false);
            dock->hide();
            if (name == "dock.fxparams") {
                jefe::qt::setFXStackXmlOnPlate(0, fxStackBefore);
                if (fxPlateBefore >= 0) jefe::qt::setActivePlate(fxPlateBefore);
                if (fxParamPanelWidget_) fxParamPanelWidget_->refresh();
            }
        }
    }
    // Remote dock in its two sample states (--ui-preview): the host's lobby with
    // Admit/Deny rows and the joiner's waiting card, left-docked at its minimum.
    if (remoteDock_ && remoteDialog_) {
        for (auto* d : docks) d->hide();
        for (const bool knocking : {false, true}) {
            remoteDock_->setFloating(false);
            addDockWidget(Qt::LeftDockWidgetArea, remoteDock_);
            showRemoteUiPreview(knocking);
            remoteDialog_->refreshConnectionState();   // the preview's state hides the connect forms
            settle();
            const int minW = std::max(remoteDock_->minimumWidth(), remoteDock_->widget()->minimumSizeHint().width());
            resizeDocks({remoteDock_}, {minW}, Qt::Horizontal);
            settle();
            const QString state = knocking ? "knock" : "lobby";
            record("dock.remote", QString("dock.remote %1 Left %2").arg(state).arg(remoteDock_->width()),
                   remoteDock_->widget(), QString("dock.remote-%1-Left-%2").arg(state).arg(remoteDock_->width()),
                   remoteDock_);
            remoteDialog_->clearUiPreview();
            remoteDialog_->refreshConnectionState();
        }
        remoteDock_->hide();
    }
    for (auto* d : docks) d->setVisible(wasVisible.value(d));
    // Take the seed item back out and restore the card view.
    if (int(jefe::qt::getPlaylistItemNames().size()) == playlistBefore + 1)
        jefe::qt::removePlaylistItem(playlistBefore);
    if (compactCheck) compactCheck->setChecked(compactWas);
    if (playlistPanelWidget_) playlistPanelWidget_->refreshList();

    // Dialogs: default size, then minimumSizeHint().
    auto checkDialog = [&](const QString& name, QDialog* dlg) {
        dlg->show();
        settle();
        record(name, name + " default", dlg, "dlg-" + name + "-default");
        dlg->resize(dlg->minimumSizeHint());
        settle();
        record(name, name + " min", dlg, "dlg-" + name + "-min");
        dlg->close();
    };

    openLoadWindow();
    if (loadWindowDialog_) {
        loadWindowDialog_->close();
        checkDialog("dlg.load", loadWindowDialog_);

        // Long path, then a long estimates string, at minimumSizeHint: the strips
        // must neither crowd Browse nor widen/clip, and nothing may need a horizontal scroll.
        QDialog* ld = loadWindowDialog_;
        ld->show();
        settle();
        auto fail = [&](const QString& what) { printf("    load-fit %s\n", qPrintable(what)); ++failures; };
        // Default size: all four strips visible without scrolling.
        ld->resize(620, 720);
        settle();
        auto* scroll = ld->findChild<QScrollArea*>("dialog.loadwindow.scroll");
        if (!scroll || !scroll->isVisible()) fail("scroll area missing or hidden");
        else if (ld->height() < 720)   // the window manager clamped it to a short screen (e.g. 1.5x scale): scrolling is the design
            printf("UI-DENSITY load-fit SKIPPED no-scrollbar check (dialog got %d px of 720)\n", ld->height());
        else if (scroll->verticalScrollBar()->isVisible()) fail("vertical scrollbar visible at default 620x720");
        auto* fn = ld->findChild<QLineEdit*>("dialog.loadwindow.strip.0.filename");
        auto* br = ld->findChild<QWidget*>("dialog.loadwindow.strip.0.browse");
        if (!fn) fail("filename field missing");
        else fn->setText("/Volumes/" + QString(190, 'a') + "/x.0001.exr");
        for (auto* strip : ld->findChildren<TrackStrip_Qt*>())
            strip->setEstimatesText(QString("123456 frames \u00b7 \u2248" + QString(200, '9') + " GB \u00b7 ~99999.9s"));
        ld->resize(ld->minimumSizeHint());
        settle();
        record("dlg.load", "dlg.load longpath", ld, "dlg-dlg.load-longpath");
        if (!br || !br->isVisible()) fail("browse missing or hidden");
        else {
            if (br->width() < br->minimumSizeHint().width()) fail("browse narrower than its minimumSizeHint");
            if (fn && fn->isVisible() &&
                QRect(br->mapTo(ld, QPoint(0, 0)), br->size())
                    .intersects(QRect(fn->mapTo(ld, QPoint(0, 0)), fn->size())))
                fail("browse intersects filename");
        }
        if (fn && !fn->isVisible()) fail("filename hidden");
        if (scroll && scroll->isVisible()) {
            if (scroll->horizontalScrollBar()->isVisible()) fail("horizontal scrollbar visible at minimum size");
            const QRect vp(QPoint(0, 0), scroll->viewport()->size());
            for (int i = 0; i < 4; ++i) {
                auto* strip = ld->findChild<QWidget*>(QString("dialog.loadwindow.strip.%1").arg(i));
                if (!strip || !strip->isVisible()) { fail(QString("strip %1 missing or hidden").arg(i)); continue; }
                const QRect r(strip->mapTo(scroll->viewport(), QPoint(0, 0)), strip->size());
                if (r.left() < vp.left() || r.right() > vp.right())
                    fail(QString("strip %1 clipped horizontally (%2..%3 of %4)").arg(i).arg(r.left()).arg(r.right()).arg(vp.width()));
            }
        }
        ld->close();
    }
    {
        PreferencesWindow_Qt dlg(this);
        QListWidget* sidebar = dlg.findChild<QListWidget*>();
        const int rows = sidebar ? sidebar->count() : 1;
        for (int i = 0; i < rows; ++i) {
            QString title = "page" + QString::number(i);
            if (sidebar) { sidebar->setCurrentRow(i); title = sidebar->item(i)->text(); }
            checkDialog("dlg.prefs." + title, &dlg);
        }
    }
    {
        // Every quality page: the format combo swaps the stacked page under the form.
        RenderDialog_Qt dlg(this);
        auto* format = dlg.findChild<QComboBox*>("dialog.render.format.combo");
        if (!format) {
            printf("    render-format combo not found\n");
            ++failures;
            checkDialog("dlg.render", &dlg);
        } else {
            for (int i = 0; i < format->count(); ++i) {
                format->setCurrentIndex(i);
                checkDialog("dlg.render." + fileSafe(format->itemText(i)), &dlg);
            }
        }
    }
    {
        MinSpecsDialog_Qt dlg(this);
        checkDialog("dlg.minspecs", &dlg);
    }
    {
        QMessageBox* about = makeAboutBox();
        checkDialog("dlg.about", about);
        delete about;
    }
    {
        // Export Review Package, idle (no export runs; the gather callback is never called).
        ReviewPackageDialog_Qt dlg(
            [](const QString&, bool, jefe::qt::package::ExportInput&, QString*) { return false; },
            qint64(4) * 1024 * 1024 * 1024, this);
        checkDialog("dlg.package", &dlg);
    }

    if (failures == 0) printf("UI-DENSITY RESULT PASS\n");
    else printf("UI-DENSITY RESULT FAIL %d\n", failures);
    fflush(stdout);
    return failures == 0 ? 0 : 1;
}
