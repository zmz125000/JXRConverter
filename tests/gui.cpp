#include <QStatusBar>
#include <QtTest>
#include <QAbstractItemModelTester>
#include <QCheckBox>
#include <QComboBox>
#include <QColorSpace>
#include <QButtonGroup>
#include <QAbstractButton>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QHeaderView>
#include <QIcon>
#include <cmath>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QLocale>
#include <QListWidget>
#include <QMimeData>
#include <QSettings>
#include <QSignalSpy>
#include <QElapsedTimer>
#include <QSemaphore>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QStandardItemModel>
#include <QScrollBar>
#include <QScrollArea>
#include <QGroupBox>
#include <QLayout>
#include <QFormLayout>
#include <QPushButton>
#include <QProgressBar>
#include <QDateEdit>
#include <QDesktopServices>
#include <QScopeGuard>
#include <QMenu>
#include <QAction>
#include <QActionGroup>
#include <QToolBar>
#include <QTimer>
#include <QWheelEvent>
#include <QTemporaryDir>
#include <exiv2/exiv2.hpp>
#include <atomic>
#include <future>
#include "window.hpp"
#include "updater.hpp"
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSysInfo>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProcess>
#include "output_capture.hpp"
#include <cstdio>
#include <cstring>
#include "settings.hpp"
#include "style.hpp"
#include "views.hpp"
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
#include <QDBusConnection>
class FileManagerReceiver : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.FileManager1")
public:
    QStringList items;
public slots:
    void ShowItems(const QStringList& uris,const QString&) {items=uris;}
};
#endif
using namespace jxrc::gui;

class ReleaseReply : public QNetworkReply {
    QByteArray body_;qint64 offset_=0;
public:
    ReleaseReply(const QNetworkRequest& request,QByteArray body,bool fail,QObject* parent):QNetworkReply(parent),body_(std::move(body)) {
        setRequest(request);setUrl(request.url());setOperation(QNetworkAccessManager::GetOperation);setAttribute(QNetworkRequest::HttpStatusCodeAttribute,200);open(QIODevice::ReadOnly|QIODevice::Unbuffered);
        QTimer::singleShot(0,this,[this,fail]{if(isFinished())return;if(fail)setError(QNetworkReply::HostNotFoundError,"Test network failure");else emit readyRead();setFinished(true);emit finished();});
    }
    void abort() override {if(!isFinished()){setError(QNetworkReply::OperationCanceledError,"Cancelled");setFinished(true);emit finished();}}
    qint64 bytesAvailable() const override {return body_.size()-offset_+QNetworkReply::bytesAvailable();}
protected:
    qint64 readData(char* data,qint64 maximum) override {if(offset_==body_.size())return -1;const auto count=std::min(maximum,qint64(body_.size())-offset_);std::memcpy(data,body_.constData()+offset_,size_t(count));offset_+=count;return count;}
};
class ReleaseNetwork : public QNetworkAccessManager {
public:
    QByteArray response;bool fail=false;int requests=0;
protected:
    QNetworkReply* createRequest(Operation,const QNetworkRequest& request,QIODevice*) override {++requests;return new ReleaseReply(request,response,fail,this);}
};

class FolderReceiver : public QObject {
    Q_OBJECT
public:
    QUrl opened;
public slots:
    void open(const QUrl& url){opened=url;}
};

class GuiTests : public QObject {
    Q_OBJECT
    QTemporaryDir temp_;
    QString makeImage(const QString& directory,const QString& name,int width,int height,int iso,const QString& captured="2025:06:12 14:30:00") {
        QDir().mkpath(directory);const QString path=directory+"/"+name;
        QImage image(width,height,QImage::Format_RGB32);image.fill(QColor(180,95,45));
        if(!image.save(path,"JPEG"))return {};
        auto file=Exiv2::ImageFactory::open(path.toStdString());file->readMetadata();auto& exif=file->exifData();
        exif["Exif.Image.Make"]="Test";exif["Exif.Image.Model"]="Camera Body";exif["Exif.Photo.LensModel"]="Prime 50";
        exif["Exif.Photo.ISOSpeedRatings"]=uint16_t(iso);exif["Exif.Photo.FNumber"]=Exiv2::URational(28,10);
        exif["Exif.Photo.ExposureTime"]=Exiv2::URational(1,125);exif["Exif.Photo.FocalLength"]=Exiv2::URational(50,1);
        exif["Exif.Photo.DateTimeOriginal"]=captured.toStdString();file->writeMetadata();
        // Catalog paths are canonical; macOS temporary paths often pass through
        // the /var -> /private/var symlink.
        return QFileInfo(path).canonicalFilePath();
    }
    QString root(const char* name) {return temp_.path()+"/"+QString::fromUtf8(name);}
    bool inspected(Catalog& model) {for(int row=0;row<model.rowCount();++row)if(!model.record(row).inspected)return false;return true;}
    QAction* savedJob(MainWindow& window,qint64 number) {for(auto* action:window.findChild<QMenu*>("jobMenu")->actions())if(action->data().toLongLong()==number)return action;return nullptr;}
    bool chooseJob(MainWindow& window,qint64 number) {auto* action=savedJob(window,number);if(!action)return false;action->trigger();return true;}
    QJsonObject savedJobJson(qint64 number) {
        QFile file(configDirectory()+"/jobs.json");if(!file.open(QIODevice::ReadOnly))return {};
        for(const auto& entry:QJsonDocument::fromJson(file.readAll()).object().value("jobs").toArray()) {
            const auto job=entry.toObject();if(job.value("number").toVariant().toLongLong()==number)return job;
        }
        return {};
    }
private slots:
    void initTestCase() {
        applyDesktopStyle();
        QVERIFY(temp_.isValid());QStandardPaths::setTestModeEnabled(true);QCoreApplication::setOrganizationName("JxrcTests");QCoreApplication::setApplicationName("DesktopTests");appSettings().clear();
    }
    void init() {QFile::remove(configDirectory()+"/jobs.json");}
    void fixedAppearanceControls() {
        appSettings().clear();MainWindow window;window.show();
        auto* update=window.findChild<QPushButton*>("updateApplication");auto* theme=window.findChild<QComboBox*>("theme");
        auto* appearance=window.findChild<QToolBar*>("appearanceToolbar");QVERIFY(appearance);QVERIFY(appearance->isAncestorOf(update));QVERIFY(appearance->isAncestorOf(theme));
        auto* updater=window.findChild<Updater*>();
        for(int style=0;style<3;++style){theme->setCurrentIndex(style);
            for(const auto& size:{QSize(980,640),QSize(1440,920),QSize(1100,760),QSize(980,640)}){
                window.resize(size);
                for(const auto& text:{QString("Update"),QString("Downloading update…"),QString("Update available"),QString("Update")}){
                    updater->statusChanged(text);QTest::qWait(10);
                    QCOMPARE(window.width(),size.width());
                    for(auto* control:{static_cast<QWidget*>(update),static_cast<QWidget*>(theme)}){
                        QVERIFY(control->isVisible());QVERIFY(window.rect().contains(QRect(control->mapTo(&window,QPoint{}),control->size())));
                    }
                    QCOMPARE(update->height(),theme->height());
                    const int rightGap=window.width()-(theme->mapTo(&window,QPoint{}).x()+theme->width());
                    QVERIFY2(rightGap<=16,qPrintable(QString("Theme left %1 px of unused space at the right edge").arg(rightGap)));
                }
            }
        }
        theme->setCurrentIndex(0);appSettings().clear();
    }
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
    void revealSelectedImage() {
        auto bus=QDBusConnection::sessionBus();if(!bus.isConnected())QSKIP("No session bus; run under dbus-run-session");
        if(!bus.registerService("org.freedesktop.FileManager1"))QSKIP("A real file manager owns this session; run under dbus-run-session");
        auto cleanup=qScopeGuard([&]{bus.unregisterObject("/org/freedesktop/FileManager1");bus.unregisterService("org.freedesktop.FileManager1");});
        FileManagerReceiver receiver;QVERIFY(bus.registerObject("/org/freedesktop/FileManager1",&receiver,QDBusConnection::ExportAllSlots));
        const auto a=makeImage(root("image folder"),"a.jpg",32,24,100);
        const auto path=makeImage(root("image folder"),"照片 #1.jpg",32,24,100);
        MainWindow window;window.show();window.addPaths({a,path});QTRY_COMPARE(window.catalog()->rowCount(),2);
        auto* view=window.findChild<FileListView*>();auto* model=window.filterModel();
        int row=0;while(row<model->rowCount()&&model->index(row,0).data(Catalog::PathRole).toString()!=path)++row;QVERIFY(row<model->rowCount());
        bool chosen=false;QTimer::singleShot(0,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;auto* action=menu->findChild<QAction*>("revealImageFile");if(!action){menu->close();return;}chosen=true;menu->setActiveAction(action);QTest::keyClick(menu,Qt::Key_Return);});
        view->customContextMenuRequested(view->visualRect(model->index(row,0)).center());QVERIFY(chosen);
        QTRY_COMPARE(receiver.items,QStringList{QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded)});
    }
#endif
    void metadataAndThumbnails() {
        const auto file=makeImage(root("metadata"),"orange.jpg",128,64,400);QVERIFY(!file.isEmpty());
        const auto metadata=readMetadata(file);QCOMPARE(metadata.width,128);QCOMPARE(metadata.height,64);QCOMPARE(metadata.iso,400);
        QCOMPARE(metadata.format,QString("JPEG"));QCOMPARE(metadata.camera,QString("Test Camera Body"));QCOMPARE(metadata.lens,QString("Prime 50"));
        QVERIFY(std::abs(metadata.aperture-2.8)<0.01);QVERIFY(std::abs(metadata.shutter-0.008)<0.00001);QCOMPARE(metadata.captured.date(),QDate(2025,6,12));
        QVERIFY(metadata.exif.contains("Exif.Photo.ISOSpeedRatings"));
        const auto thumbnail=readThumbnail(file,48);QVERIFY(!thumbnail.isNull());QCOMPARE(thumbnail.size(),QSize(48,24));
        auto info=jxrc::inspect(std::filesystem::u8path(file.toStdString()));QCOMPARE(info.width,128u);QVERIFY(!info.hdr);
        jxrc::Options options;options.target=jxrc::Target::avif;options.quality.preset=jxrc::Preset::lossless;
        const QString avif=root("metadata")+"/orange.avif";jxrc::convert(std::filesystem::u8path(file.toStdString()),std::filesystem::u8path(avif.toStdString()),options);
        const auto avifRecord=readMetadata(avif);QCOMPARE(avifRecord.width,128);QCOMPARE(avifRecord.format,QString("AVIF"));
        const auto nativeThumbnail=readThumbnail(avif,40);QVERIFY(!nativeThumbnail.isNull());QCOMPARE(nativeThumbnail.width(),40);
    }
    void listDescriptionsIncludeMetadataAndWrap() {
        const auto path=makeImage(root("list-description"),"photo.jpg",128,64,400);
        Catalog catalog;catalog.addPaths({path});QTRY_COMPARE(catalog.rowCount(),1);QTRY_VERIFY(inspected(catalog));
        const auto index=catalog.index(0,0);
        const auto summary=index.data(Catalog::SummaryRole).toString();
        const auto details=index.data(Catalog::DetailsRole).toString();
        QCOMPARE(summary,QString("128 × 64 · JPEG · sRGB"));
        for(const auto& field:{QString("Test Camera Body"),QString("Prime 50"),QString("400"),QString("f/2.8"),QString("1/125 s"),QString("8-bit"),QString("128 × 64"),QString("50 mm")})
            QVERIFY2(details.contains(field),qPrintable(details));
        QVERIFY(details.startsWith("128 × 64 · JPEG · sRGB · "+QLocale().formattedDataSize(QFileInfo(path).size(),2,QLocale::DataSizeSIFormat)+" · 8-bit"));
        for(const auto& hidden:{QString("Camera:"),QString("Lens:"),QString("Bit depth:")})
            QVERIFY2(!details.contains(hidden),qPrintable(details));
        QVERIFY(!details.contains(path));QVERIFY(!details.contains(" px"));
        const auto values=details.split(" · ");
        QVERIFY(!details.contains(" MP"));QVERIFY(!values.contains("128 px"));QVERIFY(!values.contains("2:1"));
        for(const auto& hidden:{QString("HDR"),QString("Gain map"),QString("RAW"),QString("Yes"),QString("No")})
            QVERIFY2(!values.contains(hidden),qPrintable(details));
        jxrc::Options hdr;hdr.mode=jxrc::Mode::process;hdr.target=jxrc::Target::avif_gainmap;
        const auto gain=root("list-description")+"/gain.avif";
        jxrc::convert(std::filesystem::u8path(path.toStdString()),std::filesystem::u8path(gain.toStdString()),hdr);
        catalog.addPaths({gain});QTRY_COMPARE(catalog.rowCount(),2);QTRY_VERIFY(inspected(catalog));
        const auto flags=catalog.index(1,0).data(Catalog::DetailsRole).toString().split(" · ");
        QVERIFY(flags.contains("HDR"));QVERIFY(flags.contains("Gain map"));QVERIFY(!flags.contains("RAW"));
        catalog.setStatus(path,"Failed","Example conversion failure");
        QVERIFY(index.data(Catalog::DetailsRole).toString().contains("Example conversion failure"));
        // A narrow list must wrap even an unbroken value and grow its row;
        // the grid keeps its original summary and fixed geometry.
        QStandardItemModel model(1,Catalog::ColumnCount);const auto item=model.index(0,0);
        model.setData(item,"photo");model.setData(item,"",Catalog::SummaryRole);
        model.setData(item,QString(80,'W'),Catalog::DetailsRole);
        FileListView view;auto* delegate=new ThumbnailDelegate(&view);view.setItemDelegate(delegate);
        view.setModel(&model);view.resize(260,600);view.setPresentation(false,64);view.show();
        QTest::qWait(30);
        const int narrow=view.visualRect(item).height();
        QVERIFY(narrow>80);
        view.resize(600,600);QTest::qWait(30);
        QVERIFY(view.visualRect(item).height()<narrow);
        view.setPresentation(true,100);QTest::qWait(30);
        QCOMPARE(view.visualRect(item).height(),delegate->thumbnailHeight()+94);
    }
    void detailsNameColumnStaysFrozen() {
        QStandardItemModel model(30,6);
        for(int row=0;row<30;++row)for(int column=0;column<6;++column)
            model.setData(model.index(row,column),QString("%1,%2").arg(row).arg(column));
        FileTableView table;table.verticalHeader()->hide();table.setModel(&model);
        table.setColumnWidth(0,150);table.resize(420,240);table.show();QTest::qWait(30);
        auto* frozen=table.findChild<QTableView*>("frozenNameColumn");QVERIFY(frozen);
        QCOMPARE(frozen->selectionModel(),table.selectionModel());
        const auto before=table.visualRect(model.index(0,0));
        table.horizontalScrollBar()->setValue(table.horizontalScrollBar()->maximum());QTest::qWait(30);
        QCOMPARE(table.visualRect(model.index(0,0)).left(),before.left());
        QCOMPARE(table.indexAt(QPoint(20,10)),model.index(0,0));
        QTest::mouseClick(frozen->viewport(),Qt::LeftButton,Qt::NoModifier,QPoint(20,10));
        QVERIFY(table.selectionModel()->isRowSelected(0,{}));
        table.verticalScrollBar()->setValue(80);QTest::qWait(30);
        QCOMPARE(frozen->verticalScrollBar()->value(),table.verticalScrollBar()->value());
        QCOMPARE(frozen->visualRect(model.index(5,0)).top(),table.visualRect(model.index(5,1)).top());
        table.setColumnWidth(0,180);QCOMPARE(frozen->width(),180);
    }
    void detailColumnsFollowAvailableMetadata() {
        appSettings().clear();MainWindow window;
        auto* table=window.findChild<FileTableView*>();QVERIFY(table);
        QVERIFY(!table->isColumnHidden(Catalog::Name));
        for(int column=1;column<Catalog::ColumnCount;++column)QVERIFY(table->isColumnHidden(column));
        auto* automatic=window.findChild<QCheckBox*>("autoThumbnailAspect");QVERIFY(automatic);
        automatic->setChecked(false);
        auto* sort=window.findChild<QComboBox*>("sortField");QVERIFY(sort);
        const int dimensions=sort->findData(Catalog::Dimensions);QVERIFY(dimensions>=0);
        // Keep background inspection enabled through the browser settings even
        // when the hidden window recalculates its presentation.
        sort->setCurrentIndex(dimensions);
        const auto directory=root("detail-columns");QDir().mkpath(directory);
        const auto plainPath=directory+"/plain.png";
        QImage raster(32,24,QImage::Format_RGB32);raster.fill(Qt::red);QVERIFY(raster.save(plainPath));
        // Match the catalog's canonical paths, including macOS /private/var.
        const auto plain=QFileInfo(plainPath).canonicalFilePath();QVERIFY(!plain.isEmpty());
        window.addPaths({plain});
        QTRY_COMPARE(window.catalog()->rowCount(),1);QTRY_VERIFY(inspected(*window.catalog()));
        QTRY_VERIFY(!table->isColumnHidden(Catalog::Dimensions));
        QTRY_VERIFY(!table->isColumnHidden(Catalog::Size));
        QVERIFY(table->isColumnHidden(Catalog::Camera));QVERIFY(table->isColumnHidden(Catalog::Iso));QVERIFY(table->isColumnHidden(Catalog::Error));
        const auto photo=makeImage(directory,"photo.jpg",64,48,400);QVERIFY(!photo.isEmpty());
        window.addPaths({photo});QTRY_COMPARE(window.catalog()->rowCount(),2);QTRY_VERIFY(inspected(*window.catalog()));
        QTRY_VERIFY(!table->isColumnHidden(Catalog::Camera));QTRY_VERIFY(!table->isColumnHidden(Catalog::Iso));
        window.catalog()->setStatus(plain,"Failed","Example failure");
        QCOMPARE(window.catalog()->record(0).error,QString("Example failure"));QTRY_VERIFY(!table->isColumnHidden(Catalog::Error));
        window.catalog()->setStatus(plain,"Ready");QTRY_VERIFY(table->isColumnHidden(Catalog::Error));
        window.catalog()->removePaths({photo});QTRY_VERIFY(table->isColumnHidden(Catalog::Camera));QTRY_VERIFY(table->isColumnHidden(Catalog::Iso));
        window.catalog()->clear();
        for(int column=1;column<Catalog::ColumnCount;++column)QTRY_VERIFY(table->isColumnHidden(column));
    }
    void gainMapReconstructionControls() {
        appSettings().clear();
        {
            MainWindow window;window.show();auto* group=window.findChild<QGroupBox*>("outputFormats");
            auto* exif=window.findChild<QCheckBox*>("keepExif");auto* transcode=window.findChild<QCheckBox*>("jpegTranscoding");auto* reconstruction=window.findChild<QComboBox*>("gainMapReconstruction");
            QVERIFY(group&&exif&&transcode&&reconstruction);QCOMPARE(exif->parentWidget(),group);QCOMPARE(transcode->parentWidget(),group);QCOMPARE(reconstruction->parentWidget(),group);
            QCOMPARE(reconstruction->count(),3);QCOMPARE(reconstruction->itemText(0),QString("Off"));QCOMPARE(reconstruction->itemText(1),QString("Auto"));QCOMPARE(reconstruction->itemText(2),QString("Full"));QCOMPARE(reconstruction->currentIndex(),1);
            QVERIFY(group->layout()->indexOf(exif)>group->layout()->indexOf(window.findChild<QListWidget*>("conversionTargets")));QVERIFY(group->layout()->indexOf(transcode)>group->layout()->indexOf(exif));
            auto* background=window.findChild<QComboBox*>("transparencyBackground");QVERIFY(background);QCOMPARE(background->parentWidget(),group);
            QCOMPARE(background->count(),4);QCOMPARE(background->itemText(0),QString("White"));QCOMPARE(background->itemText(1),QString("Black"));
            QCOMPARE(background->itemText(2),QString("White (remove alpha)"));QCOMPARE(background->itemText(3),QString("Black (remove alpha)"));
            background->setCurrentIndex(2);QCOMPARE(window.options().transparency_background,jxrc::TransparencyBackground::white_remove_alpha);
            reconstruction->setCurrentIndex(2);QCOMPARE(window.options().gain_map_reconstruction,jxrc::GainMapReconstruction::full_image);
            window.findChild<QComboBox*>("qualityPreset")->setCurrentIndex(0);QCOMPARE(reconstruction->currentIndex(),2);
        }
        {MainWindow restored;QCOMPARE(restored.findChild<QComboBox*>("gainMapReconstruction")->currentIndex(),2);QCOMPARE(restored.findChild<QComboBox*>("transparencyBackground")->currentIndex(),2);}
        appSettings().clear();
        const auto directory=root("reconstruction-input"),photo=makeImage(directory,"ordinary.jpg",32,24,100);
        jxrc::Options create;create.mode=jxrc::Mode::process;create.target=jxrc::Target::avif_gainmap;
        const auto gain=directory+"/gain.avif";jxrc::convert(std::filesystem::u8path(photo.toStdString()),std::filesystem::u8path(gain.toStdString()),create);QVERIFY(gainMapInput(gain));
        create.target=jxrc::Target::png_hdr;const auto ordinaryHdr=directory+"/nongain.png";jxrc::convert(std::filesystem::u8path(photo.toStdString()),std::filesystem::u8path(ordinaryHdr.toStdString()),create);
        MainWindow window;window.show();window.addPaths({photo,gain,ordinaryHdr});QTRY_COMPARE(window.catalog()->rowCount(),3);
        auto* targets=window.findChild<QListWidget*>("conversionTargets");for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==int(jxrc::Target::avif_pq)?Qt::Checked:Qt::Unchecked);
        auto* reconstruction=window.findChild<QComboBox*>("gainMapReconstruction");auto* accept=window.findChild<QCheckBox*>("acceptSdr");QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);int batches=0;
        for(int policy=0;policy<3;++policy)for(bool allow:{false,true}) {
            const auto output=root("reconstruction-output")+QString("-%1-%2").arg(policy).arg(allow?"allow":"hdr");
            reconstruction->setCurrentIndex(policy);accept->setChecked(allow);window.findChild<QLineEdit*>("outputDirectory")->setText(output);
            window.findChild<QPushButton*>("convertVisible")->click();++batches;QTRY_COMPARE(done.count(),batches);QCOMPARE(done.last()[1].toInt(),0);QCOMPARE(window.queue()->total(),allow?3:2);
            const auto gainOutput=output+(policy==2?"/gain_high_pq.avif":"/gain_high_sdr_tm.avif");QVERIFY(QFileInfo::exists(gainOutput));
            const auto gainInfo=jxrc::inspect(std::filesystem::u8path(gainOutput.toStdString()));QCOMPARE(gainInfo.gainmap,policy!=2);if(policy==2)QCOMPARE(gainInfo.transfer,std::string("PQ"));
            const auto nongainInfo=jxrc::inspect(std::filesystem::u8path((output+"/nongain_high_pq.avif").toStdString()));QCOMPARE(nongainInfo.transfer,std::string("PQ"));
            QCOMPARE(QFileInfo::exists(output+"/ordinary_high_sdr_tm.avif"),allow);
        }
    }
    void tonalSliderInputs() {
        appSettings().clear();
        MainWindow window;
        for(const auto* name:{"rawHighlightStops","rawShadows","rawMidtones","rawHighlights","sdrShadows","sdrMidtones","sdrHighlights"}) {
            auto* input=window.findChild<QDoubleSpinBox*>(name);
            auto* slider=window.findChild<QSlider*>(QString(name)+"Slider");
            QVERIFY(input&&slider);QCOMPARE(input->value(),0.);QCOMPARE(slider->value(),0);
            input->setValue(.35);QCOMPARE(slider->value(),35);
            slider->setValue(70);QCOMPARE(input->value(),.7);
        }
        const auto options=window.options();
        QCOMPARE(options.sdr_shadows,.7f);QCOMPARE(options.sdr_midtones,.7f);QCOMPARE(options.sdr_highlights,.7f);
    }
    void autoToneControlsAndReset() {
        appSettings().clear();MainWindow window;
        auto* automatic=window.findChild<QCheckBox*>("sdrAutoToneCurve");QVERIFY(automatic);QVERIFY(automatic->isChecked());
        auto* mapper=window.findChild<QComboBox*>("sdrToneMapper");QVERIFY(mapper);mapper->setCurrentIndex(mapper->findData(2));
        QVERIFY(mapper->isEnabled());
        QVERIFY(window.findChild<QSlider*>("sdrShoulder")->isEnabled());
        for(const auto* name:{"sdrShadows","sdrMidtones","sdrHighlights"}) {
            const bool enabled=QString(name)!="sdrMidtones";
            auto* input=window.findChild<QDoubleSpinBox*>(name);QCOMPARE(input->isEnabled(),enabled);
            QCOMPARE(window.findChild<QSlider*>(QString(name)+"Slider")->isEnabled(),enabled);
        }
        automatic->setChecked(false);QVERIFY(mapper->isEnabled());QCOMPARE(mapper->currentData().toInt(),2);
        window.findChild<QDoubleSpinBox*>("sdrShadows")->setValue(.5);
        window.findChild<QSlider*>("sdrShoulder")->setValue(40);
        auto* reset=window.findChild<QPushButton*>("resetSdrToneMapping");QVERIFY(reset);reset->click();
        const auto options=window.options();QVERIFY(options.sdr_auto_tone_curve);QCOMPARE(options.sdr_tone_mapper,jxrc::SdrToneMapper::skiv_custom);QVERIFY(options.sdr_tone_map&&options.sdr_auto_hdr_range);
        QVERIFY(window.findChild<QSlider*>("sdrShoulder")->isEnabled());
        QCOMPARE(options.sdr_shoulder,.50f);QCOMPARE(options.sdr_hdr_range_nits,2000);QCOMPARE(options.sdr_shadows,0.f);
        QCOMPARE(window.findChild<QSlider*>("sdrShadowsSlider")->value(),0);
        QCOMPARE(mapper->currentIndex(),1);
    }
    void skivToneMapControls() {
        appSettings().clear();MainWindow window;
        auto* mapper=window.findChild<QComboBox*>("sdrToneMapper");QCOMPARE(mapper->count(),7);QCOMPARE(mapper->currentText(),QString("SKIV (custom) · highlight details"));
        QVERIFY(window.options().sdr_tone_mapper==jxrc::SdrToneMapper::skiv_custom);QVERIFY(window.options().sdr_auto_tone_curve);
        auto* shoulder=window.findChild<QSlider*>("sdrShoulder");auto* range=window.findChild<QSpinBox*>("sdrHdrRangeInput");
        QCOMPARE(shoulder->value(),50);
        auto* autoRange=window.findChild<QCheckBox*>("sdrAutoHdrRange");QVERIFY(shoulder->isEnabled());QVERIFY(autoRange->isEnabled());
        autoRange->setChecked(false);QVERIFY(range->isEnabled());
        QVERIFY(!window.findChild<QCheckBox*>("sdrAutoToneCurve")->isEnabled());
        QVERIFY(!window.findChild<QComboBox*>("sdrColorMapping")->isEnabled());
        for(const auto* name:{"sdrShadows","sdrMidtones","sdrHighlights"})QVERIFY(!window.findChild<QDoubleSpinBox*>(name)->isEnabled());
        mapper->setCurrentIndex(0);QCOMPARE(window.options().sdr_tone_mapper,jxrc::SdrToneMapper::skiv);
        QVERIFY(!shoulder->isEnabled());QVERIFY(!range->isEnabled());QVERIFY(!autoRange->isEnabled());
        const int mpcvr=mapper->findText("MPCVR");QVERIFY(mpcvr>=0);QCOMPARE(mpcvr+1,mapper->findData(0));
        mapper->setCurrentIndex(mpcvr);QCOMPARE(window.options().sdr_tone_mapper,jxrc::SdrToneMapper::mpcvr);
        QVERIFY(mapper->isEnabled());QVERIFY(!shoulder->isEnabled());QVERIFY(!range->isEnabled());QVERIFY(!autoRange->isEnabled());
        QVERIFY(!window.findChild<QCheckBox*>("sdrAutoToneCurve")->isEnabled());
        QVERIFY(!window.findChild<QComboBox*>("sdrColorMapping")->isEnabled());
        for(const auto* name:{"sdrShadows","sdrMidtones","sdrHighlights"})QVERIFY(!window.findChild<QDoubleSpinBox*>(name)->isEnabled());
        mapper->setCurrentIndex(mapper->findData(5));QCOMPARE(window.options().sdr_tone_mapper,jxrc::SdrToneMapper::skiv_manual);
        QVERIFY(shoulder->isEnabled());QVERIFY(range->isEnabled());
        QVERIFY(window.findChild<QComboBox*>("sdrColorMapping")->isEnabled());
        QVERIFY(window.findChild<QCheckBox*>("sdrAutoToneCurve")->isEnabled());
        window.findChild<QCheckBox*>("sdrAutoToneCurve")->setChecked(true);
        for(const auto* name:{"sdrShadows","sdrMidtones","sdrHighlights"})
            QCOMPARE(window.findChild<QDoubleSpinBox*>(name)->isEnabled(),QString(name)!="sdrMidtones");
        window.findChild<QCheckBox*>("sdrAutoToneCurve")->setChecked(false);
        mapper->setCurrentIndex(mapper->findData(0));QVERIFY(shoulder->isEnabled());QVERIFY(range->isEnabled());QVERIFY(autoRange->isEnabled());
        QVERIFY(window.findChild<QComboBox*>("sdrColorMapping")->isEnabled());QVERIFY(window.findChild<QCheckBox*>("sdrAutoToneCurve")->isEnabled());
        mapper->setCurrentIndex(1);window.findChild<QCheckBox*>("sdrToneMap")->setChecked(false);QVERIFY(!mapper->isEnabled());
        window.findChild<QPushButton*>("resetSdrToneMapping")->click();QCOMPARE(mapper->currentIndex(),1);QVERIFY(shoulder->isEnabled());
    }
    void sdrToneMapControls() {
        appSettings().clear();
        {
            MainWindow window;window.show();
            auto* color=window.findChild<QComboBox*>("sdrColorMapping");
            QVERIFY(color);QCOMPARE(color->count(),4);QCOMPARE(color->currentIndex(),1);
            const int ictcp=int(jxrc::SdrColorMapping::ictcp);
            QCOMPARE(color->itemText(ictcp),QString("ICtCp"));
            QCOMPARE(window.findChild<QComboBox*>("videoSdrColorMapping")->itemText(ictcp),QString("ICtCp"));
            auto* autoCurve=window.findChild<QCheckBox*>("sdrAutoToneCurve");QVERIFY(autoCurve);QVERIFY(autoCurve->isChecked());autoCurve->setChecked(false);
            auto* mapper=window.findChild<QComboBox*>("sdrToneMapper");
            QVERIFY(mapper);mapper->setCurrentIndex(mapper->findData(1));
            auto* enabled=window.findChild<QCheckBox*>("sdrToneMap");
            auto* shoulder=window.findChild<QSlider*>("sdrShoulder");
            auto* range=window.findChild<QSlider*>("sdrHdrRangeNits");
            auto* rangeInput=window.findChild<QSpinBox*>("sdrHdrRangeInput");
            auto* automatic=window.findChild<QCheckBox*>("sdrAutoHdrRange");
            QVERIFY(enabled&&shoulder&&range&&rangeInput&&automatic);
            automatic->setChecked(false);shoulder->setValue(75);rangeInput->setValue(1500);
            QCOMPARE(range->value(),1500);
            shoulder->setValue(76);range->setValue(1600);QCOMPARE(rangeInput->value(),1600);
            shoulder->setValue(75);rangeInput->setValue(1500);automatic->setChecked(true);
            const auto options=window.options();QVERIFY(options.sdr_tone_map&&options.sdr_auto_hdr_range);
            QVERIFY(!options.sdr_auto_tone_curve);
            QVERIFY(options.sdr_color_mapping==jxrc::SdrColorMapping::luminance);
            QVERIFY(options.sdr_tone_mapper==jxrc::SdrToneMapper::extended_reinhard);
            QCOMPARE(options.sdr_shoulder,.75f);QCOMPARE(options.sdr_hdr_range_nits,1500);
            QVERIFY(!range->isEnabled());QVERIFY(!rangeInput->isEnabled());
            color->setCurrentIndex(ictcp);
            QVERIFY(window.options().sdr_color_mapping==jxrc::SdrColorMapping::ictcp);
        }
        {MainWindow restored;QVERIFY(!restored.findChild<QCheckBox*>("sdrAutoToneCurve")->isChecked());QCOMPARE(restored.findChild<QComboBox*>("sdrColorMapping")->currentText(),QString("ICtCp"));QCOMPARE(restored.findChild<QComboBox*>("sdrToneMapper")->currentData().toInt(),1);QVERIFY(restored.findChild<QCheckBox*>("sdrToneMap")->isChecked());QCOMPARE(restored.findChild<QSlider*>("sdrShoulder")->value(),75);QCOMPARE(restored.findChild<QSlider*>("sdrHdrRangeNits")->value(),1500);QCOMPARE(restored.findChild<QSpinBox*>("sdrHdrRangeInput")->value(),1500);}
        appSettings().clear();
    }
    void pngThumbnailFallback() {
        const auto path=root("preview-only.png");QImage image(96,48,QImage::Format_RGBA8888);image.fill(QColor(180,95,45));QVERIFY(image.save(path,"PNG"));
        QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));auto bytes=file.readAll();file.close();
        auto put32=[](QByteArray& out,quint32 value){for(int shift=24;shift>=0;shift-=8)out.append(char(value>>shift));};
        auto chunk=[&](const char* type,const QByteArray& payload){
            QByteArray out;put32(out,quint32(payload.size()));out.append(type,4);out+=payload;
            quint32 crc=~0u;for(int i=4;i<out.size();++i){crc^=quint8(out[i]);for(int bit=0;bit<8;++bit)crc=(crc>>1)^(0xedb88320u&quint32(-int(crc&1)));}put32(out,~crc);return out;
        };
        // Unsupported CICP exercises the Qt fallback. A valid one-frame APNG
        // should instead produce its thumbnail through the native path.
        const auto fallbackBytes=bytes.left(33)+chunk("cICP",QByteArray::fromHex("02020001"))+bytes.mid(33);
        QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));
        QCOMPARE(file.write(fallbackBytes),qint64(fallbackBytes.size()));file.close();
        const auto nativePath=std::filesystem::u8path(path.toUtf8().constData());
        QVERIFY_EXCEPTION_THROWN(jxrc::preview(nativePath,32),std::runtime_error);
        QCOMPARE(readThumbnail(path,32).size(),QSize(32,16));
        QByteArray actl;put32(actl,1);put32(actl,0);
        QByteArray fctl;put32(fctl,0);put32(fctl,96);put32(fctl,48);put32(fctl,0);put32(fctl,0);fctl.append(QByteArray::fromHex("0001000a0000"));
        bytes.insert(33,chunk("acTL",actl)+chunk("fcTL",fctl));
        QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));QCOMPARE(file.write(bytes),qint64(bytes.size()));file.close();
        QVERIFY(jxrc::inspect(nativePath).animated);
        QCOMPARE(jxrc::preview(nativePath,32).width,32u);
        Record metadata;const auto thumb=readThumbnail(path,32,{},&metadata);
        QCOMPARE(thumb.size(),QSize(32,16));QCOMPARE(thumb.format(),QImage::Format_RGBA8888);
        QCOMPARE(metadata.width,96);QCOMPARE(metadata.height,48);QVERIFY(!metadata.raw);
        QCOMPARE(thumb.pixelColor(16,8),QColor(180,95,45));
    }
    void catalogImportAndFilters() {
        const QString directory=root("catalog");const auto a=makeImage(directory,"a.jpg",160,80,80),b=makeImage(directory,"b.jpg",240,120,800,"2026:01:02 12:00:00");
        const auto c=makeImage(directory+"/nested","c.JPG",100,50,200);QVERIFY(!a.isEmpty()&&!b.isEmpty()&&!c.isEmpty());
        QFile nonImage(directory+"/notes.txt");QVERIFY(nonImage.open(QIODevice::WriteOnly));nonImage.write("not an image");nonImage.close();
        Catalog model;QAbstractItemModelTester tester(&model,QAbstractItemModelTester::FailureReportingMode::QtTest);model.addPaths({directory},false);
        QTRY_COMPARE(model.rowCount(),2);QTRY_VERIFY(inspected(model));model.addPaths({directory,a},true);QTRY_COMPARE(model.rowCount(),3);QTRY_VERIFY(!model.scanning()&&inspected(model));
        CatalogFilter proxy;proxy.setSourceModel(&model);proxy.sort(Catalog::Iso,Qt::AscendingOrder);QCOMPARE(proxy.index(0,Catalog::Iso).data().toString(),QString("80"));
        proxy.sort(Catalog::Iso,Qt::DescendingOrder);QCOMPARE(proxy.index(0,Catalog::Iso).data().toString(),QString("800"));
        Filter f;f.minMaxEdge=200;proxy.setFilter(f);QCOMPARE(proxy.rowCount(),1);QCOMPARE(proxy.index(0,0).data(Catalog::PathRole).toString(),b);
        f={};f.minWidth=150;f.minHeight=70;proxy.setFilter(f);QCOMPARE(proxy.rowCount(),2);
        f={};f.from=QDate(2026,1,1);f.to=QDate(2026,12,31);proxy.setFilter(f);QCOMPARE(proxy.rowCount(),1);
        f={};f.text="Exif.Photo.LensModel Prime 50";proxy.setFilter(f);QCOMPARE(proxy.rowCount(),3);
        f={};f.format="AVIF";proxy.setFilter(f);QCOMPARE(proxy.rowCount(),0);
        f={};f.range="SDR";proxy.setFilter(f);QCOMPARE(proxy.rowCount(),3);
        f={};f.minMegapixels=0.02;proxy.setFilter(f);QCOMPARE(proxy.rowCount(),1);
        f={};f.minMaxEdge=160;f.minMegapixels=0.02;proxy.setFilter(f);QCOMPARE(proxy.rowCount(),1);
        f.minMaxEdge=250;proxy.setFilter(f);QCOMPARE(proxy.rowCount(),0);
        f={};f.literalText=true;f.text="Prime 50";proxy.setFilter(f);QCOMPARE(proxy.rowCount(),3);
        f.text="50 Prime";proxy.setFilter(f);QCOMPARE(proxy.rowCount(),0);
        f.literalText=false;proxy.setFilter(f);QCOMPARE(proxy.rowCount(),3);
        // Today must prefer capture date over the newly created file's mtime.
        const auto todayFile=makeImage(directory,"today.jpg",80,160,100,QDate::currentDate().toString("yyyy:MM:dd")+" 12:00:00");
        model.addPaths({todayFile});QTRY_COMPARE(model.rowCount(),4);QTRY_VERIFY(!model.scanning()&&inspected(model));
        f={};f.today=true;f.minMaxEdge=150;proxy.setFilter(f);QCOMPARE(proxy.rowCount(),1);
        QCOMPARE(proxy.index(0,0).data(Catalog::PathRole).toString(),todayFile);
        model.removePaths({todayFile});
        f={};proxy.setFilter(f);model.beginThumbnailFrame([](const QModelIndex& i){return i.row()==0;});auto decoration=model.data(model.index(0,0),Catalog::ThumbnailRole);Q_UNUSED(decoration);model.endThumbnailFrame();
        QTRY_VERIFY(!qvariant_cast<QIcon>(model.data(model.index(0,0),Qt::DecorationRole)).isNull());
        model.removePaths({b});QCOMPARE(model.rowCount(),2);QCOMPARE(proxy.rowCount(),2);
    }
    void thumbnailWindowAndCancellation() {
        const auto directory=root("thumbnail-window");
        for(int i=0;i<40;++i)QVERIFY(!makeImage(directory,QString("%1.jpg").arg(i,2,10,QChar('0')),32,16,100).isEmpty());
        Catalog model;model.addPaths({directory});QTRY_COMPARE(model.rowCount(),40);QTRY_VERIFY(!model.scanning()&&inspected(model));
        // Even a layout probing the entire library must not schedule work.
        for(int i=0;i<40;++i)model.index(i,0).data(Qt::DecorationRole);
        QCOMPARE(model.thumbnailJobCount(),0);
        model.beginThumbnailFrame([](const QModelIndex& i){return i.row()<20;});
        for(int i=0;i<40;++i)model.index(i,0).data(Catalog::ThumbnailRole);
        model.endThumbnailFrame();QCOMPARE(model.thumbnailJobCount(),6);
        for(int i=6;i<40;++i)QVERIFY(!model.record(i).thumbnailPending);
        // Scroll before processing completions: all old pending jobs are
        // cancelled, and the rolling window replenishes only the new viewport.
        model.beginThumbnailFrame([](const QModelIndex& i){return i.row()>=30;});
        for(int i=30;i<40;++i)model.index(i,0).data(Catalog::ThumbnailRole);
        model.endThumbnailFrame();QCOMPARE(model.thumbnailJobCount(),6);
        auto ready=[&]{
            if(model.thumbnailJobCount()>6)return false;
            for(int i=30;i<40;++i)if(qvariant_cast<QIcon>(model.index(i,0).data(Qt::DecorationRole)).isNull())return false;
            return true;
        };
        QTRY_VERIFY(ready());QTRY_COMPARE(model.thumbnailJobCount(),0);
        for(int i=0;i<30;++i){QVERIFY(!model.record(i).thumbnailPending);QVERIFY(qvariant_cast<QIcon>(model.index(i,0).data(Qt::DecorationRole)).isNull());}
    }
    void thumbnailCacheBudgetAndSize() {
        const auto directory=root("thumbnail-cache");
        for(int i=0;i<40;++i)QVERIFY(!makeImage(directory,QString("%1.jpg").arg(i),384,192,100).isEmpty());
        Catalog model(nullptr,64);model.addPaths({directory});QTRY_COMPARE(model.rowCount(),40);QTRY_VERIFY(!model.scanning()&&inspected(model));
        model.beginThumbnailFrame([](const QModelIndex&){return true;});
        for(int i=0;i<40;++i)model.index(i,0).data(Catalog::ThumbnailRole);
        model.endThumbnailFrame();
        auto ready=[&]{for(int i=0;i<40;++i)if(qvariant_cast<QIcon>(model.index(i,0).data(Qt::DecorationRole)).isNull())return false;return true;};
        // Forty full thumbnails cannot fit this cache. They must be reduced
        // so every visible cell finishes, rather than evicting in a decode loop.
        QTRY_VERIFY(ready());QTRY_COMPARE(model.thumbnailJobCount(),0);QVERIFY(model.thumbnailCacheCost()<=64);
        model.beginThumbnailFrame([](const QModelIndex&){return true;});
        for(int i=0;i<40;++i)model.index(i,0).data(Catalog::ThumbnailRole);
        model.endThumbnailFrame();QCOMPARE(model.thumbnailJobCount(),0);

        const auto jpeg=makeImage(directory,"large.jpg",1536,1024,100);
        QCOMPARE(readThumbnail(jpeg,1024).size(),QSize(768,512));
        QImage raster(1024,1536,QImage::Format_RGB32);raster.fill(QColor(60,110,180));
        for(const auto& extension:{"png","bmp","tif"}) {
            const auto path=directory+"/large."+extension;
            if(!raster.save(path))continue; // Qt plugin availability varies by platform.
            QCOMPARE(readThumbnail(path,1024).size(),QSize(512,768));
        }
    }
    void lazyMetadataAndClearCancellation() {
        const auto directory=root("lazy-io");
        QStringList files;
        for(int i=0;i<40;++i)files<<makeImage(directory,QString("%1.jpg").arg(i,2,10,QChar('0')),96,48,100);
        Catalog model;model.setBackgroundMetadata(false);model.addPaths({directory});
        QTRY_COMPARE(model.rowCount(),40);QTRY_VERIFY(!model.scanning());
        model.beginThumbnailFrame([](const QModelIndex& i){return i.row()<3;});
        for(int i=0;i<3;++i)model.index(i,0).data(Catalog::ThumbnailRole);
        model.endThumbnailFrame();
        QTRY_VERIFY(model.record(0).inspected&&model.record(1).inspected&&model.record(2).inspected);
        QTRY_COMPARE(model.metadataJobCount(),0);
        for(int i=3;i<40;++i)QVERIFY(!model.record(i).inspected);
        model.beginThumbnailFrame([](const QModelIndex& i){return i.row()>=20&&i.row()<26;});
        for(int i=20;i<26;++i)model.index(i,0).data(Catalog::ThumbnailRole);
        model.endThumbnailFrame();QVERIFY(model.thumbnailJobCount()<=6);
        auto visibleReady=[&]{for(int i=20;i<26;++i)if(!model.record(i).inspected||qvariant_cast<QIcon>(model.index(i,0).data(Qt::DecorationRole)).isNull())return false;return true;};
        QTRY_VERIFY(visibleReady());QTRY_COMPARE(model.metadataJobCount(),0);
        for(int i=3;i<20;++i)QVERIFY(!model.record(i).inspected);
        model.beginThumbnailFrame([](const QModelIndex& i){return i.row()>=30;});
        for(int i=30;i<40;++i)model.index(i,0).data(Catalog::ThumbnailRole);
        model.endThumbnailFrame();model.clear();
        QCOMPARE(model.rowCount(),0);QTRY_COMPARE(model.thumbnailJobCount(),0);QTRY_COMPARE(model.metadataJobCount(),0);
        // Stale enumeration batches must never repopulate a cleared library.
        model.addPaths({directory});model.clear();
        model.addPaths({files.first()});QTRY_COMPARE(model.rowCount(),1);
        model.beginThumbnailFrame([](const QModelIndex&){return true;});model.index(0,0).data(Catalog::ThumbnailRole);model.endThumbnailFrame();
        QTRY_VERIFY(inspected(model)&&!model.scanning());
        QTest::qWait(30);QCOMPARE(model.rowCount(),1);
    }
    void thumbnailAndMetadataShareSource() {
        const auto path=makeImage(root("shared-source"),"photo.jpg",128,64,400);
        QVERIFY(QFileInfo(path).size()<256*1024);
        int checks=0;bool removed=false;Record metadata;
        // Make the path unavailable immediately after the single source read
        // closes. EXIF and native inspection must both finish from its buffer.
        const auto image=readThumbnail(path,48,[&]{if(++checks==3)removed=QFile::remove(path);return false;},&metadata);
        QVERIFY(removed);QVERIFY(!QFileInfo::exists(path));QCOMPARE(image.size(),QSize(48,24));
        QVERIFY(metadata.inspected);QCOMPARE(metadata.width,128);QCOMPARE(metadata.height,64);QCOMPARE(metadata.bits,8);
        QCOMPARE(metadata.iso,400);QCOMPARE(metadata.format,QString("JPEG"));QCOMPARE(metadata.camera,QString("Test Camera Body"));

        QImage raster(1024,512,QImage::Format_RGBA64);raster.fill(QColor(50,100,150));
        const auto png=root("shared-source")+"/sixteen.png";QVERIFY(raster.save(png));
        const auto thumbnail=readThumbnail(png,128,{},&metadata);
        QCOMPARE(thumbnail.size(),QSize(128,64));QCOMPARE(metadata.width,1024);QCOMPARE(metadata.height,512);QCOMPARE(metadata.bits,16);
    }
    void boundedReadsAndParallelDecoding() {
        const auto path=makeImage(root("parallel-thumbs"),"photo.jpg",128,64,100);
        QSemaphore sourceReadSlots(2),readEntered,readRelease,decodeEntered,decodeRelease;
        auto run=[&] {
            int checks=0;
            return readThumbnail(path,48,[&] {
                ++checks;
                if(checks==2){readEntered.release();readRelease.acquire();}
                // preview_bytes begins after closing the file and releasing
                // its read slot. All six decoders must reach this together.
                if(checks==4){decodeEntered.release();decodeRelease.acquire();}
                return false;
            },nullptr,&sourceReadSlots);
        };
        std::vector<std::future<QImage>> jobs;
        for(int i=0;i<6;++i)jobs.push_back(std::async(std::launch::async,run));
        const bool parallelReads=readEntered.tryAcquire(2,3000);
        const bool exceededReadLimit=readEntered.tryAcquire(1,50);
        readRelease.release(6);
        const bool parallelDecoding=decodeEntered.tryAcquire(6,3000);
        decodeRelease.release(6);
        QList<QImage> images;for(auto& job:jobs)images.append(job.get());
        QVERIFY(parallelReads);QVERIFY(!exceededReadLimit);QVERIFY(parallelDecoding);
        for(const auto& image:images)QCOMPARE(image.size(),QSize(48,24));

        // Cancellation while waiting for a read slot must prevent file opens.
        sourceReadSlots.acquire(2);std::atomic_bool cancel{false};QSemaphore started;
        auto waiting=std::async(std::launch::async,[&] {
            started.release();
            try{readThumbnail(root("missing.jpg"),48,[&]{return cancel.load();},nullptr,&sourceReadSlots);}
            catch(const std::exception& e){return QString::fromUtf8(e.what());}
            return QString{};
        });
        const bool launched=started.tryAcquire(1,3000);cancel.store(true);sourceReadSlots.release(2);
        const auto error=waiting.get();QVERIFY(launched);QVERIFY(error.contains("cancelled"));
    }
    void cancellableImageReads() {
        const auto path=root("cancel-read.bin");QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));QVERIFY(file.resize(8*1024*1024));file.close();
        const auto input=std::filesystem::u8path(path.toStdString());
        int checks=0;bool cancelled=false;
        try{jxrc::preview(input,384,[&]{return ++checks>=4;});}catch(const std::exception& e){cancelled=QString::fromUtf8(e.what()).contains("cancelled");}
        QVERIFY(cancelled);QCOMPARE(checks,4);
        checks=0;cancelled=false;
        try{jxrc::inspect(input,[&]{return ++checks>=4;});}catch(const std::exception& e){cancelled=QString::fromUtf8(e.what()).contains("cancelled");}
        QVERIFY(cancelled);QCOMPARE(checks,4);
    }
    void scrollingAndCellShape() {
        QStandardItemModel model(200,1);FileListView list;ThumbnailDelegate delegate;
        list.setItemDelegate(&delegate);list.setModel(&model);list.resize(640,300);list.setPresentation(true,200);list.show();
        QVERIFY(QTest::qWaitForWindowExposed(&list));
        // LocalViewer's adaptive rule includes the fixed gaps when choosing
        // columns: two 200 dp cells fit here, then stretch to fill the row.
        QTRY_COMPARE(list.visualRect(model.index(1,0)).top(),list.visualRect(model.index(0,0)).top());
        QTRY_VERIFY(list.visualRect(model.index(2,0)).top()>list.visualRect(model.index(0,0)).top());
        const int unused=list.viewport()->width()-list.visualRect(model.index(1,0)).right()-1;
        QVERIFY(unused>=1&&unused<=2);
        const int squareHeight=list.gridSize().height();list.setPresentation(true,200,16.0/9);
        QVERIFY(list.gridSize().height()<squareHeight);QCOMPARE(delegate.aspect,16.0/9);
        list.setPresentation(false,100);auto* bar=list.verticalScrollBar();QTRY_VERIFY(bar->maximum()>200);bar->setSingleStep(40);bar->setValue(0);
        auto wheel=[&]{const QPointF point(50,50);QWheelEvent event(point,list.viewport()->mapToGlobal(point.toPoint()),QPoint(),QPoint(0,-120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);QApplication::sendEvent(list.viewport(),&event);};
        wheel();QCOMPARE(bar->value(),qRound(QApplication::wheelScrollLines()*40/2.0));
        const int target=bar->value()*2;list.setSmoothScrolling(true);wheel();QVERIFY(bar->value()<target);QTRY_COMPARE(bar->value(),target);
    }
    void nativeHdrMetadata() {
        const auto file=makeImage(root("hdr"),"sdr.jpg",96,48,100);
        jxrc::Options o;o.mode=jxrc::Mode::process;o.target=jxrc::Target::jxl;o.quality.preset=jxrc::Preset::lossless;
        const QString sdr=root("hdr")+"/sdr.jxl",hdr=root("hdr")+"/hdr.jxl";
        jxrc::convert(file.toStdString(),sdr.toStdString(),o);o.target=jxrc::Target::jxl_linear;jxrc::convert(file.toStdString(),hdr.toStdString(),o);
        const auto a=readMetadata(sdr),b=readMetadata(hdr);QVERIFY(!a.hdr);QVERIFY(b.hdr);QCOMPARE(b.transfer,QString("Linear"));
        auto preview=readThumbnail(hdr,24);QVERIFY(!preview.isNull());QCOMPARE(preview.size(),QSize(24,12));
    }
    void viewsSelectionAndDrop() {
        const QString directory=root("views");makeImage(directory,"one.jpg",160,80,100);makeImage(directory,"two.jpg",160,80,200);makeImage(directory,"three.jpg",160,80,300);
        MainWindow window;window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));window.addPaths({directory});QTRY_COMPARE(window.catalog()->rowCount(),3);
        auto* list=window.findChild<FileListView*>("fileList");auto* modes=window.findChild<QButtonGroup*>("viewMode");auto* slider=window.findChild<QSlider*>("thumbnailSize");QVERIFY(list&&modes&&slider);QCOMPARE(slider->value(),200);
        QVERIFY(window.findChild<QCheckBox*>("smoothScrolling"));QVERIFY(window.findChild<QToolButton*>("thumbnailAspect"));
        QTest::qWait(120);window.grab().save(QDir::tempPath()+"/jxrc-desktop-test.png");
        modes->button(0)->click();slider->setValue(100);QTRY_VERIFY(list->visualRect(window.filterModel()->index(2,0)).isValid());
        QTest::mouseClick(list->viewport(),Qt::LeftButton,Qt::NoModifier,list->visualRect(window.filterModel()->index(0,0)).center());
        QTest::mouseClick(list->viewport(),Qt::LeftButton,Qt::ControlModifier,list->visualRect(window.filterModel()->index(2,0)).center());
        QCOMPARE(list->selectionModel()->selectedRows(0).size(),2);
        modes->button(2)->click();auto* table=window.findChild<FileTableView*>("fileDetails");QCOMPARE(table->selectionModel()->selectedRows(0).size(),2);
        slider->setValue(200);QCOMPARE(table->verticalHeader()->defaultSectionSize(),108);
        modes->button(1)->click();QCOMPARE(list->viewMode(),QListView::ListMode);QCOMPARE(list->selectionModel()->selectedRows(0).size(),2);
        modes->button(0)->click();slider->setValue(100);list->selectionModel()->clearSelection();QTest::qWait(30);
        const QPoint start(list->viewport()->width()-15,list->viewport()->height()-15),end(3,3);
        QTest::mousePress(list->viewport(),Qt::LeftButton,Qt::NoModifier,start);QTest::mouseMove(list->viewport(),end,50);QTest::mouseRelease(list->viewport(),Qt::LeftButton,Qt::NoModifier,end);
        QTRY_COMPARE(list->selectionModel()->selectedRows(0).size(),3);
        const QString dropped=makeImage(root("dropped"),"drop.jpg",100,60,400);QMimeData mime;mime.setUrls({QUrl::fromLocalFile(dropped)});
        QDragEnterEvent enter(QPoint(20,20),Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(list->viewport(),&enter);QVERIFY(enter.isAccepted());
        QDropEvent drop(QPointF(20,20),Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(list->viewport(),&drop);QVERIFY(drop.isAccepted());QTRY_COMPARE(window.catalog()->rowCount(),4);
        // Keep a screenshot artifact for visual inspection without requiring a display server.
        window.grab().save(QDir::tempPath()+"/jxrc-desktop-test.png");
    }
    void libraryAspectAndSearchReset() {
        appSettings().clear();
        const auto directory=root("wide-library");
        QStringList files;
        for(const auto& name:{"alpha.jpg","beta.jpg","gamma.jpg"})files<<makeImage(directory,name,160,90,100);
        MainWindow window;window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* aspect=window.findChild<QToolButton*>("thumbnailAspect");QVERIFY(aspect);aspect->menu()->actions()[2]->trigger();QCOMPARE(aspect->text(),QString("1:1"));
        window.addPaths(files);QTRY_COMPARE(window.catalog()->rowCount(),3);QTRY_VERIFY(inspected(*window.catalog()));
        QTRY_COMPARE(aspect->text(),QString("16:9"));
        window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);aspect->menu()->actions()[2]->trigger();window.catalog()->setStatus(files.first(),"Ready");QCOMPARE(aspect->text(),QString("1:1"));

        auto* search=window.findChild<QLineEdit*>("search");auto* instant=window.findChild<QLineEdit*>("instantFilter");QVERIFY(search&&instant);
        search->setText("alpha");QTest::keyClick(search,Qt::Key_Return);QCOMPARE(window.filterModel()->rowCount(),1);
        instant->setText("beta");QCOMPARE(window.filterModel()->rowCount(),0);
        auto* clearSearch=search->findChild<QAbstractButton*>();QVERIFY(clearSearch);QTest::mouseClick(clearSearch,Qt::LeftButton);
        QVERIFY(search->text().isEmpty());QCOMPARE(window.filterModel()->rowCount(),1);
        QVERIFY(window.filterModel()->index(0,0).data().toString().contains("beta"));
        instant->clear();QCOMPARE(window.filterModel()->rowCount(),3);

        // Auto off also prevents extension-based changes on subsequent imports.
        const auto alias=directory+"/added.JXR";QVERIFY(QFile::copy(files.first(),alias));window.addPaths({alias});QCOMPARE(aspect->text(),QString("1:1"));
        window.findChild<QCheckBox*>("metadataFilters")->setChecked(true);QTest::qWait(30);
        for(const auto& name:{"minImageEdge","minMegapixels"}) {
            auto* input=window.findChild<QAbstractSpinBox*>(name);QVERIFY(input);
            auto* editor=input->findChild<QLineEdit*>();QVERIFY(editor);
            QVERIFY2(editor->width()>=editor->fontMetrics().horizontalAdvance(editor->text()),name);
        }
        window.grab().save(QDir::tempPath()+"/jxrc-filter-inputs-test.png");
        window.findChild<QCheckBox*>("metadataFilters")->setChecked(false);
    }
    void sharedAndIndependentTabFilters() {
        appSettings().clear();MainWindow window;
        const auto a=makeImage(root("tab-filters"),"apple.jpg",16,12,80);
        const auto b=makeImage(root("tab-filters"),"berry.jpg",16,12,100);
        window.addPaths({a,b});QTRY_COMPARE(window.catalog()->rowCount(),2);
        auto* view=window.findChild<FileListView*>();
        view->selectionModel()->select(QItemSelection(window.filterModel()->index(0,0),window.filterModel()->index(1,0)),QItemSelectionModel::Select|QItemSelectionModel::Rows);
        window.catalog()->setStatus(a,"Done");window.catalog()->setStatus(b,"Failed");
        auto* instant=window.findChild<QLineEdit*>("instantFilter");
        auto* filters=window.findChild<QCheckBox*>("metadataFilters");
        instant->setText("app");filters->setChecked(true);QCOMPARE(window.filterModel()->rowCount(),1);
        window.findChild<QPushButton*>("statusSelected")->click();
        QVERIFY(instant->text().isEmpty());QVERIFY(!filters->isChecked());QCOMPARE(window.filterModel()->rowCount(),2);
        instant->setText("berry");
        window.findChild<QPushButton*>("statusRemember")->click();QVERIFY(instant->text().isEmpty());
        instant->setText("remember-only");
        window.findChild<QPushButton*>("statusAll")->click();QCOMPARE(instant->text(),QString("app"));QVERIFY(filters->isChecked());
        window.findChild<QPushButton*>("statusFinished")->click();QCOMPARE(instant->text(),QString("app"));QCOMPARE(window.filterModel()->rowCount(),0);
        window.findChild<QPushButton*>("statusFailed")->click();QCOMPARE(instant->text(),QString("app"));QCOMPARE(window.filterModel()->rowCount(),0);
        instant->setText("ber");window.findChild<QPushButton*>("statusAll")->click();QCOMPARE(instant->text(),QString("ber"));
        window.findChild<QPushButton*>("statusSelected")->click();QCOMPARE(instant->text(),QString("berry"));QVERIFY(!filters->isChecked());
        window.findChild<QPushButton*>("statusRemember")->click();QCOMPARE(instant->text(),QString("remember-only"));
    }
    void basicSortFieldsFirst() {
        appSettings().clear();
        appSettings().setValue("controls/sortField",int(Catalog::Modified));
        {
            MainWindow window;auto* sort=window.findChild<QComboBox*>("sortField");
            QCOMPARE(sort->count(),int(Catalog::ColumnCount));
            QCOMPARE(sort->itemData(0).toInt(),int(Catalog::Name));QCOMPARE(sort->itemData(1).toInt(),int(Catalog::Modified));
            QCOMPARE(sort->itemData(2).toInt(),int(Catalog::Created));QCOMPARE(sort->itemData(3).toInt(),int(Catalog::Size));
            QVERIFY(sort->findData(Catalog::Path)<sort->findData(Catalog::Camera));
            QVERIFY(sort->findData(Catalog::Format)<sort->findData(Catalog::ExifDate));
            QCOMPARE(sort->currentData().toInt(),int(Catalog::Modified));
            window.findChild<FileTableView*>()->sortByColumn(Catalog::Created,Qt::DescendingOrder);
            QCOMPARE(sort->currentData().toInt(),int(Catalog::Created));
        }
        QCOMPARE(appSettings().value("controls/sortField").toInt(),int(Catalog::Created));
        MainWindow restored;QCOMPARE(restored.findChild<QComboBox*>("sortField")->currentData().toInt(),int(Catalog::Created));
    }
    void instantFilenameFilterWithMetadataFilters() {
        appSettings().clear();MainWindow window;window.show();
        window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);
        const auto directory=root("shared08-folder");
        QStringList files;for(const auto* name:{"photo08_a.jpg","photo08b.jpg","photo09.jpg"})files.append(makeImage(directory,name,32,24,108));
        window.addPaths(files);QTRY_COMPARE(window.catalog()->rowCount(),3);
        auto* instant=window.findChild<QLineEdit*>("instantFilter");auto* filters=window.findChild<QCheckBox*>("metadataFilters");
        auto* searchRow=window.findChild<QWidget*>("searchRow");
        auto* metadataPanel=window.findChild<QScrollArea*>("metadataFilterScroll");
        QVERIFY(searchRow&&metadataPanel);
        const auto placeholder=instant->placeholderText();
        for(bool enabled:{false,true}) {
            filters->setChecked(enabled);QVERIFY(instant->isVisible());QCOMPARE(instant->placeholderText(),placeholder);
            QCOMPARE(searchRow->isVisible(),enabled);QCOMPARE(metadataPanel->isVisible(),enabled);
            instant->clear();QTest::keyClicks(instant,"08");QCOMPARE(window.filterModel()->rowCount(),2);
            QTest::keyClicks(instant,"_");QCOMPARE(window.filterModel()->rowCount(),1);
            QTest::keyClick(instant,Qt::Key_Backspace);QCOMPARE(window.filterModel()->rowCount(),2);
            instant->setText("PHOTO08");QCOMPARE(window.filterModel()->rowCount(),2);
            instant->setText(" !PHOTO08 ");QCOMPARE(window.filterModel()->rowCount(),1);
            QCOMPARE(window.filterModel()->index(0,0).data(Catalog::PathRole).toString(),files[2]);
            instant->setText("!08");QCOMPARE(window.filterModel()->rowCount(),1);
            instant->setText("!");QCOMPARE(window.filterModel()->rowCount(),3);
            instant->setText("08 && !b.jpg");QCOMPARE(window.filterModel()->rowCount(),1);
            QCOMPARE(window.filterModel()->index(0,0).data(Catalog::PathRole).toString(),files[0]);
            instant->setText("08b || PHOTO09 && .jpg");QCOMPARE(window.filterModel()->rowCount(),2);
            instant->setText("08b || 09 && missing");QCOMPARE(window.filterModel()->rowCount(),1);
            QCOMPARE(window.filterModel()->index(0,0).data(Catalog::PathRole).toString(),files[1]);
            instant->setText("08b || ");QCOMPARE(window.filterModel()->rowCount(),1);
            instant->setText("PHOTO08");
        }
        auto* search=window.findChild<QLineEdit*>("search");search->setText("name:\"photo08b.jpg\"");QTest::keyClick(search,Qt::Key_Return);
        QCOMPARE(window.filterModel()->rowCount(),1);QCOMPARE(window.filterModel()->index(0,0).data(Catalog::PathRole).toString(),files[1]);
        window.findChild<QPushButton*>("statusRemember")->click();
        QVERIFY(!searchRow->isVisible());QVERIFY(instant->isVisible());
        window.findChild<QPushButton*>("statusAll")->click();
        QVERIFY(searchRow->isVisible());QVERIFY(instant->isVisible());
        filters->setChecked(false);QCOMPARE(window.filterModel()->rowCount(),1);
        instant->clear();QCOMPARE(window.filterModel()->rowCount(),1);
    }
    void instantMediaTypeFilter() {
        appSettings().clear();MainWindow window;
        window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);
        const auto dir=root("instant-media-type");
        const auto still=makeImage(dir,"scene-still (1).png",16,16,75);
        const auto photo=makeImage(dir,"scene-photo.jpg",16,16,90);
        const auto second=makeImage(dir,"second.png",16,16,110);
        const auto animated=dir+"/scene-animated.png";
        AnimationOutput animation;
        animation.format=jxrc::AnimationFormat::png;animation.inputs={still,second};
        QVERIFY(!convertAnimation(std::filesystem::u8path(animated.toUtf8().constData()),{},animation,[]{return false;},[](int){}));
        QFile video(dir+"/scene-video.mkv");QVERIFY(video.open(QIODevice::WriteOnly));video.close();
        window.addPaths({still,photo,animated,video.fileName()});QTRY_COMPARE(window.catalog()->libraryCount(),4);

        auto* instant=window.findChild<QLineEdit*>("instantFilter");
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        auto* model=window.filterModel();
        QVERIFY(instant&&tabs);
        const auto shown=[&]{return model->index(0,0).data().toString();};
        instant->setText("$vid");QCOMPARE(model->rowCount(),1);QCOMPARE(shown(),QString("scene-video.mkv"));
        // Uninspected container formats stay visible under $gif without
        // background file reads, while definite stills (JPEG) and videos are
        // excluded immediately.
        instant->setText("$gif");
        QCOMPARE(model->rowCount(),2);
        QCOMPARE(window.catalog()->metadataJobCount(),0);
        for(int row=0;row<model->rowCount();++row)
            QVERIFY(!window.catalog()->record(model->mapToSource(model->index(row,0)).row()).inspected);
        // Once the lazy grid paints the visible candidates, thumbnail reads
        // classify them and drop the still PNG while keeping the animated PNG.
        window.resize(900,600);window.show();
        QTRY_COMPARE(model->rowCount(),1);QCOMPARE(shown(),QString("scene-animated.png"));
        instant->setText("$img");QCOMPARE(model->rowCount(),2);
        instant->setText("(1)");QCOMPARE(model->rowCount(),1);QCOMPARE(shown(),QString("scene-still (1).png"));
        instant->setText("still ( && $img");QCOMPARE(model->rowCount(),1);QCOMPARE(shown(),QString("scene-still (1).png"));
        instant->setText("!$img && !$VID");QCOMPARE(model->rowCount(),1);QCOMPARE(shown(),QString("scene-animated.png"));
        instant->setText("!$gif || animated");QCOMPARE(model->rowCount(),4);

        instant->setText("still || video");
        tabs->setCurrentIndex(1);QCOMPARE(instant->text(),QString("(still || video) && $vid"));
        QCOMPARE(model->rowCount(),1);QCOMPARE(shown(),QString("scene-video.mkv"));
        instant->clear();QCOMPARE(model->rowCount(),4);
        instant->setText("scene && $gif");QCOMPARE(model->rowCount(),1);QCOMPARE(shown(),QString("scene-animated.png"));
        tabs->setCurrentIndex(2);QCOMPARE(instant->text(),QString("still || video"));QCOMPARE(model->rowCount(),2);
        tabs->setCurrentIndex(1);QCOMPARE(instant->text(),QString("scene && $gif"));QCOMPARE(model->rowCount(),1);
        tabs->setCurrentIndex(0);QCOMPARE(instant->text(),QString("still || video"));QCOMPARE(model->rowCount(),2);
        instant->clear();
        tabs->setCurrentIndex(1);QCOMPARE(instant->text(),QString("$vid"));QCOMPARE(model->rowCount(),1);QCOMPARE(shown(),QString("scene-video.mkv"));
        auto* videoAcceptGif=window.findChild<QCheckBox*>("videoAcceptGif");
        QVERIFY(videoAcceptGif&&!videoAcceptGif->isChecked());
        videoAcceptGif->setChecked(true);
        QCOMPARE(instant->text(),QString("$vid || $gif"));QCOMPARE(model->rowCount(),2);
        tabs->setCurrentIndex(0);QVERIFY(instant->text().isEmpty());QCOMPARE(model->rowCount(),4);
        instant->setText("still || video");
        tabs->setCurrentIndex(1);QCOMPARE(instant->text(),QString("(still || video) && ($vid || $gif)"));QCOMPARE(model->rowCount(),1);QCOMPARE(shown(),QString("scene-video.mkv"));
        videoAcceptGif->setChecked(false);
        QCOMPARE(instant->text(),QString("(still || video) && $vid"));QCOMPARE(model->rowCount(),1);
        tabs->setCurrentIndex(0);QCOMPARE(instant->text(),QString("still || video"));QCOMPARE(model->rowCount(),2);
        instant->clear();QCOMPARE(model->rowCount(),4);
    }
    void fileListResizeKeepsVisibleImage() {
        QStandardItemModel model(600,1);
        FileListView view;
        view.setModel(&model);
        view.setItemDelegate(new ThumbnailDelegate(&view));
        auto* scroll=view.verticalScrollBar();
        for(bool grid:{true,false}) {
            scroll->setValue(0);
            view.setPresentation(grid,200);
            view.resize(1000,600);view.show();
            const auto index=model.index(390,0);
            QTRY_COMPARE(view.size(),QSize(1000,600));
            QTRY_VERIFY(view.visualRect(model.index(model.rowCount()-1,0)).isValid());
            view.scrollTo(index,QAbstractItemView::PositionAtTop);
            scroll->setValue(scroll->value()+17);
            for(const QSize size:{QSize(680,620),QSize(865,520),QSize(865,650)}) {
                const auto visible=view.firstVisibleRow(1);
                QVERIFY(!visible.isEmpty());
                const auto anchor=visible.first();
                QVERIFY(anchor.row()>300);
                const int offset=view.visualRect(anchor).top();
                view.resize(size);
                QTRY_VERIFY(view.visualRect(model.index(model.rowCount()-1,0)).isValid());
                QTRY_COMPARE(view.visualRect(anchor).top(),offset);
                QVERIFY(view.visualRect(anchor).intersects(view.viewport()->rect()));
            }
        }
    }
    void logClearAndPanelWidths() {
        appSettings().clear();MainWindow window;window.show();
        auto* splitter=qobject_cast<QSplitter*>(window.centralWidget());QVERIFY(splitter);
        QTRY_COMPARE(splitter->sizes().last(),350);
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");auto* conversion=window.findChild<QScrollArea*>("conversionScroll");auto* output=window.findChild<QScrollArea*>("outputQueueScroll");
        auto* formats=window.findChild<QGroupBox*>("outputFormats");auto* destination=window.findChild<QGroupBox*>("outputDestination");
        QTRY_COMPARE(output->width(),conversion->width());QTRY_COMPARE(destination->width(),formats->width());
        auto* panel=window.findChild<QWidget*>("outputPanel");QVERIFY(panel);QCOMPARE(panel->width(),conversion->width());auto* progress=window.findChild<QProgressBar*>("conversionProgress");QCOMPARE(progress->mapTo(panel,QPoint()).x(),destination->mapTo(panel,QPoint()).x());QCOMPARE(progress->width(),destination->width());auto* toggle=window.findChild<QPushButton*>("toggleOutput");QCOMPARE(toggle->width(),progress->width());QCOMPARE(toggle->mapTo(&window,QPoint()).x(),progress->mapTo(&window,QPoint()).x());
        window.findChild<QPushButton*>("stopProgress")->show();QCoreApplication::processEvents();QCOMPARE(progress->width(),destination->width());window.findChild<QPushButton*>("stopProgress")->hide();QCOMPARE(window.findChild<QPushButton*>("convertVisible")->parentWidget(),panel);QVERIFY(panel->isAncestorOf(window.findChild<QProgressBar*>("conversionProgress")));
        auto* logPanel=window.findChild<QWidget*>("logPanel");
        tabs->setCurrentWidget(logPanel);
        QCOMPARE(tabs->tabText(tabs->indexOf(logPanel)),QString("Log"));
        auto* log=window.findChild<QPlainTextEdit*>("outputLog");
        auto* clear=window.findChild<QPushButton*>("clearLog");
        QVERIFY(logPanel->isAncestorOf(clear));QCOMPARE(clear->parentWidget(),log);QCOMPARE(logPanel->layout()->count(),1);QVERIFY(log->viewport()->geometry().contains(clear->geometry()));log->appendPlainText("Clear this log");clear->click();QVERIFY(log->toPlainText().isEmpty());QVERIFY(clear->x()>logPanel->width()/2);
        log->setPlainText(QString("log entry\n").repeated(200));QTest::qWait(10);const auto position=clear->pos();log->verticalScrollBar()->setValue(0);log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());QCOMPARE(clear->pos(),position);
        window.resize(1600,850);
        // Qt defers resizing hidden tab pages until they are shown. The output
        // panel follows the shared page container even while Log is active.
        QTRY_COMPARE(output->width(),conversion->parentWidget()->width());
        QCOMPARE(panel->width(),conversion->parentWidget()->width());
        tabs->setCurrentIndex(0);
        QTRY_COMPARE(output->width(),conversion->width());QTRY_COMPARE(destination->width(),formats->width());QCOMPARE(progress->width(),destination->width());

        auto* handle=splitter->handle(1);
        const auto dragHandle=[&](int x) {
            const QPoint center=handle->rect().center();
            QTest::mousePress(handle,Qt::LeftButton,Qt::NoModifier,center);
            const QPoint target=splitter->mapToGlobal(QPoint(x,handle->geometry().center().y()));
            QTest::mouseMove(handle,handle->mapFromGlobal(target));
            QTest::mouseRelease(handle,Qt::LeftButton,Qt::NoModifier,handle->mapFromGlobal(target));
        };
        const int originalWidth=tabs->width();
        dragHandle(splitter->width()-std::max(510,originalWidth+100));
        QTRY_VERIFY(tabs->width()>std::max(460,originalWidth));
        QTRY_COMPARE(output->width(),conversion->width());
        QTRY_COMPARE(progress->width(),destination->width());
        dragHandle(splitter->width()-1);
        QTRY_VERIFY(tabs->width()<=340);
        QVERIFY(tabs->width()>=tabs->minimumWidth());
        QVERIFY(output->isVisible());
        QTRY_COMPARE(output->width(),conversion->width());
        QCOMPARE(conversion->horizontalScrollBar()->maximum(),0);
        QCOMPARE(output->horizontalScrollBar()->maximum(),0);
        QCOMPARE(destination->width(),formats->width());
        QCOMPARE(progress->width(),destination->width());
        QCOMPARE(toggle->width(),progress->width());
        auto* convertSelected=window.findChild<QPushButton*>("convertSelected");
        QVERIFY(convertSelected->width()>=convertSelected->minimumSizeHint().width());
    }
    void thumbnailSizeSliderKeepsWidthAndAlignment() {
        appSettings().clear();MainWindow window;window.resize(1800,850);window.show();
        auto* splitter=qobject_cast<QSplitter*>(window.centralWidget());QVERIFY(splitter);
        auto* slider=window.findChild<QSlider*>("thumbnailSize");
        auto* label=window.findChild<QLabel*>("thumbnailSizeLabel");
        auto* value=window.findChild<QLabel*>("thumbnailSizeValue");
        auto* viewScroll=window.findChild<QScrollArea*>("libraryViewScroll");
        QVERIFY(slider&&label&&value&&viewScroll);
        const int preferredWidth=100;
        QTRY_COMPARE(slider->width(),preferredWidth);
        QVERIFY(qAbs(slider->geometry().center().y()-label->geometry().center().y())<=1);
        const int margins=splitter->widget(0)->width()-viewScroll->width();
        const int compactWidth=slider->parentWidget()->minimumSizeHint().width()+margins+20;
        window.resize(window.width()+compactWidth-splitter->widget(0)->width(),window.height());
        QTRY_COMPARE(slider->width(),preferredWidth);
        QVERIFY(value->geometry().left()>slider->geometry().right());
        slider->setValue(500);
        QCOMPARE(value->text(),QString("500 dp"));
        QVERIFY(value->width()>=value->sizeHint().width());

        splitter->setSizes({compactWidth-100,splitter->width()-compactWidth+100-splitter->handleWidth()});
        auto* scrollBar=viewScroll->horizontalScrollBar();
        QTRY_VERIFY(scrollBar->isVisible());
        QCOMPARE(slider->width(),preferredWidth);
        QVERIFY(qAbs(slider->geometry().center().y()-label->geometry().center().y())<=1);
        scrollBar->setValue(scrollBar->maximum());
        const QRect valueInViewport(value->mapTo(viewScroll->viewport(),QPoint()),value->size());
        QVERIFY(viewScroll->viewport()->rect().contains(valueInViewport));
    }
    void aspectRatioMenuAndAutoSampling() {
        appSettings().clear();MainWindow window;window.show();auto* aspect=window.findChild<QToolButton*>("thumbnailAspect");auto* automatic=window.findChild<QCheckBox*>("autoThumbnailAspect");
        QVERIFY(automatic->isChecked());QVERIFY(aspect->menu());QCOMPARE(aspect->popupMode(),QToolButton::InstantPopup);QCOMPARE(aspect->height(),window.findChild<QPushButton*>("thumbnailFit")->height());QCOMPARE(aspect->menu()->actions().size(),5);
        const QStringList names={"16:9","4:3","1:1","9:16 (portrait)","3:4 (portrait)"};const double ratios[]={16.0/9,4.0/3,1,9.0/16,3.0/4};
        auto* view=window.findChild<FileListView*>();automatic->setChecked(false);
        for(int i=0;i<5;++i){auto* action=aspect->menu()->actions()[i];QCOMPARE(action->text(),names[i]);action->trigger();auto* delegate=dynamic_cast<ThumbnailDelegate*>(view->itemDelegate());QCOMPARE(delegate->aspect,ratios[i]);QCOMPARE(view->gridSize().height(),qRound(delegate->edge/ratios[i])+94);}
        QStringList files;for(int i=0;i<3;++i)files.append(makeImage(root("auto-four-three"),QString::number(i)+".jpg",i==0?120:i==1?150:200,i==0?90:100,100));
        window.addPaths(files);QTRY_COMPARE(window.catalog()->rowCount(),3);QTRY_VERIFY(inspected(*window.catalog()));QTest::qWait(70);QCOMPARE(aspect->text(),QString("3:4"));
        automatic->setChecked(true);QTRY_COMPARE(aspect->text(),QString("4:3"));
        window.catalog()->clear();
        const auto wide=makeImage(root("mixed-ar"),"b.jpg",160,90,100);
        const auto square=makeImage(root("mixed-ar"),"a.jpg",100,100,100);
        window.addPaths({wide,square});QTRY_COMPARE(window.catalog()->rowCount(),2);
        QCOMPARE(window.filterModel()->index(0,0).data().toString(),QString("a.jpg"));
        QTRY_COMPARE(aspect->text(),QString("1:1"));
    }
    void portraitGateAndToolbarJobActions() {
        appSettings().clear();
        {
            MainWindow window;window.findChild<QCheckBox*>("jumpToJobTab")->setChecked(true);window.show();auto* automatic=window.findChild<QCheckBox*>("autoThumbnailAspect");auto* portrait=window.findChild<QCheckBox*>("portraitThumbnailAspect");auto* aspect=window.findChild<QToolButton*>("thumbnailAspect");
            QVERIFY(automatic->x()<portrait->x());QVERIFY(portrait->x()<aspect->x());QVERIFY(!portrait->isChecked());
            auto* clear=window.findChild<QAction*>("clearJobs");QVERIFY(clear);auto* toolbar=window.findChild<QToolBar*>();QVERIFY(qobject_cast<QToolButton*>(toolbar->widgetForAction(clear)));
            auto* first=savedJob(window,0);QVERIFY(first->actionGroup());QVERIFY(first->actionGroup()->isExclusive());
            const auto a=makeImage(root("portrait-gate"),"a.jpg",90,160,100),b=makeImage(root("portrait-gate"),"b.jpg",99,176,100);
            window.addPaths({a,b});QTRY_COMPARE(window.catalog()->rowCount(),2);QTRY_VERIFY(inspected(*window.catalog()));QTest::qWait(70);QCOMPARE(aspect->text(),QString("1:1"));
            portrait->setChecked(true);QTRY_COMPARE(aspect->text(),QString("9:16"));portrait->setChecked(false);QCOMPARE(aspect->text(),QString("1:1"));
            automatic->setChecked(false);aspect->menu()->actions()[4]->trigger();QCOMPARE(aspect->text(),QString("3:4"));automatic->setChecked(true);QCOMPARE(aspect->text(),QString("1:1"));
            portrait->setChecked(true);QTRY_COMPARE(aspect->text(),QString("9:16"));
            window.findChild<QLineEdit*>("outputDirectory")->setText(root("portrait-gate-output"));QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),1);
            QCOMPARE(savedJob(window,1)->actionGroup(),savedJob(window,0)->actionGroup());QVERIFY(savedJob(window,1)->isChecked());QVERIFY(!savedJob(window,0)->isChecked());
            clear->trigger();QVERIFY(savedJob(window,0)->actionGroup()->isExclusive());QCOMPARE(window.findChild<QMenu*>("jobMenu")->actions().size(),1);
        }
        MainWindow restored;QVERIFY(restored.findChild<QCheckBox*>("portraitThumbnailAspect")->isChecked());
    }
    void importAndViewportAspectSampling() {
        appSettings().clear();appSettings().setValue("controls/portraitThumbnailAspect",true);QStringList files;const auto directory=root("viewport-ar");
        for(int i=0;i<30;++i)files.append(makeImage(directory,QString("%1.jpg").arg(i,2,10,QChar('0')),i<15?160:90,i<15?90:160,100));
        {
            MainWindow window;window.resize(1400,760);window.show();window.addPaths(files);QTRY_COMPARE(window.catalog()->rowCount(),30);
            auto* aspect=window.findChild<QToolButton*>("thumbnailAspect");auto* automatic=window.findChild<QCheckBox*>("autoThumbnailAspect");auto* view=window.findChild<FileListView*>();QTRY_COMPARE(aspect->text(),QString("16:9"));
            view->scrollTo(window.filterModel()->index(27,0),QAbstractItemView::PositionAtTop);QTRY_COMPARE(aspect->text(),QString("9:16"));
            const auto row=view->firstVisibleRow();QVERIFY(!row.isEmpty());for(const auto& index:row)QVERIFY(index.row()>=15);
            automatic->setChecked(false);aspect->menu()->actions()[4]->trigger();view->verticalScrollBar()->setValue(0);QTest::qWait(100);QCOMPARE(aspect->text(),QString("3:4"));
        }
        MainWindow restored;restored.show();QVERIFY(!restored.findChild<QCheckBox*>("autoThumbnailAspect")->isChecked());QCOMPARE(restored.findChild<QToolButton*>("thumbnailAspect")->text(),QString("3:4"));
    }
    void detachedLogCaptureShutdown() {
        QTemporaryDir directory;QVERIFY(directory.isValid());const auto marker=directory.filePath("parent-exited");
        QProcess process;process.start(QCoreApplication::applicationFilePath(),{"--capture-exit-probe",marker});QVERIFY(process.waitForStarted());
        const bool finished=process.waitForFinished(5000);
        if(!finished){process.kill();process.waitForFinished(1000);}
        QVERIFY2(finished,"Log capture waited for a detached child which was waiting for the parent to exit");
        QCOMPARE(process.exitStatus(),QProcess::NormalExit);QCOMPARE(process.exitCode(),0);
        QVERIFY(QFile::exists(marker));QVERIFY(QFile::exists(marker+".child-done"));
    }
    void outputLogRawResetAndUpdateSchedule() {
        appSettings().clear();MainWindow window;window.show();
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        QCOMPARE(tabs->tabText(tabs->indexOf(window.findChild<QWidget*>("logPanel"))),QString("Log"));
        auto* output=window.findChild<QPlainTextEdit*>("outputLog");QVERIFY(output->isReadOnly());QCOMPARE(output->maximumBlockCount(),5000);
        std::fputs("Native stdout marker\n",stdout);std::fflush(stdout);std::fputs("Native stderr marker\n",stderr);std::fflush(stderr);
        // QtTest owns the Qt message handler in test mode; only the raw
        // streams are guaranteed to pass through OutputCapture here.
        QTRY_VERIFY(output->toPlainText().contains("Native stdout marker"));QTRY_VERIFY(output->toPlainText().contains("Native stderr marker"));
        auto* automatic=window.findChild<QCheckBox*>("checkForUpdates");QVERIFY(automatic->isChecked());
        auto* timer=window.findChild<QTimer*>("hourlyUpdateCheck");QTRY_VERIFY(timer->isActive());QVERIFY(timer->interval()>0&&timer->interval()<=3600000);QCOMPARE(timer->timerType(),Qt::PreciseTimer);
        automatic->setChecked(false);QVERIFY(!timer->isActive());automatic->setChecked(true);QVERIFY(timer->isActive());
        auto* updater=window.findChild<Updater*>();updater->updateAvailableChanged(true);QVERIFY(window.findChild<QPushButton*>("updateApplication")->property("primary").toBool());updater->updateAvailableChanged(false);QVERIFY(!window.findChild<QPushButton*>("updateApplication")->property("primary").toBool());
        window.findChild<QComboBox*>("rawMode")->setCurrentIndex(2);window.findChild<QComboBox*>("rawWhiteBalance")->setCurrentIndex(8);
        window.findChild<QSpinBox*>("rawKelvin")->setValue(7500);window.findChild<QDoubleSpinBox*>("rawExposure")->setValue(1.5);window.findChild<QDoubleSpinBox*>("rawShoulder")->setValue(.8);window.findChild<QSpinBox*>("rawTargetNits")->setValue(5000);window.findChild<QCheckBox*>("rawCameraLook")->setChecked(false);
        window.findChild<QPushButton*>("resetRaw")->click();
        QCOMPARE(window.findChild<QComboBox*>("rawMode")->currentIndex(),1);QCOMPARE(window.findChild<QComboBox*>("rawWhiteBalance")->currentIndex(),0);QCOMPARE(window.findChild<QDoubleSpinBox*>("rawExposure")->value(),0.);QCOMPARE(window.findChild<QSpinBox*>("rawKelvin")->value(),5200);QCOMPARE(window.findChild<QSlider*>("rawShoulderSlider")->value(),50);QCOMPARE(window.findChild<QSlider*>("rawTargetNitsSlider")->value(),1500);QVERIFY(window.findChild<QCheckBox*>("rawCameraLook")->isChecked());
        const auto input=makeImage(root("log"),"input.jpg",64,48,100);window.addPaths({input});QTRY_COMPARE(window.catalog()->rowCount(),1);
        QSignalSpy finished(window.queue(),&ConversionQueue::batchFinished);jxrc::Options invalid;invalid.target=jxrc::Target(999);
        window.queue()->start({{input,root("log/bad-output"),invalid}},1,1);QTRY_COMPARE(finished.count(),1);QCOMPARE(finished[0][1].toInt(),1);QVERIFY(output->toPlainText().contains("Failed: "+input));
        auto* progress=window.findChild<QProgressBar*>("conversionProgress");
        QVERIFY(progress->text().contains("(1/1/0/1)"));
        const auto existing=root("log/existing.avif");{QFile file(existing);QVERIFY(file.open(QIODevice::WriteOnly));file.write("existing");}
        window.queue()->start({{input,existing,invalid},{input,root("log/bad-output-2"),invalid}},1,1);
        QTRY_COMPARE(finished.count(),2);QVERIFY(progress->text().contains("(2/2/1/1)"));
        window.queue()->start({{input,existing,invalid}},1,1);QTRY_COMPARE(finished.count(),3);
        QVERIFY(progress->text().contains("(1/1/1/0)"));
        jxrc::Options valid;
        window.queue()->start({{input,root("log/good-output.avif"),valid}},1,1);QTRY_COMPARE(finished.count(),4);
        QCOMPARE(finished[3][1].toInt(),0);QVERIFY(progress->text().contains("(1/1)"));
    }
    void silentUpdateChecks() {
        auto* network=new ReleaseNetwork;Updater updater(nullptr,network);QSignalSpy status(&updater,&Updater::statusChanged),messages(&updater,&Updater::message);
        network->response=QJsonDocument(QJsonObject{{"tag_name",QString::fromStdString(jxrc::version())}}).toJson();updater.check();QVERIFY(updater.busy());QVERIFY(!updater.installing());QTRY_VERIFY(!updater.busy());QCOMPARE(status.last()[0].toString(),QString("Latest"));QVERIFY(!updater.updateAvailable());
#ifdef Q_OS_WIN
        const QString system="Windows",extension=".zip";
#elif defined(Q_OS_MACOS)
        const QString system="Darwin",extension=".tar.gz";
#else
        const QString system="Linux",extension=".tar.gz";
#endif
        const QString name="JXRConverter-999.0.0-"+system+"-"+QSysInfo::buildCpuArchitecture()+"-desktop"+extension;
        network->response=QJsonDocument(QJsonObject{{"tag_name","v999.0.0"},{"assets",QJsonArray{QJsonObject{{"name",name},{"browser_download_url","https://example.invalid/package"}},QJsonObject{{"name","SHA256SUMS.txt"},{"browser_download_url","https://example.invalid/checksums"}}}}}).toJson();
        updater.check();QTRY_VERIFY(!updater.busy());QVERIFY(updater.updateAvailable());QCOMPARE(status.last()[0].toString(),QString("Update available"));QCOMPARE(network->requests,2);
        network->fail=true;updater.check();QTRY_VERIFY(!updater.busy());QVERIFY(messages.last()[0].toString().contains("Test network failure"));QVERIFY(!QApplication::activeModalWidget());QCOMPARE(network->requests,3);
    }
    void contextImageConversion() {
        appSettings().clear();MainWindow window;window.show();
        const auto a=makeImage(root("context-convert"),"a.jpg",64,48,100),b=makeImage(root("context-convert"),"b.jpg",64,48,100);window.addPaths({a,b});QTRY_COMPARE(window.catalog()->rowCount(),2);
        window.findChild<QLineEdit*>("outputDirectory")->setText(root("context-output"));
        auto* targets=window.findChild<QListWidget*>("conversionTargets");for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==4?Qt::Checked:Qt::Unchecked);
        auto* view=window.findChild<FileListView*>();view->selectAll();QCOMPARE(view->selectionModel()->selectedRows().size(),2);
        const auto index=window.filterModel()->index(1,0);QTRY_VERIFY(!view->visualRect(index).isEmpty());QSignalSpy finished(window.queue(),&ConversionQueue::batchFinished);
        bool chosen=false;
        QTimer::singleShot(0,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;auto* action=menu->findChild<QAction*>("convertImage");chosen=action&&action->isEnabled();if(chosen){menu->setActiveAction(action);QTest::keyClick(menu,Qt::Key_Return);}else menu->close();});
        view->customContextMenuRequested(view->visualRect(index).center());QVERIFY(chosen);QTRY_COMPARE(finished.count(),1);QCOMPARE(window.queue()->total(),1);QVERIFY(QFileInfo::exists(root("context-output")+"/b_high_sdr_tm.avif"));QVERIFY(!QFileInfo::exists(root("context-output")+"/a_high_sdr_tm.avif"));
        for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==2?Qt::Checked:Qt::Unchecked);
        chosen=false;window.findChild<QPushButton*>("statusAll")->click();
        QTimer::singleShot(0,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;auto* submenu=menu->findChild<QMenu*>("convertTo");auto* action=submenu?submenu->findChild<QAction*>("convertTarget5"):nullptr;chosen=action&&action->isEnabled();if(chosen){menu->setActiveAction(submenu->menuAction());QTest::keyClick(menu,Qt::Key_Right);submenu->setActiveAction(action);QTest::keyClick(submenu,Qt::Key_Return);}else menu->close();});
        view->customContextMenuRequested(view->visualRect(index).center());QVERIFY(chosen);QTRY_COMPARE(finished.count(),2);QCOMPARE(window.queue()->total(),1);QVERIFY(QFileInfo::exists(root("context-output")+"/b_high_pq.avif"));QCOMPARE(jxrc::inspect(std::filesystem::u8path((root("context-output")+"/b_high_pq.avif").toStdString())).transfer,std::string("PQ"));
        QCOMPARE(window.options().target,jxrc::Target::jxl);
    }
    void webpOutputQueue() {
        appSettings().clear();
        MainWindow window;window.show();
        const auto source=makeImage(root("webp-source"),"photo.jpg",64,48,100);
        window.addPaths({source});QTRY_COMPARE(window.catalog()->rowCount(),1);
        const auto destination=root("webp-output");
        window.findChild<QLineEdit*>("outputDirectory")->setText(destination);
        window.findChild<QCheckBox*>("formatSubfolders")->setChecked(true);
        window.findChild<QComboBox*>("conversionMode")->setCurrentIndex(int(jxrc::Mode::preserve));
        auto* targets=window.findChild<QListWidget*>("conversionTargets");
        bool found=false;
        for(int i=0;i<targets->count();++i) {
            auto* item=targets->item(i);
            const bool webp=item->data(Qt::UserRole).toInt()==int(jxrc::Target::webp);
            if(webp){found=true;QVERIFY(item->flags()&Qt::ItemIsEnabled);}
            item->setCheckState(webp?Qt::Checked:Qt::Unchecked);
        }
        QVERIFY(found);
        QSignalSpy finished(window.queue(),&ConversionQueue::batchFinished);
        auto* convert=window.findChild<QPushButton*>("convertVisible");
        QVERIFY(convert->isEnabled());convert->click();
        QTRY_COMPARE(finished.count(),1);
        const auto output=destination+"/webp/photo_high_sdr.webp";
        QVERIFY(QFileInfo::exists(output));
        QCOMPARE(jxrc::inspect(std::filesystem::u8path(output.toStdString())).format,std::string("WebP"));
    }
    void fileDatesAreAvailableBeforeImageInspection() {
        appSettings().clear();
        const auto temporaryDirectory=root("immediate-file-dates");QDir().mkpath(temporaryDirectory);
        const auto directory=QFileInfo(temporaryDirectory).canonicalFilePath();QVERIFY(!directory.isEmpty());
        const auto older=directory+"/older.jpg",newer=directory+"/newer.jpg";
        const QDateTime oldDate(QDate(2020,1,2),QTime(3,4,5));
        const QDateTime newDate(QDate(2024,5,6),QTime(7,8,9));
        for(const auto& entry:{std::pair{older,oldDate},std::pair{newer,newDate}}) {
            QFile file(entry.first);QVERIFY(file.open(QIODevice::WriteOnly));QCOMPARE(file.write("x",1),qint64(1));file.close();
            QVERIFY(file.open(QIODevice::ReadWrite));QVERIFY(file.setFileTime(entry.second,QFileDevice::FileModificationTime));file.close();
        }
        MainWindow window;window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);
        window.findChild<QComboBox*>("sortField")->setCurrentIndex(window.findChild<QComboBox*>("sortField")->findData(Catalog::Modified));
        window.addPaths({newer,older});QTRY_COMPARE(window.catalog()->rowCount(),2);
        QTRY_VERIFY(!window.catalog()->scanning());
        for(const auto& path:{older,newer}) {
            const int row=window.catalog()->paths().indexOf(path);QVERIFY(row>=0);
            const auto& record=window.catalog()->record(row);
            QCOMPARE(record.bytes,qint64(1));QCOMPARE(record.modified.toSecsSinceEpoch(),QFileInfo(path).lastModified().toSecsSinceEpoch());
            QCOMPARE(record.created,QFileInfo(path).birthTime());QVERIFY(!record.inspected);
            QCOMPARE(window.catalog()->index(row,Catalog::Modified).data().toString(),record.modified.toString("yyyy-MM-dd HH:mm:ss"));
        }
        QCOMPARE(window.filterModel()->index(0,0).data(Catalog::PathRole).toString(),older);
        QTest::qWait(100);QCOMPARE(window.catalog()->metadataJobCount(),0);
        for(int row=0;row<2;++row)QVERIFY(!window.catalog()->record(row).inspected);
        window.catalog()->setBackgroundMetadata(true);
        QTRY_VERIFY(window.catalog()->record(0).inspected&&window.catalog()->record(1).inspected);
        for(const auto& path:{older,newer}) {
            const int row=window.catalog()->paths().indexOf(path);QVERIFY(row>=0);
            const auto& record=window.catalog()->record(row);
            QCOMPARE(record.bytes,qint64(1));QCOMPARE(record.modified.toSecsSinceEpoch(),QFileInfo(path).lastModified().toSecsSinceEpoch());
            QCOMPARE(record.created,QFileInfo(path).birthTime());
        }
    }
    void imageDateFallbackAndSingleDayMenu() {
        appSettings().clear();
        const auto directory=root("file-dates");QDir().mkpath(directory);
        auto path=directory+"/no-exif.png";
        QImage image(32,24,QImage::Format_RGB32);image.fill(Qt::green);QVERIFY(image.save(path));path=QFileInfo(path).canonicalFilePath();
        const QDateTime modified(QDate(2024,3,7),QTime(12,30));
        QFile file(path);QVERIFY(file.open(QIODevice::ReadWrite));QVERIFY(file.setFileTime(modified,QFileDevice::FileModificationTime));file.close();
        const auto record=readMetadata(path);QVERIFY(!record.captured.isValid());QCOMPARE(record.modified,modified);QCOMPARE(record.imageDate(),modified);QCOMPARE(record.created,QFileInfo(path).birthTime());
        Record creationOnly;creationOnly.created=modified;QCOMPARE(creationOnly.imageDate(),modified);
        const auto exifPath=makeImage(directory,"with-exif.jpg",32,24,100);
        const auto exif=readMetadata(exifPath);QCOMPARE(exif.imageDate(),exif.captured);QCOMPARE(exif.imageDate().date(),QDate(2025,6,12));
        Catalog model;CatalogFilter proxy;proxy.setSourceModel(&model);model.addPaths({path,exifPath});QTRY_COMPARE(model.rowCount(),2);QTRY_VERIFY(inspected(model));
        proxy.sort(Catalog::Captured);QCOMPARE(proxy.index(0,0).data(Catalog::PathRole).toString(),path);
        Filter filter;filter.from=modified.date();filter.to=modified.date();proxy.setFilter(filter);QCOMPARE(proxy.rowCount(),1);
        const int row=proxy.mapToSource(proxy.index(0,0)).row();
        QCOMPARE(model.index(row,Catalog::Captured).data().toString(),modified.toString("yyyy-MM-dd HH:mm:ss"));
        QCOMPARE(model.index(row,Catalog::Modified).data().toString(),modified.toString("yyyy-MM-dd HH:mm:ss"));
        QCOMPARE(model.index(row,Catalog::Created).data().toString(),record.created.toString("yyyy-MM-dd HH:mm:ss"));
        QVERIFY(model.index(row,Catalog::ExifDate).data().toString().isEmpty());
        MainWindow window;window.show();window.addPaths({path});QTRY_COMPARE(window.catalog()->rowCount(),1);QTRY_VERIFY(window.catalog()->record(0).inspected);
        auto* view=window.findChild<FileListView*>();const auto index=window.filterModel()->index(0,0);QTRY_VERIFY(!view->visualRect(index).isEmpty());
        bool enabled=false;
        QTimer::singleShot(0,&window,[&]{
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
            auto* action=menu->findChild<QAction*>("setImageDate");enabled=action&&action->isEnabled();
            if(enabled){menu->setActiveAction(action);QTest::keyClick(menu,Qt::Key_Return);}else menu->close();
        });
        view->customContextMenuRequested(view->visualRect(index).center());QVERIFY(enabled);
        QVERIFY(window.findChild<QCheckBox*>("dateFilter")->isChecked());
        QCOMPARE(window.findChild<QDateEdit*>("dateFrom")->date(),modified.date());QCOMPARE(window.findChild<QDateEdit*>("dateTo")->date(),modified.date());QCOMPARE(window.filterModel()->rowCount(),1);
    }
    void contextFiltersAndLibraryLayout() {
        appSettings().clear();MainWindow window;window.show();
        QCOMPARE(window.windowTitle(),"JXRConverter v"+QString::fromStdString(jxrc::version()));
        auto* footer=window.findChild<QWidget*>("libraryActions");
        QCOMPARE(window.findChild<QLabel*>("catalogCounts")->parentWidget(),footer);
        const auto directory=root("field-filters");
        const auto a=makeImage(directory,"a.jpg",32,24,100),b=makeImage(directory,"b.jpg",64,48,400);
        window.findChild<QPushButton*>("statusFailed")->click();window.addPaths({directory});
        QVERIFY(window.findChild<QPushButton*>("statusAll")->isChecked());
        QTRY_COMPARE(window.catalog()->rowCount(),2);window.catalog()->setBackgroundMetadata(true);QTRY_VERIFY(inspected(*window.catalog()));
        auto* recent=window.findChild<QToolButton*>("recentFolders");QVERIFY(recent);QVERIFY(recent->menu());
        QCOMPARE(recent->popupMode(),QToolButton::InstantPopup);
        QMetaObject::invokeMethod(recent->menu(),"aboutToShow");
        QCOMPARE(recent->menu()->actions().first()->text(),QFileInfo(directory).canonicalFilePath());
        auto* mode=window.findChild<QButtonGroup*>("viewMode");mode->button(2)->click();
        auto* table=window.findChild<FileTableView*>();auto* search=window.findChild<QLineEdit*>("search");
        auto choose=[&](const QPoint& point,const QString& name){
            bool chosen=false;
            QTimer::singleShot(0,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;auto* action=menu->findChild<QAction*>(name);chosen=action&&action->isEnabled();if(chosen){menu->setActiveAction(action);QTest::keyClick(menu,Qt::Key_Return);}else menu->close();});
            table->customContextMenuRequested(point);return chosen;
        };
        const auto field=window.filterModel()->index(0,Catalog::Iso);table->scrollTo(field);QTest::qWait(10);
        QVERIFY(choose(table->visualRect(field).center(),"addFieldToFilters"));
        QCOMPARE(search->text(),QString("iso:\"100\""));QCOMPARE(window.filterModel()->rowCount(),1);
        QCOMPARE(window.filterModel()->index(0,0).data(Catalog::PathRole).toString(),a);
        window.findChild<QLineEdit*>("instantFilter")->setText("nothing");window.findChild<QCheckBox*>("todayFilter")->setChecked(true);
        window.findChild<QPushButton*>("statusFailed")->click();
        QVERIFY(choose(QPoint(-1,-1),"resetFilters"));QCOMPARE(window.filterModel()->rowCount(),2);
        QVERIFY(search->text().isEmpty());QVERIFY(window.findChild<QLineEdit*>("instantFilter")->text().isEmpty());
        QVERIFY(!window.findChild<QCheckBox*>("todayFilter")->isChecked());QVERIFY(window.findChild<QPushButton*>("statusAll")->isChecked());
        // Every displayed Details field supports an exact field-specific query.
        for(int column=0;column<Catalog::ColumnCount;++column){
            const auto value=window.catalog()->index(0,column).data().toString();if(value.isEmpty())continue;
            Filter f;f.search=catalogFieldKey(column)+":\""+value+"\"";window.filterModel()->setFilter(f);
            QVERIFY2(window.filterModel()->rowCount()>0,qPrintable(f.search));
        }
        window.findChild<QPushButton*>("statusFailed")->click();window.addPaths({b});
        QVERIFY(window.findChild<QPushButton*>("statusAll")->isChecked());QCOMPARE(window.filterModel()->rowCount(),2);
    }
    void libraryFooterAndStatusFilters() {
        appSettings().clear();MainWindow window;window.show();
        auto* progress=window.findChild<QProgressBar*>("conversionProgress");progress->setRange(0,100);progress->setValue(60);QCOMPARE(progress->text(),QString("60% (60/100)"));
        const auto a=makeImage(root("footer"),"a.jpg",32,24,100),b=makeImage(root("footer"),"b.jpg",32,24,100),c=makeImage(root("footer"),"c.jpg",32,24,100);
        window.addPaths({a,b,c});QTRY_COMPARE(window.catalog()->rowCount(),3);
        auto* footer=window.findChild<QWidget*>("libraryActions");auto* view=window.findChild<FileListView*>();
        QTRY_VERIFY(window.findChild<QLabel*>("catalogCounts")->text().contains("Folder scan complete"));
        QVERIFY(!window.findChild<QStatusBar*>());
        QTRY_COMPARE(progress->mapToGlobal(QPoint(0,progress->height())).y(),footer->mapToGlobal(QPoint(0,footer->height())).y());
        window.findChild<QPushButton*>("toggleOutput")->click();
        QTRY_COMPARE(progress->mapToGlobal(QPoint(0,progress->height())).y(),footer->mapToGlobal(QPoint(0,footer->height())).y());
        footer->findChild<QPushButton*>("selectAllImages")->click();QCOMPARE(view->selectionModel()->selectedRows().size(),3);
        footer->findChild<QPushButton*>("deselectImages")->click();QVERIFY(view->selectionModel()->selectedRows().isEmpty());
        window.catalog()->setStatus(b,"Done");window.catalog()->setStatus(c,"Failed","failure");
        QCOMPARE(window.catalog()->index(2,Catalog::Status).data().toString(),QString("Failed · failure"));
        QCOMPARE(window.catalog()->record(2).status,QString("Failed"));
        footer->findChild<QPushButton*>("statusFinished")->click();QCOMPARE(window.filterModel()->rowCount(),0);
        window.catalog()->setStatus(b,"Skipped");QCOMPARE(window.filterModel()->rowCount(),0);
        footer->findChild<QPushButton*>("statusFailed")->click();QCOMPARE(window.filterModel()->rowCount(),1);QCOMPARE(window.filterModel()->index(0,0).data(Catalog::PathRole).toString(),c);
        footer->findChild<QPushButton*>("statusAll")->click();QCOMPARE(window.filterModel()->rowCount(),3);
        QVERIFY(footer->findChild<QWidget*>("collectionSeparator"));QVERIFY(footer->findChild<QWidget*>("selectionSeparator"));
        footer->findChild<QPushButton*>("clearLibrary")->click();QCOMPARE(window.catalog()->rowCount(),0);
    }
    void selectionAcrossLibraryTabs() {
        appSettings().clear();
        MainWindow window;window.show();
        const auto dir=root("tab-selection");
        const auto a=makeImage(dir,"a.jpg",32,24,100),b=makeImage(dir,"b.jpg",32,24,110);
        window.addPaths({a,b});QTRY_COMPARE(window.catalog()->libraryCount(),2);
        auto* model=window.filterModel();
        auto* selection=window.findChild<FileListView*>()->selectionModel();
        const auto button=[&](const char* name){return window.findChild<QAbstractButton*>(name);};
        const auto select=[&](int row){selection->select(model->index(row,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);};
        const auto path=[&]{return model->index(0,0).data(Catalog::PathRole).toString();};
        auto* selected=button("statusSelected");
        auto* all=button("statusAll");
        auto* finished=button("statusFinished");
        auto* jobs=button("statusJob");
        select(0);
        window.findChild<QLineEdit*>("outputDirectory")->setText(root("tab-selection-output"));
        QSignalSpy completed(window.queue(),&ConversionQueue::batchFinished);
        button("convertVisible")->click();QTRY_COMPARE(completed.size(),1);
        QCOMPARE(window.catalog()->libraryCount(),2);
        QCOMPARE(model->rowCount(),2);
        selected->click();QCOMPARE(model->rowCount(),1);QCOMPARE(path(),a);
        QVERIFY(selected->isChecked()&&all->property("linkedSelection").toBool());

        finished->click();QCOMPARE(model->rowCount(),2);QVERIFY(selection->selectedRows().isEmpty());
        const auto output=path();
        QVERIFY(output!=a&&output!=b&&QFileInfo::exists(output));
        select(0);selected->click();QCOMPARE(model->rowCount(),1);QCOMPARE(path(),output);
        QVERIFY(finished->property("linkedSelection").toBool());
        QVERIFY(!all->property("linkedSelection").toBool());

        QVERIFY(chooseJob(window,1));QCOMPARE(model->rowCount(),2);
        select(1);selected->click();QCOMPARE(model->rowCount(),1);QCOMPARE(path(),b);
        QVERIFY(jobs->property("linkedSelection").toBool());
        all->click();QCOMPARE(selection->selectedRows().size(),1);
        QCOMPARE(selection->selectedRows().first().data(Catalog::PathRole).toString(),a);
        finished->click();QCOMPARE(selection->selectedRows().size(),1);
        QCOMPARE(selection->selectedRows().first().data(Catalog::PathRole).toString(),output);
        button("clearLibrary")->click();QCOMPARE(model->rowCount(),0);
        QVERIFY(QFileInfo::exists(output));
        all->click();QCOMPARE(model->rowCount(),2);

        appSettings().setValue("controls/loadPreviousJobs",true);
        MainWindow reopened;
        QVERIFY(savedJob(reopened,1));
        reopened.findChild<QPushButton*>("statusFinished")->click();
        QCOMPARE(reopened.filterModel()->rowCount(),0);
    }
    void selectedFilesCanBeReordered() {
        appSettings().clear();
        MainWindow window;
        window.show();
        const auto directory=root("reorder");
        const auto a=makeImage(directory,"a.jpg",32,24,100);
        const auto b=makeImage(directory,"b.jpg",32,24,125);
        const auto c=makeImage(directory,"c.jpg",32,24,150);
        window.addPaths({c,a,b});
        auto* model=window.filterModel();
        QTRY_COMPARE(model->rowCount(),3);
        auto* mode=window.findChild<QPushButton*>("statusSelected");
        QVERIFY(!mode->isChecked());
        window.findChild<QPushButton*>("selectAllImages")->click();
        mode->click();
        QCOMPARE(mode->text(),QString("Selected"));
        QVERIFY(mode->isChecked());
        auto* list=window.findChild<FileListView*>();
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        const auto order=[&] {
            QStringList result;
            for(int row=0;row<model->rowCount();++row)
                result.append(model->index(row,0).data(Catalog::PathRole).toString());
            return result;
        };
        const auto drag=[&](QAbstractItemView* view,int from,int to,bool grid,bool after) {
            view->doItemsLayout();
            const auto source=view->visualRect(model->index(from,0)).center();
            const auto target=view->visualRect(model->index(to,0));
            const int sign=after?1:-1;
            const auto destination=target.center()+(grid?QPoint(sign*target.width()/4,0):QPoint(0,sign*target.height()/4));
            QTest::mousePress(view->viewport(),Qt::LeftButton,Qt::NoModifier,source);
            QTest::mouseMove(view->viewport(),destination,30);
            QTest::mouseRelease(view->viewport(),Qt::LeftButton,Qt::NoModifier,destination);
        };
        auto* selection=list->selectionModel();
        selection->select(model->index(1,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
        mode->click();
        QCOMPARE(mode->text(),QString("Reorder"));
        QVERIFY(mode->isChecked());
        QVERIFY(!list->isSelectionRectVisible());
        drag(list,2,0,true,false);
        QCOMPARE(order(),(QStringList{c,a,b}));
        QCOMPARE(selection->selectedRows().size(),1);
        QCOMPARE(selection->selectedRows().first().data(Catalog::PathRole).toString(),c);

        tabs->setCurrentIndex(1);
        QCOMPARE(mode->text(),QString("Selected"));
        QVERIFY(list->isSelectionRectVisible());
        tabs->setCurrentIndex(2);
        QCOMPARE(mode->text(),QString("Reorder"));
        mode->click();
        QCOMPARE(mode->text(),QString("Selected"));
        QTest::mouseClick(tabs->tabBar(),Qt::LeftButton,Qt::NoModifier,tabs->tabBar()->tabRect(2).center());
        QCOMPARE(mode->text(),QString("Reorder"));

        auto* views=window.findChild<QButtonGroup*>("viewMode");
        views->button(1)->click();
        drag(list,2,0,false,false);
        QCOMPARE(order(),(QStringList{b,c,a}));
        views->button(2)->click();
        auto* details=window.findChild<FileTableView*>();
        drag(details,2,0,false,false);
        QCOMPARE(order(),(QStringList{a,b,c}));
        drag(details,0,2,false,true);
        QCOMPARE(order(),(QStringList{b,c,a}));

        window.findChild<QPushButton*>("statusAll")->click();
        QVERIFY(!mode->isChecked());
        QCOMPARE(mode->text(),QString("Reorder"));
        QCOMPARE(order(),(QStringList{a,b,c}));
        const auto clickSettingsTab=[&](int index) {
            QTest::mouseClick(tabs->tabBar(),Qt::LeftButton,Qt::NoModifier,tabs->tabBar()->tabRect(index).center());
        };
        clickSettingsTab(0);
        QCOMPARE(mode->text(),QString("Selected"));
        clickSettingsTab(2);
        QCOMPARE(mode->text(),QString("Reorder"));
        clickSettingsTab(1);
        QCOMPARE(mode->text(),QString("Selected"));
        clickSettingsTab(2);
        QCOMPARE(mode->text(),QString("Reorder"));
        QVERIFY(!mode->isChecked());
        QVERIFY(list->isSelectionRectVisible());
        mode->click();
        QCOMPARE(mode->text(),QString("Reorder"));
        QCOMPARE(order(),(QStringList{b,c,a}));
        window.findChild<QComboBox*>("animationFormat")->setCurrentIndex(int(jxrc::AnimationFormat::png));
        window.findChild<QLineEdit*>("outputDirectory")->setText(root("reorder-output"));
        QSignalSpy written(window.queue(),&ConversionQueue::outputFinished);
        window.findChild<QPushButton*>("convertVisible")->click();
        QTRY_COMPARE(written.size(),1);
        QCOMPARE(written.first().at(1).toString(),b);
        QVERIFY(QFileInfo::exists(written.first().at(2).toString()));
        const auto clickRow=[&](int row,Qt::KeyboardModifiers modifiers=Qt::NoModifier) {
            QTest::mouseClick(details->viewport(),Qt::LeftButton,modifiers,details->visualRect(model->index(row,0)).center());
        };
        QCOMPARE(details->selectionMode(),QAbstractItemView::ExtendedSelection);
        clickRow(0);
        clickRow(2,Qt::ControlModifier);
        QCOMPARE(selection->selectedRows().size(),2);
        drag(details,2,0,false,false);
        QCOMPARE(order(),(QStringList{b,c,a})); // Drop onto the moving group.
        drag(details,2,1,false,false);
        QCOMPARE(order(),(QStringList{b,a,c}));
        QCOMPARE(selection->selectedRows().size(),2);
        clickRow(1);
        QCOMPARE(selection->selectedRows().size(),1);
        QCOMPARE(selection->selectedRows().first().data(Catalog::PathRole).toString(),a);
        tabs->setCurrentIndex(0);
        QCOMPARE(mode->text(),QString("Selected"));
        QCOMPARE(order(),(QStringList{b,a,c}));
    }
    void selectedGridCanDuplicateAndRemoveCards() {
        appSettings().clear();MainWindow window;window.show();
        const auto a=makeImage(root("duplicate-cards"),"a.jpg",32,24,100);
        const auto b=makeImage(root("duplicate-cards"),"b.jpg",48,32,125);
        window.addPaths({a,b});
        auto* model=window.filterModel();
        QTRY_COMPARE(model->rowCount(),2);
        window.findChild<QPushButton*>("selectAllImages")->click();
        auto* selected=window.findChild<QPushButton*>("statusSelected");
        selected->click();
        auto* view=window.findChild<FileListView*>();
        const auto pathAt=[&](int row){return model->index(row,0).data(Catalog::PathRole).toString();};
        const auto keyAt=[&](int row){return model->index(row,0).data(Catalog::EntryRole).toString();};
        auto copyCard=[&](int row){
            const auto rect=view->visualRect(model->index(row,0));
            QVERIFY(rect.isValid());
            QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::NoModifier,
                QPoint(rect.right()-22,rect.bottom()-22));
        };
        auto removeCard=[&](int row){
            view->selectionModel()->select(model->index(row,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
            window.findChild<QPushButton*>("removeSelected")->click();
        };
        QTRY_VERIFY(view->visualRect(model->index(0,0)).isValid());
        copyCard(0);
        QCOMPARE(model->rowCount(),3);
        QCOMPARE(pathAt(0),a);QCOMPARE(pathAt(1),a);QCOMPARE(pathAt(2),b);
        QVERIFY(keyAt(0)!=keyAt(1));
        const auto duplicate=keyAt(1);
        QCOMPARE(window.catalog()->paths(),(QStringList{a,b}));
        auto* convertSelected=window.findChild<QPushButton*>("convertSelected");
        view->selectionModel()->select(model->index(1,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
        QVERIFY(convertSelected->isEnabled());

        window.findChild<QTabWidget*>("settingsTabs")->setCurrentIndex(2);
        QCOMPARE(selected->text(),QString("Reorder"));
        const auto from=view->visualRect(model->index(1,0)).center();
        const auto to=view->visualRect(model->index(2,0));
        const auto after=to.center()+QPoint(to.width()/4,0);
        QTest::mousePress(view->viewport(),Qt::LeftButton,Qt::NoModifier,from);
        QTest::mouseMove(view->viewport(),after,30);
        QTest::mouseRelease(view->viewport(),Qt::LeftButton,Qt::NoModifier,after);
        QCOMPARE(pathAt(1),b);QCOMPARE(keyAt(2),duplicate);
        QCOMPARE(view->selectionModel()->selectedRows().size(),1);
        QCOMPARE(view->selectionModel()->selectedRows().first().data(Catalog::EntryRole).toString(),duplicate);

        window.findChild<QComboBox*>("animationFormat")->setCurrentIndex(int(jxrc::AnimationFormat::png));
        auto timingAt=[&](int row) -> QDoubleSpinBox* {
            const auto rect=view->visualRect(model->index(row,0));
            auto* child=view->viewport()->childAt(QPoint(rect.right()-78,rect.bottom()-22));
            return child?qobject_cast<QDoubleSpinBox*>(child->parentWidget()):nullptr;
        };
        QTRY_VERIFY(timingAt(2));
        auto* timing=timingAt(2);
        QVERIFY(timingAt(1)&&timingAt(1)!=timing);
        QVERIFY(timing->isVisible());QCOMPARE(timing->value(),1.);
        const auto card=view->visualRect(model->index(2,0));
        QCOMPARE(timing->geometry(),QRect(card.right()-111,card.bottom()-33,74,22));
        auto* editor=timing->findChild<QLineEdit*>();
        QVERIFY(editor);
        QVERIFY(editor->alignment().testFlag(Qt::AlignLeft));
        QCOMPARE(timing->accessibleName(),QString("Frame rate (Hz)"));
        QCOMPARE(editor->geometry().left(),4);
        QVERIFY(editor->geometry().right()<timing->rect().right()-timing->fontMetrics().horizontalAdvance("Hz"));
        QTest::mouseClick(editor,Qt::LeftButton);
        editor->selectAll();
        QTest::keyClicks(editor,"4");
        QTest::keyClick(editor,Qt::Key_Return);
        QCOMPARE(timingAt(2),timing);
        QCOMPARE(timing->value(),4.);
        window.findChild<QCheckBox*>("animationMilliseconds")->setChecked(true);
        QTRY_COMPARE(timing->value(),250.);
        QCOMPARE(timing->accessibleName(),QString("Frame delay (ms)"));
        const auto textBounds=editor->geometry();
        timing->setLocale(QLocale::c());
        QTest::mouseClick(editor,Qt::LeftButton);
        editor->selectAll();
        QTest::keyClicks(editor,"123456.789");
        QCOMPARE(editor->text(),QString("123456.789"));
        QTRY_VERIFY(editor->rect().contains(editor->inputMethodQuery(Qt::ImCursorRectangle).toRect().center()));
        auto textPalette=editor->palette();
        textPalette.setColor(QPalette::Text,Qt::magenta);
        editor->setPalette(textPalette);
        const auto textIsClipped=[&] {
            const auto image=timing->grab().toImage();
            const qreal scale=image.devicePixelRatio();
            bool hasText=false;
            for(int y=0;y<image.height();++y)for(int x=0;x<image.width();++x) {
                const auto pixel=image.pixelColor(x,y);
                if(pixel.red()<200||pixel.green()>80||pixel.blue()<200)continue;
                if(!textBounds.contains(QPoint(int(x/scale),int(y/scale))))return false;
                hasText=true;
            }
            return hasText;
        };
        QVERIFY(textIsClipped());
        QTest::keyClick(editor,Qt::Key_Return);
        view->setFocus();
        QVERIFY(textIsClipped());
        QTest::mouseClick(editor,Qt::LeftButton);
        editor->selectAll();
        QTest::keyClicks(editor,"250");
        QTest::keyClick(editor,Qt::Key_Return);
        editor->selectAll();
        QTest::keyClicks(editor,"300");
        QTest::keyClick(editor,Qt::Key_Escape);
        QCOMPARE(timing->value(),250.);

        view->setLayoutDirection(Qt::RightToLeft);
        QTRY_VERIFY(editor->alignment().testFlag(Qt::AlignRight));
        QVERIFY(editor->geometry().left()>timing->fontMetrics().horizontalAdvance("ms"));
        view->unsetLayoutDirection();

        auto* asVideo=window.findChild<QCheckBox*>("animationAsVideo");
        asVideo->setChecked(true);
        QTRY_VERIFY(!timing->isEnabled());
        asVideo->setChecked(false);
        QTRY_VERIFY(timing->isEnabled());
        QCOMPARE(timing->value(),250.);

        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        tabs->setCurrentWidget(window.findChild<QWidget*>("conversionScroll"));
        QTRY_VERIFY(!timingAt(2));
        tabs->setCurrentWidget(window.findChild<QWidget*>("animationConversionScroll"));
        QTRY_VERIFY(timingAt(2));
        QCOMPARE(timingAt(2)->value(),250.);

        window.findChild<QLineEdit*>("outputDirectory")->setText(root("duplicate-cards-output"));
        QSignalSpy written(window.queue(),&ConversionQueue::outputFinished);
        window.findChild<QPushButton*>("convertVisible")->click();
        QTRY_COMPARE(written.size(),1);
        QFile encoded(written.first().at(2).toString());QVERIFY(encoded.open(QIODevice::ReadOnly));
        const auto apng=encoded.readAll();
        QCOMPARE(apng.count("fcTL"),3);
        const auto last=apng.lastIndexOf("fcTL");
        QCOMPARE(apng.mid(last+24,4),QByteArray::fromHex("00010004"));
        window.findChild<QDoubleSpinBox*>("animationFrameRate")->setValue(500.);
        QTRY_VERIFY(timingAt(2)&&timingAt(2)->value()==500.);

        removeCard(0);
        QCOMPARE(model->rowCount(),2);QCOMPARE(pathAt(0),b);QCOMPARE(pathAt(1),a);
        copyCard(1);
        QCOMPARE(model->rowCount(),3);
        removeCard(2);
        QCOMPARE(model->rowCount(),2);QCOMPARE(pathAt(0),b);QCOMPARE(pathAt(1),a);
        removeCard(1);
        QCOMPARE(model->rowCount(),1);QCOMPARE(pathAt(0),b);
        window.findChild<QPushButton*>("statusAll")->click();
        QCOMPARE(model->rowCount(),2);
        QVERIFY(QFileInfo::exists(a));QVERIFY(QFileInfo::exists(b));

        if(!QStandardPaths::findExecutable("ffmpeg").isEmpty()) {
            AnimationOutput gif;
            gif.inputs={a,b};
            gif.format=jxrc::AnimationFormat::gif;
            gif.inputDelaysUs={200000,350000};
            const auto output=root("card-timing.gif");
            QVERIFY(!convertAnimation(std::filesystem::u8path(output.toUtf8().constData()),{},gif,[]{return false;},[](int){}));
            QFile gifFile(output);QVERIFY(gifFile.open(QIODevice::ReadOnly));
            const auto contents=gifFile.readAll();
            const auto marker=QByteArray::fromHex("21f904");
            const auto first=contents.indexOf(marker);
            const auto second=contents.indexOf(marker,first+3);
            QVERIFY(first>=0&&second>first);
            QCOMPARE(contents.mid(first+4,2),QByteArray::fromHex("1400"));
            QCOMPARE(contents.mid(second+4,2),QByteArray::fromHex("2300"));
        }
    }
    void replacingFilteredSelection() {
        appSettings().clear();MainWindow window;window.show();
        const auto directory=root("replace-filtered-selection");
        const auto a=makeImage(directory,"a.jpg",32,24,100);
        const auto b=makeImage(directory,"b.jpg",32,24,100);
        const auto c=makeImage(directory,"c.jpg",32,24,100);
        window.addPaths({a,b,c});
        auto* model=window.filterModel();
        QTRY_COMPARE(model->rowCount(),3);
        auto* view=window.findChild<FileListView*>();
        auto* selection=view->selectionModel();
        auto* filter=window.findChild<QLineEdit*>("instantFilter");
        auto* counts=window.findChild<QLabel*>("catalogCounts");

        selection->select(model->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
        selection->select(model->index(1,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
        filter->setText("c.jpg");
        QCOMPARE(model->rowCount(),1);
        QVERIFY(counts->text().contains("2 selected"));
        const auto point=view->visualRect(model->index(0,0)).center();
        QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::ControlModifier,point);
        QCOMPARE(selection->selectedRows().size(),1);
        QVERIFY(counts->text().contains("3 selected"));

        // A normal click replaces the selection even when Qt sees no change
        // to the sole visible selected row.
        QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QVERIFY(counts->text().contains("1 selected"));
        filter->clear();
        QCOMPARE(selection->selectedRows().size(),1);
        QCOMPARE(selection->selectedRows().first().data(Catalog::PathRole).toString(),c);
    }
    void addingImagesLeavesVideoConversion() {
        appSettings().clear();
        MainWindow window;
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        auto* videoTab=window.findChild<QWidget*>("videoConversionScroll");
        auto* conversionTab=window.findChild<QWidget*>("conversionScroll");
        const auto directory=root("import-from-video");
        const auto image=makeImage(directory,"image.jpg",32,24,100);
        QFile video(directory+"/clip.mkv");
        QVERIFY(video.open(QIODevice::WriteOnly));
        video.close();

        tabs->setCurrentWidget(videoTab);
        window.addPaths({video.fileName()});
        QTRY_VERIFY(!window.catalog()->scanning());
        QCOMPARE(tabs->currentWidget(),videoTab);
        QCOMPARE(window.filterModel()->rowCount(),1);

        window.addPaths({image});
        QTRY_COMPARE(tabs->currentWidget(),conversionTab);
        QCOMPARE(window.filterModel()->rowCount(),2);

        const auto folder=root("import-folder-from-video");
        makeImage(folder,"second.jpg",32,24,100);
        tabs->setCurrentWidget(videoTab);
        window.addPaths({folder});
        QTRY_COMPARE(tabs->currentWidget(),conversionTab);
        QCOMPARE(window.filterModel()->rowCount(),3);
    }
    void videosInLibraryAndConversion() {
        appSettings().clear();
        MainWindow window;
        window.show();
        const auto directory=root("video-library");
        const auto image=makeImage(directory,"image.jpg",32,24,100);
        const auto video=directory+"/clip.MKV";
        QFile stub(video);
        QVERIFY(stub.open(QIODevice::WriteOnly));
        stub.close();

        auto* model=window.filterModel();
        auto* videoTab=window.findChild<QPushButton*>("statusVideo");
        auto* includeVideos=window.findChild<QCheckBox*>("includeVideos");
        auto* convertAll=window.findChild<QPushButton*>("convertVisible");
        auto* convertSelected=window.findChild<QPushButton*>("convertSelected");
        auto* view=window.findChild<FileListView*>();
        QVERIFY(includeVideos->isChecked());
        QVERIFY(videoTab->isHidden());
        includeVideos->setChecked(false);
        window.addPaths({directory});
        QTRY_VERIFY(!window.catalog()->scanning());
        QCOMPARE(model->rowCount(),1);

        includeVideos->setChecked(true);
        window.addPaths({directory});
        QTRY_COMPARE(model->rowCount(),2);
        QVERIFY(!videoTab->isHidden());
        QCOMPARE(model->imageCount(),1);
        videoTab->click();
        QCOMPARE(model->rowCount(),1);
        QVERIFY(model->index(0,0).data(Catalog::VideoRole).toBool());
        QVERIFY(!convertAll->isEnabled());
        QVERIFY(!convertSelected->isEnabled());

        {
            FolderReceiver receiver;
            QDesktopServices::setUrlHandler("file",&receiver,"open");
            const auto restore=qScopeGuard([]{QDesktopServices::unsetUrlHandler("file");});
            QTimer::singleShot(0,&window,[&] {
                auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if(!menu)return;
                auto* action=menu->findChild<QAction*>("openMediaFile");
                if(!action||action->text()!="Open video"){menu->close();return;}
                menu->setActiveAction(action);
                QTest::keyClick(menu,Qt::Key_Return);
            });
            view->customContextMenuRequested(view->visualRect(model->index(0,0)).center());
            QCOMPARE(receiver.opened,QUrl::fromLocalFile(QFileInfo(video).canonicalFilePath()));
        }

        window.findChild<QPushButton*>("statusAll")->click();
        window.findChild<QLineEdit*>("instantFilter")->setText("clip");
        QCOMPARE(model->rowCount(),1);
        QVERIFY(!convertAll->isEnabled());
        view->selectionModel()->select(model->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
        QVERIFY(!convertSelected->isEnabled());
        window.findChild<QLineEdit*>("instantFilter")->clear();

        auto* settings=window.findChild<QTabWidget*>("settingsTabs");
        for(int row=0;row<model->rowCount();++row) {
            const auto index=model->index(row,0);
            if(index.data(Catalog::VideoRole).toBool())continue;
            view->selectionModel()->select(index,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
            break;
        }
        settings->setCurrentIndex(1);
        QVERIFY(!convertSelected->isEnabled());
        QVERIFY(!convertAll->isEnabled());
        window.findChild<QPushButton*>("deselectImages")->click();
        QVERIFY(convertAll->isEnabled());
        settings->setCurrentIndex(0);

        auto* targets=window.findChild<QListWidget*>("conversionTargets");
        for(int row=0;row<targets->count();++row) {
            auto* item=targets->item(row);
            item->setCheckState(item->data(Qt::UserRole).toInt()==int(jxrc::Target::jpeg)?Qt::Checked:Qt::Unchecked);
        }
        window.findChild<QLineEdit*>("outputDirectory")->setText(root("video-library-output"));
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
        QVERIFY(convertAll->isEnabled());
        convertAll->click();
        QTRY_COMPARE(done.count(),1);
        QCOMPARE(window.queue()->total(),1);
        QCOMPARE(done.first().first().toInt(),1);

        videoTab->click();
        window.findChild<QPushButton*>("clearLibrary")->click();
        QVERIFY(videoTab->isHidden());
        QVERIFY(window.findChild<QPushButton*>("statusAll")->isChecked());
        QCOMPARE(window.catalog()->paths(),QStringList{image});
    }
    void videoEncoderControls() {
        appSettings().clear();
        MainWindow window;
        window.show();
        window.findChild<QTabWidget*>("settingsTabs")->setCurrentIndex(1);
        auto* codec=window.findChild<QComboBox*>("videoOutputCodec");
        auto* container=window.findChild<QComboBox*>("videoOutputContainer");
        auto* transfer=window.findChild<QComboBox*>("videoOutputTransfer");
        auto* gamma=window.findChild<QComboBox*>("videoSdrGamma");
        auto* depth=window.findChild<QComboBox*>("videoOutputDepth");
        auto* backend=window.findChild<QComboBox*>("videoEncoder");
        auto* rate=window.findChild<QComboBox*>("videoRateControl");
        auto* speed=window.findChild<QComboBox*>("videoEncoderPreset");
        auto* factor=window.findChild<QSpinBox*>("videoQualityFactor");
        auto* gpuTone=window.findChild<QCheckBox*>("videoGpuToneMapping");
        auto* cpuTone=window.findChild<QCheckBox*>("videoSdrToneMap");
        auto* mode=window.findChild<QComboBox*>("videoConversionMode");
        QVERIFY(gpuTone&&cpuTone&&mode);
        QVERIFY(gpuTone->isEnabled()&&!gpuTone->isChecked());
        gpuTone->setChecked(true);
        QVERIFY(!cpuTone->isEnabled());
        gamma->setCurrentIndex(int(jxrc::SdrVideoGamma::gamma24));
        QVERIFY(!gpuTone->isEnabled()&&cpuTone->isEnabled());
        gamma->setCurrentIndex(int(jxrc::SdrVideoGamma::automatic));
        mode->setCurrentIndex(1);
        QVERIFY(!gpuTone->isEnabled()&&cpuTone->isEnabled());
        mode->setCurrentIndex(0);
        gpuTone->setChecked(false);
        QVERIFY(!window.findChild<QListWidget*>("videoConversionTargets"));
        QCOMPARE(videoExtension(VideoContainer(container->currentIndex())),QString("mp4"));
        QCOMPARE(speed->currentText(),QString("medium"));

        depth->setCurrentIndex(depth->findData(8));
        transfer->setCurrentIndex(int(VideoTransfer::pq));
        QVERIFY(!gamma->isEnabled());
        QCOMPARE(depth->currentData().toInt(),0);
        codec->setCurrentIndex(int(VideoCodec::h264));
        QCOMPARE(transfer->currentIndex(),int(VideoTransfer::automatic));
        QVERIFY(gamma->isEnabled());
        QVERIFY(!(container->model()->flags(container->model()->index(int(VideoContainer::webm),0))&Qt::ItemIsEnabled));

        factor->setValue(19);
        codec->setCurrentIndex(int(VideoCodec::av1));
        container->setCurrentIndex(int(VideoContainer::webm));
        QCOMPARE(speed->currentText(),QString("6"));
        QCOMPARE(factor->maximum(),63);
        QVERIFY(rate->findData(int(VideoRate::cqp))>=0);
        depth->setCurrentIndex(depth->findData(12));
        QCOMPARE(depth->currentData().toInt(),12);
        backend->setCurrentIndex(int(VideoEncoder::svt));
        QCOMPARE(depth->currentData().toInt(),0);
        QVERIFY(rate->findData(int(VideoRate::cqp))>=0);
        backend->setCurrentIndex(int(VideoEncoder::nvenc));
        QCOMPARE(speed->currentText(),QString("p4"));
        QCOMPARE(rate->currentData().toInt(),int(VideoRate::cqp));

        backend->setCurrentIndex(int(VideoEncoder::software));
        codec->setCurrentIndex(int(VideoCodec::h264));
        QCOMPARE(container->currentIndex(),int(VideoContainer::mp4));
        QCOMPARE(factor->value(),19);
        window.findChild<QPushButton*>("resetVideoEncoder")->click();
        QCOMPARE(factor->value(),23);
        rate->setCurrentIndex(rate->findData(int(VideoRate::bitrate)));
        QVERIFY(factor->isHidden());
        QVERIFY(!window.findChild<QSpinBox*>("videoBitrate")->isHidden());
    }
    void videoConversionToneMappingAndCancellation() {
        const auto ffmpeg=QStandardPaths::findExecutable("ffmpeg");
        const auto ffprobe=QStandardPaths::findExecutable("ffprobe");
        if(ffmpeg.isEmpty()||ffprobe.isEmpty())QSKIP("FFmpeg and ffprobe are unavailable");
        QProcess process;
        process.start(ffmpeg,{"-hide_banner","-encoders"});
        QVERIFY(process.waitForFinished());
        const auto encoders=process.readAllStandardOutput();
        if(!encoders.contains("libx264")||!encoders.contains("libx265"))QSKIP("FFmpeg lacks the x264 or x265 encoder");
        const auto directory=root("video-conversion");
        QVERIFY(QDir().mkpath(directory));
        const auto video=directory+"/pq.mkv";
        process.start(ffmpeg,{"-v","error","-f","lavfi","-i","nullsrc=s=64x48:r=8,format=yuv420p10le,geq=lum=64+800*X/W:cb=512:cr=512",
                               "-f","lavfi","-i","sine=frequency=440:sample_rate=48000","-t","1",
                               "-c:v","ffv1","-color_range","tv","-color_primaries","bt2020","-colorspace","bt2020nc","-color_trc","smpte2084",
                               "-c:a","pcm_s16le","-y",video});
        QVERIFY(process.waitForFinished());
        const auto fixtureError=process.readAllStandardError();
        QVERIFY2(process.exitCode()==0,fixtureError.constData());
        const auto image=makeImage(directory,"still.jpg",32,24,100);
        const auto outputs=root("video-conversion-output");
        appSettings().clear();
        MainWindow window;
        window.show();
        window.addPaths({image,video});
        QTRY_COMPARE(window.catalog()->rowCount(),2);
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        QCOMPARE(tabs->tabText(1),QString("Video"));
        tabs->setCurrentIndex(1);
        window.findChild<QLineEdit*>("outputDirectory")->setText(outputs);
        auto* codec=window.findChild<QComboBox*>("videoOutputCodec");
        auto* container=window.findChild<QComboBox*>("videoOutputContainer");
        codec->setCurrentIndex(int(VideoCodec::h264));
        auto* convert=window.findChild<QPushButton*>("convertVisible");
        QSignalSpy finished(window.queue(),&ConversionQueue::batchFinished);
        QSignalSpy written(window.queue(),&ConversionQueue::outputFinished);
        QVERIFY(convert->isEnabled());
        convert->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(),1,30000);
        QCOMPARE(window.queue()->total(),1);
        QCOMPARE(finished.last().at(0).toInt(),1);
        QCOMPARE(written.size(),1);
        codec->setCurrentIndex(int(VideoCodec::hevc));
        container->setCurrentIndex(int(VideoContainer::mov));
        convert->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(),2,30000);
        QCOMPARE(finished.last().at(0).toInt(),1);
        QCOMPARE(written.size(),2);
        QVERIFY(written.at(0).at(2).toString().endsWith(".mp4"));
        QVERIFY(written.at(1).at(2).toString().endsWith(".mov"));
        for(const auto& signal:written) {
            QCOMPARE(signal.at(1).toString(),QFileInfo(video).canonicalFilePath());
            const auto output=signal.at(2).toString();
            process.start(ffprobe,{"-v","error","-show_entries","stream=codec_name,color_range,color_space,color_primaries,color_transfer,pix_fmt,nb_frames",
                                    "-of","json",output});
            QVERIFY(process.waitForFinished());
            QCOMPARE(process.exitCode(),0);
            const auto streams=QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("streams").toArray();
            QCOMPARE(streams.size(),2);
            const auto frames=streams.at(0).toObject();
            const bool sdr=output.contains("_h264_");
            QCOMPARE(frames.value("codec_name").toString(),sdr?QString("h264"):QString("hevc"));
            QCOMPARE(frames.value("color_transfer").toString(),sdr?QString("bt709"):QString("smpte2084"));
            QCOMPARE(frames.value("color_primaries").toString(),sdr?QString("bt709"):QString("bt2020"));
            QCOMPARE(frames.value("pix_fmt").toString(),sdr?QString("yuv420p"):QString("yuv420p10le"));
            QCOMPARE(frames.value("nb_frames").toString(),QString("8"));
            QCOMPARE(streams.at(1).toObject().value("codec_name").toString(),QString("aac"));
            if(sdr) {
                process.start(ffmpeg,{"-v","error","-i",output,"-frames:v","1","-pix_fmt","yuv420p","-f","rawvideo","pipe:1"});
                QVERIFY(process.waitForFinished());
                QCOMPARE(process.exitCode(),0);
                const auto pixels=process.readAllStandardOutput();
                QCOMPARE(pixels.size(),64*48*3/2);
                const int midHighlight=uchar(pixels[64*24+48]);
                const int brightHighlight=uchar(pixels[64*24+56]);
                QVERIFY(midHighlight<brightHighlight&&brightHighlight<233); // Clipping sends both samples to SDR white.
            }
        }
        auto* transfer=window.findChild<QComboBox*>("videoOutputTransfer");
        transfer->setCurrentIndex(int(VideoTransfer::hlg));
        container->setCurrentIndex(int(VideoContainer::mkv));
        auto* rate=window.findChild<QComboBox*>("videoRateControl");
        rate->setCurrentIndex(rate->findData(int(VideoRate::cqp)));
        window.findChild<QComboBox*>("videoOutputChroma")->setCurrentIndex(int(VideoChroma::yuv422));

        QVERIFY(!window.findChild<QCheckBox*>("videoSdrToneMap")->isEnabled());
        window.findChild<QPushButton*>("statusVideo")->click();
        auto* view=window.findChild<FileListView*>();
        view->selectionModel()->select(window.filterModel()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
        auto* selected=window.findChild<QPushButton*>("convertSelected");
        QVERIFY(selected->isEnabled());
        selected->click();
        window.queue()->cancelPending();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(),3,30000);
        QCOMPARE(finished.last().at(2).toInt(),1);
        QCOMPARE(written.last().at(3).toString(),QString("Cancelled"));
        QVERIFY(!QFileInfo::exists(written.last().at(2).toString()));
        selected->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(),4,30000);
        QCOMPARE(finished.last().at(0).toInt(),1);
        const auto hlg=written.last().at(2).toString();
        QVERIFY(hlg.endsWith("_hevc_qp23_hlg.mkv"));
        process.start(ffprobe,{"-v","error","-show_entries","stream=codec_name,color_transfer,pix_fmt","-of","json",hlg});
        QVERIFY(process.waitForFinished());
        const auto streams=QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("streams").toArray();
        QCOMPARE(streams.size(),2);
        QCOMPARE(streams.at(0).toObject().value("color_transfer").toString(),QString("arib-std-b67"));
        QCOMPARE(streams.at(0).toObject().value("pix_fmt").toString(),QString("yuv422p10le"));
        QCOMPARE(streams.at(1).toObject().value("codec_name").toString(),QString("pcm_s16le"));

        if(encoders.contains("libaom-av1")) {
            codec->setCurrentIndex(int(VideoCodec::av1));
            container->setCurrentIndex(int(VideoContainer::webm));
            transfer->setCurrentIndex(int(VideoTransfer::sdr));
            window.findChild<QComboBox*>("videoOutputChroma")->setCurrentIndex(int(VideoChroma::yuv420));
            const bool opusAvailable=encoders.contains("libopus");
            if(!opusAvailable)window.findChild<QComboBox*>("videoAudioMode")->setCurrentIndex(int(VideoAudio::none));
            rate->setCurrentIndex(rate->findData(int(VideoRate::bitrate)));
            window.findChild<QSpinBox*>("videoBitrate")->setValue(400);
            selected->click();
            QTRY_COMPARE_WITH_TIMEOUT(finished.count(),5,30000);
            QCOMPARE(finished.last().at(0).toInt(),1);
            const auto webm=written.last().at(2).toString();
            QVERIFY(webm.endsWith("_av1_400k_sdr.webm"));
            process.start(ffprobe,{"-v","error","-show_entries","stream=codec_name,color_transfer","-of","json",webm});
            QVERIFY(process.waitForFinished());
            const auto webmStreams=QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("streams").toArray();
            QCOMPARE(webmStreams.size(),opusAvailable?2:1);
            QCOMPARE(webmStreams.at(0).toObject().value("codec_name").toString(),QString("av1"));
            QCOMPARE(webmStreams.at(0).toObject().value("color_transfer").toString(),QString("bt709"));
            if(opusAvailable)QCOMPARE(webmStreams.at(1).toObject().value("codec_name").toString(),QString("opus"));
        }
    }
    void animationDefaultsAndReset() {
        appSettings().clear();
        MainWindow window;
        window.show();
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        tabs->setCurrentIndex(2);
        auto* format=window.findChild<QComboBox*>("animationFormat");
        auto* rate=window.findChild<QDoubleSpinBox*>("animationFrameRate");
        auto* ms=window.findChild<QCheckBox*>("animationMilliseconds");
        auto* palette=window.findChild<QCheckBox*>("animationGifIndexedColor");
        auto* asVideo=window.findChild<QCheckBox*>("animationAsVideo");
        auto* edge=window.findChild<QSpinBox*>("animationMaxEdge");
        auto* alignment=window.findChild<QComboBox*>("animationAlignment");
        auto* videoEdge=window.findChild<QSpinBox*>("videoMaxEdge");
        QCOMPARE(format->currentIndex(),int(jxrc::AnimationFormat::webp));
        QCOMPARE(rate->value(),1.);
        QVERIFY(palette->isVisible());
        QVERIFY(!palette->isEnabled());
        auto* form=qobject_cast<QFormLayout*>(palette->parentWidget()->layout());
        QVERIFY(form);
        QVERIFY(form->indexOf(palette)<form->indexOf(format));
        ms->setChecked(true);
        QCOMPARE(rate->value(),1000.);
        rate->setValue(250);
        format->setCurrentIndex(int(jxrc::AnimationFormat::gif));
        QVERIFY(palette->isEnabled());
        QVERIFY(palette->isChecked());
        palette->setChecked(false);
        asVideo->setChecked(true);
        QVERIFY(palette->isVisible());
        QVERIFY(!palette->isEnabled());
        edge->setValue(400);
        alignment->setCurrentIndex(8);
        videoEdge->setValue(720);
        window.findChild<QPushButton*>("resetAnimationSettings")->click();
        QCOMPARE(format->currentIndex(),int(jxrc::AnimationFormat::webp));
        QCOMPARE(rate->value(),1.);
        QVERIFY(!asVideo->isChecked());
        QVERIFY(!ms->isChecked());
        QVERIFY(palette->isChecked());
        QCOMPARE(edge->value(),0);
        QCOMPARE(alignment->currentIndex(),4);
        QCOMPARE(videoEdge->value(),720);
    }
    void animationOutputAndTiming() {
        const auto directory=root("animation");
        const auto wide=makeImage(directory,"a.jpg",80,40,100);
        const auto tall=makeImage(directory,"b.jpg",24,48,140);
        const auto outputs=root("animation-output");
        appSettings().clear();
        MainWindow window;
        window.show();
        window.addPaths({tall,wide});
        QTRY_COMPARE(window.catalog()->rowCount(),2);
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        QCOMPARE(tabs->tabText(2),QString("GIF"));
        tabs->setCurrentIndex(2);
        window.findChild<QLineEdit*>("outputDirectory")->setText(outputs);
        auto* format=window.findChild<QComboBox*>("animationFormat");
        auto* transfer=window.findChild<QComboBox*>("animationTransfer");
        auto* rate=window.findChild<QDoubleSpinBox*>("animationFrameRate");
        auto* convert=window.findChild<QPushButton*>("convertVisible");
        QVERIFY(!transfer->isEnabled());
        rate->setValue(4);
        window.findChild<QCheckBox*>("animationMilliseconds")->setChecked(true);
        QCOMPARE(rate->value(),250.);
        window.findChild<QSpinBox*>("animationMaxEdge")->setValue(40);
        window.findChild<QComboBox*>("animationAlignment")->setCurrentIndex(8);

        format->setCurrentIndex(int(jxrc::AnimationFormat::png));
        transfer->setCurrentIndex(int(jxrc::AnimationTransfer::pq));
        QSignalSpy finished(window.queue(),&ConversionQueue::batchFinished);
        QSignalSpy written(window.queue(),&ConversionQueue::outputFinished);
        convert->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(),1,30000);
        QCOMPARE(finished.last().at(0).toInt(),1);
        QCOMPARE(window.queue()->total(),1);
        QCOMPARE(QFileInfo(written.last().at(1).toString()).fileName(),QString("a.jpg"));
        const auto path=written.last().at(2).toString();
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto bytes=file.readAll();
        QVERIFY(bytes.contains(QByteArray::fromHex("6349435009100001"))); // BT.2020 PQ.
        QVERIFY(bytes.contains(QByteArray::fromHex("6163544c0000000200000000"))); // Two frames, loop forever.
        QVERIFY(bytes.contains(QByteArray::fromHex("6663544c0000000000000028000000280000000000000000000100040000")));
        QVERIFY(bytes.contains("fdAT"));

        format->setCurrentIndex(int(jxrc::AnimationFormat::jxl));
        convert->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(),2,30000);
        QCOMPARE(finished.last().at(0).toInt(),1);
        const auto outputJxl=std::filesystem::u8path(written.last().at(2).toString().toUtf8().constData());
        const auto info=jxrc::inspect(outputJxl);
        QVERIFY(info.hdr);
        QCOMPARE(info.width,40u);
        QCOMPARE(info.height,40u);

        format->setCurrentIndex(int(jxrc::AnimationFormat::avif));
        convert->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(),3,30000);
        QCOMPARE(finished.last().at(0).toInt(),1);
        QFile avif(written.last().at(2).toString());
        QVERIFY(avif.open(QIODevice::ReadOnly));
        QVERIFY(avif.read(64).contains("avis"));

        format->setCurrentIndex(int(jxrc::AnimationFormat::webp));
        QCOMPARE(transfer->currentIndex(),0);
        convert->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(),4,30000);
        QCOMPARE(finished.last().at(0).toInt(),1);
        QFile webp(written.last().at(2).toString());
        QVERIFY(webp.open(QIODevice::ReadOnly));
        QCOMPARE(webp.readAll().count("ANMF"),2);
    }
    void acceptGifFormatsForImageConversion() {
        appSettings().clear();
        MainWindow window;
        const auto dir=root("accept-gif-input");
        const auto first=makeImage(dir,"first.png",16,16,50);
        const auto second=makeImage(dir,"second.png",16,16,100);
        const auto animated=dir+"/animated.png",gif=dir+"/animated.gif";
        AnimationOutput options;
        options.format=jxrc::AnimationFormat::png;options.inputs={first,second};
        QVERIFY(!convertAnimation(std::filesystem::u8path(animated.toUtf8().constData()),{},options,[]{return false;},[](int){}));
        QFile file(gif);QVERIFY(file.open(QIODevice::WriteOnly));
        const auto frames=QByteArray::fromHex(
            "47494638396102000100810000000000ff000000ff000000ff"
            "21f904050a0000002c00000000010001000002024c0100"
            "21f9040d0a0000002c0100000001000100000202540100"
            "21f904050a0000002c00000000010001000002025c01003b");
        QCOMPARE(file.write(frames),frames.size());
        file.close();
        window.addPaths({first,animated,gif});QTRY_COMPARE(window.catalog()->libraryCount(),3);
        auto* accept=window.findChild<QCheckBox*>("acceptGif");QVERIFY(accept&&accept->isChecked());
        auto* convert=window.findChild<QPushButton*>("convertVisible");
        auto* output=window.findChild<QLineEdit*>("outputDirectory");
        QSignalSpy artifacts(window.queue(),&ConversionQueue::artifactsPublished);
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
        output->setText(root("accept-gif-off"));accept->setChecked(false);convert->click();
        QTRY_COMPARE(done.size(),1);QCOMPARE(artifacts.size(),1);
        QCOMPARE(window.catalog()->artifactCount(),1);

        accept->setChecked(true);output->setText(root("accept-gif-on"));convert->click();
        QTRY_COMPARE(done.size(),2);QCOMPARE(artifacts.size(),4);
        QCOMPARE(window.catalog()->artifactCount(),7);
        QCOMPARE(window.catalog()->libraryCount(),3);
        window.findChild<QPushButton*>("statusFinished")->click();
        QCOMPARE(window.filterModel()->rowCount(),window.catalog()->artifactCount());
    }
    void animatedImageInputs_data() {
        using namespace jxrc;
        QTest::addColumn<int>("inputFormat");
        QTest::addColumn<bool>("hdr");
        QTest::newRow("gif")<<int(AnimationFormat::gif)<<false;
        QTest::newRow("webp")<<int(AnimationFormat::webp)<<false;
        QTest::newRow("png-pq")<<int(AnimationFormat::png)<<true;
        QTest::newRow("jxl-pq")<<int(AnimationFormat::jxl)<<true;
        QTest::newRow("avif-pq")<<int(AnimationFormat::avif)<<true;
    }
    void animatedImageInputs() {
        using namespace jxrc;
        QFETCH(int,inputFormat);
        QFETCH(bool,hdr);
        const auto format=AnimationFormat(inputFormat);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path=[](const QString& value){return std::filesystem::u8path(value.toUtf8().constData());};
        Options options;
        options.mode=Mode::process;
        options.quality.preset=Preset::lossless;
        options.target=hdr?Target::png_hdr:Target::png;
        AnimationOutput source;
        source.format=format;
        source.transfer=hdr?AnimationTransfer::pq:AnimationTransfer::sdr;
        source.delayUs=100000;
        auto sourceFile=directory.filePath("animated."+animationExtension(source));
        if(format==AnimationFormat::gif) {
            // Two rects use restore-to-previous and keep. The third displayed
            // frame must have the transparent region restored at x=1.
            QFile file(sourceFile);
            QVERIFY(file.open(QIODevice::WriteOnly));
            const auto gif=QByteArray::fromHex(
                "47494638396102000100810000"
                "000000ff000000ff000000ff"
                "21f904050a0000002c00000000010001000002024c0100"
                "21f9040d0a0000002c0100000001000100000202540100"
                "21f904050a0000002c00000000010001000002025c0100"
                "3b");
            QCOMPARE(file.write(gif),qint64(gif.size()));
        } else {
            for(const auto color:{Qt::red,Qt::green,Qt::blue}) {
                QImage image(16,16,QImage::Format_RGBA8888);
                image.fill(color);
                const auto frame=directory.filePath(QString("%1.png").arg(source.inputs.size()));
                QVERIFY(image.save(frame));
                source.inputs.append(frame);
            }
            QVERIFY(!convertAnimation(path(sourceFile),options,source,[]{return false;},[](int){}));
        }
        const auto info=inspect(path(sourceFile));
        QVERIFY(info.animated);
        QCOMPARE(info.hdr,hdr);
        Catalog catalog;
        catalog.setBackgroundMetadata(false);
        CatalogFilter filter;
        filter.setSourceModel(&catalog);
        Filter filename;
        filename.filenameOnly=true;
        filename.text="$gif";
        filter.setFilter(filename);
        catalog.addPaths({sourceFile});
        QTRY_COMPARE(filter.rowCount(),1);
        QCOMPARE(catalog.metadataJobCount(),0);
        QVERIFY(!catalog.record(0).inspected);

        Record thumbnailMetadata;
        const auto thumb=readThumbnail(sourceFile,16,{},&thumbnailMetadata);
        QVERIFY(!thumb.isNull());
        QCOMPARE(thumbnailMetadata.bytes,QFileInfo(sourceFile).size());
        QCOMPARE(thumb.width(),int(info.width));
        const auto first=thumb.pixelColor(0,0);
        QVERIFY(first.red()>first.green()&&first.red()>first.blue());

        const auto output=directory.filePath("still.png");
        ConversionQueue queue;
        QSignalSpy done(&queue,&ConversionQueue::batchFinished);
        queue.start({{sourceFile,output,options}},1,2);
        QTRY_COMPARE(done.count(),1);
        QCOMPARE(done.last()[0].toInt(),1);
        QVERIFY(!QFileInfo::exists(output));
        for(int i=0;i<3;++i) {
            const auto still=directory.filePath(QString("still_frame_%1.png").arg(i+1,6,10,QChar('0')));
            const auto frameInfo=inspect(path(still));
            QVERIFY(!frameInfo.animated);
            QCOMPARE(frameInfo.hdr,hdr);
            const auto image=readThumbnail(still,16);
            QVERIFY(!image.isNull());
            if(format==AnimationFormat::gif&&i==1) {
                QVERIFY(image.pixelColor(1,0).green()>220);
                QVERIFY(image.pixelColor(0,0).red()>220);
            } else {
                const auto color=image.pixelColor(0,0);
                const int rgb[]={color.red(),color.green(),color.blue()};
                QVERIFY(rgb[i]>rgb[(i+1)%3]&&rgb[i]>rgb[(i+2)%3]);
                if(format==AnimationFormat::gif)QCOMPARE(image.pixelColor(1,0).alpha(),0);
            }
        }
        queue.start({{sourceFile,output,options}},1,2);
        QTRY_COMPARE(done.count(),2);
        QCOMPARE(queue.skipped(),1);

        AnimationOutput combined;
        combined.format=AnimationFormat::png;
        combined.inputs={sourceFile,sourceFile};
        combined.delayUs=250000;
        const auto animated=directory.filePath("combined.png");
        QVERIFY(!convertAnimation(path(animated),options,combined,[]{return false;},[](int){}));
        QFile file(animated);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto bytes=file.readAll();
        QVERIFY(bytes.contains(QByteArray::fromHex("6163544c0000000600000000")));
        QVERIFY(bytes.contains(QByteArray::fromHex("000100040000"))); // 1/4 s per frame.
    }
    void animatedHeifInput() {
        using namespace jxrc;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto native=[](const QString& value){return std::filesystem::u8path(value.toUtf8().constData());};
        const auto source=directory.filePath("sequence.heifs");
        QVERIFY(supportedFile(source));
        // Three synthetic Main 10 samples. The decoder releases multiple
        // pictures at end of stream, so draining must read each picture once.
        const auto encoded=QByteArray::fromBase64(
            "AAAAHGZ0eXBoZXZ4AAACAG1zZjFpc28ybXA0MQAAAAhmcmVlAAAASm1kYXQAAAAQKAGvJukwB/93m/6S8hNs4AAA"
            "ABACAdgJfkzpMAfE/9VX/l+8AAAAFgIB0BH/1EMGRPSXMy3/6gFavbB5z4AAAAObbW9vdgAAAGxtdmhkAAAAAAAA"
            "AAAAAAAAAAAD6AAAAlgAAQAAAQAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAA"
            "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAgAAAsZ0cmFrAAAAXHRraGQAAAADAAAAAAAAAAAAAAABAAAAAAAA"
            "AlgAAAAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAABAAAAAQAAAAAAAk"
            "ZWR0cwAAABxlbHN0AAAAAAAAAAEAAAJYAAAQAAABAAAAAAI+bWRpYQAAACBtZGhkAAAAAAAAAAAAAAAAAAAoAAAA"
            "GABVxAAAAAAALWhkbHIAAAAAAAAAAHBpY3QAAAAAAAAAAAAAAABWaWRlb0hhbmRsZXIAAAAB6W1pbmYAAAAUdm1o"
            "ZAAAAAEAAAAAAAAAAAAAACRkaW5mAAAAHGRyZWYAAAAAAAAAAQAAAAx1cmwgAAAAAQAAAalzdGJsAAABDXN0c2QA"
            "AAAAAAAAAQAAAP1odmMxAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAABAAEABIAAAASAAAAAAAAAABFExhdmM2MS4z"
            "LjEwMCBsaWJ4MjY1AAAAAAAAAAAAAAAAGP//AAAAdmh2Y0MBAiAAAACQAAAAAAAe8AD8/fr6AAAPA6AAAQAYQAEM"
            "Af//AiAAAAMAkAAAAwAAAwAelZAJoQABACpCAQECIAAAAwCQAAADAAADAB6giETZZWSryuahIgEggAAAAwCAAAAD"
            "AoSiAAEABkQBwXPQiQAAAApmaWVsAQAAAAATY29scm5jbHgACQAQAAkAAAAAFGJ0cnQAAAAAAAADcAAAA3AAAAAY"
            "c3R0cwAAAAAAAAABAAAAAwAACAAAAAAUc3RzcwAAAAAAAAABAAAAAQAAABhjdHRzAAAAAAAAAAEAAAADAAAQAAAA"
            "ABxzdHNjAAAAAAAAAAEAAAABAAAAAwAAAAEAAAAgc3RzegAAAAAAAAAAAAAAAwAAABQAAAAUAAAAGgAAABRzdGNv"
            "AAAAAAAAAAEAAAAsAAAAYXVkdGEAAABZbWV0YQAAAAAAAAAhaGRscgAAAAAAAAAAbWRpcmFwcGwAAAAAAAAAAAAA"
            "AAAsaWxzdAAAACSpdG9vAAAAHGRhdGEAAAABAAAAAExhdmY2MS4xLjEwMA==");
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(encoded),qint64(encoded.size()));
        file.close();

        const auto info=inspect(native(source));
        QVERIFY(info.animated&&info.hdr);
        QCOMPARE(info.bits,10u);
        QCOMPARE(info.transfer,std::string("PQ"));
        QCOMPARE(info.primaries,std::string("BT.2020"));
        Record metadata;
        const auto thumb=readThumbnail(source,8,{},&metadata);
        QCOMPARE(thumb.size(),QSize(8,8));
        QVERIFY(metadata.hdr);
        QVERIFY(thumb.pixelColor(0,0).red()>220);

        Options options;
        options.mode=Mode::process;
        options.target=Target::png_hdr;
        const auto output=directory.filePath("split.png");
        ConversionQueue queue;
        QSignalSpy done(&queue,&ConversionQueue::batchFinished);
        queue.start({{source,output,options}},1,2);
        QTRY_COMPARE(done.count(),1);
        QCOMPARE(done.last()[0].toInt(),1);
        for(int i=0;i<3;++i) {
            const auto path=directory.filePath(QString("split_frame_%1.png").arg(i+1,6,10,QChar('0')));
            QCOMPARE(inspect(native(path)).transfer,std::string("PQ"));
            const auto firstPixel=readThumbnail(path,8).pixelColor(0,0);
            const int rgb[]={firstPixel.red(),firstPixel.green(),firstPixel.blue()};
            QVERIFY(rgb[i]>rgb[(i+1)%3]&&rgb[i]>rgb[(i+2)%3]);
        }

        AnimationOutput animation;
        animation.format=AnimationFormat::png;
        animation.transfer=AnimationTransfer::pq;
        animation.inputs={source};
        const auto animated=directory.filePath("combined.png");
        QVERIFY(!convertAnimation(native(animated),options,animation,[]{return false;},[](int){}));
        QFile combined(animated);
        QVERIFY(combined.open(QIODevice::ReadOnly));
        QVERIFY(combined.readAll().contains(QByteArray::fromHex("6163544c0000000300000000")));
    }
    void animationMixedSdrAndHdrFrames() {
        using namespace jxrc;
        const auto directory=root("animation-mixed-range");
        const auto pathFromQt=[](const QString& path){return std::filesystem::u8path(path.toUtf8().constData());};
        const auto jpeg=makeImage(directory,"sdr.jpg",16,16,100);
        QVERIFY(!jpeg.isEmpty());
        const auto pfm=pathFromQt(directory+"/hdr.pfm");
        QFile source(directory+"/hdr.pfm");
        QVERIFY(source.open(QIODevice::WriteOnly));
        source.write("PF\n16 16\n-1\n");
        const auto row=(QByteArray::fromHex("00000040").repeated(8*3)+
                        QByteArray::fromHex("00008040").repeated(8*3)).repeated(16);
        QCOMPARE(source.write(row),qint64(row.size()));
        source.close();
        const auto jxl=directory+"/hdr.jxl";
        Options options;
        options.mode=Mode::process;
        options.target=Target::jxl_pq;
        convert(pfm,pathFromQt(jxl),options);
        QVERIFY(inspect(pathFromQt(jxl)).hdr);

        const AnimationEncoding webp{AnimationFormat::webp,AnimationTransfer::sdr,16,16,8,1,1000000};
        const AnimationPlacement placement;
        options.sdr_tone_mapper=SdrToneMapper::reinhard;
        options.sdr_tone_map=true;
        const auto sdr=AnimationImageRenderer::render(pathFromQt(jpeg),options,webp,placement,{});
        QVERIFY(sdr.rgba.empty());
        QCOMPARE(sdr.rgba8.size(),size_t(16*16*4));
        auto hdr=AnimationImageRenderer::render(pathFromQt(jxl),options,webp,placement,{});
        QVERIFY(hdr.rgba8.empty());
        std::vector<float> stack;
        const auto mapped=compose_animation_frame(std::move(hdr),webp,placement,options,stack);
        options.sdr_tone_map=false;
        hdr=AnimationImageRenderer::render(pathFromQt(jxl),options,webp,placement,{});
        const auto clipped=compose_animation_frame(std::move(hdr),webp,placement,options,stack);
        QVERIFY(mapped[0]<clipped[0]);

        auto video=webp;
        video.video=true;
        QVERIFY(AnimationImageRenderer::render(pathFromQt(jpeg),options,video,placement,{}).rgba.empty());
        video.transfer=AnimationTransfer::pq;
        video.primaries=9;
        QVERIFY(AnimationImageRenderer::render(pathFromQt(jpeg),options,video,placement,{}).rgba8.empty());

        options.sdr_tone_map=true;
        AnimationOutput target;
        target.inputs={jpeg,jxl};
        const auto output=directory+"/mixed.webp";
        QVERIFY(!convertAnimation(pathFromQt(output),options,target,[]{return false;},[](int){}));
        QFile encoded(output);
        QVERIFY(encoded.open(QIODevice::ReadOnly));
        const auto encodedBytes=encoded.readAll();
        QCOMPARE(encodedBytes.count("ANMF"),2);
        QVERIFY(encodedBytes.contains("ICCP"));
    }
    void animationByteFramesHonorIcc() {
        using namespace jxrc;
        const auto directory=root("animation-icc");
        QVERIFY(QDir().mkpath(directory));
        const AnimationEncoding gif{AnimationFormat::gif,AnimationTransfer::sdr,16,16,8,1,1000000};
        const AnimationPlacement placement;
        const Options options{};
        const QColor source(180,95,45,157);
        for(const auto space:{QColorSpace::DisplayP3,QColorSpace::SRgbLinear}) {
            QImage image(16,16,QImage::Format_RGBA8888);
            image.fill(source);
            image.setColorSpace(QColorSpace(space));
            const auto expected=image.convertedToColorSpace(QColorSpace::SRgb).pixelColor(0,0);
            QVERIFY(source!=expected);
            const auto path=directory+QString("/profile-%1.png").arg(int(space));
            QVERIFY(image.save(path,"PNG"));
            const auto frame=AnimationImageRenderer::render(std::filesystem::u8path(path.toUtf8().constData()),options,gif,placement,{});
            QVERIFY(frame.rgba.empty());
            QCOMPARE(frame.rgba8.size(),size_t(16*16*4));
            QVERIFY(qAbs(int(frame.rgba8[0])-expected.red())<=1);
            QVERIFY(qAbs(int(frame.rgba8[1])-expected.green())<=1);
            QVERIFY(qAbs(int(frame.rgba8[2])-expected.blue())<=1);
            QCOMPARE(int(frame.rgba8[3]),source.alpha());
        }
    }
    void webpAnimationSelectsSharedWideGamut() {
        using namespace jxrc;
        const auto directory=root("animation-webp-gamut");
        const auto jpeg=makeImage(directory,"sdr.jpg",16,16,100);
        QVERIFY(!jpeg.isEmpty());
        const auto pathFromQt=[](const QString& path){return std::filesystem::u8path(path.toUtf8().constData());};
        QImage image(16,16,QImage::Format_RGBA8888);
        image.fill(QColor(235,40,95));
        const auto p3=directory+"/p3.png",srgb=directory+"/srgb.png";
        image.setColorSpace(QColorSpace::DisplayP3);
        QVERIFY(image.save(p3,"PNG"));
        image.setColorSpace(QColorSpace::SRgb);
        QVERIFY(image.save(srgb,"PNG"));
        QVERIFY(inspect(pathFromQt(p3)).wide_gamut);
        QVERIFY(!inspect(pathFromQt(srgb)).wide_gamut);

        Options options;
        options.mode=Mode::process;
        const AnimationEncoding wide{AnimationFormat::webp,AnimationTransfer::sdr,16,16,8,9,1000000};
        const AnimationPlacement placement;
        const auto wideFrame=AnimationImageRenderer::render(pathFromQt(jpeg),options,wide,placement,{});
        const auto narrowFrame=AnimationImageRenderer::render(pathFromQt(jpeg),options,
            {AnimationFormat::webp,AnimationTransfer::sdr,16,16,8,1,1000000},placement,{});
        QVERIFY(wideFrame.rgba.empty());
        QCOMPARE(wideFrame.rgba8.size(),size_t(16*16*4));
        QVERIFY(wideFrame.rgba8!=narrowFrame.rgba8);

        AnimationOutput target;
        for(const auto& [input,clamp]:{std::pair{p3,false},std::pair{srgb,false},std::pair{p3,true}}) {
            options.srgb_clamp=clamp;
            target.inputs={jpeg,input};
            const auto output=input+(clamp?"-clamped.webp":".webp");
            QVERIFY(!convertAnimation(pathFromQt(output),options,target,[]{return false;},[](int){}));
            QFile encoded(output);
            QVERIFY(encoded.open(QIODevice::ReadOnly));
            const auto bytes=encoded.readAll();
            QCOMPARE(bytes.count("ANMF"),2);
            QCOMPARE(bytes.contains("ICCP"),input==p3&&!clamp);
        }
    }
    void animationFramePlacement() {
        using namespace jxrc;
        const AnimationEncoding layout{AnimationFormat::jxl,AnimationTransfer::linear,4,2,16,1,1000000};
        const Options options{};
        AnimationPlacement placement;
        std::vector<float> background;
        const auto compose=[&](unsigned width,unsigned height,std::vector<float> rgba) {
            return compose_animation_frame({width,height,1,std::move(rgba),{}},layout,placement,options,background);
        };
        placement.resize=AnimationResize::fit_up;
        const auto enlarged=compose(2,1,{1,0,0,1, 0,0,1,0});
        QCOMPARE(enlarged[4],1.f);        // Transparency is premultiplied when interpolating.
        QCOMPARE(enlarged[6],0.f);
        QCOMPARE(enlarged[7],.75f);
        QCOMPARE(enlarged[11],.25f);
        QCOMPARE(enlarged[15],0.f);

        placement.resize=AnimationResize::fill_up;
        const auto filled=compose(2,2,std::vector<float>(2*2*4,1.f));
        QVERIFY(std::all_of(filled.cbegin(),filled.cend(),[](float channel){return channel==1.f;}));

        std::vector<float> stripes(4*4*4,1.f);
        for(size_t i=0;i<stripes.size();i+=4)stripes[i]=float(i/16)/4.f;
        placement.vertical=0;
        QCOMPARE(compose(4,4,stripes)[0],0.f);
        placement.vertical=1;
        QCOMPARE(compose(4,4,stripes)[0],.25f);
        placement.vertical=2;
        QCOMPARE(compose(4,4,stripes)[0],.5f);

        placement.resize=AnimationResize::fill_down;
        placement.vertical=1;
        std::vector<float> bands(8*8*4,1.f);
        for(size_t i=0;i<bands.size();i+=4)bands[i]=float(i/32)/8.f;
        QCOMPARE(compose(8,8,bands)[0],.3125f);

        placement.resize=AnimationResize::fit_down;
        std::vector<float> alternating(8*4*4,1.f);
        for(size_t i=0;i<alternating.size();i+=4)alternating[i]=float(i/4%2);
        QCOMPARE(compose(8,4,alternating)[0],.5f);

        placement.resize=AnimationResize::off;
        placement.horizontal=placement.vertical=0;
        placement.stack=AnimationStack::previous;
        QCOMPARE(compose(1,1,{1,0,0,.5f})[3],.5f);
        const auto blended=compose(1,1,{0,1,0,.5f});
        QCOMPARE(blended[0],1.f/3.f);
        QCOMPARE(blended[1],2.f/3.f);
        QCOMPARE(blended[3],.75f);
    }
    void animationStackAndResize() {
        using namespace jxrc;
        const auto ffmpeg=QStandardPaths::findExecutable("ffmpeg");
        if(ffmpeg.isEmpty())QSKIP("FFmpeg is unavailable");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto save=[&](const char* name,const QImage& image) {
            const auto path=directory.filePath(QString::fromLatin1(name));
            return image.save(path)?path:QString{};
        };
        QImage first(4,2,QImage::Format_RGBA8888);
        first.fill(Qt::red);
        QImage overlay(2,2,QImage::Format_RGBA8888);
        overlay.fill(Qt::transparent);
        overlay.setPixelColor(0,0,Qt::green);
        const auto green=save("green.png",overlay);
        overlay.fill(Qt::transparent);
        overlay.setPixelColor(1,0,Qt::blue);
        AnimationOutput target;
        target.format=AnimationFormat::gif;
        target.inputs={save("red.png",first),green,save("blue.png",overlay)};
        QVERIFY(!target.inputs.contains(QString{}));
        target.delayUs=1000000;
        target.placement.horizontal=target.placement.vertical=0;
        const auto render=[&](const QString& path,const Options& options={}) {
            return convertAnimation(std::filesystem::u8path(path.toUtf8().constData()),options,target,[]{return false;},[](int){});
        };
        const auto decode=[&](const QString& path) {
            QProcess process;
            process.start(ffmpeg,{"-v","error","-i",path,"-pix_fmt","rgba","-fps_mode","passthrough","-f","rawvideo","pipe:1"});
            if(!process.waitForFinished()||process.exitCode()!=0)return QByteArray{};
            return process.readAllStandardOutput();
        };
        const auto checkColor=[](const QByteArray& rgba,int offset,const QColor& expected) {
            const int rgb[]={expected.red(),expected.green(),expected.blue()};
            for(int c=0;c<3;++c)QVERIFY(std::abs(int(uchar(rgba[offset+c]))-rgb[c])<=2);
            QCOMPARE(uchar(rgba[offset+3]),uchar(255));
        };
        for(const auto stack:{AnimationStack::off,AnimationStack::first,AnimationStack::previous}) {
            target.placement.stack=stack;
            const auto path=directory.filePath(QString("stack-%1.gif").arg(int(stack)));
            QVERIFY(!render(path));
            const auto pixels=decode(path);
            constexpr int frameBytes=4*2*4;
            QCOMPARE(pixels.size(),3*frameBytes);
            checkColor(pixels,frameBytes,Qt::green);
            checkColor(pixels,2*frameBytes+4,Qt::blue);
            if(stack==AnimationStack::off)QCOMPARE(uchar(pixels[2*frameBytes+3]),uchar(0));
            else checkColor(pixels,2*frameBytes,stack==AnimationStack::first?Qt::red:Qt::green);
        }
        target.gifIndexedColor=false;
        target.placement.stack=AnimationStack::off;
        const auto fixedPalette=directory.filePath("fixed-palette.gif");
        QVERIFY(!render(fixedPalette));
        const auto fixed=decode(fixedPalette);
        constexpr int frameBytes=4*2*4;
        QCOMPARE(fixed.size(),3*frameBytes);
        checkColor(fixed,0,Qt::red);
        checkColor(fixed,frameBytes,Qt::green);
        checkColor(fixed,2*frameBytes+4,Qt::blue);
        QCOMPARE(uchar(fixed[2*frameBytes+3]),uchar(0));

        target.placement.stack=AnimationStack::previous;
        target.format=AnimationFormat::png;
        target.placement.resize=AnimationResize::fit_down;
        Options flatten;
        flatten.transparency_background=TransparencyBackground::white_remove_alpha;
        const auto output=directory.filePath("down.png");
        QVERIFY(!render(output,flatten));
        QCOMPARE(QImage(output).size(),QSize(2,2));
        const auto pixels=decode(output);
        QCOMPARE(pixels.size(),3*2*2*4);
        checkColor(pixels,2*2*2*4,Qt::green);
        checkColor(pixels,2*2*2*4+4,Qt::blue);

        target.placement.resize=AnimationResize::fill_down;
        const auto fillDown=directory.filePath("fill-down.png");
        QVERIFY(!render(fillDown,flatten));
        QCOMPARE(QImage(fillDown).size(),QSize(2,2));
        target.inputs.swapItemsAt(0,1);
        target.placement.resize=AnimationResize::fill_up;
        const auto fillUp=directory.filePath("fill-up.png");
        QVERIFY(!render(fillUp,flatten));
        QCOMPARE(QImage(fillUp).size(),QSize(4,2));
    }
    void animationVideoSettingsSummary() {
        appSettings().clear();
        MainWindow window;
        window.show();
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        auto* image=window.findChild<QWidget*>("animationImageSettings");
        auto* video=window.findChild<QWidget*>("animationVideoSettings");
        auto* toggle=window.findChild<QCheckBox*>("animationAsVideo");
        const auto summary=[&](const QString& name){return video->findChild<QLabel*>(name+"Summary");};
        tabs->setCurrentIndex(1);
        auto* codec=window.findChild<QComboBox*>("videoOutputCodec");
        codec->setCurrentIndex(int(VideoCodec::h264));
        auto* gamma=window.findChild<QComboBox*>("videoSdrGamma");
        gamma->setCurrentIndex(int(jxrc::SdrVideoGamma::gamma24));
        auto* rate=window.findChild<QComboBox*>("videoRateControl");
        rate->setCurrentIndex(rate->findData(int(VideoRate::cqp)));
        window.findChild<QSpinBox*>("videoQualityFactor")->setValue(20);
        window.findChild<QSpinBox*>("videoMaxEdge")->setValue(720);
        tabs->setCurrentIndex(2);
        QVERIFY(image->isVisible());
        QVERIFY(!video->isVisible());
        toggle->setChecked(true);
        QVERIFY(!image->isVisible());
        QVERIFY(video->isVisible());
        QCOMPARE(summary("videoOutputCodec")->text(),codec->currentText());
        QCOMPARE(summary("videoSdrGamma")->text(),gamma->currentText());
        QCOMPARE(summary("videoQualityFactor")->text(),QString("20"));
        QVERIFY(summary("videoQualityFactor")->isVisible());
        QVERIFY(!summary("videoBitrate")->isVisible());
        QCOMPARE(summary("videoMaxEdge")->text(),QString("720"));
        toggle->setChecked(false);
        QVERIFY(image->isVisible());
        QVERIFY(!video->isVisible());
    }
    void animationOutputAsVideo() {
        const auto ffmpeg=QStandardPaths::findExecutable("ffmpeg");
        const auto ffprobe=QStandardPaths::findExecutable("ffprobe");
        if(ffmpeg.isEmpty()||ffprobe.isEmpty())QSKIP("FFmpeg and ffprobe are unavailable");
        QProcess process;
        process.start(ffmpeg,{"-hide_banner","-encoders"});
        QVERIFY(process.waitForFinished());
        const auto encoders=process.readAllStandardOutput();
        if(!encoders.contains("libx264"))QSKIP("FFmpeg lacks the x264 encoder");

        const auto directory=root("animation-video");
        const auto wide=makeImage(directory,"a.jpg",80,40,100);
        const auto tall=makeImage(directory,"b.jpg",24,48,140);
        appSettings().clear();
        MainWindow window;
        window.show();
        window.addPaths({tall,wide});
        QTRY_COMPARE(window.catalog()->rowCount(),2);
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        tabs->setCurrentIndex(1);
        window.findChild<QComboBox*>("videoOutputCodec")->setCurrentIndex(int(VideoCodec::h264));
        window.findChild<QComboBox*>("videoOutputContainer")->setCurrentIndex(int(VideoContainer::mov));
        auto* videoRate=window.findChild<QComboBox*>("videoRateControl");
        videoRate->setCurrentIndex(videoRate->findData(int(VideoRate::cqp)));
        window.findChild<QSpinBox*>("videoQualityFactor")->setValue(20);

        tabs->setCurrentIndex(2);
        auto* format=window.findChild<QComboBox*>("animationFormat");
        auto* transfer=window.findChild<QComboBox*>("animationTransfer");
        auto* asVideo=window.findChild<QCheckBox*>("animationAsVideo");
        format->setCurrentIndex(int(jxrc::AnimationFormat::png));
        transfer->setCurrentIndex(int(jxrc::AnimationTransfer::pq));
        QVERIFY(!asVideo->isChecked());
        asVideo->setChecked(true);
        QVERIFY(!format->isEnabled());
        QVERIFY(!transfer->isEnabled());

        auto* rate=window.findChild<QDoubleSpinBox*>("animationFrameRate");
        auto* convert=window.findChild<QPushButton*>("convertVisible");
        window.findChild<QLineEdit*>("outputDirectory")->setText(root("animation-video-output"));
        window.findChild<QSpinBox*>("animationMaxEdge")->setValue(40);
        QSignalSpy finished(window.queue(),&ConversionQueue::batchFinished);
        QSignalSpy written(window.queue(),&ConversionQueue::outputFinished);
        for(const int hz:{1,4}) {
            rate->setValue(hz);
            convert->click();
            const auto expected=hz==1?1:2;
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(),expected,30000);
            QVERIFY2(finished.last().at(0).toInt()==1,window.findChild<QPlainTextEdit*>("outputLog")->toPlainText().toUtf8().constData());
            const auto output=written.last().at(2).toString();
            QVERIFY(output.endsWith("_animation_h264_qp20_auto.mov"));
            process.start(ffprobe,{"-v","error","-show_entries","stream=codec_name,color_transfer,nb_frames,duration,width,height",
                                  "-of","json",output});
            QVERIFY(process.waitForFinished());
            QCOMPARE(process.exitCode(),0);
            const auto streams=QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("streams").toArray();
            QCOMPARE(streams.size(),1);
            const auto stream=streams.first().toObject();
            QCOMPARE(stream.value("codec_name").toString(),QString("h264"));
            QCOMPARE(stream.value("color_transfer").toString(),QString("bt709"));
            QCOMPARE(stream.value("width").toInt(),40);
            QCOMPARE(stream.value("height").toInt(),40);
            QCOMPARE(stream.value("nb_frames").toString().toInt(),2);
            QCOMPARE(stream.value("duration").toString().toDouble(),2./hz);
        }
        if(encoders.contains("libx265")) {
            tabs->setCurrentIndex(1);
            window.findChild<QComboBox*>("videoOutputCodec")->setCurrentIndex(int(VideoCodec::hevc));
            window.findChild<QComboBox*>("videoOutputContainer")->setCurrentIndex(int(VideoContainer::mkv));
            window.findChild<QComboBox*>("videoOutputTransfer")->setCurrentIndex(int(VideoTransfer::pq));
            tabs->setCurrentIndex(2);
            convert->click();
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(),3,30000);
            QVERIFY2(finished.last().at(0).toInt()==1,window.findChild<QPlainTextEdit*>("outputLog")->toPlainText().toUtf8().constData());
            const auto output=written.last().at(2).toString();
            process.start(ffprobe,{"-v","error","-show_entries","stream=color_range,color_primaries,color_transfer,color_space,pix_fmt",
                                  "-of","json",output});
            QVERIFY(process.waitForFinished());
            QCOMPARE(process.exitCode(),0);
            const auto stream=QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("streams").toArray().first().toObject();
            QCOMPARE(stream.value("color_range").toString(),QString("tv"));
            QCOMPARE(stream.value("color_primaries").toString(),QString("bt2020"));
            QCOMPARE(stream.value("color_transfer").toString(),QString("smpte2084"));
            QCOMPARE(stream.value("color_space").toString(),QString("bt2020nc"));
            QCOMPARE(stream.value("pix_fmt").toString(),QString("yuv420p10le"));
        }
        asVideo->setChecked(false);
        QVERIFY(format->isEnabled());
        QVERIFY(transfer->isEnabled());
        QCOMPARE(transfer->currentIndex(),int(jxrc::AnimationTransfer::pq));
    }
    void videoSdrGammaTransfers() {
        const auto pathFromQt=[](const QString& path){return std::filesystem::u8path(path.toUtf8().constData());};
        const auto ffmpeg=QStandardPaths::findExecutable("ffmpeg");
        const auto ffprobe=QStandardPaths::findExecutable("ffprobe");
        if(ffmpeg.isEmpty()||ffprobe.isEmpty())QSKIP("FFmpeg and ffprobe are unavailable");
        QProcess process;
        process.start(ffmpeg,{"-hide_banner","-encoders"});
        QVERIFY(process.waitForFinished());
        if(!process.readAllStandardOutput().contains("libx264"))QSKIP("FFmpeg lacks the x264 encoder");

        const auto directory=root("video-sdr-gamma");
        QVERIFY(QDir().mkpath(directory));
        const auto input=directory+"/shadow.png";
        QImage shadow(32,32,QImage::Format_RGB888);
        shadow.setColorSpace(QColorSpace::SRgb);
        shadow.fill(QColor(32,32,32));
        QVERIFY(shadow.save(input));
        const auto decodedColor=[&](const QString& output,const QString& tag,int expected) {
            process.start(ffprobe,{"-v","error","-select_streams","v:0","-show_entries","stream=color_transfer",
                                  "-of","default=nw=1:nk=1",output});
            QVERIFY(process.waitForFinished());
            QCOMPARE(process.exitCode(),0);
            auto actual=QString::fromUtf8(process.readAllStandardOutput()).trimmed();
            if(actual=="bt470m")actual="gamma22";
            QCOMPARE(actual,tag);
            process.start(ffmpeg,{"-v","error","-i",output,"-frames:v","1","-vf",
                "scale=in_range=tv:out_range=pc:in_color_matrix=bt709,format=rgb24","-f","rawvideo","pipe:1"});
            QVERIFY(process.waitForFinished());
            QCOMPARE(process.exitCode(),0);
            const auto rgb=process.readAllStandardOutput();
            QCOMPARE(rgb.size(),32*32*3);
            QVERIFY2(std::abs(int(uint8_t(rgb[0]))-expected)<=2,qPrintable(QString::number(uint8_t(rgb[0]))));
        };
        jxrc::Options options;
        options.threads=2;
        AnimationOutput target;
        target.inputs={input};
        auto& video=target.video.emplace();
        video.codec=VideoCodec::h264;
        video.transfer=VideoTransfer::sdr;
        video.rate=VideoRate::lossless;
        video.preset="ultrafast";
        const auto cancelled=[] {return false;};
        const auto progress=[](int) {};
        const QStringList tags={"bt709","gamma22","bt709","iec61966-2-1"};
        const int samples[]={17,37,44,32};
        QString original;
        for(int i=0;i<tags.size();++i) {
            video.sdrGamma=jxrc::SdrVideoGamma(i+int(jxrc::SdrVideoGamma::rec709));
            if(i==2)target.placement.resize=jxrc::AnimationResize::fit_up; // Exercise the F32 image path too.
            const auto output=directory+QString("/gamma-%1.mp4").arg(i);
            QVERIFY(!convertAnimation(pathFromQt(output),options,target,cancelled,progress));
            decodedColor(output,tags[i],samples[i]);
            if(i==1)original=output;
        }
        video.sdrGamma=jxrc::SdrVideoGamma::gamma24;
        const auto converted=directory+"/converted.mp4";
        QVERIFY(!convertVideo(original,pathFromQt(converted),options,video,cancelled,progress));
        decodedColor(converted,"bt709",44);
    }
    void animationVideoSlowMotion() {
        const auto ffmpeg=QStandardPaths::findExecutable("ffmpeg");
        const auto ffprobe=QStandardPaths::findExecutable("ffprobe");
        if(ffmpeg.isEmpty()||ffprobe.isEmpty())QSKIP("FFmpeg and ffprobe are unavailable");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto input=directory.filePath("source.mkv");
        QProcess process;
        process.start(ffmpeg,{"-v","error","-f","lavfi","-i","testsrc2=size=64x48:rate=24:duration=1",
                              "-c:v","ffv1","-y",input});
        QVERIFY(process.waitForFinished());
        QCOMPARE(process.exitCode(),0);

        AnimationOutput target;
        target.format=jxrc::AnimationFormat::gif;
        target.inputs={input};
        target.delayUs=1000000;
        for(const bool slow:{false,true}) {
            target.slowMotion=slow;
            const auto output=directory.filePath(slow?"slow.gif":"regular.gif");
            std::string error;
            try {
                convertAnimation(std::filesystem::u8path(output.toUtf8().constData()),{},target,[]{return false;},[](int){});
            } catch(const std::exception& e) {
                error=e.what();
            }
            QVERIFY2(error.empty(),error.c_str());
            process.start(ffprobe,{"-v","error","-show_entries","stream=nb_frames,duration","-of","json",output});
            QVERIFY(process.waitForFinished());
            QCOMPARE(process.exitCode(),0);
            const auto streams=QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("streams").toArray();
            QCOMPARE(streams.size(),1);
            const auto stream=streams.first().toObject();
            QCOMPARE(stream.value("nb_frames").toString().toInt(),slow?24:1);
            QCOMPARE(stream.value("duration").toString().toDouble(),slow?24.:1.);
        }
    }
    void libraryTabScrollPositions() {
        appSettings().clear();MainWindow window;window.resize(1200,700);window.show();
        const auto directory=root("tab-scroll");const auto source=makeImage(directory,"00.jpg",32,24,100);QStringList files{source};
        for(int i=1;i<50;++i){const auto file=directory+QString("/%1.jpg").arg(i,2,10,QChar('0'));QVERIFY(QFile::copy(source,file));files.append(QFileInfo(file).canonicalFilePath());}
        window.addPaths(files);QTRY_COMPARE(window.catalog()->rowCount(),50);
        window.findChild<QButtonGroup*>("viewMode")->button(1)->click();window.findChild<QSlider*>("thumbnailSize")->setValue(100);
        auto* view=window.findChild<FileListView*>();auto* bar=view->verticalScrollBar();
        view->selectionModel()->select(QItemSelection(window.filterModel()->index(0,0),window.filterModel()->index(49,0)),QItemSelectionModel::Select|QItemSelectionModel::Rows);window.catalog()->addOutputArtifacts(files.first(25));
        QTRY_VERIFY(bar->maximum()>0);QTest::qWait(20);const int allPosition=bar->maximum()/2;bar->setValue(allPosition);
        window.findChild<QPushButton*>("statusFinished")->click();QTest::qWait(20);QVERIFY(bar->maximum()>0);const int finishedPosition=bar->maximum();bar->setValue(finishedPosition);
        window.findChild<QPushButton*>("statusRemember")->click();QTest::qWait(20);const int rememberedPosition=bar->maximum()/3;bar->setValue(rememberedPosition);
        window.findChild<QPushButton*>("statusAll")->click();QTRY_COMPARE(bar->value(),allPosition);
        window.findChild<QPushButton*>("statusFinished")->click();QTRY_COMPARE(bar->value(),finishedPosition);
        window.findChild<QPushButton*>("statusRemember")->click();QTRY_COMPARE(bar->value(),rememberedPosition);
        // Rapid switches before deferred layout must not overwrite a saved viewport.
        window.findChild<QPushButton*>("statusAll")->click();
        window.findChild<QPushButton*>("statusFinished")->click();
        window.findChild<QPushButton*>("statusRemember")->click();QTRY_COMPARE(bar->value(),rememberedPosition);
        window.findChild<QPushButton*>("statusAll")->click();QTRY_COMPARE(bar->value(),allPosition);
        // Appending a folder while already in All must not reset the viewport.
        window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);
        const auto addition=root("tab-scroll-added");makeImage(addition,"zz-added.jpg",32,24,100);
        window.addPaths({addition});QTRY_COMPARE(window.catalog()->rowCount(),51);QTest::qWait(30);
        QCOMPARE(bar->value(),allPosition);
        window.addPaths({addition});QTRY_VERIFY(!window.catalog()->scanning());QTest::qWait(30);
        QCOMPARE(bar->value(),allPosition);
        // Paint/scroll-behaviour toggles must not relayout or restore stale scroll positions.
        window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);
        for(int mode:{0,1,2}) {
            window.findChild<QButtonGroup*>("viewMode")->button(mode)->click();QTest::qWait(30);
            QAbstractItemView* active=mode==2?static_cast<QAbstractItemView*>(window.findChild<FileTableView*>()):view;
            auto* scroll=active->verticalScrollBar();QVERIFY(scroll->maximum()>0);
            active->selectionModel()->setCurrentIndex(window.filterModel()->index(0,0),QItemSelectionModel::NoUpdate);
            const int position=scroll->maximum()*2/3;scroll->setValue(position);
            const auto current=active->currentIndex();const auto selected=active->selectionModel()->selectedRows().size();
            for(int repeat=0;repeat<2;++repeat){
                window.findChild<QCheckBox*>("smoothScrolling")->toggle();window.findChild<QPushButton*>("thumbnailFit")->click();QTest::qWait(30);
                QCOMPARE(scroll->value(),position);QCOMPARE(active->currentIndex(),current);QCOMPARE(active->selectionModel()->selectedRows().size(),selected);
            }
        }
        window.findChild<QButtonGroup*>("viewMode")->button(1)->click();QTest::qWait(30);
        // Filters, presentation and sorting belong to each tab too.
        auto* instant=window.findChild<QLineEdit*>("instantFilter");instant->setText("00.jpg");
        auto* size=window.findChild<QSlider*>("thumbnailSize");size->setValue(300);
        window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);
        auto* sort=window.findChild<QComboBox*>("sortField");sort->setCurrentIndex(sort->findData(Catalog::Format));
        window.findChild<QPushButton*>("statusFinished")->click();
        QCOMPARE(instant->text(),QString("00.jpg"));QCOMPARE(size->value(),100);QCOMPARE(sort->currentData().toInt(),int(Catalog::Name));
        window.findChild<QButtonGroup*>("viewMode")->button(2)->click();
        window.findChild<FileTableView*>()->setColumnWidth(Catalog::Name,310);
        window.findChild<QPushButton*>("statusAll")->click();
        QCOMPARE(instant->text(),QString("00.jpg"));QCOMPARE(size->value(),300);QCOMPARE(sort->currentData().toInt(),int(Catalog::Format));
        QCOMPARE(window.findChild<QButtonGroup*>("viewMode")->checkedId(),1);QVERIFY(!window.findChild<QCheckBox*>("autoThumbnailAspect")->isChecked());
        window.findChild<QPushButton*>("statusFinished")->click();
        QCOMPARE(window.findChild<QButtonGroup*>("viewMode")->checkedId(),2);QCOMPARE(window.findChild<FileTableView*>()->columnWidth(Catalog::Name),310);
    }
    void conversionTabsRestoreBatchedViewport() {
        appSettings().clear();
        MainWindow window;
        window.resize(1100,700);
        window.show();
        window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);
        auto* view=window.findChild<FileListView*>();
        auto* bar=view->verticalScrollBar();
        auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
        auto* proxy=window.filterModel();
        const auto directory=root("conversion-tab-scroll");
        const auto source=makeImage(directory,"image-000.jpg",32,24,100);
        const int images=view->batchSize()*3;
        QStringList files{source};
        for(int i=1;i<images;++i) {
            const auto path=directory+QString("/image-%1.jpg").arg(i,3,10,QChar('0'));
            QVERIFY(QFile::copy(source,path));
            files.append(path);
        }
        constexpr int videos=12;
        for(int i=0;i<videos;++i) {
            QFile file(directory+QString("/video-%1.mkv").arg(i));
            QVERIFY(file.open(QIODevice::WriteOnly));
            files.append(file.fileName());
        }
        window.addPaths(files);
        QTRY_COMPARE(proxy->rowCount(),images+videos);
        QTRY_VERIFY(view->visualRect(proxy->index(images+videos-1,0)).isValid());

        const auto scrollToRow=[&](int row) {
            view->scrollTo(proxy->index(row,0),QAbstractItemView::PositionAtTop);
            bar->setValue(bar->value()+17);
            return bar->value();
        };
        const auto firstVisible=[&] {
            const auto row=view->firstVisibleRow(1);
            return row.isEmpty()?QString{}:row.first().data(Catalog::EntryRole).toString();
        };

        const int conversionPosition=scrollToRow(images/2);
        const auto conversionEntry=firstVisible();
        QVERIFY(!conversionEntry.isEmpty());
        tabs->setCurrentIndex(2);
        QCOMPARE(bar->value(),conversionPosition);
        QCOMPARE(firstVisible(),conversionEntry);
        const int gifPosition=scrollToRow(images*3/4);
        const auto gifEntry=firstVisible();
        QVERIFY(!gifEntry.isEmpty()&&gifEntry!=conversionEntry);
        tabs->setCurrentIndex(0);
        QCOMPARE(bar->value(),gifPosition);
        QCOMPARE(firstVisible(),gifEntry);
        tabs->setCurrentIndex(2);

        tabs->setCurrentIndex(1);
        QTRY_COMPARE(proxy->rowCount(),videos);
        QTRY_COMPARE(bar->value(),0);
        QTRY_VERIFY(bar->maximum()>0);
        const int videoPosition=bar->maximum();
        bar->setValue(videoPosition);
        tabs->setCurrentIndex(0);
        QTRY_COMPARE(proxy->rowCount(),images+videos);
        QTRY_COMPARE(firstVisible(),gifEntry);
        QCOMPARE(bar->value(),gifPosition);

        // A second switch before layout completes must preserve both saved positions.
        tabs->setCurrentIndex(1);
        tabs->setCurrentIndex(0);
        tabs->setCurrentIndex(2);
        QTRY_COMPARE(firstVisible(),gifEntry);
        QCOMPARE(bar->value(),gifPosition);
        tabs->setCurrentIndex(1);
        QTRY_COMPARE(bar->value(),videoPosition);

        // A change in grid aspect while on Video changes pixel positions.
        // Returning to Conversion must still show the same first entry.
        auto* aspect=window.findChild<QToolButton*>("thumbnailAspect");
        aspect->menu()->actions()[0]->trigger();
        tabs->setCurrentIndex(0);
        QTRY_COMPARE(firstVisible(),gifEntry);
    }
    void optionalJobNavigationAndPopup() {
        appSettings().clear();
        {
            MainWindow window;window.show();auto* jump=window.findChild<QCheckBox*>("jumpToJobTab");QVERIFY(jump);QVERIFY(!jump->isChecked());
            const auto file=makeImage(root("job-navigation"),"a.jpg",64,48,100);window.addPaths({file});QTRY_COMPARE(window.catalog()->rowCount(),1);
            window.findChild<QLineEdit*>("outputDirectory")->setText(root("job-navigation-output"));
            QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),1);
            QVERIFY(window.findChild<QPushButton*>("statusAll")->isChecked());QVERIFY(savedJob(window,1));
            QVERIFY(chooseJob(window,1));window.findChild<QPushButton*>("statusAll")->click();
            auto* jobs=window.findChild<QToolButton*>("statusJob");bool opened=false,activated=false;
            // InstantPopup may enter a nested event loop before the menu is
            // visible. Observe visibility instead of assuming the first timer
            // callback happens after the platform has shown the popup.
            QTimer popupObserver;popupObserver.setInterval(10);
            connect(&popupObserver,&QTimer::timeout,&window,[&]{
                if(!jobs->menu()->isVisible())return;
                opened=true;activated=jobs->isChecked()&&savedJob(window,1)->isChecked();popupObserver.stop();jobs->menu()->close();
            });
            popupObserver.start();QTimer::singleShot(5000,jobs->menu(),&QMenu::close);
            QTest::mouseClick(jobs,Qt::LeftButton);QTRY_VERIFY_WITH_TIMEOUT(opened,5000);QVERIFY(activated);QCOMPARE(window.filterModel()->rowCount(),1);
            window.findChild<QPushButton*>("statusAll")->click();jump->setChecked(true);
            window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),2);
            QVERIFY(jobs->isChecked());QVERIFY(savedJob(window,1)->isChecked());
        }
        MainWindow restored;QVERIFY(restored.findChild<QCheckBox*>("jumpToJobTab")->isChecked());
    }
    void wheelControlsAndJobNavigation() {
        appSettings().clear();
        QJsonArray jobs;for(int i=1;i<=3;++i)jobs.append(QJsonObject{{"number",QString::number(i)},{"files",QJsonArray{}}});
        QFile history(configDirectory()+"/jobs.json");QVERIFY(history.open(QIODevice::WriteOnly));
        history.write(QJsonDocument(QJsonObject{{"jobs",jobs},{"viewedJob","2"}}).toJson());history.close();
        appSettings().setValue("controls/loadPreviousJobs",true);
        {
            MainWindow window;window.show();window.findChild<QComboBox*>("rawMode")->setCurrentIndex(2);
            auto wheel=[](QWidget* control,int delta,int pixels=0){const QPointF local=control->rect().center();QWheelEvent event(local,control->mapToGlobal(local.toPoint()),QPoint(0,pixels),QPoint(0,delta),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);QApplication::sendEvent(control,&event);};
            auto* enabled=window.findChild<QCheckBox*>("wheelChanges");
            auto* target=window.findChild<QSlider*>("rawTargetNitsSlider");auto* shoulder=window.findChild<QSlider*>("rawShoulderSlider");
            enabled->setChecked(false);wheel(target,120);wheel(shoulder,120);
            QCOMPARE(target->value(),1500);QCOMPARE(shoulder->value(),50);
            enabled->setChecked(true);wheel(target,120);wheel(shoulder,120);
            QVERIFY(target->value()>1500);QVERIFY(shoulder->value()>50);
            auto* button=window.findChild<QToolButton*>("statusJob");
            for(bool allow:{false,true}) {
                enabled->setChecked(allow);savedJob(window,2)->trigger();window.findChild<QPushButton*>("statusAll")->click();
                wheel(button,-120);QVERIFY(button->isChecked());QVERIFY(savedJob(window,1)->isChecked());
                wheel(button,120);QVERIFY(savedJob(window,2)->isChecked());
                wheel(button,120);QVERIFY(savedJob(window,3)->isChecked());
                wheel(button,120);QVERIFY(savedJob(window,0)->isChecked());
                wheel(button,120);QVERIFY(savedJob(window,0)->isChecked());
                wheel(button,-240);QVERIFY(savedJob(window,2)->isChecked());
                wheel(button,-60);QVERIFY(savedJob(window,2)->isChecked());
                wheel(button,-60);QVERIFY(savedJob(window,1)->isChecked());
                wheel(button,0,20);QVERIFY(savedJob(window,1)->isChecked());
                wheel(button,0,20);QVERIFY(savedJob(window,2)->isChecked());
            }
            QVERIFY(!window.findChild<QMenu*>("jobMenu")->isVisible());
        }
        appSettings().clear();QFile::remove(configDirectory()+"/jobs.json");
    }
    void jobFileListsAndRestore() {
        appSettings().clear();const auto a=makeImage(root("job-history"),"a.jpg",64,48,100),b=makeImage(root("job-history"),"b.jpg",64,48,100),c=makeImage(root("job-history"),"c.jpg",64,48,100);
        {
            MainWindow window;window.findChild<QCheckBox*>("jumpToJobTab")->setChecked(true);window.findChild<QCheckBox*>("loadPreviousJobs")->setChecked(true);window.show();window.addPaths({a,b});QTRY_COMPARE(window.catalog()->rowCount(),2);
            window.findChild<QCheckBox*>("renameConflicts")->setChecked(false);
            window.findChild<QLineEdit*>("outputDirectory")->setText(root("job-history-output"));QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
            window.findChild<QPushButton*>("selectAllImages")->click();
            auto* draftView=window.findChild<FileListView*>();bool drafted=false;
            QTimer::singleShot(0,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;auto* action=menu->findChild<QAction*>("sendSelectedToJob");drafted=action&&action->isEnabled();if(drafted){menu->setActiveAction(action);QTest::keyClick(menu,Qt::Key_Return);}else menu->close();});
            draftView->customContextMenuRequested(draftView->visualRect(window.filterModel()->index(0,0)).center());QVERIFY(drafted);
            window.findChild<QPushButton*>("deselectImages")->click();
            window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),1);
            auto* menu=window.findChild<QMenu*>("jobMenu");QCOMPARE(menu->actions().size(),2);QVERIFY(savedJob(window,1)->isChecked());QCOMPARE(savedJob(window,1)->text(),QString("#1 job-history (2/2/0/0)"));
            window.findChild<QPushButton*>("statusAll")->click();
            auto* view=window.findChild<FileListView*>();view->selectionModel()->select(window.filterModel()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
            window.findChild<QPushButton*>("convertSelected")->click();QTRY_COMPARE(done.count(),2);QVERIFY(savedJob(window,2)->isChecked());QCOMPARE(savedJob(window,2)->text(),QString("#2 job-history (0/1/1/0)"));
            window.addPaths({c});QTRY_COMPARE(window.catalog()->libraryCount(),3);
            auto single=[&](int row){bool chosen=false;QTimer::singleShot(0,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;auto* action=menu->findChild<QAction*>("convertImage");chosen=action&&action->isEnabled();if(chosen){menu->setActiveAction(action);QTest::keyClick(menu,Qt::Key_Return);}else menu->close();});view->customContextMenuRequested(view->visualRect(window.filterModel()->index(row,0)).center());return chosen;};
            QVERIFY(single(2));QTRY_COMPARE(done.count(),3);window.findChild<QPushButton*>("statusAll")->click();QVERIFY(single(1));QTRY_COMPARE(done.count(),4);
            QCOMPARE(menu->actions().size(),3);QVERIFY(savedJob(window,0)->isChecked());
            QVERIFY(chooseJob(window,0));QCOMPARE(window.filterModel()->rowCount(),2);
            QVERIFY(chooseJob(window,1));QCOMPARE(window.filterModel()->rowCount(),2);
            const auto selected=view->selectionModel()->selectedRows().size();
            QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::NoModifier,view->visualRect(window.filterModel()->index(0,0)).center());QCOMPARE(view->selectionModel()->selectedRows().size(),1);QCOMPARE(selected,0);
            window.findChild<QPushButton*>("statusRemember")->click();window.findChild<QPushButton*>("statusSelected")->click();QVERIFY(savedJob(window,1)->isChecked());
            QFile file(configDirectory()+"/jobs.json");QVERIFY(file.open(QIODevice::ReadOnly));const auto json=QJsonDocument::fromJson(file.readAll()).object();QCOMPARE(json.value("jobs").toArray().size(),2);QCOMPARE(json.value("temporary").toArray().size(),2);
        }
        MainWindow restored;restored.show();QTest::qWait(60);QCOMPARE(restored.catalog()->rowCount(),0);QVERIFY(!restored.queue()->busy());
        QCOMPARE(restored.findChild<QMenu*>("jobMenu")->actions().size(),3);QVERIFY(savedJob(restored,1)->isChecked());
        QVERIFY(chooseJob(restored,1));QTRY_COMPARE(restored.filterModel()->rowCount(),2);QCOMPARE(restored.catalog()->rowCount(),2);
        QVERIFY(chooseJob(restored,2));QCOMPARE(restored.filterModel()->rowCount(),1);QCOMPARE(restored.filterModel()->index(0,0).data(Catalog::PathRole).toString(),a);
        QSignalSpy rerun(restored.queue(),&ConversionQueue::batchFinished);
        restored.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(rerun.count(),1);
        QVERIFY(savedJob(restored,2)->isChecked());QVERIFY(!savedJob(restored,3));
        QCOMPARE(restored.findChild<QMenu*>("jobMenu")->actions().size(),3);QCOMPARE(restored.filterModel()->rowCount(),1);
    }
    void jobContextAddsFilesToAll() {
        appSettings().clear();
        const auto directory=root("job-context");
        const auto a=makeImage(directory,"a.jpg",64,48,100);
        const auto b=makeImage(directory,"b.jpg",64,48,100);
        const auto c=makeImage(directory,"c.jpg",64,48,100);
        const QJsonObject job{{"number","1"},{"files",QJsonArray{a,b}}};
        QFile history(configDirectory()+"/jobs.json");
        QVERIFY(history.open(QIODevice::WriteOnly));
        QVERIFY(history.write(QJsonDocument(QJsonObject{{"jobs",QJsonArray{job}}}).toJson())>0);
        history.close();
        appSettings().setValue("controls/loadPreviousJobs",true);

        MainWindow window;window.show();window.addPaths({c});
        auto* view=window.findChild<FileListView*>();
        auto* model=window.filterModel();
        auto* selection=view->selectionModel();
        QTRY_COMPARE(model->rowCount(),1);
        selection->select(model->index(0,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
        QVERIFY(chooseJob(window,1));
        QTRY_COMPARE(model->rowCount(),2);
        selection->select(QItemSelection(model->index(0,0),model->index(1,0)),QItemSelectionModel::Select|QItemSelectionModel::Rows);

        auto invokeAction=[&] {
            bool found=false;
            QTimer::singleShot(0,&window,[&]{
                auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if(!menu)return;
                auto* action=menu->findChild<QAction*>("addToImageList");
                found=action&&action->isEnabled();
                if(found){
                    const auto actions=menu->actions();
                    const auto reset=actions.indexOf(menu->findChild<QAction*>("resetFilters"));
                    found=reset>=0&&actions.value(reset+1)==action&&
                        actions.value(reset+2)==menu->findChild<QAction*>("sendSelectedToJob");
                }
                if(found){menu->setActiveAction(action);QTest::keyClick(menu,Qt::Key_Return);}
                else menu->close();
            });
            view->customContextMenuRequested(view->visualRect(model->index(0,0)).center());
            return found;
        };
        QVERIFY(invokeAction());
        QVERIFY(window.findChild<QPushButton*>("statusAll")->isChecked());
        QCOMPARE(model->rowCount(),3);
        QCOMPARE(window.catalog()->rowCount(),3);
        QSet<QString> paths;
        for(const auto& index:selection->selectedRows())paths.insert(index.data(Catalog::PathRole).toString());
        QCOMPARE(paths,(QSet<QString>{a,b,c}));
        QVERIFY(!invokeAction());
        QVERIFY(chooseJob(window,1));
        QCOMPARE(model->rowCount(),2);
    }
    void jobCreationMetadata() {
        appSettings().clear();appSettings().setValue("jobs/nextNumber",30);
        const auto a=makeImage(root("pragmata"),"a.jpg",64,48,100),b=makeImage(root("pragmata"),"b.jpg",64,48,100);
        QString created;
        {
            MainWindow window;window.findChild<QCheckBox*>("loadPreviousJobs")->setChecked(true);window.show();window.addPaths({a,b});QTRY_COMPARE(window.catalog()->rowCount(),2);
            window.findChild<QLineEdit*>("outputDirectory")->setText(root("job-metadata-output"));
            const auto before=QDateTime::currentDateTimeUtc();QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
            window.findChild<QPushButton*>("convertVisible")->click();
            const auto initial=savedJobJson(30);QCOMPARE(initial.value("name").toString(),QString("pragmata"));created=initial.value("createdAt").toString();
            const auto date=QDateTime::fromString(created,Qt::ISODateWithMs);QVERIFY(date.isValid());QVERIFY(created.endsWith('Z'));QVERIFY(date>=before&&date<=QDateTime::currentDateTimeUtc());
            QTRY_COMPARE(done.count(),1);QCOMPARE(savedJob(window,30)->text(),QString("#30 pragmata (2/2/0/0)"));
            QVERIFY(!savedJob(window,30)->text().contains(created));
        }
        {
            MainWindow restored;restored.show();QVERIFY(savedJob(restored,30));QCOMPARE(savedJob(restored,30)->text(),QString("#30 pragmata (2/2/0/0)"));
            QVERIFY(chooseJob(restored,30));QCOMPARE(savedJobJson(30).value("createdAt").toString(),created);
        }
    }
    void boundedScrollingJobAndFullTargetList() {
        appSettings().clear();appSettings().setValue("controls/loadPreviousJobs",true);
        const auto path=makeImage(temp_.path()+"/pragmata "+QString(120,'W'),"long.jpg",64,48,100);
        QJsonObject job;job.insert("number","30");job.insert("files",QJsonArray{path});
        QJsonObject history;history.insert("jobs",QJsonArray{job});
        QFile file(configDirectory()+"/jobs.json");QVERIFY(file.open(QIODevice::WriteOnly));file.write(QJsonDocument(history).toJson());file.close();
        MainWindow window;window.show();QVERIFY(chooseJob(window,30));
        auto* button=window.findChild<QToolButton*>("statusJob");auto* cancel=window.findChild<QPushButton*>("cancelJob");
        auto* targets=window.findChild<QListWidget*>("conversionTargets");auto* theme=window.findChild<QComboBox*>("theme");
        QVERIFY(button);QVERIFY(cancel);QVERIFY(targets);QVERIFY(theme);
        const auto gainTargets=targets->findItems("JXL · gain map",Qt::MatchExactly);
        QCOMPARE(gainTargets.size(),1);
        auto* gainTarget=gainTargets.front();
        QCOMPARE(gainTarget->data(Qt::UserRole).toInt(),int(jxrc::Target::jxl_gainmap));
        auto* mode=window.findChild<QComboBox*>("conversionMode");QVERIFY(mode);
        mode->setCurrentIndex(0);QVERIFY(!(gainTarget->flags()&Qt::ItemIsEnabled));
        mode->setCurrentIndex(1);QVERIFY(gainTarget->flags()&Qt::ItemIsEnabled);
        auto* animationFormat=window.findChild<QComboBox*>("animationFormat");QVERIFY(animationFormat);
        QCOMPARE(animationFormat->findText(gainTarget->text()),-1);
        for(int index=0;index<theme->count();++index) {
            theme->setCurrentIndex(index);
            for(int width:{980,1440}) {
                window.resize(width,900);QTest::qWait(30);
                QVERIFY(button->width()<=3*cancel->width());QCOMPARE(button->height(),cancel->height());
                QVERIFY(button->sizeHint().width()<=3*cancel->width());
                QCOMPARE(targets->count(),16);QCOMPARE(targets->verticalScrollBar()->maximum(),0);
                QVERIFY(targets->viewport()->rect().contains(targets->visualItemRect(targets->item(targets->count()-1))));
            }
        }
        const auto labelFont=button->font();const auto first=button->grab().toImage();
        QTRY_VERIFY(button->grab().toImage()!=first);
        window.findChild<QPushButton*>("statusAll")->click();QTRY_COMPARE(button->text(),QString("Jobs"));
        QTRY_VERIFY(button->width()<3*cancel->sizeHint().width());
        QTest::qWait(150);
        QCOMPARE(button->font(),labelFont);
        const auto shortLabel=button->grab().toImage();QTest::qWait(100);QCOMPARE(button->grab().toImage(),shortLabel);
        QVERIFY(savedJob(window,30)->text().contains(QString(120,'W')));
    }
    void jobStartupPreferencesAndClear() {
        appSettings().clear();const auto directory=root("job-startup");const auto a=makeImage(directory,"a.jpg",64,48,100),b=makeImage(directory,"b.jpg",64,48,100);
        QJsonObject job;job.insert("number","7");job.insert("files",QJsonArray{a,b});QJsonObject jobs;jobs.insert("jobs",QJsonArray{job});jobs.insert("temporary",QJsonArray{b});jobs.insert("viewedJob","7");
        const auto saved=QJsonDocument(jobs).toJson();QFile file(configDirectory()+"/jobs.json");QVERIFY(file.open(QIODevice::WriteOnly));file.write(saved);file.close();
        QJsonObject history;history.insert("folders",QJsonArray{directory});history.insert("files",QJsonArray{a});history.insert("lastFiles",QJsonArray{a});QFile recent(configDirectory()+"/history.json");QVERIFY(recent.open(QIODevice::WriteOnly));recent.write(QJsonDocument(history).toJson());recent.close();
        appSettings().setValue("jobs/nextNumber",12);
        {
            MainWindow window;window.show();QTest::qWait(80);QCOMPARE(window.catalog()->rowCount(),0);
            QVERIFY(!window.findChild<QCheckBox*>("loadLastFolder")->isChecked());QVERIFY(!window.findChild<QCheckBox*>("loadLastFiles")->isChecked());QVERIFY(!window.findChild<QCheckBox*>("loadPreviousJobs")->isChecked());
            QCOMPARE(window.findChild<QMenu*>("jobMenu")->actions().size(),1);QCOMPARE(window.findChild<QToolButton*>("statusJob")->text(),QString("Jobs"));
            auto* icon=window.findChild<QPushButton*>("openQueueOutputFolder");auto* all=window.findChild<QPushButton*>("convertVisible");auto* selected=window.findChild<QPushButton*>("convertSelected");QVERIFY(icon->x()<all->x());QVERIFY(all->x()<selected->x());
        }
        QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),saved);file.close();
        appSettings().setValue("controls/loadPreviousJobs",true);
        {
            MainWindow window;window.show();QTest::qWait(80);QCOMPARE(window.catalog()->rowCount(),0);QVERIFY(window.findChild<QCheckBox*>("loadPreviousJobs")->isChecked());
            QCOMPARE(window.findChild<QMenu*>("jobMenu")->actions().size(),2);QVERIFY(chooseJob(window,7));QTRY_COMPARE(window.catalog()->rowCount(),2);
            window.findChild<QPushButton*>("statusAll")->click();QCOMPARE(window.findChild<QToolButton*>("statusJob")->text(),QString("Jobs"));
            window.findChild<QLineEdit*>("outputDirectory")->setText(root("job-startup-output"));QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
            window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),1);QVERIFY(savedJob(window,12));QCOMPARE(appSettings().value("jobs/nextNumber").toLongLong(),13);
            window.findChild<QAction*>("clearJobs")->trigger();QCOMPARE(window.findChild<QMenu*>("jobMenu")->actions().size(),1);QCOMPARE(window.catalog()->libraryCount(),2);QCOMPARE(appSettings().value("jobs/nextNumber").toLongLong(),1);
            QCOMPARE(window.findChild<QToolButton*>("statusJob")->text(),QString("Jobs"));
            window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),2);QVERIFY(savedJob(window,1));QVERIFY(!savedJob(window,12));
            window.findChild<QCheckBox*>("loadPreviousJobs")->setChecked(false);
        }
        {
            MainWindow window;window.show();QTest::qWait(80);QCOMPARE(window.catalog()->rowCount(),0);QCOMPARE(window.findChild<QMenu*>("jobMenu")->actions().size(),1);
            window.addPaths({a});QTRY_COMPARE(window.catalog()->rowCount(),1);QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),1);QVERIFY(savedJob(window,2));QVERIFY(!savedJob(window,1));
        }
    }
    void selectAllRememberAndTabClear() {
        appSettings().clear();MainWindow window;window.show();
        const auto a=makeImage(root("bulk-remember"),"a.jpg",32,24,100),b=makeImage(root("bulk-remember"),"b.jpg",32,24,100),c=makeImage(root("bulk-remember"),"c.jpg",32,24,100);
        window.addPaths({a,b,c});QTRY_COMPARE(window.catalog()->rowCount(),3);auto* view=window.findChild<FileListView*>();auto* model=window.filterModel();
        auto tab=[&](const char* name){if(QString::fromLatin1(name)=="statusJob")chooseJob(window,0);else window.findChild<QAbstractButton*>(name)->click();};
        window.findChild<QPushButton*>("selectAllImages")->click();tab("statusRemember");QCOMPARE(model->rowCount(),0);
        tab("statusAll");window.findChild<QPushButton*>("deselectImages")->click();view->setFocus();QTest::keyClick(view,Qt::Key_A,Qt::ControlModifier);QCOMPARE(view->selectionModel()->selectedRows().size(),3);tab("statusRemember");QCOMPARE(model->rowCount(),0);
        tab("statusAll");window.findChild<QPushButton*>("deselectImages")->click();view->selectAll();tab("statusRemember");QCOMPARE(model->rowCount(),0);
        tab("statusAll");window.findChild<QPushButton*>("deselectImages")->click();
        QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::NoModifier,view->visualRect(model->index(0,0)).center());
        QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::ControlModifier,view->visualRect(model->index(1,0)).center());tab("statusRemember");QCOMPARE(model->rowCount(),2);
        QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::ControlModifier,view->visualRect(model->index(0,0)).center());tab("statusSelected");QCOMPARE(model->rowCount(),1);
        window.findChild<QPushButton*>("clearLibrary")->click();QCOMPARE(model->rowCount(),0);QCOMPARE(window.catalog()->rowCount(),3);
        tab("statusRemember");window.findChild<QPushButton*>("clearLibrary")->click();QCOMPARE(model->rowCount(),0);QCOMPARE(window.catalog()->rowCount(),3);
        window.catalog()->addOutputArtifacts({b});window.catalog()->setStatus(c,"Failed");tab("statusFinished");window.findChild<QPushButton*>("clearLibrary")->click();QCOMPARE(window.catalog()->rowCount(),3);
        tab("statusFailed");QCOMPARE(model->rowCount(),1);QCOMPARE(model->index(0,0).data(Catalog::PathRole).toString(),c);
    }
    void jobFoldersRunningAndSnapshot() {
        appSettings().clear();MainWindow window;window.findChild<QCheckBox*>("jumpToJobTab")->setChecked(true);window.show();
        const auto a=makeImage(root("job-folders"),"a.jpg",64,48,100),b=makeImage(root("job-folders"),"b.jpg",64,48,100);
        window.addPaths({a,b});QTRY_COMPARE(window.catalog()->rowCount(),2);
        const auto output=root("job-folders-output");window.findChild<QLineEdit*>("outputDirectory")->setText(output);
        window.findChild<QSpinBox*>("parallelJobs")->setValue(1);window.findChild<QCheckBox*>("jobSubfolders")->setChecked(true);window.findChild<QCheckBox*>("dateSubfolders")->setChecked(true);
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);window.findChild<QPushButton*>("convertVisible")->click();
        auto* jobButton=window.findChild<QToolButton*>("statusJob");QVERIFY(jobButton->isChecked());QVERIFY(jobButton->menu());QCOMPARE(jobButton->popupMode(),QToolButton::InstantPopup);QCOMPARE(jobButton->popupMode(),window.findChild<QToolButton*>("recentFolders")->popupMode());QCOMPARE(jobButton->height(),window.findChild<QPushButton*>("runningJob")->height());QCOMPARE(window.findChild<QPushButton*>("clearLibrary")->text(),QString("Clear"));QVERIFY(!window.findChild<QPushButton*>("clearLibrary")->isEnabled());QVERIFY(window.findChild<QPushButton*>("cancelJob")->isVisible());QVERIFY(jobButton->text().endsWith("*"));QVERIFY(savedJob(window,1)->text().endsWith("*"));
        window.findChild<QPushButton*>("statusAll")->click();QVERIFY(!window.findChild<QPushButton*>("cancelJob")->isVisible());QVERIFY(savedJob(window,1)->text().endsWith("*"));window.findChild<QPushButton*>("runningJob")->click();QVERIFY(jobButton->isChecked());QVERIFY(savedJob(window,1)->isChecked());
        // UI edits after submission must not move the pending output.
        window.findChild<QLineEdit*>("outputDirectory")->setText(root("different-job-output"));window.findChild<QCheckBox*>("jobSubfolders")->setChecked(false);
        QTRY_COMPARE(done.count(),1);const auto folder=output+"/"+outputDateFolder()+"/Quick-Job-1";
        QVERIFY(QFileInfo::exists(folder+"/a_high_sdr_tm.avif"));QVERIFY(QFileInfo::exists(folder+"/b_high_sdr_tm.avif"));QVERIFY(!QFileInfo::exists(root("different-job-output")+"/b_high_sdr_tm.avif"));
        QCOMPARE(jobButton->text(),QString("#1 job-folders (2/2/0/0)"));QVERIFY(!savedJob(window,1)->text().endsWith("*"));QVERIFY(window.findChild<QPushButton*>("cancelJob")->x()<jobButton->x());QCOMPARE(savedJob(window,1)->text(),jobButton->text());
        FolderReceiver receiver;QDesktopServices::setUrlHandler("file",&receiver,"open");auto restore=qScopeGuard([]{QDesktopServices::unsetUrlHandler("file");});
        auto* icon=window.findChild<QPushButton*>("openQueueOutputFolder");QVERIFY(icon);QVERIFY(!icon->icon().isNull());icon->click();QCOMPARE(receiver.opened.toLocalFile(),folder);
        QTest::mouseMove(jobButton,jobButton->rect().center());QTest::qWait(450);QVERIFY(!window.findChild<QMenu*>("jobMenu")->isVisible());
        QSignalSpy opened(jobButton->menu(),&QMenu::aboutToShow);QTimer::singleShot(100,jobButton->menu(),&QMenu::close);QTest::mouseClick(jobButton,Qt::LeftButton);QTRY_COMPARE(opened.count(),1);QTRY_VERIFY(!jobButton->menu()->isVisible());
    }
    void openCompletedOutputSubfolders() {
        appSettings().clear();MainWindow window;window.show();
        QStringList files;for(int i=0;i<5;++i)files.append(makeImage(root("open-completed/input"),QString::number(i)+".jpg",32,24,100));
        window.addPaths(files);QTRY_COMPARE(window.catalog()->rowCount(),5);
        window.findChild<QCheckBox*>("jumpToJobTab")->setChecked(false);
        const auto destination=root("open-completed/output");
        for(const auto* name:{"parentSubfolders","dateSubfolders","jobSubfolders","formatSubfolders","convertedSubfolder"})window.findChild<QCheckBox*>(name)->setChecked(true);
        FolderReceiver receiver;QDesktopServices::setUrlHandler("file",&receiver,"open");auto restore=qScopeGuard([]{QDesktopServices::unsetUrlHandler("file");});
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);int batch=0;
        for(bool original:{false,true})for(bool flatten:{false,true}) {
            window.findChild<QPushButton*>("statusAll")->click();
            window.findChild<QLineEdit*>("outputDirectory")->setText(destination);
            window.findChild<QCheckBox*>("saveToSourceFolder")->setChecked(original);
            window.findChild<QCheckBox*>("flattenSubfolders")->setChecked(flatten);
            OutputLayout layout;layout.parent_subfolders=!original;layout.date_subfolder=outputDateFolder();layout.format_subfolders=true;
            layout.job_subfolder="Job-"+QString::number(++batch);layout.flatten_subfolders=flatten;layout.source_folder=original;
            const auto expected=outputFolder(files.first(),destination,jxrc::Target::avif,layout);
            window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),batch);QCOMPARE(done.last()[1].toInt(),0);
            QVERIFY(QFileInfo::exists(expected+"/0_high_sdr_tm.avif"));
            // Later edits cannot redirect Open folder away from completed output.
            window.findChild<QLineEdit*>("outputDirectory")->setText(root("open-completed/changed"));
            window.findChild<QPushButton*>("openQueueOutputFolder")->click();QCOMPARE(receiver.opened.toLocalFile(),expected);
            QVERIFY(chooseJob(window,batch));window.findChild<QPushButton*>("openQueueOutputFolder")->click();QCOMPARE(receiver.opened.toLocalFile(),expected);
        }
    }
    void independentJobSelectionsAndConvertSelected() {
        appSettings().clear();MainWindow window;window.show();
        const auto directory=root("job-selections"),output=root("job-selection-output");
        QStringList files;for(int i=0;i<5;++i)files.append(makeImage(directory,QString::number(i)+".jpg",64,48,100));
        window.addPaths(files);QTRY_COMPARE(window.catalog()->rowCount(),5);
        window.findChild<QLineEdit*>("outputDirectory")->setText(output);
        window.findChild<QCheckBox*>("jumpToJobTab")->setChecked(false);
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
        window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),1);
        QVERIFY(savedJob(window,1));QVERIFY(!savedJobJson(1).value("quick").toBool());
        QVERIFY(chooseJob(window,1));
        const auto created=savedJobJson(1).value("createdAt");
        auto* view=window.findChild<FileListView*>();auto* selection=view->selectionModel();
        selection->select(window.filterModel()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
        const auto selected=selection->selectedRows()[0].data(Catalog::PathRole).toString();
        const auto count=window.findChild<QMenu*>("jobMenu")->actions().size();
        window.findChild<QPushButton*>("convertSelected")->click();QTRY_COMPARE(done.count(),2);
        QVERIFY(savedJob(window,1)->isChecked());QVERIFY(!savedJob(window,2));
        QCOMPARE(window.findChild<QMenu*>("jobMenu")->actions().size(),count);
        QCOMPARE(window.filterModel()->rowCount(),5);QCOMPARE(selection->selectedRows().size(),1);
        QCOMPARE(selection->selectedRows()[0].data(Catalog::PathRole).toString(),selected);
        QCOMPARE(savedJobJson(1).value("createdAt"),created);
        QCOMPARE(savedJobJson(1).value("files").toArray().size(),5);
        window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),3);
        QVERIFY(savedJob(window,1)->isChecked());QVERIFY(!savedJob(window,2));
        QCOMPARE(window.findChild<QMenu*>("jobMenu")->actions().size(),count);
        QCOMPARE(window.filterModel()->rowCount(),5);QCOMPARE(selection->selectedRows().size(),1);
        QCOMPARE(savedJobJson(1).value("createdAt"),created);
        QCOMPARE(appSettings().value("jobs/nextNumber").toLongLong(),qint64(2));
        window.findChild<QPushButton*>("statusAll")->click();QVERIFY(chooseJob(window,1));
        QCOMPARE(window.filterModel()->rowCount(),5);
    }
    void convertAllQuickJobBoundary() {
        appSettings().clear();MainWindow window;window.show();
        QStringList files;for(int i=0;i<5;++i)files.append(makeImage(root("all-quick"),QString::number(i)+".jpg",64,48,100));
        window.addPaths(files);QTRY_COMPARE(window.catalog()->rowCount(),5);
        window.findChild<QLineEdit*>("outputDirectory")->setText(root("all-quick-output"));
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
        auto* filter=window.findChild<QLineEdit*>("instantFilter");filter->setText("0.jpg");
        QTRY_COMPARE(window.filterModel()->rowCount(),1);
        auto* convert=window.findChild<QPushButton*>("convertVisible");convert->click();QTRY_COMPARE(done.count(),1);
        QVERIFY(savedJobJson(1).value("quick").toBool());
        filter->setText("1.jpg");convert->click();QTRY_COMPARE(done.count(),2);
        QCOMPARE(savedJobJson(1).value("files").toArray().size(),2);QVERIFY(!savedJob(window,2));
        filter->clear();QTRY_COMPARE(window.filterModel()->rowCount(),5);
        convert->click();QTRY_COMPARE(done.count(),3);
        QVERIFY(savedJob(window,2));QVERIFY(!savedJobJson(2).value("quick").toBool());
    }
    void jobCountsAcrossOutputsAndRestore() {
        appSettings().clear();const auto file=makeImage(root("job-counts"),"photo.jpg",64,48,100);
        QJsonObject outputs;
        for(const auto& state:{QString("Failed"),QString("Cancelled")}){QJsonObject output;output.insert("input",file);output.insert("state",state);outputs.insert(root("job-counts")+"/"+state,output);}
        QJsonObject job;job.insert("number","3");job.insert("files",QJsonArray{file});job.insert("outputs",outputs);
        QJsonObject json;json.insert("jobs",QJsonArray{job});json.insert("viewedJob","3");QFile history(configDirectory()+"/jobs.json");QVERIFY(history.open(QIODevice::WriteOnly));history.write(QJsonDocument(json).toJson());history.close();
        appSettings().setValue("controls/loadPreviousJobs",true);MainWindow window;window.show();QCOMPARE(window.catalog()->rowCount(),0);QVERIFY(chooseJob(window,3));QTRY_COMPARE(window.catalog()->rowCount(),1);
        QCOMPARE(savedJob(window,3)->text(),QString("#3 job-counts (0/1/0/1)"));
        QCOMPARE(window.findChild<QToolButton*>("statusJob")->text(),savedJob(window,3)->text());QVERIFY(!window.queue()->busy());
    }
    void numberedJobCancellationAndOptionsSnapshot() {
        QSemaphore gate;QVector<Job> converted;
        ConversionQueue queue(nullptr,[&](const std::filesystem::path& input,const std::filesystem::path& output,const jxrc::Options& options){if(input.filename()=="a")gate.acquire();converted.append({QString::fromStdString(input.string()),QString::fromStdString(output.string()),options});return jxrc::Result{};});
        jxrc::Options first;first.quality.codec_quality=42;first.exposure=1.5f;Job a{"a",root("snapshots/a"),first,1},b{"b",root("snapshots/b"),first,1};
        QSignalSpy done(&queue,&ConversionQueue::batchFinished),outputs(&queue,&ConversionQueue::outputFinished);
        queue.start({a,b},1,4);jxrc::Options second;second.quality.codec_quality=17;second.exposure=-2;Job c{"c",root("snapshots/c"),second,2};queue.enqueue({c},3,9);
        auto promote=b;promote.batch=0;queue.enqueueNext({promote},1,4);const bool pending=queue.hasPendingBatch(0);queue.cancelBatch(0);
        a.options.quality.codec_quality=99;c.options.exposure=8;c.output="changed";gate.release();
        QVERIFY(pending);QVERIFY(!queue.hasPendingBatch(0));QVERIFY(queue.hasPendingBatch(2));QTRY_COMPARE(done.count(),1);
        QCOMPARE(done[0][0].toInt(),2);QCOMPARE(done[0][2].toInt(),1);QCOMPARE(converted.size(),2);
        QCOMPARE(converted[0].options.quality.codec_quality,42);QCOMPARE(converted[0].options.exposure,1.5f);QCOMPARE(converted[1].options.quality.codec_quality,17);QCOMPARE(converted[1].options.exposure,-2.f);QCOMPARE(converted[1].output,root("snapshots/c"));
        QCOMPARE(converted[0].options.threads,4u);QCOMPARE(converted[1].options.threads,3u);
        bool owner=false,alias=false;for(const auto& value:outputs)if(value[3].toString()=="Cancelled"){owner|=value[0].toLongLong()==1;alias|=value[0].toLongLong()==0;}QVERIFY(owner);QVERIFY(alias);
    }
    void runningJobFlagsAndSharedPriorityOutput() {
        QSemaphore gate;ConversionQueue queue(nullptr,[&](const std::filesystem::path&,const std::filesystem::path&,const jxrc::Options&){gate.acquire();return jxrc::Result{};});
        const Job a{"a",root("running-flags/a"),{},1},b{"b",root("running-flags/b"),{},2},c{"c",root("running-flags/c"),{},3};
        QSignalSpy done(&queue,&ConversionQueue::batchFinished);queue.start({a,b,c},2,2);
        const bool first=queue.hasRunningBatch(1),second=queue.hasRunningBatch(2),pending=queue.hasRunningBatch(3);
        auto single=a;single.batch=0;queue.enqueueNext({single},2,2);const bool promoted=queue.hasRunningBatch(0);gate.release(3);
        QVERIFY(first);QVERIFY(second);QVERIFY(!pending);QVERIFY(promoted);QCOMPARE(queue.total(),3);QTRY_COMPARE(done.count(),1);
        for(qint64 number=0;number<4;++number)QVERIFY(!queue.hasRunningBatch(number));
    }
    void sendSelectedJobAndCancelJobButton() {
        appSettings().clear();MainWindow window;window.show();
        const auto directory=root("send-job");QStringList files;for(int i=0;i<3;++i)files.append(makeImage(directory,QString::number(i)+".jpg",64,48,100));
        window.addPaths(files);QTRY_COMPARE(window.catalog()->rowCount(),3);window.findChild<QLineEdit*>("outputDirectory")->setText(root("send-job-output"));window.findChild<QSpinBox*>("parallelJobs")->setValue(1);
        window.findChild<QPushButton*>("selectAllImages")->click();auto* view=window.findChild<FileListView*>();bool chosen=false;
        QTimer::singleShot(0,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;auto* action=menu->findChild<QAction*>("sendSelectedToJob");chosen=action&&action->isEnabled();if(chosen){menu->setActiveAction(action);QTest::keyClick(menu,Qt::Key_Return);}else menu->close();});
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);view->customContextMenuRequested(view->visualRect(window.filterModel()->index(0,0)).center());QVERIFY(chosen);
        QVERIFY(savedJob(window,1)->isChecked());QVERIFY(window.findChild<QToolButton*>("statusJob")->isChecked());QCOMPARE(window.queue()->total(),0);QVERIFY(!window.queue()->busy());QCOMPARE(done.count(),0);QVERIFY(savedJob(window,1)->text().endsWith("(?)"));
        const auto draft=savedJobJson(1);QCOMPARE(draft.value("name").toString(),QString("send-job"));QVERIFY(QDateTime::fromString(draft.value("createdAt").toString(),Qt::ISODateWithMs).isValid());
        window.findChild<QPushButton*>("convertVisible")->click();QCOMPARE(window.queue()->total(),3);QVERIFY(savedJob(window,1)->isChecked());QVERIFY(!savedJob(window,1)->text().endsWith("(?)"));QVERIFY(!savedJob(window,2));
        QCOMPARE(savedJobJson(1).value("createdAt"),draft.value("createdAt"));
        auto* cancel=window.findChild<QPushButton*>("cancelJob");QCOMPARE(cancel->text(),QString("Cancel job"));QVERIFY(cancel->isEnabled());cancel->click();
        QTRY_COMPARE(done.count(),1);QCOMPARE(done[0][0].toInt(),1);QCOMPARE(done[0][2].toInt(),2);QCOMPARE(window.catalog()->libraryCount(),3);QCOMPARE(window.filterModel()->rowCount(),3);
    }
    void outputSubfolderRules() {
        appSettings().clear();
        const auto input=root("folder-rules/iphone/test.png"),destination=root("folder-rules/converted");
        jxrc::Options options;options.target=jxrc::Target::avif;
        OutputLayout layout;layout.parent_subfolders=true;
        QCOMPARE(QFileInfo(makeJobs({input},destination,options,layout).first().output).absolutePath(),destination+"/iphone");
        layout.date_subfolder=outputDateFolder();layout.job_subfolder="Job-3";layout.format_subfolders=true;
        const QStringList parts={"iphone",outputDateFolder(),"Job-3","avif"};
        QCOMPARE(outputFolder(input,destination,options.target,layout),destination+"/"+parts.join('/'));
        layout.flatten_subfolders=true;
        QCOMPARE(outputFolder(input,destination,options.target,layout),destination+"/"+parts.join('-'));
        layout.date_subfolder.clear();layout.format_subfolders=false;
        QCOMPARE(outputFolder(input,destination,options.target,layout),destination+"/iphone-Job-3");
        layout.source_folder=true;
        QCOMPARE(outputFolder(input,{},options.target,layout),QFileInfo(input).absolutePath()+"/Converted/Job-3");
        layout.job_subfolder="../escape";
        QVERIFY_EXCEPTION_THROWN(makeJobs({input},destination,options,layout),std::invalid_argument);
        {
            MainWindow window;
            auto* group=window.findChild<QGroupBox*>("outputDestination");
            const QStringList names={"convertedSubfolder","parentSubfolders","dateSubfolders","jobSubfolders","formatSubfolders","flattenSubfolders"};
            int previous=-1;
            for(const auto& name:names){auto* box=window.findChild<QCheckBox*>(name);QVERIFY(box);const int position=group->layout()->indexOf(box);QVERIFY(position>previous);previous=position;box->setChecked(true);}
        }
        MainWindow restored;
        QVERIFY(restored.findChild<QCheckBox*>("parentSubfolders")->isChecked());
        QVERIFY(restored.findChild<QCheckBox*>("flattenSubfolders")->isChecked());
        auto* parent=restored.findChild<QCheckBox*>("parentSubfolders");auto* original=restored.findChild<QCheckBox*>("saveToSourceFolder");
        auto* converted=restored.findChild<QCheckBox*>("convertedSubfolder");QVERIFY(converted->isChecked());QVERIFY(!converted->isEnabled());
        original->setChecked(true);QVERIFY(converted->isEnabled());QVERIFY(!parent->isEnabled());QVERIFY(parent->isChecked());
        original->setChecked(false);QVERIFY(!converted->isEnabled());QVERIFY(parent->isEnabled());QVERIFY(parent->isChecked());
    }
    void sessionQuickJobs() {
        appSettings().clear();appSettings().setValue("jobs/nextNumber",7);
        const auto directory=root("quick-input"),destination=root("quick-output");QStringList inputs;
        for(int i=0;i<5;++i)inputs.append(makeImage(i==3?root("quick-other"):directory,QString::number(i)+".jpg",64,48,100));
        QString quickCreated;
        {
            MainWindow window;window.show();window.addPaths(inputs);QTRY_COMPARE(window.catalog()->rowCount(),5);
            window.findChild<QLineEdit*>("outputDirectory")->setText(destination);window.findChild<QCheckBox*>("jobSubfolders")->setChecked(true);
            auto* view=window.findChild<FileListView*>();auto* selection=view->selectionModel();auto* model=window.filterModel();
            auto select=[&](int row){selection->select(model->index(row,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);};
            auto* convert=window.findChild<QPushButton*>("convertSelected");QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
            select(0);convert->click();QVERIFY(savedJob(window,7));QVERIFY(savedJob(window,7)->text().startsWith("#7"));
            quickCreated=savedJobJson(7).value("createdAt").toString();QVERIFY(QDateTime::fromString(quickCreated,Qt::ISODateWithMs).isValid());
            select(1);selection->select(model->index(2,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
            QVERIFY(convert->isEnabled());convert->click();QCOMPARE(window.findChild<QMenu*>("jobMenu")->actions().size(),2);
            QTRY_COMPARE(done.count(),1);QVERIFY(QFileInfo::exists(destination+"/Quick-Job-7/0_high_sdr_tm.avif"));QVERIFY(QFileInfo::exists(destination+"/Quick-Job-7/2_high_sdr_tm.avif"));
            QCOMPARE(savedJob(window,7)->text(),QString("#7 quick-input (3/3/0/0)"));QCOMPARE(appSettings().value("jobs/nextNumber").toInt(),8);
            window.findChild<QPushButton*>("selectAllImages")->click();convert->click();QTRY_COMPARE(done.count(),2);
            QVERIFY(savedJob(window,8));QVERIFY(savedJob(window,8)->text().startsWith("#8"));
            select(3);convert->click();QTRY_COMPARE(done.count(),3);
            QCOMPARE(savedJob(window,7)->text(),QString("#7 quick-input (4/4/0/0)"));QCOMPARE(appSettings().value("jobs/nextNumber").toInt(),9);
            QCOMPARE(savedJobJson(7).value("name").toString(),QString("quick-input"));QCOMPARE(savedJobJson(7).value("createdAt").toString(),quickCreated);
            window.findChild<QCheckBox*>("loadPreviousJobs")->setChecked(true);
        }
        {
            MainWindow window;window.show();QVERIFY(savedJob(window,7));QVERIFY(savedJob(window,7)->text().startsWith("#7"));
            QCOMPARE(savedJobJson(7).value("createdAt").toString(),quickCreated);
            window.addPaths(inputs);QTRY_COMPARE(window.catalog()->rowCount(),5);
            auto* view=window.findChild<FileListView*>();view->selectionModel()->select(window.filterModel()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
            QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);auto* convert=window.findChild<QPushButton*>("convertSelected");convert->click();QTRY_COMPARE(done.count(),1);
            QVERIFY(savedJob(window,9));QVERIFY(savedJob(window,9)->text().startsWith("#9"));
            window.findChild<QAction*>("clearJobs")->trigger();convert->click();QTRY_COMPARE(done.count(),2);
            QVERIFY(savedJob(window,1));QVERIFY(savedJob(window,1)->text().startsWith("#1"));
        }
    }
    void corruptImageDoesNotBlockBatch() {
        appSettings().clear();
        const auto directory=root("hundred-input"),destination=root("hundred-output");
        const auto original=makeImage(directory,"000.jpg",8,6,100);QStringList paths{original};
        for(int i=1;i<100;++i) {
            const auto path=directory+QString("/%1.").arg(i,3,10,QChar('0'))+(i==50?"heic":"jpg");
            if(i==50){QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));file.write("corrupt HEIC");}
            else QVERIFY(QFile::copy(original,path));
            paths.append(path);
        }
        MainWindow window;window.addPaths(paths);QTRY_COMPARE(window.catalog()->rowCount(),100);
        window.findChild<QLineEdit*>("outputDirectory")->setText(destination);
        window.findChild<QCheckBox*>("acceptSdr")->setChecked(true);
        auto* targets=window.findChild<QListWidget*>("conversionTargets");
        for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==int(jxrc::Target::png_hdr)?Qt::Checked:Qt::Unchecked);
        bool dialogShown=false;QTimer guard;guard.setInterval(5);
        connect(&guard,&QTimer::timeout,&window,[&]{if(auto* modal=QApplication::activeModalWidget()){dialogShown=true;modal->close();}});guard.start();
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
        window.findChild<QPushButton*>("convertVisible")->click();
        // Hidden, uncached sources must not be read on the click's UI stack.
        QCOMPARE(window.queue()->total(),0);
        window.findChild<QPushButton*>("cancelQueue")->click();
        QCOMPARE(window.queue()->total(),0);
        // A cancelled inspection must not start a batch when its callback arrives.
        window.findChild<QPushButton*>("convertVisible")->click();
        QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,30000);
        QVERIFY(!dialogShown);QCOMPARE(window.queue()->total(),100);
        QCOMPARE(done[0][0].toInt(),99);QCOMPARE(done[0][1].toInt(),1);
        const auto& failed=window.catalog()->record(50);QCOMPARE(failed.status,QString("Failed"));QVERIFY(!failed.error.isEmpty());
        QVERIFY(window.catalog()->index(50,Catalog::Status).data().toString().startsWith("Failed · "));
        QVERIFY(QFileInfo::exists(destination+"/000_sdr_tm.png"));QVERIFY(QFileInfo::exists(destination+"/099_sdr_tm.png"));
        QVERIFY(window.findChild<QProgressBar*>("conversionProgress")->text().contains("(100/100/0/1)"));
    }
    void cachedRoutingDoesNotReopenSource() {
        appSettings().clear();MainWindow window;
        const auto input=makeImage(root("cached-routing"),"input.jpg",8,6,100);
        window.catalog()->setBackgroundMetadata(true);window.addPaths({input});
        QTRY_COMPARE(window.catalog()->rowCount(),1);QTRY_VERIFY(!window.catalog()->record(0).transfer.isEmpty());
        window.findChild<QLineEdit*>("outputDirectory")->setText(root("cached-routing-output"));
        window.findChild<QCheckBox*>("acceptSdr")->setChecked(true);
        auto* targets=window.findChild<QListWidget*>("conversionTargets");
        for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==int(jxrc::Target::png_hdr)?Qt::Checked:Qt::Unchecked);
        QVERIFY(QFile::remove(input));QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
        window.findChild<QPushButton*>("convertVisible")->click();
        // Cached HDR/SDR metadata queues immediately, even if the file has gone.
        QCOMPARE(window.queue()->total(),1);QTRY_COMPARE(done.count(),1);
        QCOMPARE(done[0][1].toInt(),1);QCOMPARE(window.catalog()->record(0).status,QString("Failed"));
        QVERIFY(!window.catalog()->record(0).error.isEmpty());
    }
    void conversionSetupErrorsAreInline() {
        appSettings().clear();MainWindow window;
        const auto input=makeImage(root("setup-error"),"input.jpg",8,6,100);
        window.addPaths({input});QTRY_COMPARE(window.catalog()->rowCount(),1);
        window.findChild<QCheckBox*>("saveToSourceFolder")->setChecked(false);
        window.findChild<QLineEdit*>("outputDirectory")->clear();
        bool dialogShown=false;QTimer guard;guard.setInterval(5);
        connect(&guard,&QTimer::timeout,&window,[&]{if(auto* modal=QApplication::activeModalWidget()){dialogShown=true;modal->close();}});guard.start();
        window.findChild<QPushButton*>("convertVisible")->click();
        QVERIFY(!dialogShown);QCOMPARE(window.queue()->total(),0);
        QCOMPARE(window.catalog()->record(0).status,QString("Failed"));
        QVERIFY(window.catalog()->record(0).error.contains("Choose an output folder"));
    }
    void mixedSourceHdrTargets() {
        appSettings().clear();
        const auto directory=root("mixed-hdr-input"),destination=root("mixed-hdr-output");
        QDir().mkpath(directory);
        const auto sdr=directory+"/sdr.png";QImage image(32,24,QImage::Format_RGB32);image.fill(QColor(90,110,130));QVERIFY(image.save(sdr,"PNG"));
        auto convert=[&](const QString& name,jxrc::Target target){
            const auto output=directory+"/"+name;jxrc::Options options;options.target=target;options.mode=jxrc::Mode::process;
            jxrc::convert(std::filesystem::u8path(sdr.toStdString()),std::filesystem::u8path(output.toStdString()),options);return output;
        };
        const auto pq=convert("pq.png",jxrc::Target::png_hdr),hlg=convert("hlg.png",jxrc::Target::png_hlg);
        const auto sdrJxl=convert("sdr.jxl",jxrc::Target::jxl),linear=convert("linear.jxl",jxrc::Target::jxl_linear);
        QVERIFY(!hdrInput(sdr));QVERIFY(!hdrInput(sdrJxl));QVERIFY(hdrInput(pq));QVERIFY(hdrInput(hlg));
        QVERIFY(hdrInput(linear)); // SDR-range pixels still have a linear HDR encoding.
        const auto sdrAvif=convert("sdr.avif",jxrc::Target::avif),pqAvif=convert("pq.avif",jxrc::Target::avif_pq),hlgAvif=convert("hlg.avif",jxrc::Target::avif_hlg);
        const auto gainJpeg=convert("gain.jpg",jxrc::Target::jpeg_gainmap),gainAvif=convert("gain.avif",jxrc::Target::avif_gainmap);
        QVERIFY(!hdrInput(sdrAvif));QVERIFY(hdrInput(pqAvif));QVERIFY(hdrInput(hlgAvif));QVERIFY(hdrInput(gainJpeg));QVERIFY(hdrInput(gainAvif));
        for(const auto* extension:{"exr","hdr","rgbe","xyze","pic","pfm"}) {
            const auto path=directory+"/unopened."+extension;QVERIFY(supportedFile(path));QVERIFY(hdrInput(path));
        }
        // Classification uses only the PFM header, not a scan of its values.
        const auto pfm=directory+"/header-only.pfm";QFile pfmFile(pfm);QVERIFY(pfmFile.open(QIODevice::WriteOnly));pfmFile.write("PF\n2 2\n-1\n");pfmFile.close();QVERIFY(hdrInput(pfm));
        QVERIFY(hdrInput(directory+"/unopened.jxr"));QVERIFY(hdrInput(directory+"/unopened.dng"));
        MainWindow window;window.show();window.addPaths({sdr,pq,hlg,sdrJxl,linear});QTRY_COMPARE(window.catalog()->rowCount(),5);
        window.findChild<QLineEdit*>("outputDirectory")->setText(destination);
        auto* targets=window.findChild<QListWidget*>("conversionTargets");
        for(int i=0;i<targets->count();++i){const auto t=jxrc::Target(targets->item(i)->data(Qt::UserRole).toInt());targets->item(i)->setCheckState(t==jxrc::Target::png||t==jxrc::Target::png_hdr?Qt::Checked:Qt::Unchecked);}
        auto* accept=window.findChild<QCheckBox*>("acceptSdr");QVERIFY(!accept->isChecked());
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),1);
        QCOMPARE(window.queue()->total(),8);QCOMPARE(done[0][1].toInt(),0);
        QVERIFY(QFileInfo::exists(destination+"/sdr_sdr_tm.png"));QVERIFY(!QFileInfo::exists(destination+"/sdr_hdr.png"));
        QVERIFY(QFileInfo::exists(destination+"/pq_hdr.png"));QVERIFY(QFileInfo::exists(destination+"/hlg_hdr.png"));QVERIFY(QFileInfo::exists(destination+"/linear_hdr.png"));
        // Enabling the existing fallback alone still produces SDR equivalents
        // for SDR inputs, deduplicated against the explicit SDR target.
        accept->setChecked(true);window.findChild<QPushButton*>("statusAll")->click();window.findChild<QPushButton*>("convertVisible")->click();QTRY_COMPARE(done.count(),2);
        QCOMPARE(window.queue()->total(),8);QVERIFY(!QFileInfo::exists(destination+"/sdr_hdr.png"));
    }
    void popupButtonMetrics() {
        appSettings().clear();MainWindow window;window.show();QTest::qWait(20);
        for(const auto& pair:{qMakePair("thumbnailAspect","thumbnailFit"),qMakePair("statusJob","runningJob")}){
            auto* popup=window.findChild<QToolButton*>(pair.first);auto* neighbor=window.findChild<QPushButton*>(pair.second);
            const int height=neighbor->sizeHint().height();QCOMPARE(popup->sizeHint().height(),height);QCOMPARE(popup->height(),neighbor->height());
            const auto hint=popup->sizeHint();popup->setChecked(true);popup->setDown(true);QCOMPARE(popup->sizeHint(),hint);
            popup->setDown(false);popup->setChecked(false);QCOMPARE(popup->sizeHint(),hint);
        }
    }
    void collapsedQueueAndDateFolders() {
        appSettings().clear();
        MainWindow window;window.show();QTest::qWait(20);
        QVERIFY(window.options().keep_exif);
        QCOMPARE(window.options().raw.hdr_mode,jxrc::RawHdrMode::boost);
        auto* toggle=window.findChild<QPushButton*>("toggleOutput");
        auto* all=window.findChild<QPushButton*>("convertVisible");
        auto* selected=window.findChild<QPushButton*>("convertSelected");
        auto* stop=window.findChild<QPushButton*>("stopProgress");
        toggle->setChecked(false);
        QVERIFY(all->isVisible());QVERIFY(selected->isVisible());
        QVERIFY(!window.findChild<QLineEdit*>("outputDirectory")->isVisible());
        QVERIFY(!selected->isEnabled());QVERIFY(selected->property("noSelection").toBool());
        QVERIFY(!stop->isVisible());
        const QLocale previous;
        for(const auto& locale:{QLocale(QLocale::English,QLocale::UnitedStates),QLocale(QLocale::German,QLocale::Germany)}) {
            QLocale::setDefault(locale);
            auto expected=locale.toString(QDate::currentDate(),QLocale::ShortFormat);expected.replace('/','-');
            QCOMPARE(outputDateFolder(),expected);
            OutputLayout layout;layout.date_subfolder=outputDateFolder();layout.format_subfolders=true;
            jxrc::Options options;options.target=jxrc::Target::avif;
            const auto source=root("dated/source.jpg");
            const auto jobs=makeJobs({source},root("dated/output"),options,layout);
            QCOMPARE(QFileInfo(jobs.first().output).absolutePath(),root("dated/output")+"/"+expected+"/avif");
            layout.source_folder=true;
            QCOMPARE(QFileInfo(makeJobs({source},{},options,layout).first().output).absolutePath(),root("dated")+"/Converted/"+expected+"/avif");
        }
        QLocale::setDefault(previous);
        window.findChild<QCheckBox*>("dateSubfolders")->setChecked(true);
        const auto input=makeImage(root("queue-ui"),"source.jpg",32,24,100);
        QDir().mkpath(root("queue-ui/output"));
        jxrc::Options options;options.target=jxrc::Target::avif;
        QSignalSpy finished(window.queue(),&ConversionQueue::batchFinished);
        window.queue()->start(makeJobs({input,input},root("queue-ui/output"),options),1,1);
        QVERIFY(stop->isVisible());
        auto* cancel=window.findChild<QPushButton*>("cancelQueue");
        QVERIFY(cancel->isEnabled());QVERIFY(cancel->property("running").toBool());
        stop->click();QTRY_COMPARE(finished.count(),1);
        QCOMPARE(finished[0][2].toInt(),1);
        QVERIFY(!stop->isVisible());QVERIFY(!cancel->isEnabled());
    }
    void pixelExposureProgress() {
        appSettings().clear();
        {
            MainWindow window;auto* exposure=window.findChild<QDoubleSpinBox*>("exposure");auto* progress=window.findChild<QProgressBar*>("conversionProgress");QVERIFY(progress);
            auto* mode=window.findChild<QComboBox*>("conversionMode");mode->setCurrentIndex(1);
            window.findChild<QSpinBox*>("maxEdge")->setValue(2048);window.findChild<QCheckBox*>("srgbClamp")->setChecked(true);
            exposure->setValue(0);QVERIFY(!progress->format().contains("EV"));
            exposure->setValue(1);QVERIFY(progress->format().endsWith("(2048 px, sRGB, EV +1)"));
            exposure->setValue(-.3);QVERIFY(progress->format().endsWith("(2048 px, sRGB, EV -0.3)"));
            auto* automatic=window.findChild<QCheckBox*>("rawAutoExposure");automatic->setChecked(true);QVERIFY(progress->format().endsWith("EV -0.3, AE)"));
            automatic->setChecked(false);QVERIFY(!progress->format().contains("AE"));automatic->setChecked(true);
            mode->setCurrentIndex(0);QVERIFY(!progress->format().contains("EV"));QVERIFY(!progress->format().contains("AE"));
        }
        appSettings().clear();
    }
    void rawAutoExposureControls() {
        appSettings().clear();
        {
            MainWindow window;auto* automatic=window.findChild<QCheckBox*>("rawAutoExposure");QVERIFY(automatic);QVERIFY(!automatic->isChecked());
            auto* guard=window.findChild<QCheckBox*>("rawProtectHighlights");QVERIFY(guard);QVERIFY(guard->isChecked());QVERIFY(!guard->isEnabled());
            auto* form=qobject_cast<QFormLayout*>(automatic->parentWidget()->layout());QVERIFY(form);
            int autoRow=-1,lookRow=-1;QFormLayout::ItemRole role;
            form->getWidgetPosition(automatic,&autoRow,&role);form->getWidgetPosition(window.findChild<QCheckBox*>("rawCameraLook"),&lookRow,&role);QCOMPARE(lookRow,autoRow+2);
            auto* mode=window.findChild<QComboBox*>("conversionMode");mode->setCurrentIndex(1);automatic->setChecked(true);
            for(int rawMode:{0,1,2}){window.findChild<QComboBox*>("rawMode")->setCurrentIndex(rawMode);QVERIFY(automatic->isEnabled());QVERIFY(window.options().raw.auto_exposure);}
            QVERIFY(guard->isEnabled());guard->setChecked(false);QVERIFY(!window.options().raw.auto_exposure_protect_highlights);
            window.findChild<QDoubleSpinBox*>("rawExposure")->setValue(.7);QCOMPARE(window.options().raw.exposure,.7f);
            mode->setCurrentIndex(0);QVERIFY(!automatic->isEnabled());QVERIFY(!window.options().raw.auto_exposure);mode->setCurrentIndex(1);
        }
        {
            MainWindow restored;QVERIFY(restored.findChild<QCheckBox*>("rawAutoExposure")->isChecked());QVERIFY(!restored.findChild<QCheckBox*>("rawProtectHighlights")->isChecked());
            restored.findChild<QPushButton*>("resetRaw")->click();QVERIFY(!restored.findChild<QCheckBox*>("rawAutoExposure")->isChecked());QVERIFY(!restored.options().raw.auto_exposure);QVERIFY(restored.findChild<QCheckBox*>("rawProtectHighlights")->isChecked());
        }
        appSettings().clear();
    }
    void pngAndHlgOptions() {
        appSettings().clear();
        {
            MainWindow window;
            auto* automatic=window.findChild<QCheckBox*>("autoBitDepth");
            auto* depth=window.findChild<QComboBox*>("pngDepth");
            auto* preset=window.findChild<QComboBox*>("qualityPreset");
            QVERIFY(automatic&&depth&&preset);QVERIFY(automatic->isChecked());QVERIFY(!depth->isEnabled());
            automatic->setChecked(false);depth->setCurrentIndex(0);
            for(int i=0;i<5;++i){preset->setCurrentIndex(i);QVERIFY(!automatic->isChecked());QVERIFY(depth->isEnabled());QCOMPARE(window.options().quality.png_depth,8);}
            auto* mode=window.findChild<QComboBox*>("conversionMode");mode->setCurrentIndex(1);
            auto* targets=window.findChild<QListWidget*>("conversionTargets");QVERIFY(targets);
            for(auto target:{jxrc::Target::png,jxrc::Target::png_hdr,jxrc::Target::png_hlg,jxrc::Target::jxl_hlg,jxrc::Target::avif_hlg}) {
                for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==int(target)?Qt::Checked:Qt::Unchecked);
                QCOMPARE(window.options().target,target);QVERIFY(!window.options().quality.auto_bit_depth);QCOMPARE(window.options().quality.png_depth,8);
                const auto jobs=makeJobs({root("hlg-source.jxl")},root("hlg-output"),window.options());QCOMPARE(jobs.size(),1);
                if(target==jxrc::Target::png_hlg)QVERIFY(jobs.first().output.endsWith("hlg.png"));
                if(target==jxrc::Target::jxl_hlg)QVERIFY(jobs.first().output.endsWith("hlg.jxl"));
                if(target==jxrc::Target::avif_hlg)QVERIFY(jobs.first().output.endsWith("hlg.avif"));
            }
        }
        {
            MainWindow restored;
            QVERIFY(!restored.findChild<QCheckBox*>("autoBitDepth")->isChecked());
            QVERIFY(restored.findChild<QComboBox*>("pngDepth")->isEnabled());
            QCOMPARE(restored.options().quality.png_depth,8);
        }
        appSettings().clear();
    }
    void controlsSnapshot() {
        MainWindow window;
        auto* keep=window.findChild<QCheckBox*>("convertGamut");QVERIFY(keep);QVERIFY(keep->isChecked());
        auto* mode=window.findChild<QComboBox*>("conversionMode");mode->setCurrentIndex(1);
        auto* targets=window.findChild<QListWidget*>("conversionTargets");QVERIFY(targets);
        for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==8?Qt::Checked:Qt::Unchecked);
        QCOMPARE(window.options().target,jxrc::Target::jxl_scrgb);
        for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==6?Qt::Checked:Qt::Unchecked);
        window.findChild<QComboBox*>("qualityPreset")->setCurrentIndex(4);
        window.findChild<QSpinBox*>("codecQuality")->setValue(93);window.findChild<QDoubleSpinBox*>("jxlDistance")->setValue(1.25);
        window.findChild<QComboBox*>("avifDepth")->setCurrentIndex(1);window.findChild<QCheckBox*>("downsizeGainmap")->setChecked(true);
        window.findChild<QComboBox*>("rawMode")->setCurrentIndex(2);window.findChild<QDoubleSpinBox*>("rawExposure")->setValue(0.7);
        window.findChild<QComboBox*>("rawWhiteBalance")->setCurrentIndex(8);window.findChild<QSpinBox*>("rawKelvin")->setValue(6400);
        window.findChild<QDoubleSpinBox*>("rawShoulder")->setValue(0.8);window.findChild<QSpinBox*>("rawTargetNits")->setValue(2000);
        const auto o=window.options();QCOMPARE(o.mode,jxrc::Mode::process);QCOMPARE(o.target,jxrc::Target::avif_gainmap);QCOMPARE(o.quality.codec_quality,93);
        QCOMPARE(o.quality.avif_depth,12);QCOMPARE(o.quality.jxl_distance,1.25f);QVERIFY(o.quality.downsize_gainmap);
        QCOMPARE(o.raw.hdr_mode,jxrc::RawHdrMode::custom);QCOMPARE(o.raw.exposure,0.7f);QCOMPARE(o.raw.white_balance,8);QCOMPARE(o.raw.kelvin,6400);
        mode->setCurrentIndex(0);const auto preserved=window.options();QCOMPARE(preserved.mode,jxrc::Mode::preserve);QCOMPARE(preserved.raw.exposure,0.f);QCOMPARE(preserved.raw.hdr_mode,jxrc::RawHdrMode::source);
        QVERIFY(!window.findChild<QDoubleSpinBox*>("rawExposure")->isEnabled());
    }
    void startupFilterPreference() {
        appSettings().clear();
        const auto orange=makeImage(root("startup-filters"),"orange.jpg",64,48,100),purple=makeImage(root("startup-filters"),"purple.jpg",64,48,200);
        appSettings().setValue("controls/search","not-a-file");appSettings().setValue("search/applied","not-a-file");
        appSettings().setValue("controls/instantFilter","also-missing");appSettings().setValue("controls/todayFilter",true);
        appSettings().setValue("controls/dateFilter",true);appSettings().setValue("controls/metadataFilters",true);
        appSettings().setValue("controls/formatFilter","png");appSettings().setValue("controls/exposure",1.2);
        {
            MainWindow window;window.addPaths({orange,purple});QTRY_COMPARE(window.filterModel()->rowCount(),2);
            QVERIFY(!window.findChild<QCheckBox*>("loadFilters")->isChecked());QCOMPARE(window.options().exposure,1.2f);
            window.findChild<QLineEdit*>("search")->setText("orange");QTest::keyClick(window.findChild<QLineEdit*>("search"),Qt::Key_Return);
            QTRY_COMPARE(window.filterModel()->rowCount(),1);window.findChild<QCheckBox*>("loadFilters")->setChecked(true);
        }
        {
            MainWindow restored;restored.addPaths({orange,purple});QTRY_COMPARE(restored.filterModel()->rowCount(),1);
            QCOMPARE(restored.filterModel()->index(0,0).data(Catalog::PathRole).toString(),orange);
            QVERIFY(restored.findChild<QCheckBox*>("loadFilters")->isChecked());restored.findChild<QCheckBox*>("loadFilters")->setChecked(false);
        }
        {
            MainWindow restored;restored.addPaths({orange,purple});QTRY_COMPARE(restored.filterModel()->rowCount(),2);
            QVERIFY(restored.findChild<QLineEdit*>("search")->text().isEmpty());QCOMPARE(restored.options().exposure,1.2f);
        }
        appSettings().clear();
    }
    void srgbClampControls() {
        appSettings().clear();
        {
            MainWindow window;auto* clamp=window.findChild<QCheckBox*>("srgbClamp");auto* gamut=window.findChild<QCheckBox*>("convertGamut");auto* mode=window.findChild<QComboBox*>("conversionMode");
            QVERIFY(clamp);QVERIFY(!clamp->isChecked());mode->setCurrentIndex(1);clamp->setChecked(true);
            QVERIFY(window.options().srgb_clamp);QVERIFY(!gamut->isEnabled());QVERIFY(gamut->isChecked());
            mode->setCurrentIndex(0);QVERIFY(!clamp->isEnabled());QVERIFY(!window.options().srgb_clamp);
            mode->setCurrentIndex(1);QVERIFY(window.options().srgb_clamp);
        }
        {MainWindow restored;QVERIFY(restored.findChild<QCheckBox*>("srgbClamp")->isChecked());QVERIFY(restored.options().srgb_clamp);}
        appSettings().clear();
    }
    void jpegTranscodingControls() {
        MainWindow window;
        auto* mode=window.findChild<QComboBox*>("conversionMode");mode->setCurrentIndex(1);
        auto* targets=window.findChild<QListWidget*>("conversionTargets");
        for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==2?Qt::Checked:Qt::Unchecked);
        auto* exposure=window.findChild<QDoubleSpinBox*>("exposure");exposure->setValue(0);
        auto* edge=window.findChild<QSpinBox*>("maxEdge");edge->setValue(0);
        auto* transcode=window.findChild<QCheckBox*>("jpegTranscoding");QVERIFY(transcode);
        QVERIFY(transcode->isEnabled());transcode->setChecked(true);QVERIFY(window.options().jpeg_transcoding);
        exposure->setValue(1);QVERIFY(!transcode->isEnabled());QVERIFY(!window.options().jpeg_transcoding);
        exposure->setValue(0);QVERIFY(transcode->isEnabled());QVERIFY(transcode->isChecked());
        edge->setValue(32);QVERIFY(!transcode->isEnabled());QVERIFY(!window.options().jpeg_transcoding);
        edge->setValue(0);QVERIFY(transcode->isEnabled());QVERIFY(window.options().jpeg_transcoding);
        mode->setCurrentIndex(0);QVERIFY(transcode->isEnabled());QVERIFY(window.options().jpeg_transcoding);
        transcode->setChecked(false);
    }
    void largeBatchStartAndStop() {
        appSettings().clear();
        const auto directory=root("large-queue-input");QVERIFY(QDir().mkpath(directory));
        QStringList paths;paths.reserve(10000);
        for(int i=0;i<10000;++i) {
            const auto path=directory+"/"+QString::number(i)+".jxr";
            QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));file.write("invalid fixture");paths.append(path);
        }
        MainWindow window;
        window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);
        window.addPaths(paths);QTRY_COMPARE_WITH_TIMEOUT(window.catalog()->rowCount(),10000,30000);
        window.findChild<QLineEdit*>("outputDirectory")->setText(root("large-queue-output"));
        auto* targets=window.findChild<QListWidget*>("conversionTargets");
        for(int i=0;i<targets->count();++i)targets->item(i)->setCheckState(targets->item(i)->data(Qt::UserRole).toInt()==int(jxrc::Target::png)?Qt::Checked:Qt::Unchecked);
        QSignalSpy changes(window.catalog(),&QAbstractItemModel::dataChanged),done(window.queue(),&ConversionQueue::batchFinished);
        QElapsedTimer elapsed;elapsed.start();window.findChild<QPushButton*>("convertVisible")->click();
        const auto startMs=elapsed.elapsed();QCOMPARE(window.queue()->total(),10000);
        // Queueing and cancellation must notify the model in batches, even
        // though every output still receives its individual terminal state.
        QVERIFY(changes.count()<=2);changes.clear();elapsed.restart();
        window.findChild<QPushButton*>("cancelQueue")->click();const auto stopMs=elapsed.elapsed();
        QVERIFY(changes.count()<=2);QVERIFY(!window.queue()->hasPendingFor(paths));
        qInfo()<<"10000 outputs: start"<<startMs<<"ms, stop"<<stopMs<<"ms";
        QVERIFY(startMs<10000);QVERIFY(stopMs<10000);
        QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,30000);
        QCOMPARE(done[0][0].toInt()+done[0][1].toInt()+done[0][2].toInt(),10000);
        QVERIFY(done[0][2].toInt()>=10000-coreCount());
    }
    void queueParallelismFailureAndCancel() {
        std::atomic<int> active{0},peak{0},invalidBudget{0};
        ConversionQueue queue(nullptr,[&](const std::filesystem::path& input,const std::filesystem::path&,const jxrc::Options& o) {
            if(o.threads!=4)++invalidBudget;
            const int now=++active;int old=peak.load();while(now>old&&!peak.compare_exchange_weak(old,now)){}
            QThread::msleep(35);--active;if(input.string().find("bad")!=std::string::npos)throw std::runtime_error("expected failure");return jxrc::Result{};
        });
        QSignalSpy done(&queue,&ConversionQueue::batchFinished);QSignalSpy states(&queue,&ConversionQueue::statusChanged);
        QVector<Job> jobs;for(int i=0;i<7;++i)jobs.append({i==3?"bad":QString::number(i),QString("out%1").arg(i),{}});
        queue.start(jobs,3,12);QTRY_COMPARE(done.count(),1);QCOMPARE(peak.load(),3);QCOMPARE(invalidBudget.load(),0);QCOMPARE(done[0][0].toInt(),6);QCOMPARE(done[0][1].toInt(),1);QVERIFY(!queue.busy());
        queue.cancelPending();QCOMPARE(done.count(),1);
        peak=0;invalidBudget=0;jobs.removeAt(3);queue.start(jobs,2,8);queue.cancelPending();QTRY_COMPARE(done.count(),2);
        QCOMPARE(done[1][0].toInt(),2);QCOMPARE(done[1][2].toInt(),4);QVERIFY(peak.load()<=2);QCOMPARE(invalidBudget.load(),0);
        QCOMPARE(recommendedWorkers(16),4);QCOMPARE(recommendedWorkers(7),1);QCOMPARE(recommendedWorkers(2),1);QCOMPARE(recommendedWorkers(0),1);
    }
    void singleImageQueuePriority() {
        QSemaphore gate;QStringList outputs;QVector<unsigned> threads;
        ConversionQueue queue(nullptr,[&](const std::filesystem::path&,const std::filesystem::path& output,const jxrc::Options& options){
            if(output.filename()=="active")gate.acquire();
            outputs.append(QString::fromStdString(output.filename().string()));threads.append(options.threads);return jxrc::Result{};
        });
        const auto directory=root("priority");
        const Job active{"a",directory+"/active",{}},pending{"b",directory+"/pending",{}},last{"c",directory+"/last",{}};
        const Job extra{"c",directory+"/extra",{}},activeExtra{"a",directory+"/active-extra",{}};
        QSignalSpy done(&queue,&ConversionQueue::batchFinished),progress(&queue,&ConversionQueue::progress);
        queue.start({active,pending,last},1,4);
        queue.enqueueNext({last,extra,last},6,24);const int afterPromotion=queue.total();
        queue.enqueueNext({active,activeExtra},6,24);const int afterActive=queue.total();
        // Release before assertions so a failure cannot strand the worker.
        gate.release();QCOMPARE(afterPromotion,4);QCOMPARE(afterActive,5);
        QTRY_COMPARE(done.count(),1);
        QCOMPARE(outputs,QStringList({"active","active-extra","last","extra","pending"}));
        for(auto count:threads)QCOMPARE(count,4u);
        QCOMPARE(done[0][0].toInt(),5);QCOMPARE(done[0][1].toInt(),0);QCOMPARE(done[0][2].toInt(),0);
        QCOMPARE(progress.last()[0].toInt(),5);QCOMPARE(progress.last()[1].toInt(),5);
        // An idle queue starts a fresh batch, using the requested worker budget.
        queue.enqueueNext({pending},1,2);QTRY_COMPARE(done.count(),2);QCOMPARE(queue.total(),1);QCOMPARE(threads.last(),2u);
    }
    void cancelSelectedPendingOutputs() {
        QSemaphore activeGate;
        QStringList converted;
        ConversionQueue queue(nullptr,[&](const std::filesystem::path& input,const std::filesystem::path&,const jxrc::Options&) {
            const auto name=QString::fromStdString(input.string());
            if(name=="active")activeGate.acquire();
            converted.append(name);return jxrc::Result{};
        });
        QSignalSpy done(&queue,&ConversionQueue::batchFinished),states(&queue,&ConversionQueue::statusChanged),progress(&queue,&ConversionQueue::progress);
        QVector<Job> jobs={{"active",root("cancel-selected/active-1"),{}},{"active",root("cancel-selected/active-2"),{}},{"pending",root("cancel-selected/pending-1"),{}},{"pending",root("cancel-selected/pending-2"),{}},{"other",root("cancel-selected/other"),{}}};
        queue.start(jobs,1,1);
        const bool hadPending=queue.hasPendingFor({"active","pending","finished","ready"});
        queue.cancelPendingFor({"finished","ready"});
        queue.cancelPendingFor({"active","pending","finished","ready"});
        const bool stillBusy=queue.busy(),selectedPending=queue.hasPendingFor({"active","pending"}),otherPending=queue.hasPendingFor({"other"});
        // Always release the worker before assertions, including on failure.
        activeGate.release(2);
        QVERIFY(hadPending);QVERIFY(stillBusy);QVERIFY(!selectedPending);QVERIFY(otherPending);QCOMPARE(queue.total(),5);
        QTRY_COMPARE(done.count(),1);
        QCOMPARE(done[0][0].toInt(),2);QCOMPARE(done[0][1].toInt(),0);QCOMPARE(done[0][2].toInt(),3);
        QCOMPARE(converted,QStringList({"active","other"}));
        QCOMPARE(progress.last()[0].toInt(),5);QCOMPARE(progress.last()[1].toInt(),5);
        QMap<QString,QString> finalStates;for(const auto& state:states)finalStates[state[0].toString()]=state[1].toString();
        QCOMPARE(finalStates.value("active"),QString("Cancelled"));QCOMPARE(finalStates.value("pending"),QString("Cancelled"));QCOMPARE(finalStates.value("other"),QString("Done"));
        queue.cancelPendingFor({"active","pending"});QCOMPARE(done.count(),1);
    }
    void preserveOriginalDate() {
        appSettings().clear();
        {
            MainWindow window;auto* toggle=window.findChild<QCheckBox*>("preserveOriginalDate");
            QVERIFY(toggle);QVERIFY(!toggle->isChecked());QCOMPARE(toggle->parentWidget()->objectName(),QString("outputDestination"));toggle->setChecked(true);
        }
        {MainWindow restored;QVERIFY(restored.findChild<QCheckBox*>("preserveOriginalDate")->isChecked());}
        const auto directory=root("original-date");QDir().mkpath(directory);
        const auto photo=makeImage(directory,"photo.jpg",32,24,100);
        const auto invalid=makeImage(directory,"invalid.jpg",32,24,100,"bad date");
        const auto plain=directory+"/plain.png";QImage image(16,12,QImage::Format_RGB32);image.fill(Qt::red);QVERIFY(image.save(plain,"PNG"));
        const auto mtime=QDateTime::fromString("2011:02:03 04:05:06","yyyy:MM:dd HH:mm:ss");
        const auto capture=QDateTime::fromString("2025:06:12 14:30:00","yyyy:MM:dd HH:mm:ss");
        for(const auto& path:{photo,invalid,plain}){QFile file(path);QVERIFY(file.open(QIODevice::ReadWrite));QVERIFY(file.setFileTime(mtime,QFileDevice::FileModificationTime));}
        ConversionQueue queue(nullptr,[](const std::filesystem::path&,const std::filesystem::path& output,const jxrc::Options&){
            QFile file(QString::fromStdString(output.string()));if(!file.open(QIODevice::WriteOnly)||file.write("output")!=6)throw std::runtime_error("Test output write failed");return jxrc::Result{};
        });
        jxrc::Options options;OutputLayout layout;
        auto off=makeJobs({photo},directory,options,layout);QVERIFY(!off[0].preserve_original_date);
        QSignalSpy done(&queue,&ConversionQueue::batchFinished);queue.start(off,1,1);QTRY_COMPARE(done.count(),1);
        QVERIFY(QFileInfo(off[0].output).lastModified().secsTo(QDateTime::currentDateTime())<10);
        QVERIFY(QFile::remove(off[0].output));
        layout.preserve_original_date=true;
        auto jobs=makeJobs({photo,invalid,plain},directory,options,layout);
        options.target=jxrc::Target::jxl;jobs+=makeJobs({photo},directory,options,layout);
        layout.preserve_original_date=false; // Jobs retain the captured toggle.
        queue.start(jobs,2,2);QTRY_COMPARE(done.count(),2);QCOMPARE(done[1][1].toInt(),0);
        for(const auto& job:jobs)QCOMPARE(QFileInfo(job.output).lastModified().toSecsSinceEpoch(),(job.input==photo?capture:mtime).toSecsSinceEpoch());
        QCOMPARE(QFileInfo(photo).lastModified().toSecsSinceEpoch(),mtime.toSecsSinceEpoch());
        const auto untouched=QDateTime::fromString("2018:07:06 05:04:03","yyyy:MM:dd HH:mm:ss");
        {QFile file(jobs[0].output);QVERIFY(file.open(QIODevice::ReadWrite));QVERIFY(file.setFileTime(untouched,QFileDevice::FileModificationTime));}
        queue.start({jobs[0]},1,1);QTRY_COMPARE(done.count(),3);QCOMPARE(queue.skipped(),1);
        QCOMPARE(QFileInfo(jobs[0].output).lastModified().toSecsSinceEpoch(),untouched.toSecsSinceEpoch());
        appSettings().clear();
    }
    void outputLayoutAndRawNames() {
        const QString a=makeImage(root("layout/a"),"same.jpg",16,12,100),b=makeImage(root("layout/b"),"same.jpg",16,12,100);
        jxrc::Options options;options.target=jxrc::Target::avif;options.overwrite=true;
        OutputLayout layout;layout.source_folder=true;layout.format_subfolders=true;layout.rename_conflicts=true;
        auto jobs=makeJobs({a,b},{},options,layout);QCOMPARE(jobs.size(),2);
        QCOMPARE(QFileInfo(jobs[0].output).absolutePath(),QFileInfo(a).absolutePath()+"/Converted/avif");
        QCOMPARE(QFileInfo(jobs[1].output).absolutePath(),QFileInfo(b).absolutePath()+"/Converted/avif");
        QVERIFY(!jobs[0].options.overwrite);QVERIFY(!jobs[1].options.overwrite);
        QDir().mkpath(QFileInfo(jobs[0].output).absolutePath());QFile existing(jobs[0].output);QVERIFY(existing.open(QIODevice::WriteOnly));existing.write("keep");existing.close();
        const auto renamed=makeJobs({a,a},{},options,layout);
        QVERIFY(renamed[0].output!=jobs[0].output);QVERIFY(renamed[0].output!=renamed[1].output);
        QVERIFY(existing.open(QIODevice::ReadOnly));QCOMPARE(existing.readAll(),QByteArray("keep"));existing.close();
        options.mode=jxrc::Mode::process;options.raw.hdr_mode=jxrc::RawHdrMode::boost;
        const QString raw=QFileInfo(a).absolutePath()+"/sensor.nef";
        auto rawJobs=makeJobs({raw,a},root("layout/output"),options);
        QVERIFY(QFileInfo(rawJobs[0].output).fileName().contains("_hdr_boost_"));QVERIFY(!rawJobs[1].output.contains("_hdr_boost_"));
        options.raw.hdr_mode=jxrc::RawHdrMode::custom;
        QVERIFY(makeJobs({raw},root("layout/output"),options)[0].output.contains("_hdr_custom_"));
        options.raw.auto_exposure=true;
        QVERIFY(makeJobs({raw},root("layout/output"),options)[0].output.endsWith("_hdr_custom_ae_high_sdr.avif"));
        QVERIFY(!makeJobs({a},root("layout/output"),options)[0].output.contains("_ae_"));
        options.quality.preset=jxrc::Preset::custom;options.quality.codec_quality=70;options.quality.jxl_distance=1.5f;
        QVERIFY(makeJobs({raw},root("layout/output"),options)[0].output.endsWith("_ae_q70_sdr.avif"));
        options.target=jxrc::Target::jxl_pq;
        QVERIFY(makeJobs({raw},root("layout/output"),options)[0].output.endsWith("_ae_d1.5_pq.jxl"));
        options.sdr_tone_map=true;
        for(const auto target:{jxrc::Target::jpeg,jxrc::Target::jxl,jxrc::Target::avif,jxrc::Target::png}) {
            options.target=target;
            const auto output=makeJobs({raw},root("layout/output"),options)[0].output;
            QVERIFY2(output.contains("_sdr_tm."),qPrintable(output));
        }
        options.target=jxrc::Target::avif_pq;
        QVERIFY(makeJobs({raw},root("layout/output"),options)[0].output.endsWith("_pq.avif"));
        options.target=jxrc::Target::avif_gainmap;
        QVERIFY(makeJobs({raw},root("layout/output"),options)[0].output.endsWith("_gainmap.avif"));
        MainWindow window;auto* rename=window.findChild<QCheckBox*>("renameConflicts");auto* overwrite=window.findChild<QCheckBox*>("overwrite");
        QVERIFY(rename && overwrite);rename->setChecked(true);QVERIFY(!overwrite->isEnabled());rename->setChecked(false);QVERIFY(overwrite->isEnabled());
    }
    void outputQueueProfiles() {
        appSettings().clear();
        const auto images=root("image-output"),videos=root("video-output");
        appSettings().setValue("conversion/output",images);
        appSettings().setValue("controls/parallelJobs",1);
        const auto videoJobs=std::min(3,coreCount());
        {
            MainWindow window;
            auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
            auto* folder=window.findChild<QLineEdit*>("outputDirectory");
            auto* jobs=window.findChild<QSpinBox*>("parallelJobs");
            tabs->setCurrentIndex(1);
            QCOMPARE(folder->text(),images);
            QCOMPARE(jobs->value(),1);
            folder->setText(videos);jobs->setValue(videoJobs);
            tabs->setCurrentIndex(0);
            QCOMPARE(folder->text(),images);
            QCOMPARE(jobs->value(),1);
            tabs->setCurrentIndex(2);
            QCOMPARE(folder->text(),images);
            window.findChild<QCheckBox*>("animationAsVideo")->setChecked(true);
            QCOMPARE(folder->text(),videos);
            QCOMPARE(jobs->value(),videoJobs);
            tabs->setCurrentIndex(1);
        }
        MainWindow restored;
        auto* tabs=restored.findChild<QTabWidget*>("settingsTabs");
        auto* folder=restored.findChild<QLineEdit*>("outputDirectory");
        auto* jobs=restored.findChild<QSpinBox*>("parallelJobs");
        QCOMPARE(tabs->currentIndex(),1);
        QCOMPARE(folder->text(),videos);
        QCOMPARE(jobs->value(),videoJobs);
        tabs->setCurrentIndex(0);
        QCOMPARE(folder->text(),images);
        QCOMPARE(jobs->value(),1);
    }
    void outputFolderHistory() {
        appSettings().clear();
        QFile::remove(configDirectory()+"/history.json");
        const auto first=root("output history & one"),second=root("output history two");
        {
            MainWindow window;
            auto* output=window.findChild<QLineEdit*>("outputDirectory");
            output->setText(first);emit output->editingFinished();
            output->setText(second);emit output->editingFinished();
        }
        MainWindow window;
        auto* output=window.findChild<QLineEdit*>("outputDirectory");
        auto* choose=window.findChild<QPushButton*>("chooseOutputFolder");
        QVERIFY(choose&&!choose->menu());
        auto* history=choose->findChild<QMenu*>("outputFolderHistory");
        QVERIFY(history);
        window.show();
        window.findChild<QScrollArea*>("outputQueueScroll")->ensureWidgetVisible(choose);
        const QPoint local=choose->rect().center();
        QEnterEvent enter(local,choose->mapTo(&window,local),choose->mapToGlobal(local));
        choose->setAttribute(Qt::WA_UnderMouse);
        QCoreApplication::sendEvent(choose,&enter);
        QTRY_VERIFY_WITH_TIMEOUT(history->isVisible(),2000);
        QCOMPARE(history->actions().size(),4);
        QCOMPARE(history->actions()[2]->text(),second);
        history->actions()[3]->trigger();history->hide();QCOMPARE(output->text(),first);
        QAction* clear=nullptr;
        for(auto* action:window.findChildren<QAction*>())if(action->text()=="Clear history")clear=action;
        QVERIFY(clear);clear->trigger();
        emit history->aboutToShow();QCOMPARE(history->actions().size(),2);
        QCOMPARE(output->text(),first);
    }
    void skipConflictsBeforeHdrRouting() {
        appSettings().clear();
        const auto directory=root("routing-conflicts");
        QVERIFY(QDir().mkpath(directory));
        const auto source=directory+"/existing.png",newSource=directory+"/new.png";
        QImage raster(32,24,QImage::Format_RGB32);raster.fill(Qt::gray);
        QVERIFY(raster.save(source)&&raster.save(newSource));
        const auto output=directory+"/existing_hdr.png";
        QFile existing(output);
        QVERIFY(existing.open(QIODevice::WriteOnly));existing.write("keep");existing.close();
        MainWindow window;
        window.findChild<QCheckBox*>("autoThumbnailAspect")->setChecked(false);
        auto* rename=window.findChild<QCheckBox*>("renameConflicts");
        QVERIFY(rename->isChecked());
        rename->setChecked(false);
        window.findChild<QCheckBox*>("acceptSdr")->setChecked(false);
        window.findChild<QLineEdit*>("outputDirectory")->setText(directory);
        auto* targets=window.findChild<QListWidget*>("conversionTargets");
        for(int i=0;i<targets->count();++i) {
            auto* item=targets->item(i);
            item->setCheckState(item->data(Qt::UserRole).toInt()==int(jxrc::Target::png_hdr)?Qt::Checked:Qt::Unchecked);
        }
        window.addPaths({source,newSource});QTRY_COMPARE(window.catalog()->rowCount(),2);
        QVERIFY(!window.catalog()->record(0).inspected&&!window.catalog()->record(1).inspected);
        QSignalSpy done(window.queue(),&ConversionQueue::batchFinished);
        window.findChild<QPushButton*>("convertVisible")->click();
        QTRY_COMPARE(done.count(),1);
        QCOMPARE(window.queue()->skipped(),1);
        QVERIFY(!QFileInfo::exists(directory+"/new_hdr.png"));

        // An enabled fallback with a free output path still needs routing.
        window.findChild<QCheckBox*>("acceptSdr")->setChecked(true);
        window.findChild<QPushButton*>("convertVisible")->click();
        QTRY_COMPARE(done.count(),2);
        QCOMPARE(done.last()[0].toInt(),2);
        QVERIFY(QFileInfo::exists(directory+"/existing_sdr_tm.png"));
        QVERIFY(existing.open(QIODevice::ReadOnly));QCOMPARE(existing.readAll(),QByteArray("keep"));
    }
    void existingOutputsSkipBeforeConversion() {
        const QString output=root("existing-output.avif");QFile file(output);
        QVERIFY(file.open(QIODevice::WriteOnly));file.write("keep");file.close();
        std::atomic<int> calls{0};
        ConversionQueue queue(nullptr,[&](const auto&,const auto&,const auto&){++calls;return jxrc::Result{};});
        QSignalSpy done(&queue,&ConversionQueue::batchFinished),states(&queue,&ConversionQueue::statusChanged);
        jxrc::Options options;
        queue.start({{"source",output,options}},1,1);
        QCOMPARE(done.count(),1);QCOMPARE(calls.load(),0);QCOMPARE(queue.skipped(),1);
        QCOMPARE(done[0][0].toInt(),0);QCOMPARE(done[0][1].toInt(),0);
        QCOMPARE(states.last()[1].toString(),QString("Skipped"));QVERIFY(!queue.busy());
        queue.start({{"source",output,options},{"source",root("new-output.avif"),options}},1,1);
        QTRY_COMPARE(done.count(),2);QCOMPARE(calls.load(),1);QCOMPARE(queue.skipped(),1);
        QCOMPARE(done[1][0].toInt(),1);QCOMPARE(done[1][1].toInt(),0);
        QVERIFY(states.last()[1].toString().startsWith("Done"));
        options.overwrite=true;queue.start({{"source",output,options}},1,1);
        QTRY_COMPARE(done.count(),3);QCOMPARE(calls.load(),2);QCOMPARE(queue.skipped(),0);
        QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),QByteArray("keep"));
    }
    void outputCollisionAndActualQueue() {
        const QString a=makeImage(root("jobs/a"),"same.jpg",64,48,200),b=makeImage(root("jobs/b"),"same.jpg",64,48,400);
        const QString destination=root("jobs/output");QDir().mkpath(destination);jxrc::Options o;o.target=jxrc::Target::avif;
        auto scrgbOptions=o;scrgbOptions.target=jxrc::Target::jxl_scrgb;scrgbOptions.mode=jxrc::Mode::process;
        const auto scrgbJobs=makeJobs({a},destination,scrgbOptions);
        QVERIFY(scrgbJobs[0].output.endsWith("_scrgb.jxl"));
        const auto jobs=makeJobs({a,b},destination,o);QCOMPARE(jobs.size(),2);QVERIFY(jobs[0].output!=jobs[1].output);
        ConversionQueue queue;QSignalSpy done(&queue,&ConversionQueue::batchFinished);queue.start(jobs,2,2);QTRY_COMPARE(done.count(),1);
        QCOMPARE(done[0][0].toInt(),2);QCOMPARE(done[0][1].toInt(),0);for(const auto& job:jobs)QVERIFY(QFileInfo(job.output).size()>0);
        QVector<Job> multiple;o.mode=jxrc::Mode::process;QDir().mkpath(root("jobs/multiple"));
        for(auto target:{jxrc::Target::avif,jxrc::Target::jxl,jxrc::Target::jxl_pq,jxrc::Target::jxl_linear,jxrc::Target::jxl_scrgb}){o.target=target;multiple+=makeJobs({a,b},root("jobs/multiple"),o);}
        queue.start(multiple,2,2);QTRY_COMPARE(done.count(),2);
        QCOMPARE(done[1][0].toInt(),10);QCOMPARE(done[1][1].toInt(),0);
        for(const auto& job:multiple)QVERIFY(QFileInfo(job.output).size()>0);
    }
};
int main(int argc,char** argv) {
    if(argc==3&&QByteArray(argv[1])=="--capture-exit-child") {
        QCoreApplication app(argc,argv);const auto marker=app.arguments()[2];
        for(int i=0;i<200;++i){
            if(QFile::exists(marker)){QFile done(marker+".child-done");return done.open(QIODevice::WriteOnly)?0:3;}
            QThread::msleep(50);
        }
        return 4;
    }
    if(argc==3&&QByteArray(argv[1])=="--capture-exit-probe") {
        QString marker;
        {
            QCoreApplication app(argc,argv);marker=app.arguments()[2];OutputCapture::instance();
            // Deliberately inherit stdout/stderr, reproducing the old updater
            // launch. The child retains the log pipe until capture shuts down.
            if(!QProcess::startDetached(app.applicationFilePath(),{"--capture-exit-child",marker}))return 2;
        }
        QFile done(marker);if(!done.open(QIODevice::WriteOnly))return 3;done.close();
        for(int i=0;i<100;++i){if(QFile::exists(marker+".child-done"))return 0;QThread::msleep(10);}
        return 5;
    }
    QApplication app(argc,argv);app.setAttribute(Qt::AA_Use96Dpi,true);GuiTests tests;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&tests,argc,argv);
}
#include "gui.moc"
