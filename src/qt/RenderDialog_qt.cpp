// SPDX-License-Identifier: GPL-2.0-or-later
#include "RenderDialog_qt.h"
#include "qticons.h"
#include "GlViewport_qt.h"
#include "MainWindow_qt.h"
#include "SequenceLoadBridge_qt.h"
#include "VideoEncoder_qt.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QTimer>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>
#include "UiMetrics_qt.h"

#include <algorithm>
#include <type_traits>
#include <utility>

namespace {
// The dialog talks to the core through jefe::qt::RenderParams, the mirror
// struct in SequenceLoadBridge_qt.h.
}  // namespace

namespace {

// Format combo entries: index MUST match the gfcRenderFormats enum order
// (0=JPEG, 1=EXR, 2=TIFF, 3=TGA, 4=BMP, 5=PNG); the string is the extension.
struct FormatEntry {
    const char* label;
    const char* ext;
};

constexpr FormatEntry kFormats[] = {
    {"JPEG", "jpg"},
    {"OpenEXR", "exr"},
    {"TIFF", "tif"},
    {"Targa", "tga"},
    {"BMP", "bmp"},
    {"PNG", "png"},
};

// Video formats live at combo indices >= kFirstVideoFormat, after the
// still formats. They render a temp PNG sequence, then encode via FFmpeg.
constexpr int kFirstVideoFormat = 6;  // == std::size(kFormats)

struct VideoEntry {
    const char* label;
    VideoEncoder_Qt::Codec codec;
};
const VideoEntry kVideoFormats[] = {
    {"H.264 (MP4)",   VideoEncoder_Qt::Codec::H264},
    {"H.265 (MP4)",   VideoEncoder_Qt::Codec::H265},
    {"ProRes (MOV)",  VideoEncoder_Qt::Codec::ProRes},
};

bool isVideoFormat(int idx) { return idx >= kFirstVideoFormat; }
VideoEncoder_Qt::Codec codecForFormat(int idx) {
    const int v = idx - kFirstVideoFormat;
    if (v >= 0 && v < int(std::size(kVideoFormats))) return kVideoFormats[v].codec;
    return VideoEncoder_Qt::Codec::H264;
}

constexpr const char* kRenderDirSettingKey = "Render/lastDir";

// Shown when a video format is picked and no FFmpeg was found. There is no
// Preferences field for it: the encoder looks at JEFECHECK_FFMPEG, the
// Render/ffmpegPath setting, the copy bundled with the app, then PATH.
QString ffmpegMissingText() {
    return QStringLiteral("FFmpeg not found. Set JEFECHECK_FFMPEG to its path, or put ffmpeg on your PATH.");
}

// Wrap a success message as a clickable link (href is a sentinel; the
// dialog opens lastOutputDir_ on linkActivated).
QString folderLink(const QString& message) {
    // The link colour is the palette's (the theme's light accent, set in applyDarkTheme).
    return QString("%1. <a href=\"#open\" style=\"text-decoration:none;\">Show in folder</a>")
        .arg(message.toHtmlEscaped());
}

}  // namespace

RenderDialog_Qt::RenderDialog_Qt(QWidget* parent) : QDialog(parent) {
    setObjectName("dialog.render");
    setWindowTitle("Render");
    setModal(true);
    resize(560, 480);

    // Same form look as Preferences: left-aligned labels without colons, 12 px between
    // the label and field columns, and text fields that take the spare width.
    auto* form = new QFormLayout();
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setHorizontalSpacing(jefe::qt::ui::kGapGroup);
    form->setVerticalSpacing(jefe::qt::ui::kGap);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    // Quadrant — 4 plates available.
    quadrantCombo_ = new QComboBox(this);
    quadrantCombo_->setObjectName("dialog.render.quadrant.combo");
    quadrantCombo_->addItems({"Plate 1", "Plate 2", "Plate 3", "Plate 4"});
    quadrantCombo_->setAccessibleName("Plate");
    quadrantCombo_->setToolTip("The plate to render, with its color correction, LUT and FX");
    form->addRow("Plate", quadrantCombo_);

    // Format.
    formatCombo_ = new QComboBox(this);
    formatCombo_->setObjectName("dialog.render.format.combo");
    for (const auto& f : kFormats) {
        formatCombo_->addItem(f.label);
    }
    const bool ffmpegOk = VideoEncoder_Qt::available();
    for (const auto& v : kVideoFormats) {
        formatCombo_->addItem(ffmpegOk ? v.label
                                       : QString("%1 (FFmpeg not found)").arg(v.label));
    }
    formatCombo_->setAccessibleName("Format");
    formatCombo_->setToolTip("Still image sequence or video file");
    form->addRow("Format", formatCombo_);

    // Format-specific quality controls, one page per format index.
    qualityStack_ = new QStackedWidget(this);
    qualityStack_->setObjectName("dialog.render.quality.stack");

    // 0 — JPEG: quality + progressive + chroma subsampling.
    {
        auto* jpegPage = new QWidget(this);
        auto* l = new QHBoxLayout(jpegPage);
        jefe::qt::ui::applyRowMetrics(l, jefe::qt::ui::kGap);
        jpegQualitySpin_ = new QSpinBox(jpegPage);
        jpegQualitySpin_->setObjectName("dialog.render.jpegquality.spin");
        jpegQualitySpin_->setRange(0, 100);
        jpegQualitySpin_->setValue(95);
        jpegQualitySpin_->setAccessibleName("JPEG quality");
        jpegQualitySpin_->setToolTip("JPEG quality: 0 is smallest, 100 is best");
        jpegProgressiveCheck_ = new QCheckBox("Progressive", jpegPage);
        jpegProgressiveCheck_->setObjectName("dialog.render.jpegprogressive.check");
        jefe::qt::ui::useWidgetRect(jpegProgressiveCheck_);   // native checkbox layout rect is narrower than its paint
        jpegSubsamplingCombo_ = new QComboBox(jpegPage);
        jpegSubsamplingCombo_->setObjectName("dialog.render.jpegsubsampling.combo");
        jpegSubsamplingCombo_->addItems({"4:4:4", "4:2:2", "4:2:0"});  // 0/1/2
        jpegSubsamplingCombo_->setAccessibleName("Chroma subsampling");
        jpegSubsamplingCombo_->setToolTip("Chroma subsampling: 4:4:4 keeps full color detail");
        jpegProgressiveCheck_->setToolTip("Progressive: the image loads coarse-to-fine in viewers");
        l->addWidget(new QLabel("Quality", jpegPage));
        l->addWidget(jpegQualitySpin_);
        l->addWidget(new QLabel("Chroma", jpegPage));
        l->addWidget(jpegSubsamplingCombo_);
        l->addWidget(jpegProgressiveCheck_);
        l->addStretch(1);
        qualityStack_->insertWidget(0, jpegPage);
    }

    // 1 — EXR: depth + compression.
    {
        auto* exrRow = new QWidget(this);
        auto* l = new QHBoxLayout(exrRow);
        jefe::qt::ui::applyRowMetrics(l, jefe::qt::ui::kGap);
        exrDepthCombo_ = new QComboBox(exrRow);
        exrDepthCombo_->setObjectName("dialog.render.exrdepth.combo");
        exrDepthCombo_->addItems({"Half", "Float"});   // GFC_HALF=0, GFC_FLOAT=1
        exrCompCombo_ = new QComboBox(exrRow);
        exrCompCombo_->setObjectName("dialog.render.exrcomp.combo");
        // Index order must match kExrComp in gfcimagesaver.cpp.
        exrCompCombo_->addItems({"None", "RLE", "ZIPS", "ZIP", "PIZ",
                                 "PXR24", "B44", "B44A", "DWAA", "DWAB"});
        exrCompCombo_->setCurrentIndex(3);  // ZIP
        exrDepthCombo_->setAccessibleName("EXR depth");
        exrCompCombo_->setAccessibleName("EXR compression");
        l->addWidget(new QLabel("Depth", exrRow));
        l->addWidget(exrDepthCombo_);
        l->addWidget(new QLabel("Compression", exrRow));
        l->addWidget(exrCompCombo_);
        l->addStretch(1);
        qualityStack_->insertWidget(1, exrRow);
    }

    // 2 — TIFF: compression + bit depth.
    {
        auto* tiffPage = new QWidget(this);
        auto* l = new QHBoxLayout(tiffPage);
        jefe::qt::ui::applyRowMetrics(l, jefe::qt::ui::kGap);
        tiffCompCombo_ = new QComboBox(tiffPage);
        tiffCompCombo_->setObjectName("dialog.render.tiffcomp.combo");
        tiffCompCombo_->addItems({"LZW", "None", "ZIP"});  // 0/1/2
        tiffBitDepthCombo_ = new QComboBox(tiffPage);
        tiffBitDepthCombo_->setObjectName("dialog.render.tiffbitdepth.combo");
        tiffBitDepthCombo_->addItems({"8-bit", "16-bit"});
        tiffCompCombo_->setAccessibleName("TIFF compression");
        tiffBitDepthCombo_->setAccessibleName("TIFF depth");
        l->addWidget(new QLabel("Compression", tiffPage));
        l->addWidget(tiffCompCombo_);
        l->addWidget(new QLabel("Depth", tiffPage));
        l->addWidget(tiffBitDepthCombo_);
        l->addStretch(1);
        qualityStack_->insertWidget(2, tiffPage);
    }

    // 3 — TGA, 4 — BMP: no options.
    for (int page : {3, 4}) {
        auto* none = new QLabel("No options for this format", this);
        none->setProperty("tone", "hint");
        qualityStack_->insertWidget(page, none);
    }

    // 5 — PNG: zlib compression level + bit depth.
    {
        auto* pngPage = new QWidget(this);
        auto* l = new QHBoxLayout(pngPage);
        jefe::qt::ui::applyRowMetrics(l, jefe::qt::ui::kGap);
        pngLevelSpin_ = new QSpinBox(pngPage);
        pngLevelSpin_->setObjectName("dialog.render.pnglevel.spin");
        pngLevelSpin_->setRange(0, 9);
        pngLevelSpin_->setValue(6);
        pngBitDepthCombo_ = new QComboBox(pngPage);
        pngBitDepthCombo_->setObjectName("dialog.render.pngbitdepth.combo");
        pngBitDepthCombo_->addItems({"8-bit", "16-bit"});
        pngLevelSpin_->setAccessibleName("PNG compression level");
        pngLevelSpin_->setToolTip("PNG compression: 0 is fastest, 9 is smallest. The image is the same at every level.");
        pngBitDepthCombo_->setAccessibleName("PNG depth");
        l->addWidget(new QLabel("Compression", pngPage));
        l->addWidget(pngLevelSpin_);
        l->addWidget(new QLabel("Depth", pngPage));
        l->addWidget(pngBitDepthCombo_);
        l->addStretch(1);
        qualityStack_->insertWidget(5, pngPage);
    }

    // 6 — Video (shared by all video codecs): fps + quality. The format combo
    // picks the codec; updateQualityPage() maps every video format to this page.
    {
        // Two rows: frame rate and encoder preset, then rate control with the one
        // value field that applies (quality or bitrate; the other is hidden).
        auto* vpage = new QWidget(this);
        auto* rows = new QVBoxLayout(vpage);
        rows->setContentsMargins(0, 0, 0, 0);
        rows->setSpacing(jefe::qt::ui::kGap);
        auto* l = new QHBoxLayout();
        jefe::qt::ui::applyRowMetrics(l, jefe::qt::ui::kGap);
        auto* l2 = new QHBoxLayout();
        jefe::qt::ui::applyRowMetrics(l2, jefe::qt::ui::kGap);
        rows->addLayout(l);
        rows->addLayout(l2);
        videoFpsSpin_ = new QSpinBox(vpage);
        videoFpsSpin_->setObjectName("dialog.render.videofps.spin");
        videoFpsSpin_->setRange(1, 120);
        videoFpsSpin_->setValue(24);
        videoFpsSpin_->setSuffix(" fps");
        videoFpsSpin_->setAccessibleName("Frame rate");
        videoQualitySpin_ = new QSpinBox(vpage);
        videoQualitySpin_->setObjectName("dialog.render.videoquality.spin");
        videoQualitySpin_->setRange(0, 100);
        videoQualitySpin_->setValue(80);
        videoQualitySpin_->setAccessibleName("Video quality");
        videoQualitySpin_->setToolTip("Quality: 0 is smallest, 100 is best. The file size varies with the picture.");
        videoBitrateModeCombo_ = new QComboBox(vpage);
        videoBitrateModeCombo_->setObjectName("dialog.render.videobitratemode.combo");
        videoBitrateModeCombo_->addItems({"Quality", "Bitrate"});
        videoBitrateModeCombo_->setAccessibleName("Rate control");
        videoBitrateModeCombo_->setToolTip("Rate control: a constant quality, or a target bitrate for a predictable file size");
        videoBitrateSpin_ = new QSpinBox(vpage);
        videoBitrateSpin_->setObjectName("dialog.render.videobitrate.spin");
        videoBitrateSpin_->setRange(1, 500);
        videoBitrateSpin_->setValue(20);
        videoBitrateSpin_->setSuffix(" Mbps");
        videoBitrateSpin_->setEnabled(false);  // enabled only in Bitrate mode
        videoBitrateSpin_->setVisible(false);  // and shown only then
        videoBitrateSpin_->setAccessibleName("Video bitrate");
        videoBitrateSpin_->setToolTip("Bitrate: the target, in megabits per second");
        videoPresetCombo_ = new QComboBox(vpage);
        videoPresetCombo_->setObjectName("dialog.render.videopreset.combo");
        videoPresetCombo_->addItems({"ultrafast", "superfast", "veryfast",
                                     "faster", "medium", "slow", "slower",
                                     "veryslow", "placebo"});
        videoPresetCombo_->setCurrentIndex(4);  // medium
        videoPresetCombo_->setAccessibleName("Encoder preset");
        videoPresetCombo_->setToolTip("Preset: slower presets make smaller files at the same quality");
        // Quality spin vs bitrate spin enable by mode.
        connect(videoBitrateModeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) {
            const bool bitrate = (idx == 1);
            videoBitrateSpin_->setEnabled(bitrate);
            videoQualitySpin_->setEnabled(!bitrate);
            videoBitrateSpin_->setVisible(bitrate);
            videoQualitySpin_->setVisible(!bitrate);
        });
        auto* fpsLabel = new QLabel("Frame rate", vpage);
        auto* rateLabel = new QLabel("Rate", vpage);
        // The two row captions share a width so the fields after them line up.
        const int capW = std::max(fpsLabel->sizeHint().width(), rateLabel->sizeHint().width());
        fpsLabel->setMinimumWidth(capW);
        rateLabel->setMinimumWidth(capW);
        l->addWidget(fpsLabel);
        l->addWidget(videoFpsSpin_);
        l->addWidget(new QLabel("Preset", vpage));
        l->addWidget(videoPresetCombo_);
        l->addStretch(1);
        l2->addWidget(rateLabel);
        l2->addWidget(videoBitrateModeCombo_);
        l2->addWidget(videoQualitySpin_);
        l2->addWidget(videoBitrateSpin_);
        l2->addStretch(1);
        qualityStack_->insertWidget(6, vpage);
    }

    // Pages are transparent so the quality row matches the dialog background.
    qualityStack_->setAutoFillBackground(false);
    qualityStack_->setStyleSheet("QStackedWidget, QStackedWidget > QWidget { background: transparent; }");
    form->addRow("Options", qualityStack_);
    // The video page has two rows: keep the caption on the first row instead of
    // centred between them (fill the cell, text at the top, inset to a 24 px row's centre).
    if (auto* optionsLabel = qobject_cast<QLabel*>(form->labelForField(qualityStack_))) {
        optionsLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        optionsLabel->setContentsMargins(
            0, std::max(0, (jefe::qt::ui::kControlH - optionsLabel->fontMetrics().height()) / 2), 0, 0);
        optionsLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    }

    // Frame range — start + end + auto-fill from playback.
    startFrameSpin_ = new QSpinBox(this);
    startFrameSpin_->setObjectName("dialog.render.startframe.spin");
    startFrameSpin_->setRange(0, 999999);
    startFrameSpin_->setValue(1);

    endFrameSpin_ = new QSpinBox(this);
    endFrameSpin_->setObjectName("dialog.render.endframe.spin");
    endFrameSpin_->setRange(0, 999999);
    endFrameSpin_->setValue(1);

    startFrameSpin_->setAccessibleName("First frame");
    endFrameSpin_->setAccessibleName("Last frame");
    autoRangeBtn_ = new QPushButton("Use In/Out", this);
    autoRangeBtn_->setObjectName("dialog.render.autorange.button");
    jefe::qt::ui::useWidgetRect(autoRangeBtn_);
    autoRangeBtn_->setAccessibleName("Use In/Out");
    autoRangeBtn_->setToolTip(
        "Use In/Out: set the range to the timeline's In and Out points (I / O)");

    auto* rangeRow = new QHBoxLayout();
    rangeRow->setContentsMargins(0, 0, 0, 0);
    rangeRow->addWidget(startFrameSpin_);
    rangeRow->setSpacing(jefe::qt::ui::kGap);
    rangeRow->addWidget(new QLabel("to", this));
    rangeRow->addWidget(endFrameSpin_);
    rangeRow->addWidget(autoRangeBtn_);
    rangeRow->addStretch(1);
    form->addRow("Frames", rangeRow);

    // Padding.
    paddingSpin_ = new QSpinBox(this);
    paddingSpin_->setObjectName("dialog.render.padding.spin");
    paddingSpin_->setRange(0, 10);
    paddingSpin_->setValue(4);
    paddingSpin_->setAccessibleName("Frame number padding");
    paddingSpin_->setToolTip("Padding: digits in the frame number, so 4 writes 0001");
    form->addRow("Padding", paddingSpin_);

    // Resolution: a scale preset combo (relative to the source) + explicit W×H
    // spinners, which show the final output size and are what the render uses.
    resolutionCombo_ = new QComboBox(this);
    resolutionCombo_->setObjectName("dialog.render.resolution.combo");
    resolutionCombo_->addItems({"Source (100%)", "75%", "50%", "25%", "Custom"});
    widthSpin_ = new QSpinBox(this);
    widthSpin_->setObjectName("dialog.render.width.spin");
    widthSpin_->setRange(1, 16384);
    widthSpin_->setValue(1920);
    heightSpin_ = new QSpinBox(this);
    heightSpin_->setObjectName("dialog.render.height.spin");
    heightSpin_->setRange(1, 16384);
    heightSpin_->setValue(1080);
    resolutionCombo_->setAccessibleName("Resolution");
    resolutionCombo_->setToolTip("Resolution: a scale of the plate's source size, or Custom");
    widthSpin_->setAccessibleName("Output width");
    heightSpin_->setAccessibleName("Output height");
    widthSpin_->setToolTip("Width: output pixels. Editing it switches the preset to Custom.");
    heightSpin_->setToolTip("Height: output pixels. Editing it switches the preset to Custom.");
    auto* resRow = new QHBoxLayout();
    resRow->setContentsMargins(0, 0, 0, 0);
    resRow->setSpacing(jefe::qt::ui::kGap);
    resRow->addWidget(resolutionCombo_);
    resRow->addWidget(widthSpin_);
    resRow->addWidget(new QLabel("×", this));
    resRow->addWidget(heightSpin_);
    resRow->addStretch(1);
    form->addRow("Resolution", resRow);

    // Framing: optionally burn the active plate's aspect/crop letterbox bars
    // into the output (off by default → render the full frame).
    bakeCropBarsCheck_ = new QCheckBox("Burn in aspect and crop bars", this);
    bakeCropBarsCheck_->setObjectName("dialog.render.cropbars.check");
    bakeCropBarsCheck_->setToolTip(
        "Burn the plate's letterbox bars into the rendered frames. Off renders "
        "the full frame without bars.");
    form->addRow("Framing", bakeCropBarsCheck_);

    // Annotations: burn the plate's notes into the output (off by default, so a note
    // is never baked into a delivery by accident); found by findChild() in startRender().
    auto* burnInNotesCheck = new QCheckBox("Burn in notes", this);
    burnInNotesCheck->setObjectName("dialog.render.notes.check");
    burnInNotesCheck->setChecked(false);
    burnInNotesCheck->setToolTip(
        "Burn the plate's notes into the rendered frames. Off renders the "
        "frame without any markup.");
    form->addRow("Notes", burnInNotesCheck);

    // Output path + browse.
    pathEdit_ = new QLineEdit(this);
    pathEdit_->setObjectName("dialog.render.path.edit");
    pathEdit_->setPlaceholderText("Choose a folder");
    pathEdit_->setAccessibleName("Output folder");
    pathEdit_->setToolTip("Output folder: where the frames or the video file are written");
    QSettings s;
    pathEdit_->setText(s.value(kRenderDirSettingKey).toString());

    browseBtn_ = new QPushButton(jefe::qticons::folder(), "Browse…", this);
    jefe::qt::ui::useWidgetRect(browseBtn_);
    browseBtn_->setObjectName("dialog.render.browse.button");
    browseBtn_->setToolTip("Choose the output folder");
    browseBtn_->setAccessibleName("Choose output folder");

    auto* pathRow = new QHBoxLayout();
    pathRow->setContentsMargins(0, 0, 0, 0);
    pathRow->setSpacing(jefe::qt::ui::kGap);
    pathRow->addWidget(pathEdit_, /*stretch*/ 1);
    pathRow->addWidget(browseBtn_);
    form->addRow("Output folder", pathRow);

    // Prefix / postfix.
    prefixEdit_ = new QLineEdit(this);
    prefixEdit_->setObjectName("dialog.render.prefix.edit");
    prefixEdit_->setPlaceholderText("Optional");
    prefixEdit_->setAccessibleName("File name prefix");
    prefixEdit_->setToolTip("Prefix: text before the frame number. For video, the file name (default: render).");
    form->addRow("Prefix", prefixEdit_);

    postfixEdit_ = new QLineEdit(this);
    postfixEdit_->setObjectName("dialog.render.postfix.edit");
    postfixEdit_->setPlaceholderText("Optional");
    postfixEdit_->setAccessibleName("File name suffix");
    postfixEdit_->setToolTip("Suffix: text after the frame number, before the extension");
    form->addRow("Suffix", postfixEdit_);

    // Preview label: first / last filename on three lines; top-aligned so long
    // paths aren't clipped.
    previewLabel_ = new QLabel(this);
    previewLabel_->setObjectName("dialog.render.preview.label");
    previewLabel_->setProperty("tone", "hint");   // file names, secondary to the controls
    previewLabel_->setAccessibleName("Output file names");
    previewLabel_->setWordWrap(true);
    previewLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    previewLabel_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    previewLabel_->setMinimumHeight(72);
    previewLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::MinimumExpanding);
    form->addRow("Files", previewLabel_);

    // Progress bar — fills per frame during render and stays at 100% when
    // done so it's clear the render finished. Hidden until the first render.
    progressBar_ = new QProgressBar(this);
    progressBar_->setObjectName("dialog.render.progress.bar");
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    // A thin bar without text: the status line beside the buttons says what is
    // happening, and text over the orange chunk would be unreadable. The colour
    // follows the "state" property (theme: running orange, done green, stopped amber).
    progressBar_->setTextVisible(false);
    progressBar_->setProperty("thin", true);
    progressBar_->setAccessibleName("Render progress");
    progressBar_->setVisible(false);

    // Status (e.g. "Rendered N frames"). After a successful render the text
    // becomes a link that reveals the output folder (lastOutputDir_).
    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName("dialog.render.status.label");
    statusLabel_->setProperty("tone", "hint");
    statusLabel_->setOpenExternalLinks(false);
    statusLabel_->setTextInteractionFlags(Qt::LinksAccessibleByMouse |
                                          Qt::LinksAccessibleByKeyboard);
    statusLabel_->setAccessibleName("Render status");
    connect(statusLabel_, &QLabel::linkActivated, this, [this](const QString&) {
        if (!lastOutputDir_.isEmpty())
            QDesktopServices::openUrl(QUrl::fromLocalFile(lastOutputDir_));
    });

    // Render / Done buttons.
    renderBtn_ = new QPushButton("Render", this);
    renderBtn_->setObjectName("dialog.render.render.button");
    renderBtn_->setDefault(true);
    renderBtn_->setToolTip("Render: write the frame range. While rendering, this button cancels.");

    doneBtn_ = new QPushButton("Done", this);
    doneBtn_->setToolTip("Done: close the Render window. The output folder is remembered.");
    doneBtn_->setObjectName("dialog.render.done.button");

    for (QPushButton* b : {renderBtn_, doneBtn_}) jefe::qt::ui::useWidgetRect(b);   // centred with the status text
    auto* buttonRow = new QHBoxLayout();
    buttonRow->setSpacing(jefe::qt::ui::kGap);
    buttonRow->addWidget(statusLabel_, /*stretch*/ 1);
    buttonRow->addWidget(renderBtn_);
    buttonRow->addWidget(doneBtn_);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup);
    outer->setSpacing(jefe::qt::ui::kGap);
    outer->addLayout(form);
    outer->addWidget(progressBar_);
    outer->addLayout(buttonRow);

    // Wire signals. Any field change rebuilds the preview and
    // re-evaluates render-button enable state.
    auto onChange = [this]() { onAnyFieldChanged(); };
    connect(formatCombo_,    QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this, onChange](int) { updateQualityPage(); onChange(); });
    connect(startFrameSpin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [onChange](int) { onChange(); });
    connect(endFrameSpin_,   QOverload<int>::of(&QSpinBox::valueChanged),
            this, [onChange](int) { onChange(); });
    connect(paddingSpin_,    QOverload<int>::of(&QSpinBox::valueChanged),
            this, [onChange](int) { onChange(); });
    connect(pathEdit_,       &QLineEdit::textChanged,
            this, [onChange](const QString&) { onChange(); });
    connect(prefixEdit_,     &QLineEdit::textChanged,
            this, [onChange](const QString&) { onChange(); });
    connect(postfixEdit_,    &QLineEdit::textChanged,
            this, [onChange](const QString&) { onChange(); });
    connect(quadrantCombo_,  QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this, onChange](int) {
        refreshSourceSize();
        applyResolutionPreset();
        onChange();
    });

    // Resolution: preset combo recomputes W×H; editing W/H flips to Custom.
    connect(resolutionCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this, onChange](int) { applyResolutionPreset(); onChange(); });
    auto onSizeEdited = [this, onChange]() {
        QSignalBlocker b(resolutionCombo_);
        resolutionCombo_->setCurrentIndex(4);   // Custom
        onChange();
    };
    connect(widthSpin_,  QOverload<int>::of(&QSpinBox::valueChanged),
            this, [onSizeEdited](int) { onSizeEdited(); });
    connect(heightSpin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [onSizeEdited](int) { onSizeEdited(); });

    connect(browseBtn_,    &QPushButton::clicked,
            this, &RenderDialog_Qt::browseForOutputDir);
    connect(autoRangeBtn_, &QPushButton::clicked,
            this, &RenderDialog_Qt::onAutoRangeClicked);
    connect(renderBtn_,    &QPushButton::clicked,
            this, &RenderDialog_Qt::onRenderClicked);
    connect(doneBtn_,      &QPushButton::clicked,
            this, &QDialog::accept);

    // Default range from the playback in/out points; seed the resolution from
    // the active plate's source size (combo defaults to Source).
    onAutoRangeClicked();
    refreshSourceSize();
    applyResolutionPreset();
    updateQualityPage();
    rebuildPreview();
}

void RenderDialog_Qt::refreshSourceSize() {
    int w = 0, h = 0;
    jefe::qt::getRenderSourceSize(quadrantCombo_->currentIndex(), w, h);
    sourceW_ = w;
    sourceH_ = h;
}

void RenderDialog_Qt::applyResolutionPreset() {
    const int idx = resolutionCombo_->currentIndex();
    if (idx >= 4) return;                 // Custom — leave the spinners alone
    if (sourceW_ <= 0 || sourceH_ <= 0) return;  // no footage loaded yet
    double frac = 1.0;
    if (idx == 1) frac = 0.75;
    else if (idx == 2) frac = 0.50;
    else if (idx == 3) frac = 0.25;
    const int w = qMax(1, int(sourceW_ * frac + 0.5));
    const int h = qMax(1, int(sourceH_ * frac + 0.5));
    QSignalBlocker bw(widthSpin_), bh(heightSpin_);
    widthSpin_->setValue(w);
    heightSpin_->setValue(h);
}

void RenderDialog_Qt::updateQualityPage() {
    const int idx = formatCombo_->currentIndex();
    // All video formats share the single video page (index 6).
    const int page = isVideoFormat(idx) ? 6 : idx;
    if (page >= 0 && page < qualityStack_->count()) {
        qualityStack_->setCurrentIndex(page);
    }
}

void RenderDialog_Qt::browseForOutputDir() {
    const QString seed = pathEdit_->text().isEmpty()
        ? QDir::homePath()
        : pathEdit_->text();
    const QString chosen = QFileDialog::getExistingDirectory(
        this, "Select output directory", seed);
    if (!chosen.isEmpty()) {
        pathEdit_->setText(chosen);
        QSettings s;
        s.setValue(kRenderDirSettingKey, chosen);
    }
}

void RenderDialog_Qt::onAutoRangeClicked() {
    const int from = jefe::qt::getFromFrame();
    const int to   = jefe::qt::getToFrame();
    if (from > 0 || to > 0) {
        startFrameSpin_->setValue(from);
        endFrameSpin_->setValue(to);
    }
    rebuildPreview();
}

void RenderDialog_Qt::onAnyFieldChanged() {
    rebuildPreview();
    renderBtn_->setEnabled(inputsValid());
}

bool RenderDialog_Qt::inputsValid() const {
    if (pathEdit_->text().trimmed().isEmpty()) return false;
    if (startFrameSpin_->value() > endFrameSpin_->value()) return false;
    return true;
}

void RenderDialog_Qt::rebuildPreview() {
    jefe::qt::RenderParams p;
    p.quadrant     = quadrantCombo_->currentIndex();
    p.format       = formatCombo_->currentIndex();
    p.formatString = (p.format >= 0 && p.format < int(std::size(kFormats)))
        ? kFormats[p.format].ext : "";
    p.from    = startFrameSpin_->value();
    p.to      = endFrameSpin_->value();
    p.padding = paddingSpin_->value();
    p.scale   = 1.0f;
    p.path    = pathEdit_->text().toStdString();
    p.prefix  = prefixEdit_->text().toStdString();
    p.postfix = postfixEdit_->text().toStdString();

    if (!inputsValid()) {
        previewLabel_->setText(pathEdit_->text().trimmed().isEmpty()
            ? QStringLiteral("Choose an output folder to see the file names.")
            : QStringLiteral("The first frame is after the last frame."));
        renderBtn_->setEnabled(false);
        return;
    }

    const int fmt = formatCombo_->currentIndex();
    if (isVideoFormat(fmt)) {
        // Video: a single output file in the chosen dir. Prefix names it;
        // fall back to "render" if none given.
        const auto codec = codecForFormat(fmt);
        QString base = prefixEdit_->text().trimmed();
        if (base.isEmpty()) base = "render";
        const QString out = QDir(pathEdit_->text()).filePath(
            base + "." + VideoEncoder_Qt::containerExt(codec));
        const int frames = endFrameSpin_->value() - startFrameSpin_->value() + 1;
        QString text = QString("%1\n%2, %3 frames at %4 fps")
            .arg(out)
            .arg(VideoEncoder_Qt::codecLabel(codec))
            .arg(frames)
            .arg(videoFpsSpin_ ? videoFpsSpin_->value() : 24);
        if (!VideoEncoder_Qt::available())
            text += "\n" + ffmpegMissingText();
        previewLabel_->setText(text);
        renderBtn_->setEnabled(VideoEncoder_Qt::available());
        return;
    }

    // Render first + last filenames.
    auto firstName = QString::fromStdString(jefe::qt::previewRenderFilename(p));
    p.from = p.to;
    p.to   = p.to;
    auto firstP = p;  // copy for last preview
    firstP.from = endFrameSpin_->value();
    auto lastName = QString::fromStdString(jefe::qt::previewRenderFilename(firstP));
    previewLabel_->setText(
        QString("%1\n…\n%2").arg(firstName).arg(lastName));
    renderBtn_->setEnabled(true);
}

namespace {
// Progress colour by state (theme rules QProgressBar[state=...]): "" = running.
void setBarState(QProgressBar* bar, const char* state) {
    bar->setProperty("state", QString::fromLatin1(state));
    bar->style()->unpolish(bar);
    bar->style()->polish(bar);
}
}  // namespace

void RenderDialog_Qt::onRenderClicked() {
    // The Render button doubles as Cancel while a render is running.
    if (rendering_) {
        cancelRequested_ = true;
        if (videoEncoder_ && videoEncoder_->isRunning())
            videoEncoder_->cancel();         // interrupt the ffmpeg pass
        renderBtn_->setEnabled(false);       // until the current step ends
        return;
    }
    startRender();
}

void RenderDialog_Qt::startRender() {
    if (!inputsValid()) return;

    const int fmt = formatCombo_->currentIndex();
    renderIsVideo_  = isVideoFormat(fmt);
    videoFormatIdx_ = fmt;
    videoTmpDir_.clear();
    videoOutFile_.clear();

    if (renderIsVideo_ && !VideoEncoder_Qt::available()) {
        statusLabel_->setText(ffmpegMissingText());
        return;
    }

    renderParams_ = jefe::qt::RenderParams{};
    renderParams_.quadrant     = quadrantCombo_->currentIndex();
    renderParams_.scale   = 1.0f;
    renderParams_.outWidth  = widthSpin_->value();
    renderParams_.outHeight = heightSpin_->value();
    renderParams_.bakeCropBars = bakeCropBarsCheck_->isChecked();
    if (const auto* notesCheck =
            findChild<QCheckBox*>("dialog.render.notes.check")) {
        renderParams_.burnInNotes = notesCheck->isChecked();
    }
    renderParams_.jpegQuality     = jpegQualitySpin_->value();
    renderParams_.jpegProgressive = jpegProgressiveCheck_->isChecked();
    renderParams_.jpegSubsampling = jpegSubsamplingCombo_->currentIndex();
    renderParams_.pngQuality      = pngLevelSpin_->value();
    renderParams_.tiffCompression = tiffCompCombo_->currentIndex();
    renderParams_.exrCompression  = exrCompCombo_->currentIndex();
    renderParams_.exrFormat       = exrDepthCombo_->currentIndex();
    // 16-bit only applies to PNG/TIFF (combo index 1 = 16-bit).
    if (fmt == 5)      renderParams_.bitsPerChannel = pngBitDepthCombo_->currentIndex() ? 16 : 8;
    else if (fmt == 2) renderParams_.bitsPerChannel = tiffBitDepthCombo_->currentIndex() ? 16 : 8;
    else               renderParams_.bitsPerChannel = 8;

    if (renderIsVideo_) {
        // Render a PNG sequence into a temp dir, then encode it. f_%04d.png.
        const auto codec = codecForFormat(fmt);
        QString base = prefixEdit_->text().trimmed();
        if (base.isEmpty()) base = "render";
        videoOutFile_ = QDir(pathEdit_->text())
            .filePath(base + "." + VideoEncoder_Qt::containerExt(codec));
        videoTmpDir_ = QDir(QDir::tempPath())
            .filePath(QString("jefecheck_vid_%1").arg(quintptr(this)));
        QDir().mkpath(videoTmpDir_);
        renderParams_.format       = 5;     // PNG
        renderParams_.formatString = "png";
        renderParams_.padding      = 4;
        renderParams_.prefix       = "f_";
        renderParams_.postfix      = "";
        renderParams_.path         = videoTmpDir_.toStdString();
    } else {
        renderParams_.format       = fmt;
        renderParams_.formatString =
            (fmt >= 0 && fmt < int(std::size(kFormats))) ? kFormats[fmt].ext : "";
        renderParams_.padding = paddingSpin_->value();
        renderParams_.path    = pathEdit_->text().toStdString();
        renderParams_.prefix  = prefixEdit_->text().toStdString();
        renderParams_.postfix = postfixEdit_->text().toStdString();
    }

    // Resolve the viewport once (walk parentWidget(), NOT window(): this is a
    // modal QDialog so window() returns the dialog itself, not the MainWindow).
    renderVp_ = nullptr;
    for (QWidget* w = parentWidget(); w; w = w->parentWidget()) {
        if (auto* mw = qobject_cast<MainWindow_Qt*>(w)) {
            renderVp_ = mw->viewport();
            break;
        }
    }

    renderCur_   = startFrameSpin_->value();
    renderTo_    = endFrameSpin_->value();
    renderDone_  = 0;
    renderTotal_ = renderTo_ - renderCur_ + 1;
    cancelRequested_ = false;
    rendering_   = true;

    progressBar_->setVisible(true);
    setBarState(progressBar_, "");
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    progressBar_->setFormat(QString("Rendering… 0/%1").arg(renderTotal_));
    statusLabel_->setText(QString("Rendering frame 1 of %1…").arg(renderTotal_));
    renderBtn_->setText("Cancel");
    doneBtn_->setEnabled(false);
    // Lock the inputs while rendering so the snapshot in renderParams_ stays
    // consistent with what the progress reflects.
    for (QWidget* w : {(QWidget*)quadrantCombo_, (QWidget*)formatCombo_,
                       (QWidget*)startFrameSpin_, (QWidget*)endFrameSpin_,
                       (QWidget*)pathEdit_, (QWidget*)browseBtn_}) {
        if (w) w->setEnabled(false);
    }

    // Kick the first frame on the event loop so the UI paints first.
    QTimer::singleShot(0, this, &RenderDialog_Qt::renderStep);
}

void RenderDialog_Qt::renderStep() {
    if (cancelRequested_) {
        finishRender(true);
        return;
    }
    if (renderCur_ > renderTo_) {
        // Stills done. For video, hand off to the ffmpeg encode pass.
        if (renderIsVideo_) startEncode();
        else                finishRender(false);
        return;
    }

    // Render exactly one frame. renderPlate drives gfcPlate::draw() directly,
    // which issues GL calls needing the viewport context current.
    jefe::qt::RenderParams p = renderParams_;
    p.from = renderCur_;
    p.to   = renderCur_;
    if (renderVp_) renderVp_->makeCurrent();
    const int n = jefe::qt::triggerSyncRender(p);
    if (renderVp_) renderVp_->doneCurrent();

    renderDone_ += n;
    ++renderCur_;

    // Video renders frames as the first half of the job; show ~0–50% so the
    // encode pass can fill the rest.
    const double frac = (renderTotal_ > 0) ? double(renderDone_) / renderTotal_ : 0.0;
    const int pct = int((renderIsVideo_ ? frac * 50.0 : frac * 100.0) + 0.5);
    progressBar_->setValue(pct);
    progressBar_->setFormat(
        QString("Rendering frames… %1/%2").arg(renderDone_).arg(renderTotal_));
    statusLabel_->setText(
        QString("Rendering frame %1 of %2…").arg(renderDone_).arg(renderTotal_));

    // Schedule the next frame; the event loop runs in between so the dialog
    // stays responsive and a Cancel click is processed.
    QTimer::singleShot(0, this, &RenderDialog_Qt::renderStep);
}

void RenderDialog_Qt::startEncode() {
    progressBar_->setValue(50);
    progressBar_->setFormat("Encoding video… 0%");
    statusLabel_->setText("Encoding video…");

    videoEncoder_ = new VideoEncoder_Qt(this);
    connect(videoEncoder_, &VideoEncoder_Qt::progress, this,
            [this](int done, int totalFrames) {
        const double frac = (totalFrames > 0) ? double(done) / totalFrames : 0.0;
        progressBar_->setValue(50 + int(frac * 50.0 + 0.5));   // 50–100%
        progressBar_->setFormat(
            QString("Encoding video… %1/%2").arg(done).arg(totalFrames));
        statusLabel_->setText(
            QString("Encoding frame %1 of %2…").arg(done).arg(totalFrames));
    });
    connect(videoEncoder_, &VideoEncoder_Qt::finished, this,
            [this](bool ok, const QString& msg) {
        cleanupVideoTemp();
        const QString out = QFileInfo(videoOutFile_).fileName();
        if (cancelRequested_ || (!ok && msg == "Encoding cancelled.")) {
            setBarState(progressBar_, "stopped");
            progressBar_->setFormat("Cancelled");
            statusLabel_->setText("Render cancelled.");
        } else if (!ok) {
            setBarState(progressBar_, "stopped");
            progressBar_->setFormat("Encode failed");
            statusLabel_->setText(msg);
        } else {
            setBarState(progressBar_, "done");
            progressBar_->setValue(100);
            progressBar_->setFormat(QString("Done: %1").arg(out));
            lastOutputDir_ = QFileInfo(videoOutFile_).absolutePath();
            statusLabel_->setText(folderLink(QString("Wrote %1").arg(out)));
        }
        if (videoEncoder_) { videoEncoder_->deleteLater(); videoEncoder_ = nullptr; }
        rendering_ = false;
        renderVp_ = nullptr;
        renderBtn_->setText("Render");
        renderBtn_->setEnabled(inputsValid());
        doneBtn_->setEnabled(true);
        for (QWidget* w : {(QWidget*)quadrantCombo_, (QWidget*)formatCombo_,
                           (QWidget*)startFrameSpin_, (QWidget*)endFrameSpin_,
                           (QWidget*)pathEdit_, (QWidget*)browseBtn_}) {
            if (w) w->setEnabled(true);
        }
    });

    VideoEncoder_Qt::Params ep;
    ep.framePattern = videoTmpDir_ + "/f_%04d.png";
    ep.startNumber  = renderCur_ - renderTotal_;   // = original from frame
    ep.frameCount   = renderTotal_;
    ep.fps          = videoFpsSpin_->value();
    ep.codec        = codecForFormat(videoFormatIdx_);
    ep.quality      = videoQualitySpin_->value();
    ep.bitrateKbps  = (videoBitrateModeCombo_->currentIndex() == 1)
                          ? videoBitrateSpin_->value() * 1000 : 0;
    ep.preset       = videoPresetCombo_->currentIndex();
    ep.outFile      = videoOutFile_;
    videoEncoder_->start(ep);
}

void RenderDialog_Qt::cleanupVideoTemp() {
    if (!videoTmpDir_.isEmpty()) {
        QDir(videoTmpDir_).removeRecursively();
        videoTmpDir_.clear();
    }
}

void RenderDialog_Qt::finishRender(bool cancelled) {
    rendering_ = false;
    renderVp_ = nullptr;
    if (renderIsVideo_) cleanupVideoTemp();
    renderBtn_->setText("Render");
    renderBtn_->setEnabled(inputsValid());
    doneBtn_->setEnabled(true);
    for (QWidget* w : {(QWidget*)quadrantCombo_, (QWidget*)formatCombo_,
                       (QWidget*)startFrameSpin_, (QWidget*)endFrameSpin_,
                       (QWidget*)pathEdit_, (QWidget*)browseBtn_}) {
        if (w) w->setEnabled(true);
    }

    if (cancelled) {
        setBarState(progressBar_, "stopped");
        progressBar_->setFormat(
            QString("Cancelled: %1 of %2 frames").arg(renderDone_).arg(renderTotal_));
        statusLabel_->setText(
            QString("Cancelled after %1 of %2 frames.").arg(renderDone_).arg(renderTotal_));
    } else {
        setBarState(progressBar_, "done");
        progressBar_->setValue(100);
        progressBar_->setFormat(QString("Done: %1 frames").arg(renderDone_));
        lastOutputDir_ = pathEdit_->text();
        statusLabel_->setText(
            folderLink(renderDone_ == 1 ? QStringLiteral("Rendered 1 frame")
                                        : QString("Rendered %1 frames").arg(renderDone_)));
    }
}
