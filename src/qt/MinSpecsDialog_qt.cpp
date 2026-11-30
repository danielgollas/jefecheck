// SPDX-License-Identifier: GPL-2.0-or-later
#include "MinSpecsDialog_qt.h"

#include "GLSystemInfo.h"
#include "UiMetrics_qt.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QString>
#include <QVBoxLayout>

namespace {

namespace ui = jefe::qt::ui;

// A heading that starts a group of rows (theme: QLabel[formSection]).
QLabel* sectionHeader(const QString& text) {
    auto* l = new QLabel(text);
    l->setProperty("formSection", true);
    l->setIndent(0);
    return l;
}

// One capability row's status. Read-only text, not a check box: a check box that
// cannot be toggled looks like a control, and an empty box is easy to miss.
QLabel* status(bool on, const QString& objName, const QString& feature) {
    auto* l = new QLabel(on ? QObject::tr("Supported") : QObject::tr("Missing"));
    l->setObjectName(objName);
    if (!on) l->setProperty("tone", "warning");
    l->setAccessibleName(QObject::tr("%1: %2").arg(feature, l->text()));
    return l;
}

QLabel* value(const QString& text, const QString& objName) {
    auto* l = new QLabel(text);
    l->setObjectName(objName);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);   // so a driver version can be copied into a report
    return l;
}

QFormLayout* makeForm() {
    auto* form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setHorizontalSpacing(ui::kGapGroup);
    form->setVerticalSpacing(ui::kGapTight);
    form->setContentsMargins(0, 0, 0, 0);
    return form;
}

}  // namespace

MinSpecsDialog_Qt::MinSpecsDialog_Qt(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("System Specs"));
    setObjectName("dialog.minspecs");
    setAccessibleName("System Specs");

    const auto& info = jefe::qt::glSystemInfo();

    auto* root = new QVBoxLayout(this);
    ui::applyGroupMetrics(root);

    auto* form = makeForm();
    root->addLayout(form);

    form->addRow(sectionHeader(tr("Graphics")));
    form->addRow(tr("OpenGL version"),
                 value(QString::fromStdString(info.version), "dialog.minspecs.glversion"));
    form->addRow(tr("Vendor"),
                 value(QString::fromStdString(info.vendor), "dialog.minspecs.glvendor"));
    form->addRow(tr("Renderer"),
                 value(QString::fromStdString(info.renderer), "dialog.minspecs.glrenderer"));
    form->addRow(tr("Max texture size"),
                 value(tr("%1 × %1").arg(info.maxTextureSize), "dialog.minspecs.maxtex"));
    form->addRow(tr("Max viewport size"),
                 value(tr("%1 × %2").arg(info.maxViewportX).arg(info.maxViewportY),
                       "dialog.minspecs.maxviewport"));

    auto addFeature = [&](const QString& name, bool on, const QString& objName) {
        form->addRow(name, status(on, objName, name));
    };

    form->addRow(sectionHeader(tr("Required for playback")));
    addFeature(tr("Texture rectangle"), info.textureRectangle, "dialog.minspecs.texturerectangle");

    form->addRow(sectionHeader(tr("Required for FX")));
    addFeature(tr("Shader objects"), info.shaderObjects, "dialog.minspecs.shaderobjects");
    addFeature(tr("GL Shading Language"), info.glsl, "dialog.minspecs.glsl");
    addFeature(tr("Framebuffer objects"), info.fbo, "dialog.minspecs.fbo");

    form->addRow(sectionHeader(tr("Required for HDR")));
    addFeature(tr("Float textures"), info.textureFloat, "dialog.minspecs.texturefloat");
    addFeature(tr("Half-float textures"), info.textureHalf, "dialog.minspecs.texturehalf");

    form->addRow(sectionHeader(tr("Optional")));
    addFeature(tr("Pixel buffer objects"), info.pbo, "dialog.minspecs.pbo");
    addFeature(tr("S3TC texture compression"), info.s3tc, "dialog.minspecs.s3tc");

    if (!info.captured) {
        auto* warn = new QLabel(tr(
            "Graphics details are read when the viewport first draws. "
            "Close this window and open it again once the main window is showing."));
        warn->setObjectName("dialog.minspecs.warning");
        warn->setProperty("tone", "warning");
        warn->setWordWrap(true);
        root->addWidget(warn);
    }

    root->addStretch(1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->setObjectName("dialog.minspecs.buttons");
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}
