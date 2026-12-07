#include "views.hpp"
#include "catalog.hpp"
#include <QApplication>
#include <QDragEnterEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QHideEvent>
#include <QHeaderView>
#include <QWheelEvent>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QStyleOptionButton>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QShortcut>
#include <QPropertyAnimation>
#include <QAbstractProxyModel>
#include <QUrl>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTimer>
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#endif
#include <algorithm>
#include <utility>

namespace jxrc::gui {
void revealFile(const QString& path) {
    const auto absolute=QFileInfo(path).absoluteFilePath();
    auto fallback=[absolute]{QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(absolute).absolutePath()));};
#if defined(Q_OS_WIN)
    if(!QProcess::startDetached("explorer.exe",{"/select,",QDir::toNativeSeparators(absolute)}))fallback();
#elif defined(Q_OS_MACOS)
    if(!QProcess::startDetached("/usr/bin/open",{"-R",absolute}))fallback();
#else
    auto message=QDBusMessage::createMethodCall("org.freedesktop.FileManager1","/org/freedesktop/FileManager1","org.freedesktop.FileManager1","ShowItems");
    message<<QStringList{QUrl::fromLocalFile(absolute).toString(QUrl::FullyEncoded)}<<QString{};
    auto* watcher=new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message),qApp);
    QObject::connect(watcher,&QDBusPendingCallWatcher::finished,qApp,[fallback](QDBusPendingCallWatcher* call){
        if(call->reply().type()==QDBusMessage::ErrorMessage)fallback();
        call->deleteLater();
    });
#endif
}
void FileListView::selectAll(){emit bulkSelectionChanged(true);QListView::selectAll();emit bulkSelectionChanged(false);}
void FileTableView::selectAll(){emit bulkSelectionChanged(true);QTableView::selectAll();emit bulkSelectionChanged(false);}

namespace {
void paintThumbnail(QPainter* painter,const QRect& rect,const QIcon& icon,bool fill) {
    const auto pixmap=icon.pixmap(icon.availableSizes().value(0,QSize(384,384)));
    if(pixmap.isNull()||rect.isEmpty())return;
    QRectF source(pixmap.rect()),target(rect);
    if(fill) {
        const double ratio=double(rect.width())/rect.height();
        if(source.width()/source.height()>ratio){const double width=source.height()*ratio;source.setLeft((source.width()-width)/2);source.setWidth(width);}
        else{const double height=source.width()/ratio;source.setTop((source.height()-height)/2);source.setHeight(height);}
    } else {
        const auto size=source.size().scaled(target.size(),Qt::KeepAspectRatio);
        target=QRectF(QPointF(target.center().x()-size.width()/2,target.center().y()-size.height()/2),size);
    }
    painter->save();painter->setRenderHint(QPainter::SmoothPixmapTransform);painter->drawPixmap(target,pixmap,source);painter->restore();
}
// Only decoration lookups made while painting can request thumbnails. Keep
// previously painted cells during partial repaints, pruning them by geometry.
class TableThumbnailDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    bool fill = false;
    void paint(QPainter* painter,const QStyleOptionViewItem& option,const QModelIndex& index) const override {
        if(index.column()==Catalog::Name)index.data(Catalog::ThumbnailRole);
        if(fill&&index.column()==Catalog::Name) {
            QStyleOptionViewItem styled(option);initStyleOption(&styled,index);
            const auto icon=styled.icon;
            if(!icon.isNull()) {
                if(option.decorationSize.isValid())styled.decorationSize=option.decorationSize;
                auto* style=styled.widget?styled.widget->style():QApplication::style();
                const auto rect=style->subElementRect(QStyle::SE_ItemViewItemDecoration,&styled,styled.widget);
                // Retain decoration layout and text spacing while painting
                // the actual thumbnail ourselves with a centered crop.
                QPixmap placeholder(styled.decorationSize);placeholder.fill(Qt::transparent);styled.icon=QIcon(placeholder);
                style->drawControl(QStyle::CE_ItemViewItem,&styled,painter,styled.widget);
                paintThumbnail(painter,rect,icon,true);return;
            }
        }
        QStyledItemDelegate::paint(painter,option,index);
    }
};
class ThumbnailFrame {
    Catalog* catalog_ = nullptr;
public:
    explicit ThumbnailFrame(QAbstractItemView* view, bool hidden = false) {
        auto* model=view->model();QList<QAbstractProxyModel*> proxies;
        while(auto* proxy=qobject_cast<QAbstractProxyModel*>(model)){proxies.prepend(proxy);model=proxy->sourceModel();}
        catalog_=qobject_cast<Catalog*>(model);if(!catalog_)return;
        catalog_->beginThumbnailFrame([view,hidden,proxies](const QModelIndex& source) {
            if(hidden||!view->isVisible())return false;
            auto index=source;for(auto* proxy:proxies)index=proxy->mapFromSource(index);
            return index.isValid()&&view->visualRect(index).intersects(view->viewport()->rect());
        });
    }
    ~ThumbnailFrame(){if(catalog_)catalog_->endThumbnailFrame();}
};
class FrozenNameView : public QTableView {
public:
    using QTableView::QTableView;
protected:
    void paintEvent(QPaintEvent* event) override {ThumbnailFrame frame(this);QTableView::paintEvent(event);}
};
bool scrollWheel(QAbstractItemView* view,QWheelEvent* event,bool smooth,QPropertyAnimation*& animation,double& remainder) {
    const int pixel=event->pixelDelta().y(),angle=event->angleDelta().y();
    if(!pixel&&!angle)return false;
    auto* bar=view->verticalScrollBar();
    if(!animation){animation=new QPropertyAnimation(bar,"value",view);animation->setDuration(140);animation->setEasingCurve(QEasingCurve::OutCubic);}
    const double delta=(pixel?double(pixel):double(angle)/120*QApplication::wheelScrollLines()*bar->singleStep())/2+remainder;
    const int movement=qRound(delta);remainder=delta-movement;
    const int start=animation->state()==QAbstractAnimation::Running?animation->endValue().toInt():bar->value();
    const int target=std::clamp(start-movement,bar->minimum(),bar->maximum());
    animation->stop();
    if(smooth){animation->setStartValue(bar->value());animation->setEndValue(target);animation->start();}
    else bar->setValue(target);
    event->accept();return true;
}
QStringList paths(const QMimeData* mime) {QStringList out;for(const auto& url:mime->urls())if(url.isLocalFile())out<<url.toLocalFile();return out;}
constexpr int cardActionSize=22;
QRect cardCopyRect(const QRect& item) {
    constexpr int inset=11;
    return {item.right()-inset-cardActionSize,
            item.bottom()-inset-cardActionSize,cardActionSize,cardActionSize};
}
QRect cardTimingRect(const QRect& item) {
    const auto copy=cardCopyRect(item);
    const int left=std::max(item.left()+10,copy.left()-78);
    return {left,copy.top(),copy.left()-4-left,copy.height()};
}
}
class CardTimingField : public QDoubleSpinBox {
public:
    explicit CardTimingField(QWidget* parent):QDoubleSpinBox(parent) {
        setButtonSymbols(NoButtons);
        setKeyboardTracking(false);
        lineEdit()->setFrame(false);
        lineEdit()->setStyleSheet("padding: 0; border: 0; background: transparent;");
    }
    void setUnit(const QString& unit) {
        if(unit_==unit)return;
        unit_=unit;
        placeEditor();
        update();
    }
    unsigned minimumDelay = 0;
    double committedValue = 0.;
protected:
    bool event(QEvent* event) override {
        const bool handled=QDoubleSpinBox::event(event);
        switch(event->type()) {
        case QEvent::Resize:
        case QEvent::Show:
        case QEvent::StyleChange:
        case QEvent::FontChange:
        case QEvent::LayoutDirectionChange:
            placeEditor();
            break;
        default:break;
        }
        return handled;
    }
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(palette().mid().color());
        painter.setBrush(palette().base());
        painter.drawRoundedRect(QRectF(rect()).adjusted(.5,.5,-.5,-.5),4,4);
        painter.setPen(palette().text().color());
        const auto area=rect().adjusted(4,2,-4,-2);
        const QRect unitArea(area.right()-unitWidth()+1,area.top(),unitWidth(),area.height());
        painter.drawText(QStyle::visualRect(layoutDirection(),rect(),unitArea),Qt::AlignCenter,unit_);
    }
    void wheelEvent(QWheelEvent* event) override {event->ignore();}
    QString textFromValue(double value) const override {
        auto format=locale();
        if(!isGroupSeparatorShown())format.setNumberOptions(format.numberOptions()|QLocale::OmitGroupSeparator);
        auto text=format.toString(value,'f',decimals());
        if(decimals()==0)return text;
        const auto zero=format.zeroDigit();
        while(text.endsWith(zero))text.chop(zero.size());
        if(text.endsWith(format.decimalPoint()))text.chop(format.decimalPoint().size());
        return text;
    }
private:
    int unitWidth() const {return fontMetrics().horizontalAdvance(unit_);}
    void placeEditor() {
        // Reserve space for the unit and keep scrolling text inside the frame.
        const QRect area=rect().adjusted(4,2,-8-unitWidth(),-2);
        lineEdit()->setGeometry(QStyle::visualRect(layoutDirection(),rect(),area));
    }
    QString unit_;
};
class FileReorder : public QObject {
public:
    using Move = std::function<void(const QSet<QString>&,const QString&,bool)>;
    using CardEvent = std::function<bool(QEvent*)>;
    FileReorder(QAbstractItemView* view, Move move, CardEvent cardEvent = {})
        : QObject(view), view_(view), indicator_(new QWidget(view->viewport())), move_(std::move(move)), cardEvent_(std::move(cardEvent)) {
        indicator_->setAttribute(Qt::WA_TransparentForMouseEvents);
        indicator_->setStyleSheet("background: palette(highlight);");
        indicator_->hide();
        view_->viewport()->installEventFilter(this);
        scroll_.setInterval(35);
        connect(&scroll_,&QTimer::timeout,this,[this] {
            auto* bar=view_->verticalScrollBar();
            const int edge=18;
            const int direction=position_.y()<edge?-1:position_.y()>=view_->viewport()->height()-edge?1:0;
            if(direction)bar->setValue(bar->value()+16*direction);
            updateTarget();
        });
    }
    void setEnabled(bool enabled) {
        enabled_=enabled;
        if(!enabled)reset();
    }
protected:
    bool eventFilter(QObject*, QEvent* event) override {
        if(cardEvent_&&cardEvent_(event))return true;
        if(!enabled_)return false;
        switch(event->type()) {
        case QEvent::MouseButtonPress: {
            auto* mouse=static_cast<QMouseEvent*>(event);
            if(mouse->button()==Qt::LeftButton) {
                reset();
                start_=mouse->position().toPoint();
                source_=view_->indexAt(start_).data(Catalog::EntryRole).toString();
            }
            return false;
        }
        case QEvent::MouseMove: {
            auto* mouse=static_cast<QMouseEvent*>(event);
            if(!(mouse->buttons()&Qt::LeftButton))return false;
            if(source_.isEmpty())return true;
            position_=mouse->position().toPoint();
            if(!dragging_&&(position_-start_).manhattanLength()>=QApplication::startDragDistance()) {
                for(const auto& index:view_->selectionModel()->selectedRows(0))
                    draggedEntries_.insert(index.data(Catalog::EntryRole).toString());
                if(!draggedEntries_.contains(source_))draggedEntries_={source_};
                dragging_=true;
                scroll_.start();
            }
            if(dragging_)updateTarget();
            return true;
        }
        case QEvent::MouseButtonRelease: {
            auto* mouse=static_cast<QMouseEvent*>(event);
            if(mouse->button()!=Qt::LeftButton)return false;
            const bool dragged=dragging_;
            const auto pos=mouse->position().toPoint();
            if(dragged&&view_->viewport()->rect().contains(pos)) {
                position_=pos;
                updateTarget();
                const auto entries=std::move(draggedEntries_);
                const auto target=target_;
                const bool after=after_;
                reset();
                if(!target.isEmpty())move_(entries,target,after);
            } else reset();
            return dragged;
        }
        case QEvent::Hide:case QEvent::UngrabMouse:reset();return false;
        default:return false;
        }
    }
private:
    void reset() {
        source_.clear();target_.clear();draggedEntries_.clear();dragging_=false;
        indicator_->hide();scroll_.stop();
    }
    void updateTarget() {
        const auto bounds=view_->viewport()->rect();
        const QPoint point(std::clamp(position_.x(),0,bounds.right()),std::clamp(position_.y(),0,bounds.bottom()));
        const auto* list=qobject_cast<const QListView*>(view_);
        const bool grid=list&&list->viewMode()==QListView::IconMode;
        auto index=view_->indexAt(point);
        if(!index.isValid()) {
            // Grid gutters and list spacing can fall just outside the item rectangle.
            const QPoint step=grid?QPoint(8,0):QPoint(0,8);
            index=view_->indexAt(point-step);
            if(!index.isValid())index=view_->indexAt(point+step);
        }
        if(!index.isValid()&&view_->model()->rowCount()>0) {
            const auto last=view_->model()->index(view_->model()->rowCount()-1,0);
            const auto rect=view_->visualRect(last);
            if(rect.intersects(bounds)&&(point.y()>rect.bottom()||
               (grid&&point.y()>=rect.top()&&point.x()>rect.right())))index=last;
        }
        if(!index.isValid()){target_.clear();indicator_->hide();return;}
        const auto rect=view_->visualRect(index);
        target_=index.data(Catalog::EntryRole).toString();
        if(draggedEntries_.contains(target_)){target_.clear();indicator_->hide();return;}
        after_=grid&&point.y()<=rect.bottom()?point.x()>=rect.center().x():point.y()>=rect.center().y();
        const QRect mark=grid?QRect(after_?rect.right()-2:rect.left(),rect.top(),3,rect.height()):
            QRect(0,after_?rect.bottom()-2:rect.top(),bounds.width(),3);
        indicator_->setGeometry(mark.intersected(bounds));
        indicator_->show();indicator_->raise();
    }
    QAbstractItemView* view_;
    QWidget* indicator_;
    Move move_;
    CardEvent cardEvent_;
    QTimer scroll_;
    QPoint start_,position_;
    QString source_,target_;
    QSet<QString> draggedEntries_;
    bool enabled_=false,dragging_=false,after_=false;
};
FileListView::FileListView(QWidget* parent):QListView(parent),reorder_(new FileReorder(this,[this](const QSet<QString>& entries,const QString& target,bool after){
    emit fileReordered(entries,target,after);
},[this](QEvent* event){return handleCardAction(event);})) {
    setObjectName("fileList");setSelectionMode(ExtendedSelection);setSelectionBehavior(SelectRows);setSelectionRectVisible(true);setDragEnabled(false);
    setAcceptDrops(true);setDropIndicatorShown(false);setEditTriggers(NoEditTriggers);setUniformItemSizes(true);
    setVerticalScrollMode(ScrollPerPixel);setHorizontalScrollMode(ScrollPerPixel);
    setResizeMode(Adjust);setLayoutMode(Batched);setBatchSize(128);setSpacing(5);
    // Stable viewport width keeps adaptive columns from oscillating as the
    // scrollbar appears or disappears near a column/row boundary.
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    connect(verticalScrollBar(),&QScrollBar::valueChanged,this,[this]{
        finishCardTiming();
        ThumbnailFrame frame(this);
        if(!resizeAnchor_.isValid())emit viewportChanged();
    });
}
void FileListView::setReorderEnabled(bool enabled) {reorder_->setEnabled(enabled);setSelectionRectVisible(!enabled);}
void FileListView::setCardActionsEnabled(bool enabled,bool timingVisible) {
    auto* delegate=dynamic_cast<ThumbnailDelegate*>(itemDelegate());
    if(!delegate||(delegate->cardActions==enabled&&delegate->cardTimingVisible==timingVisible))return;
    if(!enabled||!timingVisible)finishCardTiming();
    delegate->cardActions=enabled;
    delegate->cardTimingVisible=timingVisible;
    viewport()->update();
}
void FileListView::setCardTiming(unsigned delayUs,unsigned minimumUs,bool milliseconds,bool enabled) {
    auto* delegate=static_cast<ThumbnailDelegate*>(itemDelegate());
    finishCardTiming();
    delegate->defaultDelay=delayUs;
    delegate->minimumDelay=minimumUs;
    delegate->timingMilliseconds=milliseconds;
    delegate->cardTimingEditable=enabled;
    viewport()->update();
}
unsigned FileListView::cardDelay(const QString& entry) const {
    return static_cast<const ThumbnailDelegate*>(itemDelegate())->cardDelays.value(entry);
}
void FileListView::setCardDelay(const QString& entry,unsigned delayUs) {
    auto& delays=static_cast<ThumbnailDelegate*>(itemDelegate())->cardDelays;
    if(delays.value(entry)==delayUs)return;
    if(delayUs)delays.insert(entry,delayUs);
    else delays.remove(entry);
    viewport()->update();
}
void FileListView::clearCardDelays() {
    static_cast<ThumbnailDelegate*>(itemDelegate())->cardDelays.clear();
    viewport()->update();
}
void FileListView::finishCardTiming() {
    if(auto* focused=QApplication::focusWidget()) {
        if(viewport()->isAncestorOf(focused))focused->clearFocus();
    }
}
void FileListView::updateCardTimingFields() {
    auto* delegate=dynamic_cast<ThumbnailDelegate*>(itemDelegate());
    if(!delegate)return;
    // Retain controls across partial repaints and discard fields outside the viewport.
    const auto visible=[this,delegate](const QModelIndex& index) {
        return grid_&&delegate->cardActions&&delegate->cardTimingVisible&&index.isValid()&&!index.data(Catalog::VideoRole).toBool()&&
            cardTimingRect(visualRect(index)).intersects(viewport()->rect());
    };
    for(auto it=timingFields_.begin();it!=timingFields_.end();) {
        if(visible(it.key())){++it;continue;}
        it.value()->hide();
        it.value()->deleteLater();
        it=timingFields_.erase(it);
    }
    for(const auto& index:std::exchange(delegate->paintedTimingCards,{})) {
        if(!visible(index)||timingFields_.contains(index))continue;
        auto* field=new CardTimingField(viewport());
        timingFields_.insert(index,field);
        field->setObjectName("cardFrameTiming");
        auto* cancel=new QShortcut(QKeySequence(Qt::Key_Escape),field);
        cancel->setContext(Qt::WidgetWithChildrenShortcut);
        connect(cancel,&QShortcut::activated,this,[this,field] {
            field->setValue(field->committedValue);
            setFocus();
        });
        connect(field,&QDoubleSpinBox::editingFinished,this,[this,field,index] {
            if(!index.isValid()||field->value()==field->committedValue)return;
            const auto* settings=static_cast<ThumbnailDelegate*>(itemDelegate());
            const double value=field->value();
            const unsigned delay=unsigned(std::clamp(qRound(settings->timingMilliseconds?value*1000.:1000000./value),
                int(settings->minimumDelay),600000000));
            field->committedValue=value;
            setCardDelay(index.data(Catalog::EntryRole).toString(),delay==settings->defaultDelay?0:delay);
        });
    }
    const bool ms=delegate->timingMilliseconds;
    for(auto it=timingFields_.cbegin();it!=timingFields_.cend();++it) {
        auto* field=it.value();
        const auto index=it.key();
        field->setGeometry(cardTimingRect(visualRect(index)));
        const auto alignment=QStyle::visualAlignment(layoutDirection(),Qt::AlignLeading);
        if(field->alignment()!=alignment)field->setAlignment(alignment);
        field->setEnabled(delegate->cardTimingEditable);
        if(!field->hasFocus()&&!field->isAncestorOf(QApplication::focusWidget())) {
            const auto entry=index.data(Catalog::EntryRole).toString();
            const auto delay=delegate->cardTimingEditable?
                std::max(delegate->minimumDelay,delegate->cardDelays.value(entry,delegate->defaultDelay)):delegate->defaultDelay;
            if(field->decimals()!=(ms?3:4)||field->minimumDelay!=delegate->minimumDelay) {
                field->setDecimals(ms?3:4);
                field->setRange(ms?delegate->minimumDelay/1000.:1000000./600000000.,ms?600000.:1000000./delegate->minimumDelay);
                field->setSingleStep(ms?1.:.1);
                field->setUnit(ms?tr("ms"):tr("Hz"));
                field->minimumDelay=delegate->minimumDelay;
                field->setAccessibleName(ms?tr("Frame delay (ms)"):tr("Frame rate (Hz)"));
                field->setToolTip(field->accessibleName());
            }
            const double value=ms?delay/1000.:1000000./delay;
            const double scale=ms?1000.:10000.;
            if(field->value()!=std::round(value*scale)/scale)field->setValue(value);
            field->committedValue=field->value();
        }
        field->show();
    }
}
bool FileListView::handleCardAction(QEvent* event) {
    if(event->type()==QEvent::Hide||event->type()==QEvent::UngrabMouse) {
        pressedAction_=0;pressedCard_=QModelIndex{};
    }
    if(event->type()==QEvent::MouseMove)return pressedAction_!=0;
    if(event->type()!=QEvent::MouseButtonPress&&event->type()!=QEvent::MouseButtonRelease&&
       event->type()!=QEvent::MouseButtonDblClick)return false;
    const auto* mouse=static_cast<QMouseEvent*>(event);
    if(mouse->button()!=Qt::LeftButton)return false;
    const auto* delegate=dynamic_cast<const ThumbnailDelegate*>(itemDelegate());
    const bool enabled=grid_&&delegate&&delegate->cardActions;
    if(!enabled&&!pressedAction_)return false;
    const auto position=mouse->position().toPoint();
    const auto index=indexAt(position);
    int action=0;
    if(enabled&&index.isValid()) {
        const auto rect=visualRect(index);
        if(cardCopyRect(rect).contains(position))action=1;
    }
    if(event->type()==QEvent::MouseButtonRelease) {
        if(!pressedAction_)return false;
        const bool clicked=action==pressedAction_&&index==pressedCard_;
        pressedAction_=0;pressedCard_=QModelIndex{};
        if(clicked)emit duplicateCard(index);
        return true;
    }
    finishCardTiming();
    if(action) {pressedAction_=action;pressedCard_=index;return true;}
    return false;
}
void FileListView::paintEvent(QPaintEvent* event) {
    ThumbnailFrame frame(this);
    QListView::paintEvent(event);
    updateCardTimingFields();
    if(model()&&model()->rowCount()==0) {
        QPainter painter(viewport());painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(viewport()->rect().adjusted(24,24,-24,-24),Qt::AlignCenter|Qt::TextWordWrap,
            "Drop image files or folders here\n\nOpen folder to browse your collection.\nDrag from blank space to box-select files.");
    }
}
void FileListView::setPresentation(bool grid,int size,double aspect) {
    finishCardTiming();
    resizeAnchor_=QModelIndex{};
    grid_=grid;minimumCell_=size;aspect_=std::clamp(aspect,0.25,4.0);
    setUniformItemSizes(grid);
    setViewMode(grid?IconMode:ListMode);setMovement(Static);setWrapping(grid);setFlow(grid?LeftToRight:TopToBottom);
    setVerticalScrollMode(ScrollPerPixel);setSpacing(grid?0:5);updateCellSize();
}
void FileListView::scrollTo(const QModelIndex& index,ScrollHint hint) {
    resizeAnchor_=QModelIndex{};
    QListView::scrollTo(index,hint);
}
void FileListView::resizeEvent(QResizeEvent* event) {
    finishCardTiming();
    if(!resizeAnchor_.isValid()&&verticalScrollBar()->value()>0) {
        const auto visible=firstVisibleRow(1);
        if(!visible.isEmpty()) {
            resizeAnchor_=visible.first();
            resizeAnchorTop_=visualRect(resizeAnchor_).top();
            if(scrollAnimation_)scrollAnimation_->stop();
        }
    }
    {
        const QScopedValueRollback resizing(inBaseResize_,true);
        QListView::resizeEvent(event);
    }
    updateCellSize();
    if(!resizeAnchor_.isValid())emit viewportChanged();
}
void FileListView::updateGeometries() {
    QListView::updateGeometries();
    emit layoutProgressed();
    if(inBaseResize_||!resizeAnchor_.isValid())return;
    // The first batch can temporarily shrink the scroll range. Wait for the
    // complete layout before positioning the previously visible item.
    if(!hasCompleteLayout())return;
    const auto rect=visualRect(resizeAnchor_);
    if(rect.isValid()) {
        const int top=std::max(resizeAnchorTop_,1-rect.height());
        auto* bar=verticalScrollBar();
        bar->setValue(bar->value()+rect.top()-top);
    }
    resizeAnchor_=QModelIndex{};
    emit viewportChanged();
}
bool FileListView::hasCompleteLayout() const {
    if(!model()||!model()->rowCount(rootIndex()))return true;
    const auto last=model()->index(model()->rowCount(rootIndex())-1,modelColumn(),rootIndex());
    return visualRect(last).isValid();
}
void FileListView::updateCellSize() {
    // LocalViewer 535800129: GridCells.Adaptive chooses columns from the
    // minimum cell width plus fixed gaps, then stretches the cells to fill
    // the content width. Qt geometry is already in logical pixels (dp).
    constexpr int gutter=10;
    constexpr int margin=5;
    const int available=std::max(1,viewport()->width()-2*margin);
    const int columns=std::max(1,(available+gutter)/(std::max(1,minimumCell_)+gutter));
    // QListView compares the next slot against QRect::right() (inclusive).
    // Reserve one pixel in width allocation so the final column does not wrap.
    const int cell=std::max(1,(available-gutter*(columns-1)-1)/columns);
    // QListView slots include the gutter; the delegate paints a 5 dp inset
    // on both sides, leaving the fitted cell width and a fixed 10 dp gap.
    const int slot=cell+gutter;
    const int edge=grid_?std::max(1,cell-20):minimumCell_;
    if(auto* delegate=dynamic_cast<ThumbnailDelegate*>(itemDelegate())){delegate->grid=grid_;delegate->edge=edge;delegate->aspect=aspect_;}
    setGridSize(grid_?QSize(slot,qRound(edge/aspect_)+94):QSize{});
    setIconSize(QSize(edge,edge));doItemsLayout();viewport()->update();
}
QModelIndexList FileListView::firstVisibleRow(int count) const {
    QModelIndexList result;if(!model()||count<1)return result;
    const int slot=grid_?std::max(1,gridSize().width()):std::max(1,viewport()->width());
    const int limit=std::min(viewport()->height(),grid_?gridSize().height()+8:sizeHintForRow(0)+8);
    for(int y=0;y<limit;y+=4){
        for(int x=std::min(slot/2,viewport()->width()/2);x<viewport()->width()&&result.size()<count;x+=slot){const auto index=indexAt(QPoint(x,y));if(index.isValid()&&!result.contains(index))result.append(index);}
        if(!result.isEmpty())break;
    }
    return result;
}
void FileListView::setSmoothScrolling(bool enabled){smooth_=enabled;if(!enabled&&scrollAnimation_)scrollAnimation_->stop();}
void FileListView::wheelEvent(QWheelEvent* e){if(!scrollWheel(this,e,smooth_,scrollAnimation_,wheelRemainder_))QListView::wheelEvent(e);}
void FileListView::hideEvent(QHideEvent* e){QListView::hideEvent(e);ThumbnailFrame frame(this,true);if(scrollAnimation_)scrollAnimation_->stop();}
void FileListView::dragEnterEvent(QDragEnterEvent* e){if(e->mimeData()->hasUrls())e->acceptProposedAction();else e->ignore();}
void FileListView::dragMoveEvent(QDragMoveEvent* e){if(e->mimeData()->hasUrls())e->acceptProposedAction();else e->ignore();}
void FileListView::dropEvent(QDropEvent* e){if(e->mimeData()->hasUrls()){emit pathsDropped(paths(e->mimeData()));e->acceptProposedAction();}}
FileTableView::FileTableView(QWidget* parent):QTableView(parent),frozen_(new FrozenNameView(this)),
    reorder_(new FileReorder(this,[this](const QSet<QString>& entries,const QString& target,bool after){
        emit fileReordered(entries,target,after);
    })) {
    setItemDelegate(new TableThumbnailDelegate(this));
    setObjectName("fileDetails");setSelectionMode(ExtendedSelection);setSelectionBehavior(SelectRows);setDragEnabled(false);setAcceptDrops(true);setDropIndicatorShown(false);
    setVerticalScrollMode(ScrollPerPixel);setHorizontalScrollMode(ScrollPerPixel);
    setEditTriggers(NoEditTriggers);setSortingEnabled(true);setAlternatingRowColors(true);setShowGrid(false);
    frozen_->setObjectName("frozenNameColumn");
    frozen_->setFrameShape(QFrame::NoFrame);
    frozen_->setItemDelegate(new TableThumbnailDelegate(frozen_));
    frozen_->setSelectionMode(ExtendedSelection);frozen_->setSelectionBehavior(SelectRows);
    frozen_->setEditTriggers(NoEditTriggers);frozen_->setFocusPolicy(Qt::NoFocus);frozen_->setAcceptDrops(true);
    frozen_->setAlternatingRowColors(true);frozen_->setShowGrid(false);
    frozen_->verticalHeader()->hide();
    frozen_->setVerticalScrollMode(ScrollPerPixel);frozen_->setHorizontalScrollMode(ScrollPerPixel);
    frozen_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);frozen_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    frozen_->viewport()->installEventFilter(this);
    connect(verticalScrollBar(),&QScrollBar::valueChanged,frozen_->verticalScrollBar(),&QScrollBar::setValue);
    connect(horizontalHeader(),&QHeaderView::sectionResized,this,[this](int column,int,int width){
        if(column==Catalog::Name){frozen_->setColumnWidth(column,width);updateFrozenColumn();}
    });
    connect(frozen_->horizontalHeader(),&QHeaderView::sectionResized,this,[this](int column,int,int width){if(column==Catalog::Name)setColumnWidth(column,width);});
    connect(horizontalHeader(),&QHeaderView::geometriesChanged,this,&FileTableView::updateFrozenColumn);
    connect(verticalHeader(),&QHeaderView::geometriesChanged,this,[this]{
        frozen_->verticalHeader()->setDefaultSectionSize(verticalHeader()->defaultSectionSize());
        updateFrozenColumn();
    });
    connect(verticalHeader(),&QHeaderView::sectionResized,this,[this](int row,int,int height){frozen_->setRowHeight(row,height);});
    frozen_->horizontalHeader()->setSortIndicatorShown(true);
    frozen_->horizontalHeader()->setSectionsClickable(true);
    connect(frozen_->horizontalHeader(),&QHeaderView::sectionClicked,this,[this](int column){
        const auto order=horizontalHeader()->sortIndicatorSection()==column&&horizontalHeader()->sortIndicatorOrder()==Qt::AscendingOrder?Qt::DescendingOrder:Qt::AscendingOrder;
        sortByColumn(column,order);
    });
    connect(horizontalHeader(),&QHeaderView::sortIndicatorChanged,frozen_->horizontalHeader(),&QHeaderView::setSortIndicator);
    connect(verticalScrollBar(),&QScrollBar::valueChanged,this,[this]{ThumbnailFrame frame(this);});
}
void FileTableView::setReorderEnabled(bool enabled) {reorder_->setEnabled(enabled);}
void FileTableView::setModel(QAbstractItemModel* model) {
    QTableView::setModel(model);frozen_->setModel(model);
    frozen_->setSelectionModel(selectionModel());
    if(model)for(int column=1;column<model->columnCount();++column)frozen_->hideColumn(column);
    updateFrozenColumn();
}
void FileTableView::setSelectionModel(QItemSelectionModel* selection) {
    QTableView::setSelectionModel(selection);if(frozen_->model()==model())frozen_->setSelectionModel(selection);
}
void FileTableView::updateFrozenColumn() {
    frozen_->verticalHeader()->setDefaultSectionSize(verticalHeader()->defaultSectionSize());
    frozen_->setGeometry(viewport()->x(),frameWidth(),std::min(columnWidth(Catalog::Name),viewport()->width()),viewport()->height()+horizontalHeader()->height());
    frozen_->setColumnWidth(Catalog::Name,columnWidth(Catalog::Name));
    frozen_->setIconSize(iconSize());
    frozen_->verticalScrollBar()->setValue(verticalScrollBar()->value());
    frozen_->setVisible(model()&&!isColumnHidden(Catalog::Name));frozen_->raise();
}
void FileTableView::resizeEvent(QResizeEvent* event){QTableView::resizeEvent(event);updateFrozenColumn();}
QRect FileTableView::visualRect(const QModelIndex& index) const {
    return index.column()==Catalog::Name?frozen_->visualRect(index):QTableView::visualRect(index);
}
QModelIndex FileTableView::indexAt(const QPoint& point) const {
    return point.x()<frozen_->width()?frozen_->indexAt(point):QTableView::indexAt(point);
}
void FileTableView::scrollTo(const QModelIndex& index,ScrollHint hint) {
    const int horizontal=horizontalScrollBar()->value();
    QTableView::scrollTo(index,hint);
    if(index.column()==Catalog::Name)horizontalScrollBar()->setValue(horizontal);
    else if(index.isValid()) {
        const int left=QTableView::visualRect(index).left();
        if(left<frozen_->width())horizontalScrollBar()->setValue(horizontalScrollBar()->value()+left-frozen_->width());
    }
}
bool FileTableView::eventFilter(QObject* object,QEvent* event) {
    // Both viewports have the same origin. Route input through the main
    // view so focus, shortcuts, menus, and row selection keep one owner.
    if(object==frozen_->viewport()) {
        switch(event->type()) {
        case QEvent::MouseButtonPress:case QEvent::MouseButtonRelease:case QEvent::MouseButtonDblClick:
        case QEvent::MouseMove:case QEvent::ContextMenu:case QEvent::Wheel:
        case QEvent::DragEnter:case QEvent::DragMove:case QEvent::Drop:
            QApplication::sendEvent(viewport(),event);return true;
        default:break;
        }
    }
    return QTableView::eventFilter(object,event);
}
void FileTableView::setSmoothScrolling(bool enabled){smooth_=enabled;if(!enabled&&scrollAnimation_)scrollAnimation_->stop();}
void FileTableView::setFillThumbnails(bool fill){
    static_cast<TableThumbnailDelegate*>(itemDelegate())->fill=fill;
    static_cast<TableThumbnailDelegate*>(frozen_->itemDelegate())->fill=fill;
    viewport()->update();frozen_->viewport()->update();
}
void FileTableView::wheelEvent(QWheelEvent* e){if(!scrollWheel(this,e,smooth_,scrollAnimation_,wheelRemainder_))QTableView::wheelEvent(e);}
void FileTableView::paintEvent(QPaintEvent* e){updateFrozenColumn();ThumbnailFrame frame(this);QTableView::paintEvent(e);}
void FileTableView::hideEvent(QHideEvent* e){QTableView::hideEvent(e);ThumbnailFrame frame(this,true);if(scrollAnimation_)scrollAnimation_->stop();}
void FileTableView::dragEnterEvent(QDragEnterEvent* e){if(e->mimeData()->hasUrls())e->acceptProposedAction();else e->ignore();}
void FileTableView::dragMoveEvent(QDragMoveEvent* e){if(e->mimeData()->hasUrls())e->acceptProposedAction();else e->ignore();}
void FileTableView::dropEvent(QDropEvent* e){if(e->mimeData()->hasUrls()){emit pathsDropped(paths(e->mimeData()));e->acceptProposedAction();}}
QSize ThumbnailDelegate::sizeHint(const QStyleOptionViewItem& option,const QModelIndex& index) const {
    if(grid)return QSize(edge+30,thumbnailHeight()+94);
    const auto* view=qobject_cast<const QAbstractItemView*>(option.widget);
    const int width=view?std::max(1,view->viewport()->width()-10):std::max(240,option.rect.width());
    const int minimum=std::clamp(edge/2+20,52,156);
    const int thumb=std::min(minimum-16,edge);
    auto font=option.font;font.setBold(false);font.setPointSizeF(std::max(8.0,font.pointSizeF()-1));
    const int height=QFontMetrics(font).boundingRect(QRect(0,0,std::max(1,width-thumb-36),100000),Qt::TextWordWrap|Qt::TextWrapAnywhere,index.data(Catalog::DetailsRole).toString()).height();
    return QSize(width,std::max(minimum,height+62));
}
void ThumbnailDelegate::paint(QPainter* painter,const QStyleOptionViewItem& option,const QModelIndex& index) const {
    painter->save();painter->setRenderHint(QPainter::Antialiasing);
    const bool selected=option.state&QStyle::State_Selected;
    const bool showActions=grid&&cardActions;
    const bool showTiming=showActions&&cardTimingVisible&&!index.data(Catalog::VideoRole).toBool();
    const QRect tile=option.rect.adjusted(grid?5:2,grid?5:2,grid?-5:-2,grid?-5:-2);
    painter->setPen(selected?QPen(QColor("#2e8069"),2):QPen(option.palette.mid().color(),1));
    painter->setBrush(selected?option.palette.highlight().color():option.palette.base().color());painter->drawRoundedRect(tile,7,7);
    const int thumbEdge=grid?edge:std::min(std::clamp(edge/2+20,52,156)-16,edge);
    QRect thumb=grid?QRect(tile.left()+10,tile.top()+8,tile.width()-20,thumbnailHeight()):QRect(tile.left()+8,tile.top()+6,thumbEdge,thumbEdge);
    painter->fillRect(thumb,option.palette.alternateBase().color());
    const auto icon=qvariant_cast<QIcon>(index.data(Catalog::ThumbnailRole));
    if(!icon.isNull())paintThumbnail(painter,thumb,icon,fill);
    else{painter->setPen(QColor("#88958f"));painter->drawText(thumb,Qt::AlignCenter,index.siblingAtColumn(Catalog::Format).data().toString());}
    if(index.data(Catalog::VideoRole).toBool()) {
        const QRect badge(thumb.left()+4,thumb.bottom()-23,20,20);
        painter->setPen(Qt::NoPen);painter->setBrush(option.palette.base());painter->drawRoundedRect(badge,4,4);
        const auto* style=option.widget?option.widget->style():QApplication::style();
        style->standardIcon(QStyle::SP_MediaPlay).paint(painter,badge.adjusted(3,3,-3,-3));
    }
    QRect text=grid?QRect(tile.left()+10,thumb.bottom()+8,tile.width()-20,20):QRect(thumb.right()+14,tile.top()+8,tile.width()-thumb.width()-32,20);
    painter->setPen(option.palette.text().color());QFont font=option.font;font.setBold(true);painter->setFont(font);
    painter->drawText(text,Qt::AlignVCenter,painter->fontMetrics().elidedText(index.data().toString(),Qt::ElideMiddle,text.width()));
    font.setBold(false);font.setPointSizeF(std::max(8.0,font.pointSizeF()-1));painter->setFont(font);painter->setPen(option.palette.color(QPalette::PlaceholderText));
    text.translate(0,21);
    const auto description=index.data(grid?Catalog::SummaryRole:Catalog::DetailsRole).toString();
    if(grid)painter->drawText(text,Qt::AlignVCenter,painter->fontMetrics().elidedText(description,Qt::ElideRight,text.width()));
    else {
        text.setHeight(std::max(1,tile.bottom()-text.top()-26));
        painter->drawText(text,Qt::AlignTop|Qt::TextWordWrap|Qt::TextWrapAnywhere,description);
    }
    if(grid||tile.height()>75){
        if(grid)text.translate(0,19);else text=QRect(text.left(),text.bottom()+3,text.width(),20);
        const QString state=index.siblingAtColumn(Catalog::Status).data().toString();
        painter->setPen((state=="Failed"||state.startsWith("Failed · "))?QColor("#ad3434"):state=="Done"?QColor("#26755e"):option.palette.color(QPalette::PlaceholderText));
        if(showActions) {
            text.setRight((showTiming?cardTimingRect(option.rect):cardCopyRect(option.rect)).left()-4);
            painter->drawText(text,Qt::AlignVCenter,painter->fontMetrics().elidedText(state,Qt::ElideRight,text.width()));
        } else painter->drawText(text,Qt::AlignVCenter,state);
    }
    if(option.state&QStyle::State_HasFocus){painter->setPen(QPen(QColor("#2e8069"),1,Qt::DotLine));painter->setBrush(Qt::NoBrush);painter->drawRoundedRect(tile.adjusted(4,4,-4,-4),5,5);}
    painter->restore();
    if(showTiming)paintedTimingCards.insert(index);
    if(showActions) {
        QStyleOptionButton button;
        button.rect=cardCopyRect(option.rect);
        button.palette=option.palette;
        button.state=QStyle::State_Enabled|QStyle::State_Raised;
        const auto* style=option.widget?option.widget->style():QApplication::style();
        style->drawControl(QStyle::CE_PushButton,&button,painter,option.widget);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(option.palette.buttonText().color(),1.2));
        painter->setBrush(Qt::NoBrush);
        painter->translate(QRectF(button.rect).center());
        const QPointF back[]={{-6,2},{-6,-6},{2,-6},{2,-4}};
        painter->drawPolyline(back,4);
        painter->drawRoundedRect(QRectF(-3,-3,9,9),1,1);
        painter->restore();
    }
}
}
