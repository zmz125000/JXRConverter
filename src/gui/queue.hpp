#pragma once
#include "jxrc/converter.hpp"
#include "video_conversion.hpp"
#include "animation_conversion.hpp"
#include <QObject>
#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QThreadPool>
#include <QString>
#include <QVector>
#include <functional>
#include <atomic>
#include <optional>

namespace jxrc::gui {
struct Job { QString input, output; Options options; qint64 batch = 0; bool preserve_original_date = false; QString preparation_error = {}; bool skip_existing = false; std::optional<VideoOutput> video = {}; std::optional<AnimationOutput> animation = {}; int parallelism = 1; bool rename_frame_conflicts = false; };
int coreCount();
int recommendedWorkers(int cores);
bool hdrInput(const QString& path);
bool needsHdrInspection(const QString& path);
bool mayBeAnimatedImage(const QString& path);
bool mayHaveGainMap(const QString& path);
bool gainMapInput(const QString& path);
QString outputDateFolder();
struct OutputLayout {
    bool converted_subfolder = true;
    bool format_subfolders = false;
    QString date_subfolder;
    bool parent_subfolders = false;
    bool flatten_subfolders = false;
    QString job_subfolder;
    bool source_folder = false;
    bool rename_conflicts = false;
    bool preserve_original_date = false;
    QSet<QString> raw_inputs; // Catalog-identified RAW, including TIFF sensor containers.
};
QString outputFolder(const QString& input, const QString& directory, Target target, const OutputLayout& layout);
QString outputFolder(const QString& input, const QString& directory, const QString& extension, const OutputLayout& layout);
QVector<Job> makeJobs(const QStringList& inputs, const QString& directory, const Options& options, const OutputLayout& layout = {}, bool* numbered = nullptr);
QVector<Job> makeVideoJobs(const QStringList&,const QString&,const Options&,const VideoOutput&,const OutputLayout&);
Job makeAnimationJob(const QString&, const Options&, AnimationOutput, const OutputLayout&);
bool outputExists(const QString& path);
class ConversionQueue : public QObject {
    Q_OBJECT
public:
    using Convert = std::function<Result(const std::filesystem::path&, const std::filesystem::path&, const Options&)>;
    explicit ConversionQueue(QObject* parent = nullptr, Convert converter = {});
    ~ConversionQueue() override;
    void start(QVector<Job> jobs, int parallelism, int cores = coreCount());
    void enqueue(QVector<Job> jobs, int parallelism, int cores = coreCount());
    void enqueueNext(QVector<Job> jobs, int parallelism, int cores = coreCount());
    void cancelPending();
    void cancelBatch(qint64 batch);
    bool hasPendingBatch(qint64 batch) const;
    bool hasRunningBatch(qint64 batch) const;
    bool hasRunningMedia(qint64 batch) const;
    qint64 runningBatch() const;
    void cancelPendingFor(const QStringList& inputs);
    bool hasPendingFor(const QStringList& inputs) const;
    bool busy() const { return active_ > 0 || next_ < jobs_.size(); }
    int skipped() const { return skipped_; }
    int failed() const { return failed_; }
    int total() const { return jobs_.size(); }
signals:
    void statusBatchStarted();
    void statusBatchFinished();
    void statusChanged(const QString& path, const QString& state, const QString& detail);
    void outputStarted(qint64 batch, const QString& input, const QString& output);
    void artifactsPublished(const QStringList& paths);
    void outputFinished(qint64 batch, const QString& input, const QString& output, const QString& state);
    void mediaProgress(const QString& output, int percent);
    void progress(int finished, int total, int active);
    void batchFinished(int succeeded, int failed, int cancelled);
private:
    void pump();
    void cancelPendingMatching(const QSet<QString>* inputs, qint64 batch = -1);
    void recordPending(const Job&);
    void updateJobStatus(const Job&, const QString& state);
    void finishFile(const Job&, const QString& error, bool cancelled, bool skipped = false, const QString& actualOutput = {});
    void finishInput(const QString&, const QString& output, const QString& error, bool cancelled, bool skipped);
    QVector<Job> jobs_;
    int next_ = 0, active_ = 0, finished_ = 0, succeeded_ = 0, failed_ = 0, cancelled_ = 0, skipped_ = 0;
    QThreadPool pool_;
    Convert converter_;
    int cores_ = 1, activeThreads_ = 0;
    QSet<QString> activeInputs_;
    QHash<QString,QString> activeOutputs_;
    QHash<QString,qint64> activeBatches_;
    QHash<QString,std::shared_ptr<std::atomic_bool>> activeMedia_;
    QHash<QString,QSet<qint64>> batchAliases_;
    QHash<QString,std::shared_ptr<ConversionSession>> sessions_;
    QHash<QString,std::shared_ptr<QDateTime>> originalDates_;
    QHash<QString, int> remaining_, fileCancelled_, fileSkipped_, fileSucceeded_;
    QHash<QString, QString> fileErrors_;
};
}
