#include "catalog.hpp"
#include "queue.hpp"
#include "video_frame.hpp"
#include "jxrc/converter.hpp"
#include <exiv2/exiv2.hpp>
#include <QDirIterator>
#include <QFileInfo>
#include <QFile>
#include <QBuffer>
#include <QImageReader>
#include <QColorSpace>
#include <cstring>
#include <QSemaphoreReleaser>
#include <stdexcept>
#include <QIcon>
#include <QPixmap>
#include <QRegularExpression>
#include <QRunnable>
#include <algorithm>
#include <cmath>
#include <QLocale>
#include <QtEndian>

namespace jxrc::gui {
struct ImageSourceBuffer {
    std::vector<uint8_t> bytes;
    qint64 fileSize = 0;
    QDateTime created, modified;
};
namespace {
QString key(const QString& path) {
    // Imports are already canonical. Do not stat SMB files again for model keys.
    QString canonical = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
#ifdef _WIN32
    canonical = canonical.toCaseFolded();
#endif
    return canonical;
}
QString exifText(const Exiv2::ExifData& data, const char* name) {
    auto it = data.findKey(Exiv2::ExifKey(name));
    return it == data.end() ? QString{} : QString::fromStdString(it->toString());
}
double exifNumber(const Exiv2::ExifData& data, const char* name) {
    auto it = data.findKey(Exiv2::ExifKey(name));
    if (it == data.end() || !it->count()) return 0;
    try { return it->toFloat(); } catch (...) { return 0; }
}
QString dimensions(const Record& r) {
    return r.width > 0 ? QString("%1 × %2").arg(r.width).arg(r.height) : QString{};
}
bool animationFilename(const QString& path) {
    static const QSet<QString> extensions={"gif","apng","awebp","heics","heifs"};
    return extensions.contains(QFileInfo(path).suffix().toLower());
}
QList<QStringView> splitFilenameFilter(QStringView expression,QStringView separator) {
    // An unmatched parenthesis can be part of a filename typed only in part.
    QList<qsizetype> openings, closing(expression.size(),-1);
    for(qsizetype i=0;i<expression.size();++i) {
        if(expression[i]==u'(')openings.append(i);
        else if(expression[i]==u')'&&!openings.isEmpty())closing[openings.takeLast()]=i;
    }
    QList<QStringView> parts;
    qsizetype start=0;
    for(qsizetype i=0;i<expression.size();++i) {
        if(closing[i]>=0){i=closing[i];continue;}
        if(expression.sliced(i).startsWith(separator)) {
            parts.append(expression.sliced(start,i-start));
            i+=separator.size()-1;
            start=i+1;
        }
    }
    parts.append(expression.sliced(start));
    return parts;
}
bool enclosedFilenameGroup(QStringView expression) {
    if(!expression.startsWith(u'(')||!expression.endsWith(u')'))return false;
    int depth=0;
    for(qsizetype i=0;i<expression.size();++i) {
        if(expression[i]==u'(')++depth;
        else if(expression[i]==u')'&&--depth==0)return i==expression.size()-1;
    }
    return false;
}
void keepBasicFileMetadata(Record& updated,const Record& original) {
    updated.video=original.video;
    updated.animationHeader=original.animationHeader;
    if(updated.path.isEmpty())updated.path=original.path;
    if(updated.name.isEmpty())updated.name=original.name;
    if(updated.format.isEmpty())updated.format=original.format;
    if(updated.bytes<=0)updated.bytes=original.bytes;
    if(!updated.created.isValid())updated.created=original.created;
    if(!updated.modified.isValid())updated.modified=original.modified;
}
Record fileRecord(const QString& path,const QFileInfo& info,bool video=false) {
    Record record;
    record.path=path;
    record.name=info.fileName();
    record.format=info.suffix().toUpper();
    record.video=video;
    record.bytes=info.size();
    record.modified=info.lastModified().toLocalTime();
    record.created=info.birthTime().toLocalTime();
    return record;
}
}
bool supportedFile(const QString& path) {
    static const QSet<QString> extensions = {"exr","hdr","rgbe","xyze","pic","pfm","png","apng","webp","awebp","tif","tiff","bmp","gif","jpg","jpeg","jpe","avif","heic","heif","heics","heifs","hif","jxl","jxr","wdp","hdp","dng","cr2","cr3","crw","nef","nrw","arw","sr2","srf","raf","rw2","orf","ori","pef","ptx","rwl","srw","3fr","fff","iiq","kdc","dcr","mos","mrw","x3f","raw","erf","mef","mdc"};
    return extensions.contains(QFileInfo(path).suffix().toLower());
}
namespace {
void checkCancelled(const std::function<bool()>& cancelled) {
    if(cancelled&&cancelled())throw std::runtime_error("Image read cancelled");
}
std::optional<bool> probeAnimationHeader(const QString& path,const std::function<bool()>& cancelled,QSemaphore* readSlots) {
    readSlots->acquire();
    QSemaphoreReleaser releaseReadSlot(readSlots);
    if(cancelled())return {};
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly))return {};
    const auto header=file.read(32);
    if(header.startsWith("\xff\xd8\xff"))return false; // A JPEG can have a mismatched suffix.
    if(header.startsWith("\x89PNG\r\n\x1a\n")) {
        // acTL precedes IDAT. Skip ancillary payloads using their chunk lengths.
        if(!file.seek(8))return {};
        const auto fileSize=file.size();
        for(int i=0;i<128&&!cancelled();++i) {
            const auto chunk=file.read(8);
            if(chunk.size()!=8)return {};
            const auto length=qFromBigEndian<quint32>(chunk.constData());
            const auto type=QByteArrayView(chunk).sliced(4);
            if(length>0x7fffffffu||qint64(length)+4>fileSize-file.pos())return {};
            if(i==0&&(type!="IHDR"||length!=13))return {};
            if(type=="IDAT")return false;
            if(type=="acTL") {
                const auto control=length==8?file.read(8):QByteArray{};
                if(control.size()==8&&qFromBigEndian<quint32>(control.constData()))return true;
                return {};
            }
            if(type=="IEND"||!file.seek(file.pos()+length+4))return {};
        }
        return {};
    }
    const QByteArrayView bytes(header);
    if(bytes.size()>=20&&bytes.first(4)=="RIFF"&&bytes.sliced(8,4)=="WEBP") {
        const auto chunk=bytes.sliced(12,4);
        if(chunk=="VP8 "||chunk=="VP8L")return false;
        if(chunk=="VP8X"&&bytes.size()>=30&&qFromLittleEndian<quint32>(bytes.data()+16)==10)
            return (quint8(bytes[20])&0x02)!=0;
        return {};
    }
    if(bytes.size()>=16&&bytes.sliced(4,4)=="ftyp") {
        const auto size=qFromBigEndian<quint32>(bytes.data());
        if(size<16||size>4096||size%4||!file.seek(8))return {};
        const auto brands=file.read(size-8);
        if(brands.size()!=size-8)return {};
        bool still=false;
        for(qsizetype i=0;i<brands.size();i+=4) {
            if(i==4)continue; // Minor version, not a brand.
            const auto brand=QByteArrayView(brands).sliced(i,4);
            if(brand=="avis"||brand=="msf1"||brand=="hevc"||brand=="hevx"||brand=="hevm"||brand=="hevs")return true;
            still|=brand=="avif"||brand=="mif1"||brand=="heic"||brand=="heix"||brand=="heim"||brand=="heis";
        }
        if(still)return false;
        return {};
    }
    if(header.startsWith("\xff\x0a")||header.startsWith(QByteArrayView("\0\0\0\x0cJXL \r\n\x87\n",12))) {
        // JPEG XL carries its animation bit in Basic Info. The inspector can
        // return Basic Info from a prefix even if the frame data is incomplete.
        if(!file.seek(0))return {};
        const auto prefix=file.read(64*1024);
        if(cancelled())return {};
        try {
            const auto* first=reinterpret_cast<const uint8_t*>(prefix.constData());
            const auto info=inspect_bytes(std::vector<uint8_t>(first,first+prefix.size()));
            if(info.format=="JXL")return info.animated;
        } catch(const std::exception&) {
            // The bounded prefix was inconclusive.
        }
    }
    return {};
}
void readGifFirstFrame(QFile& file,std::vector<uint8_t>& bytes,const std::function<bool()>& cancelled) {
    const auto append=[&](size_t count) {
        checkCancelled(cancelled);
        if(count>512u*1024*1024-bytes.size())throw std::runtime_error("GIF first frame exceeds 512 MiB");
        const auto start=bytes.size();
        bytes.resize(start+count);
        if(file.read(reinterpret_cast<char*>(bytes.data()+start),qint64(count))!=qint64(count))
            throw std::runtime_error("Truncated GIF first frame");
    };
    const auto tableBytes=[](unsigned flags){return flags&0x80?size_t(6)<<(flags&7):0;};
    const auto subBlocks=[&]{
        for(;;) {
            append(1);
            const auto count=bytes.back();
            if(!count)return;
            append(count);
        }
    };
    append(13);
    append(tableBytes(bytes[10]));
    for(;;) {
        append(1);
        const auto type=bytes.back();
        if(type==0x21) {
            append(1); // Extension label.
            subBlocks();
        } else if(type==0x2c) {
            append(9); // Image descriptor.
            append(tableBytes(bytes.back())+1); // Local table and LZW code size.
            subBlocks();
            bytes.push_back(0x3b);
            return;
        } else throw std::runtime_error("Missing or invalid GIF first frame");
    }
}
ImageSourceBuffer readSource(const QString& path,const std::function<bool()>& cancelled,QSemaphore* sourceReadSlots,
                             bool wantMetadata=true,bool firstGifFrame=false) {
    // Bound open source handles without serializing all input on fast storage.
    // Release the read slot before decoding so all six workers can decode.
    if(sourceReadSlots)sourceReadSlots->acquire();
    QSemaphoreReleaser releaseReadSlot(sourceReadSlots);
    checkCancelled(cancelled);
    QFile file(path);if(!file.open(QIODevice::ReadOnly))throw std::runtime_error(file.errorString().toStdString());
    const qint64 length=file.size();
    ImageSourceBuffer source;
    source.fileSize=length;
    if(wantMetadata){source.modified=file.fileTime(QFileDevice::FileModificationTime).toLocalTime();source.created=file.fileTime(QFileDevice::FileBirthTime).toLocalTime();}
    if(firstGifFrame) {
        const auto magic=file.peek(6);
        if(magic=="GIF87a"||magic=="GIF89a") {
            readGifFirstFrame(file,source.bytes,cancelled);
            return source;
        }
    }
    if(length<=0||length>512LL*1024*1024)throw std::runtime_error("Input must be 1 byte to 512 MiB");
    auto& bytes=source.bytes;bytes.resize(static_cast<size_t>(length));
    for(size_t offset=0;offset<bytes.size();) {
        checkCancelled(cancelled);
        const auto count=file.read(reinterpret_cast<char*>(bytes.data()+offset),qint64(std::min<size_t>(256*1024,bytes.size()-offset)));
        if(count<=0)throw std::runtime_error("Cannot read image");
        offset+=size_t(count);
    }
    file.close();checkCancelled(cancelled);return source;
}
Record metadataFromBytes(const QString& path,const ImageSourceBuffer& source,const std::function<bool()>& cancelled,const ImageInfo* sourceInfo=nullptr) {
    const auto& bytes=source.bytes;
    Record r;if(cancelled&&cancelled())return r; r.path = path; QFileInfo file(path);
    r.name = file.fileName(); r.bytes = source.fileSize; r.modified = source.modified; r.created = source.created;
    r.format = file.suffix().toUpper();
    try {
        if(cancelled&&cancelled())return r;
        auto image = Exiv2::ImageFactory::open(bytes.data(),bytes.size());
        if (image.get() != nullptr) {
            if(cancelled&&cancelled())return r;
            image->readMetadata(); r.width = image->pixelWidth(); r.height = image->pixelHeight();
            const auto& exif = image->exifData();
            for (const auto& tag : exif) r.exif.insert(QString::fromStdString(tag.key()), QString::fromStdString(tag.toString()));
            r.camera = (exifText(exif,"Exif.Image.Make") + " " + exifText(exif,"Exif.Image.Model")).simplified();
            r.lens = exifText(exif,"Exif.Photo.LensModel");
            r.iso = int(exifNumber(exif,"Exif.Photo.ISOSpeedRatings"));
            if (!r.iso) r.iso = int(exifNumber(exif,"Exif.Photo.ISOSpeed"));
            r.aperture = exifNumber(exif,"Exif.Photo.FNumber"); r.shutter = exifNumber(exif,"Exif.Photo.ExposureTime");
            r.focal = exifNumber(exif,"Exif.Photo.FocalLength");
            for(const auto* tag:{"Exif.Photo.DateTimeOriginal","Exif.Photo.DateTimeDigitized","Exif.Image.DateTime"}) {
                r.captured=QDateTime::fromString(exifText(exif,tag).left(19),"yyyy:MM:dd HH:mm:ss");
                if(r.captured.isValid())break;
            }
        }
    } catch (const std::exception& e) { r.metadataWarning = QString::fromUtf8(e.what()); }
    try {
        if(cancelled&&cancelled())return r;
        const auto info = sourceInfo?*sourceInfo:inspect_bytes(bytes);
        if(!info.width||!info.height)throw std::runtime_error("Image header information unavailable");
        r.width = info.width; r.height = info.height; r.bits = info.bits;
        r.format = QString::fromStdString(info.format); r.raw = info.raw; r.gainmap = info.gainmap; r.hdr = info.hdr; r.animated = info.animated;
        r.transfer = QString::fromStdString(info.transfer); r.primaries = QString::fromStdString(info.primaries);
    } catch (const std::exception& e) {
        if (r.metadataWarning.isEmpty()) r.metadataWarning = QString::fromUtf8(e.what());
        r.raw = !QSet<QString>{"EXR","HDR","RADIANCE","RGBE","XYZE","PIC","PFM","HEIC","HEIF","HEICS","HEIFS","HIF","PNG","APNG","WEBP","AWEBP","TIF","TIFF","BMP","GIF","JPG","JPEG","JPE","AVIF","JXL","JXR","WDP","HDP"}.contains(r.format);
    }
    r.inspected = true; return r;
}
Record readMetadataWithBuffer(const QString& path,const std::function<bool()>& cancelled,QSemaphore* sourceReadSlots,
                              std::shared_ptr<ImageSourceBuffer>& reusableSource,size_t reusableLimit) {
    try {
        if(supportedVideoFile(path)) {
            if(sourceReadSlots)sourceReadSlots->acquire();
            QSemaphoreReleaser releaseReadSlot(sourceReadSlots);
            checkCancelled(cancelled);
            auto metadata=readVideoMetadata(path,cancelled);
            keepBasicFileMetadata(metadata,fileRecord(path,QFileInfo(path),true));
            return metadata;
        }
        auto source=readSource(path,cancelled,sourceReadSlots);
        auto metadata=metadataFromBytes(path,source,cancelled);
        if(source.bytes.size()<=reusableLimit)reusableSource=std::make_shared<ImageSourceBuffer>(std::move(source));
        return metadata;
    }
    catch(const std::exception& e) {
        Record result;if(cancelled&&cancelled())return result;
        result.path=path;result.name=QFileInfo(path).fileName();result.format=QFileInfo(path).suffix().toUpper();
        result.inspected=true;result.metadataWarning=QString::fromUtf8(e.what());return result;
    }
}
QImage thumbnailFromBytes(const QString& path,const ImageSourceBuffer& source,int edge,const std::function<bool()>& cancelled,Record* metadata) {
    Preview image;ImageInfo info;
    try {image=preview_bytes(source.bytes,std::min(edge,768),metadata?&info:nullptr,cancelled);}
    catch(const std::exception& error) {
        if(cancelled&&cancelled())throw;
        // Preview-only fallback for PNG variants/profiles the native path cannot
        // render. Reuse the source buffer: no second file open or network read.
        QImage fallback;
        if(source.bytes.size()>=8&&!std::memcmp(source.bytes.data(),"\x89PNG\r\n\x1a\n",8)) {
            auto bytes=QByteArray::fromRawData(reinterpret_cast<const char*>(source.bytes.data()),qsizetype(source.bytes.size()));
            QBuffer buffer(&bytes);buffer.open(QIODevice::ReadOnly);QImageReader reader(&buffer,"PNG");reader.setAutoTransform(true);
            const auto size=reader.size();const int bound=std::clamp(edge,1,768);
            if(size.width()>0&&size.height()>0) {
                if(std::max(size.width(),size.height())>bound)reader.setScaledSize(size.scaled(bound,bound,Qt::KeepAspectRatio));fallback=reader.read();
                if(!fallback.isNull()) {
                    if(fallback.colorSpace().isValid())fallback.convertToColorSpace(QColorSpace::SRgb);
                    if(std::max(fallback.width(),fallback.height())>bound)fallback=fallback.scaled(bound,bound,Qt::KeepAspectRatio,Qt::SmoothTransformation);
                    fallback=fallback.convertToFormat(QImage::Format_RGBA8888);
                    if(metadata){
                        if(!info.width){info.width=unsigned(size.width());info.height=unsigned(size.height());info.bits=source.bytes.size()>24?std::max(8u,unsigned(source.bytes[24])):8;info.format="PNG";}
                        *metadata=metadataFromBytes(path,source,cancelled,&info);
                        if(metadata->metadataWarning.isEmpty())metadata->metadataWarning="Native PNG preview: "+QString::fromUtf8(error.what());
                    }
                }
            }
        }
        if(cancelled&&cancelled())throw;
        if(!fallback.isNull())return fallback;
        if(metadata)*metadata=metadataFromBytes(path,source,cancelled);
        throw;
    }
    if(metadata)*metadata=metadataFromBytes(path,source,cancelled,&info);
    return QImage(image.rgba.data(),int(image.width),int(image.height),int(image.width)*4,QImage::Format_RGBA8888).copy();
}
}
Record readMetadata(const QString& path,const std::function<bool()>& cancelled,QSemaphore* sourceReadSlots) {
    std::shared_ptr<ImageSourceBuffer> unused;
    return readMetadataWithBuffer(path,cancelled,sourceReadSlots,unused,0);
}
QImage readThumbnail(const QString& path,int edge,const std::function<bool()>& cancelled,Record* metadata,QSemaphore* sourceReadSlots) {
    if(supportedVideoFile(path)) {
        if(sourceReadSlots)sourceReadSlots->acquire();
        QSemaphoreReleaser releaseReadSlot(sourceReadSlots);
        checkCancelled(cancelled);
        return readVideoThumbnail(path,edge,cancelled,metadata);
    }
    const bool gif=QFileInfo(path).suffix().compare("gif",Qt::CaseInsensitive)==0;
    return thumbnailFromBytes(path,readSource(path,cancelled,sourceReadSlots,metadata!=nullptr,gif),edge,cancelled,metadata);
}
Catalog::Catalog(QObject* parent, int thumbnailCacheKiB) : QAbstractTableModel(parent) {
    cache_.setMaxCost(std::max(1,thumbnailCacheKiB));
    scans_.setMaxThreadCount(1);workers_.setMaxThreadCount(ThumbnailBudget); // Parallel decoding; sourceReadSlots_ bounds concurrent file reads.
}
Catalog::~Catalog() {
    epoch_->store(false);if(metadataToken_)metadataToken_->store(false);
    for(const auto& token:thumbnailJobs_)token->store(false);
    scans_.clear();workers_.clear();scans_.waitForDone();workers_.waitForDone();
    delete metadataTask_;qDeleteAll(thumbnailTasks_);
}
int Catalog::rowCount(const QModelIndex& parent) const { return parent.isValid()?0:records_.size()+duplicates_.size(); }
int Catalog::columnCount(const QModelIndex& parent) const { return parent.isValid()?0:ColumnCount; }
QVariant Catalog::headerData(int section, Qt::Orientation orientation, int role) const {
    static const QStringList headers = {"Name","Format","Dimensions","File size","Image date","Camera","Lens","ISO","Aperture","Shutter","Focal length","Transfer","Primaries","Bit depth","Status","Created","Modified","EXIF date","Width","Height","Max edge","Megapixels","Aspect ratio","HDR","Gain map","RAW","Full path","Error","Metadata warning"};
    if (orientation == Qt::Horizontal && role == Qt::DisplayRole && section >= 0 && section < headers.size()) return headers[section];
    return {};
}
QVariant Catalog::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rowCount()) return {};
    if (role == EntryRole) return entryKey(index.row());
    const auto& r = record(index.row());
    if (role == PathRole) return r.path;
    if (role == VideoRole) return r.video;
    if (role == RawRole) return r.raw;
    if (role == SummaryRole) return QStringList{dimensions(r), r.format, r.transfer}.filter(QRegularExpression(".+")).join(" · ");
    if (role == DetailsRole) {
        QStringList details;
        if(r.width>0&&r.height>0)details.append(dimensions(r));
        details.append(r.format);
        details.append(r.transfer);
        if(r.bytes>0)details.append(QLocale().formattedDataSize(r.bytes,2,QLocale::DataSizeSIFormat));
        if(r.bits>0)details.append(QString("%1-bit").arg(r.bits));
        details.append(r.primaries);
        if(r.hdr)details.append("HDR");
        if(r.gainmap)details.append("Gain map");
        if(r.raw)details.append("RAW");
        for(int column:{Camera,Lens,Iso,Aperture,Shutter,Focal,Captured,Created,Modified,ExifDate,Error,MetadataWarning}) {
            const auto value=data(this->index(index.row(),column),Qt::DisplayRole).toString();
            if(!value.isEmpty())details.append(value.simplified());
        }
        details.removeDuplicates();
        return details.filter(QRegularExpression(".+")).join(" · ");
    }
    if ((role == Qt::DecorationRole || role == ThumbnailRole) && index.column() == Name) {
        if(role==ThumbnailRole&&thumbnailFrame_&&!visibleThumbnails_.contains(r.path))
            const_cast<Catalog*>(this)->visibleThumbnails_.append(r.path);
        if (auto* image = cache_.object(r.path)) return QIcon(QPixmap::fromImage(*image));
        return {};
    }
    if (role != Qt::DisplayRole) return {};
    switch(index.column()) {
    case Name:return r.name; case Format:return r.format; case Dimensions:return dimensions(r);
    case Size:return QLocale().formattedDataSize(r.bytes); case Captured:return r.imageDate().toString("yyyy-MM-dd HH:mm:ss");
    case Created:return r.created.toString("yyyy-MM-dd HH:mm:ss");case Modified:return r.modified.toString("yyyy-MM-dd HH:mm:ss");case ExifDate:return r.captured.toString("yyyy-MM-dd HH:mm:ss");
    case Camera:return r.camera; case Lens:return r.lens; case Iso:return r.iso?QString::number(r.iso):QString{};
    case Aperture:return r.aperture>0?QString("f/%1").arg(r.aperture,0,'f',1):QString{};
    case Shutter:return r.shutter>0?(r.shutter<1?QString("1/%1 s").arg(std::round(1/r.shutter)):QString("%1 s").arg(r.shutter)):QString{};
    case Focal:return r.focal>0?QString("%1 mm").arg(r.focal):QString{};
    case Transfer:return r.transfer; case Primaries:return r.primaries; case Bits:return r.bits?QString::number(r.bits):QString{};
    case Width:return r.width>0?QString::number(r.width):QString{};
    case Height:return r.height>0?QString::number(r.height):QString{};
    case MaxEdge:return r.width>0&&r.height>0?QString::number(std::max(r.width,r.height)):QString{};
    case Megapixels:return r.width>0&&r.height>0?QString::number(double(r.width)*r.height/1e6,'f',2):QString{};
    case AspectRatio:return r.aspectRatio()>0?QString("%1:1").arg(r.aspectRatio(),0,'f',3):QString{};
    case Hdr:return r.inspected?QString(r.hdr?"Yes":"No"):QString{};
    case Gainmap:return r.inspected?QString(r.gainmap?"Yes":"No"):QString{};
    case Raw:return r.inspected?QString(r.raw?"Yes":"No"):QString{};
    case Path:return r.path;case Error:return r.error;case MetadataWarning:return r.metadataWarning;
    case Status:return r.status=="Failed"&&!r.error.trimmed().isEmpty()?r.status+" · "+r.error.simplified():r.status; default:return {};
    }
}
QStringList Catalog::paths(bool includeOutputOnly) const {
    QStringList out;
    for(const auto& record:records_)if(includeOutputOnly||isLibraryFile(record.path))out.append(record.path);
    return out;
}
const Record& Catalog::record(int row) const {
    return records_.at(isDuplicate(row)?find(duplicates_.at(row-fileCount()).path):row);
}
QString Catalog::entryKey(int row) const {
    return isDuplicate(row)?duplicates_.at(row-fileCount()).key:records_.at(row).path;
}
QString Catalog::addDuplicate(const QString& path) {
    if(find(path)<0)return {};
    const auto entry=QString(QChar(u'\0'))+QString::number(++nextDuplicate_);
    const int row=rowCount();
    beginInsertRows({},row,row);
    duplicates_.append({path,entry});
    endInsertRows();
    return entry;
}
void Catalog::removeDuplicates(const QSet<QString>& keys) {
    if(keys.isEmpty())return;
    for(int i=duplicates_.size()-1;i>=0;--i)if(keys.contains(duplicates_[i].key)) {
        const int row=fileCount()+i;
        beginRemoveRows({},row,row);
        duplicates_.removeAt(i);
        endRemoveRows();
    }
}
void Catalog::notifyDuplicates(int first,int last,const QList<int>& roles) {
    for(int i=0;i<duplicates_.size();++i) {
        const int source=find(duplicates_[i].path);
        if(source>=first&&source<=last) {
            const int row=fileCount()+i;
            emit dataChanged(index(row,0),index(row,ColumnCount-1),roles);
        }
    }
}
int Catalog::find(const QString& path) const {
    if(!rowIndexValid_) {
        rowsByPath_.clear();rowsByPath_.reserve(records_.size());
        for(int row=0;row<records_.size();++row)rowsByPath_.insert(records_[row].path,row);
        rowIndexValid_=true;
    }
    return rowsByPath_.value(path,-1);
}
void Catalog::addPaths(const QStringList& paths, bool recursive, bool includeVideos) {
    const auto epoch=scanEpoch_;
    ++scanning_;emit scanStateChanged(true);
    scans_.start([this,paths,recursive,includeVideos,epoch] {
        QVector<Record> batch;
        auto send=[&] {
            if(batch.isEmpty()||!epoch->load())return;
            auto ready=std::move(batch);batch.clear();
            QMetaObject::invokeMethod(this,[this,ready,epoch]{if(epoch->load())insertPaths(ready);},Qt::QueuedConnection);
        };
        auto add=[&](const QString& path,const QFileInfo& info,bool allowVideo) {
            const bool video=allowVideo&&supportedVideoFile(path);
            if(!video&&!supportedFile(path))return;
            batch.append(fileRecord(path,info,video));
        };
        for(const auto& path:paths) {
            if(!epoch->load())break;
            QFileInfo info(path);
            if(info.isDir()) {
                // Canonicalize the root once. NoSymLinks makes per-file
                // canonicalFilePath()/remote stat calls unnecessary.
                const auto root=info.canonicalFilePath();if(root.isEmpty())continue;
                QMetaObject::invokeMethod(this,[this,root,epoch]{if(epoch->load())emit folderDiscovered(root);},Qt::QueuedConnection);
                QDirIterator it(root,QDir::Files|QDir::Readable|QDir::NoSymLinks,recursive?QDirIterator::Subdirectories:QDirIterator::NoIteratorFlags);
                while(epoch->load()&&it.hasNext()) {
                    const auto file=it.next();if(!epoch->load())break;
                    add(file,it.fileInfo(),includeVideos);
                    if(batch.size()>=64)send();
                }
            } else if(info.isFile()&&(supportedFile(path)||supportedVideoFile(path)))add(info.canonicalFilePath(),info,true);
            else QMetaObject::invokeMethod(this,[this,path,epoch]{if(epoch->load())emit scanError("Skipped unsupported or missing file: "+path);},Qt::QueuedConnection);
        }
        send();QMetaObject::invokeMethod(this,[this,epoch]{if(epoch->load()){--scanning_;emit scanStateChanged(scanning_>0);}},Qt::QueuedConnection);
    });
}
void Catalog::addGeneratedImage(const QString& path) {
    insertPaths({fileRecord(path,QFileInfo(path))});
}
void Catalog::addOutputArtifacts(const QStringList& paths) {
    QVector<Record> records;
    records.reserve(paths.size());
    for(const auto& path:paths) {
        const QFileInfo file(path);
        if(!file.isFile())continue;
        const auto canonical=file.canonicalFilePath();
        if(canonical.isEmpty())continue;
        auto record=fileRecord(canonical,file,supportedVideoFile(path));
        record.status="Done";
        records.append(std::move(record));
    }
    insertPaths(records,true);
}
void Catalog::insertPaths(const QVector<Record>& paths,bool artifacts) {
    const auto epoch=epoch_;
    QVector<Record> additions;
    for(auto r:paths) {
        if(!epoch->load())break;
        const auto id=key(r.path);if(id.isEmpty())continue;
        if(known_.contains(id)){
            const bool changed=artifacts?!artifacts_.contains(r.path):artifactOnly_.remove(r.path);
            if(artifacts)artifacts_.insert(r.path);
            const int row=changed?find(r.path):-1;
            if(row>=0)emit dataChanged(index(row,0),index(row,ColumnCount-1));
            continue;
        }
        if(artifacts){artifacts_.insert(r.path);artifactOnly_.insert(r.path);}
        known_.insert(id);
        if(r.format=="JPG"||r.format=="JPE")r.format="JPEG";
        r.raw=!r.video&&!QSet<QString>{"EXR","HDR","RADIANCE","RGBE","XYZE","PIC","PFM","HEIC","HEIF","HEICS","HEIFS","HIF","PNG","WEBP","TIF","TIFF","BMP","GIF","JPEG","AVIF","JXL","JXR","WDP","HDP"}.contains(r.format);
        if(!r.video) {
            metadataQueue_.append(r.path);
            if(mayBeAnimatedImage(r.path)&&!animationFilename(r.path))pendingAnimationMetadata_.insert(r.path);
        }
        additions.append(std::move(r));
    }
    if(!additions.isEmpty()){
        beginInsertRows({},records_.size(),records_.size()+additions.size()-1);
        rowIndexValid_=false;records_+=additions;
        for(const auto& r:additions)if(r.video)videoPaths_.insert(r.path);
        endInsertRows();
    }
    // In browsing mode let the first paint schedule a combined thumbnail and
    // metadata read, rather than inspecting files before their thumbnails.
    if(backgroundMetadata_||animationFilterMetadata_)pumpMetadata();
}
bool Catalog::metadataWanted(const QString& path) const {
    if(backgroundMetadata_||visibleThumbnails_.contains(path))return true;
    if(animationFilterMetadata_&&pendingAnimationMetadata_.contains(path))return true;
    return false;
}
void Catalog::setBackgroundMetadata(bool enabled,bool animationFilter) {
    backgroundMetadata_=enabled;
    animationFilterMetadata_=animationFilter;
    if(metadataTask_&&!metadataWanted(metadataPath_))cancelMetadata();
    pumpMetadata();
}
void Catalog::cancelMetadata() {
    if(metadataToken_)metadataToken_->store(false);
    if(metadataTask_&&workers_.tryTake(metadataTask_)) {
        delete metadataTask_;metadataTask_=nullptr;metadataToken_.reset();metadataPath_.clear();
    }
}
void Catalog::pumpMetadata() {
    if(metadataTask_||!epoch_->load())return;
    QString path;
    auto standalone=[this](int row) {
        // A visible thumbnail supplies metadata from its source buffer. Only
        // failed thumbnails need a separate metadata fallback.
        if(row<0||records_[row].inspected)return false;
        const auto& record=records_[row];
        return !thumbnailJobs_.contains(record.path)&&(!visibleThumbnails_.contains(record.path)||record.thumbnailFailed);
    };
    for(const auto& candidate:visibleThumbnails_) {
        const int row=find(candidate);if(standalone(row)&&!records_[row].video){path=candidate;break;}
    }
    if(path.isEmpty()&&backgroundMetadata_)while(!metadataQueue_.isEmpty()) {
        const auto candidate=metadataQueue_.takeFirst();const int row=find(candidate);
        if(standalone(row)){path=candidate;break;}
    }
    const bool animationOnly=path.isEmpty()&&animationFilterMetadata_;
    if(animationOnly)for(const auto& candidate:pendingAnimationMetadata_)
        if(standalone(find(candidate))){path=candidate;break;}
    if(path.isEmpty())return;
    const auto epoch=epoch_;auto token=std::make_shared<std::atomic_bool>(true);
    metadataToken_=token;metadataPath_=path;
    const auto reusableLimit=pendingAnimationMetadata_.contains(path)?size_t(animationSources_.maxCost())*1024:0;
    metadataTask_=QRunnable::create([this,path,epoch,token,reusableLimit,animationOnly] {
        const auto cancelled=[epoch,token]{return !epoch->load()||!token->load();};
        std::shared_ptr<ImageSourceBuffer> source;
        Record result;
        if(animationOnly)result.animationHeader=probeAnimationHeader(path,cancelled,&sourceReadSlots_);
        else if(!cancelled())result=readMetadataWithBuffer(path,cancelled,&sourceReadSlots_,source,reusableLimit);
        QMetaObject::invokeMethod(this,[this,path,epoch,token,result=std::move(result),source=std::move(source),animationOnly]() mutable {
            delete metadataTask_;metadataTask_=nullptr;metadataToken_.reset();metadataPath_.clear();
            const int row=find(path);
            if(epoch->load()&&token->load()&&row>=0) {
                if(source) {
                    const auto cost=(source->bytes.size()+1023)/1024;
                    animationSources_.insert(path,new std::shared_ptr<ImageSourceBuffer>(std::move(source)),qsizetype(cost));
                }
                auto& old=records_[row];
                if(animationOnly)old.animationHeader=result.animationHeader;
                else {
                    keepBasicFileMetadata(result,old);result.status=old.status;result.error=old.error;result.thumbnailPending=old.thumbnailPending;result.thumbnailFailed=old.thumbnailFailed;
                    old=std::move(result);
                }
                pendingAnimationMetadata_.remove(path);emit dataChanged(index(row,0),index(row,ColumnCount-1));notifyDuplicates(row,row);
            }
            pumpThumbnails();pumpMetadata();
        },Qt::QueuedConnection);
    });
    metadataTask_->setAutoDelete(false);workers_.start(metadataTask_,0);
}
void Catalog::cancelScans() {
    scanEpoch_->store(false);scanEpoch_=std::make_shared<std::atomic_bool>(true);
    scans_.clear();scanning_=0;
}
void Catalog::clearLibrary() {
    if(artifacts_.isEmpty()){clear();return;}
    cancelScans();
    QStringList library;
    for(const auto& record:records_)if(isLibraryFile(record.path))library.append(record.path);
    removeFromCollection(library,false);
    emit scanStateChanged(false);
}
void Catalog::clear() {
    epoch_->store(false);epoch_=std::make_shared<std::atomic_bool>(true);
    cancelScans();metadataQueue_.clear();pendingAnimationMetadata_.clear();animationSources_.clear();visibleThumbnails_.clear();cancelMetadata();
    for(const auto& path:thumbnailJobs_.keys())cancelThumbnail(path);
    beginResetModel();records_.clear();duplicates_.clear();rowsByPath_.clear();rowIndexValid_=false;known_.clear();videoPaths_.clear();artifacts_.clear();artifactOnly_.clear();cache_.clear();endResetModel();
    emit scanStateChanged(false);
}
void Catalog::beginThumbnailFrame(const std::function<bool(const QModelIndex&)>& visible) {
    if(thumbnailFrameDepth_++==0){thumbnailVisible_=visible;thumbnailFrame_=true;}
}
void Catalog::endThumbnailFrame() {
    if(thumbnailFrameDepth_>1){--thumbnailFrameDepth_;return;}
    // Painting can trigger layout probes too. Check geometry after layout has
    // finished, with collection disabled to avoid recursive decoration probes.
    thumbnailFrame_=false;
    QSet<QString> visibleDuplicates;
    for(int i=0;i<duplicates_.size();++i)if(thumbnailVisible_(index(fileCount()+i,Name)))
        visibleDuplicates.insert(duplicates_[i].path);
    for(int i=visibleThumbnails_.size()-1;i>=0;--i) {
        const auto path=visibleThumbnails_[i];const int row=find(path);
        if(row<0||(!visibleDuplicates.contains(path)&&!thumbnailVisible_(index(row,Name)))) {
            cancelThumbnail(path);
            visibleThumbnails_.removeAt(i);
        }
    }
    thumbnailVisible_={};thumbnailFrameDepth_=0;
    if(metadataTask_&&!metadataWanted(metadataPath_))cancelMetadata();
    fitThumbnailCache();pumpThumbnails();pumpMetadata();
}
void Catalog::cancelThumbnail(const QString& path) {
    if(auto token=thumbnailJobs_.value(path))token->store(false);
    auto* task=thumbnailTasks_.value(path);
    if(task&&workers_.tryTake(task)) {
        delete task;thumbnailTasks_.remove(path);thumbnailJobs_.remove(path);
        const int row=find(path);if(row>=0)records_[row].thumbnailPending=false;
    }
}
void Catalog::fitThumbnailCache() {
    // All visible images must coexist in the cache. Otherwise completion of
    // later cells evicts early ones, and pumpThumbnails re-decodes them forever.
    // Include six in-flight images and rounded-up KiB costs in the budget.
    const qint64 count=std::max<qint64>(1,visibleThumbnails_.size()+ThumbnailBudget);
    const qint64 bytesPerImage=qint64(cache_.maxCost())*1024/count;
    thumbnailEdge_=std::clamp(int(std::sqrt(std::max<qint64>(4,bytesPerImage-1023)/4.0)),1,384);
    bool shrink=false;
    for(const auto& path:visibleThumbnails_)if(auto* image=cache_.object(path))
        shrink|=std::max(image->width(),image->height())>thumbnailEdge_;
    if(!shrink)return; // The lookups above also refresh visible LRU entries.
    QMap<QString,QImage> visible;
    for(const auto& path:visibleThumbnails_)if(auto* image=cache_.take(path)) {
        auto ready=*image;delete image;
        if(std::max(ready.width(),ready.height())>thumbnailEdge_)ready=ready.scaled(thumbnailEdge_,thumbnailEdge_,Qt::KeepAspectRatio,Qt::SmoothTransformation);
        visible.insert(path,ready);
    }
    // Reinsert visible images last, protecting them from offscreen LRU entries.
    for(auto it=visible.cbegin();it!=visible.cend();++it)
        cache_.insert(it.key(),new QImage(it.value()),std::max<qint64>(1,(it.value().sizeInBytes()+1023)/1024));
}
void Catalog::pumpThumbnails() {
    // Six submitted thumbnail jobs total, with parallel decoding and up to two concurrent reads. Queued
    // jobs carry cancellation tokens so scrolling never decodes stale cells.
    for(const auto& path:visibleThumbnails_) {
        if(thumbnailJobs_.size()>=ThumbnailBudget)break;
        const int row=find(path);if(row<0)continue;
        auto& record=records_[row];
        if(cache_.contains(path)||record.thumbnailFailed||thumbnailJobs_.contains(path))continue;
        // The animation filter can inspect a source before the grid can show it.
        if(path==metadataPath_&&pendingAnimationMetadata_.contains(path))continue;
        const auto* buffered=animationSources_.object(path);
        auto source=buffered?*buffered:std::shared_ptr<ImageSourceBuffer>{};
        record.thumbnailPending=true;
        auto token=std::make_shared<std::atomic_bool>(true);thumbnailJobs_.insert(path,token);
        // Reuse metadata's buffer when available. Otherwise open the source
        // only after the runnable starts and checks cancellation.
        const int edge=thumbnailEdge_;const bool collectMetadata=!record.inspected;
        auto* task=QRunnable::create([this,path,token,edge,collectMetadata,source=std::move(source)] {
            QImage image;QString error;Record metadata;
            if(token->load()) {
                try {
                    const auto cancelled=[token]{return !token->load();};
                    image=source?thumbnailFromBytes(path,*source,edge,cancelled,nullptr)
                                :readThumbnail(path,edge,cancelled,collectMetadata?&metadata:nullptr,&sourceReadSlots_);
                }
                catch(const std::exception& e) {
                    error=QString::fromUtf8(e.what());
                    if(collectMetadata&&supportedVideoFile(path))metadata.inspected=true;
                }
            }
            QMetaObject::invokeMethod(this,[this,path,token,image,error,metadata=std::move(metadata)]() mutable {
                thumbnailJobs_.remove(path);
                delete thumbnailTasks_.take(path);
                const int row=find(path);
                if(row>=0) {
                    auto& r=records_[row];r.thumbnailPending=false;
                    if(token->load()) {
                        animationSources_.remove(path);
                        const bool updated=metadata.inspected&&!r.inspected;
                        if(updated){keepBasicFileMetadata(metadata,r);metadata.status=r.status;metadata.error=r.error;r=std::move(metadata);pendingAnimationMetadata_.remove(path);}
                        r.thumbnailFailed=image.isNull();
                        if(!image.isNull()) {
                            auto ready=image;
                            if(std::max(ready.width(),ready.height())>thumbnailEdge_)ready=ready.scaled(thumbnailEdge_,thumbnailEdge_,Qt::KeepAspectRatio,Qt::SmoothTransformation);
                            cache_.insert(path,new QImage(ready),std::max<qint64>(1,(ready.sizeInBytes()+1023)/1024));
                        }
                        else if(r.metadataWarning.isEmpty())r.metadataWarning="Thumbnail: "+error;
                        if(updated)emit dataChanged(index(row,0),index(row,ColumnCount-1));
                        else emit dataChanged(index(row,0),index(row,0),{Qt::DecorationRole});
                        notifyDuplicates(row,row,updated?QList<int>{}:QList<int>{Qt::DecorationRole});
                    }
                }
                pumpThumbnails();pumpMetadata();
            },Qt::QueuedConnection);
        });
        // Own the runnable until completion, avoiding tryTake's documented
        // pointer-reuse race with automatically deleted runnables.
        task->setAutoDelete(false);thumbnailTasks_.insert(path,task);workers_.start(task,1);
    }
}
void Catalog::removeFromCollection(const QStringList& paths,bool artifacts) {
    QStringList removed;
    for(const auto& path:paths) {
        const int row=find(path);
        if(row<0)continue;
        if(artifacts) {
            artifacts_.remove(path);
            if(artifactOnly_.contains(path)){removed.append(path);continue;}
        }else {
            if(!artifacts_.contains(path)){removed.append(path);continue;}
            artifactOnly_.insert(path);
        }
        emit dataChanged(index(row,0),index(row,ColumnCount-1));
    }
    removePaths(removed);
}
void Catalog::removePaths(const QStringList& paths) {
    if(paths.isEmpty())return;
    const QSet<QString> removal(paths.begin(),paths.end());
    if(!records_.isEmpty()&&std::all_of(records_.cbegin(),records_.cend(),[&](const Record& r){return removal.contains(r.path);})) {clear();return;}
    QSet<QString> removedDuplicates;
    for(const auto& duplicate:duplicates_)if(removal.contains(duplicate.path))removedDuplicates.insert(duplicate.key);
    removeDuplicates(removedDuplicates);
    if(removal.contains(metadataPath_))cancelMetadata();
    for(int i=records_.size()-1;i>=0;--i)if(removal.contains(records_[i].path)) {
        const auto path=records_[i].path;
        pendingAnimationMetadata_.remove(path);
        animationSources_.remove(path);
        visibleThumbnails_.removeAll(path);cancelThumbnail(path);
        beginRemoveRows({},i,i);videoPaths_.remove(path);artifacts_.remove(path);artifactOnly_.remove(path);records_.removeAt(i);rowIndexValid_=false;known_.remove(key(path));cache_.remove(path);endRemoveRows();
    }
    pumpMetadata();
}
void Catalog::setStatus(const QString& path,const QString& status,const QString& error) {
    const int row=find(path);if(row<0)return;records_[row].status=status;records_[row].error=error;
    if(statusUpdateDepth_) {
        firstStatusRow_=firstStatusRow_<0?row:std::min(firstStatusRow_,row);
        lastStatusRow_=std::max(lastStatusRow_,row);
    } else {
        emit dataChanged(index(row,Status),index(row,Error),{Qt::DisplayRole});
        notifyDuplicates(row,row,{Qt::DisplayRole});
    }
}
void Catalog::beginStatusUpdates() {++statusUpdateDepth_;}
void Catalog::endStatusUpdates() {
    if(!statusUpdateDepth_||--statusUpdateDepth_)return;
    const int first=firstStatusRow_,last=lastStatusRow_;firstStatusRow_=lastStatusRow_=-1;
    if(first>=0) {
        emit dataChanged(index(first,Status),index(last,Error),{Qt::DisplayRole});
        notifyDuplicates(first,last,{Qt::DisplayRole});
    }
}
CatalogFilter::CatalogFilter(QObject* parent):QSortFilterProxyModel(parent) {
    setDynamicSortFilter(true);setSortCaseSensitivity(Qt::CaseInsensitive);
    auto invalidateCount=[this]{imageCount_=-1;};
    connect(this,&QAbstractItemModel::rowsInserted,this,invalidateCount);
    connect(this,&QAbstractItemModel::rowsRemoved,this,invalidateCount);
    connect(this,&QAbstractItemModel::modelReset,this,invalidateCount);
    connect(this,&QAbstractItemModel::layoutChanged,this,invalidateCount);
}
int CatalogFilter::imageCount() const {
    const auto* catalog=qobject_cast<const Catalog*>(sourceModel());
    if(!catalog||filter_.videosOnly)return 0;
    if(catalog->videoPaths().isEmpty())return rowCount();
    if(catalog->videoPaths().size()==catalog->fileCount())return 0;
    if(imageCount_>=0)return imageCount_;
    imageCount_=0;
    for(int row=0;row<rowCount();++row)
        imageCount_+=!catalog->record(mapToSource(index(row,0)).row()).video;
    return imageCount_;
}
CatalogFilter::FilenamePredicate CatalogFilter::parseFilenameFilter(QStringView expression,int depth) {
    expression=expression.trimmed();
    if(depth<64) {
        for(const QStringView separator:{QStringView(u"||"),QStringView(u"&&")}) {
            const auto parts=splitFilenameFilter(expression,separator);
            if(parts.size()<2)continue;
            QList<FilenamePredicate> terms;
            for(const auto part:parts)if(auto term=parseFilenameFilter(part,depth+1))terms.append(std::move(term));
            if(terms.size()<2)return terms.isEmpty()?FilenamePredicate{}:std::move(terms.front());
            return [terms=std::move(terms),any=separator==u"||"](QStringView name,MediaType type) {
                const auto matches=[&](const auto& term){return term(name,type);};
                return any?std::any_of(terms.cbegin(),terms.cend(),matches):std::all_of(terms.cbegin(),terms.cend(),matches);
            };
        }
    }
    const bool exclude=expression.startsWith(u'!');
    if(exclude)expression=expression.sliced(1).trimmed();
    if(expression.isEmpty())return {};
    if(depth<64&&enclosedFilenameGroup(expression)) {
        const auto inner=expression.sliced(1,expression.size()-2).trimmed();
        // Plain parenthesized text such as "(1)" remains a filename substring.
        if(inner.contains(u"||")||inner.contains(u"&&")||inner.startsWith(u'$')) {
            if(auto group=parseFilenameFilter(inner,depth+1))
                return [group=std::move(group),exclude](QStringView name,MediaType type){return group(name,type)!=exclude;};
        }
    }
    const auto token=expression.toString().toLower();
    const auto type=token=="$img"?MediaType::image:token=="$vid"?MediaType::video:token=="$gif"?MediaType::animation:MediaType::none;
    filenameUsesAnimation_|=type==MediaType::image||type==MediaType::animation;
    return [text=expression.toString(),type,exclude](QStringView name,MediaType actual) {
        if(type==MediaType::none)return name.contains(text,Qt::CaseInsensitive)!=exclude;
        if(actual==MediaType::unknown&&type!=MediaType::video)return false;
        return (type==actual)!=exclude;
    };
}
void CatalogFilter::setFilter(const Filter& filter) {
    if(filter.filenameOnly!=filter_.filenameOnly||filter.text!=filter_.text) {
        filenameUsesAnimation_=false;
        filenameFilter_=filter.filenameOnly?parseFilenameFilter(filter.text):FilenamePredicate{};
    }
    if(filter_.manualOrder!=filter.manualOrder&&hasManualOrder()) {
        filter_=filter;
        invalidate();
        return;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    filter_=filter;
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
    filter_=filter;
    invalidateFilter();
#endif
}
CatalogFilter::MediaType CatalogFilter::mediaType(const Record& record) {
    if(record.video)return MediaType::video;
    if(record.animated||animationFilename(record.path))return MediaType::animation;
    if(record.animationHeader.has_value())return *record.animationHeader?MediaType::animation:MediaType::image;
    if(!record.inspected&&mayBeAnimatedImage(record.path))return MediaType::unknown;
    return MediaType::image;
}
QModelIndexList CatalogFilter::sortedEntries(const QSet<QString>& paths) const {
    const auto* catalog=static_cast<const Catalog*>(sourceModel());
    QList<QModelIndex> indexes;
    indexes.reserve(paths.size());
    for(int row=0;row<catalog->rowCount();++row)
        if(paths.contains(catalog->entryKey(row)))indexes.append(catalog->index(row,sortColumn()));
    std::sort(indexes.begin(),indexes.end(),[this](const QModelIndex& lhs,const QModelIndex& rhs){
        return sortOrder()==Qt::AscendingOrder?lessThan(lhs,rhs):lessThan(rhs,lhs);
    });
    return indexes;
}
void CatalogFilter::setManualOrder(const QStringList& paths) {
    if(manualPositions_.isEmpty()&&paths.isEmpty())return;
    QHash<QString,int> positions;
    positions.reserve(paths.size());
    for(int position=0;position<paths.size();++position)positions.insert(paths.at(position),position);
    if(positions==manualPositions_)return;
    manualPositions_=std::move(positions);
    if(filter_.manualOrder)invalidate();
}
QString catalogFieldKey(int column) {
    static const QStringList keys={"name","format","dimensions","size","date","camera","lens","iso","aperture","shutter","focal","transfer","primaries","bits","status","created","modified","exifdate","width","height","maxedge","megapixels","aspect","hdr","gainmap","raw","path","error","metadatawarning"};
    return keys.value(column);
}
bool CatalogFilter::filterAcceptsRow(int row,const QModelIndex&) const {
    const auto* catalog=static_cast<const Catalog*>(sourceModel());const auto& f=filter_;
    if(!f.manualOrder&&catalog->isDuplicate(row))return false;
    const auto& r=catalog->record(row);
    if(f.videosOnly&&!r.video)return false;
    if(f.artifactsOnly&&!catalog->isOutputArtifact(r.path))return false;
    if(f.libraryOnly&&!catalog->isLibraryFile(r.path))return false;
    if(f.restrictPaths&&!f.paths.contains(f.manualOrder?catalog->entryKey(row):r.path))return false;
    if(f.status==4&&r.status!="Failed")return false;
    if(filenameFilter_) {
        const auto type=needsAnimationMetadata()?mediaType(r):r.video?MediaType::video:MediaType::none;
        const auto filename=QFileInfo(r.path).fileName();
        if(!filenameFilter_(filename,type))return false;
    }
    const bool needHaystack=!f.search.trimmed().isEmpty()||(!f.filenameOnly&&!f.text.trimmed().isEmpty());
    const QString haystack=needHaystack?r.path+" "+r.format+" "+dimensions(r)+" "+r.camera+" "+r.lens+" "+r.transfer+" "+r.primaries+" "+r.status+" "+QString::number(r.bits)+" bit "+r.exif.keys().join(' ')+" "+r.exif.values().join(' '):QString{};
    static const QRegularExpression terms(R"((?:(name|format|dimensions|size|date|camera|lens|iso|aperture|shutter|focal|transfer|primaries|bits|status|created|modified|exifdate|width|height|maxedge|megapixels|aspect|hdr|gainmap|raw|path|error|metadatawarning):)?("(?:\\.|[^"\\])*"|[^\s]+))");
    auto matches=terms.globalMatch(f.search);
    while(matches.hasNext()) {
        const auto match=matches.next();const auto field=match.captured(1);auto value=match.captured(2);
        if(value.startsWith('"')&&value.endsWith('"')) {
            const auto quoted=value.mid(1,value.size()-2);value.clear();
            for(int i=0;i<quoted.size();++i){if(quoted[i]=='\\'&&i+1<quoted.size()&&(quoted[i+1]=='\\'||quoted[i+1]=='"'))++i;value+=quoted[i];}
        }
        if(!field.isEmpty()) {
            int column=0;while(column<Catalog::ColumnCount&&catalogFieldKey(column)!=field)++column;
            if(column==Catalog::ColumnCount||sourceModel()->index(row,column).data().toString().compare(value,Qt::CaseInsensitive)!=0)return false;
        } else if(!haystack.contains(value,Qt::CaseInsensitive))return false;
    }
    if(!f.format.isEmpty()) {
        bool matched=false;
        const auto formats=f.format.toLower().split(QRegularExpression("[,;\\s]+"),Qt::SkipEmptyParts);
        for(auto format:formats) {
            if(format.startsWith('.'))format.remove(0,1);
            if(format=="jpg"||format=="jpe")format="jpeg";
            if(format=="wdp"||format=="hdp")format="jxr";
            if((format=="raw"&&r.raw)||r.format.compare(format,Qt::CaseInsensitive)==0||QFileInfo(r.path).suffix().compare(format,Qt::CaseInsensitive)==0){matched=true;break;}
        }
        if(!matched)return false;
    }
    if(f.range=="RAW"&&!r.raw)return false;
    const bool hdr=r.hdr;
    if(f.range=="HDR"&&(!hdr||r.raw))return false;
    if(f.range=="SDR"&&(hdr||r.raw||r.transfer.isEmpty()))return false;
    if(r.width<f.minWidth||r.height<f.minHeight||std::max(r.width,r.height)<f.minMaxEdge||double(r.width)*r.height/1e6<f.minMegapixels)return false;
    const auto imageDate=r.imageDate().date();
    if(f.from.isValid()&&(!imageDate.isValid()||imageDate<f.from))return false;
    if(f.to.isValid()&&(!imageDate.isValid()||imageDate>f.to))return false;
    if(f.today&&imageDate!=QDate::currentDate())return false;
    if(f.filenameOnly)return true;
    if(f.literalText)return haystack.contains(f.text.trimmed(),Qt::CaseInsensitive);
    for(const auto& word:f.text.split(' ',Qt::SkipEmptyParts))if(!haystack.contains(word,Qt::CaseInsensitive))return false;
    return true;
}
bool CatalogFilter::lessThan(const QModelIndex& left,const QModelIndex& right) const {
    const auto* model=static_cast<Catalog*>(sourceModel());const auto& a=model->record(left.row());const auto& b=model->record(right.row());
    if(filter_.manualOrder&&hasManualOrder()) {
        const int first=manualPositions_.value(model->entryKey(left.row()),manualPositions_.size());
        const int second=manualPositions_.value(model->entryKey(right.row()),manualPositions_.size());
        if(first!=second)return sortOrder()==Qt::AscendingOrder?first<second:first>second;
    }
    if(a.path==b.path)return sortOrder()==Qt::AscendingOrder?left.row()<right.row():left.row()>right.row();
    auto numeric=[&](double x,double y){return x==y?a.path<b.path:x<y;};
    switch(left.column()) {
    case Catalog::Width:return numeric(a.width,b.width);case Catalog::Height:return numeric(a.height,b.height);
    case Catalog::MaxEdge:return numeric(std::max(a.width,a.height),std::max(b.width,b.height));
    case Catalog::AspectRatio:return numeric(a.aspectRatio(),b.aspectRatio());
    case Catalog::Hdr:return numeric(a.hdr,b.hdr);case Catalog::Gainmap:return numeric(a.gainmap,b.gainmap);case Catalog::Raw:return numeric(a.raw,b.raw);
    case Catalog::Megapixels:case Catalog::Dimensions:return numeric(double(a.width)*a.height,double(b.width)*b.height);
    case Catalog::Size:return numeric(a.bytes,b.bytes);case Catalog::Captured:return a.imageDate()==b.imageDate()?a.path<b.path:a.imageDate()<b.imageDate();
    case Catalog::Created:return a.created==b.created?a.path<b.path:a.created<b.created;
    case Catalog::Modified:return a.modified==b.modified?a.path<b.path:a.modified<b.modified;
    case Catalog::ExifDate:return a.captured==b.captured?a.path<b.path:a.captured<b.captured;
    case Catalog::Iso:return numeric(a.iso,b.iso);case Catalog::Aperture:return numeric(a.aperture,b.aperture);case Catalog::Shutter:return numeric(a.shutter,b.shutter);
    case Catalog::Focal:return numeric(a.focal,b.focal);case Catalog::Bits:return numeric(a.bits,b.bits);default: {
        const int c=QString::localeAwareCompare(sourceModel()->data(left).toString().toCaseFolded(),sourceModel()->data(right).toString().toCaseFolded());return c==0?a.path<b.path:c<0;
    }}
}
}
