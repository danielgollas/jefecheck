// Playlist dock: a list of playlist items (one card per item with collapsible
// per-track details). See developer_notes.md §25.
#ifndef JEFECHECK_QT_PLAYLIST_PANEL_H
#define JEFECHECK_QT_PLAYLIST_PANEL_H

#include <QWidget>
#include <QString>

class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QToolButton;
class QVBoxLayout;

// One playlist row: header (index or loaded marker, name, collapse chevron,
// remove) + a collapsible per-track detail body. Dumb widget — it emits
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

public slots:
    void refreshList();
    void advanceToNext();   // called by the idle tick when auto-advance fires

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override;  // list keyboard + drop

private:
    void onAddCurrent();
    void onAddFiles();
    void onRemoveClicked();
    void onUpClicked();
    void onDownClicked();
    void onClearClicked();
    void onSaveClicked();
    void onLoadClicked();
    void loadRow(int row);
    void applyScaleOverride();
    void showContextMenu(const QPoint& pos);
    void updateActionButtons();   // enabled state follows selection and count
    void updateStatus();
    int  selectedRow() const;

    QListWidget* list_ = nullptr;
    QPushButton* removeBtn_ = nullptr;
    QPushButton* upBtn_ = nullptr;
    QPushButton* downBtn_ = nullptr;
    QPushButton* clearBtn_ = nullptr;
    QPushButton* saveBtn_ = nullptr;
    QCheckBox* compactCheck_ = nullptr;
    QCheckBox* fullPathsCheck_ = nullptr;
    QCheckBox* autoAdvanceCheck_ = nullptr;
    QCheckBox* loopCheck_ = nullptr;
    QCheckBox* scaleOverrideCheck_ = nullptr;
    QComboBox* scaleCombo_ = nullptr;
    QLabel* status_ = nullptr;
};

#endif
