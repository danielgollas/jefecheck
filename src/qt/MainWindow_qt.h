// SPDX-License-Identifier: GPL-2.0-or-later
// JefeCheck's Qt shell window. Single QMainWindow with:
//   - Native menu bar (macOS pulls into system menu bar by default)
//   - Central GlViewport_Qt
//   - Plate Manager dock (bottom-left)
//   - Timeline + Transport dock (bottom-right, split alongside Plate Manager)
//   - FX Stack and LUT docks (right area, stacked into a tab group)
//
// Each dock is a standard QDockWidget — drag/float/redock comes free, and
// QMainWindow::saveState() persists the user's layout to QSettings.
#ifndef JEFECHECK_QT_MAIN_WINDOW_H
#define JEFECHECK_QT_MAIN_WINDOW_H

#include <QImage>
#include <QMainWindow>
#include <QStringList>

#include <memory>
#include <string>
#include <vector>

#include "ReviewPackage_qt.h"
#include "SequenceLoadBridge_qt.h"

class QDockWidget;
class QMessageBox;
class FXParamPanel_Qt;
class GlViewport_Qt;
class LUTPanel_Qt;
class NotesPanel_Qt;
class PlaylistPanel_Qt;
class RemoteDialog_Qt;
class PlateManager_Qt;
class QComboBox;
class QLabel;
class QMenu;
class TimelinePanel_Qt;
class QTimer;

namespace jefe::qt { class RenderBridge_Qt; }

class MainWindow_Qt : public QMainWindow {
    Q_OBJECT
public:
    // --ui-preview: open the Remote dock with the Cloud/admission layouts
    // populated by sample data, for design review without a live session.
    void showRemoteUiPreview(bool knocking = false);

    // --auto-cloud-host / --auto-cloud-join <code>: open the Remote dock and
    // click Host / Join for real, through the same slots a person's mouse
    // reaches. For screenshots and hands-off two-instance runs — deliberately
    // NOT a separate code path, or the picture would not be of the product.
    void autoCloudHost();
    void autoCloudJoin(const QString& code);
    /** The code the coordinator assigned, once hosting ("" until then). */
    QString cloudSessionCode() const;
    /**
     * The Remote panel widget, for --screenshot-remote. Grabbing it directly
     * beats grabbing the window: the dock is usually tabbed behind another,
     * so a full-window shot shows everything except the thing being reviewed.
     */
    QWidget* remotePanelWidget() const;
    /**
     * --auto-admit: press every visible Admit button. Finds them by object
     * name and click()s them, so this is the same event a mouse produces —
     * calling the decision API directly would prove the API works while
     * saying nothing about whether the button is wired to it.
     * Returns how many were pressed.
     */
    int autoAdmitPending();
    explicit MainWindow_Qt(QWidget* parent = nullptr);
    ~MainWindow_Qt() override;

    GlViewport_Qt* viewport() { return viewport_; }

    // Load `path` into plate `plateIdx` (0..3). Resolves a folder drop to
    // its first image, manages the viewport's GL context (texture uploads
    // happen on the calling thread), and refreshes the status bar.
    // Used by --open-file at startup and by drag-and-drop at runtime.
    void loadFileIntoPlate(int plateIdx, const QString& path);
    // Load a .jpl into the Playlist panel (File > Open Playlist, --open-playlist).
    void openPlaylistPath(const QString& path);

    /**
     * After media changes on a plate, pull that footage's notes out of their
     * sidecar into the renderer and tell the Notes dock to redraw. Call it from
     * every path that LOADS media, not from transform or colour edits.
     */
    void refreshNotesForLoadedMedia();

    /**
     * Copy the active plate's current frame to @a outPath with its notes
     * attached (JSON header + notes.* layer), without re-rendering. Makes the
     * viewport GL context current for the layer rasterisation. Fills @a message
     * with a one-line outcome either way.
     */
    bool stampActiveFrameNotes(const QString& outPath, QString* message);

    /** Counts from exportReviewSummary(). */
    struct ReviewSummaryStats {
        int media = 0;
        int rounds = 0;
        int notes = 0;
        int thumbs = 0;
        int thumbFail = 0;
        QImage firstThumbnail;    // PDF only: the first thumbnail rendered (for tests)
        QString tempDir;          // PDF only: the export's temporary directory, gone on return (for tests)
    };

    /**
     * Writes the review summary of every media in the session to @a outPath;
     * the extension picks the format (.pdf, .txt or .csv). Fills @a message
     * with a one-line outcome either way.
     */
    bool exportReviewSummary(const QString& outPath, ReviewSummaryStats* stats, QString* message);

    /** Headless end-to-end proof of the summary export (--summary-test <image>). */
    int runHeadlessSummaryTest(const QString& imagePath);

    /** Counts from exportReviewPackage() and openReviewPackage(). */
    struct PackageStats {
        int media = 0;
        bool mediaIncluded = false;
        qint64 bytes = 0;
        int resolved = 0;
        int missing = 0;
        QString extractDir;
        QStringList missingMedia;
        QStringList missingFx;
        QStringList notesProblems;
        QStringList lutsNotLoaded;
    };

    /** Collects what a package of the current session needs: the saved session,
        every media's frames, fingerprint (computed and saved if missing) and
        notes, and the non-bundled LUTs the session uses. */
    bool gatherPackageInput(const QString& outPath, bool includeMedia,
                            jefe::qt::package::ExportInput& input, QString* message);

    /** Total size of every frame file in the session (for "Include media"). */
    qint64 packageMediaBytes();

    /** Writes a review package synchronously (CLI and tests; the dialog steps it). */
    bool exportReviewPackage(const QString& outPath, bool includeMedia, PackageStats* stats, QString* message);

    /** Headless end-to-end proof of the review package (--package-test <image>). */
    int runHeadlessPackageTest(const QString& imagePath);

    /**
     * Opens a review package: extracts it, finds its media, merges its notes and
     * loads its session. @a interactive allows "Locate…" prompts for media it
     * cannot find; without it they count as missing.
     */
    bool openReviewPackage(const QString& packagePath, bool interactive, PackageStats* stats, QString* message);

    /** Headless proof that a lean package relinks moved media (--relink-test <image>). */
    int runHeadlessRelinkTest(const QString& imagePath);

    /** Headless proof of the export dialog (--package-dialog-test <image>). */
    int runHeadlessPackageDialogTest(const QString& imagePath);

    /** Timeline zoom, scroll, In/Out handles and Follow on a generated clip (--timeline-zoom-test). */
    int runHeadlessTimelineZoomTest();

    /** Headless density check of every dock and dialog (--ui-density-test [outDir]). */
    int runHeadlessUiDensityTest(const QString& outDir);

    /** The About box (parented, non-modal until exec'd); the caller deletes it. */
    QMessageBox* makeAboutBox();

    /** Overrides where openReviewPackage extracts packages; empty (the default)
        falls back to <AppDataLocation>/packages. Tests point this at a temp dir
        so a --config-dir run never touches the developer's real app data. */
    void setPackageCacheRoot(const QString& dir);

    void loadFileIntoPlate(int plateIdx, const QString& path, float scale);

    // Headless render smoke test (--render-test). Renders one frame of
    // plate 0 into `dir` as PNG with the viewport context current, and
    // returns the number of frames written. Used by main() to verify the
    // GL-readback → OIIO-save render path without a UI session.
    int runHeadlessRenderTest(const QString& dir);

    // Headless video-export test (--video-test). Renders the in/out range
    // to a temp PNG sequence, encodes an H.264 mp4 into `dir`, and returns
    // 1 on success. Verifies the full render → FFmpeg pipeline.
    int runHeadlessVideoTest(const QString& dir);

    // Headless FX-stack proof (--fx-test <image>). Loads `imagePath` into
    // plate 0, renders a baseline PNG, adds a visually-obvious shader FX
    // (Flip Horizontal) to the active plate's stack through the same bridge
    // call the UI uses, renders again, and compares the two PNGs.
    // Returns 0 if the images differ (FX applied — PASS), nonzero on FAIL
    // (identical output) or setup error. Prints a PASS/FAIL line with the
    // mean absolute pixel difference. Then runs runOldFXSessionCheck (exit 7 on fail).
    int runHeadlessFXTest(const QString& imagePath);

    // Loads a session saved before the bundled effects gained styles and slider ranges
    // (BCS, PCC, Convolution 3x3 with their old content hashes) and checks every effect
    // loads by menu name with its saved values. Prints FX-OLD-SESSION lines; leaves
    // plate 0's stack empty.
    bool runOldFXSessionCheck(const QString& outDir);

    // Headless FX panel layout test (--fx-panel-test <image> [shotDir]). Loads the
    // image into plate 0, adds BCS, Fun, Convolution 3x3 and Chroma Key (Blue), and
    // checks a standalone FXParamPanel_Qt: slider rows, knobs sharing a row, narrow
    // wrapping, label colours, the value-only refresh and the stack fingerprint.
    // With shotDir, also saves PNGs of the FX dock docked left (250/360 px), bottom and
    // floating (600 px). Prints FX-PANEL PASS|FAIL lines; 0 on pass, else 7.
    // Needs a real window (it shows the panel and the dock), so not headless CI.
    int runHeadlessFXPanelTest(const QString& imagePath, const QString& shotDir = QString());

    // Headless colour-correction render proof (--cc-test <image>). Loads the
    // image into plate 0, renders a baseline PNG, applies a strong exposure +
    // gamma correction (the super-shader path), renders again, and compares.
    // Returns 0 if the images differ (CC applied to render — PASS). Catches the
    // regression where renders dropped the super-shader (CC + LUT).
    int runHeadlessCCTest(const QString& imagePath);

    // Headless movie colour proof (--video-colour-test <dir>). Generates the
    // SMPTE-bars test clips into dir, loads each into plate 0, renders frame 3
    // and compares it with the bars' RGB truth on the bars' interiors: the
    // 10-bit ProRes clip at 16 bits, the 601/full, untagged and odd-sized
    // clips at 8 bits, plus the filmstrip thumbnail and 16-bit ramp precision.
    // Prints VIDEO-COLOUR-TEST PASS|FAIL; returns 0 on pass, 2 on fail.
    int runHeadlessVideoColourTest(const QString& dir);

    // Headless movie throughput (--video-perf-test <movie>). Loads the movie
    // into plate 0 at the default depth, times decode+upload until every frame
    // is resident (or loading stops at the memory limit), then plays 5 s and
    // reads the measured FPS. PASS when load >= 24 fps and playback is within
    // 2% of the target rate; returns 0 on pass, 2 on fail.
    int runHeadlessVideoPerfTest(const QString& movie);

    // Decode/upload benchmark (--upload-bench <dir>): see jefe::qt::runUploadBench.
    int runHeadlessUploadBench(const QString& dir);

    // Headless multiplate FX state-leak probe (--fx-multitest <image>). Loads
    // the image into plates 0 and 1, side-by-side (FRAMINGDOUBLE), grabs the
    // on-screen framebuffer, then adds an FX to plate 0 ONLY and grabs again.
    // Reports left/right half brightness so a sibling plate (plate 1, no FX)
    // going black after the FX-on-plate-0 add reveals GL state leaking out of
    // draw3DrectWithFX into the next plate's draw.
    int runHeadlessFXMultiTest(const QString& imagePath);

    // --plate-frame-test: loads a flat grey still into all four plates and checks the
    // orange active-plate frame appears in 2x2/2x1 layouts, never in 1x1, and never
    // in a rendered frame. Returns 0 on PASS, 2 on FAIL.
    int runHeadlessPlateFrameTest();

    // --platemanager-test [outDir]: puts the Plate Manager in the bottom dock area and
    // checks the wide-short plate card (height budget, two 24 px rows, locator
    // objectNames, active highlight without a stylesheet), then the modes, the
    // arrangement, the title bar (mini-map, buttons, drag) and mode menus, then the dock shapes
    // (side, floating, re-dock), the Timeline height and the remote sync. With
    // outDir it saves and checks a screenshot matrix there. Returns 0 on PASS, 2 on FAIL.
    // First-launch keyboard-preset bar above the viewport (no-op for test runs or a stored choice).
    void maybeShowShortcutsBanner(bool isTestRun);
    int runHeadlessPlateManagerTest(const QString& shotsDir = QString());

    // --shortcuts-focus-test [--real-keys]: proves keys fire only where they should. Text
    // fields, the playlist list and chat mode keep their keys; the viewport and a floated
    // Timeline's scrubber get Player keys. --real-keys adds one real keystroke through
    // System Events (needs Accessibility). Returns 0 on PASS, 2 on FAIL.
    int runHeadlessShortcutsFocusTest(bool realKeys = false);
    // --shortcuts-page-test [outDir]: drives Preferences -> Shortcuts in process (search,
    // capture, conflicts, reset dot, preset switch, import / export, reject). Saves page
    // grabs to outDir. Returns 0 on PASS, 2 on FAIL.
    int runHeadlessShortcutsPageTest(const QString& outDir);

    // Width a bottom/top Plate Manager row may fill: the window width, less the
    // Timeline's minimum width (and a gap) when the Timeline shares the strip
    // side by side.
    int plateRowBudget() const;
    // Runs after pumpNetwork() reports that remote state changed or was applied:
    // refreshes the Remote dialog, the Notes dock and the Plate Manager (a peer
    // can change the viewport layout).
    void onRemoteStateApplied();

    /** Demo harness: hide every dock so the viewport fills the window. */
    void hideControlsForDemo();
    /**
     * Demo harness: repaint the viewport synchronously. A scripted edit has no
     * mouse event or inbound packet to schedule a paint, and macOS does not
     * reliably service an async update() posted from a timer while the app is
     * otherwise idle.
     */
    void repaintViewportNow();

    /** Skip the "open Load Window at startup" preference for this launch.
     *  Call before the event loop starts; main() does when footage was named
     *  on the command line, so the modal doesn't cover files already loading. */
    void suppressStartupLoadWindow() { suppressStartupLoadWindow_ = true; }

protected:
    void closeEvent(QCloseEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private slots:
    void onFileDropped(const QString& path, float scale);
    void openLoadWindow();
    void onLoadWindowDropForwarded(int plateIdx, const QString& path);

private:
    void openPreferences(const QString& section = QString());
    class ShortcutsBanner_Qt* shortcutsBanner_ = nullptr;
    void buildMenuBar();
    void buildDocks();
    void restoreLayout();
    // Feeds plateRowBudget() to the Plate Manager, deferred a tick.
    // dockMoved: a dock moved, floated or showed/hid (re-widens the row); otherwise only a
    // changed column count for the window's budget does.
    void updatePlateRowBudget(bool dockMoved = false);
    bool budgetUpdatePending_ = false;
    bool budgetDockMoved_ = false;
    int budgetWindowW_ = -1;            // window width at the last budget update
    bool rowSqueezedByUser_ = false;    // the row's last resize reflow came from a separator drag
    // Pulls a docked Plate Manager's strip to the panel's extent (a row also to its full
    // width when the Timeline beside it can give it up), deferred a tick; retries a stale result.
    void pinPlateDock(bool restoreWidth = true);
    void pinPlateDockNow(int retries);   // retries < 0: height only
    // The Timeline panel's effective minimum width (explicit minimum vs layout hint).
    int timelineMinWidth() const;
    void saveLayout();

    // Session save/restore.
    void doSaveSession(bool forceDialog);
    void doOpenSession();
    void openSessionPath(const QString& path);   // GL-current load + bookkeeping
    void refreshAfterSessionLoad();               // cards/LUT/timeline/viewport
    void rebuildRecentSessionsMenu();
    // Playlist open + recent list.
    void doOpenPlaylist();
    void rebuildRecentPlaylistsMenu();
    void updateSessionTitle();
    void maybeRestoreSessionAtStartup();
    void toggleHideControls();
    bool controlsHidden_ = false;
    bool suppressStartupLoadWindow_ = false;   // set by main() when --open-file names footage
    QString currentSessionPath_;
    QString packageTitle_;   // the open review package's file name, when the session came from one
    QString packageCacheRoot_;   // override for where openReviewPackage extracts (tests)
    // Guards exportReviewSummary() against re-entry: its PDF path pumps the
    // event loop (excluding user input) for up to several seconds while
    // waiting for frames to decode, so a second click / auto-fired call
    // could otherwise start a second export -- interleaving two
    // save/restore sessions and GL renders -- while the first is mid-flight.
    bool summaryExportInProgress_ = false;
    QMenu*  recentMenu_ = nullptr;
    QMenu*  recentPlaylistMenu_ = nullptr;   // File → Recent Playlists
    // The Window menu: every panel's show/hide toggle with its F-key, Remote, Render,
    // Hide Controls, and on macOS the standard Minimize / Zoom / Bring All to Front.
    // Created empty in buildMenuBar(), populated in buildDocks().
    QMenu*  windowMenu_ = nullptr;
    QMenu*  plateModeMenu_ = nullptr;   // View > Plate Manager Shows
    bool    lastExitWasClean_ = true;

    void startAutoload();
    void autoloadStep();

    /** Renders one thumbnail per frame entry of @a doc into @a dir (through the
        plate pipeline, that round's notes burned in), then puts back what that
        changed: the plates' notes, the tracks (by reopening a session saved in
        @a dir, only if a playlist item was loaded), the in/out points, the
        playlist selection, Recent Sessions, the current frame and playback. */
    void renderSummaryThumbnails(const std::vector<jefe::qt::SessionMedia>& media,
                                 gfcReviewSummary::Doc& doc, const QString& dir,
                                 ReviewSummaryStats* stats);

    /** Copies @a imagePath into @a work/src and writes a one-round sidecar beside it.
        Returns the copy's path, or an empty string on failure. */
    QString makePackageFixture(const QString& imagePath, const QString& work);

    class LoadWindowDialog_Qt* loadWindowDialog_ = nullptr;
    RemoteDialog_Qt* remoteDialog_ = nullptr;

    GlViewport_Qt* viewport_ = nullptr;
    QDockWidget* plateDock_ = nullptr;
    QDockWidget* timelineDock_ = nullptr;
    QDockWidget* fxParamsDock_ = nullptr;
    QDockWidget* lutDock_ = nullptr;
    QDockWidget* playlistDock_ = nullptr;
    QDockWidget* remoteDock_ = nullptr;
    QDockWidget* notesDock_ = nullptr;
    PlateManager_Qt* plateManagerWidget_ = nullptr;
    TimelinePanel_Qt* timelinePanelWidget_ = nullptr;
    LUTPanel_Qt* lutPanelWidget_ = nullptr;
    FXParamPanel_Qt* fxParamPanelWidget_ = nullptr;
    PlaylistPanel_Qt* playlistPanelWidget_ = nullptr;
    NotesPanel_Qt* notesPanelWidget_ = nullptr;
    QLabel* layoutStatusLabel_ = nullptr;
    QLabel* trackStatusLabel_ = nullptr;
    QLabel* timecodeStatusLabel_ = nullptr;
    QLabel* loadedStatusLabel_ = nullptr;
    QLabel* startupStatusLabel_ = nullptr;
    QTimer* playbackTimer_ = nullptr;
    // The playback timer runs fast (for tight FPS pacing) but the timeline/
    // status read-back only needs ~60 Hz, so it's throttled to every Nth
    // tick. See the timer lambda in the constructor.
    int uiRefreshCounter_ = 0;

    // Incremental autoload state. The autoload walks LUT files first
    // (cheap, just glGenTextures), then FX files (expensive, GLSL
    // compile per .jfx). Each step processes one file and reposts via
    // QTimer::singleShot(0) so the event loop runs between compiles —
    // without that yield the AX system can't register the window for
    // tests until the load finishes (5-10 seconds), breaking the WDA
    // launch handshake.
    enum class AutoloadPhase { Idle, LUTs, FXs, Done };
    AutoloadPhase autoloadPhase_ = AutoloadPhase::Idle;
    std::vector<std::string> lutPaths_;
    std::vector<std::string> fxPaths_;
    int autoloadIdx_ = 0;

    std::unique_ptr<jefe::qt::RenderBridge_Qt> renderBridge_;
};

#endif
