#include "window.hpp"
#include "views.hpp"
#include "style.hpp"
#include "updater.hpp"
#include "output_capture.hpp"
#include "video_frame.hpp"
#include "tone_preview.hpp"
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTextCursor>
#include <QScrollBar>
#include "settings.hpp"
#include <QStyleHints>
#include <QStyle>
#include <QStyleOption>
#include <QPainter>
#include <QMenu>
#include <QClipboard>
#include <QButtonGroup>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSaveFile>
#include <QToolButton>
#include <QFile>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateEdit>
#include <QDialog>
#include <QDir>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QFormLayout>
#include <QGroupBox>
#include <QGridLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QShortcut>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <stdexcept>

namespace jxrc::gui {
namespace {
constexpr int VideoTab = 6;

bool isHdrTarget(Target target) {
    return target!=Target::jpeg&&target!=Target::jxl&&target!=Target::avif&&target!=Target::png&&target!=Target::webp;
}
Target sdrEquivalent(Target target) {
    switch(target) {
    case Target::jpeg_gainmap:return Target::jpeg;
    case Target::png_hdr:case Target::png_hlg:return Target::png;
    case Target::avif_pq:case Target::avif_gainmap:case Target::avif_hlg:return Target::avif;
    default:return Target::jxl;
    }
}

QStringList imagePaths(QStringList paths) {
    paths.erase(std::remove_if(paths.begin(),paths.end(),supportedVideoFile),paths.end());
    return paths;
}

class LibrarySelectionModel final : public QItemSelectionModel {
public:
    using QItemSelectionModel::QItemSelectionModel;
    using QItemSelectionModel::select;
    std::function<void()> selectionReplaced;
    void select(const QItemSelection& selection, SelectionFlags command) override {
        QItemSelectionModel::select(selection,command);
        if(command.testFlag(Clear)&&selectionReplaced)selectionReplaced();
    }
};

class ToolbarSeparator : public QWidget {
public:
    ToolbarSeparator(){setFixedWidth(8);setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Expanding);}
protected:
    void paintEvent(QPaintEvent*) override {QStyleOption option;option.initFrom(this);option.state|=QStyle::State_Horizontal;QPainter painter(this);style()->drawPrimitive(QStyle::PE_IndicatorToolBarSeparator,&option,&painter,this);}
};
// Use the same InstantPopup behavior as Recent folders, while drawing the
// regular push-button control used by the neighboring actions.
class PopupButton : public QToolButton {
protected:
    mutable QPushButton appearance_;
    void syncAppearance() const {appearance_.setText(text());appearance_.setIcon(icon());appearance_.setIconSize(iconSize());}
    QStyleOptionButton buttonOption() const {
        QStyleOptionButton option;option.initFrom(this);option.text=text();option.icon=icon();option.iconSize=iconSize();
        if(isDown())option.state|=QStyle::State_Sunken;else option.state|=QStyle::State_Raised;
        if(isChecked()||property("linkedSelection").toBool())option.state|=QStyle::State_On;
        return option;
    }
public:
    PopupButton():appearance_(this){appearance_.hide();setSizePolicy(QSizePolicy::Minimum,QSizePolicy::Fixed);setPopupMode(QToolButton::InstantPopup);setToolButtonStyle(Qt::ToolButtonTextOnly);setProperty("pushAppearance",true);}
    // Measure and paint through an actual QPushButton so Qt's macOS and
    // stylesheet paths do not apply tool-button metrics to a push-button option.
    QSize sizeHint() const override {syncAppearance();return appearance_.sizeHint();}
    QSize minimumSizeHint() const override {return sizeHint();}
protected:
    void paintEvent(QPaintEvent*) override {auto option=buttonOption();QPainter painter(this);style()->drawControl(QStyle::CE_PushButton,&option,&painter,&appearance_);}
};
class JobButton : public PopupButton {
    QPushButton* reference_;
    QTimer timer_;
    QString lastText_;
    int offset_=0;
    int widthLimit() const {return 3*(reference_->isVisible()?reference_->width():reference_->sizeHint().width());}
    void matchWidth() {setMaximumWidth(widthLimit());updateGeometry();update();}
public:
    explicit JobButton(QPushButton* reference):reference_(reference) {
        appearance_.setProperty("collectionTab",true);
        setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
        reference_->installEventFilter(this);matchWidth();timer_.setInterval(30);
        connect(&timer_,&QTimer::timeout,this,[this]{++offset_;update();});
    }
    QSize sizeHint() const override {auto size=PopupButton::sizeHint();size.setWidth(std::min(size.width(),widthLimit()));return size;}
    QSize minimumSizeHint() const override {return sizeHint();}
protected:
    bool eventFilter(QObject* object,QEvent* event) override {
        if(object==reference_&&(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::Hide||event->type()==QEvent::FontChange||event->type()==QEvent::StyleChange))matchWidth();
        return PopupButton::eventFilter(object,event);
    }
    void hideEvent(QHideEvent* event) override {timer_.stop();offset_=0;PopupButton::hideEvent(event);}
    void paintEvent(QPaintEvent* event) override {
        syncAppearance();auto option=buttonOption();

        const auto content=style()->subElementRect(QStyle::SE_PushButtonContents,&option,&appearance_);
        const int textWidth=fontMetrics().size(Qt::TextShowMnemonic,text()).width();
        if(lastText_!=text()){lastText_=text();offset_=0;}
        if(textWidth<=content.width()) {timer_.stop();offset_=0;PopupButton::paintEvent(event);return;}
        if(!timer_.isActive()&&isVisible())timer_.start();
        const int cycle=textWidth+std::max(24,fontMetrics().horizontalAdvance("   "));
        offset_%=cycle;
        QPainter painter(this);auto chrome=option;chrome.text.clear();style()->drawControl(QStyle::CE_PushButton,&chrome,&painter,&appearance_);
        painter.setClipRect(content);
        for(int x=content.left()-offset_;x<content.right();x+=cycle) {
            option.rect=QRect(x,content.top(),textWidth,content.height());
            style()->drawControl(QStyle::CE_PushButtonLabel,&option,&painter,&appearance_);
        }
    }
};
class OutputTargetList : public QListWidget {
    void fitRows() {
        int height=2*frameWidth();for(int row=0;row<count();++row)height+=sizeHintForRow(row);
        setFixedHeight(height);
    }
protected:
    void showEvent(QShowEvent* event) override {QListWidget::showEvent(event);fitRows();}
    void changeEvent(QEvent* event) override {
        QListWidget::changeEvent(event);
        if(event->type()==QEvent::FontChange||event->type()==QEvent::StyleChange)fitRows();
    }
};
const QStringList aspectNames={"16:9","4:3","1:1","9:16 (portrait)","3:4 (portrait)"};
const double aspectRatios[]={16.0/9,4.0/3,1,9.0/16,3.0/4};
class SidebarLayout : public QGridLayout {
    QWidget* pageStack_;
public:
    SidebarLayout(QWidget* parent,QWidget* pageStack):QGridLayout(parent),pageStack_(pageStack) {
        setContentsMargins(0,0,0,0);
        setHorizontalSpacing(0);
        setColumnStretch(1,1);
        pageStack_->installEventFilter(this);
    }
protected:
    bool eventFilter(QObject* object,QEvent* event) override {
        if(object==pageStack_&&(event->type()==QEvent::Move||event->type()==QEvent::Resize||event->type()==QEvent::Show)) {
            // Match the tab frame insets without feeding the pane width back into the splitter.
            const auto page=pageStack_->geometry();
            const int left=page.left(),right=pageStack_->parentWidget()->width()-page.right()-1;
            if(columnMinimumWidth(0)!=left)setColumnMinimumWidth(0,left);
            if(columnMinimumWidth(2)!=right)setColumnMinimumWidth(2,right);
        }
        return QGridLayout::eventFilter(object,event);
    }
};
class HeightMatchedButton : public QPushButton {
    QWidget* reference_;
    void matchHeight() {
        const int height=reference_->isVisible()?reference_->height():reference_->sizeHint().height();
        setFixedHeight(height);
    }
public:
    HeightMatchedButton(const QString& text,QWidget* reference)
        :QPushButton(text),reference_(reference) {
        reference_->ensurePolished();reference_->installEventFilter(this);matchHeight();
    }
protected:
    bool eventFilter(QObject* object,QEvent* event) override {
        if(object==reference_&&(event->type()==QEvent::Resize||event->type()==QEvent::Show||
            event->type()==QEvent::StyleChange||event->type()==QEvent::FontChange))matchHeight();
        return QPushButton::eventFilter(object,event);
    }
};
class FloatingClearButton : public QPushButton {
    QPlainTextEdit* edit_;
    void anchor(){adjustSize();const auto rect=edit_->viewport()->geometry();move(rect.right()-width()-7,rect.top()+8);raise();}
public:
    explicit FloatingClearButton(QPlainTextEdit* edit):QPushButton("Clear",edit),edit_(edit){edit->installEventFilter(this);edit->viewport()->installEventFilter(this);anchor();}
protected:
    bool eventFilter(QObject* object,QEvent* event) override {if(event->type()==QEvent::Resize||event->type()==QEvent::Show||event->type()==QEvent::StyleChange)anchor();return QPushButton::eventFilter(object,event);}
};
QComboBox* combo(const QStringList& values,const char* name,QWidget* parent=nullptr) {auto* w=new QComboBox(parent);w->addItems(values);w->setObjectName(name);return w;}
QSpinBox* spin(int low,int high,int initial,const char* name) {auto* w=new QSpinBox;w->setRange(low,high);w->setValue(initial);w->setObjectName(name);w->setKeyboardTracking(false);return w;}
const char* settingProperty(QWidget* widget);
constexpr int quickJobLimit=5;
QDoubleSpinBox* real(double low,double high,double initial,double step,const char* name) {auto* w=new QDoubleSpinBox;w->setRange(low,high);w->setDecimals(2);w->setSingleStep(step);w->setValue(initial);w->setObjectName(name);w->setKeyboardTracking(false);return w;}
QWidget* sliderInput(QDoubleSpinBox* input,const char* name) {
    auto* row=new QWidget;auto* layout=new QHBoxLayout(row);layout->setContentsMargins(0,0,0,0);
    auto* slider=new QSlider(Qt::Horizontal);slider->setObjectName(name);
    slider->setRange(qRound(input->minimum()*100),qRound(input->maximum()*100));slider->setValue(qRound(input->value()*100));
    slider->setSingleStep(qRound(input->singleStep()*100));layout->addWidget(slider,1);layout->addWidget(input);
    QObject::connect(slider,&QSlider::valueChanged,input,[input](int value){input->setValue(value/100.);});
    QObject::connect(input,&QDoubleSpinBox::valueChanged,slider,[slider](double value){slider->setValue(qRound(value*100));});
    return row;
}
QCheckBox* check(const QString& text,const char* name,bool initial=false) {auto* w=new QCheckBox(text);w->setObjectName(name);w->setChecked(initial);return w;}
QString quotedSearchValue(QString value) {value.replace('\\',"\\\\");value.replace('"',"\\\"");return "\""+value+"\"";}
QStringList urlPaths(const QMimeData* mime) {QStringList out;for(const auto& url:mime->urls())if(url.isLocalFile())out<<url.toLocalFile();return out;}
}
MainWindow::MainWindow(QWidget* parent):QMainWindow(parent),catalog_(new Catalog(this)),proxy_(new CatalogFilter(this)),queue_(new ConversionQueue(this)) {
    OutputCapture::instance();
    routingWorkers_.setMaxThreadCount(1);
    setWindowTitle("JXRConverter v" + QString::fromStdString(jxrc::version()));setObjectName("converterWindow");resize(1440,920);setMinimumSize(980,640);setAcceptDrops(true);
    proxy_->setSourceModel(catalog_);proxy_->sort(Catalog::Name);
    // Register structural guards before the view selection model, whose own
    // removal handlers emit selectionChanged as filtered rows disappear.
    connect(proxy_,&QAbstractItemModel::rowsAboutToBeRemoved,this,[this]{++selectionModelChanges_;});
    connect(proxy_,&QAbstractItemModel::modelAboutToBeReset,this,[this]{++selectionModelChanges_;});
    connect(proxy_,&QAbstractItemModel::layoutAboutToBeChanged,this,[this]{++selectionModelChanges_;});
    auto* librarySelection=new LibrarySelectionModel(proxy_,this);
    selection_=librarySelection;
    auto modelChanged=[this]{--selectionModelChanges_;QTimer::singleShot(0,this,&MainWindow::syncSelection);};
    connect(proxy_,&QAbstractItemModel::rowsRemoved,this,modelChanged);
    connect(proxy_,&QAbstractItemModel::modelReset,this,modelChanged);
    connect(proxy_,&QAbstractItemModel::layoutChanged,this,modelChanged);
    catalog_->setBackgroundMetadata(false);
    auto* toolbar=addToolBar("Library");toolbar->setMovable(false);
    auto* files=toolbar->addAction("Add files…");connect(files,&QAction::triggered,this,[this]{addPaths(QFileDialog::getOpenFileNames(this,"Add images and videos",{},
        "Images and videos (*.exr *.hdr *.rgbe *.xyze *.pic *.pfm *.png *.apng *.webp *.awebp *.tif *.tiff *.bmp *.gif *.jpg *.jpeg *.avif *.heic *.heif *.heics *.heifs *.hif *.jxl *.jxr *.wdp *.hdp *.dng *.cr2 *.cr3 *.nef *.arw *.raf *.rw2 *.orf *.pef *.raw "+
        videoFilePatterns()+");;All files (*)"));});
    auto* folder=toolbar->addAction("Open folder…");connect(folder,&QAction::triggered,this,[this]{const auto path=QFileDialog::getExistingDirectory(this,"Open media folder");if(!path.isEmpty())addPaths({path});});
    loadHistory();
    auto* recent=new QToolButton;recent->setObjectName("recentFolders");recent->setText("Recent folders");recent->setPopupMode(QToolButton::InstantPopup);auto* recentMenu=new QMenu(recent);recent->setMenu(recentMenu);toolbar->addWidget(recent);
    connect(recentMenu,&QMenu::aboutToShow,this,[this,recentMenu]{recentMenu->clear();for(const auto& path:recentFolders_){auto* action=recentMenu->addAction(path);connect(action,&QAction::triggered,this,[this,path]{addPaths({path});});}
        auto* filesMenu=recentMenu->addMenu("Recent dropped files");for(const auto& path:recentFiles_){auto* action=filesMenu->addAction(path);connect(action,&QAction::triggered,this,[this,path]{addPaths({path});});}
    });
    loadFolder_=check("Load last folder","loadLastFolder");loadFiles_=check("Load last files","loadLastFiles");toolbar->addWidget(loadFolder_);toolbar->addWidget(loadFiles_);
    loadJobs_=check("Load jobs","loadPreviousJobs");loadJobs_->setToolTip("Restore saved job lists on startup. Job images load only when you select a job.");toolbar->addWidget(loadJobs_);
    loadFilters_=check("Load filters","loadFilters");loadFilters_->setToolTip("Restore saved search and image filters at startup. Off starts with no search or image filters.");toolbar->addWidget(loadFilters_);
    clearJobs_=toolbar->addAction("Clear jobs");clearJobs_->setObjectName("clearJobs");clearJobs_->setToolTip("Clear saved jobs and reset job numbering. Images already in the library stay available.");connect(clearJobs_,&QAction::triggered,this,&MainWindow::clearJobs);
    auto* clearHistory=toolbar->addAction("Clear history");connect(clearHistory,&QAction::triggered,this,[this]{recentFolders_.clear();recentOutputFolders_.clear();recentFiles_.clear();lastFiles_.clear();saveHistory();});
    recursive_=check("Include subfolders","recursive",true);toolbar->addWidget(recursive_);
    includeVideos_=check("Include videos","includeVideos",true);includeVideos_->setToolTip("Include videos when importing folders");toolbar->addWidget(includeVideos_);
    toolbar->addSeparator();wheelChanges_=check("Wheel changes controls","wheelChanges");
    wheelChanges_->setToolTip("Allow the mouse wheel to change dropdowns, numeric inputs and sliders. Off lets you scroll past controls without changing settings. The Jobs button always allows wheel navigation.");toolbar->addWidget(wheelChanges_);
    checkUpdates_=check("Check for updates","checkForUpdates",true);checkUpdates_->setToolTip("Check at startup and on every hour. Updates are installed only when you click Update.");toolbar->addWidget(checkUpdates_);
    auto* splitter=new QSplitter;setCentralWidget(splitter);
    auto* browser=new QWidget;auto* layout=new QVBoxLayout(browser);layout->setContentsMargins(16,0,16,10);layout->setSpacing(10);
    searchRow_=new QWidget;searchRow_->setObjectName("searchRow");
    auto* searchLayout=new QHBoxLayout(searchRow_);searchLayout->setContentsMargins(0,0,0,0);
    search_=new QLineEdit;search_->setObjectName("search");search_->setPlaceholderText("Search files and metadata · press Enter");search_->setClearButtonEnabled(true);
    auto* searchButton=new QPushButton("Search");searchLayout->addWidget(search_,1);searchLayout->addWidget(searchButton);layout->addWidget(searchRow_);
    connect(search_,&QLineEdit::returnPressed,this,&MainWindow::applySearch);connect(searchButton,&QPushButton::clicked,this,&MainWindow::applySearch);
    connect(search_,&QLineEdit::textChanged,this,[this](const QString& text){if(text.isEmpty())applySearch();});
    auto* filters=new QHBoxLayout;instant_=new QLineEdit;instant_->setObjectName("instantFilter");instant_->setPlaceholderText("Instant filename filter…");instant_->setClearButtonEnabled(true);filters->addWidget(instant_,1);
    instant_->setToolTip("Match filename substrings or use $img for still images, $vid for videos and $gif for animated image formats. Use parentheses to group && and || expressions. Prefix a term with ! to exclude it.");
    metadataFilters_=check("Filters","metadataFilters");filters->addWidget(metadataFilters_);
    today_=check("Today","todayFilter");today_->setToolTip("Image date is today: EXIF date, falling back to file modification date, then creation date.");filters->addWidget(today_);
    format_=new QLineEdit;format_->setObjectName("formatFilter");format_->setPlaceholderText("e.g. jpg, avif, raw");format_->setClearButtonEnabled(true);
    format_->setToolTip("Enter one or more formats/extensions separated by commas or spaces. JPEG/JPG and RAW camera extensions are supported.");
    layout->addLayout(filters);
    auto* advanced=new QGroupBox("Filters");auto* advancedLayout=new QHBoxLayout(advanced);advancedLayout->setSizeConstraint(QLayout::SetMinimumSize);
    auto* types=new QHBoxLayout;types->addWidget(new QLabel("Format"));types->addWidget(format_);range_=combo({"All ranges","SDR","HDR","RAW"},"rangeFilter");types->addWidget(range_);advancedLayout->addLayout(types);
    auto* imageLimits=new QHBoxLayout;advancedLayout->addLayout(imageLimits);
    minImageEdge_=spin(0,100000,0,"minImageEdge");minImageEdge_->setPrefix("Max edge ≥ ");minImageEdge_->setSuffix(" px");minImageEdge_->setSpecialValueText("Any max edge");
    minImageEdge_->setToolTip("Minimum longest edge, independent of portrait/landscape. Combined with the minimum MP filter; both must match.");
    megapixels_=real(0,1000,0,1,"minMegapixels");megapixels_->setSuffix(" MP+");megapixels_->setSpecialValueText("Any MP");
    for(auto* w:QList<QWidget*>{minImageEdge_,megapixels_}){w->ensurePolished();w->setMinimumWidth(w->sizeHint().width());imageLimits->addWidget(w);}
    auto* filterScroll=new QScrollArea;filterScroll->setObjectName("metadataFilterScroll");filterScroll->setWidgetResizable(true);filterScroll->setFrameShape(QFrame::NoFrame);filterScroll->setWidget(advanced);filterScroll->setFixedHeight(90);layout->addWidget(filterScroll);
    metadataFilterPanel_=filterScroll;
    auto* dates=new QHBoxLayout;advancedLayout->addLayout(dates);dateEnabled_=check("Capture date","dateFilter");dateFrom_=new QDateEdit(QDate::currentDate().addDays(-1));dateTo_=new QDateEdit(QDate::currentDate());dateFrom_->setObjectName("dateFrom");dateTo_->setObjectName("dateTo");
    for(auto* date:{dateFrom_,dateTo_}){date->setDisplayFormat("yyyy-MM-dd");date->setCalendarPopup(true);date->setEnabled(false);}
    dates->addWidget(dateEnabled_);dates->addWidget(dateFrom_);dates->addWidget(new QLabel("to"));dates->addWidget(dateTo_);
    auto* reset=new QPushButton("Reset filters");filters->addWidget(reset);dates->addStretch();
    auto* viewControls=new QWidget;auto* viewBar=new QHBoxLayout(viewControls);viewBar->setContentsMargins(0,0,0,0);
    viewMode_=new QButtonGroup(this);viewMode_->setObjectName("viewMode");viewMode_->setExclusive(true);
    const QStringList viewNames={"Grid","List","Details"};for(int i=0;i<viewNames.size();++i){auto* button=new QPushButton(viewNames[i]);button->setCheckable(true);viewMode_->addButton(button,i);viewBar->addWidget(button);}viewMode_->button(0)->setChecked(true);sort_=new QComboBox;sort_->setObjectName("sortField");
    const int sortColumns[]={Catalog::Name,Catalog::Modified,Catalog::Created,Catalog::Size,Catalog::Format,
        Catalog::Dimensions,Catalog::Width,Catalog::Height,Catalog::MaxEdge,Catalog::Megapixels,Catalog::AspectRatio,Catalog::Path,
        Catalog::Transfer,Catalog::Primaries,Catalog::Bits,Catalog::Hdr,Catalog::Gainmap,Catalog::Raw,
        Catalog::Status,Catalog::Error,Catalog::MetadataWarning,Catalog::Captured,Catalog::ExifDate,
        Catalog::Camera,Catalog::Lens,Catalog::Iso,Catalog::Aperture,Catalog::Shutter,Catalog::Focal};
    for(const int col:sortColumns)sort_->addItem(catalog_->headerData(col,Qt::Horizontal,Qt::DisplayRole).toString(),col);
    auto* direction=new QPushButton("Ascending");direction->setObjectName("sortDirection");viewBar->addWidget(new QLabel("Sort"));viewBar->addWidget(sort_);viewBar->addWidget(direction);viewBar->addStretch();
    smoothScrolling_=new QCheckBox("Smooth scrolling");smoothScrolling_->setObjectName("smoothScrolling");
    smoothScrolling_->setToolTip("Animate scrolling in the image grid, list and details views.");viewBar->addWidget(smoothScrolling_);
    autoAspect_=check("Auto","autoThumbnailAspect",true);autoAspect_->setToolTip("Sample up to three files in the first visible row after import finishes and while scrolling. Use the most common shape, breaking ties with the first file.");viewBar->addWidget(autoAspect_);
    portraitAspect_=check("Portrait","portraitThumbnailAspect");portraitAspect_->setToolTip("Allow Auto to choose portrait cells. Off limits automatic cell shapes to landscape or 1:1; manual ratio choices remain available.");viewBar->addWidget(portraitAspect_);
    thumbnailAspect_=new PopupButton;thumbnailAspect_->setObjectName("thumbnailAspect");thumbnailAspect_->setText("1:1");
    auto* aspectMenu=new QMenu(thumbnailAspect_);thumbnailAspect_->setMenu(aspectMenu);auto* aspectActions=new QActionGroup(this);aspectActions->setExclusive(true);
    for(int i=0;i<aspectNames.size();++i){auto* action=aspectMenu->addAction(aspectNames[i]);action->setData(i);action->setCheckable(true);action->setChecked(i==aspectIndex_);aspectActions->addAction(action);connect(action,&QAction::triggered,this,[this,i]{setThumbnailAspect(i);});}
    thumbnailAspect_->setToolTip("Thumbnail cell aspect ratio; images retain their original proportions");viewBar->addWidget(thumbnailAspect_);

    aspectTimer_=new QTimer(this);aspectTimer_->setSingleShot(true);aspectTimer_->setInterval(50);connect(aspectTimer_,&QTimer::timeout,this,&MainWindow::updateAutoThumbnailAspect);
    thumbnailFit_=new QPushButton("Fit");thumbnailFit_->setObjectName("thumbnailFit");thumbnailFit_->setCheckable(true);
    thumbnailFit_->setToolTip("Fit shows the whole image. Fill crops the image to fill its thumbnail cell. Click to switch.");viewBar->addWidget(thumbnailFit_);
    size_=new QSlider(Qt::Horizontal);size_->setObjectName("thumbnailSize");size_->setRange(100,500);size_->setSingleStep(10);size_->setPageStep(10);size_->setValue(200);size_->setFixedWidth(100);
    auto* sizeLabel=new QLabel("Minimum size");sizeLabel->setObjectName("thumbnailSizeLabel");sizeLabel->setBuddy(size_);viewBar->addWidget(sizeLabel);
    size_->setToolTip("Minimum grid cell width in dp (100–500). Like LocalViewer, columns adapt to this minimum plus fixed gaps, and cells stretch evenly to fill the available width.");viewBar->addWidget(size_,0,Qt::AlignVCenter);
    auto* sizeValue=new QLabel("200 dp");sizeValue->setObjectName("thumbnailSizeValue");sizeValue->setMinimumWidth(48);sizeValue->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Preferred);viewBar->addWidget(sizeValue);
    connect(size_,&QSlider::valueChanged,this,[this,sizeValue](int value){const int snapped=((value+5)/10)*10;if(value!=snapped){size_->setValue(snapped);return;}sizeValue->setText(QString::number(value)+" dp");});
    auto* viewScroll=new QScrollArea;viewScroll->setObjectName("libraryViewScroll");viewScroll->setFrameShape(QFrame::NoFrame);viewScroll->setWidgetResizable(true);
    viewScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);viewScroll->setWidget(viewControls);
    layout->addWidget(viewScroll);
    views_=new QStackedWidget;list_=new FileListView;table_=new FileTableView;delegate_=new ThumbnailDelegate(list_);list_->setItemDelegate(delegate_);
    list_->setModel(proxy_);table_->setModel(proxy_);list_->setSelectionModel(selection_);table_->setSelectionModel(selection_);
    browserScrollTimer_=new QTimer(this);browserScrollTimer_->setSingleShot(true);
    connect(browserScrollTimer_,&QTimer::timeout,this,&MainWindow::applyBrowserScroll);
    connect(list_,&FileListView::layoutProgressed,this,[this] {
        if(restoringBrowserScroll_&&scrollView_==list_&&!browserScrollTimer_->isActive())browserScrollTimer_->start();
    });
    table_->verticalHeader()->hide();table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);table_->setColumnWidth(Catalog::Name,260);table_->setColumnWidth(Catalog::Camera,190);for(int column:{Catalog::Captured,Catalog::Created,Catalog::Modified,Catalog::ExifDate})table_->setColumnWidth(column,170);for(int column:{Catalog::Path,Catalog::Error,Catalog::MetadataWarning})table_->setColumnWidth(column,300);table_->sortByColumn(Catalog::Name,Qt::AscendingOrder);
    detailColumnsTimer_=new QTimer(this);detailColumnsTimer_->setSingleShot(true);detailColumnsTimer_->setInterval(30);
    connect(detailColumnsTimer_,&QTimer::timeout,this,&MainWindow::updateDetailColumns);
    const auto scheduleDetailColumns=[this]{if(!detailColumnsTimer_->isActive())detailColumnsTimer_->start();};
    connect(catalog_,&QAbstractItemModel::rowsInserted,this,scheduleDetailColumns);
    connect(catalog_,&QAbstractItemModel::rowsRemoved,this,scheduleDetailColumns);
    connect(catalog_,&QAbstractItemModel::modelReset,this,scheduleDetailColumns);
    connect(catalog_,&QAbstractItemModel::dataChanged,this,scheduleDetailColumns);
    views_->addWidget(list_);views_->addWidget(table_);layout->addWidget(views_,1);
    counts_=new QLabel("0 visible / 0 files\n0 selected");counts_->setObjectName("catalogCounts");counts_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);
    libraryMessageTimer_=new QTimer(this);libraryMessageTimer_->setSingleShot(true);connect(libraryMessageTimer_,&QTimer::timeout,this,[this]{libraryMessage_.clear();updateCounts();});
    auto* libraryActions=new QWidget;libraryActions->setObjectName("libraryActions");auto* actionsLayout=new QHBoxLayout(libraryActions);actionsLayout->setContentsMargins(0,0,0,0);actionsLayout->addWidget(counts_,1);
    statusFilter_=new QButtonGroup(this);statusFilter_->setObjectName("statusFilter");statusFilter_->setExclusive(true);
    auto separator=[actionsLayout](const char* name){auto* line=new ToolbarSeparator;line->setObjectName(name);actionsLayout->addWidget(line);};
    auto tab=[this,actionsLayout](const QString& text,int id,const char* name){auto* button=new QPushButton(text);button->setObjectName(name);button->setCheckable(true);button->setProperty("collectionTab",true);statusFilter_->addButton(button,id);actionsLayout->addWidget(button);return button;};
    cancelJob_=new QPushButton("Cancel job");cancelJob_->setObjectName("cancelJob");cancelJob_->setToolTip("Cancel pending outputs and stop active video encodes. Active image conversions finish.");actionsLayout->addWidget(cancelJob_);cancelJob_->hide();connect(cancelJob_,&QPushButton::clicked,this,[this]{queue_->cancelBatch(viewedJob_);updateCounts();});
    jobButton_=new JobButton(cancelJob_);jobButton_->setObjectName("statusJob");jobButton_->setCheckable(true);statusFilter_->addButton(jobButton_,2);actionsLayout->addWidget(jobButton_);
    jobMenu_=new QMenu(jobButton_);jobMenu_->setObjectName("jobMenu");jobActions_=new QActionGroup(jobMenu_);jobActions_->setExclusive(true);jobButton_->setMenu(jobMenu_);jobButton_->setToolTip("Show the selected job and choose a job. Scroll over this button to switch jobs. Counts: finished / all / skipped / failed (images).");
    connect(jobMenu_,&QMenu::aboutToShow,this,[this]{showJob(viewedJob_);});
    running_=new QPushButton("Running");running_->setObjectName("runningJob");actionsLayout->addWidget(running_);connect(running_,&QPushButton::clicked,this,[this]{const auto batch=queue_->runningBatch();if(batch>=0)showJob(batch);});
    tab("Remember",5,"statusRemember")->setToolTip("Images you clicked or individually selected; Select all does not add images");
    tab("Selected",1,"statusSelected");
    separator("collectionSeparator");
    tab("All",0,"statusAll")->setChecked(true);tab("Video",VideoTab,"statusVideo")->hide();
    tab("Finished",3,"statusFinished");tab("Failed",4,"statusFailed");
    separator("selectionSeparator");
    connect(statusFilter_,&QButtonGroup::idClicked,this,[this](int id){
        // The scroll key still identifies the view shown before this click.
        if(id==1&&scrollKey_==browserScrollKey()){
            reorderMode_=!reorderMode_;
            updateReorderMode();
            return;
        }
        updateFilter();
    });
    jobRefreshTimer_=new QTimer(this);jobRefreshTimer_->setSingleShot(true);jobRefreshTimer_->setInterval(50);connect(jobRefreshTimer_,&QTimer::timeout,this,&MainWindow::refreshJobs);
    jobSaveTimer_=new QTimer(this);jobSaveTimer_->setSingleShot(true);jobSaveTimer_->setInterval(500);connect(jobSaveTimer_,&QTimer::timeout,this,&MainWindow::saveJobs);
    nextJob_=std::clamp(appSettings().value("jobs/nextNumber",1).toLongLong(),qint64(1),qint64(1000000001));
    if(appSettings().value("controls/loadPreviousJobs",false).toBool()){loadJobs();jobHistoryLoaded_=true;}
    refreshJobs();
    connect(list_,&FileListView::fileReordered,this,&MainWindow::reorderSelected);
    connect(table_,&FileTableView::fileReordered,this,&MainWindow::reorderSelected);
    connect(list_,&FileListView::duplicateCard,this,&MainWindow::addSelectedEntry);
    auto* selectAll=new QPushButton("Select all");selectAll->setObjectName("selectAllImages");actionsLayout->addWidget(selectAll);
    connect(selectAll,&QPushButton::clicked,this,&MainWindow::selectVisible);
    auto* deselect=new QPushButton("Deselect");deselect->setObjectName("deselectImages");actionsLayout->addWidget(deselect);connect(deselect,&QPushButton::clicked,this,&MainWindow::clearImageSelection);
    remove_=new QPushButton("Remove");remove_->setObjectName("removeSelected");actionsLayout->addWidget(remove_);connect(remove_,&QPushButton::clicked,this,&MainWindow::removeImageSelection);
    clear_=new QPushButton("Clear");clear_->setObjectName("clearLibrary");actionsLayout->addWidget(clear_);connect(clear_,&QPushButton::clicked,this,&MainWindow::clearCurrentTab);auto* footerScroll=new QScrollArea;footerScroll->setObjectName("libraryFooterScroll");footerScroll->setFrameShape(QFrame::NoFrame);footerScroll->setWidgetResizable(true);footerScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);footerScroll->setWidget(libraryActions);footerScroll->setFixedHeight(libraryActions->sizeHint().height()+style()->pixelMetric(QStyle::PM_ScrollBarExtent)+2);layout->addWidget(footerScroll);

    auto* sidebar=new QTabWidget;sidebar->setObjectName("settingsTabs");
    auto* scroll=new QScrollArea;scroll->setObjectName("conversionScroll");scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);scroll->setWidget(buildControls());scroll->setMinimumHeight(150);
    const auto paneWidthFor=[](QScrollArea* area) {
        return area->widget()->minimumSizeHint().width()+area->verticalScrollBar()->sizeHint().width()+8;
    };
    const int fullControlsWidth=std::max(330,paneWidthFor(scroll));
    // Measure the unwrapped controls before allowing rows to wrap in narrow panes.
    for(auto* form:scroll->widget()->findChildren<QFormLayout*>())form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    sidebar->addTab(scroll,"Conversion");
    auto* videoScroll=new QScrollArea;
    videoScroll->setObjectName("videoConversionScroll");
    videoScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    videoScroll->setWidgetResizable(true);
    videoScroll->setFrameShape(QFrame::NoFrame);
    videoScroll->setWidget(buildVideoControls());
    for(auto* form:videoScroll->widget()->findChildren<QFormLayout*>())form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    videoPage_=videoScroll;
    sidebar->addTab(videoPage_,"Video");
    auto* animationScroll=new QScrollArea;
    animationScroll->setObjectName("animationConversionScroll");
    animationScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    animationScroll->setWidgetResizable(true);
    animationScroll->setFrameShape(QFrame::NoFrame);
    animationScroll->setWidget(buildAnimationControls());
    animationPage_=animationScroll;
    sidebar->addTab(animationPage_,"GIF");
    inspector_=new QPlainTextEdit;inspector_->setObjectName("metadataInspector");inspector_->setReadOnly(true);sidebar->addTab(inspector_,"Metadata");
    auto* logPanel=new QWidget;logPanel->setObjectName("logPanel");auto* logLayout=new QVBoxLayout(logPanel);logLayout->setContentsMargins(0,0,0,0);
    outputLog_=new QPlainTextEdit;outputLog_->setObjectName("outputLog");outputLog_->setReadOnly(true);outputLog_->setMaximumBlockCount(5000);outputLog_->setLineWrapMode(QPlainTextEdit::NoWrap);logLayout->addWidget(outputLog_,1);sidebar->addTab(logPanel,"Log");
    auto* clearLog=new FloatingClearButton(outputLog_);clearLog->setObjectName("clearLog");connect(clearLog,&QPushButton::clicked,outputLog_,&QPlainTextEdit::clear);
    connect(OutputCapture::instance(),&OutputCapture::textReady,this,[this](const QString& text){auto* bar=outputLog_->verticalScrollBar();const bool follow=bar->value()==bar->maximum();QTextCursor cursor(outputLog_->document());cursor.movePosition(QTextCursor::End);cursor.insertText(text);if(follow){outputLog_->setTextCursor(cursor);outputLog_->ensureCursorVisible();}});
    logMessage("JXRConverter "+QString::fromStdString(jxrc::version()));
    auto* sidePanel=new QWidget;auto* sideLayout=new SidebarLayout(sidePanel,scroll->parentWidget());
    sideLayout->addWidget(sidebar,0,0,1,3);sideLayout->setRowStretch(0,1);
    auto* outputToggle=new QPushButton("▾ Output queue");outputToggle->setObjectName("toggleOutput");outputToggle->setCheckable(true);outputToggle->setChecked(true);auto* outputHeader=new QWidget;auto* headerLayout=new QHBoxLayout(outputHeader);headerLayout->setContentsMargins(14,0,14+scroll->verticalScrollBar()->sizeHint().width(),0);headerLayout->addWidget(outputToggle);sideLayout->addWidget(outputHeader,1,1);
    auto* outputPanel=new QWidget;outputPanel->setObjectName("outputPanel");auto* outputLayout=new QVBoxLayout(outputPanel);outputLayout->setContentsMargins(0,0,0,0);
    auto* startButtons=new QHBoxLayout;startButtons->setContentsMargins(14,0,14+scroll->verticalScrollBar()->sizeHint().width(),0);startButtons->setSpacing(6);
    auto* openQueueOutput=new QPushButton;openQueueOutput->setObjectName("openQueueOutputFolder");openQueueOutput->setIcon(style()->standardIcon(QStyle::SP_DirOpenIcon));openQueueOutput->setToolTip("Open output folder");openQueueOutput->ensurePolished();openQueueOutput->setFixedWidth(openQueueOutput->sizeHint().height());startButtons->addWidget(openQueueOutput);startButtons->addWidget(visible_,1);connect(openQueueOutput,&QPushButton::clicked,this,&MainWindow::openOutputFolder);
    startButtons->addWidget(selected_,1);outputLayout->addLayout(startButtons);
    auto* outputScroll=new QScrollArea;outputScroll->setObjectName("outputQueueScroll");outputScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);outputScroll->setWidgetResizable(true);outputScroll->setFrameShape(QFrame::NoFrame);outputScroll->setWidget(queuePanel_);outputScroll->setFixedHeight(330);outputLayout->addWidget(outputScroll);
    auto* progressFrame=new QWidget;auto* progressLayout=new QVBoxLayout(progressFrame);progressLayout->setContentsMargins(14,6,0,10);auto* progressRow=new QHBoxLayout;progressRow->setSpacing(0);progressRow->addWidget(progress_,1,Qt::AlignBottom);
    progressStop_=new HeightMatchedButton("×",progress_);progressStop_->setObjectName("stopProgress");progressStop_->setAccessibleName("Stop queue");progressStop_->setToolTip("Stop pending outputs and active video or animation conversions.");progressStop_->setFixedWidth(28);progressStop_->hide();
    // Match the queue group's side padding and scrollbar gutter. Keep the
    // stop-button slot reserved so the bar keeps these edges while running.
    auto* stopSlot=new QWidget;stopSlot->setFixedWidth(14+outputScroll->verticalScrollBar()->sizeHint().width());auto* stopLayout=new QHBoxLayout(stopSlot);stopLayout->setContentsMargins(0,0,0,0);stopLayout->addWidget(progressStop_,0,Qt::AlignRight);progressRow->addWidget(stopSlot,0,Qt::AlignBottom);progressLayout->addLayout(progressRow);
    connect(progressStop_,&QPushButton::clicked,this,&MainWindow::stopQueue);outputLayout->addWidget(progressFrame);sideLayout->addWidget(outputPanel,2,1);
    const auto setInteractionForPage=[this,sidebar,scroll](int index) {
        const auto* page=sidebar->widget(index);
        if(page==scroll||page==videoPage_||page==animationPage_)reorderMode_=page==animationPage_;
        updateReorderMode();
    };
    connect(sidebar->tabBar(),&QTabBar::tabBarClicked,this,setInteractionForPage);
    connect(sidebar,&QTabWidget::currentChanged,this,[this,setInteractionForPage](int index){
        setInteractionForPage(index);
        if(scrollKey_!=browserScrollKey())updateFilter();else updateCounts();
        updateOutputQueueProfile();
        if(animationConversionActive())updateAnimationSummary();
    });
    connect(outputToggle,&QPushButton::toggled,this,[outputScroll,outputToggle](bool on){outputScroll->setVisible(on);outputToggle->setText(on?"▾ Output queue":"▸ Output queue");});
    splitter->addWidget(browser);splitter->addWidget(sidePanel);splitter->setChildrenCollapsible(false);splitter->setStretchFactor(0,1);splitter->setSizes({1100,350});
    auto* spacer=new QWidget;spacer->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);toolbar->addWidget(spacer);
    auto* appearance=addToolBar("Appearance");appearance->setObjectName("appearanceToolbar");appearance->setMovable(false);appearance->setFloatable(false);appearance->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Preferred);
    auto* appearanceSpacer=new QWidget;appearanceSpacer->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);appearance->addWidget(appearanceSpacer);
    auto* theme=combo({"Auto","Light","Dark"},"theme");
    updater_=new Updater(this);auto* updateButton=new HeightMatchedButton("Update",theme);updateButton->setObjectName("updateApplication");appearance->addWidget(updateButton);
    connect(updateButton,&QPushButton::clicked,this,[this]{if(!queue_->busy()&&!routingToken_)updater_->start();});
    connect(updater_,&Updater::statusChanged,updateButton,[appearance,updateButton](const QString& text){updateButton->setText(text);appearance->setMinimumWidth(appearance->sizeHint().width());});
    connect(updater_,&Updater::message,this,&MainWindow::logMessage);
    connect(updater_,&Updater::updateAvailableChanged,this,[updateButton](bool available){updateButton->setProperty("primary",available);updateButton->style()->unpolish(updateButton);updateButton->style()->polish(updateButton);updateButton->update();});
    updateTimer_=new QTimer(this);updateTimer_->setObjectName("hourlyUpdateCheck");updateTimer_->setSingleShot(true);updateTimer_->setTimerType(Qt::PreciseTimer);
    connect(updateTimer_,&QTimer::timeout,this,&MainWindow::checkForUpdates);
    connect(checkUpdates_,&QCheckBox::toggled,this,[this](bool on){if(on)checkForUpdates();else updateTimer_->stop();});
    connect(updater_,&Updater::busyChanged,this,[this,updateButton](bool busy){updateButton->setEnabled(!busy);updateCounts();});
    appearance->addWidget(theme);appearance->ensurePolished();appearance->setMinimumWidth(appearance->sizeHint().width());
    theme->setCurrentIndex(appSettings().value("appearance/theme",0).toInt());applyDesktopStyle(theme->currentIndex());
    sidebar->setMinimumWidth(std::max({qRound(fullControlsWidth*0.75),paneWidthFor(scroll),paneWidthFor(outputScroll)}));
    const auto fitViewBar=[viewScroll,viewControls](int minimum,int maximum) {
        const int gutter=maximum>minimum?viewScroll->horizontalScrollBar()->sizeHint().height():0;
        viewScroll->setFixedHeight(viewControls->sizeHint().height()+gutter);
    };
    auto* viewBarScroll=viewScroll->horizontalScrollBar();
    connect(viewBarScroll,&QScrollBar::rangeChanged,viewScroll,fitViewBar);
    fitViewBar(viewBarScroll->minimum(),viewBarScroll->maximum());
    connect(theme,&QComboBox::currentIndexChanged,this,[theme]{appSettings().setValue("appearance/theme",theme->currentIndex());applyDesktopStyle(theme->currentIndex());});
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    connect(qApp->styleHints(),&QStyleHints::colorSchemeChanged,this,[theme]{if(theme->currentIndex()==0)applyDesktopStyle(0);});
#endif
    auto openOnDoubleClick=[this](const QModelIndex& index){
        if(!index.isValid())return;
        const auto path=index.data(Catalog::PathRole).toString();
        if(index.data(Catalog::VideoRole).toBool())importVideoFrame(path);
        else QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    };
    connect(list_,&QListView::doubleClicked,this,openOnDoubleClick);connect(table_,&QTableView::doubleClicked,this,openOnDoubleClick);
    for(auto* view:QList<QAbstractItemView*>{list_,table_}) {
        view->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(view,&QWidget::customContextMenuRequested,this,[this,view](const QPoint& point){
            const auto fieldIndex=view->indexAt(point);
            if(!fieldIndex.isValid()){QMenu menu;auto* reset=menu.addAction("Reset filters");reset->setObjectName("resetFilters");if(menu.exec(view->viewport()->mapToGlobal(point))==reset)resetFilters();return;}
            const int fieldColumn=fieldIndex.column();const QString fieldValue=fieldIndex.data().toString();
            auto index=fieldIndex.siblingAtColumn(0);
            if(!selection_->isRowSelected(index.row(),{}))selection_->setCurrentIndex(index,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
            QMenu menu;QAction* addField=nullptr;
            if(view==table_){addField=menu.addAction("Add this to filters");addField->setObjectName("addFieldToFilters");addField->setEnabled(!fieldValue.isEmpty());addField->setToolTip(catalog_->headerData(fieldColumn,Qt::Horizontal,Qt::DisplayRole).toString()+": "+fieldValue);}
            auto* reset=menu.addAction("Reset filters");reset->setObjectName("resetFilters");auto* filterSeparator=menu.addSeparator();
            const bool video=index.data(Catalog::VideoRole).toBool();
            auto* open=menu.addAction(video?"Open video":"Open image");
            open->setObjectName("openMediaFile");
            auto* grab=video?menu.addAction("Grab video frame…"):nullptr;
            auto* folder=menu.addAction("Open folder");folder->setObjectName("revealImageFile");
            auto* previewTone=video?nullptr:menu.addAction("Preview tone mapping…");
            if(previewTone)previewTone->setObjectName("previewImageToneMapping");
            auto* camera=menu.addAction("Add camera to search");auto* format=menu.addAction("Add format to search");auto* bits=menu.addAction("Add bit depth to search");auto* date=menu.addAction("Set date");date->setObjectName("setImageDate");date->setToolTip("Filter to this file’s day");auto* start=menu.addAction("Set start date");auto* end=menu.addAction("Set end date");
            const QString currentImage=index.data(Catalog::PathRole).toString();rememberedImages_.insert(currentImage);
            auto* convertImage=menu.addAction("Convert image");convertImage->setObjectName("convertImage");convertImage->setEnabled(!video&&!updater_->installing()&&!selectedTargets().isEmpty());
            auto* convertTo=menu.addMenu("Convert to…");convertTo->setObjectName("convertTo");convertTo->setEnabled(!video&&!updater_->installing());
            for(int i=0;i<targets_->count();++i){const auto* item=targets_->item(i);auto* action=convertTo->addAction(item->text());action->setObjectName("convertTarget"+item->data(Qt::UserRole).toString());action->setData(item->data(Qt::UserRole));action->setEnabled(item->flags()&Qt::ItemIsEnabled);}
            const auto& record=catalog_->record(proxy_->mapToSource(index).row());const QDate captured=record.imageDate().date();const QString cameraName=record.camera,formatName=record.format;const int depth=record.bits;camera->setEnabled(!cameraName.isEmpty());bits->setEnabled(depth>0);date->setEnabled(captured.isValid());start->setEnabled(captured.isValid());end->setEnabled(captured.isValid());
            const auto queueSelection=selectedPaths();
            QAction* addToImageList=nullptr;
            if(collectionTab()==2||collectionTab()==3) {
                addToImageList=menu.addAction("Add to image list");
                addToImageList->setObjectName("addToImageList");
                addToImageList->setEnabled(!queueSelection.isEmpty());
            }
            auto* sendJob=menu.addAction("Send selected to new job");sendJob->setObjectName("sendSelectedToJob");sendJob->setEnabled(!imagePaths(queueSelection).isEmpty()&&!updater_->installing());
            if(addToImageList) {
                menu.insertAction(filterSeparator,addToImageList);
                menu.insertAction(filterSeparator,sendJob);
            }
            auto* cancelSelected=menu.addAction("Cancel selected");cancelSelected->setObjectName("cancelSelectedQueue");cancelSelected->setToolTip("Cancel pending outputs for selected images; active conversions finish");cancelSelected->setEnabled(queue_->hasPendingFor(queueSelection));
            auto* remove=menu.addAction(statusFilter_->checkedId()==1?"Remove from selection":"Remove");remove->setEnabled(statusFilter_->checkedId()==1||!queue_->busy());
            const auto action=menu.exec(view->viewport()->mapToGlobal(point));
            if(action==reset)resetFilters();
            else if(addField&&action==addField){
                const auto key=catalogFieldKey(fieldColumn);const auto term=key+":"+quotedSearchValue(fieldValue);
                search_->setText((search_->text()+" "+term).trimmed());applySearch();
            }
            else if(action==convertImage){convertPaths({currentImage},selectedTargets(),false,true);}
            else if(action&&action->parent()==convertTo){convertPaths({currentImage},{Target(action->data().toInt())},true,true);}
            else if(addToImageList&&action==addToImageList) {
                QStringList outputOnly;
                for(const auto& path:queueSelection)if(!catalog_->isLibraryFile(path))outputOnly.append(path);
                auto& files=collectionSelections_["0:"].files;
                for(const auto& path:queueSelection)files.insert(path);
                statusFilter_->button(0)->setChecked(true);
                updateFilter();
                addPaths(outputOnly);
            }
            else if(action==sendJob){createDraftJob(queueSelection);}
            else if(action==cancelSelected){queue_->cancelPendingFor(queueSelection);}
            else if(action==camera||action==format||action==bits){
                const QString term=action==camera?"camera:"+quotedSearchValue(cameraName):action==format?"format:"+quotedSearchValue(formatName):"bits:"+QString::number(depth);
                search_->setText((search_->text()+" "+term).trimmed());applySearch();
            }else if(action==date||action==start||action==end){
                if(action==date){dateFrom_->setDate(captured);dateTo_->setDate(captured);}
                else if(action==start){dateFrom_->setDate(captured);if(dateTo_->date()<captured)dateTo_->setDate(captured);}
                else{dateTo_->setDate(captured);if(dateFrom_->date()>captured)dateFrom_->setDate(captured);}
                today_->setChecked(false);metadataFilters_->setChecked(true);dateEnabled_->setChecked(true);updateFilter();
            }else if(action==open)QDesktopServices::openUrl(QUrl::fromLocalFile(currentImage));
            else if(grab&&action==grab)importVideoFrame(currentImage);
            else if(action==folder)revealFile(currentImage);
            else if(previewTone&&action==previewTone)openTonePreview(currentImage);
            else if(action==remove)removeImageSelection();
        });
    }
    connect(list_,&FileListView::pathsDropped,this,&MainWindow::addDroppedPaths);connect(table_,&FileTableView::pathsDropped,this,&MainWindow::addDroppedPaths);
    connect(instant_,&QLineEdit::textChanged,this,&MainWindow::updateFilter);
    connect(range_,&QComboBox::currentIndexChanged,this,&MainWindow::updateFilter);
    connect(format_,&QLineEdit::textChanged,this,&MainWindow::updateFilter);

    connect(minImageEdge_,&QSpinBox::valueChanged,this,&MainWindow::updateFilter);
    connect(megapixels_,&QDoubleSpinBox::valueChanged,this,&MainWindow::updateFilter);
    connect(dateEnabled_,&QCheckBox::toggled,this,[this](bool on){dateFrom_->setEnabled(on);dateTo_->setEnabled(on);updateFilter();});
    for(auto* d:{dateFrom_,dateTo_})connect(d,&QDateEdit::dateChanged,this,&MainWindow::updateFilter);
    connect(today_,&QCheckBox::toggled,this,&MainWindow::updateFilter);
    connect(metadataFilters_,&QCheckBox::toggled,this,&MainWindow::updateFilter);
    connect(reset,&QPushButton::clicked,this,&MainWindow::resetFilters);
    // Refresh Today across local midnight, including when the application stays open.
    auto* dateRefresh=new QTimer(this);dateRefresh->setInterval(30000);connect(dateRefresh,&QTimer::timeout,this,[this]{if(today_->isChecked())updateFilter();});dateRefresh->start();
    const auto resetManualSort=[this]{if(statusFilter_->checkedId()==1){collectionSelection().order.clear();proxy_->setManualOrder({});}};
    connect(sort_,&QComboBox::currentIndexChanged,this,[this,resetManualSort]{resetManualSort();proxy_->sort(sort_->currentData().toInt(),sortOrder_);updateBackgroundMetadata();});
    connect(direction,&QPushButton::clicked,this,[this,direction,resetManualSort]{resetManualSort();sortOrder_=sortOrder_==Qt::AscendingOrder?Qt::DescendingOrder:Qt::AscendingOrder;direction->setText(sortOrder_==Qt::AscendingOrder?"Ascending":"Descending");proxy_->sort(sort_->currentData().toInt(),sortOrder_);});
    connect(table_->horizontalHeader(),&QHeaderView::sortIndicatorChanged,this,[this,direction,resetManualSort](int column,Qt::SortOrder order){resetManualSort();sortOrder_=order;sort_->setCurrentIndex(sort_->findData(column));direction->setText(order==Qt::AscendingOrder?"Ascending":"Descending");});
    connect(smoothScrolling_,&QCheckBox::toggled,this,[this](bool enabled){list_->setSmoothScrolling(enabled);table_->setSmoothScrolling(enabled);});
    connect(autoAspect_,&QCheckBox::toggled,this,[this](bool on){if(on){if(!portraitAspect_->isChecked()&&aspectIndex_>=3)setThumbnailAspect(2);requestAspectSample();}else{aspectSamplePending_=false;aspectTimer_->stop();}});
    connect(portraitAspect_,&QCheckBox::toggled,this,[this](bool on){if(!autoAspect_->isChecked())return;if(!on&&aspectIndex_>=3)setThumbnailAspect(2);requestAspectSample();});
    connect(list_,&FileListView::viewportChanged,this,[this] {
        if(!restoringBrowserScroll_)requestAspectSample();
    });
    connect(thumbnailFit_,&QPushButton::toggled,this,[this](bool fill){thumbnailFit_->setText(fill?"Fill":"Fit");delegate_->fill=fill;table_->setFillThumbnails(fill);list_->viewport()->update();});
    connect(viewMode_,&QButtonGroup::idClicked,this,&MainWindow::updatePresentation);connect(size_,&QSlider::valueChanged,this,&MainWindow::updatePresentation);
    connect(list_,&FileListView::bulkSelectionChanged,this,[this](bool selecting){bulkSelecting_=selecting;});
    connect(table_,&FileTableView::bulkSelectionChanged,this,[this](bool selecting){bulkSelecting_=selecting;});
    connect(selection_,&QItemSelectionModel::selectionChanged,this,&MainWindow::changeSelection);
    librarySelection->selectionReplaced=[this] {
        if(syncingSelection_||selectionModelChanges_||bulkSelecting_)return;
        auto& paths=imageSelection();
        const auto visible=selection_->selectedRows(0);
        if(paths.size()==visible.size())return;
        // Only visible rows can appear in the proxy's deselection signal.
        paths.clear();
        for(const auto& index:visible)paths.insert(index.data(Catalog::EntryRole).toString());
        if(statusFilter_->checkedId()!=1)pruneCollectionCopies();
        updateCounts();
    };
    for(auto* view:QList<QAbstractItemView*>{list_,table_})connect(view,&QAbstractItemView::clicked,this,[this](const QModelIndex& index){rememberedImages_.insert(index.data(Catalog::PathRole).toString());showMetadata();});
    connect(proxy_,&QAbstractItemModel::rowsInserted,this,[this]{syncSelection();updateCounts();});connect(proxy_,&QAbstractItemModel::rowsRemoved,this,&MainWindow::updateCounts);
    connect(catalog_,&QAbstractItemModel::rowsInserted,this,&MainWindow::updateVideoTab);
    connect(catalog_,&QAbstractItemModel::rowsAboutToBeRemoved,this,[this](const QModelIndex&,int first,int last){
        QSet<QString> removed;
        for(int row=first;row<=last;++row) {
            const auto entry=catalog_->entryKey(row);
            removed.insert(entry);
            list_->setCardDelay(entry,0);
            for(auto& selected:collectionSelections_) {
                selected.files.remove(entry);selected.highlighted.remove(entry);
                selected.copies.remove(entry);
            }
            if(!catalog_->isDuplicate(row))rememberedImages_.remove(entry);
        }
        for(auto& selected:collectionSelections_) {
            auto& order=selected.order;
            order.erase(std::remove_if(order.begin(),order.end(),[&](const QString& entry){return removed.contains(entry);}),order.end());
        }
    });
    connect(catalog_,&QAbstractItemModel::rowsRemoved,this,[this]{if(!catalog_->rowCount())aspectSamplePending_=false;updateVideoTab();updateFilter();});
    connect(catalog_,&QAbstractItemModel::modelReset,this,[this]{aspectSamplePending_=false;loggedWarnings_.clear();collectionSelections_.clear();rememberedImages_.clear();list_->clearCardDelays();updateVideoTab();updateFilter();showMetadata();});
    connect(catalog_,&QAbstractItemModel::dataChanged,this,[this](const QModelIndex& first,const QModelIndex& last){
        updateCounts();showMetadata();if(aspectSamplePending_&&!aspectTimer_->isActive())aspectTimer_->start();
        for(int row=first.row();row<=last.row();++row){const auto& record=catalog_->record(row);if(record.metadataWarning.isEmpty())continue;const auto warning=record.path+"\n"+record.metadataWarning;if(!loggedWarnings_.contains(warning)){loggedWarnings_.insert(warning);logMessage("Warning: "+warning);}}
    });
    connect(catalog_,&Catalog::scanStateChanged,this,[this](bool scanning){
        if(!scanning){updateVideoTab();requestAspectSample();}
        showLibraryMessage(scanning?"Scanning folders…":"Folder scan complete",scanning?0:4000);updateCounts();
    });
    connect(catalog_,&Catalog::scanError,this,[this](const QString& error){showLibraryMessage(error,6000);logMessage("Scan error: "+error);});
    connect(catalog_,&Catalog::folderDiscovered,this,[this](const QString& path){recentFolders_.removeAll(path);recentFolders_.prepend(path);while(recentFolders_.size()>30)recentFolders_.removeLast();saveHistory();});
    connect(queue_,&ConversionQueue::statusBatchStarted,this,[this]{++queueStatusBatchDepth_;catalog_->beginStatusUpdates();});
    connect(queue_,&ConversionQueue::statusBatchFinished,this,[this]{
        catalog_->endStatusUpdates();
        if(--queueStatusBatchDepth_==0&&!queueStatusLogs_.isEmpty()) {
            outputLog_->appendPlainText(queueStatusLogs_.join('\n'));queueStatusLogs_.clear();
        }
    });
    connect(queue_,&ConversionQueue::outputStarted,this,[this](qint64 batch,const QString& input,const QString& output){updateJobOutput(batch,input,output,"Running");});
    connect(queue_,&ConversionQueue::artifactsPublished,catalog_,&Catalog::addOutputArtifacts);
    connect(queue_,&ConversionQueue::outputFinished,this,[this](qint64 batch,const QString& input,const QString& output,const QString& state){updateJobOutput(batch,input,output,state);});
    connect(queue_,&ConversionQueue::mediaProgress,this,[this](const QString& output,int percent){
        queueState_->setText(QString("Encoding %1 · %2%").arg(QFileInfo(output).fileName()).arg(percent));
    });
    connect(queue_,&ConversionQueue::statusChanged,catalog_,&Catalog::setStatus);
    connect(queue_,&ConversionQueue::statusChanged,this,[this](const QString& path,const QString& state,const QString& detail){logMessage(state+": "+path+(detail.isEmpty()?QString{}:"\n"+detail));});
    connect(queue_,&ConversionQueue::progress,this,[this](int done,int total,int active){progress_->setRange(0,total);progress_->setValue(done);queueState_->setText(QString("%1 / %2 outputs finished · %3 active").arg(done).arg(total).arg(active));if(!jobRefreshTimer_->isActive())jobRefreshTimer_->start();updateCounts();});
    connect(queue_,&ConversionQueue::batchFinished,this,[this](int success,int failed,int cancelled){refreshJobs();saveJobs();queueState_->setText(QString("%1 done · %2 skipped · %3 failed · %4 cancelled").arg(success).arg(queue_->skipped()).arg(failed).arg(cancelled));logMessage(queueState_->text());updateCounts();if(closeWhenIdle_)QTimer::singleShot(0,this,&QWidget::close);});
    auto* deleteShortcut=new QShortcut(QKeySequence::Delete,this);connect(deleteShortcut,&QShortcut::activated,this,[this]{if((statusFilter_->checkedId()==1||!queue_->busy())&&(list_->hasFocus()||table_->hasFocus()))removeImageSelection();});
    auto* allShortcut=new QShortcut(QKeySequence::SelectAll,this);connect(allShortcut,&QShortcut::activated,this,[this]{if(list_->hasFocus()||table_->hasFocus())selectVisible();});
    for(auto* view:QList<QAbstractItemView*>{list_,table_}) {
        auto* copy=new QShortcut(QKeySequence::Copy,view);copy->setContext(Qt::WidgetWithChildrenShortcut);
        connect(copy,&QShortcut::activated,this,[this]{QList<QUrl> urls;for(const auto& path:selectedPaths())urls.append(QUrl::fromLocalFile(path));if(urls.isEmpty())return;auto* mime=new QMimeData;mime->setUrls(urls);mime->setData("application/x-kde-cutselection","0");qApp->clipboard()->setMimeData(mime);});
    }
    for(auto* control:findChildren<QComboBox*>())control->installEventFilter(this);
    for(auto* control:findChildren<QAbstractSpinBox*>())control->installEventFilter(this);
    for(auto* control:findChildren<QSlider*>())control->installEventFilter(this);
    jobButton_->installEventFilter(this);
    for(auto* widget:filterControls())defaultFilters_.controls.insert(widget->objectName(),widget->property(settingProperty(widget)));
    auto settings=appSettings();restoreGeometry(settings.value("window/geometry").toByteArray());viewMode_->button(std::clamp(settings.value("browser/view",0).toInt(),0,2))->setChecked(true);size_->setValue(settings.value("browser/minCellDp",200).toInt());
    wheelChanges_->setChecked(settings.value("browser/wheelChanges",false).toBool());
    recursive_->setChecked(settings.value("browser/recursive",true).toBool());includeVideos_->setChecked(settings.value("browser/includeVideos",true).toBool());
    restoreSettings();setInteractionForPage(sidebar->currentIndex());appliedSearch_=loadFilters_->isChecked()?settings.value("search/applied",search_->text()).toString():QString{};direction->setText(sortOrder_==Qt::AscendingOrder?"Ascending":"Descending");proxy_->sort(sort_->currentData().toInt(),sortOrder_);outputScroll->setVisible(outputToggle->isChecked());outputToggle->setText(outputToggle->isChecked()?"▾ Output queue":"▸ Output queue");
    updateMode();updateFilter();updatePresentation();updateCounts();
    QTimer::singleShot(0,this,&MainWindow::checkForUpdates);

    QTimer::singleShot(0,this,[this]{if(loadFolder_->isChecked()&&!recentFolders_.isEmpty())addPaths({recentFolders_.first()});if(loadFiles_->isChecked())addPaths(lastFiles_);});
}
MainWindow::~MainWindow() {
    if(routingToken_)routingToken_->store(false);
    routingWorkers_.waitForDone();
    saveJobs();saveSettings();
    auto settings=appSettings();settings.setValue("window/geometry",saveGeometry());settings.setValue("browser/view",viewMode_->checkedId());settings.setValue("browser/minCellDp",size_->value());settings.setValue("browser/wheelChanges",wheelChanges_->isChecked());settings.setValue("browser/recursive",recursive_->isChecked());settings.setValue("browser/includeVideos",includeVideos_->isChecked());
}
namespace {
const char* settingProperty(QWidget* widget) {
    if(qobject_cast<QComboBox*>(widget))return "currentIndex";
    if(qobject_cast<QDateEdit*>(widget))return "date";
    if(qobject_cast<QCheckBox*>(widget)||qobject_cast<QPushButton*>(widget))return "checked";
    if(qobject_cast<QLineEdit*>(widget))return "text";
    if(qobject_cast<QTabWidget*>(widget))return "currentIndex";
    return "value";
}
}
QList<QWidget*> MainWindow::persistentControls() const {
    return QList<QWidget*>{checkUpdates_,smoothScrolling_,autoAspect_,portraitAspect_,thumbnailFit_,mode_,preset_,avifDepth_,pngDepth_,autoBitDepth_,rawMode_,wb_,quality_,distance_,jxlEffort_,jxlXyb_,downsize_,exif_,transcode_,reconstruction_,transparencyBackground_,
        exposure_,maxEdge_,bt2020_,convertGamut_,srgbClamp_,autoColor_,sdrSpace_,imageGamma_,hdrSpace_,rawExposure_,kelvin_,highlight_,shoulder_,nits_,shadows_,midtones_,highlights_,cameraLook_,linearHdr_,disableRawBoost_,rawAutoExposure_,rawProtectHighlights_,
        convertedFolder_,parentFolders_,dateFolders_,jobFolders_,formatFolders_,flattenFolders_,jumpToJob_,sourceFolder_,renameConflicts_,preserveOriginalDate_,parallelRead_,insertSuffix_,outputSuffix_,overwrite_,loadFolder_,loadFiles_,loadJobs_,loadFilters_,acceptSdr_,acceptGif_,metadataFilters_,today_,dateEnabled_,dateFrom_,dateTo_,search_,instant_,format_,range_,minImageEdge_,megapixels_,sort_,
        findChild<QPushButton*>("toggleOutput"),videoMode_,videoAcceptGif_,videoCodec_,videoContainer_,videoTransfer_,videoSdrGamma_,videoDepth_,videoChroma_,videoEncoder_,
        videoAudio_,videoAudioBitrate_,videoMaxEdge_,videoExposure_,videoGpuToneMapping_,animationFormat_,animationTransfer_,animationMilliseconds_,animationSlowMotion_,animationAlignment_,animationEdge_,animationAsVideo_,animationStack_,animationResize_,animationGifIndexedColor_}
        +stillTone_.settings()+videoTone_.settings();
}
QList<QWidget*> MainWindow::filterControls() const {
    return {search_,instant_,metadataFilters_,today_,format_,range_,minImageEdge_,megapixels_,dateEnabled_,dateFrom_,dateTo_};
}
void MainWindow::restoreSettings() {
    auto settings=appSettings();
    loadFilters_->setChecked(settings.value("controls/loadFilters",false).toBool());
    const auto filters=filterControls();
    // Older settings stored the curve toggle and the mode separately.
    for(auto* curve:{stillTone_.autoCurve,videoTone_.autoCurve}) {
        const auto key="controls/"+curve->objectName();
        if(!settings.contains(key)&&settings.contains(key+"V2")) {
            const auto modeKey=QString(key).replace("Curve","Mode");
            curve->setCurrentIndex(settings.value(key+"V2").toBool()?1+settings.value(modeKey,1).toInt():0);
        }
    }
    for(auto* widget:persistentControls()) {
        if(!widget||(!loadFilters_->isChecked()&&filters.contains(widget)))continue;
        const auto key="controls/"+widget->objectName();
        if(settings.contains(key)){const QSignalBlocker blocker(widget);
            if(widget==stillTone_.mapper||widget==videoTone_.mapper){auto* mapper=static_cast<QComboBox*>(widget);const int index=mapper->findData(settings.value(key).toInt());mapper->setCurrentIndex(index<0?1:index);}
            else if(widget==stillTone_.thresholdAbl||widget==videoTone_.thresholdAbl) {
                // An enabled checkbox in older profiles meant half a stop.
                const auto saved=settings.value(key);
                const int index=saved.toString()=="true"?1:saved.toInt();
                auto* abl=static_cast<QComboBox*>(widget);
                abl->setCurrentIndex(std::clamp(index,0,abl->count()-1));
            }
            else if(widget==sort_)sort_->setCurrentIndex(std::max(0,sort_->findData(settings.value(key).toInt())));
            else widget->setProperty(settingProperty(widget),settings.value(key));}
    }
    if(settings.contains("conversion/targets")) {
        const auto saved=settings.value("conversion/targets").toStringList();const QSignalBlocker blocker(targets_);
        for(int i=0;i<targets_->count();++i){auto* item=targets_->item(i);item->setCheckState(saved.contains(item->data(Qt::UserRole).toString())?Qt::Checked:Qt::Unchecked);}
    }
    auto* tabs=findChild<QTabWidget*>("settingsTabs");
    const auto oldTab=std::clamp(settings.value("controls/settingsTabs",0).toInt(),0,2);
    const auto page=settings.value("controls/settingsPage",tabs->widget(oldTab?oldTab+2:0)->objectName()).toString();
    if(auto* widget=tabs->findChild<QWidget*>(page)) {const QSignalBlocker blocker(tabs);tabs->setCurrentWidget(widget);}
    const auto originalDirectory=settings.value("conversion/output",QDir::homePath()+"/Pictures/Converted").toString();
    const auto originalJobs=settings.value("controls/parallelJobs",workers_->value());
    outputProfiles_[0].directory=originalDirectory;
    outputProfiles_[1].directory=settings.value("video/output",originalDirectory).toString();
    outputProfiles_[0].parallelJobs=std::clamp(originalJobs.toInt(),workers_->minimum(),workers_->maximum());
    outputProfiles_[1].parallelJobs=std::clamp(settings.value("video/parallelJobs",originalJobs).toInt(),workers_->minimum(),workers_->maximum());
    updateOutputQueueProfile();
    aspectIndex_=std::clamp(settings.value("browser/aspectRatio",2).toInt(),0,4);
    sortOrder_=settings.value("browser/descending",false).toBool()?Qt::DescendingOrder:Qt::AscendingOrder;
    findChild<QSlider*>("rawTargetNitsSlider")->setValue(nits_->value());
    findChild<QSlider*>("rawShoulderSlider")->setValue(qRound(shoulder_->value()*100));
    stillTone_.sync();videoTone_.sync();
    updateVideoControls();
    animationDelayUs_=std::clamp(settings.value("animation/frameDelayUs",AnimationOutput{}.delayUs).toUInt(),1000u,600000000u);
    updateAnimationControls();
    for(auto* input:{highlight_,shadows_,midtones_,highlights_}) {
        auto* slider=input->parentWidget()->findChild<QSlider*>();slider->setValue(qRound(input->value()*100));
    }
}
void MainWindow::saveSettings() const {
    auto settings=appSettings();
    for(auto* widget:persistentControls())if(widget)settings.setValue("controls/"+widget->objectName(),(widget==stillTone_.mapper||widget==videoTone_.mapper)?static_cast<QComboBox*>(widget)->currentData():widget==sort_?sort_->currentData():widget->property(settingProperty(widget)));
    if(instantBeforeVideo_)settings.setValue("controls/"+instant_->objectName(),*instantBeforeVideo_);
    QStringList saved;for(const auto target:selectedTargets())saved.append(QString::number(int(target)));
    saveVideoEncoderSettings();
    settings.setValue("conversion/output",outputProfiles_[0].directory);
    settings.setValue("controls/parallelJobs",outputProfiles_[0].parallelJobs);
    settings.setValue("video/output",outputProfiles_[1].directory);
    settings.setValue("video/parallelJobs",outputProfiles_[1].parallelJobs);
    settings.setValue("animation/frameDelayUs",animationDelayUs_);
    settings.setValue("controls/settingsPage",findChild<QTabWidget*>("settingsTabs")->currentWidget()->objectName());
    settings.setValue("jobs/nextNumber",nextJob_);settings.setValue("browser/aspectRatio",aspectIndex_);settings.setValue("search/applied",appliedSearch_);settings.setValue("conversion/targets",saved);settings.setValue("browser/descending",sortOrder_==Qt::DescendingOrder);settings.sync();
}
QGroupBox* MainWindow::ToneControls::build(bool video) {
    group=new QGroupBox("SDR tone mapping");auto* toneForm=new QFormLayout(group);
    enabled=check("Tone map HDR to SDR","sdrToneMap",true);enabled->setToolTip("Map HDR highlights into SDR outputs and the SDR base of new JPEG, JXL and AVIF gain maps. HDR gain-map reconstruction remains unchanged. Off clips above 203 nits as before.");toneForm->addRow(enabled);
    if(video) {
        shader=check("GPU tone mapping (Vulkan)","sdrGpuShader");
        shader->setToolTip("Use FFmpeg with libplacebo for BT.2020 PQ and HLG video. Samples frame brightness on the GPU. Unsupported inputs and settings use CPU processing.");
        toneForm->addRow(shader);
    }
    autoRange=check("Auto HDR range","sdrAutoHdrRange",true);autoRange->setToolTip("Use the full image range instead of the manual cap. SKIV uses its 99.94th-percentile peak by default. V2 rolls off highlights up to the measured maximum. All outputs share the prepared F32 image.");toneForm->addRow(autoRange);
    autoShoulder=check("Auto shoulder","sdrAutoShoulder");
    autoShoulder->setToolTip("Choose the shoulder from highlight detail and SDR brightness in each image or frame.");
    toneForm->addRow(autoShoulder);
    codeValues=check("Reserve HDR code values","sdrCodeValues",true);
    codeValues->setToolTip("Reserve a percentage of the encoded SDR range for highlights. Auto HDR threshold uses the same scale.");
    toneForm->addRow(codeValues);
    autoThreshold=check("Auto HDR threshold","sdrAutoHdrThreshold",true);
    autoThreshold->setToolTip("Set the SDR shoulder from the area and brightness of pixels above 203 nits.");
    toneForm->addRow(autoThreshold);
    thresholdAbl=combo({"Off","0.5 stop","1 stop","1.5 stops","2 stops","2.5 stops","3 stops","3.5 stops","4 stops"},"sdrThresholdAbl");
    thresholdAbl->setToolTip("Lower the automatic shoulder by up to the selected number of stops in bright scenes.");
    toneForm->addRow("Threshold ABL",thresholdAbl);
    mapper=combo({"SKIV · full details, dimmed image","SKIV (piecewise) · highlight details","SKIV (manual)","MPCVR","Logarithmic · preserve colors","Extended Reinhard","Reinhard · smooth highlights"},"sdrToneMapper");
    // Stable IDs retain selections saved before the visual list was reordered.
    const int mapperIds[]={3,4,5,6,0,1,2};for(int i=0;i<mapper->count();++i)mapper->setItemData(i,mapperIds[i]);
    mapper->setCurrentIndex(1);toneForm->addRow("Tone mapper",mapper);
    mapper->setItemData(mapper->findData(6),video?
        "MPCVR measures each frame's peak and maps to a fixed 203-nit SDR white.":
        "MPCVR measures the image peak and maps to a fixed 203-nit SDR white.",Qt::ToolTipRole);
    mapper->setToolTip("Logarithmic spreads highlight texture over more SDR levels. Extended Reinhard is intermediate. Reinhard gives the softest highlights. SKIV uses its own ICtCp mapping and a 99.94th-percentile peak. SKIV (piecewise) adds shoulder and HDR range controls. SKIV (manual) applies tonal edits first, then uses SKIV’s curve with the selected color mapping.");
    color=combo({"Max RGB","Luminance","Per channel","ICtCp"},"sdrColorMapping");color->setCurrentIndex(int(Options{}.sdr_color_mapping));toneForm->addRow("Color mapping",color);
    color->setToolTip("Max RGB preserves RGB ratios. Luminance scales using the working gamut luminance and clips channels above SDR white. Per channel compresses RGB independently. ICtCp maps perceptual intensity and reduces highlight saturation as needed to fit the SDR gamut.");
    shoulder=new QSlider(Qt::Horizontal);shoulder->setObjectName("sdrShoulder");shoulder->setRange(0,95);shoulder->setValue(qRound(Options{}.sdr_shoulder*100.f));shoulderValue=new QLabel;auto* sdrShoulderRow=new QHBoxLayout;sdrShoulderRow->addWidget(shoulder,1);sdrShoulderRow->addWidget(shoulderValue);shoulderLabel=new QLabel("SDR shoulder");
    toneForm->addRow(shoulderLabel,sdrShoulderRow);
    range=new QSlider(Qt::Horizontal);range->setObjectName("sdrHdrRangeNits");range->setRange(204,10000);range->setSingleStep(50);range->setPageStep(500);range->setValue(2000);rangeInput=spin(204,10000,2000,"sdrHdrRangeInput");rangeInput->setSingleStep(50);rangeInput->setSuffix(" nits");auto* rangeRow=new QHBoxLayout;rangeRow->addWidget(range,1);rangeRow->addWidget(rangeInput);toneForm->addRow("HDR range cap",rangeRow);
    QObject::connect(range,&QSlider::valueChanged,rangeInput,&QSpinBox::setValue);QObject::connect(rangeInput,&QSpinBox::valueChanged,range,&QSlider::setValue);
    rangeInput->setToolTip("Maximum HDR range mapped into SDR. If the image peak is lower, that peak maps to SDR white. Brighter pixels above the cap clip.");
    autoCurve=combo({"Off","Bright highlight","Preserve details"},"sdrAutoToneCurve");
    autoCurve->setToolTip("Compress isolated peaks above the main HDR range. Preserve details also tones down broad HDR regions based on their area and brightness.");
    toneForm->addRow("Auto tone (HDR)",autoCurve);
    curveMode=combo({"Piecewise (SDR)","Piecewise (HDR)","Full range"},"sdrToneCurveMode");
    curveMode->setCurrentIndex(2);
    curveMode->setToolTip("Full range adjusts the entire image before compression. Piecewise adjusts below the shoulder (SDR) or above it (HDR).");
    toneForm->addRow("Tone curve mode",curveMode);
    const auto updateControls=[this]{update();};
    QObject::connect(mapper,&QComboBox::currentIndexChanged,group,updateControls);
    for(auto* toggle:{enabled,autoRange,autoShoulder,autoThreshold,codeValues})QObject::connect(toggle,&QCheckBox::toggled,group,updateControls);
    QObject::connect(shoulder,&QSlider::valueChanged,group,updateControls);
    shadows=real(-1,1,0,.05,"sdrShadows");midtones=real(-1,1,0,.05,"sdrMidtones");highlights=real(-1,1,0,.05,"sdrHighlights");
    toneForm->addRow("Shadows",sliderInput(shadows,"sdrShadowsSlider"));toneForm->addRow("Midtones",sliderInput(midtones,"sdrMidtonesSlider"));toneForm->addRow("Highlights",sliderInput(highlights,"sdrHighlightsSlider"));
    for(auto* input:{shadows,midtones,highlights})input->setToolTip(video?
        "Adjust tonal exposure in the selected range. Zero is neutral. Applies only to HDR-to-SDR video.":
        "Adjust tonal exposure in the selected range. Zero is neutral. Applies only to SDR outputs and new gain-map SDR bases.");
    auto* resetTone=new QPushButton("Reset SDR tone mapping");resetTone->setObjectName("resetSdrToneMapping");toneForm->addRow(resetTone);
    QObject::connect(resetTone,&QPushButton::clicked,group,[this]{
        if(shader)shader->setChecked(false);
        enabled->setChecked(true);autoRange->setChecked(true);autoCurve->setCurrentIndex(0);curveMode->setCurrentIndex(2);
        autoShoulder->setChecked(false);
        autoThreshold->setChecked(true);thresholdAbl->setCurrentIndex(0);codeValues->setChecked(true);
        mapper->setCurrentIndex(1);color->setCurrentIndex(int(Options{}.sdr_color_mapping));shoulder->setValue(qRound(Options{}.sdr_shoulder*100.f));range->setValue(2000);
        for(auto* input:{shadows,midtones,highlights})input->setValue(0.);
        update();
    });
    if(video) {
        group->setObjectName("videoSdrToneMapping");
        enabled->setToolTip("Map HDR highlights into SDR video. Off clips above 203 nits.");
        autoRange->setToolTip("Measure the range of each frame. SKIV uses its 99.94th-percentile peak by default. V2 uses the measured maximum.");
        for(auto* widget:group->findChildren<QWidget*>()) {
            auto name=widget->objectName();
            if(name.startsWith("sdr")||name=="resetSdrToneMapping") {
                name[0]=name[0].toUpper();
                widget->setObjectName("video"+name);
            }
        }
    }
    update();
    return group;
}
QList<QWidget*> MainWindow::ToneControls::settings() const {
    return {shader,enabled,mapper,color,shoulder,range,autoRange,autoShoulder,autoThreshold,thresholdAbl,autoCurve,curveMode,codeValues,shadows,midtones,highlights};
}
void MainWindow::ToneControls::sync() {
    rangeInput->setValue(range->value());
    for(auto* input:{shadows,midtones,highlights}) {
        auto* slider=input->parentWidget()->findChild<QSlider*>();
        slider->setValue(qRound(input->value()*100));
    }
    update();
}
void MainWindow::ToneControls::update() {
    const int mapperId=mapper->currentData().toInt();
    const bool tone=enabled->isChecked(),mpcvr=mapperId==6;
    const bool skiv=mapperId>=3&&mapperId<=5,customSkiv=mapperId==4||mapperId==5,manualSkiv=mapperId==5;
    if(shader)shader->setEnabled(tone&&(skiv||mpcvr));
    const bool tonalControls=tone&&!mpcvr&&(!skiv||manualSkiv);
    const bool rangeControls=tone&&!mpcvr&&(!skiv||customSkiv);
    const bool adaptiveShoulder=customSkiv&&autoShoulder->isChecked();
    const bool automaticThreshold=adaptiveShoulder||(customSkiv&&autoThreshold->isChecked());
    autoShoulder->setEnabled(tone&&customSkiv);
    autoThreshold->setEnabled(tone&&customSkiv&&!adaptiveShoulder);
    thresholdAbl->setEnabled(tone&&automaticThreshold);
    curveMode->setEnabled(tone&&manualSkiv);
    autoCurve->setEnabled(tone&&mapperId==4);
    mapper->setEnabled(tone);color->setEnabled(tonalControls);
    shadows->parentWidget()->setEnabled(tonalControls);
    midtones->parentWidget()->setEnabled(tonalControls);
    highlights->parentWidget()->setEnabled(tonalControls);
    shoulder->setEnabled(rangeControls&&!automaticThreshold);
    const bool manualRange=rangeControls&&!autoRange->isChecked();
    range->setEnabled(manualRange);rangeInput->setEnabled(manualRange);
    autoRange->setEnabled(rangeControls);
    codeValues->setEnabled(rangeControls&&!adaptiveShoulder);
    const bool encoded=codeValues->isChecked()&&!adaptiveShoulder;
    shoulderLabel->setText(encoded?"HDR reserve":"SDR shoulder");
    // The stored slider position always represents the fraction below the knee.
    shoulder->setInvertedAppearance(encoded);
    shoulder->setInvertedControls(encoded);
    const int percent=encoded?100-shoulder->value():shoulder->value();
    const auto gamma=outputGamma?SdrVideoGamma(outputGamma->currentIndex()):SdrVideoGamma::srgb;
    const double fraction=shoulder->value()/100.;
    const double knee=encoded?linear_shoulder(fraction,gamma):fraction;
    shoulderValue->setText(automaticThreshold?QString("Auto"):QString("%1% (%2 nits)").arg(percent).arg(qRound(knee*203.)));
}
void MainWindow::ToneControls::apply(Options& o) const {
    o.sdr_shadows=float(shadows->value());o.sdr_midtones=float(midtones->value());o.sdr_highlights=float(highlights->value());o.sdr_color_mapping=static_cast<SdrColorMapping>(color->currentIndex());
    const SdrToneMapper mappers[]={SdrToneMapper::logarithmic,SdrToneMapper::extended_reinhard,SdrToneMapper::reinhard,SdrToneMapper::skiv,SdrToneMapper::skiv_custom,SdrToneMapper::skiv_manual,SdrToneMapper::mpcvr};
    o.sdr_tone_mapper=mappers[std::clamp(mapper->currentData().toInt(),0,6)];
    o.sdr_tone_map=enabled->isChecked();o.sdr_shoulder=shoulder->value()/100.f;o.sdr_hdr_range_nits=range->value();o.sdr_auto_hdr_range=autoRange->isChecked();
    const bool adaptive=o.sdr_tone_mapper==SdrToneMapper::skiv_custom||o.sdr_tone_mapper==SdrToneMapper::skiv_manual;
    o.sdr_curve_mode=o.sdr_tone_mapper==SdrToneMapper::skiv_manual?SdrCurveMode(curveMode->currentIndex()):SdrCurveMode::full_range;
    if(autoCurve->currentIndex()>0)o.sdr_auto_tone_mode=SdrAutoToneMode(autoCurve->currentIndex()-1);
    o.sdr_auto_tone_curve=o.sdr_tone_mapper==SdrToneMapper::skiv_custom&&autoCurve->currentIndex()>0;
    o.sdr_auto_shoulder=adaptive&&autoShoulder->isChecked();
    if(o.sdr_auto_shoulder||codeValues->isChecked())o.sdr_shoulder_gamma=outputGamma?SdrVideoGamma(outputGamma->currentIndex()):SdrVideoGamma::srgb;
    else o.sdr_shoulder_gamma.reset();
    o.sdr_auto_hdr_threshold=adaptive&&!o.sdr_auto_shoulder&&autoThreshold->isChecked();
    o.sdr_threshold_abl_stops=.5f*thresholdAbl->currentIndex();
}
QWidget* MainWindow::buildVideoControls() {
    auto* panel=new QWidget;
    auto* layout=new QVBoxLayout(panel);
    layout->setContentsMargins(14,16,14,16);
    layout->setSpacing(14);
    auto* general=new QFormLayout;
    videoMode_=combo({"Automatic","Process pixels"},"videoConversionMode");
    videoMode_->setToolTip("Automatic keeps source pixel values when possible. Process pixels uses the float32 pipeline for every frame.");
    general->addRow("Mode",videoMode_);
    layout->addLayout(general);
    videoAcceptGif_=check("Accept GIF formats","videoAcceptGif",appSettings().value("video/acceptGif",false).toBool());
    videoAcceptGif_->setToolTip("Include GIF and animated images such as APNG, animated WebP, JXL, AVIF and HEIF in the video tab filter.");
    connect(videoAcceptGif_,&QCheckBox::toggled,this,[this](bool on){
        appSettings().setValue("video/acceptGif",on);
        if(!instantBeforeVideo_)return;
        auto expected=[](const QString& original,bool acceptGif){
            auto query=original.trimmed();
            if(query.isEmpty())return QString(acceptGif?"$vid || $gif":"$vid");
            if(query.contains("||"))query="("+query+")";
            return query+(acceptGif?" && ($vid || $gif)":" && $vid");
        };
        if(instant_->text()==expected(*instantBeforeVideo_,!on)) {
            const QSignalBlocker blocker(instant_);
            instant_->setText(expected(*instantBeforeVideo_,on));
            updateFilter();
        }
    });
    layout->addWidget(videoAcceptGif_);

    auto* formats=new QGroupBox("Output");
    auto* formatForm=new QFormLayout(formats);
    videoCodec_=combo({"H.264 / AVC","H.265 / HEVC","AV1"},"videoOutputCodec");
    videoCodec_->setCurrentIndex(int(VideoCodec::hevc));
    videoContainer_=combo({"MP4","Matroska (MKV)","QuickTime (MOV)","WebM"},"videoOutputContainer");
    videoTransfer_=combo({"Auto · follow source","SDR","HDR · PQ","HDR · HLG"},"videoOutputTransfer");
    videoTransfer_->setToolTip("Auto follows the source transfer when supported by the selected codec and bit depth. PQ and HLG require an HDR source.");
    videoSdrGamma_=combo({"Auto","Rec.709","Gamma 2.2","Gamma 2.4 (BT.1886)","sRGB"},"videoSdrGamma");
    videoSdrGamma_->setToolTip("Auto keeps the source transfer when possible and uses Rec.709 for rendered frames. Explicit curves use CPU pixel processing. Gamma 2.4 targets BT.1886 displays.");
    videoDepth_=combo({"Auto","8 bit","10 bit","12 bit"},"videoOutputDepth");
    videoDepth_->setItemData(0,0);videoDepth_->setItemData(1,8);videoDepth_->setItemData(2,10);videoDepth_->setItemData(3,12);
    videoChroma_=combo({"4:2:0","4:2:2","4:4:4"},"videoOutputChroma");
    formatForm->addRow("Codec",videoCodec_);
    formatForm->addRow("Container",videoContainer_);
    formatForm->addRow("Dynamic range",videoTransfer_);
    formatForm->addRow("SDR gamma",videoSdrGamma_);
    formatForm->addRow("Bit depth",videoDepth_);
    formatForm->addRow("Chroma subsampling",videoChroma_);
    layout->addWidget(formats);

    auto* encoder=new QGroupBox("Video encoder");
    videoEncoderForm_=new QFormLayout(encoder);
    videoEncoder_=combo({"x265 (CPU)","SVT-AV1 (CPU)","NVIDIA NVENC (GPU)"},"videoEncoder");
    videoEncoder_->setToolTip("Uses the selected encoder from your FFmpeg installation. NVENC also requires a compatible NVIDIA GPU and driver.");
    videoPreset_=combo({},"videoEncoderPreset");
    videoTune_=combo({},"videoEncoderTune");
    videoRate_=combo({},"videoRateControl");
    videoFactor_=spin(0,63,23,"videoQualityFactor");
    videoFactor_->setToolTip("Lower CRF or QP generally gives higher quality and larger files.");
    videoBitrate_=spin(100,100000,6000,"videoBitrate");
    videoBitrate_->setSingleStep(100);
    videoBitrate_->setSuffix(" kb/s");
    videoParameters_=new QLineEdit;
    videoParameters_->setObjectName("videoEncoderParameters");
    videoParameters_->setPlaceholderText("key=value:key=value");
    videoParameters_->setToolTip("Advanced options for the selected encoder, passed as a colon-separated list.");
    auto* reset=new QPushButton("Reset encoder settings");
    reset->setObjectName("resetVideoEncoder");
    videoEncoderForm_->addRow("Encoder",videoEncoder_);
    videoEncoderForm_->addRow("Encoder preset",videoPreset_);
    videoEncoderForm_->addRow("Tune",videoTune_);
    videoEncoderForm_->addRow("Rate control",videoRate_);
    videoEncoderForm_->addRow("Quality factor",videoFactor_);
    videoEncoderForm_->addRow("Target bitrate",videoBitrate_);
    videoEncoderForm_->addRow("Encoder parameters",videoParameters_);
    videoEncoderForm_->addRow(reset);
    layout->addWidget(encoder);

    auto* audio=new QGroupBox("Audio");
    videoAudioForm_=new QFormLayout(audio);
    videoAudio_=combo({"Auto","Copy source tracks","AAC","Opus","No audio"},"videoAudioMode");
    videoAudio_->setToolTip("Auto uses AAC in MP4 and MOV, copies the audio in MKV, and uses Opus in WebM. Copy requires audio supported by the container.");
    videoAudioBitrate_=spin(32,960,192,"videoAudioBitrate");
    videoAudioBitrate_->setSuffix(" kb/s");
    videoAudioForm_->addRow("Audio codec",videoAudio_);
    videoAudioForm_->addRow("Audio bitrate",videoAudioBitrate_);
    layout->addWidget(audio);

    videoGpuToneMapping_=check("GPU HDR-to-SDR tone mapping (BT.2390)","videoGpuToneMapping");
    videoGpuToneMapping_->setToolTip("Use FFmpeg’s libplacebo tone mapper in Automatic mode. Requires a Vulkan-capable device and an FFmpeg build with libplacebo.");
    layout->addWidget(videoGpuToneMapping_);
    videoTone_.outputGamma=videoSdrGamma_;
    layout->addWidget(videoTone_.build(true));
    connect(videoSdrGamma_,&QComboBox::currentIndexChanged,this,[this]{videoTone_.update();});
    auto* processing=new QGroupBox("Pixel processing");
    auto* processingForm=new QFormLayout(processing);
    videoExposure_=real(-3,3,0,.1,"videoExposure");
    videoExposure_->setSuffix(" EV");
    videoMaxEdge_=spin(0,65535,0,"videoMaxEdge");
    videoMaxEdge_->setSpecialValueText("Original size");
    processingForm->addRow("Exposure",videoExposure_);
    processingForm->addRow("Maximum edge",videoMaxEdge_);
    layout->addWidget(processing);
    layout->addStretch();

    for(auto* box:{videoMode_,videoCodec_,videoContainer_,videoTransfer_,videoSdrGamma_,videoDepth_,videoEncoder_,videoRate_,videoAudio_})
        connect(box,&QComboBox::currentIndexChanged,this,[this]{updateVideoControls();updateCounts();});
    connect(reset,&QPushButton::clicked,this,[this]{loadVideoEncoderSettings(true);updateVideoControls();});
    connect(videoGpuToneMapping_,&QCheckBox::toggled,this,&MainWindow::updateVideoControls);
    connect(videoMaxEdge_,&QSpinBox::valueChanged,this,&MainWindow::updateCounts);
    connect(videoExposure_,&QDoubleSpinBox::valueChanged,this,&MainWindow::updateCounts);
    return panel;
}

QWidget* MainWindow::buildAnimationControls() {
    auto* panel=new QWidget;
    auto* layout=new QVBoxLayout(panel);
    layout->setContentsMargins(14,16,14,16);
    layout->setSpacing(14);

    auto* output=new QGroupBox("Animation output");
    auto* form=new QFormLayout(output);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    animationFormat_=combo({"GIF","WebP","PNG (APNG)","JPEG XL","AVIF"},"animationFormat");
    animationFormat_->setCurrentIndex(int(AnimationOutput{}.format));
    animationTransfer_=combo({"SDR","HDR · PQ","HDR · HLG","HDR · Linear JXL","HDR · scRGB JXL"},"animationTransfer");
    animationRate_=real(.001,1000,1000000./AnimationOutput{}.delayUs,.1,"animationFrameRate");
    animationRate_->setToolTip("Frame rate in Hz, or the time one frame stays on screen in milliseconds. Applies to each frame from animated images.");
    animationMilliseconds_=check("Milliseconds","animationMilliseconds");
    animationSlowMotion_=check("Slow motion","animationSlowMotion");
    animationSlowMotion_->setToolTip("Keep every decoded video frame and play it at the chosen rate. At 1 Hz, one second of 24 Hz video becomes 24 seconds.");
    animationStack_=combo({"Off","First frame","Previous frames"},"animationStack");
    animationStack_->setToolTip("Use the first frame or the accumulated previous frames behind transparent areas.");
    animationResize_=combo({"Off","Fit (upscale)","Fit (downscale)","Fill (upscale)","Fill (downscale)"},"animationResize");
    animationResize_->setToolTip("Upscale uses the largest input width and height. Downscale uses the smallest. Fit keeps the entire frame visible. Fill crops to cover the canvas.");
    animationAlignment_=combo({"Top left","Top","Top right","Left","Center","Right","Bottom left","Bottom","Bottom right"},"animationAlignment");
    animationAlignment_->setCurrentIndex(4);
    animationAlignment_->setToolTip("Place smaller frames on a shared canvas. Empty space follows the transparency setting in Conversion.");
    animationEdge_=spin(0,65535,0,"animationMaxEdge");
    animationEdge_->setSpecialValueText("Original size");
    animationEdge_->setSuffix(" px");
    animationAsVideo_=check("Output as video","animationAsVideo");
    animationAsVideo_->setToolTip("Use the Video tab’s output settings for a silent video. Every frame uses the global frame timing.");
    form->addRow(animationAsVideo_);
    animationGifIndexedColor_=check("Optimize GIF indexed color","animationGifIndexedColor",AnimationOutput{}.gifIndexedColor);
    animationGifIndexedColor_->setToolTip("Build an optimized color palette for each frame. Off uses a fixed palette for all frames.");
    form->addRow(animationGifIndexedColor_);
    form->addRow("Format",animationFormat_);
    form->addRow("Dynamic range",animationTransfer_);
    form->addRow("Frame timing",animationRate_);
    form->addRow(animationMilliseconds_);
    form->addRow(animationSlowMotion_);
    form->addRow("Stack frames",animationStack_);
    form->addRow("Resize",animationResize_);
    form->addRow("Alignment",animationAlignment_);
    form->addRow("Max edge",animationEdge_);
    auto* ordering=new QLabel("Reorder the images in the Reorder tab.");
    ordering->setWordWrap(true);
    form->addRow(ordering);
    auto* reset=new QPushButton("Reset GIF settings");
    reset->setObjectName("resetAnimationSettings");
    form->addRow(reset);
    connect(reset,&QPushButton::clicked,this,&MainWindow::resetAnimationSettings);
    layout->addWidget(output);

    const auto settingsSection=[layout](const QString& hint,const char* name) {
        auto* section=new QWidget;
        section->setObjectName(name);
        auto* rows=new QVBoxLayout(section);
        rows->setContentsMargins(0,0,0,0);
        rows->setSpacing(layout->spacing());
        auto* shared=new QLabel(hint);
        shared->setWordWrap(true);
        rows->addWidget(shared);
        layout->addWidget(section);
        return rows;
    };
    auto* imageSettings=settingsSection("Edit shared settings in Conversion.","animationImageSettings");
    animationImageSettings_=imageSettings->parentWidget();
    auto* videoSettings=settingsSection("Edit shared settings in Video. Exports without audio.","animationVideoSettings");
    animationVideoSettings_=videoSettings->parentWidget();
    const auto summary=[this](QVBoxLayout* section,auto& entries,const QString& title,const QList<std::pair<QString,QWidget*>>& fields) {
        auto* group=new QGroupBox(title);
        auto* rows=new QFormLayout(group);
        rows->setRowWrapPolicy(QFormLayout::WrapLongRows);
        for(const auto& [name,field]:fields) {
            auto* value=new QLabel;
            value->setObjectName(field->objectName()+"Summary");
            value->setTextFormat(Qt::PlainText);
            value->setWordWrap(true);
            rows->addRow(name,value);
            entries.append({field,value});
            const auto changed=[this]{if(animationConversionActive())updateAnimationSummary();};
            if(auto* box=qobject_cast<QComboBox*>(field))connect(box,&QComboBox::currentIndexChanged,this,changed);
            if(auto* box=qobject_cast<QCheckBox*>(field))connect(box,&QCheckBox::toggled,this,changed);
            if(auto* spinBox=qobject_cast<QSpinBox*>(field))connect(spinBox,&QSpinBox::valueChanged,this,changed);
            if(auto* spinBox=qobject_cast<QDoubleSpinBox*>(field))connect(spinBox,&QDoubleSpinBox::valueChanged,this,changed);
            if(auto* slider=qobject_cast<QSlider*>(field))connect(slider,&QSlider::valueChanged,this,changed);
            if(auto* edit=qobject_cast<QLineEdit*>(field))connect(edit,&QLineEdit::textChanged,this,changed);
        }
        section->addWidget(group);
    };
    const auto toneSummary=[&](QVBoxLayout* section,auto& entries,const ToneControls& tone) {
        summary(section,entries,"SDR tone mapping",{{"HDR tone mapping",tone.enabled},{"Tone mapper",tone.mapper},
            {"Auto shoulder",tone.autoShoulder},{"Reserve HDR code values",tone.codeValues},{"SDR shoulder",tone.shoulder},{"Auto HDR range",tone.autoRange},{"HDR range cap",tone.range},
            {"Color mapping",tone.color},{"Auto HDR threshold",tone.autoThreshold},{"Threshold ABL",tone.thresholdAbl},{"Auto tone (HDR)",tone.autoCurve},{"Tone curve mode",tone.curveMode},{"Shadows",tone.shadows},
            {"Midtones",tone.midtones},{"Highlights",tone.highlights}});
    };
    summary(imageSettings,animationImageSummary_,"Quality and source settings",{{"Quality preset",preset_},{"JPEG / AVIF / WebP quality",quality_},{"JXL distance",distance_},{"JXL effort",jxlEffort_},
        {"AVIF max depth",avifDepth_},{"PNG auto bit depth",autoBitDepth_},{"PNG bit depth",pngDepth_},
        {"Gain map reconstruction",reconstruction_},{"Transparency background",transparencyBackground_}});
    toneSummary(imageSettings,animationImageSummary_,stillTone_);
    summary(imageSettings,animationImageSummary_,"Pixel processing",{{"Conversion mode",mode_},{"Exposure",exposure_},{"Conversion max edge",maxEdge_},
        {"sRGB clamp",srgbClamp_},{"Extended BT.2020",bt2020_},{"Convert scRGB gamut to BT.2020",convertGamut_}});
    summary(imageSettings,animationImageSummary_,"RAW rendering",{{"HDR mode",rawMode_},{"Auto exposure",rawAutoExposure_},{"Protect highlights",rawProtectHighlights_},
        {"Exposure",rawExposure_},{"White balance",wb_},{"Temperature",kelvin_},{"HDR boost target",nits_},{"HDR shoulder",shoulder_},
        {"Highlight stops",highlight_},{"Shadows",shadows_},{"Midtones",midtones_},{"Highlights",highlights_},
        {"Camera look",cameraLook_},{"Linear HDR",linearHdr_},{"Disable HDR boost",disableRawBoost_}});
    summary(videoSettings,animationVideoSummary_,"Video output",{{"Mode",videoMode_},{"Codec",videoCodec_},{"Container",videoContainer_},
        {"Dynamic range",videoTransfer_},{"SDR gamma",videoSdrGamma_},{"Bit depth",videoDepth_},{"Chroma subsampling",videoChroma_}});
    summary(videoSettings,animationVideoSummary_,"Video encoder",{{"Encoder",videoEncoder_},{"Encoder preset",videoPreset_},{"Tune",videoTune_},
        {"Rate control",videoRate_},{"Quality factor",videoFactor_},{"Target bitrate",videoBitrate_},{"Encoder parameters",videoParameters_}});
    toneSummary(videoSettings,animationVideoSummary_,videoTone_);
    summary(videoSettings,animationVideoSummary_,"Pixel processing",{{"Exposure",videoExposure_},{"Maximum edge",videoMaxEdge_}});
    layout->addStretch();

    connect(animationAsVideo_,&QCheckBox::toggled,this,[this]{
        updateOutputQueueProfile();updateAnimationControls();
    });
    connect(animationFormat_,&QComboBox::currentIndexChanged,this,&MainWindow::updateAnimationControls);
    connect(animationTransfer_,&QComboBox::currentIndexChanged,this,&MainWindow::updateAnimationSummary);
    connect(animationMilliseconds_,&QCheckBox::toggled,this,&MainWindow::updateAnimationControls);
    connect(animationEdge_,&QSpinBox::valueChanged,this,&MainWindow::updateCounts);
    connect(animationRate_,&QDoubleSpinBox::valueChanged,this,[this](double value) {
        animationDelayUs_=unsigned(qRound(animationMilliseconds_->isChecked()?value*1000.:1000000./value));
        animationDelayUs_=std::clamp(animationDelayUs_,1000u,600000000u);
        const bool asVideo=animationAsVideo_->isChecked();
        const unsigned minimum=!asVideo&&AnimationFormat(animationFormat_->currentIndex())==AnimationFormat::gif?10000u:1000u;
        list_->setCardTiming(std::max(animationDelayUs_,minimum),minimum,animationMilliseconds_->isChecked(),!asVideo);
        list_->clearCardDelays();
    });
    updateAnimationControls();
    return panel;
}

bool MainWindow::animationConversionActive() const {
    return animationPage_&&findChild<QTabWidget*>("settingsTabs")->currentWidget()==animationPage_;
}

void MainWindow::resetAnimationSettings() {
    const AnimationOutput defaults;
    animationDelayUs_=defaults.delayUs;
    animationAsVideo_->setChecked(false);
    animationFormat_->setCurrentIndex(int(defaults.format));
    animationTransfer_->setCurrentIndex(int(defaults.transfer));
    animationGifIndexedColor_->setChecked(defaults.gifIndexedColor);
    animationMilliseconds_->setChecked(false);
    animationSlowMotion_->setChecked(defaults.slowMotion);
    animationStack_->setCurrentIndex(int(defaults.placement.stack));
    animationResize_->setCurrentIndex(int(defaults.placement.resize));
    animationAlignment_->setCurrentIndex(int(defaults.placement.vertical*3+defaults.placement.horizontal));
    animationEdge_->setValue(0);
    updateAnimationControls();
    list_->clearCardDelays();
}

void MainWindow::updateAnimationControls() {
    const auto format=AnimationFormat(animationFormat_->currentIndex());
    const bool sdrOnly=format==AnimationFormat::gif||format==AnimationFormat::webp;
    const QSignalBlocker transferBlocker(animationTransfer_), rateBlocker(animationRate_);
    auto* model=static_cast<QStandardItemModel*>(animationTransfer_->model());
    for(int i=0;i<animationTransfer_->count();++i) {
        const bool enabled=i==0||(!sdrOnly&&(i<=int(AnimationTransfer::hlg)||format==AnimationFormat::jxl));
        model->item(i)->setEnabled(enabled);
    }
    if(animationTransfer_->currentIndex()<0||!model->item(animationTransfer_->currentIndex())->isEnabled())
        animationTransfer_->setCurrentIndex(0);
    const bool asVideo=animationAsVideo_->isChecked();
    animationFormat_->setEnabled(!asVideo);
    animationGifIndexedColor_->setEnabled(!asVideo&&format==AnimationFormat::gif);
    animationTransfer_->setEnabled(!asVideo&&!sdrOnly);

    const unsigned minimumDelay=!asVideo&&format==AnimationFormat::gif?10000u:1000u;
    const bool ms=animationMilliseconds_->isChecked();
    const auto delay=std::max(minimumDelay,animationDelayUs_);
    animationRate_->setDecimals(ms?3:4);
    animationRate_->setRange(ms?minimumDelay/1000.:1000000./600000000.,ms?600000.:1000000./minimumDelay);
    animationRate_->setSingleStep(ms?1.:.1);
    animationRate_->setSuffix(ms?" ms":" Hz");
    animationRate_->setValue(ms?delay/1000.:1000000./delay);
    list_->setCardTiming(delay,minimumDelay,ms,!asVideo);
    updateAnimationSummary();
}

void MainWindow::updateAnimationSummary() {
    const auto format=AnimationFormat(animationFormat_->currentIndex());
    const bool asVideo=animationAsVideo_->isChecked();
    animationImageSettings_->setVisible(!asVideo);
    animationVideoSettings_->setVisible(asVideo);
    const auto& tone=asVideo?videoTone_:stillTone_;
    const bool sdr=animationTransfer_->currentIndex()==int(AnimationTransfer::sdr);
    const auto& entries=asVideo?animationVideoSummary_:animationImageSummary_;
    for(const auto& [field,label]:entries) {
        QString text;
        if(const auto* box=qobject_cast<QComboBox*>(field))text=box->currentText();
        if(const auto* box=qobject_cast<QCheckBox*>(field))text=box->isChecked()?"On":"Off";
        if(const auto* spinBox=qobject_cast<QSpinBox*>(field))text=spinBox->text();
        if(const auto* spinBox=qobject_cast<QDoubleSpinBox*>(field))text=QString::number(spinBox->value(),'g',5)+spinBox->suffix();
        if(const auto* edit=qobject_cast<QLineEdit*>(field))text=edit->text().isEmpty()?QString("Default"):edit->text();
        if(field==tone.shoulder) {
            text=tone.shoulderValue->text();
            auto* form=static_cast<QFormLayout*>(label->parentWidget()->layout());
            static_cast<QLabel*>(form->labelForField(label))->setText(tone.shoulderLabel->text());
        }
        if(field==tone.range)text=QString("%1 nits").arg(tone.range->value());
        bool applies=field->isEnabled();
        if(asVideo) {
            const int row=videoEncoderForm_->indexOf(field);
            if(row>=0) {
                auto* summaryForm=static_cast<QFormLayout*>(label->parentWidget()->layout());
                summaryForm->setRowVisible(label,videoEncoderForm_->isRowVisible(field));
                if(field==videoFactor_)
                    static_cast<QLabel*>(summaryForm->labelForField(label))->setText(
                        static_cast<QLabel*>(videoEncoderForm_->labelForField(field))->text());
            }
        } else {
            if(tone.group->isAncestorOf(field))applies&=sdr;
            if(field==avifDepth_)applies&=format==AnimationFormat::avif;
            if(field==distance_||field==jxlEffort_)applies&=format==AnimationFormat::jxl;
            if(field==quality_)applies&=format==AnimationFormat::avif||format==AnimationFormat::webp;
            if(field==autoBitDepth_||field==pngDepth_)applies&=format==AnimationFormat::png&&sdr;
        }
        label->setText(text);
        label->setEnabled(applies);
    }
}

AnimationOutput MainWindow::animationTarget() const {
    AnimationOutput result;
    result.format=AnimationFormat(animationFormat_->currentIndex());
    result.transfer=AnimationTransfer(animationTransfer_->currentIndex());
    if(animationAsVideo_->isChecked())result.video=videoTarget();
    result.delayUs=std::max(!result.video&&result.format==AnimationFormat::gif?10000u:1000u,animationDelayUs_);
    result.slowMotion=animationSlowMotion_->isChecked();
    result.gifIndexedColor=animationGifIndexedColor_->isChecked();
    result.placement.stack=AnimationStack(animationStack_->currentIndex());
    result.placement.resize=AnimationResize(animationResize_->currentIndex());
    result.placement.horizontal=unsigned(animationAlignment_->currentIndex()%3);
    result.placement.vertical=unsigned(animationAlignment_->currentIndex()/3);
    return result;
}

void MainWindow::convertAnimationFiles(QStringList paths,QList<unsigned> delays,bool reuseJob,bool quick) {
    if(paths.isEmpty()||routingToken_||(!quick&&!reuseJob&&queue_->busy())||(updater_&&updater_->installing()))return;
    try {
        const auto& queueProfile=outputProfiles_[animationAsVideo_->isChecked()];
        const auto directory=sourceFolder_->isChecked()?QString{}:queueProfile.directory.trimmed();
        if(directory.isEmpty()&&!sourceFolder_->isChecked())throw std::invalid_argument("Choose an output folder");
        auto target=animationTarget();
        auto options=optionsForTarget(Target::png);
        if(target.video) {
            options.exposure=target.video->processPixels?float(videoExposure_->value()):0.f;
            options.max_edge=unsigned(videoMaxEdge_->value());
            videoTone_.apply(options);
        }
        const auto edge=unsigned(animationEdge_->value());
        if(edge)options.max_edge=options.max_edge?std::min(options.max_edge,edge):edge;
        options.mode=Mode::process;
        const bool reuseQuick=quick&&quickJob_>=0;
        const auto batch=reuseJob?viewedJob_:reuseQuick?quickJob_:nextJob_;
        target.inputs=std::move(paths);
        if(!target.video) {
            for(auto& delay:delays)if(delay)delay=std::max(delay,target.format==AnimationFormat::gif?10000u:1000u);
            target.inputDelaysUs=std::move(delays);
        }
        auto job=makeAnimationJob(directory,options,std::move(target),outputLayout(batch,quick));
        startConversion({std::move(job)},batch,false,quick,reuseJob,reuseQuick,quick,directory,queueProfile.parallelJobs);
    } catch(const std::exception& error) {
        reportError(QString::fromUtf8(error.what()));
    }
}

void MainWindow::loadVideoEncoderSettings(bool reset) {
    const auto& encoder=videoEncoderSettings(VideoCodec(videoCodec_->currentIndex()),VideoEncoder(videoEncoder_->currentIndex()));
    videoSettingsEncoder_=encoder.name;
    auto settings=appSettings();
    settings.beginGroup("video/encoder/"+encoder.name);
    if(reset)settings.remove("");
    const QSignalBlocker blockPreset(videoPreset_), blockTune(videoTune_), blockRate(videoRate_);
    const auto select=[](QComboBox* box,const QVariant& value) {
        box->setCurrentIndex(std::max(0,box->findData(value)));
    };
    videoPreset_->clear();
    for(const auto& preset:encoder.presets)videoPreset_->addItem(preset,preset);
    select(videoPreset_,settings.value("preset",encoder.defaultPreset));

    videoTune_->clear();
    videoTune_->addItem("None",QString{});
    for(const auto& tune:encoder.tunes)videoTune_->addItem(tune,tune);
    select(videoTune_,settings.value("tune",QString{}));

    static const QStringList names={"Constant rate factor (CRF)","Constant QP","Variable bitrate","Lossless"};
    videoRate_->clear();
    for(auto rate:encoder.rates)videoRate_->addItem(names[int(rate)],int(rate));
    select(videoRate_,settings.value("rate",int(encoder.rates.front())).toInt());
    videoFactor_->setMaximum(encoder.maximumFactor);
    videoFactor_->setValue(settings.value("factor",encoder.defaultFactor).toInt());
    videoBitrate_->setValue(settings.value("bitrate",6000).toInt());
    videoParameters_->setText(settings.value("parameters").toString());
}

void MainWindow::saveVideoEncoderSettings() const {
    if(videoSettingsEncoder_.isEmpty())return;
    auto settings=appSettings();
    settings.beginGroup("video/encoder/"+videoSettingsEncoder_);
    settings.setValue("preset",videoPreset_->currentData());
    settings.setValue("tune",videoTune_->currentData());
    settings.setValue("rate",videoRate_->currentData());
    settings.setValue("factor",videoFactor_->value());
    settings.setValue("bitrate",videoBitrate_->value());
    settings.setValue("parameters",videoParameters_->text());
}

void MainWindow::updateVideoControls() {
    const auto allow=[](QComboBox* box,auto enabled,int fallback=0) {
        const QSignalBlocker blocker(box);
        auto* model=static_cast<QStandardItemModel*>(box->model());
        for(int i=0;i<box->count();++i)model->item(i)->setEnabled(enabled(i));
        if(box->currentIndex()<0||!enabled(box->currentIndex()))box->setCurrentIndex(fallback);
    };
    const auto codec=VideoCodec(std::max(0,videoCodec_->currentIndex()));
    videoEncoder_->setItemText(int(VideoEncoder::software),
        codec==VideoCodec::h264?"x264 (CPU)":codec==VideoCodec::hevc?"x265 (CPU)":"libaom (CPU)");
    allow(videoEncoder_,[codec](int i){return i!=int(VideoEncoder::svt)||codec==VideoCodec::av1;});
    const auto backend=VideoEncoder(videoEncoder_->currentIndex());
    const auto& encoder=videoEncoderSettings(codec,backend);
    if(encoder.name!=videoSettingsEncoder_) {
        saveVideoEncoderSettings();
        loadVideoEncoderSettings();
    }
    allow(videoContainer_,[codec](int i){return supportsVideoContainer(codec,VideoContainer(i));});
    const auto container=VideoContainer(videoContainer_->currentIndex());
    allow(videoTransfer_,[codec](int i){return codec!=VideoCodec::h264||i<=int(VideoTransfer::sdr);});
    const auto transfer=VideoTransfer(videoTransfer_->currentIndex());
    const bool hdr=transfer==VideoTransfer::pq||transfer==VideoTransfer::hlg;
    allow(videoDepth_,[&](int i) {
        const int depth=videoDepth_->itemData(i).toInt();
        return (!hdr||depth!=8)&&supportsVideoDepth(codec,backend,depth);
    });
    allow(videoChroma_,[backend](int i){return i==0||backend==VideoEncoder::software;});
    videoChroma_->setEnabled(backend==VideoEncoder::software);
    allow(videoAudio_,[container](int i){return supportsVideoAudio(container,VideoAudio(i));});

    const auto rate=VideoRate(videoRate_->currentData().toInt());
    videoEncoderForm_->setRowVisible(videoTune_,!encoder.tunes.isEmpty());
    videoEncoderForm_->setRowVisible(videoParameters_,!encoder.parametersFlag.isEmpty());
    videoEncoderForm_->setRowVisible(videoFactor_,rate==VideoRate::crf||rate==VideoRate::cqp);
    static_cast<QLabel*>(videoEncoderForm_->labelForField(videoFactor_))->setText(rate==VideoRate::cqp?"Quantizer (QP)":"Quality factor (CRF)");
    videoEncoderForm_->setRowVisible(videoBitrate_,rate==VideoRate::bitrate);
    const auto audio=VideoAudio(videoAudio_->currentIndex());
    const bool opus=audio==VideoAudio::opus||(audio==VideoAudio::automatic&&container==VideoContainer::webm);
    videoAudioBitrate_->setMaximum(opus?512:960);
    videoAudioForm_->setRowVisible(videoAudioBitrate_,audio==VideoAudio::aac||opus||
        (audio==VideoAudio::automatic&&container!=VideoContainer::mkv));
    videoSdrGamma_->setEnabled(!hdr);
    videoGpuToneMapping_->setEnabled(!hdr&&videoMode_->currentIndex()==0&&videoSdrGamma_->currentIndex()==int(SdrVideoGamma::automatic));
    videoTone_.group->setEnabled(!hdr&&!(videoGpuToneMapping_->isEnabled()&&videoGpuToneMapping_->isChecked()));
    videoExposure_->setEnabled(videoMode_->currentIndex()==1);
}

void MainWindow::updateOutputQueueProfile() {
    if(videoConversionActive())videoQueueProfile_=true;
    else if(animationConversionActive())videoQueueProfile_=animationAsVideo_->isChecked();
    else if(findChild<QTabWidget*>("settingsTabs")->currentIndex()==0)videoQueueProfile_=false;
    const auto& profile=outputProfiles_[videoQueueProfile_];
    output_->setText(profile.directory);
    workers_->setValue(profile.parallelJobs);
}

bool MainWindow::videoConversionActive() const {
    return videoPage_&&findChild<QTabWidget*>("settingsTabs")->currentWidget()==videoPage_;
}

VideoOutput MainWindow::videoTarget() const {
    VideoOutput output;
    output.codec=VideoCodec(videoCodec_->currentIndex());
    output.container=VideoContainer(videoContainer_->currentIndex());
    output.transfer=VideoTransfer(videoTransfer_->currentIndex());
    output.sdrGamma=SdrVideoGamma(std::max(0,videoSdrGamma_->currentIndex()));
    output.encoder=VideoEncoder(videoEncoder_->currentIndex());
    output.rate=VideoRate(videoRate_->currentData().toInt());
    output.depth=videoDepth_->currentData().toInt();
    output.chroma=VideoChroma(videoChroma_->currentIndex());
    output.audio=VideoAudio(videoAudio_->currentIndex());
    output.factor=videoFactor_->value();
    output.bitrate=videoBitrate_->value();
    output.audioBitrate=videoAudioBitrate_->value();
    output.preset=videoPreset_->currentData().toString();
    output.tune=videoTune_->currentData().toString();
    output.parameters=videoParameters_->text();
    output.processPixels=videoMode_->currentIndex()==1;
    output.gpuShader=videoTone_.shader->isEnabled()&&videoTone_.shader->isChecked();
    output.gpuToneMapping=videoGpuToneMapping_->isEnabled()&&videoGpuToneMapping_->isChecked();
    return output;
}
QWidget* MainWindow::buildControls() {
    auto* panel=new QWidget;panel->setObjectName("conversionControls");auto* layout=new QVBoxLayout(panel);layout->setContentsMargins(14,16,14,16);layout->setSpacing(14);
    auto* general=new QFormLayout;mode_=combo({"Preserve source values","Process pixels"},"conversionMode");mode_->setCurrentIndex(1);general->addRow("Mode",mode_);layout->addLayout(general);
    auto* outputFormats=new QGroupBox("Output formats · select one or more");outputFormats->setObjectName("outputFormats");auto* outputFormatsLayout=new QVBoxLayout(outputFormats);
    targets_=new OutputTargetList;targets_->setObjectName("conversionTargets");targets_->setSelectionMode(QAbstractItemView::NoSelection);targets_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    const QStringList targetNames={"JPEG · SDR","JPEG · gain map","JXL · SDR","JXL · linear HDR","AVIF · SDR / source","AVIF · PQ","AVIF · gain map","JXL · PQ","JXL · scRGB HDR","PNG · SDR / source","PNG · PQ","PNG · HLG","JXL · HLG","AVIF · HLG","WebP · SDR","JXL · gain map"};
    const QList<Target> targetOrder={Target::jpeg,Target::jpeg_gainmap,
        Target::png,Target::png_hdr,Target::png_hlg,
        Target::jxl,Target::jxl_linear,Target::jxl_scrgb,Target::jxl_pq,Target::jxl_hlg,Target::jxl_gainmap,
        Target::avif,Target::avif_pq,Target::avif_hlg,Target::avif_gainmap,Target::webp};
    for(const auto target:targetOrder) {
        const int id=int(target);auto* item=new QListWidgetItem(targetNames[id],targets_);
        item->setData(Qt::UserRole,id);item->setFlags(Qt::ItemIsEnabled|Qt::ItemIsUserCheckable);item->setCheckState(target==Target::avif?Qt::Checked:Qt::Unchecked);
        if(target==Target::png_hlg||target==Target::jxl_hlg||target==Target::avif_hlg)item->setToolTip("HLG uses a 1000-nit reference display. Values outside its representable range are clipped.");
        if(target==Target::jxl_gainmap)item->setToolTip("Encode an SDR base and HDR gain map. Use Full reconstruction to regenerate HDR from a JPEG, AVIF or HEIC gain-map source.");
    }
    targets_->viewport()->installEventFilter(this);
    outputFormatsLayout->addWidget(targets_);
    auto* targetActions=new QHBoxLayout;
    acceptSdr_=check("Accept SDR formats","acceptSdr",appSettings().value("conversion/acceptSdr",false).toBool());
    acceptSdr_->setToolTip("For HDR targets, include SDR sources using the SDR output equivalent. The scRGB target converts them to scRGB. PNG, JXL, JPEG, AVIF, HEIC and TIFF are checked for HDR/gain-map metadata. Linear sources (EXR, Radiance HDR, PFM, floating-point TIFF), JXR and RAW route to HDR without scanning pixel brightness.");
    connect(acceptSdr_,&QCheckBox::toggled,this,[](bool on){appSettings().setValue("conversion/acceptSdr",on);});
    targetActions->addWidget(acceptSdr_);targetActions->addStretch();
    auto* clearTargets=new QPushButton("None");clearTargets->setObjectName("clearTargets");clearTargets->setToolTip("Deselect all output formats.");targetActions->addWidget(clearTargets);
    auto* allTargets=new QPushButton("All");allTargets->setObjectName("allTargets");allTargets->setToolTip("Select all output formats available in the current conversion mode.");targetActions->addWidget(allTargets);
    connect(clearTargets,&QPushButton::clicked,this,[this]{const QSignalBlocker blocker(targets_);for(int i=0;i<targets_->count();++i)targets_->item(i)->setCheckState(Qt::Unchecked);updateMode();});
    connect(allTargets,&QPushButton::clicked,this,[this]{const QSignalBlocker blocker(targets_);for(int i=0;i<targets_->count();++i){auto* item=targets_->item(i);if(item->flags()&Qt::ItemIsEnabled)item->setCheckState(Qt::Checked);}updateMode();});
    outputFormatsLayout->addLayout(targetActions);
    acceptGif_=check("Accept GIF formats","acceptGif",appSettings().value("conversion/acceptGif",true).toBool());
    acceptGif_->setToolTip("Include GIF and animated images such as APNG, animated WebP, JXL, AVIF and HEIF in image conversion.");
    connect(acceptGif_,&QCheckBox::toggled,this,[](bool on){appSettings().setValue("conversion/acceptGif",on);});
    outputFormatsLayout->addWidget(acceptGif_);
    exif_=check("Keep EXIF","keepExif",true);exif_->setToolTip("Retain photographic EXIF, including camera, capture date, exposure and GPS, when present. Processed exports update orientation and dimensions; source raster offsets, thumbnails and maker notes are excluded.");transcode_=check("JXL lossless JPEG transcoding","jpegTranscoding");
    transcode_->setToolTip("Store eligible SDR JPEG coefficients directly in JXL without RGB decoding or additional image loss. Ignores the quality preset for these JPEGs; other inputs use their normal conversion path. Exposure or resizing disables transcoding. Enable Keep EXIF to allow original JPEG byte reconstruction.");
    outputFormatsLayout->addWidget(exif_);outputFormatsLayout->addWidget(transcode_);
    reconstruction_=combo({"Off","Auto","Full"},"gainMapReconstruction");reconstruction_->setCurrentIndex(1);
    reconstruction_->setToolTip("For gain-map inputs: Off transfers the source base/map; Auto repairs the gain map for SDR/source outputs; SDR pixel edits use the stored base without HDR reconstruction. Full reconstructs the complete image in F32 for any output target. Non-gain-map inputs are unaffected. Full requires Process pixels mode.");
    auto* reconstructionForm=new QFormLayout;reconstructionForm->addRow("Gain map reconstruction",reconstruction_);
    transparencyBackground_=combo({"White","Black","White (remove alpha)","Black (remove alpha)"},"transparencyBackground");transparencyBackground_->setCurrentIndex(1);
    transparencyBackground_->setToolTip("White / Black fill transparent areas in JPEG exports and retain alpha in other formats. Remove alpha fills transparent areas in every output format. Removing alpha while retaining a gain map requires Full reconstruction.");
    reconstructionForm->addRow("Transparency background color",transparencyBackground_);outputFormatsLayout->addLayout(reconstructionForm);
    layout->addWidget(outputFormats);
    auto* qualityGroup=new QGroupBox("Quality");auto* qualityLayout=new QFormLayout(qualityGroup);preset_=combo({"Lossless","High","Medium","Low","Custom"},"qualityPreset");preset_->setCurrentIndex(1);qualityLayout->addRow("Preset",preset_);
    auto* warning=new QLabel("JPEG remains lossy with every preset.");warning->setWordWrap(true);qualityLayout->addRow(warning);
    custom_=new QGroupBox("Custom quality");auto* customForm=new QFormLayout(custom_);quality_=spin(1,100,90,"codecQuality");distance_=real(0,3,0.5,0.05,"jxlDistance");avifDepth_=combo({"10 bit","12 bit","8 bit"},"avifDepth");downsize_=check("Halve gain-map dimensions","downsizeGainmap");
    jxlEffort_=spin(0,10,0,"jxlEffort");jxlEffort_->setSpecialValueText("Auto");
    jxlEffort_->setToolTip("JPEG XL encoder effort. Lower values encode faster. Lossless Float32 uses at least 4.");
    customForm->addRow("JPEG / AVIF / WebP",quality_);customForm->addRow("JXL distance",distance_);customForm->addRow("JXL effort",jxlEffort_);avifDepth_->setToolTip("Maximum AVIF depth. 8-bit sources remain 8-bit; AVIF supports up to 12 bits per channel.");customForm->addRow("AVIF max depth",avifDepth_);customForm->addRow(downsize_);qualityLayout->addRow(custom_);
    jxlXyb_=check("JXL XYB","jxlXyb",true);
    jxlXyb_->setToolTip("Allow lossy JPEG XL to use XYB when the embedded ICC profile matches sRGB or Display P3. Turn off to preserve the original ICC bytes.");
    qualityLayout->addRow(jxlXyb_);
    layout->addWidget(qualityGroup);
    auto* pngGroup=new QGroupBox("PNG options");auto* pngForm=new QFormLayout(pngGroup);autoBitDepth_=check("Auto bit depth","autoBitDepth",true);pngDepth_=combo({"8 bit","16 bit"},"pngDepth");pngDepth_->setCurrentIndex(1);pngForm->addRow(autoBitDepth_);pngForm->addRow("PNG bit depth",pngDepth_);layout->addWidget(pngGroup);
    connect(autoBitDepth_,&QCheckBox::toggled,this,[this](bool automatic){pngDepth_->setEnabled(!automatic);});pngDepth_->setEnabled(!autoBitDepth_->isChecked());
    autoBitDepth_->setToolTip("PNG uses 8 bits for 8-bit sources and 16 bits for deeper sources. Disable to choose PNG depth directly. Independent of quality presets.");
    layout->addWidget(stillTone_.build(false));
    auto* previewTone=new QPushButton("Preview tone mapping…");
    previewTone->setObjectName("previewToneMapping");
    stillTone_.group->layout()->addWidget(previewTone);
    connect(previewTone,&QPushButton::clicked,this,[this] {
        const auto selected=imagePaths(selectedPaths());
        QString path=selected.value(0);
        for(int i=0;path.isEmpty()&&i<proxy_->rowCount();++i) {
            const auto candidate=proxy_->index(i,0).data(Catalog::PathRole).toString();
            if(!supportedVideoFile(candidate))path=candidate;
        }
        if(path.isEmpty())path=QFileDialog::getOpenFileName(this,"Choose preview image");
        if(path.isEmpty())return;
        openTonePreview(path);
    });
    processing_=new QGroupBox("Pixel processing");auto* processingForm=new QFormLayout(processing_);exposure_=real(-3,3,0,0.1,"exposure");exposure_->setSuffix(" EV");
    exposure_->setToolTip("0 EV leaves exposure unchanged. −3 EV multiplies linear RGB by 1/8; +3 EV multiplies it by 8. For RAW gain-map output, use Custom RAW exposure instead.");
    maxEdge_=spin(0,65535,0,"maxEdge");maxEdge_->setSpecialValueText("Original size");bt2020_=check("Extended BT.2020 · JXL decoding","extendedBt2020",true);
    bt2020_->setToolTip("When decoding floating-point linear-sRGB JXL, convert extended RGB values to BT.2020 before clipping negative channels. This preserves more wide-gamut color. Convert scRGB gamut to BT.2020 takes priority for scRGB sources. Other input formats are unaffected; it does not select the output transfer function.");
    convertGamut_=check("Convert scRGB gamut to BT.2020","convertGamut",true);
    convertGamut_->setToolTip("Convert scRGB to BT.2020 in Process pixels mode. Uncheck to retain scRGB for untouched linear HDR JXL and sRGB/BT.709 primaries for other outputs.");
    processingForm->addRow(convertGamut_);
    srgbClamp_=check("sRGB clamp","srgbClamp");
    srgbClamp_->setToolTip("Constrain output colors to sRGB/BT.709 primaries. HDR targets keep their transfer and brightness range. Leave off to preserve signed scRGB samples.");
    processingForm->addRow(srgbClamp_);
    connect(srgbClamp_,&QCheckBox::toggled,this,&MainWindow::updateMode);
    exposure_->setToolTip("Adjust non-RAW images after decoding. RAW images bypass this setting; use RAW Exposure before the camera look instead.");processingForm->addRow("Exposure (EV)",exposure_);processingForm->addRow("Max edge (px)",maxEdge_);processingForm->addRow(bt2020_);layout->addWidget(processing_);
    const QList<QWidget*> pixelControls={exposure_,maxEdge_,bt2020_,convertGamut_,srgbClamp_};
    for(auto* widget:pixelControls)widget->setProperty("pixelDefault",widget->property(settingProperty(widget)));
    auto* resetPixels=new QPushButton("Reset pixel processing");resetPixels->setObjectName("resetPixelProcessing");processingForm->addRow(resetPixels);
    connect(resetPixels,&QPushButton::clicked,this,[this,pixelControls]{for(auto* widget:pixelControls){const QSignalBlocker blocker(widget);widget->setProperty(settingProperty(widget),widget->property("pixelDefault"));}updateMode();});
    outputColor_=new QGroupBox("Output color space");
    auto* colorForm=new QFormLayout(outputColor_);
    autoColor_=check("Auto","autoOutputColor",true);
    autoColor_->setToolTip("Use BT.2020 for PQ/HLG and HDR linear JXL. Use Display P3 for wide/HDR SDR and gain-map outputs; keep plain BT.709 SDR.");
    const QStringList spaces={"sRGB / BT.709","Display P3","BT.2020","Preserve source"};
    sdrSpace_=combo(spaces,"sdrColorSpace");
    imageGamma_=combo({"sRGB","Gamma 2.2","Gamma 2.4","Rec.709"},"imageSdrGamma");
    hdrSpace_=combo(spaces,"hdrColorSpace");
    hdrSpace_->setCurrentIndex(2);
    hdrSpace_->setToolTip("Includes gain maps. Their SDR bases use the sRGB curve. scRGB always uses extended BT.709.");
    colorForm->addRow(autoColor_);
    colorForm->addRow("SDR color space",sdrSpace_);
    colorForm->addRow("SDR gamma",imageGamma_);
    colorForm->addRow("HDR color space",hdrSpace_);
    layout->addWidget(outputColor_);
    connect(autoColor_,&QCheckBox::toggled,this,&MainWindow::updateMode);
    raw_=new QGroupBox("RAW rendering");auto* rawLayout=new QFormLayout(raw_);rawMode_=combo({"Source headroom","Boost highlights","Custom"},"rawMode");rawMode_->setCurrentIndex(1);rawLayout->addRow("HDR mode",rawMode_);
    rawAutoExposure_=check("Auto exposure","rawAutoExposure");
    connect(rawAutoExposure_,&QCheckBox::toggled,this,&MainWindow::updateMode);
    rawProtectHighlights_=check("AE Protect highlights","rawProtectHighlights",true);
    rawProtectHighlights_->setToolTip("Limit automatic brightening using bright RGB highlights. Disable to meter only the average scene brightness. Manual RAW EV is added afterward.");
    rawAutoExposure_->setToolTip("Meter the linear RAW image to 18% gray before the camera look and HDR boost. In Custom mode, Exposure (EV) adds compensation. Automatic correction is limited to ±6 EV; a highlight guard limits brightening to avoid overexposure.");
    rawCustom_=new QWidget;auto* rawForm=new QFormLayout(rawCustom_);rawForm->setContentsMargins(0,0,0,0);
    rawExposure_=real(-3,3,0,0.1,"rawExposure");rawExposure_->setToolTip("Exposure before the camera look. With Auto exposure on, this is compensation added to the metered exposure.");wb_=combo({"Camera","Auto","Daylight","Cloudy","Shade","Tungsten","Fluorescent","Flash","Kelvin"},"rawWhiteBalance");kelvin_=spin(2000,12000,5200,"rawKelvin");kelvin_->setSingleStep(100);
    highlight_=real(0,3,0,0.1,"rawHighlightStops");shoulder_=real(0,1,0.5,0.05,"rawShoulder");nits_=spin(1000,10000,1500,"rawTargetNits");nits_->setSingleStep(100);
    shadows_=real(-1,1,0,0.05,"rawShadows");midtones_=real(-1,1,0,0.05,"rawMidtones");highlights_=real(-1,1,0,0.05,"rawHighlights");cameraLook_=check("Camera look (SDR)","rawCameraLook",true);linearHdr_=check("Linear HDR · bypass camera look","rawLinearHdr");
    disableRawBoost_=check("Disable HDR boost","rawDisableBoost");
    disableRawBoost_->setToolTip("Custom mode: use HDR shoulder 0 to disable highlight lift and highlight color restoration. Keeps the saved shoulder value, target cap, exposure and tone adjustments.");
    connect(disableRawBoost_,&QCheckBox::toggled,this,&MainWindow::updateMode);
    rawForm->addRow(disableRawBoost_);rawForm->addRow(linearHdr_);rawForm->addRow("Exposure (EV)",rawExposure_);rawForm->addRow("White balance",wb_);rawForm->addRow("Temperature (K)",kelvin_);rawForm->addRow("Highlight stops",sliderInput(highlight_,"rawHighlightStopsSlider"));rawForm->addRow("Shadows",sliderInput(shadows_,"rawShadowsSlider"));rawForm->addRow("Midtones",sliderInput(midtones_,"rawMidtonesSlider"));rawForm->addRow("Highlights",sliderInput(highlights_,"rawHighlightsSlider"));auto* shoulderRow=new QWidget;auto* shoulderLayout=new QHBoxLayout(shoulderRow);shoulderLayout->setContentsMargins(0,0,0,0);
    auto* shoulderSlider=new QSlider(Qt::Horizontal);shoulderSlider->setObjectName("rawShoulderSlider");shoulderSlider->setRange(0,100);shoulderSlider->setValue(50);shoulderLayout->addWidget(shoulderSlider,1);shoulderLayout->addWidget(shoulder_);
    connect(shoulderSlider,&QSlider::valueChanged,this,[this](int value){shoulder_->setValue(value/100.0);});connect(shoulder_,&QDoubleSpinBox::valueChanged,this,[shoulderSlider](double value){shoulderSlider->setValue(qRound(value*100));});
    shoulderRow->setToolTip("HDR highlight lift: 0 retains the base render; 1 opens highlights toward source headroom or the boost target. No effect on SDR output.");boostTarget_=new QWidget;boostTarget_->setObjectName("rawBoostTarget");auto* targetLayout=new QHBoxLayout(boostTarget_);targetLayout->setContentsMargins(0,0,0,0);
    auto* targetSlider=new QSlider(Qt::Horizontal);targetSlider->setObjectName("rawTargetNitsSlider");targetSlider->setRange(1000,10000);targetSlider->setSingleStep(100);targetSlider->setPageStep(500);targetSlider->setValue(1500);
    nits_->setSuffix(" nits");targetLayout->addWidget(targetSlider,1);targetLayout->addWidget(nits_);
    connect(targetSlider,&QSlider::valueChanged,nits_,&QSpinBox::setValue);connect(nits_,&QSpinBox::valueChanged,targetSlider,&QSlider::setValue);
    boostTarget_->setToolTip("HDR highlight target for Boost highlights and Custom modes. Shoulder controls how strongly highlights approach this target. Source headroom mode uses the source's headroom instead.");
    rawLayout->addRow("HDR boost target",boostTarget_);rawLayout->addRow("HDR shoulder",shoulderRow);rawLayout->addRow(rawAutoExposure_);rawLayout->addRow(rawProtectHighlights_);rawLayout->addRow(cameraLook_);rawLayout->addRow(rawCustom_);layout->addWidget(raw_);
    for(auto* widget:raw_->findChildren<QWidget*>())if(qobject_cast<QComboBox*>(widget)||qobject_cast<QAbstractSpinBox*>(widget)||qobject_cast<QCheckBox*>(widget)||qobject_cast<QSlider*>(widget))widget->setProperty("rawDefault",widget->property(settingProperty(widget)));
    auto* resetRaw=new QPushButton("Reset RAW rendering");resetRaw->setObjectName("resetRaw");rawLayout->addRow(resetRaw);
    connect(resetRaw,&QPushButton::clicked,this,[this]{for(auto* widget:raw_->findChildren<QWidget*>())if(widget->property("rawDefault").isValid())widget->setProperty(settingProperty(widget),widget->property("rawDefault"));updateMode();});
    queuePanel_=new QWidget;auto* queueLayout=new QVBoxLayout(queuePanel_);queueLayout->setContentsMargins(14,0,14,10);queueLayout->setSpacing(8);
    auto* destination=new QGroupBox("Output queue");destination->setObjectName("outputDestination");auto* destinationLayout=new QVBoxLayout(destination);output_=new QLineEdit;output_->setObjectName("outputDirectory");output_->setPlaceholderText("Output folder");destinationLayout->addWidget(output_);
    auto* folderButtons=new QFormLayout;folderButtons->setRowWrapPolicy(QFormLayout::WrapLongRows);
    auto* browse=new QPushButton("Choose folder…");browse->setObjectName("chooseOutputFolder");
    auto chooseOutputFolder=[this] {
        const auto path=QFileDialog::getExistingDirectory(this,"Output folder",output_->text());
        if(!path.isEmpty()){output_->setText(path);rememberOutputFolder(path);}
    };
    connect(browse,&QPushButton::clicked,this,chooseOutputFolder);
    connect(output_,&QLineEdit::textChanged,this,[this](const QString& path){outputProfiles_[videoQueueProfile_].directory=path;});
    connect(output_,&QLineEdit::editingFinished,this,[this]{rememberOutputFolder(output_->text());});
    auto* history=new QMenu(browse);history->setObjectName("outputFolderHistory");
    connect(history,&QMenu::aboutToShow,this,[this,history,chooseOutputFolder] {
        history->clear();
        history->addAction("Choose folder…",this,chooseOutputFolder);
        history->addSeparator();
        for(const auto& path:recentOutputFolders_) {
            auto* action=history->addAction(QString(path).replace("&","&&"));
            connect(action,&QAction::triggered,this,[this,path]{output_->setText(path);rememberOutputFolder(path);});
        }
    });
    browse->installEventFilter(this);
    auto* openOutput=new QPushButton("Open output folder");openOutput->setObjectName("openOutputFolder");folderButtons->addRow(browse,openOutput);destinationLayout->addLayout(folderButtons);
    connect(openOutput,&QPushButton::clicked,this,&MainWindow::openOutputFolder);
    convertedFolder_=check("Create converted subfolder","convertedSubfolder",true);destinationLayout->addWidget(convertedFolder_);
    convertedFolder_->setToolTip("When saving to the original folder, put outputs in its Converted/ subfolder. Other folder rules go inside it; flattening does not merge this folder.");
    parentFolders_=check("Create source parent subfolder","parentSubfolders");destinationLayout->addWidget(parentFolders_);
    parentFolders_->setToolTip("Use the source’s immediate parent folder name: iphone/test.png becomes iphone/test_sdr.avif.");
    dateFolders_=check("Create date subfolder","dateSubfolders");destinationLayout->addWidget(dateFolders_);
    dateFolders_->setToolTip("Create today’s folder using the system’s short date format. Filename separators become hyphens.");
    jobFolders_=check("Create job subfolder","jobSubfolders");destinationLayout->addWidget(jobFolders_);jobFolders_->setToolTip("Group this batch in Job-N (or Temporary). The date folder is controlled separately.");
    formatFolders_=check("Create format subfolders","formatSubfolders");destinationLayout->addWidget(formatFolders_);
    formatFolders_->setToolTip("Group outputs by format: jpg, png, jxl, avif or webp.");
    flattenFolders_=check("Flatten subfolder rules","flattenSubfolders");destinationLayout->addWidget(flattenFolders_);
    flattenFolders_->setToolTip("Join enabled folder names with hyphens in parent–date–job–format order. Off creates nested folders in that order.");
    jumpToJob_=check("Jump to job tab","jumpToJobTab");destinationLayout->addWidget(jumpToJob_);jumpToJob_->setToolTip("Show a conversion’s job when it is queued. Off keeps the current image-list tab and job.");
    sourceFolder_=check("Save to original folder","saveToSourceFolder");destinationLayout->addWidget(sourceFolder_);
    sourceFolder_->setToolTip("Save beside each source image. Enabled subfolder rules are applied there.");
    renameConflicts_=check("Rename if conflict","renameConflicts",true);destinationLayout->addWidget(renameConflicts_);
    renameConflicts_->setToolTip("Choose an unused numbered filename instead of replacing existing output files.");
    preserveOriginalDate_=check("Preserve original date","preserveOriginalDate");destinationLayout->addWidget(preserveOriginalDate_);
    preserveOriginalDate_->setToolTip("Set output file dates from the source EXIF capture date, falling back to its file modification time.");
    overwrite_=check("Replace existing output files","overwrite");destinationLayout->addWidget(overwrite_);
    connect(sourceFolder_,&QCheckBox::toggled,this,&MainWindow::updateOutputSettings);
    connect(renameConflicts_,&QCheckBox::toggled,this,&MainWindow::updateOutputSettings);
    parallelRead_=check("Parallel read (SSD)","parallelRead");destinationLayout->addWidget(parallelRead_);
    parallelRead_->setToolTip("Read image inputs in parallel. When off, one reader prefetches up to two files while conversion jobs run.");
    insertSuffix_=check("Insert suffix","insertSuffix");
    outputSuffix_=new QLineEdit;
    outputSuffix_->setObjectName("outputSuffix");
    outputSuffix_->setPlaceholderText("Filename suffix");
    auto* suffixRow=new QHBoxLayout;
    suffixRow->addWidget(insertSuffix_);
    suffixRow->addWidget(outputSuffix_,1);
    destinationLayout->addLayout(suffixRow);
    connect(insertSuffix_,&QCheckBox::toggled,this,&MainWindow::updateOutputSettings);
    const int cores=coreCount();workers_=spin(1,cores,recommendedWorkers(cores),"parallelJobs");connect(workers_,&QSpinBox::valueChanged,this,[this](int value){outputProfiles_[videoQueueProfile_].parallelJobs=value;});auto* workerForm=new QFormLayout;workerForm->addRow("Parallel jobs",workers_);destinationLayout->addLayout(workerForm);
    threadBudget_=new QLabel;threadBudget_->setWordWrap(true);auto updateBudget=[this,cores]{threadBudget_->setText(QString("%1 CPU cores · up to %2 codec threads/job. Default jobs: CPU cores / 4 (minimum 1). Reduce jobs for large RAW files.").arg(cores).arg(std::max(1,cores/workers_->value())));};connect(workers_,&QSpinBox::valueChanged,this,updateBudget);updateBudget();destinationLayout->addWidget(threadBudget_);queueLayout->addWidget(destination);
    selected_=new QPushButton("Convert selected");selected_->setObjectName("convertSelected");selected_->setProperty("primary",true);visible_=new QPushButton("Convert all");visible_->setObjectName("convertVisible");cancel_=new QPushButton("Stop queue");cancel_->setObjectName("cancelQueue");cancel_->setToolTip("Stop pending outputs and active video or animation conversions.");
    visible_->setToolTip("Convert all visible files. Fewer than 5 images share this session’s Quick job. Inside Jobs, rerun the current job.");selected_->setToolTip("Selections of 1–4 images share this session’s Quick job. Inside Jobs, rerun the current job.");
    // Start actions are placed outside the collapsible output settings.
    queueLayout->addWidget(cancel_);progress_=new QProgressBar;progress_->setObjectName("conversionProgress");progress_->setFormat("%p% (%v/%m)");progress_->setRange(0,1);progress_->setValue(0);queueLayout->addWidget(progress_);queueState_=new QLabel("Ready");queueState_->setWordWrap(true);queueLayout->addWidget(queueState_);layout->addStretch();
    connect(mode_,&QComboBox::currentIndexChanged,this,&MainWindow::updateMode);connect(targets_,&QListWidget::itemChanged,this,&MainWindow::updateMode);connect(preset_,&QComboBox::currentIndexChanged,this,&MainWindow::updateMode);connect(rawMode_,&QComboBox::currentIndexChanged,this,&MainWindow::updateMode);connect(wb_,&QComboBox::currentIndexChanged,this,&MainWindow::updateMode);
    connect(exposure_,&QDoubleSpinBox::valueChanged,this,&MainWindow::updateMode);connect(maxEdge_,&QSpinBox::valueChanged,this,&MainWindow::updateMode);
    connect(selected_,&QPushButton::clicked,this,[this]{convertFiles(true);});connect(visible_,&QPushButton::clicked,this,[this]{convertFiles(false);});connect(cancel_,&QPushButton::clicked,this,&MainWindow::stopQueue);
    return panel;
}
void MainWindow::updateMode() {
    const bool process=mode_->currentIndex()==1;
    const QSignalBlocker blocker(targets_);bool removed=false;
    for(int i=0;i<targets_->count();++i) {
        auto* item=targets_->item(i);
        const auto target=Target(item->data(Qt::UserRole).toInt());
        if(!isHdrTarget(target)||target==Target::jpeg_gainmap||target==Target::avif_gainmap)continue;
        if(!process&&item->checkState()==Qt::Checked){item->setCheckState(Qt::Unchecked);removed=true;}
        item->setFlags(process?Qt::ItemIsEnabled|Qt::ItemIsUserCheckable:Qt::ItemFlags{});
    }
    if(removed&&selectedTargets().isEmpty())for(int i=0;i<targets_->count();++i)if(targets_->item(i)->data(Qt::UserRole).toInt()==4)targets_->item(i)->setCheckState(Qt::Checked);
    stillTone_.group->setEnabled(process);
    processing_->setEnabled(process);raw_->setEnabled(process);rawCustom_->setEnabled(rawMode_->currentIndex()==2);cameraLook_->setEnabled(rawMode_->currentIndex()==2);boostTarget_->setEnabled(rawMode_->currentIndex()!=0);kelvin_->setEnabled(wb_->currentIndex()==8);
    shoulder_->parentWidget()->setEnabled(!(rawMode_->currentIndex()==2&&disableRawBoost_->isChecked()));
    rawProtectHighlights_->setEnabled(process&&rawAutoExposure_->isChecked());
    downsize_->setEnabled(process);
    outputColor_->setEnabled(process);
    const bool automatic=autoColor_->isChecked();
    srgbClamp_->setEnabled(automatic);
    for(auto* box:{sdrSpace_,imageGamma_,hdrSpace_})box->setEnabled(!automatic);
    custom_->setEnabled(preset_->currentIndex()==4);transcode_->setEnabled(!process||(!exposure_->value()&&!maxEdge_->value()&&autoColor_->isChecked()&&!srgbClamp_->isChecked()));
    pngDepth_->setEnabled(!autoBitDepth_->isChecked());
    convertGamut_->setEnabled(automatic&&!srgbClamp_->isChecked());bt2020_->setEnabled(automatic&&!srgbClamp_->isChecked());
    updateOutputSettings();updateCounts();
    if(animationConversionActive())updateAnimationSummary();
}
void MainWindow::updateOutputSettings() {
    outputSuffix_->setEnabled(insertSuffix_->isChecked());
    overwrite_->setEnabled(!renameConflicts_->isChecked());
    output_->setEnabled(!sourceFolder_->isChecked());
    parentFolders_->setEnabled(!sourceFolder_->isChecked());
    convertedFolder_->setEnabled(sourceFolder_->isChecked());
    findChild<QPushButton*>("chooseOutputFolder")->setEnabled(!sourceFolder_->isChecked());
}
QVector<Target> MainWindow::selectedTargets() const {
    QVector<Target> result;
    for(int i=0;i<targets_->count();++i)if(targets_->item(i)->checkState()==Qt::Checked&&(targets_->item(i)->flags()&Qt::ItemIsEnabled))result.append(Target(targets_->item(i)->data(Qt::UserRole).toInt()));
    return result;
}
Options MainWindow::options() const {
    const auto targets=selectedTargets();
    if(targets.isEmpty())throw std::invalid_argument("Select at least one output format");
    return optionsForTarget(targets.first());
}
void MainWindow::openTonePreview(const QString& path) {
    auto* dialog=new TonePreview(this,path,[this]{return optionsForTarget(Target::png);});
    for(auto* view:QList<QAbstractItemView*>{list_,table_})
        connect(view,&QAbstractItemView::clicked,dialog,[dialog](const QModelIndex& index){
            const auto clicked=index.data(Catalog::PathRole).toString();
            if(!supportedVideoFile(clicked))dialog->selectImage(clicked);
        });
    for(auto* section:{stillTone_.group,processing_,outputColor_,raw_}) {
        const auto refresh=[dialog,reset=section!=stillTone_.group]{dialog->refresh(reset);};
        for(auto* widget:section->findChildren<QCheckBox*>())connect(widget,&QCheckBox::toggled,dialog,refresh);
        for(auto* widget:section->findChildren<QComboBox*>())connect(widget,&QComboBox::currentIndexChanged,dialog,refresh);
        for(auto* widget:section->findChildren<QSlider*>())connect(widget,&QSlider::valueChanged,dialog,refresh);
        for(auto* widget:section->findChildren<QDoubleSpinBox*>())connect(widget,&QDoubleSpinBox::valueChanged,dialog,refresh);
        for(auto* widget:section->findChildren<QSpinBox*>())connect(widget,&QSpinBox::valueChanged,dialog,refresh);
    }
    for(auto* combo:{reconstruction_,transparencyBackground_,mode_})
        connect(combo,&QComboBox::currentIndexChanged,dialog,[dialog]{dialog->refresh(true);});
    connect(findChild<QPushButton*>("resetPixelProcessing"),&QPushButton::clicked,dialog,[dialog]{dialog->refresh(true);});
    dialog->show();
}

Options MainWindow::optionsForTarget(Target target) const {
    Options o;o.transparency_background=TransparencyBackground(transparencyBackground_->currentIndex());o.gain_map_reconstruction=GainMapReconstruction(reconstruction_->currentIndex());o.mode=mode_->currentIndex()?Mode::process:Mode::preserve;o.target=target;o.quality.preset=Preset(preset_->currentIndex());
    o.quality.codec_quality=quality_->value();o.quality.jxl_distance=static_cast<float>(distance_->value());o.quality.avif_depth=avifDepth_->currentIndex()==0?10:avifDepth_->currentIndex()==1?12:8;o.quality.downsize_gainmap=o.mode==Mode::process&&o.quality.preset==Preset::custom&&downsize_->isChecked();o.quality.auto_bit_depth=autoBitDepth_->isChecked();o.quality.png_depth=pngDepth_->currentIndex()?16:8;
    o.quality.jxl_xyb=jxlXyb_->isChecked();
    o.quality.jxl_effort=static_cast<uint8_t>(jxlEffort_->value());
    o.keep_exif=exif_->isChecked();o.overwrite=overwrite_->isEnabled()&&overwrite_->isChecked();o.jpeg_transcoding=transcode_->isChecked()&&target==Target::jxl&&(o.mode==Mode::preserve||(!exposure_->value()&&!maxEdge_->value()&&autoColor_->isChecked()&&!srgbClamp_->isChecked()));
    if(o.mode==Mode::process) {
        if(!isHdrTarget(target)||target==Target::jpeg_gainmap||target==Target::avif_gainmap||target==Target::jxl_gainmap)
            stillTone_.apply(o);
        const bool automatic=autoColor_->isChecked()||animationConversionActive();
        if(!automatic && target!=Target::jxl_scrgb) {
            constexpr ExportColorSpace spaces[]={ExportColorSpace::srgb,ExportColorSpace::display_p3,ExportColorSpace::bt2020,ExportColorSpace::preserve};
            constexpr SdrVideoGamma curves[]={SdrVideoGamma::srgb,SdrVideoGamma::gamma22,SdrVideoGamma::gamma24,SdrVideoGamma::rec709};
            o.export_color_space=spaces[(isHdrTarget(target)?hdrSpace_:sdrSpace_)->currentIndex()];
            if(!isHdrTarget(target)) {
                o.image_gamma=curves[imageGamma_->currentIndex()];
                if(o.sdr_shoulder_gamma)o.sdr_shoulder_gamma=o.image_gamma;
            }
        }
        o.srgb_clamp=automatic&&srgbClamp_->isChecked();o.exposure=static_cast<float>(exposure_->value());o.max_edge=maxEdge_->value();o.extended_bt2020=!automatic||bt2020_->isChecked();o.convert_gamut=!automatic||convertGamut_->isChecked();o.raw.hdr_mode=RawHdrMode(rawMode_->currentIndex());o.raw.auto_exposure=rawAutoExposure_->isChecked();o.raw.auto_exposure_protect_highlights=rawProtectHighlights_->isChecked();o.raw.shoulder=static_cast<float>(shoulder_->value());
        if(o.raw.hdr_mode!=RawHdrMode::source)o.raw.target_nits=static_cast<float>(nits_->value());
        if(o.raw.hdr_mode==RawHdrMode::custom){o.raw.exposure=static_cast<float>(rawExposure_->value());o.raw.white_balance=wb_->currentIndex();o.raw.kelvin=kelvin_->value();o.raw.highlight_stops=static_cast<float>(highlight_->value());o.raw.shoulder=static_cast<float>(shoulder_->value());o.raw.target_nits=static_cast<float>(nits_->value());o.raw.shadows=static_cast<float>(shadows_->value());o.raw.midtones=static_cast<float>(midtones_->value());o.raw.highlights=static_cast<float>(highlights_->value());o.raw.camera_look=cameraLook_->isChecked();o.raw.linear_hdr=linearHdr_->isChecked();if(disableRawBoost_->isChecked())o.raw.shoulder=0.f;}
    }
    validate(o);return o;
}
QSet<QString> MainWindow::CollectionSelection::entries() const {
    auto keys=files;
    for(auto it=copies.cbegin();it!=copies.cend();++it)keys.insert(it.key());
    return keys;
}
int MainWindow::collectionTab() const {
    const int tab=statusFilter_->checkedId();
    return tab==1?selectionCollectionTab_:tab;
}
QString MainWindow::collectionKey(int tab) const {
    return QString::number(tab)+":"+(tab==2?QString::number(viewedJob_):QString{});
}
QString MainWindow::browserPageKey() const {
    const auto key=collectionKey(collectionTab());
    return statusFilter_->checkedId()==1?"1:"+key:key;
}
MainWindow::CollectionSelection& MainWindow::collectionSelection() {
    return collectionSelections_[collectionKey(collectionTab())];
}
const MainWindow::CollectionSelection& MainWindow::collectionSelection() const {
    static const CollectionSelection empty;
    const auto it=collectionSelections_.constFind(collectionKey(collectionTab()));
    return it==collectionSelections_.cend()?empty:it.value();
}
QSet<QString>& MainWindow::imageSelection() {
    auto& state=collectionSelection();
    return statusFilter_->checkedId()==1?state.highlighted:state.files;
}
const QSet<QString>& MainWindow::imageSelection() const {
    const auto& state=collectionSelection();
    return statusFilter_->checkedId()==1?state.highlighted:state.files;
}
void MainWindow::pruneCollectionCopies() {
    auto& state=collectionSelection();
    QSet<QString> orphaned;
    for(auto it=state.copies.cbegin();it!=state.copies.cend();++it)
        if(!state.files.contains(it.value()))orphaned.insert(it.key());
    catalog_->removeDuplicates(orphaned);
    state.highlighted.intersect(state.entries());
}
void MainWindow::syncSelection() {
    if(selectionModelChanges_||!selection_)return;
    const bool previous=syncingSelection_;syncingSelection_=true;
    QItemSelection visible;
    if(!imageSelection().isEmpty())for(int row=0;row<proxy_->rowCount();++row){const auto index=proxy_->index(row,0);if(imageSelection().contains(index.data(Catalog::EntryRole).toString()))visible.select(index,index.siblingAtColumn(Catalog::ColumnCount-1));}
    selection_->select(visible,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
    syncingSelection_=previous;
}
void MainWindow::changeSelection(const QItemSelection& selected,const QItemSelection& deselected) {
    if(syncingSelection_||selectionModelChanges_)return;
    auto& entries=imageSelection();
    for(const auto& index:deselected.indexes())if(index.column()==0)entries.remove(index.data(Catalog::EntryRole).toString());
    for(const auto& index:selected.indexes())if(index.column()==0){
        entries.insert(index.data(Catalog::EntryRole).toString());
        if(!bulkSelecting_)rememberedImages_.insert(index.data(Catalog::PathRole).toString());
    }
    if(statusFilter_->checkedId()!=1&&!deselected.isEmpty())pruneCollectionCopies();
    updateCounts();showMetadata();
}
void MainWindow::updateReorderMode() {
    const bool selectedTab=statusFilter_->checkedId()==1;
    const bool reorder=selectedTab&&reorderMode_;
    auto* selectedTabButton=statusFilter_->button(1);
    selectedTabButton->setText(reorderMode_?"Reorder":"Selected");
    selectedTabButton->setToolTip(reorder?"Drag files to change their order. Ctrl-click to select multiple files. Click this tab to switch to box selection.":
        selectedTab?"Drag to box-select files. Click to switch to reordering.":
        reorderMode_?"Open this tab’s selection for reordering.":"Show the selection from this tab.");
    list_->setReorderEnabled(reorder);
    list_->setCardActionsEnabled(selectedTab,animationConversionActive());
    table_->setReorderEnabled(reorder);
}
void MainWindow::reorderSelected(const QSet<QString>& entries,const QString& target,bool after) {
    if(!reorderMode_||statusFilter_->checkedId()!=1||entries.contains(target))return;
    auto& state=collectionSelection();
    const auto ordered=proxy_->sortedEntries(state.entries());
    QStringList moving, remaining;
    for(const auto& index:ordered) {
        const auto entry=index.data(Catalog::EntryRole).toString();
        (entries.contains(entry)?moving:remaining).append(entry);
    }
    const auto anchor=remaining.indexOf(target);
    if(moving.isEmpty()||anchor<0)return;
    const auto position=anchor+(after?1:0);
    const auto updated=remaining.first(position)+moving+remaining.sliced(position);
    state.order=updated;proxy_->setManualOrder(updated);
}
void MainWindow::addSelectedEntry(const QModelIndex& index) {
    const auto source=index.data(Catalog::PathRole).toString();
    const auto key=index.data(Catalog::EntryRole).toString();
    auto& state=collectionSelection();
    if(statusFilter_->checkedId()!=1||!state.files.contains(source))return;
    QStringList order;
    for(const auto& entry:proxy_->sortedEntries(state.entries()))order.append(entry.data(Catalog::EntryRole).toString());
    const auto position=order.indexOf(key);
    if(position<0)return;
    const auto duplicate=catalog_->addDuplicate(source);
    if(duplicate.isEmpty())return;
    list_->setCardDelay(duplicate,list_->cardDelay(key));
    order.insert(position+1,duplicate);
    state.copies.insert(duplicate,source);
    state.order=order;updateFilter();
}
void MainWindow::removeSelectedEntries(QSet<QString> entries) {
    if(entries.isEmpty())return;
    auto& state=collectionSelection();
    state.highlighted.subtract(entries);
    if(catalog_->rowCount()==catalog_->fileCount()) {
        state.files.subtract(entries);
        updateFilter();showMetadata();
        return;
    }
    // If the original card is removed, let the first surviving copy stand
    // for the library file at that copy's position.
    QStringList order;
    QSet<QString> removed=entries;
    QSet<QString> promoted;
    for(const auto& index:proxy_->sortedEntries(collectionSelection().entries())) {
        const auto entry=index.data(Catalog::EntryRole).toString();
        if(entries.contains(entry))continue;
        const auto path=index.data(Catalog::PathRole).toString();
        if(entries.contains(path)&&!promoted.contains(path)) {
            promoted.insert(path);
            removed.insert(entry);
            list_->setCardDelay(path,list_->cardDelay(entry));
            if(state.highlighted.remove(entry))state.highlighted.insert(path);
            order.append(path);
        } else order.append(entry);
    }
    for(const auto& entry:entries)if(!promoted.contains(entry))state.files.remove(entry);
    catalog_->removeDuplicates(removed);
    if(!state.order.isEmpty())state.order=order;
    updateFilter();showMetadata();
}
void MainWindow::selectVisible() {
    for(int row=0;row<proxy_->rowCount();++row)imageSelection().insert(proxy_->index(row,0).data(Catalog::EntryRole).toString());
    updateFilter();showMetadata();
}
void MainWindow::clearImageSelection() {
    auto& entries=imageSelection();entries.clear();
    if(statusFilter_->checkedId()!=1)pruneCollectionCopies();
    updateFilter();showMetadata();
}
void MainWindow::removeImageSelection() {
    if(statusFilter_->checkedId()==1){
        removeSelectedEntries(imageSelection());
    }else {
        const auto paths=selectedPaths();
        imageSelection().clear();pruneCollectionCopies();
        catalog_->removeFromCollection(paths,collectionTab()==3);
        updateFilter();
    }
}
QString MainWindow::browserScrollKey() const {
    return browserPageKey()+":"+QString::number(viewMode_->checkedId())+(videoConversionActive()?":video":":image");
}
QList<QWidget*> MainWindow::browserControls() const {
    return {sort_,size_,smoothScrolling_,autoAspect_,portraitAspect_,thumbnailFit_};
}
void MainWindow::switchBrowserState() {
    const auto key=browserPageKey();
    if(key==browserTabKey_)return;
    saveBrowserScroll();
    restoringBrowserScroll_=true;
    if(!browserTabKey_.isEmpty()){
        BrowserState state;for(auto* widget:browserControls())state.controls.insert(widget->objectName(),widget->property(settingProperty(widget)));
        state.mode=viewMode_->checkedId();state.aspect=aspectIndex_;state.order=sortOrder_;state.header=table_->horizontalHeader()->saveState();
        browserStates_.insert(browserTabKey_,state);
    }
    browserTabKey_=key;
    aspectTimer_->stop();aspectSamplePending_=false;
    const auto it=browserStates_.constFind(key);
    if(it!=browserStates_.cend()){
        const auto state=it.value();
        for(auto* widget:browserControls()){const QSignalBlocker blocker(widget);widget->setProperty(settingProperty(widget),state.controls.value(widget->objectName()));}
        viewMode_->button(state.mode)->setChecked(true);aspectIndex_=state.aspect;sortOrder_=state.order;
        {const QSignalBlocker blocker(table_->horizontalHeader());table_->horizontalHeader()->restoreState(state.header);}
        findChild<QPushButton*>("sortDirection")->setText(sortOrder_==Qt::AscendingOrder?"Ascending":"Descending");
        const QSignalBlocker blocker(selection_);const bool previous=syncingSelection_;syncingSelection_=true;
        proxy_->sort(sort_->currentData().toInt(),sortOrder_);syncingSelection_=previous;
    }
    const int tab=statusFilter_->checkedId();
    const QString filterKey=(tab==0||tab==3||tab==4)?QStringLiteral("all"):
        browserPageKey();
    if(filterKey!=filterTabKey_) {
        switchInstantFilter(false);
        if(!filterTabKey_.isEmpty()) {
            FilterState previous;
            for(auto* widget:filterControls())previous.controls.insert(widget->objectName(),widget->property(settingProperty(widget)));
            previous.search=appliedSearch_;filterStates_.insert(filterTabKey_,previous);
            const auto state=filterStates_.value(filterKey,defaultFilters_);
            for(auto* widget:filterControls()) {
                const QSignalBlocker blocker(widget);widget->setProperty(settingProperty(widget),state.controls.value(widget->objectName()));
            }
            appliedSearch_=state.search;
        }
        filterTabKey_=filterKey;
    }
    applyPresentation();
}
void MainWindow::saveBrowserScroll() {
    // A quick second tab switch must not save the intermediate reset-to-top
    // geometry while the first tab's deferred restoration is still pending.
    if(scrollView_&&!scrollKey_.isEmpty()&&!restoringBrowserScroll_){
        const auto stopScroll=[this](auto* view){
            view->setSmoothScrolling(false);
            view->setSmoothScrolling(smoothScrolling_->isChecked());
        };
        if(scrollView_==list_)stopScroll(list_);
        else stopScroll(table_);
        ViewportState state;state.scroll=QPoint(scrollView_->horizontalScrollBar()->value(),scrollView_->verticalScrollBar()->value());
        const auto current=selection_->currentIndex();if(current.isValid()){state.currentEntry=current.data(Catalog::EntryRole).toString();state.currentColumn=current.column();}
        if(scrollView_==list_&&list_->viewMode()==QListView::IconMode&&state.scroll.y()>0) {
            const auto visible=list_->firstVisibleRow(1);
            if(!visible.isEmpty()) {
                state.gridAnchor=visible.first().data(Catalog::EntryRole).toString();
                state.gridAnchorOffset=double(list_->visualRect(visible.first()).top())/std::max(1,list_->gridSize().height());
            }
        }
        scrollPositions_[scrollKey_]=state;
    }
}
void MainWindow::restoreBrowserScroll() {
    restoringBrowserScroll_=true;
    browserScrollTimer_->start();
}
void MainWindow::applyBrowserScroll() {
    if(!restoringBrowserScroll_||!scrollView_)return;
    // QListView grows its scroll range as each batch is laid out. Setting the
    // saved position against a partial range would clamp it to an earlier row.
    if(scrollView_==list_&&!list_->hasCompleteLayout())return;
    if(scrollView_==table_)table_->doItemsLayout();

    const auto state=scrollPositions_.value(scrollKey_);
    const auto entryIndex=[this](const QString& entry) -> QModelIndex {
        if(entry.isEmpty())return {};
        const auto matches=proxy_->match(proxy_->index(0,0),Catalog::EntryRole,entry,1,Qt::MatchExactly);
        return matches.isEmpty()?QModelIndex{}:matches.first();
    };
    selection_->setCurrentIndex(entryIndex(state.currentEntry).siblingAtColumn(state.currentColumn),QItemSelectionModel::NoUpdate);
    auto* vertical=scrollView_->verticalScrollBar();
    int top=state.scroll.y();
    if(const auto anchor=entryIndex(state.gridAnchor);anchor.isValid()) {
        const auto rect=list_->visualRect(anchor);
        const int offset=qRound(state.gridAnchorOffset*list_->gridSize().height());
        if(rect.isValid())top=vertical->value()+rect.top()-std::max(offset,1-rect.height());
    }
    scrollView_->horizontalScrollBar()->setValue(state.scroll.x());
    vertical->setValue(top);
    restoringBrowserScroll_=false;
    if(sampleAspectAfterRestore_||aspectSamplePending_) {
        sampleAspectAfterRestore_=false;
        requestAspectSample();
    }
}
namespace {
QString jobParentName(const QStringList& files) {
    QStringList names;
    for(const auto& file:files) {
        const auto directory=QFileInfo(file).absoluteDir();
        const auto name=directory.dirName().isEmpty()?QDir::toNativeSeparators(directory.absolutePath()):directory.dirName();
        if(!names.contains(name))names.append(name);
    }
    return names.join(", ");
}
}
void MainWindow::loadJobs() {
    QFile file(configDirectory()+"/jobs.json");if(!file.open(QIODevice::ReadOnly)||file.size()>16*1024*1024)return;
    const auto data=QJsonDocument::fromJson(file.readAll()).object();
    auto files=[](const QJsonValue& value){QStringList paths;for(const auto& entry:value.toArray())if(entry.isString()&&!entry.toString().isEmpty())paths.append(entry.toString());paths.removeDuplicates();return paths;};
    auto outputs=[](const QJsonValue& value){QHash<QString,OutputProgress> result;const auto object=value.toObject();for(auto it=object.begin();it!=object.end();++it){const auto entry=it.value().toObject();auto state=entry.value("state").toString();if(state=="Queued"||state=="Running")state="Interrupted";result.insert(it.key(),{entry.value("input").toString(),state});}return result;};
    temporaryJob_.files=files(data.value("temporary"));temporaryJob_.outputs=outputs(data.value("temporaryOutputs"));temporaryJob_.folder=data.value("temporaryFolder").toString();
    temporaryJob_.name=data.value("temporaryName").toString();temporaryJob_.createdAt=QDateTime::fromString(data.value("temporaryCreatedAt").toString(),Qt::ISODateWithMs);
    QSet<qint64> ids;
    for(const auto& value:data.value("jobs").toArray()){
        const auto object=value.toObject();const auto number=object.value("number").toVariant().toLongLong();
        if(number<1||ids.contains(number)||number>1000000000)continue;
        const auto paths=files(object.value("files"));
        const auto name=object.contains("name")?object.value("name").toString():jobParentName(paths);
        savedJobs_.append({number,paths,outputs(object.value("outputs")),object.value("folder").toString(),object.value("quick").toBool(),name,QDateTime::fromString(object.value("createdAt").toString(),Qt::ISODateWithMs)});ids.insert(number);nextJob_=std::max(nextJob_,number+1);
    }
    const auto selected=data.value("viewedJob").toVariant().toLongLong();if(ids.contains(selected))viewedJob_=selected;
}
void MainWindow::saveJobs() {
    auto settings=appSettings();settings.setValue("jobs/nextNumber",nextJob_);settings.sync();
    if(jobSaveTimer_)jobSaveTimer_->stop();
    // Merely starting with history restore off must not erase saved lists.
    if(!jobHistoryLoaded_&&!jobHistoryDirty_)return;
    auto outputs=[](const SavedJob& job){QJsonObject result;for(auto it=job.outputs.cbegin();it!=job.outputs.cend();++it){QJsonObject value;value.insert("input",it->input);value.insert("state",it->state);result.insert(it.key(),value);}return result;};
    QJsonArray jobs;for(const auto& job:savedJobs_){QJsonObject object;object.insert("number",QString::number(job.number));object.insert("files",QJsonArray::fromStringList(job.files));object.insert("outputs",outputs(job));object.insert("folder",job.folder);object.insert("quick",job.quick);object.insert("name",job.name);object.insert("createdAt",job.createdAt.toUTC().toString(Qt::ISODateWithMs));jobs.append(object);}
    QJsonObject object;object.insert("version",3);object.insert("temporary",QJsonArray::fromStringList(temporaryJob_.files));object.insert("temporaryOutputs",outputs(temporaryJob_));object.insert("temporaryFolder",temporaryJob_.folder);object.insert("temporaryName",temporaryJob_.name);object.insert("temporaryCreatedAt",temporaryJob_.createdAt.toUTC().toString(Qt::ISODateWithMs));object.insert("jobs",jobs);object.insert("viewedJob",QString::number(viewedJob_));
    QSaveFile file(configDirectory()+"/jobs.json");const auto bytes=QJsonDocument(object).toJson();
    if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())logMessage("Warning: cannot save job file lists");
}
QString MainWindow::jobText(qint64 number) const {
    const SavedJob* job=&temporaryJob_;for(const auto& saved:savedJobs_)if(saved.number==number)job=&saved;
    struct Counts {int total=0,terminal=0,finished=0,skipped=0,failed=0;};QHash<QString,Counts> counts;
    for(const auto& output:job->outputs){auto& c=counts[output.input];++c.total;if(output.state=="Finished"||output.state=="Skipped"||output.state=="Failed"||output.state=="Cancelled"||output.state=="Interrupted")++c.terminal;if(output.state=="Finished")++c.finished;else if(output.state=="Skipped")++c.skipped;else if(output.state=="Failed")++c.failed;}
    int finished=0,skipped=0,failed=0;
    for(const auto& input:job->files){const auto c=counts.value(input);if(c.total&&c.terminal==c.total){if(c.failed)++failed;else if(c.skipped==c.total)++skipped;else if(c.finished+c.skipped==c.total)++finished;}}
    const auto name=QString(job->name).replace('&',"&&");
    return (number?QString("#%1").arg(number)+(name.isEmpty()?QString():" "+name):QString("Temporary"))+QString(" (%1/%2/%3/%4)").arg(finished).arg(job->files.size()).arg(skipped).arg(failed)+(queue_->hasRunningBatch(number)?" *":isDraftJob(number)?" (?)":"");
}
void MainWindow::refreshJobs() {
    QVector<qint64> ids{0};for(auto it=savedJobs_.crbegin();it!=savedJobs_.crend();++it)ids.append(it->number);
    for(int i=0;i<ids.size();++i){const auto number=ids[i];QAction* action=nullptr;for(auto* candidate:jobMenu_->actions())if(candidate->data().toLongLong()==number){action=candidate;break;}
        if(!action){action=new QAction(jobMenu_);action->setData(number);action->setCheckable(true);jobActions_->addAction(action);jobMenu_->insertAction(jobMenu_->actions().value(i),action);connect(action,&QAction::triggered,this,[this,action]{showJob(action->data().toLongLong());});}
        if(jobMenu_->actions().value(i)!=action)jobMenu_->insertAction(jobMenu_->actions().value(i),action);
        action->setText(jobText(number));action->setChecked(number==viewedJob_);
    }
    jobButton_->setText(collectionTab()==2?jobText(viewedJob_):QString("Jobs"));
}
void MainWindow::showJob(qint64 number) {
    viewedJob_=number;statusFilter_->button(2)->setChecked(true);refreshJobs();saveJobs();updateFilter();
    const QStringList* files=&temporaryJob_.files;for(const auto& job:savedJobs_)if(job.number==number)files=&job.files;
    const auto current=catalog_->paths(true);const QSet<QString> present(current.cbegin(),current.cend());QStringList missing;
    for(const auto& path:*files)if(!present.contains(path))missing.append(path);
    if(!missing.isEmpty())catalog_->addPaths(missing,false);
}
void MainWindow::clearJobs() {
    if(queue_->busy())return;
    if(collectionTab()==2)statusFilter_->button(0)->setChecked(true);
    savedJobs_.clear();temporaryJob_={0,{},{},{},false,{},{}};
    QSet<QString> copies;
    for(auto it=collectionSelections_.begin();it!=collectionSelections_.end();) {
        if(it.key().startsWith("2:")) {
            for(const auto& key:it->copies.keys())copies.insert(key);
            it=collectionSelections_.erase(it);
        }else ++it;
    }
    catalog_->removeDuplicates(copies);
    viewedJob_=0;nextJob_=1;quickJob_=-1;for(auto& profile:outputProfiles_)profile.lastFolder.clear();
    jobHistoryLoaded_=true;jobHistoryDirty_=true;jobMenu_->clear();
    refreshJobs();saveJobs();updateFilter();
    for(auto it=scrollPositions_.begin();it!=scrollPositions_.end();)if(it.key().startsWith("2:")||it.key().startsWith("1:2:"))it=scrollPositions_.erase(it);else ++it;
    for(auto it=browserStates_.begin();it!=browserStates_.end();)if(it.key().startsWith("2:")||it.key().startsWith("1:2:"))it=browserStates_.erase(it);else ++it;
    for(auto it=filterStates_.begin();it!=filterStates_.end();)if(it.key().startsWith("2:")||it.key().startsWith("1:2:"))it=filterStates_.erase(it);else ++it;
}
bool MainWindow::isDraftJob(qint64 number) const {
    const SavedJob* saved=&temporaryJob_;for(const auto& job:savedJobs_)if(job.number==number)saved=&job;
    return !saved->files.isEmpty()&&saved->outputs.isEmpty();
}
void MainWindow::createDraftJob(const QStringList& files) {
    auto unique=imagePaths(files);
    if(unique.isEmpty())return;
    unique.removeDuplicates();
    const auto number=nextJob_++;savedJobs_.append({number,unique,{},{},false,jobParentName(unique),QDateTime::currentDateTimeUtc()});jobHistoryDirty_=true;showJob(number);
}
void MainWindow::recordJob(const QVector<Job>& jobs,bool temporary,bool reuse,bool quick) {
    jobHistoryDirty_=true;
    SavedJob* saved=&temporaryJob_;
    if(reuse){for(auto& job:savedJobs_)if(!jobs.isEmpty()&&job.number==jobs.first().batch)saved=&job;}
    else if(!temporary){savedJobs_.append({nextJob_++,{},{},{},quick,{},QDateTime::currentDateTimeUtc()});saved=&savedJobs_.last();}
    const bool creating=saved->files.isEmpty()&&!jobs.isEmpty();
    if(creating&&!saved->createdAt.isValid())saved->createdAt=QDateTime::currentDateTimeUtc();
    if(quick)saved->quick=true;
    QSet<QString> knownFiles(saved->files.cbegin(),saved->files.cend());
    const auto addInput=[&](const QString& path) {
        if(!knownFiles.contains(path)){knownFiles.insert(path);saved->files.append(path);}
    };
    for(const auto& job:jobs) {
        if(job.animation)for(const auto& input:job.animation->inputs)addInput(input);
        else addInput(job.input);
        saved->outputs.insert(job.output,{job.input,"Queued"});
    }
    if(creating)saved->name=jobParentName(saved->files);
    if(!jobs.isEmpty()) {
        const auto& first=jobs.first();
        outputProfiles_[bool(first.video||(first.animation&&first.animation->video))].lastFolder=
            saved->folder=QFileInfo(first.output).absolutePath();
    }
    if(jumpToJob_->isChecked())showJob(saved->number);
    else{refreshJobs();saveJobs();updateFilter();}
}
void MainWindow::updateJobOutput(qint64 batch,const QString& input,const QString& output,const QString& state) {
    const bool completed=state=="Finished"||state=="Skipped";
    const auto folder=QFileInfo(output).absolutePath();
    if(completed)outputProfiles_[supportedVideoFile(output)].lastFolder=folder;
    auto update=[&](SavedJob& job){auto it=job.outputs.find(output);if(it!=job.outputs.end()&&it->input==input&&(it->state=="Queued"||it->state=="Running")){it->state=state;if(completed)job.folder=folder;}};
    for(auto& job:savedJobs_)if(job.number==batch)update(job);
    // A single-image request may promote an already queued output belonging
    // to a numbered job; the temporary job observes that output's result too.
    update(temporaryJob_);if(!jobRefreshTimer_->isActive())jobRefreshTimer_->start();jobSaveTimer_->start();
}
void MainWindow::clearCurrentTab() {
    const int tab=statusFilter_->checkedId();
    if(tab==2)return;
    if(tab==1){collectionSelection().files.clear();pruneCollectionCopies();updateFilter();showMetadata();return;}
    if(tab==5){rememberedImages_.clear();imageSelection().clear();pruneCollectionCopies();updateFilter();return;}
    // The unfiltered All tab can reset the library without visiting every proxy index.
    if(tab==0&&(catalog_->scanning()||proxy_->rowCount()==catalog_->libraryCount())) {
        imageSelection().clear();
        if(catalog_->artifactCount())pruneCollectionCopies();
        catalog_->clearLibrary();
        return;
    }
    QStringList paths;for(int row=0;row<proxy_->rowCount();++row)paths.append(proxy_->index(row,0).data(Catalog::PathRole).toString());
    for(const auto& path:paths)imageSelection().remove(path);
    pruneCollectionCopies();
    catalog_->removeFromCollection(paths,tab==3);
    updateFilter();
}
OutputLayout MainWindow::outputLayout(qint64 batch,bool quick) const {
    OutputLayout layout;
    for(const auto& job:savedJobs_)if(job.number==batch)quick|=job.quick;
    if(jobFolders_->isChecked())layout.job_subfolder=batch==0?"Temporary":(quick?"Quick-Job-":"Job-")+QString::number(batch);
    layout.parent_subfolders=parentFolders_->isChecked()&&!sourceFolder_->isChecked();
    if(dateFolders_->isChecked())layout.date_subfolder=outputDateFolder();
    layout.format_subfolders=formatFolders_->isChecked();layout.flatten_subfolders=flattenFolders_->isChecked();
    layout.converted_subfolder=convertedFolder_->isChecked();
    layout.source_folder=sourceFolder_->isChecked();layout.rename_conflicts=renameConflicts_->isChecked();layout.preserve_original_date=preserveOriginalDate_->isChecked();
    if(insertSuffix_->isChecked())layout.suffix=outputSuffix_->text().trimmed();
    return layout;
}
void MainWindow::openOutputFolder() {
    QString path;
    if(collectionTab()==2){if(viewedJob_==0)path=temporaryJob_.folder;else for(const auto& job:savedJobs_)if(job.number==viewedJob_)path=job.folder;}
    else path=outputProfiles_[videoQueueProfile_].lastFolder;
    if(path.isEmpty()){
        auto paths=selectedPaths();if(paths.isEmpty()&&proxy_->rowCount())paths.append(proxy_->index(0,0).data(Catalog::PathRole).toString());
        if(paths.isEmpty()&&(sourceFolder_->isChecked()||(parentFolders_->isEnabled()&&parentFolders_->isChecked()))){reportError("Cannot open output folder: Select a file to determine its output folder.");return;}
        const auto targets=selectedTargets();
        try {
            const auto layout=outputLayout(viewedJob_);
            if(animationConversionActive()) {
                path=outputFolder(paths.value(0),output_->text().trimmed(),animationExtension(animationTarget()),layout);
            } else if(videoQueueProfile_) {
                path=outputFolder(paths.value(0),output_->text().trimmed(),videoExtension(videoTarget().container),layout);
            } else path=outputFolder(paths.value(0),output_->text().trimmed(),targets.isEmpty()?Target::avif:targets.first(),layout);
        }
        catch(const std::exception& e){reportError("Cannot open output folder: "+QString::fromUtf8(e.what()),selectedPaths());return;}
    }
    if(path.isEmpty()||!QDir().mkpath(path)){reportError("Cannot open output folder: Choose a writable output folder.",selectedPaths());return;}
    if(!QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(path).absolutePath())))reportError("Cannot open output folder: The system file manager could not open this folder.",selectedPaths());
}
void MainWindow::applySearch() {appliedSearch_=search_->text();updateFilter();}
void MainWindow::resetFilters() {
    // Activate All before clearing its controls so restoring its saved tab
    // state cannot reapply filters after the reset.
    statusFilter_->button(0)->setChecked(true);updateFilter();
    search_->clear();appliedSearch_.clear();instant_->clear();format_->clear();range_->setCurrentIndex(0);
    minImageEdge_->setValue(0);megapixels_->setValue(0);dateEnabled_->setChecked(false);today_->setChecked(false);
    dateFrom_->setDate(QDate::currentDate().addDays(-1));dateTo_->setDate(QDate::currentDate());
    statusFilter_->button(0)->setChecked(true);updateFilter();
}
void MainWindow::rememberOutputFolder(const QString& path) {
    if(path.trimmed().isEmpty())return;
    const auto folder=QDir(path.trimmed()).absolutePath();
    if(!recentOutputFolders_.isEmpty()&&recentOutputFolders_.first()==folder)return;
    recentOutputFolders_.removeAll(folder);
    recentOutputFolders_.prepend(folder);
    while(recentOutputFolders_.size()>30)recentOutputFolders_.removeLast();
    saveHistory();
}
void MainWindow::loadHistory() {
    QFile file(configDirectory()+"/history.json");
    if(!file.open(QIODevice::ReadOnly))return;
    const auto object=QJsonDocument::fromJson(file.readAll()).object();
    auto strings=[](const QJsonValue& value){QStringList result;for(const auto& entry:value.toArray())if(entry.isString()&&!entry.toString().isEmpty())result.append(entry.toString());return result;};
    recentFolders_=strings(object.value("folders"));recentOutputFolders_=strings(object.value("outputFolders"));recentFiles_=strings(object.value("files"));lastFiles_=strings(object.value("lastFiles"));
}
void MainWindow::saveHistory() {
    const auto directory=configDirectory();
    QDir().mkpath(directory);QSaveFile file(directory+"/history.json");
    QJsonObject object;object.insert("version",1);object.insert("folders",QJsonArray::fromStringList(recentFolders_));object.insert("outputFolders",QJsonArray::fromStringList(recentOutputFolders_));object.insert("files",QJsonArray::fromStringList(recentFiles_));object.insert("lastFiles",QJsonArray::fromStringList(lastFiles_));
    if(!file.open(QIODevice::WriteOnly)){showLibraryMessage("Cannot save recent history",5000);return;}
    const auto data=QJsonDocument(object).toJson();if(file.write(data)!=data.size()||!file.commit())showLibraryMessage("Cannot save recent history",5000);
}
void MainWindow::addDroppedPaths(const QStringList& paths) {
    QStringList files;
    for(const auto& path:paths)if(supportedFile(path)||supportedVideoFile(path)){
        // A remote QFileInfo::isFile()/canonicalFilePath() can block the UI.
        // The catalog verifies and canonicalizes imported paths on its scan thread.
        const auto absolute=QDir::cleanPath(QFileInfo(path).absoluteFilePath());
        if(!files.contains(absolute))files.append(absolute);
    }
    if(!files.isEmpty()) {
        lastFiles_=files;
        for(auto it=files.crbegin();it!=files.crend();++it){recentFiles_.removeAll(*it);recentFiles_.prepend(*it);}
        while(recentFiles_.size()>1000)recentFiles_.removeLast();
        saveHistory();
    }
    addPaths(paths);
}
void MainWindow::addPaths(const QStringList& paths) {
    if(!paths.isEmpty()){
        if(statusFilter_->checkedId()!=0){statusFilter_->button(0)->setChecked(true);updateFilter();}
        std::function<void()> onImageAdded;
        if(videoConversionActive())onImageAdded=[this]{leaveVideoConversionForImage();};
        catalog_->addPaths(paths,recursive_->isChecked(),includeVideos_->isChecked(),std::move(onImageAdded));
    }
}

void MainWindow::leaveVideoConversionForImage() {
    auto* tabs=findChild<QTabWidget*>("settingsTabs");
    if(tabs->currentWidget()==videoPage_)tabs->setCurrentIndex(0);
}

void MainWindow::importVideoFrame(const QString& source) {
    grabVideoFrame(this,source,[this,source] {
        const auto output=outputProfiles_[0].directory.trimmed();
        OutputLayout layout;
        layout.source_folder=sourceFolder_->isChecked();
        layout.converted_subfolder=convertedFolder_->isChecked();
        if(output.isEmpty()&&!layout.source_folder)return QString{};
        return outputFolder(source,output,Target::png_hdr,layout);
    },[this](const QString& path,bool convert,bool hdr)->QString {
        if(statusFilter_->checkedId()!=0){statusFilter_->button(0)->setChecked(true);updateFilter();}
        collectionSelections_["0:"].files={path};
        rememberedImages_.insert(path);
        catalog_->addGeneratedImage(path);
        leaveVideoConversionForImage();
        requestAspectSample();
        syncSelection();
        updateCounts();
        if(!convert)return {};
        const auto targets=selectedTargets();
        if(targets.isEmpty())return "Frame saved. Select an output format to convert it.";
        if(routingToken_||updater_->installing())return "Frame saved. Use Convert selected when the main window is ready.";
        auto routing=std::make_shared<Routing>();
        routing->insert(path,{hdr,false,{}});
        return convertPaths({path},targets,false,true,false,false,false,routing)
            ?"Frame queued for conversion.":"Frame saved. See the output queue for the conversion error.";
    });
}

void MainWindow::updateVideoTab() {
    auto* tab=statusFilter_->button(VideoTab);
    const auto& videos=catalog_->videoPaths();
    const bool hasVideos=std::any_of(videos.cbegin(),videos.cend(),[this](const QString& path){return catalog_->isLibraryFile(path);});
    if(!hasVideos&&collectionTab()==VideoTab){statusFilter_->button(0)->setChecked(true);updateFilter();}
    tab->setVisible(hasVideos);
}

void MainWindow::switchInstantFilter(bool video) {
    if(video==instantBeforeVideo_.has_value())return;
    const auto generated=[this](const QString& original){
        const bool acceptGif=videoAcceptGif_->isChecked();
        auto query=original.trimmed();
        if(query.isEmpty())return QString(acceptGif?"$vid || $gif":"$vid");
        if(query.contains("||"))query="("+query+")";
        return query+(acceptGif?" && ($vid || $gif)":" && $vid");
    };
    const QSignalBlocker blocker(instant_);
    if(!video) {
        if(instant_->text()==generated(*instantBeforeVideo_))videoInstantFilters_.remove(filterTabKey_);
        else videoInstantFilters_.insert(filterTabKey_,{*instantBeforeVideo_,instant_->text()});
        instant_->setText(*instantBeforeVideo_);
        instantBeforeVideo_.reset();
        return;
    }
    instantBeforeVideo_=instant_->text();
    const auto saved=videoInstantFilters_.constFind(filterTabKey_);
    if(saved!=videoInstantFilters_.cend()&&saved->original==*instantBeforeVideo_) {
        instant_->setText(saved->edited);
        return;
    }
    instant_->setText(generated(*instantBeforeVideo_));
}

void MainWindow::updateFilter() {
    const int tab=statusFilter_->checkedId();
    if(tab!=1)selectionCollectionTab_=tab;
    const bool selected=tab==1;
    const int collection=collectionTab();
    for(auto* button:statusFilter_->buttons()) {
        const bool linked=selected&&statusFilter_->id(button)==collection;
        if(button->property("linkedSelection").toBool()==linked)continue;
        button->setProperty("linkedSelection",linked);
        button->style()->unpolish(button);button->style()->polish(button);button->update();
    }
    switchBrowserState();
    const auto key=browserScrollKey();
    const bool changed=key!=scrollKey_;
    if(changed) {
        saveBrowserScroll();
        restoringBrowserScroll_=true;
        sampleAspectAfterRestore_=true;
        aspectTimer_->stop();aspectSamplePending_=false;
    }
    switchInstantFilter(videoConversionActive());
    const bool showFilters=metadataFilters_->isChecked();
    searchRow_->setVisible(showFilters);
    metadataFilterPanel_->setVisible(showFilters);
    updateReorderMode();
    jobButton_->setText(collection==2?jobText(viewedJob_):QString("Jobs"));
    Filter f;f.status=collection==4?4:0;
    f.videosOnly=collection==VideoTab;
    f.artifactsOnly=collection==3;
    f.libraryOnly=collection==0||collection==4||collection==VideoTab;
    f.restrictPaths=selected||collection==2||collection==5;
    if(selected){
        const auto& state=collectionSelection();
        f.paths=state.entries();f.manualOrder=true;
    }else if(tab==5)f.paths=rememberedImages_;
    else if(tab==2){const QStringList* files=&temporaryJob_.files;for(const auto& job:savedJobs_)if(job.number==viewedJob_)files=&job.files;f.paths=QSet<QString>(files->cbegin(),files->cend());}
    f.search=appliedSearch_;f.text=instant_->text();f.filenameOnly=true;f.today=today_->isChecked();
    if(showFilters) {
        f.format=format_->text().trimmed();if(range_->currentIndex())f.range=range_->currentText();
        f.minMaxEdge=minImageEdge_->value();f.minMegapixels=megapixels_->value();
        if(dateEnabled_->isChecked()&&!f.today){f.from=dateFrom_->date();f.to=dateTo_->date();}
    }
    const bool dates=showFilters&&dateEnabled_->isChecked()&&!f.today;
    dateEnabled_->setEnabled(!f.today);dateFrom_->setEnabled(dates);dateTo_->setEnabled(dates);
    const bool wasSyncing=syncingSelection_;syncingSelection_=true;
    proxy_->setFilter(f);
    proxy_->setManualOrder(selected?collectionSelection().order:QStringList{});
    syncSelection();syncingSelection_=wasSyncing;updateBackgroundMetadata();updateCounts();
    if(changed){
        scrollKey_=key;scrollView_=qobject_cast<QAbstractItemView*>(views_->currentWidget());restoreBrowserScroll();
    }
}
void MainWindow::updateBackgroundMetadata() {
    const int sort=sort_->currentData().toInt();
    const bool basicSort=sort==Catalog::Name||sort==Catalog::Format||sort==Catalog::Size||sort==Catalog::Created||sort==Catalog::Modified||sort==Catalog::Status||sort==Catalog::Path||sort==Catalog::Error;
    const bool metadataSort=!basicSort;
    const bool metadataFilter=metadataFilters_->isChecked()&&(!format_->text().trimmed().isEmpty()||range_->currentIndex()!=0||minImageEdge_->value()>0||megapixels_->value()>0||dateEnabled_->isChecked());
    catalog_->setBackgroundMetadata(metadataSort||metadataFilter||today_->isChecked()||!appliedSearch_.trimmed().isEmpty());
}
void MainWindow::updatePresentation() {
    saveBrowserScroll();
    restoringBrowserScroll_=true;
    applyPresentation();
    updateFilter();
    restoreBrowserScroll();
}
void MainWindow::applyPresentation() {
    updateDetailColumns();
    findChild<QLabel*>("thumbnailSizeValue")->setText(QString::number(size_->value())+" dp");
    const bool details=viewMode_->checkedId()==2,grid=viewMode_->checkedId()==0;
    views_->setCurrentWidget(details?static_cast<QWidget*>(table_):list_);list_->setPresentation(grid,size_->value(),aspectRatios[aspectIndex_]);
    list_->setSmoothScrolling(smoothScrolling_->isChecked());table_->setSmoothScrolling(smoothScrolling_->isChecked());
    thumbnailAspect_->setText(aspectNames[aspectIndex_].section(' ',0,0));
    for(auto* action:thumbnailAspect_->menu()->actions())action->setChecked(action->data().toInt()==aspectIndex_);
    const bool fill=thumbnailFit_->isChecked();thumbnailFit_->setText(fill?"Fill":"Fit");delegate_->fill=fill;table_->setFillThumbnails(fill);
    table_->setIconSize(QSize(size_->value()/2,size_->value()/2));table_->verticalHeader()->setDefaultSectionSize(std::max(32,size_->value()/2+8));
}
void MainWindow::requestAspectSample() {
    if(!autoAspect_->isChecked()||viewMode_->checkedId()!=0||catalog_->scanning()||!proxy_->rowCount())return;
    if(restoringBrowserScroll_) {
        sampleAspectAfterRestore_=true;
        return;
    }
    aspectSamplePending_=true;aspectTimer_->start();
}
void MainWindow::setThumbnailAspect(int index) {
    index=std::clamp(index,0,4);if(index==aspectIndex_)return;
    const bool wasRestoring=restoringBrowserScroll_;
    aspectIndex_=index;
    updatePresentation();
    // Small grids can restore immediately. A large grid will resume when
    // the remaining layout batches have established its full scroll range.
    if(!wasRestoring)applyBrowserScroll();
}
void MainWindow::updateAutoThumbnailAspect() {
    if(restoringBrowserScroll_||!aspectSamplePending_||viewMode_->checkedId()!=0||catalog_->scanning())return;
    const auto visible=list_->firstVisibleRow(3);
    if(visible.isEmpty())return;
    QList<int> matches;
    for(const auto& index:visible) {
        const auto& record=catalog_->record(proxy_->mapToSource(index).row());
        if(!record.inspected)return;
        if(record.width<=0||record.height<=0)continue;
        const double ratio=record.aspectRatio();
        // Near-square images use square cells. Landscape and portrait ranges
        // are mirrored, with 1.6 separating 4:3 and 16:9 landscape cells.
        int match=ratio>=1.6?0:ratio>1.1?1:ratio<1.0/1.6?3:ratio<1.0/1.1?4:2;
        if(!portraitAspect_->isChecked()&&match>=3)match=2;
        matches.append(match);
    }
    aspectSamplePending_=false;
    int choice=-1,best=0;
    for(const int match:matches) {
        const int count=int(matches.count(match));
        if(count>best){choice=match;best=count;}
    }
    if(choice>=0)setThumbnailAspect(choice);
}
QStringList MainWindow::selectedPaths() const {
    QStringList out;
    const bool selectedTab=statusFilter_->checkedId()==1;
    const int count=selectedTab?catalog_->rowCount():catalog_->fileCount();
    for(int row=0;row<count;++row)if(imageSelection().contains(catalog_->entryKey(row)))
        out.append(catalog_->record(row).path);
    if(count>catalog_->fileCount())out.removeDuplicates();
    return out;
}
void MainWindow::showLibraryMessage(const QString& message,int timeout) {
    libraryMessage_=message;libraryMessageTimer_->stop();
    if(timeout>0)libraryMessageTimer_->start(timeout);
    updateCounts();
}
void MainWindow::updateCounts() {
    const bool video=videoConversionActive();
    const bool animation=animationConversionActive();
    QStringList processingNotes;
    if(animation) {
        if(animationEdge_->value()>0)processingNotes.append(QString("%1 px").arg(animationEdge_->value()));
    } else if(video) {
        if(videoMaxEdge_->value()>0)processingNotes.append(QString("%1 px").arg(videoMaxEdge_->value()));
        if(videoMode_->currentIndex()&&videoExposure_->value()!=0)processingNotes.append(QString("EV %1%2").arg(videoExposure_->value()>0?"+":"").arg(videoExposure_->value(),0,'g',3));
    } else if(mode_->currentIndex()==1){if(maxEdge_->value()>0)processingNotes.append(QString("%1 px").arg(maxEdge_->value()));if(autoColor_->isChecked()&&srgbClamp_->isChecked())processingNotes.append("sRGB");if(exposure_->value()!=0)processingNotes.append(QString("EV %1%2").arg(exposure_->value()>0?"+":"").arg(exposure_->value(),0,'g',3));if(rawAutoExposure_->isChecked())processingNotes.append("AE");}
    const QString progressCounts=queue_->skipped()||queue_->failed()
        ?QString("%p% (%v/%m/%1/%2)").arg(queue_->skipped()).arg(queue_->failed())
        :QString("%p% (%v/%m)");
    progress_->setFormat(progressCounts+(processingNotes.isEmpty()?QString{}:" ("+processingNotes.join(", ")+")"));
    const int selected=imageSelection().size();const bool busy=queue_->busy()||bool(routingToken_)||(updater_&&updater_->installing()),hasTargets=video||animation||!selectedTargets().isEmpty();
    if(auto* button=findChild<QPushButton*>("updateApplication"))button->setEnabled(!busy&&!updater_->busy());
    counts_->setText(QString("%1 visible / %2 files\n%3 selected%4").arg(proxy_->rowCount()).arg(collectionTab()==3?catalog_->artifactCount():catalog_->libraryCount()).arg(selected).arg(libraryMessage_.isEmpty()?QString{}:" · "+libraryMessage_));counts_->setToolTip(counts_->text());
    auto stateStyle=[](QPushButton* button,const char* name,bool value){if(button->property(name).isValid()&&button->property(name).toBool()==value)return;button->setProperty(name,value);button->style()->unpolish(button);button->style()->polish(button);button->update();};
    stateStyle(selected_,"noSelection",selected==0);stateStyle(cancel_,"running",queue_->busy()||bool(routingToken_));
    progressStop_->setVisible(queue_->busy()||bool(routingToken_));
    const auto& selection=imageSelection();
    const auto& videos=catalog_->videoPaths();
    const auto& smaller=selection.size()<videos.size()?selection:videos;
    const auto& larger=selection.size()<videos.size()?videos:selection;
    int selectedVideos=std::count_if(smaller.cbegin(),smaller.cend(),[&](const QString& path){return larger.contains(path);});
    if(!videos.isEmpty()&&statusFilter_->checkedId()==1)
        for(int row=catalog_->fileCount();row<catalog_->rowCount();++row)
            if(selection.contains(catalog_->entryKey(row))&&catalog_->record(row).video)++selectedVideos;
    const int selectedImages=selected-selectedVideos;
    const bool imageOnlyVideoSelection=video&&selected>0&&selectedVideos==0;
    const int visibleImages=proxy_->imageCount();
    const auto canConvert=[&](int count){
        return !routingToken_&&count>0&&hasTargets&&!(updater_&&updater_->installing())
            &&(!queue_->busy()||collectionTab()==2||count<quickJobLimit);
    };
    selected_->setEnabled(animation?canConvert(selected):video?canConvert(selectedVideos):statusFilter_->checkedId()!=VideoTab&&canConvert(selectedImages));
    visible_->setEnabled(!imageOnlyVideoSelection&&canConvert(animation?proxy_->rowCount():video?proxy_->rowCount()-visibleImages:visibleImages));
    cancel_->setEnabled(queue_->busy()||bool(routingToken_));remove_->setEnabled(selected>0&&(statusFilter_->checkedId()==1||!busy));cancelJob_->setVisible(collectionTab()==2);cancelJob_->setEnabled(collectionTab()==2&&(queue_->hasPendingBatch(viewedJob_)||queue_->hasRunningMedia(viewedJob_)));
    clear_->setToolTip("Clear the current tab");
    clear_->setEnabled(statusFilter_->checkedId()==2?false:statusFilter_->checkedId()==1?!collectionSelection().files.isEmpty():statusFilter_->checkedId()==5?!rememberedImages_.isEmpty():!busy&&(proxy_->rowCount()>0||catalog_->scanning()));
    running_->setEnabled(queue_->busy());clearJobs_->setEnabled(!busy);workers_->setEnabled(!busy);parallelRead_->setEnabled(!busy);
}
void MainWindow::updateDetailColumns() {
    // Use loaded catalog values without triggering metadata reads. Keep Name
    // as the empty table's anchor; filters should not make columns flicker.
    QVector<bool> populated(Catalog::ColumnCount,false);populated[Catalog::Name]=true;
    for(int row=0;row<catalog_->rowCount();++row)for(int column=0;column<Catalog::ColumnCount;++column) {
        if(populated[column]||(column==Catalog::Size&&catalog_->record(row).bytes<=0))continue;
        populated[column]=!catalog_->index(row,column).data().toString().trimmed().isEmpty();
    }
    for(int column=0;column<Catalog::ColumnCount;++column)
        if(table_->isColumnHidden(column)==populated[column])table_->setColumnHidden(column,!populated[column]);
}
void MainWindow::showMetadata() {
    QModelIndex index=selection_->currentIndex();const auto selected=selection_->selectedRows(0);
    if(!index.isValid()&&!selected.isEmpty())index=selected.first();
    if(!index.isValid()){inspector_->clear();return;}
    const auto& r=catalog_->record(proxy_->mapToSource(index).row());
    QString text=r.path+"\n\n"+QString("%1 × %2 · %3 · %4 bit\n%5 · %6\nStatus: %7\n").arg(r.width).arg(r.height).arg(r.format).arg(r.bits).arg(r.transfer,r.primaries,r.status);
    text+="\nCreated: "+r.created.toString("yyyy-MM-dd HH:mm:ss")+"\nModified: "+r.modified.toString("yyyy-MM-dd HH:mm:ss")+"\nEXIF date: "+r.captured.toString("yyyy-MM-dd HH:mm:ss")+"\n";
    if(!r.error.isEmpty())text+="\n"+r.error+"\n";
    if(!r.metadataWarning.isEmpty())text+="\nMetadata note: "+r.metadataWarning+"\n";
    text+="\nEXIF\n";for(auto it=r.exif.cbegin();it!=r.exif.cend();++it)text+=it.key()+" = "+it.value()+"\n";inspector_->setPlainText(text);
}
void MainWindow::convertFiles(bool selected) {
    const bool video=videoConversionActive();
    const bool animation=animationConversionActive();
    if(!video&&!animation&&statusFilter_->checkedId()==VideoTab)return;
    QStringList paths;
    QList<unsigned> delays;
    const auto appendAnimation=[&](const QModelIndex& index) {
        paths.append(index.data(Catalog::PathRole).toString());
        delays.append(list_->cardDelay(index.data(Catalog::EntryRole).toString()));
    };
    if(!animation&&selected)paths=selectedPaths();
    else if(animation&&selected&&proxy_->filter().manualOrder) {
        for(const auto& index:proxy_->sortedEntries(collectionSelection().entries()))
            if(imageSelection().contains(index.data(Catalog::EntryRole).toString()))
                appendAnimation(index);
    }
    else {
        auto hidden=selected?imageSelection():QSet<QString>{};
        for(int row=0;row<proxy_->rowCount();++row) {
            const auto index=proxy_->index(row,0);
            const auto path=index.data(Catalog::PathRole).toString();
            if(!selected||hidden.remove(path)) {
                if(animation)appendAnimation(index);
                else paths<<path;
            }
        }
        if(!hidden.isEmpty())for(const auto& path:catalog_->paths(true))if(hidden.contains(path)) {
            paths<<path;
            if(animation)delays.append(list_->cardDelay(path));
        }
    }
    if(!animation) {
        if(!selected&&proxy_->filter().manualOrder&&catalog_->rowCount()>catalog_->fileCount())paths.removeDuplicates();
        paths.erase(std::remove_if(paths.begin(),paths.end(),[video](const QString& path){return supportedVideoFile(path)!=video;}),paths.end());
    }
    const bool reuse=collectionTab()==2;
    const bool quick=!paths.isEmpty()&&paths.size()<quickJobLimit&&!reuse;
    if(animation)convertAnimationFiles(std::move(paths),std::move(delays),reuse,quick);
    else if(video)convertVideos(paths,reuse,quick);
    else convertPaths(paths,selectedTargets(),false,false,quick,reuse,quick);
}
void MainWindow::convertVideos(const QStringList& paths,bool reuseJob,bool quick) {
    if(paths.isEmpty()||routingToken_||(!quick&&!reuseJob&&queue_->busy())||(updater_&&updater_->installing()))return;
    try {
        const QString directory=sourceFolder_->isChecked()?QString{}:outputProfiles_[1].directory.trimmed();
        if(directory.isEmpty()&&!sourceFolder_->isChecked())throw std::invalid_argument("Choose an output folder");
        Options options;
        options.mode=Mode::process;
        options.overwrite=overwrite_->isEnabled()&&overwrite_->isChecked();
        options.exposure=videoExposure_->isEnabled()?float(videoExposure_->value()):0.f;
        options.max_edge=unsigned(videoMaxEdge_->value());
        videoTone_.apply(options);
        const bool reuseQuick=quick&&quickJob_>=0;
        const auto batch=reuseJob?viewedJob_:reuseQuick?quickJob_:nextJob_;
        auto jobs=makeVideoJobs(paths,directory,options,videoTarget(),outputLayout(batch,quick));
        startConversion(std::move(jobs),batch,false,quick,reuseJob,reuseQuick,quick,directory,outputProfiles_[1].parallelJobs);
    } catch(const std::exception& error) {
        reportError(QString::fromUtf8(error.what()));
    }
}
bool MainWindow::convertPaths(const QStringList& paths,const QVector<Target>& targets,bool exactTargets,bool priority,bool append,bool reuseJob,bool quick,std::shared_ptr<const Routing> routing) {
    if(routingToken_||paths.isEmpty()||(!priority&&!append&&!reuseJob&&queue_->busy())||(updater_&&updater_->installing()))return false;
    try {
        if(targets.isEmpty())throw std::invalid_argument("Select at least one output format");
        const QString directory=sourceFolder_->isChecked()?QString{}:outputProfiles_[0].directory.trimmed();
        const int parallelJobs=outputProfiles_[0].parallelJobs;
        if(directory.isEmpty()&&!sourceFolder_->isChecked())throw std::invalid_argument("Choose an output folder");
        const bool acceptSdr=acceptSdr_->isChecked();
        const bool acceptGif=acceptGif_->isChecked();
        const bool full=reconstruction_->currentIndex()==int(GainMapReconstruction::full_image);
        const bool needsHdr=std::any_of(targets.cbegin(),targets.cend(),isHdrTarget);
        const auto route=[=](Target target,const SourceRouting& source)->std::optional<Target> {
            if(!acceptGif&&source.animated)return {};
            if(!isHdrTarget(target))return target;
            if(source.gainmap&&!full)return sdrEquivalent(target);
            if(exactTargets||source.hdr||!source.error.isEmpty())return target;
            if(!acceptSdr)return {};
            return target==Target::jxl_scrgb?target:sdrEquivalent(target);
        };
        const bool reuseQuick=quick&&quickJob_>=0;
        const qint64 batch=reuseJob?viewedJob_:reuseQuick?quickJob_:priority?0:nextJob_;
        auto layout=outputLayout(batch,quick);
        auto prepared=std::make_shared<Routing>();
        if(routing)*prepared=*routing;
        for(int row=0;row<catalog_->fileCount();++row) {
            const auto& record=catalog_->record(row);
            if(record.raw)layout.raw_inputs.insert(record.path);
            if((needsHdr||!acceptGif)&&!routing&&record.inspected&&!record.transfer.isEmpty())
                prepared->insert(record.path,{record.raw||record.format=="JXR"||record.hdr||record.transfer=="Linear",record.gainmap,{},record.animated});
        }
        QStringList missing;
        if(needsHdr||!acceptGif)for(const auto& path:paths) {
            const auto extension=QFileInfo(path).suffix().toLower();
            if(!acceptGif&&(extension=="gif"||extension=="apng"||extension=="awebp"||extension=="heics"||extension=="heifs")){
                prepared->insert(path,{false,false,{},true});
            }else if(!prepared->contains(path)) {
                if((needsHdr&&needsHdrInspection(path))||(!acceptGif&&mayBeAnimatedImage(path)))missing.append(path);
                else prepared->insert(path,{needsHdr&&hdrInput(path),false,{}});
            }
        }
        QMap<Target,Options> options;
        for(auto target:targets) {
            options.insert(target,optionsForTarget(target));
            if(isHdrTarget(target)&&(!full||(!exactTargets&&acceptSdr)))
                options.insert(sdrEquivalent(target),optionsForTarget(sdrEquivalent(target)));
        }

        const auto makeRoutedJobs=[=](const QSet<QString>& conflicts) {
            QMap<Target,QStringList> groups;
            QSet<QString> inputs;
            for(const auto& path:paths) {
                const auto source=prepared->value(path);
                QSet<int> seen;
                for(auto requested:targets)if(const auto target=route(requested,source);target&&!seen.contains(int(*target))) {
                    seen.insert(int(*target));groups[*target].append(path);
                }
                inputs.insert(QFileInfo(path).absoluteFilePath().toCaseFolded());
            }
            QVector<Job> jobs;
            for(auto it=groups.cbegin();it!=groups.cend();++it)
                jobs+=makeJobs(it.value(),directory,options.value(it.key()),layout);
            if(jobs.isEmpty()&&std::none_of(paths.cbegin(),paths.cend(),[&](const QString& path){return !acceptGif&&prepared->value(path).animated;}))
                throw std::invalid_argument("No inputs match the selected targets. Enable Accept SDR formats to include SDR sources with SDR output equivalents.");
            for(auto& job:jobs) {
                if(inputs.contains(QFileInfo(job.output).absoluteFilePath().toCaseFolded()))
                    throw std::invalid_argument("Output would replace an input file");
                job.preparation_error=prepared->value(job.input).error;
                job.skip_existing=conflicts.contains(job.input);
            }
            return jobs;
        };
        if(missing.isEmpty()) {
            auto jobs=makeRoutedJobs({});
            if(jobs.isEmpty()){showLibraryMessage("No inputs match with Accept GIF formats turned off.",5000);return false;}
            return startConversion(std::move(jobs),batch,priority,append,reuseJob,reuseQuick,quick,directory,parallelJobs);
        }

        const bool skipMode=!layout.rename_conflicts&&!options.cbegin().value().overwrite;
        auto token=std::make_shared<std::atomic_bool>(true);routingToken_=token;
        queueState_->setText(skipMode?"Checking output conflicts…":"Checking source HDR/SDR metadata…");updateCounts();
        routingWorkers_.start([this,paths,targets,exactTargets,priority,append,reuseJob,reuseQuick,quick,
                               directory,batch,parallelJobs,layout,options,skipMode,token,missing,prepared,
                               acceptSdr,full,route,makeRoutedJobs] {
            QVector<Job> jobs;
            QString error;
            try {
                QSet<QString> conflicts;
                if(skipMode) {
                    // Until inspection, an uncached image could route to HDR,
                    // an SDR equivalent, or neither. Skip its probe only when
                    // every possible output name already exists.
                    const QSet<QString> unknown(missing.cbegin(),missing.cend());
                    QMap<Target,QStringList> candidates;
                    for(const auto& path:paths) {
                        if(!token->load())return;
                        QSet<int> seen;
                        const auto add=[&](const SourceRouting& source) {
                            for(auto requested:targets)if(const auto target=route(requested,source);target&&!seen.contains(int(*target))){
                                seen.insert(int(*target));candidates[*target].append(path);
                            }
                        };
                        if(unknown.contains(path)) {
                            add({true,false,{}});
                            if(acceptSdr&&!exactTargets)add({});
                            if(!full&&mayHaveGainMap(path))add({true,true,{}});
                        } else add(prepared->value(path));
                    }
                    conflicts=unknown;
                    for(auto it=candidates.cbegin();it!=candidates.cend();++it) {
                        if(!token->load())return;
                        bool numbered=false;
                        QVector<Job> possible;
                        try {possible=makeJobs(it.value(),directory,options.value(it.key()),layout,&numbered);}
                        catch(const std::invalid_argument&) {
                            // A possible route can have a filename conflict
                            // with an input that disappears after routing.
                            for(const auto& path:it.value())conflicts.remove(path);
                            continue;
                        }
                        for(const auto& job:possible) {
                            if(!token->load())return;
                            if(conflicts.contains(job.input)&&(numbered||!outputExists(job.output)))conflicts.remove(job.input);
                        }
                    }
                    QMetaObject::invokeMethod(this,[this,token] {
                        if(routingToken_==token)queueState_->setText("Checking source HDR/SDR metadata…");
                    },Qt::QueuedConnection);
                }
                for(const auto& path:missing) {
                    if(!token->load())return;
                    SourceRouting info;
                    if(conflicts.contains(path)) {
                        // All possible targets can be skipped. Use the
                        // requested HDR target to report the conflict.
                        info.hdr=true;
                    }
                    if(!conflicts.contains(path)||mayBeAnimatedImage(path))try {
#ifdef _WIN32
                        const auto source=inspect(std::filesystem::path(path.toStdWString()),[token]{return !token->load();});
#else
                        const auto source=inspect(std::filesystem::u8path(path.toUtf8().constData()),[token]{return !token->load();});
#endif
                        info.animated=source.animated;
                        if(source.animated)conflicts.remove(path);
                        if(!conflicts.contains(path)) {
                            info.hdr=source.raw||source.format=="JXR"||source.hdr||source.transfer=="Linear";
                            info.gainmap=source.gainmap;
                        }
                    }catch(const std::exception& e){info.error=QString::fromUtf8(e.what());}
                    catch(...){info.error="Unknown source inspection failure";}
                    prepared->insert(path,info);
                }
                if(!token->load())return;
                jobs=makeRoutedJobs(conflicts);
            }catch(const std::exception& e){error=QString::fromUtf8(e.what());}
            catch(...){error="Unknown conversion preparation failure";}
            QMetaObject::invokeMethod(this,[this,token,error,paths,batch,priority,append,reuseJob,reuseQuick,
                                            quick,directory,parallelJobs,jobs=std::move(jobs)]() mutable {
                if(routingToken_!=token)return;
                routingToken_.reset();
                try {
                    if(!error.isEmpty())throw std::runtime_error(error.toStdString());
                    if(jobs.isEmpty()) {
                        queueState_->setText("Ready");
                        showLibraryMessage("No inputs match with Accept GIF formats turned off.",5000);
                    }else startConversion(std::move(jobs),batch,priority,append,reuseJob,reuseQuick,quick,directory,parallelJobs);
                }catch(const std::exception& e){reportError("Cannot start conversion: "+QString::fromUtf8(e.what()),paths);}
                updateCounts();
            },Qt::QueuedConnection);
        });
        return true;
    }catch(const std::exception& e){reportError("Cannot start conversion: "+QString::fromUtf8(e.what()),paths);return false;}
}

bool MainWindow::startConversion(QVector<Job> jobs,qint64 batch,bool priority,bool append,bool reuseJob,bool reuseQuick,bool quick,const QString& directory,int parallelJobs) {
    if(reuseJob&&batch>0&&std::none_of(savedJobs_.cbegin(),savedJobs_.cend(),[batch](const SavedJob& saved){return saved.number==batch;}))
        throw std::invalid_argument("The selected job no longer exists");
    // Discard stale results for rerun inputs without changing job identity.
    if(reuseJob&&!queue_->hasRunningBatch(batch)&&!queue_->hasPendingBatch(batch)) {
        QSet<QString> rerun;
        for(const auto& job:jobs) {
            if(job.animation)for(const auto& input:job.animation->inputs)rerun.insert(input);
            else rerun.insert(job.input);
        }
        for(auto& saved:savedJobs_)if(saved.number==batch) {
            for(auto it=saved.outputs.begin();it!=saved.outputs.end();)if(rerun.contains(it->input))it=saved.outputs.erase(it);else ++it;
            break;
        }
    }
    for(auto& job:jobs)job.batch=batch;
    recordJob(jobs,priority,reuseJob||reuseQuick,quick);
    if(!directory.isEmpty())rememberOutputFolder(directory);
    if(quick)quickJob_=batch;
    if(!queue_->busy())queue_->setParallelRead(parallelRead_->isChecked());
    if(priority||reuseJob||quick)queue_->enqueueNext(std::move(jobs),parallelJobs);
    else if(append)queue_->enqueue(std::move(jobs),parallelJobs);
    else queue_->start(std::move(jobs),parallelJobs);
    refreshJobs();updateCounts();
    return true;
}
void MainWindow::reportError(const QString& message,const QStringList& paths) {
    catalog_->beginStatusUpdates();
    for(const auto& path:paths)catalog_->setStatus(path,"Failed",message);
    catalog_->endStatusUpdates();
    queueState_->setText(message);logMessage(message);
}
void MainWindow::stopQueue() {
    if(routingToken_){routingToken_->store(false);routingToken_.reset();queueState_->setText("Conversion preparation cancelled");}
    queue_->cancelPending();updateCounts();
}
void MainWindow::logMessage(const QString& message) {
    const auto line="["+QTime::currentTime().toString("HH:mm:ss")+"] "+message;
    if(queueStatusBatchDepth_)queueStatusLogs_.append(line);else outputLog_->appendPlainText(line);
}
void MainWindow::checkForUpdates() {
    if(!checkUpdates_->isChecked()){updateTimer_->stop();return;}
    // Test windows retain the scheduler but never contact the real release API.
    if(!QStandardPaths::isTestModeEnabled())updater_->check();
    const auto now=QTime::currentTime();updateTimer_->start(3600000-now.minute()*60000-now.second()*1000-now.msec());
}
void MainWindow::closeEvent(QCloseEvent* event) {
    if(routingToken_){routingToken_->store(false);routingToken_.reset();}
    if(queue_->busy()){closeWhenIdle_=true;queue_->cancelPending();queueState_->setText("Closing after the queue stops…");event->ignore();return;}
    for(auto* dialog:findChildren<QDialog*>("videoFrameDialog",Qt::FindDirectChildrenOnly))dialog->close();
    event->accept();
}
bool MainWindow::eventFilter(QObject* watched,QEvent* event) {
    if(event->type()==QEvent::Enter&&watched->objectName()=="chooseOutputFolder") {
        auto* button=static_cast<QPushButton*>(watched);
        QTimer::singleShot(350,button,[this,button] {
            if(!button->underMouse()||!button->isVisible()||!button->isEnabled()||button->isDown()||
               recentOutputFolders_.isEmpty()||QApplication::activeModalWidget())return;
            auto* menu=button->findChild<QMenu*>("outputFolderHistory");
            if(!menu->isVisible())menu->popup(button->mapToGlobal(QPoint(0,button->height())));
        });
    }
    if(targets_&&watched==targets_->viewport()&&event->type()==QEvent::MouseButtonRelease) {
        auto* mouse=static_cast<QMouseEvent*>(event);
        if(mouse->button()==Qt::LeftButton) {
            auto* item=targets_->itemAt(mouse->position().toPoint());
            if(item&&(item->flags()&Qt::ItemIsEnabled))item->setCheckState(item->checkState()==Qt::Checked?Qt::Unchecked:Qt::Checked);
            return true;
        }
    }
    if(event->type()==QEvent::Wheel&&watched==jobButton_) {
        auto* wheel=static_cast<QWheelEvent*>(event);
        if(wheel->phase()==Qt::ScrollBegin)jobWheelSteps_=0;
        jobWheelSteps_+=wheel->angleDelta().y()?wheel->angleDelta().y()/120.0:wheel->pixelDelta().y()/40.0;
        const int steps=static_cast<int>(jobWheelSteps_);jobWheelSteps_-=steps;
        const auto actions=jobMenu_->actions();
        if(steps&&!actions.isEmpty()) {
            int current=0;for(int i=0;i<actions.size();++i)if(actions[i]->data().toLongLong()==viewedJob_){current=i;break;}
            const int next=std::clamp(current-steps,0,int(actions.size())-1);
            if(next!=current||statusFilter_->checkedId()!=2)showJob(actions[next]->data().toLongLong());
        }
        if(wheel->phase()==Qt::ScrollEnd)jobWheelSteps_=0;
        wheel->accept();return true;
    }
    if(event->type()==QEvent::Wheel&&!wheelChanges_->isChecked()&&
       (qobject_cast<QComboBox*>(watched)||qobject_cast<QAbstractSpinBox*>(watched)||qobject_cast<QSlider*>(watched))) {
        event->ignore();return true;
    }
    return QMainWindow::eventFilter(watched,event);
}
void MainWindow::dragEnterEvent(QDragEnterEvent* event){if(event->mimeData()->hasUrls())event->acceptProposedAction();}
void MainWindow::dropEvent(QDropEvent* event){if(event->mimeData()->hasUrls()){addDroppedPaths(urlPaths(event->mimeData()));event->acceptProposedAction();}}
}
