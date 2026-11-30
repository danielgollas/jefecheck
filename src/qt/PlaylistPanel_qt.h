// SPDX-License-Identifier: GPL-2.0-or-later
// Playlist dock: a list of playlist items (one card per item with collapsible
// per-track details). See developer_notes.md §25.
#ifndef JEFECHECK_QT_PLAYLIST_PANEL_H
#define JEFECHECK_QT_PLAYLIST_PANEL_H

#include <QWidget>
#include <QString>

#include <functional>

class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QToolButton;
class QVBoxLayout;

// One playlist row: header (drag handle, index or loaded marker, name, collapse
// chevron, remove) + a collapsible per-track detail body. Dumb widget — it emits
// intent signals; PlaylistPanel_Qt does the bridge calls.
class PlaylistItemCard : public QWidget {
    Q_OBJECT
public:
    PlaylistItemCard(int index, const QString& name, bool expanded,
                     bool fullPaths, QWidget* parent = nullptr);
    void setExpanded(bool on);
    bool isExpanded() const { return expanded_; }
    void setLoaded(bool on);   // accent play marker in place of the index

signals:
    void loadRequested(int index);
    void removeRequested(int index);
    void toggleExpandRequested(int index);
    void dragEnded();   // the handle's drag finished (dropped anywhere, or cancelled)

protected:
    void mouseDoubleClickEvent(QMouseEvent* ev) override;  // emits loadRequested

private:
    void rebuildDetail();
    int index_;
    bool expanded_;
    bool fullPaths_;
    QLabel* indexLabel_ = nullptr;
    QToolButton* chevron_ = nullptr;
    QWidget* detail_ = nullptr;
    QVBoxLayout* detailLayout_ = nullptr;
};

class QCheckBox;
class QComboBox;

class PlaylistPanel_Qt : public QWidget {
    Q_OBJECT
public:
    explicit PlaylistPanel_Qt(QWidget* parent = nullptr);

    // Move one item so it ends up at row `to`; the backing playlist moves with
    // it. The card drag, Shift+Up/Down and the context menu all come here.
    void moveItem(int from, int to);

    // Clear asks first (Clear / Cancel, Cancel default). The hook replaces the
    // dialog: it gets the item count and returns true to clear. Self-tests use it.
    void setClearConfirm(std::function<bool(int count)> confirm) { clearConfirm_ = std::move(confirm); }

    // --playlist-test: drives the card drag, keyboard reorder and Clear through
    // the panel's own event paths on an off-screen panel. Returns the failure count.
    static int runReorderSelfTest(const QString& imagePath);

public slots:
    void refreshList();
    void advanceToNext();   // called by the idle tick when auto-advance fires

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override;  // list keyboard + drop

private:
    void onAddCurrent();
    void onAddFiles();
    void onRemoveClicked();
    void onClearClicked();
    bool confirmClear(int count);
    void onSaveClicked();
    void onLoadClicked();
    void loadRow(int row);
    void applyScaleOverride();
    void showContextMenu(const QPoint& pos);
    void updateActionButtons();   // enabled state follows selection and count
    void updateStatus();
    int  selectedRow() const;
    // Card drag: the gap (0..count) under a viewport point, and the indicator line.
    int  dropGapAt(const QPoint& viewportPos) const;
    void showDropIndicator(int gap);
    void hideDropIndicator();

    QListWidget* list_ = nullptr;
    QPushButton* removeBtn_ = nullptr;
    QPushButton* clearBtn_ = nullptr;
    QPushButton* saveBtn_ = nullptr;
    QCheckBox* compactCheck_ = nullptr;
    QCheckBox* fullPathsCheck_ = nullptr;
    QCheckBox* autoAdvanceCheck_ = nullptr;
    QCheckBox* loopCheck_ = nullptr;
    QCheckBox* scaleOverrideCheck_ = nullptr;
    QComboBox* scaleCombo_ = nullptr;
    QLabel* status_ = nullptr;
    QWidget* dropIndicator_ = nullptr;   // made on the first card drag, deleted when it ends
    std::function<bool(int)> clearConfirm_;
};

#endif
