#pragma once
#include <QAbstractTableModel>
#include <QCache>
#include <QDateTime>
#include <QImage>
#include <QMap>
#include <QSemaphore>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QThreadPool>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
class QRunnable;

namespace jxrc::gui {
struct ImageSourceBuffer;
struct Record {
    QString path, name, format, camera, lens, transfer, primaries;
    QString status = "Ready", error, metadataWarning;
    qint64 bytes = 0;
    int width = 0, height = 0, bits = 0, iso = 0;
    double aperture = 0, shutter = 0, focal = 0;
    double displayAspect = 0;
    bool animated = false, video = false, raw = false, gainmap = false, hdr = false, inspected = false, thumbnailPending = false, thumbnailFailed = false;
    std::optional<bool> animationHeader;
    QDateTime captured, created, modified;
    QDateTime imageDate() const { return captured.isValid()?captured:modified.isValid()?modified:created; }
    double aspectRatio() const { return displayAspect>0?displayAspect:height>0?double(width)/height:0; }
    QMap<QString, QString> exif;
};
bool supportedFile(const QString& path);
Record readMetadata(const QString& path, const std::function<bool()>& cancelled = {}, QSemaphore* sourceReadSlots = nullptr);
QImage readThumbnail(const QString& path, int edge = 384, const std::function<bool()>& cancelled = {}, Record* metadata = nullptr, QSemaphore* sourceReadSlots = nullptr);

class Catalog : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Format, Dimensions, Size, Captured, Camera, Lens, Iso, Aperture, Shutter, Focal, Transfer, Primaries, Bits, Status, Created, Modified, ExifDate, Width, Height, MaxEdge, Megapixels, AspectRatio, Hdr, Gainmap, Raw, Path, Error, MetadataWarning, ColumnCount };
    enum Role { PathRole = Qt::UserRole + 1, SummaryRole, RawRole, ThumbnailRole, DetailsRole, VideoRole, EntryRole };
    explicit Catalog(QObject* parent = nullptr, int thumbnailCacheKiB = 128*1024);
    ~Catalog() override;
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    const Record& record(int row) const;
    int fileCount() const { return records_.size(); }
    bool isDuplicate(int row) const { return row>=fileCount(); }
    static bool isDuplicateEntry(const QString& key) { return key.startsWith(QChar(u'\0')); }
    QString entryKey(int row) const;
    QString addDuplicate(const QString& path);
    void removeDuplicates(const QSet<QString>& keys);
    QStringList paths(bool includeOutputOnly = false) const;
    void addPaths(const QStringList& paths, bool recursive = true, bool includeVideos = true);
    void addGeneratedImage(const QString& path);
    void addOutputArtifacts(const QStringList& paths);
    void removeFromCollection(const QStringList& paths, bool artifacts);
    bool isOutputArtifact(const QString& path) const { return artifacts_.contains(path); }
    bool isLibraryFile(const QString& path) const { return !artifactOnly_.contains(path); }
    int libraryCount() const { return fileCount()-artifactOnly_.size(); }
    int artifactCount() const { return artifacts_.size(); }
    const QSet<QString>& videoPaths() const { return videoPaths_; }
    void removePaths(const QStringList& paths);
    void clearLibrary();
    void clear();
    void setBackgroundMetadata(bool enabled, bool animationFilter = false);
    void setStatus(const QString& path, const QString& status, const QString& error = {});
    void beginStatusUpdates();
    void endStatusUpdates();
    // Layout probes never enqueue work; views bracket actual painting instead.
    void beginThumbnailFrame(const std::function<bool(const QModelIndex&)>& visible);
    void endThumbnailFrame();
    int thumbnailJobCount() const { return thumbnailJobs_.size(); }
    int thumbnailCacheCost() const { return cache_.totalCost(); }
    int metadataJobCount() const { return metadataTask_?1:0; }
    bool scanning() const { return scanning_ > 0; }
signals:
    void scanStateChanged(bool scanning);
    void scanError(const QString& error);
    void folderDiscovered(const QString& path);
private:
    void insertPaths(const QVector<Record>& paths, bool artifacts = false);
    void notifyDuplicates(int first,int last,const QList<int>& roles = {});
    void pumpThumbnails();
    void cancelThumbnail(const QString& path);
    void fitThumbnailCache();
    void pumpMetadata();
    void cancelMetadata();
    void cancelScans();
    bool metadataWanted(const QString& path) const;
    int find(const QString& path) const;
    QVector<Record> records_;
    struct Duplicate {QString path,key;};
    QVector<Duplicate> duplicates_;
    quint64 nextDuplicate_ = 0;
    mutable QHash<QString,int> rowsByPath_;
    mutable bool rowIndexValid_ = false;
    int statusUpdateDepth_ = 0, firstStatusRow_ = -1, lastStatusRow_ = -1;
    QSet<QString> known_, videoPaths_, artifacts_, artifactOnly_, pendingAnimationMetadata_;
    QThreadPool scans_, workers_;
    QSemaphore sourceReadSlots_{2}; // At most two source handles, shared by thumbnails and metadata.
    static constexpr int ThumbnailBudget = 6;
    std::shared_ptr<std::atomic_bool> epoch_ = std::make_shared<std::atomic_bool>(true);
    std::shared_ptr<std::atomic_bool> scanEpoch_ = std::make_shared<std::atomic_bool>(true);
    std::shared_ptr<std::atomic_bool> metadataToken_;
    QStringList metadataQueue_;
    QString metadataPath_;
    QRunnable* metadataTask_ = nullptr;
    bool backgroundMetadata_ = true, animationFilterMetadata_ = false;
    QCache<QString,std::shared_ptr<ImageSourceBuffer>> animationSources_{32*1024}; // Source bytes in KiB.
    QCache<QString, QImage> cache_{128*1024}; // 128 MiB of 8-bit RGBA thumbnails; costs in KiB.
    QStringList visibleThumbnails_;
    QMap<QString, std::shared_ptr<std::atomic_bool>> thumbnailJobs_;
    QMap<QString, QRunnable*> thumbnailTasks_;
    int thumbnailEdge_ = 384;
    bool thumbnailFrame_ = false;
    int thumbnailFrameDepth_ = 0;
    std::function<bool(const QModelIndex&)> thumbnailVisible_;
    int scanning_ = 0;
};
QString catalogFieldKey(int column);
struct Filter {
    QString search, text, format, range;
    int status = 0; // All or Failed (4).
    bool restrictPaths = false, videosOnly = false, manualOrder = false, artifactsOnly = false, libraryOnly = false;
    QSet<QString> paths;
    int minWidth = 0, minHeight = 0, minMaxEdge = 0;
    double minMegapixels = 0;
    bool literalText = false, today = false;
    bool filenameOnly = false; // Instant filename filter with &&, || and !.
    QDate from, to;
};
class CatalogFilter : public QSortFilterProxyModel {
    Q_OBJECT
public:
    explicit CatalogFilter(QObject* parent = nullptr);
    void setFilter(const Filter& filter);
    const Filter& filter() const { return filter_; }
    QModelIndexList sortedEntries(const QSet<QString>& paths) const;
    void setManualOrder(const QStringList& paths);
    bool hasManualOrder() const { return !manualPositions_.isEmpty(); }
    int imageCount() const;
    bool needsAnimationMetadata() const { return filenameUsesAnimation_; }
protected:
    bool filterAcceptsRow(int row, const QModelIndex& parent) const override;
    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override;
private:
    Filter filter_;
    enum class MediaType { none, image, video, animation, unknown };
    static MediaType mediaType(const Record& record);
    using FilenamePredicate = std::function<bool(QStringView,MediaType)>;
    FilenamePredicate parseFilenameFilter(QStringView expression,int depth=0);
    FilenamePredicate filenameFilter_;
    bool filenameUsesAnimation_ = false;
    QHash<QString,int> manualPositions_;
    mutable int imageCount_ = -1;
};
}
