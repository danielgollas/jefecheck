// SPDX-License-Identifier: GPL-2.0-or-later
// LUT panel. A QWidget hosted inside its own QDockWidget. LUTPanel_Qt
// lists loaded LUTs from lutManager, accepts dropped LUT files, and
// applies a selection to the active plate.
//
// (The old FXStackPanel_Qt FX browser lived here too; it was removed
// when the FX UI collapsed into the single combined FXParamPanel_Qt —
// see developer_notes.md §23.)
#ifndef JEFECHECK_QT_FX_LUT_PANEL_H
#define JEFECHECK_QT_FX_LUT_PANEL_H

#include <QWidget>

class QDragEnterEvent;
class QDropEvent;
class QResizeEvent;
class QEvent;
class QLabel;
class QScrollArea;
class QSplitter;
class QVBoxLayout;
class QTreeWidget;
class QPushButton;
class QCheckBox;
class LUTPreview_Qt;

class LUTPanel_Qt : public QWidget {
    Q_OBJECT
public:
    explicit LUTPanel_Qt(QWidget* parent = nullptr);

public slots:
    // Pulls the LUT name list from lutManager (via the bridge) and
    // refreshes the visible list. Called at construction and after
    // every drop. Cheap; no need to call from the per-tick.
    void refreshList();

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    void applySelected();
    void updatePreview();
    int  selectedGuiIndex() const;   // gui LUT index of the selected row (0 = none)
    void fitNameColumn();            // Name takes the width the numeric columns leave
    static constexpr int kNameMinW = 80;      // the density test asserts this floor
    static constexpr int kBesideMinW = 640;   // narrower than this the preview stays under the list

    QTreeWidget* table_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
    QLabel* status_ = nullptr;
    QScrollArea* scroll_    = nullptr;   // the dock scrolls vertically when shorter than its content
    QSplitter*   splitter_  = nullptr;
    QWidget*     browser_   = nullptr;   // splitter's top pane (status, list, buttons)
    QVBoxLayout* browserL_  = nullptr;
    int          lastContentWidth_ = -1;
    void updateContentMinHeight();
    QCheckBox*     previewToggle_ = nullptr;
    LUTPreview_Qt* preview_       = nullptr;
};

#endif
