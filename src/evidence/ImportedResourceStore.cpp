#include "ImportedResourceStore.h"
#include "EvidenceStore.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QObject>
#include <QThreadPool>
#include <QUuid>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

namespace NovaTerm::Evidence {
namespace {

bool safeFile(const QString& path)
{
    QFileInfo file(path);
    if (!file.isAbsolute() || !file.isFile() || file.isSymLink())
        return false;
    auto parent = file.dir();
    for (;;) {
        const QFileInfo info(parent.absolutePath());
        if (info.isSymLink())
            return false;
        if (parent.isRoot())
            return true;
        if (!parent.cdUp())
            return false;
    }
}

std::optional<QByteArray> readFile(const QString& path)
{
    if (!safeFile(path))
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)
        || file.size() > ImportedResourceStore::MaxFileBytes) {
        return {};
    }
    auto bytes = file.read(ImportedResourceStore::MaxFileBytes + 1);
    if (file.error() != QFileDevice::NoError
        || bytes.size() > ImportedResourceStore::MaxFileBytes
        || !safeFile(path)) {
        return {};
    }
    return bytes;
}

} // namespace

struct ImportedResourceStore::State
{
    struct Entry
    {
        ResourceBinding binding;
        QString path;
        QByteArray hash;
        quint64 size{0};
    };

    std::mutex mutex;
    std::map<QString, Entry> entries;
    // 由 mutex 保护，实际由拥有者线程上的 ImportedResourceStore 拥有。
    QObject* delivery{nullptr};
    int active{0};
    size_t pendingImports{0};
    quint64 revision{0};
    bool alive{true};

    static SourceReadResult readFragmentsOnWorker(const Entry& entry,
                                                  const QVector<RawFragment>& fragments,
                                                  qsizetype maximum)
    {
        SourceReadResult result;
        const auto bytes = readFile(entry.path);
        if (!bytes || quint64(bytes->size()) != entry.size
            || QCryptographicHash::hash(*bytes, QCryptographicHash::Sha256).toHex() != entry.hash) {
            result.error = Error::EvidenceExpired;
            return result;
        }
        if (maximum < 0 || maximum > EvidenceStore::MaxBytes
            || fragments.isEmpty() || fragments.size() > EvidenceStore::MaxFragments) {
            result.error = Error::LimitExceeded;
            return result;
        }
        for (const auto& part : fragments) {
            if (part.recordId != 0
                || part.byteOffset > entry.size
                || part.byteCount > entry.size - part.byteOffset
                || part.byteCount > quint64(maximum - result.bytes.size())) {
                result.error = Error::LimitExceeded;
                result.bytes.clear();
                return result;
            }
            result.bytes += bytes->mid(qsizetype(part.byteOffset), qsizetype(part.byteCount));
        }
        result.generation = entry.binding.generation;
        result.sourceCompleteness = QStringLiteral("complete");
        return result;
    }

    static void finishReadOnWorker(const std::shared_ptr<State>& state,
                                   const Entry& entry,
                                   const QVector<RawFragment>& fragments,
                                   qsizetype maximum,
                                   std::function<void(SourceReadResult)> callback)
    {
        SourceReadResult result = readFragmentsOnWorker(entry, fragments, maximum);

        // 投递与 delivery 析构共用同一把互斥锁，保证析构后不再向已销毁对象 postEvent。
        std::lock_guard<std::mutex> lock(state->mutex);
        --state->active;
        if (!state->alive || !state->delivery)
            return;

        QMetaObject::invokeMethod(
            state->delivery,
            [state, resourceId = entry.binding.resourceId,
             result = std::move(result), callback = std::move(callback)]() mutable {
                {
                    std::lock_guard<std::mutex> guard(state->mutex);
                    if (!state->alive || !state->entries.count(resourceId))
                        result = {Error::EvidenceExpired};
                }
                callback(std::move(result));
            },
            Qt::QueuedConnection);
    }

    static void finishImportOnWorker(const std::shared_ptr<State>& state,
                                     quint64 revision,
                                     const TrustedLocalSelection& selection,
                                     const QString& owner,
                                     std::function<void(ImportedResource)> callback)
    {
        ImportedResource result;
        Entry entry;
        bool cancelled = false;
        {
            std::lock_guard<std::mutex> guard(state->mutex);
            cancelled = !state->alive || revision != state->revision;
        }
        if (cancelled) {
            result.error = Error::EvidenceExpired;
        } else {
            const QString path = QFileInfo(selection.localPath).absoluteFilePath();
            const auto bytes = owner.isEmpty() ? std::optional<QByteArray>{} : readFile(path);
            if (!bytes) {
                result.error = Error::InvalidRequest;
            } else {
                entry.binding = {SourceKind::ImportedFile,
                                 QUuid::createUuid().toString(QUuid::WithoutBraces),
                                 1, owner};
                entry.path = path;
                entry.hash = QCryptographicHash::hash(*bytes, QCryptographicHash::Sha256).toHex();
                entry.size = quint64(bytes->size());
                result = {Error::None, entry.binding, entry.hash, entry.size};
            }
        }

        // 工作线程仅持有纯数据 State；拥有者在同锁内清空 delivery，避免投递与析构竞态。
        std::lock_guard<std::mutex> guard(state->mutex);
        --state->active;
        --state->pendingImports;
        if (!state->alive || !state->delivery)
            return;
        if (revision != state->revision)
            result = {Error::EvidenceExpired};
        if (result.error == Error::None) {
            const auto resourceId = entry.binding.resourceId;
            state->entries.emplace(resourceId, std::move(entry));
        }
        QMetaObject::invokeMethod(
            state->delivery,
            [state, revision, result = std::move(result),
             callback = std::move(callback)]() mutable {
                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    if (!state->alive)
                        return;
                    if (revision != state->revision
                        || (result.error == Error::None
                            && !state->entries.count(result.binding.resourceId))) {
                        result = {Error::EvidenceExpired};
                    }
                }
                callback(std::move(result));
            },
            Qt::QueuedConnection);
    }

    class Reader final : public EvidenceSourceReader
    {
    public:
        explicit Reader(std::weak_ptr<State> state)
            : _state(std::move(state))
        {
        }

        void readAsync(const ResourceBinding& binding,
                       const QVector<RawFragment>& fragments,
                       qsizetype maximum,
                       std::function<void(SourceReadResult)> callback) const override
        {
            const auto state = _state.lock();
            if (!state) {
                callback({Error::EvidenceExpired});
                return;
            }

            std::optional<Entry> entry;
            Error error = Error::None;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                const auto it = state->entries.find(binding.resourceId);
                if (!state->alive || it == state->entries.end()
                    || binding.kind != SourceKind::ImportedFile
                    || binding.generation != it->second.binding.generation
                    || binding.ownerPrincipalId != it->second.binding.ownerPrincipalId) {
                    error = Error::EvidenceExpired;
                } else if (state->active >= 2) {
                    error = Error::LimitExceeded;
                } else {
                    entry = it->second;
                    ++state->active;
                }
            }
            if (error != Error::None) {
                callback({error});
                return;
            }

            QThreadPool::globalInstance()->start(
                [state, entry = *entry, fragments, maximum,
                 callback = std::move(callback)]() mutable {
                    State::finishReadOnWorker(state, entry, fragments, maximum,
                                              std::move(callback));
                });
        }

    private:
        std::weak_ptr<State> _state;
    };
};

ImportedResourceStore::ImportedResourceStore()
    : _state(std::make_shared<State>())
    , _delivery(std::make_unique<QObject>())
    , _reader(std::make_shared<State::Reader>(_state))
{
    _state->delivery = _delivery.get();
}

ImportedResourceStore::~ImportedResourceStore()
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    _state->alive = false;
    _state->delivery = nullptr;
    _state->entries.clear();
}

ImportedResource ImportedResourceStore::shareLocalFile(const TrustedLocalSelection& selection,
                                                       const QString& owner)
{
    if (owner.isEmpty())
        return {Error::InvalidRequest};
    const QString path = QFileInfo(selection.localPath).absoluteFilePath();
    const auto bytes = readFile(path);
    if (!bytes)
        return {Error::InvalidRequest};

    State::Entry entry;
    entry.binding = {SourceKind::ImportedFile,
                     QUuid::createUuid().toString(QUuid::WithoutBraces),
                     1, owner};
    entry.path = path;
    entry.hash = QCryptographicHash::hash(*bytes, QCryptographicHash::Sha256).toHex();
    entry.size = quint64(bytes->size());

    std::lock_guard<std::mutex> lock(_state->mutex);
    if (!_state->alive)
        return {Error::EvidenceExpired};
    if (_state->entries.size() + _state->pendingImports >= size_t(MaxResources))
        return {Error::LimitExceeded};
    _state->entries.emplace(entry.binding.resourceId, entry);
    return {Error::None, entry.binding, entry.hash, entry.size};
}

void ImportedResourceStore::shareLocalFileAsync(TrustedLocalSelection selection,
                                                QString owner,
                                                std::function<void(ImportedResource)> callback)
{
    if (!callback)
        return;

    const auto state = _state;
    quint64 revision = 0;
    Error admission = Error::None;
    {
        std::lock_guard<std::mutex> guard(state->mutex);
        if (!state->alive) {
            admission = Error::EvidenceExpired;
        } else if (state->active >= 2
                   || state->entries.size() + state->pendingImports >= size_t(MaxResources)) {
            admission = Error::LimitExceeded;
        } else {
            ++state->active;
            ++state->pendingImports;
            revision = state->revision;
        }
    }
    if (admission != Error::None) {
        callback({admission});
        return;
    }

    QThreadPool::globalInstance()->start(
        [state, revision, selection = std::move(selection), owner = std::move(owner),
         callback = std::move(callback)]() mutable {
            State::finishImportOnWorker(state, revision, selection, owner, std::move(callback));
        });
}

void ImportedResourceStore::remove(const QString& id)
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    _state->entries.erase(id);
}

void ImportedResourceStore::clear()
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    _state->entries.clear();
    ++_state->revision;
}

std::shared_ptr<const EvidenceSourceReader> ImportedResourceStore::reader() const
{
    return _reader;
}

} // namespace NovaTerm::Evidence
