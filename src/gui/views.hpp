#pragma once
#include <QListView>
#include <QHash>
#include <QSet>
#include <QStyledItemDelegate>
#include <QTableView>
class QPropertyAnimation;

namespace jxrc::gui {
void revealFile(const QString& path);
class FileReorder;
class CardTimingField;
class FileListView : public QListView {
    Q_OBJECT
public:
    explicit FileListView(QWidget* parent = nullptr);
    void setPresentation(bool grid, int size, double aspect = 1.0);
    void setSmoothScrolling(bool enabled);
    void setReorderEnabled(bool enabled);
    void setCardActionsEnabled(bool enabled, bool timingVisible);
    void setCardTiming(unsigned delayUs,unsigned minimumUs,bool milliseconds,bool enabled);
    unsigned cardDelay(const QString& entry) const;
    void setCardDelay(const QString& entry,unsigned delayUs);
    void clearCardDelays();
    void selectAll() override;
    void scrollTo(const QModelIndex& index, ScrollHint hint = EnsureVisible) override;
    QModelIndexList firstVisibleRow(int count = 2) const;
    bool hasCompleteLayout() const;
signals:
    void pathsDropped(const QStringList& paths);
    void fileReordered(const QSet<QString>& entries, const QString& target, bool after);
    void duplicateCard(const QModelIndex& index);
    void bulkSelectionChanged(bool selecting);
    void viewportChanged();
    void layoutProgressed();
protected:
    void wheelEvent(QWheelEvent*) override;
    void hideEvent(QHideEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void updateGeometries() override;
    void paintEvent(QPaintEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dragMoveEvent(QDragMoveEvent*) override;
    void dropEvent(QDropEvent*) override;
private:
    bool handleCardAction(QEvent* event);
    void finishCardTiming();
    void updateCardTimingFields();
    void updateCellSize();
    FileReorder* reorder_;
    bool grid_ = true;
    int minimumCell_ = 200;
    double aspect_ = 1.0;
    bool smooth_ = false;
    QPropertyAnimation* scrollAnimation_ = nullptr;
    double wheelRemainder_ = 0;
    QPersistentModelIndex resizeAnchor_;
    int resizeAnchorTop_ = 0;
    bool inBaseResize_ = false;
    QPersistentModelIndex pressedCard_;
    int pressedAction_ = 0;
    QHash<QPersistentModelIndex,CardTimingField*> timingFields_;
};
class FileTableView : public QTableView {
    Q_OBJECT
public:
    explicit FileTableView(QWidget* parent = nullptr);
    void setSmoothScrolling(bool enabled);
    void setReorderEnabled(bool enabled);
    void selectAll() override;
    void setFillThumbnails(bool fill);
    void setModel(QAbstractItemModel*) override;
    void setSelectionModel(QItemSelectionModel*) override;
    QRect visualRect(const QModelIndex&) const override;
    QModelIndex indexAt(const QPoint&) const override;
    void scrollTo(const QModelIndex&, ScrollHint hint = EnsureVisible) override;
signals:
    void pathsDropped(const QStringList& paths);
    void fileReordered(const QSet<QString>& entries, const QString& target, bool after);
    void bulkSelectionChanged(bool selecting);
protected:
    void resizeEvent(QResizeEvent*) override;
    bool eventFilter(QObject*, QEvent*) override;
    void paintEvent(QPaintEvent*) override;
    void hideEvent(QHideEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dragMoveEvent(QDragMoveEvent*) override;
    void dropEvent(QDropEvent*) override;
private:
    void updateFrozenColumn();
    QTableView* frozen_;
    FileReorder* reorder_;
    bool smooth_ = false;
    QPropertyAnimation* scrollAnimation_ = nullptr;
    double wheelRemainder_ = 0;
};
class ThumbnailDelegate : public QStyledItemDelegate {
public:
    explicit ThumbnailDelegate(QObject* parent = nullptr):QStyledItemDelegate(parent) {}
    bool grid = true;
    int edge = 200;
    double aspect = 1.0;
    bool fill = false;
    bool cardActions = false;
    bool cardTimingVisible = false, cardTimingEditable = false, timingMilliseconds = false;
    unsigned defaultDelay = 1000000, minimumDelay = 1000;
    QHash<QString,unsigned> cardDelays;
    mutable QSet<QPersistentModelIndex> paintedTimingCards;
    int thumbnailHeight() const { return qRound(edge/aspect); }
    void paint(QPainter*, const QStyleOptionViewItem&, const QModelIndex&) const override;
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override;
};
}
