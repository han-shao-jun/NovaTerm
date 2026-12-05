#include "EvidenceStore.h"
#include <QCryptographicHash>
#include <QUuid>
#include <chrono>
#include <limits>
#include <map>
#include <optional>
#include <utility>

namespace NovaTerm::Evidence {
namespace {

qint64 monotonicMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::optional<qsizetype> byteCount(const QVector<RawFragment>& fragments)
{
    if (fragments.isEmpty() || fragments.size() > EvidenceStore::MaxFragments)
        return {};
    qsizetype count = 0;
    for (const auto& part : fragments) {
        if (part.byteCount > quint64(EvidenceStore::MaxBytes - count)
            || part.byteOffset > quint64(std::numeric_limits<qint64>::max()) - part.byteCount) {
            return {};
        }
        count += qsizetype(part.byteCount);
    }
    return count;
}

} // namespace

struct EvidenceStore::State
{
    struct Entry
    {
        EvidenceRef ref;
        qint64 expires{0};
        quint64 token{0};
    };

    EvidenceAuthorization authorization;
    Clock clock;
    std::map<SourceKind, std::shared_ptr<const EvidenceSourceReader>> readers;
    std::map<QString, Entry> entries;
    qsizetype pending{0};
    quint64 revision{0};
    bool alive{true};

    bool hasReader(SourceKind kind,
                   const std::shared_ptr<const EvidenceSourceReader>& expected) const
    {
        const auto it = readers.find(kind);
        return it != readers.end() && it->second == expected;
    }

    void sweep()
    {
        const auto now = clock();
        for (auto it = entries.begin(); it != entries.end();) {
            if (it->second.expires <= now)
                it = entries.erase(it);
            else
                ++it;
        }
    }

    bool allowed(const ResourceContext& context, const EvidenceRequest& request,
                 AuthorizationPurpose purpose) const
    {
        if (!alive || !authorization || context.principalId.isEmpty()
            || context.tokenGeneration == 0) {
            return false;
        }
        const bool crossPrincipal = context.principalId != request.source.ownerPrincipalId;
        if (crossPrincipal) {
            if (!authorization(context, request.source, request.fragments,
                               AuthorizationPurpose::CrossPrincipal)) {
                return false;
            }
            // 授权回调可能重入析构 EvidenceStore，返回后须复核存活状态。
            if (!alive)
                return false;
        }
        if (!authorization(context, request.source, request.fragments, purpose))
            return false;
        return alive;
    }

    struct PendingCreate
    {
        std::weak_ptr<State> weakState;
        std::shared_ptr<const EvidenceSourceReader> source;
        EvidenceRequest request;
        ResourceContext context;
        EvidenceCallback callback;
        quint64 revision{0};
        qint64 expiry{0};
        qsizetype expectedBytes{0};
        bool completed{false};

        void complete(SourceReadResult data)
        {
            if (completed)
                return;
            completed = true;

            const auto current = weakState.lock();
            if (!current || !current->alive) {
                callback(EvidenceResult{Error::EvidenceExpired});
                return;
            }
            --current->pending;

            Error error = data.error;
            if (!current->allowed(context, request, AuthorizationPurpose::Delivery)) {
                error = Error::PermissionDenied;
            } else if (current->revision != revision
                       || current->clock() >= expiry
                       || !current->hasReader(request.source.kind, source)
                       || data.generation != request.source.generation
                       || data.bytes.size() != expectedBytes) {
                error = Error::EvidenceExpired;
            }
            if (error != Error::None) {
                callback(EvidenceResult{error});
                return;
            }

            EvidenceRef ref;
            ref.evidenceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            ref.source = request.source;
            ref.fragments = request.fragments;
            ref.contentHash = QCryptographicHash::hash(
                data.bytes, QCryptographicHash::Sha256).toHex();
            ref.collectedAt = QDateTime::currentDateTimeUtc();
            ref.expiresAt = ref.collectedAt.addMSecs(expiry - current->clock());
            ref.sourceCompleteness = data.sourceCompleteness;
            ref.projectionVersion = data.projectionVersion;
            ref.diagnostic = request.diagnostic;

            current->entries.emplace(
                ref.evidenceId, Entry{ref, expiry, context.tokenGeneration});
            callback(EvidenceResult{Error::None, ref, std::move(data.bytes), true});
        }
    };

    struct PendingResolve
    {
        std::weak_ptr<State> weakState;
        std::shared_ptr<const EvidenceSourceReader> source;
        EvidenceRequest request;
        ResourceContext context;
        QString evidenceId;
        Entry entry;
        EvidenceCallback callback;
        qsizetype expectedBytes{0};
        bool completed{false};

        void complete(SourceReadResult data)
        {
            if (completed)
                return;
            completed = true;

            const auto current = weakState.lock();
            if (!current || !current->alive) {
                callback(EvidenceResult{Error::EvidenceExpired});
                return;
            }
            --current->pending;

            Error error = data.error;
            if (!current->allowed(context, request, AuthorizationPurpose::Delivery)) {
                error = Error::PermissionDenied;
            } else if (!current->entries.count(evidenceId)
                       || current->clock() >= entry.expires
                       || !current->hasReader(request.source.kind, source)
                       || data.generation != request.source.generation
                       || data.bytes.size() != expectedBytes
                       || QCryptographicHash::hash(data.bytes, QCryptographicHash::Sha256).toHex()
                              != entry.ref.contentHash) {
                error = Error::EvidenceExpired;
            }
            if (error != Error::None) {
                callback(EvidenceResult{error});
                return;
            }
            callback(EvidenceResult{Error::None, entry.ref, std::move(data.bytes), true});
        }
    };
};

QString errorCode(Error value)
{
    switch (value) {
    case Error::None:
        return {};
    case Error::InvalidRequest:
        return QStringLiteral("INVALID_ARGUMENT");
    case Error::PermissionDenied:
        return QStringLiteral("PERMISSION_DENIED");
    case Error::EvidenceExpired:
        return QStringLiteral("EVIDENCE_EXPIRED");
    case Error::LimitExceeded:
        return QStringLiteral("EVIDENCE_LIMIT");
    case Error::PersistenceUnavailable:
        return QStringLiteral("EVIDENCE_PERSISTENCE_UNAVAILABLE");
    }
    return QStringLiteral("INVALID_ARGUMENT");
}

EvidenceStore::EvidenceStore(EvidenceAuthorization authorization, Clock clock)
    : _state(std::make_shared<State>())
{
    _state->authorization = std::move(authorization);
    _state->clock = clock ? std::move(clock) : monotonicMs;
}

EvidenceStore::~EvidenceStore()
{
    _state->alive = false;
    _state->entries.clear();
}

void EvidenceStore::registerSource(SourceKind kind,
                                   std::shared_ptr<const EvidenceSourceReader> source)
{
    _state->readers[kind] = std::move(source);
}

void EvidenceStore::createAsync(EvidenceRequest request, ResourceContext context,
                                EvidenceCallback callback)
{
    const auto state = _state;
    if (!callback)
        return;

    const auto fail = [&callback](Error value) { callback(EvidenceResult{value}); };
    if (request.persist) {
        fail(Error::PersistenceUnavailable);
        return;
    }
    const auto expected = byteCount(request.fragments);
    if (!expected) {
        fail(Error::LimitExceeded);
        return;
    }
    if (request.source.resourceId.isEmpty() || request.source.generation == 0
        || request.source.ownerPrincipalId.isEmpty() || request.ttlMs < 1
        || request.ttlMs > 300000) {
        fail(Error::InvalidRequest);
        return;
    }
    if (!state->allowed(context, request, AuthorizationPurpose::Admission)) {
        fail(Error::PermissionDenied);
        return;
    }

    state->sweep();
    if (state->pending >= 32
        || state->entries.size() + size_t(state->pending) >= size_t(MaxReferences)) {
        fail(Error::LimitExceeded);
        return;
    }
    const auto it = state->readers.find(request.source.kind);
    if (it == state->readers.end() || !it->second) {
        fail(Error::EvidenceExpired);
        return;
    }

    const auto source = it->second;
    auto op = std::make_shared<State::PendingCreate>();
    op->weakState = state;
    op->source = source;
    op->request = std::move(request);
    op->context = std::move(context);
    op->callback = std::move(callback);
    op->revision = state->revision;
    op->expiry = state->clock() + op->request.ttlMs;
    op->expectedBytes = *expected;

    ++state->pending;
    source->readAsync(op->request.source, op->request.fragments, MaxBytes,
                      [op](SourceReadResult data) { op->complete(std::move(data)); });
}

void EvidenceStore::resolveAsync(QString id, ResourceContext context, qsizetype maximum,
                                 EvidenceCallback callback)
{
    const auto state = _state;
    if (!callback)
        return;

    state->sweep();
    const auto it = state->entries.find(id);
    if (it == state->entries.end()) {
        callback(EvidenceResult{Error::EvidenceExpired});
        return;
    }
    const auto entry = it->second;
    EvidenceRequest request{entry.ref.source, entry.ref.fragments};
    if (!state->allowed(context, request, AuthorizationPurpose::Admission)
        || (context.principalId == entry.ref.source.ownerPrincipalId
            && context.tokenGeneration != entry.token)) {
        callback(EvidenceResult{Error::PermissionDenied});
        return;
    }

    const auto expected = byteCount(request.fragments);
    if (!expected || maximum < *expected || maximum > MaxBytes || maximum < 0) {
        callback(EvidenceResult{Error::LimitExceeded});
        return;
    }
    const auto reader = state->readers.find(request.source.kind);
    if (reader == state->readers.end() || !reader->second) {
        callback(EvidenceResult{Error::EvidenceExpired});
        return;
    }
    if (state->pending >= 32) {
        callback(EvidenceResult{Error::LimitExceeded});
        return;
    }

    const auto source = reader->second;
    auto op = std::make_shared<State::PendingResolve>();
    op->weakState = state;
    op->source = source;
    op->request = std::move(request);
    op->context = std::move(context);
    op->evidenceId = std::move(id);
    op->entry = entry;
    op->callback = std::move(callback);
    op->expectedBytes = *expected;

    ++state->pending;
    source->readAsync(op->request.source, op->request.fragments, maximum,
                      [op](SourceReadResult data) { op->complete(std::move(data)); });
}

void EvidenceStore::remove(const QString& id)
{
    _state->entries.erase(id);
}

void EvidenceStore::clear()
{
    _state->entries.clear();
    ++_state->revision;
}

qsizetype EvidenceStore::size() const
{
    _state->sweep();
    return qsizetype(_state->entries.size());
}

} // namespace NovaTerm::Evidence
