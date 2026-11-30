// SPDX-License-Identifier: GPL-2.0-or-later
#include "ReviewPackageDialog_qt.h"

#include <QCheckBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

#include "UiMetrics_qt.h"
#include "qticons.h"

namespace {
// Muted secondary text (6.5:1 on the dialog) and the error red the Load
// Sequence Manager and Remote dock use (#e0836c, 5.9:1).
constexpr const char* kMutedStyle = "color: #a0a0a0;";
constexpr const char* kErrorStyle = "color: #e0836c;";

/** @a path with ".jcreview" appended unless it already ends in it (any case). */
QString withPackageSuffix(const QString& path) {
    return QFileInfo(path).suffix().compare(QLatin1String("jcreview"), Qt::CaseInsensitive) == 0
               ? path
               : path + QStringLiteral(".jcreview");
}
}  // namespace

ReviewPackageDialog_Qt::ReviewPackageDialog_Qt(Gather gather, qint64 mediaBytes, QWidget* parent)
    : QDialog(parent), gather_(std::move(gather)), mediaBytes_(mediaBytes) {
    setWindowTitle(tr("Export Review Package"));
    setObjectName("dialog.package");

    pathEdit_ = new QLineEdit(this);
    pathEdit_->setObjectName("dialog.package.path.edit");
    pathEdit_->setPlaceholderText(tr("Package file (.jcreview)"));
    pathEdit_->setAccessibleName(tr("Package file"));
    pathEdit_->setMinimumWidth(320);
    browseButton_ = new QPushButton(jefe::qticons::folder(), tr("Browse…"), this);
    browseButton_->setObjectName("dialog.package.browse.button");
    browseButton_->setToolTip(tr("Choose where to save the package"));
    jefe::qt::ui::useWidgetRect(browseButton_);
    auto* pathRow = new QHBoxLayout;
    jefe::qt::ui::applyRowMetrics(pathRow, jefe::qt::ui::kGapTight);
    pathRow->addWidget(pathEdit_, 1);
    pathRow->addWidget(browseButton_);

    includeMediaCheck_ = new QCheckBox(tr("Include media"), this);
    includeMediaCheck_->setObjectName("dialog.package.includemedia.check");
    includeMediaCheck_->setChecked(true);
    includeMediaCheck_->setToolTip(tr("Copy the footage into the package so it opens anywhere. "
                                      "Untick when everyone reads the footage from shared storage: the package then "
                                      "looks for it at its original path, then by file name under "
                                      "Preferences → Search Paths."));
    jefe::qt::ui::useWidgetRect(includeMediaCheck_);
    sizeLabel_ = new QLabel(this);
    sizeLabel_->setObjectName("dialog.package.size.label");
    sizeLabel_->setStyleSheet(kMutedStyle);
    sizeLabel_->setMinimumHeight(jefe::qt::ui::kControlH);
    auto* mediaRow = new QHBoxLayout;
    jefe::qt::ui::applyRowMetrics(mediaRow);
    mediaRow->addWidget(includeMediaCheck_);
    mediaRow->addWidget(sizeLabel_, 1);

    progress_ = new QProgressBar(this);
    progress_->setObjectName("dialog.package.progress");
    progress_->setRange(0, 100);
    progress_->setValue(0);
    progress_->setTextVisible(false);   // no "0%" before anything runs
    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName("dialog.package.status.label");
    statusLabel_->setWordWrap(true);
    statusLabel_->setStyleSheet(kMutedStyle);
    statusLabel_->setText(tr("Bundles the session, its notes and custom LUTs into one file."));

    exportButton_ = new QPushButton(tr("Export"), this);
    exportButton_->setObjectName("dialog.package.export.button");
    exportButton_->setDefault(true);
    cancelButton_ = new QPushButton(tr("Cancel"), this);
    cancelButton_->setObjectName("dialog.package.cancel.button");
    jefe::qt::ui::useWidgetRect(exportButton_);
    jefe::qt::ui::useWidgetRect(cancelButton_);
    auto* buttons = new QHBoxLayout;
    jefe::qt::ui::applyRowMetrics(buttons);
    buttons->addStretch(1);
    buttons->addWidget(cancelButton_);
    buttons->addWidget(exportButton_);

    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(jefe::qt::ui::kGap);
    form->setVerticalSpacing(jefe::qt::ui::kGap);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->addRow(tr("Save to"), pathRow);
    form->addRow(QString(), mediaRow);   // the check box names itself
    auto* layout = new QVBoxLayout(this);
    jefe::qt::ui::applyGroupMetrics(layout);
    layout->addLayout(form);
    layout->addWidget(progress_);
    layout->addWidget(statusLabel_);
    layout->addSpacing(jefe::qt::ui::kGapGroup - jefe::qt::ui::kGap);
    layout->addLayout(buttons);

    connect(browseButton_, &QPushButton::clicked, this, [this]() {
        QString out = QFileDialog::getSaveFileName(this, tr("Export Review Package"), pathEdit_->text(),
                                                   tr("JefeCheck Review Package (*.jcreview)"));
        if (out.isEmpty()) return;
        pathEdit_->setText(withPackageSuffix(out));
    });
    connect(includeMediaCheck_, &QCheckBox::toggled, this, [this]() { updateSizeLabel(); });
    connect(exportButton_, &QPushButton::clicked, this, [this]() { startExport(); });
    connect(cancelButton_, &QPushButton::clicked, this, [this]() {
        if (running_) cancelExport();
        else reject();
    });
    updateSizeLabel();
}

ReviewPackageDialog_Qt::~ReviewPackageDialog_Qt() {
    if (running_) exporter_.cancel();
}

void ReviewPackageDialog_Qt::setOutputPath(const QString& path) { pathEdit_->setText(path); }

void ReviewPackageDialog_Qt::setIncludeMedia(bool on) { includeMediaCheck_->setChecked(on); }

QString ReviewPackageDialog_Qt::formatBytes(qint64 bytes) {
    static const char* const units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = double(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        ++unit;
    }
    // Rounding to one decimal can carry the value up to 1024 (1048525 bytes is
    // "1024.0 KB"); bump the unit once more so the shown value is accurate.
    if (unit > 0 && unit < 4 && std::round(value * 10.0) / 10.0 >= 1024.0) {
        value /= 1024.0;
        ++unit;
    }
    if (unit == 0) return QString("%1 B").arg(bytes);
    return QString("%1 %2").arg(value, 0, 'f', 1).arg(units[unit]);
}

int ReviewPackageDialog_Qt::progressPercent() const {
    const qint64 total = exporter_.bytesTotal();
    return total > 0 ? int((exporter_.bytesDone() * 100) / total) : 0;
}

void ReviewPackageDialog_Qt::startExport() {
    if (running_) return;
    QString out = pathEdit_->text().trimmed();
    if (out.isEmpty()) {
        finishWith(false, tr("Choose where to save the package: type a path or use Browse."));
        return;
    }
    // Always a .jcreview: a path naming some other file (out.txt) must not
    // have that file replaced by the package.
    out = withPackageSuffix(out);
    pathEdit_->setText(out);

    jefe::qt::package::ExportInput input;
    QString message;
    if (!gather_(out, includeMediaCheck_->isChecked(), input, &message)) {
        finishWith(false, message);
        return;
    }
    if (!exporter_.begin(input, &message)) {
        finishWith(false, message);
        return;
    }
    outPath_ = out;
    running_ = true;
    cancelButton_->setText(tr("Cancel"));
    progress_->setTextVisible(true);
    progress_->setValue(0);
    statusLabel_->setStyleSheet(kMutedStyle);
    statusLabel_->setText(tr("Writing %1…").arg(QFileInfo(out).fileName()));
    setInputsEnabled(false);
    QTimer::singleShot(0, this, [this]() { stepOnce(); });
}

void ReviewPackageDialog_Qt::stepOnce() {
    if (!running_) return;
    using State = jefe::qt::package::Exporter::State;
    QString err;
    const State state = exporter_.step(&err);
    progress_->setValue(progressPercent());
    if (state == State::Running) {
        QTimer::singleShot(0, this, [this]() { stepOnce(); });
        return;
    }
    running_ = false;
    if (state == State::Done) {
        finishWith(true, tr("Review package written: %1").arg(outPath_));
    } else {
        finishWith(false, err.isEmpty() ? tr("Export failed") : err);
    }
}

void ReviewPackageDialog_Qt::cancelExport() {
    if (!running_) return;
    exporter_.cancel();
    running_ = false;
    finishWith(false, tr("Export cancelled. Nothing was written."), /*error=*/false);
}

void ReviewPackageDialog_Qt::reject() {
    if (running_) cancelExport();
    QDialog::reject();
}

void ReviewPackageDialog_Qt::finishWith(bool ok, const QString& message, bool error) {
    lastMessage_ = message;
    // A failure reads in the error red; success and a cancel stay neutral.
    statusLabel_->setStyleSheet(error ? kErrorStyle : (ok ? QString() : kMutedStyle));
    statusLabel_->setText(message);
    setInputsEnabled(true);
    if (ok) {
        progress_->setValue(100);
        cancelButton_->setText(tr("Close"));
    }
}

void ReviewPackageDialog_Qt::setInputsEnabled(bool enabled) {
    exportButton_->setEnabled(enabled);
    pathEdit_->setEnabled(enabled);
    browseButton_->setEnabled(enabled);
    includeMediaCheck_->setEnabled(enabled);
}

void ReviewPackageDialog_Qt::updateSizeLabel() {
    sizeLabel_->setText(includeMediaCheck_->isChecked()
                            ? tr("Adds %1").arg(formatBytes(mediaBytes_))
                            : tr("The media stays where it is"));
}
