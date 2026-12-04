/** @file ReadUseCases.h @brief 只读应用用例；Session 与令牌编码由集成层适配。 */
#pragma once

#include "mcp/application/CapabilityResolver.h"
#include "mcp/contracts/Budget.h"
#include "mcp/contracts/Errors.h"
#include "mcp/contracts/SessionBinding.h"

#include <QList>
#include <QSet>
#include <QStringList>

namespace NovaTerm::Mcp {

struct DirectoryCursor
{
    SessionId after;
    quint64 directoryRevision{0};
    ClientAccessVersion accessVersion;
};

struct ContextCursor
{
    SessionReference session;
    quint64 revision{0};
    ClientAccessVersion accessVersion;
    bool includeViewport{true};
    quint64 cacheGeneration{0};
};

/** @brief 一页所需的不可变会话事实；不暴露 Session 对象。 */
struct ReadSession
{
    SessionReference reference;
    QString state;
    QString transport;
    QString displayName;
    QString targetLabel; ///< Connection address for approval text; independent of the tab title.
    bool displayNameTruncated{false};
    bool running{false};
    bool visible{true};
    CapabilitySnapshot capabilities;
};

struct SessionPage
{
    QList<ReadSession> sessions;
    std::optional<DirectoryCursor> next;
};

struct ContextQuery
{
    ClientId client;
    SessionReference session;
    QString owner;
    CaptureId capture;
    bool includeViewport{true};
    std::optional<quint64> sinceRevision;
    qsizetype maxBytes{Budget::ObservationDefaultPayloadBytes};
    int maxLines{Budget::ObservationDefaultLines};
    quint64 cacheGeneration{0};
};

/** @brief 有界读取结果；不携带协议对象或已编码令牌。 */
struct ContextSummary
{
    CaptureId capture;
    quint64 revision{0};
    QString capturedAt;
    QString title;
    bool sourceTruncated{false};
    bool outputTruncated{false};
    bool resetRequired{false};
    bool alternateScreen{false};
    bool historyMayPrecedeEpoch{true};
    int cursorRow{0};
    int cursorColumn{0};
    quint64 suppressedDuplicates{0};
    QStringList viewport;
    QStringList recent;
    quint64 cacheGeneration{0};
    QString recentOutputStatus;
    bool viewportPrefixMissing{false};
};

struct ContextPage
{
    ContextSummary summary;
    std::optional<ContextCursor> next;
};

class ReadSessionPort
{
public:
    virtual ~ReadSessionPort() = default;
    [[nodiscard]] virtual quint64 directoryRevision() const = 0;
    [[nodiscard]] virtual ClientAccessVersion accessVersion(const ClientId& client) const = 0;
    [[nodiscard]] virtual QList<ReadSession> pageAfter(const ClientId& client,
        const SessionId& after, int limit) const = 0;
    [[nodiscard]] virtual Result<ContextSummary> readContext(const ContextQuery& query) const = 0;
};

class ReadUseCases
{
public:
    explicit ReadUseCases(const ReadSessionPort& sessions);

    [[nodiscard]] Result<SessionPage> listSessions(const ClientId& client, int limit,
        const std::optional<DirectoryCursor>& cursor) const;
    [[nodiscard]] Result<ContextPage> readContext(const ClientId& client,
        ContextQuery query, const std::optional<ContextCursor>& cursor) const;

private:
    const ReadSessionPort& _sessions;
};

} // namespace NovaTerm::Mcp
