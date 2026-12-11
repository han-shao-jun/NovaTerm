#pragma once

#include "core/terminal/TerminalCore.h"
#include "SessionInputArbiter.h"
#include "SessionCommandCoordinator.h"

#include <QJsonObject>
#include <QPointer>
#include <QTimer>

#include <functional>
#include <optional>
#include <vector>

/**
 * @brief Session 拥有的终端输入控制与命令证据状态机（仅 GUI 线程访问）。
 */
class SessionTerminalController final : public QObject
{
public:
    SessionTerminalController(TerminalCore* core, SessionInputArbiter* arbiter,
        SessionCommandCoordinator* coordinator, InteractiveStreamFramer* framer,
        quint64 generation, bool integrated, QByteArray lineEnding, QObject* parent);
    ~SessionTerminalController() override;

    std::function<void()> onChanged;

    const QString& owner() const { return _owner; }
    quint64 revision() const { return _revision; }
    quint64 controlGeneration() const { return _controlGeneration; }
    quint64 promptGeneration() const { return _coordinator->promptGeneration(); }
    quint64 userGeneration() const { return _arbiter->userInputGeneration(); }
    bool pending() const { return _pending; }
    bool commandActive() const { return _commandActive; }
    QString executionId() const { return _execution; }
    QByteArray lineEnding() const { return _lineEnding; }
    bool integrated() const { return _integrated; }

    void touch(const QString& client);
    bool readyForCommand() const;

    /** @brief 将下一次输入及编码回调绑定到现有任务的控制条件。 */
    bool guardNextInput(const QString& client, const QString& operation,
        quint64 user, quint64 control, const QString& execution);

    bool acquire(const QString& client);
    void release(const QString& client, const QString& reason = QStringLiteral("released"),
        const QString& operation = {});
    bool submit(const QString& client, const QString& operation,
        std::vector<NovaTerm::TerminalInputAction> actions, bool command,
        int acceptedActionCount = -1,
        std::optional<quint64> expectedCacheGeneration = std::nullopt);

    void handleEvent(const InteractiveStreamEvent& event);
    void bytes(const QByteArray& data);

    QJsonObject observation(const QString& client) const;
    QJsonObject operation() const;

private:
    friend class TerminalTaskTests;
    struct TaskInputGuard
    {
        QString client;
        QString operation;
        QString execution;
        quint64 user{0};
        quint64 control{0};
    };

    /** @brief 输入提交前的提示符证据快照；编码失败或未写出时整体回滚，避免遗漏字段。 */
    struct PromptRollbackSnapshot
    {
        quint64 promptGeneration{0};
        quint64 promptUserGeneration{0};
        quint64 evidenceRevision{0};
        bool typedSincePrompt{false};
        int expectedPrompts{0};
        bool inputContextUncertain{false};
        bool inputWasCr{false};
    };

    void onAgentInputEncoded(quint64 id, const QByteArray& bytes, bool valid);
    void trackIntegratedInputActions(const std::vector<NovaTerm::TerminalInputAction>& actions);
    bool matches(const TaskInputGuard& guard) const;
    static quint64 nextId();
    void changed();
    void invalidatePromptEvidence();
    void restorePrompt();
    void finish(std::optional<int> code);
    QJsonObject commandRecord() const;
    void clearCurrentRecord();
    void clearCandidateCommand();
    void adoptCandidateCommand();
    void ready(quint64 generation, std::optional<int> code, bool completed);

    QPointer<TerminalCore> _core;
    SessionInputArbiter* _arbiter;
    SessionCommandCoordinator* _coordinator;
    InteractiveStreamFramer* _framer;
    quint64 _generation;
    quint64 _lease{0};
    quint64 _encodingId{0};
    quint64 _revision{1};
    quint64 _controlGeneration{1};
    quint64 _encodingCacheGeneration{0};
    quint64 _promptEvidenceRevision{1};
    bool _integrated;
    bool _pending{false};
    bool _maySent{false};
    bool _commandActive{false};
    bool _terminated{false};
    bool _pendingStartsCommand{false};
    int _acceptedActionCount{0};
    QByteArray _lineEnding;
    QString _owner;
    QString _operation;
    QString _execution;
    QString _candidateExecution;
    bool _typedSincePrompt{false};
    int _expectedPrompts{0};
    bool _inputContextUncertain{false};
    bool _inputWasCr{false};
    QString _commandEvidence{QStringLiteral("none")};
    QJsonObject _recentCommand;
    QString _operationStatus{QStringLiteral("none")};
    QString _commandState{QStringLiteral("none")};
    QString _controlState{QStringLiteral("idle")};
    std::optional<int> _exit;
    QTimer _idle;
    QTimer _commandRetention;
    std::optional<PromptRollbackSnapshot> _savedPrompt;
    std::optional<TaskInputGuard> _nextTaskGuard;
    std::optional<TaskInputGuard> _encodingTaskGuard;
};
