/**
 * @file   SessionTerminalController.cpp
 * @brief  Session 终端输入控制与命令证据状态机实现。
 */
#include "SessionTerminalController.h"

#include <QUuid>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <utility>

SessionTerminalController::SessionTerminalController(
    TerminalCore* core, SessionInputArbiter* arbiter,
    SessionCommandCoordinator* coordinator, InteractiveStreamFramer* framer,
    quint64 generation, bool integrated, QByteArray lineEnding, QObject* parent)
    : QObject(parent)
    , _core(core)
    , _arbiter(arbiter)
    , _coordinator(coordinator)
    , _framer(framer)
    , _generation(generation)
    , _integrated(integrated)
    , _lineEnding(std::move(lineEnding))
{
    _idle.setSingleShot(true);
    connect(&_idle, &QTimer::timeout, this, [this] { release({}, QStringLiteral("expired")); });
    _commandRetention.setParent(this);
    _commandRetention.setObjectName(QStringLiteral("commandRecordRetention"));
    _commandRetention.setSingleShot(true);
    connect(&_commandRetention, &QTimer::timeout, this, [this] {
        const auto expired = _recentCommand.value("executionId").toString();
        _recentCommand = {};
        if (!_commandActive && _execution == expired) {
            clearCurrentRecord();
        }
        changed();
    });
    connect(_coordinator, &SessionCommandCoordinator::promptReady, this,
        [this](quint64 gen) { ready(gen, std::nullopt, false); });
    connect(_arbiter, &SessionInputArbiter::userInputStarted, this, [this] {
        invalidatePromptEvidence();
        release({}, QStringLiteral("preempted"));
    });
    connect(_core, &TerminalCore::agentInputEncoded, this,
        [this](quint64 id, const QByteArray& bytes, bool valid) {
            onAgentInputEncoded(id, bytes, valid);
        });
}

SessionTerminalController::~SessionTerminalController()
{
    release({});
}

void SessionTerminalController::touch(const QString& client)
{
    if (_owner == client && !client.isEmpty()) {
        _idle.start(60000);
    }
}

bool SessionTerminalController::readyForCommand() const
{
    return _coordinator->isPromptReady() && !_commandActive && !_pending
        && !_core->isAlternateScreen()
        && !_typedSincePrompt && !_expectedPrompts && !_inputContextUncertain;
}

bool SessionTerminalController::guardNextInput(
    const QString& client, const QString& operation,
    quint64 user, quint64 control, const QString& execution)
{
    TaskInputGuard guard{client, operation, execution, user, control};
    if (!matches(guard)) {
        return false;
    }
    _nextTaskGuard = std::move(guard);
    return true;
}

bool SessionTerminalController::acquire(const QString& client)
{
    if (_owner == client) {
        touch(client);
        return true;
    }
    if (!_owner.isEmpty() || client.isEmpty()) {
        return false;
    }
    const auto lease = nextId();
    if (!_arbiter->acquireMcpLease(lease, _generation)) {
        return false;
    }
    _lease = lease;
    _owner = client;
    _controlState = QStringLiteral("controlled");
    ++_controlGeneration;
    touch(client);
    changed();
    return true;
}

void SessionTerminalController::release(
    const QString& client, const QString& reason, const QString& operation)
{
    if (_owner.isEmpty() && reason == QStringLiteral("preempted")) {
        ++_controlGeneration;
        _controlState = reason;
        changed();
        return;
    }
    bool released = false;
    if (!_owner.isEmpty() && (client.isEmpty() || client == _owner)) {
        _arbiter->releaseMcpLease(_lease);
        _owner.clear();
        _lease = 0;
        _idle.stop();
        _pending = false;
        _nextTaskGuard.reset();
        _encodingTaskGuard.reset();
        _savedPrompt.reset();
        clearCandidateCommand();
        _controlState = reason;
        ++_controlGeneration;
        if (_commandActive) {
            _commandActive = false;
            _commandState = QStringLiteral("unknown");
            if (_framer) {
                _framer->endTransaction();
            }
        }
        if (_operationStatus == QStringLiteral("queued")) {
            _operationStatus = QStringLiteral("interrupted");
        }
        released = true;
        changed();
    }
    // 非 owner 的 release 是空操作，不能用它自己的 operationId 覆盖真实 owner 的执行事实。
    if (released && !operation.isEmpty()) {
        _operation = operation;
        _operationStatus = QStringLiteral("submitted");
        _maySent = false;
        _acceptedActionCount = 1;
        changed();
    }
}

bool SessionTerminalController::submit(
    const QString& client, const QString& operation,
    std::vector<NovaTerm::TerminalInputAction> actions, bool command,
    int acceptedActionCount, std::optional<quint64> expectedCacheGeneration)
{
    auto guard = std::exchange(_nextTaskGuard, std::nullopt);
    if (guard && guard->operation != operation) {
        guard.reset();
    }
    if (guard && !matches(*guard)) {
        return false;
    }
    const auto cacheGeneration = expectedCacheGeneration.value_or(_core->cacheGeneration());
    if (cacheGeneration != _core->cacheGeneration()
        || _pending || _owner != client || (command && !readyForCommand())) {
        return false;
    }
    _encodingId = nextId();
    _operation = operation;
    _operationStatus = QStringLiteral("queued");
    _encodingCacheGeneration = cacheGeneration;
    _encodingTaskGuard = std::move(guard);
    _pendingStartsCommand = command;
    _maySent = false;
    _pending = true;
    _acceptedActionCount = acceptedActionCount >= 0 ? acceptedActionCount : int(actions.size());
    _savedPrompt = PromptRollbackSnapshot{
        _coordinator->promptGeneration(),
        _coordinator->promptUserGeneration(),
        _promptEvidenceRevision,
        _typedSincePrompt,
        _expectedPrompts,
        _inputContextUncertain,
        _inputWasCr
    };
    if (!command && !_commandActive && std::any_of(actions.begin(), actions.end(),
        [](const auto& action) {
            return !action.text.empty()
                || (action.kind == NovaTerm::TerminalInputAction::Kind::Key
                    && action.key != NovaTerm::Key::None);
        })) {
        clearCurrentRecord();
    }
    if (command) {
        clearCandidateCommand();
        _execution = QUuid::createUuid().toString(QUuid::WithoutBraces);
        _commandState = QStringLiteral("submitted");
        _exit.reset();
        _terminated = false;
        _commandEvidence = _integrated
            ? QStringLiteral("shell_integration")
            : QStringLiteral("device_prompt");
        _commandActive = true;
        if (_framer) {
            _framer->beginTransaction();
        }
    } else if (_integrated && !_commandActive) {
        trackIntegratedInputActions(actions);
    }
    _coordinator->invalidatePromptReadiness();
    if (!_core->encodeAgentInput(_encodingId, std::move(actions))) {
        clearCandidateCommand();
        _pending = false;
        _operationStatus = QStringLiteral("failed");
        if (command) {
            _commandActive = false;
            _commandState = QStringLiteral("unknown");
            if (_framer) {
                _framer->endTransaction();
            }
        }
        restorePrompt();
        changed();
        return false;
    }
    touch(client);
    changed();
    return true;
}

void SessionTerminalController::handleEvent(const InteractiveStreamEvent& event)
{
    switch (event.kind) {
    case InteractiveStreamEventKind::PromptCandidate:
        ++_promptEvidenceRevision;
        break;
    case InteractiveStreamEventKind::PromptReady:
        ready(event.promptGeneration, std::nullopt, false);
        break;
    case InteractiveStreamEventKind::CommandFinishedAtPrompt:
        ready(event.promptGeneration, event.exitCode, true);
        break;
    case InteractiveStreamEventKind::ShellReset:
    case InteractiveStreamEventKind::FramingError:
        invalidatePromptEvidence();
        clearCandidateCommand();
        _typedSincePrompt = false;
        _expectedPrompts = 0;
        _inputContextUncertain = false;
        _inputWasCr = false;
        // 可信帧重置同时使原始输入任务与命令失效，
        // 排队中的旧任务中断不得落入新的 Shell。
        if (_owner.isEmpty()) {
            ++_controlGeneration;
            _controlState = QStringLiteral("shell_reset");
        } else {
            release({}, QStringLiteral("shell_reset"));
        }
        if (_commandActive) {
            _commandState = QStringLiteral("unknown");
            _commandActive = false;
        }
        changed();
        break;
    }
}

void SessionTerminalController::bytes(const QByteArray& data)
{
    if (!_integrated && !data.isEmpty()) {
        invalidatePromptEvidence();
    }
}

QJsonObject SessionTerminalController::observation(const QString& client) const
{
    const bool owned = _owner == client && !client.isEmpty();
    QJsonObject value{
        {"command", commandRecord()},
        {"control", QJsonObject{
            {"state", _owner.isEmpty() ? _controlState : QStringLiteral("controlled")},
            {"ownedByThisClient", owned}}},
        {"inputReadiness", QJsonObject{
            {"canSubmitCommand", readyForCommand()},
            {"canInteract", !_pending && (_owner.isEmpty() || owned) && !_arbiter->hasTransferLease()},
            {"confidence", promptGeneration() ? (_integrated ? "verified" : "observed") : "unknown"},
            {"context", _core->isAlternateScreen()
                ? "alternate_screen"
                : (promptGeneration() ? "shell" : "unknown")}}}
    };
    if (owned) {
        value.insert("lastOperation", operation());
    }
    if (!_recentCommand.isEmpty()) {
        value.insert("lastCommand", _recentCommand);
    }
    return value;
}

QJsonObject SessionTerminalController::operation() const
{
    return {
        {"id", _operation},
        {"status", _operationStatus},
        {"inputMayHaveBeenSent", _maySent},
        {"acceptedActionCount", _acceptedActionCount}
    };
}

void SessionTerminalController::onAgentInputEncoded(
    quint64 id, const QByteArray& bytes, bool valid)
{
    if (!_pending || id != _encodingId) {
        return;
    }
    _pending = false;
    bool accepted = false;
    // Parser 可能在编码完成后、此 GUI 回调前清空了缓存。此处检查为输入准入点：
    // 若此时已可见缓存失效则拒绝本次入队输入；通过后如与更晚的 Parser 清空重叠，
    // 对应的 GUI 完成通知会在本回调之后到达。
    const bool taskCurrent = !_encodingTaskGuard
        || (matches(*_encodingTaskGuard) && _operation == _encodingTaskGuard->operation);
    _encodingTaskGuard.reset();
    const bool cacheCurrent = _encodingCacheGeneration == _core->cacheGeneration();
    if (!cacheCurrent) {
        invalidatePromptEvidence();
    }
    if (valid && cacheCurrent && taskCurrent && !_owner.isEmpty()) {
        if (!bytes.isEmpty()) {
            const auto previousEvidence = _promptEvidenceRevision;
            invalidatePromptEvidence();
            // 允许回滚本次主动失效的提示符证据，但绝不覆盖更新的入站事件。
            if (_savedPrompt && _savedPrompt->evidenceRevision == previousEvidence) {
                _savedPrompt->evidenceRevision = _promptEvidenceRevision;
            }
            _coordinator->invalidatePromptReadiness();
        }
        _operationStatus = QStringLiteral("submitted");
        _maySent = !bytes.isEmpty();
        accepted = _arbiter->submitMcpInput(_lease, bytes);
    }
    if (!accepted) {
        clearCandidateCommand();
        _maySent = false;
        _operationStatus = QStringLiteral("failed");
        if (_pendingStartsCommand && _commandActive) {
            _commandActive = false;
            _commandState = QStringLiteral("unknown");
            if (_framer) {
                _framer->endTransaction();
            }
        }
        restorePrompt();
    } else if (bytes.isEmpty()) {
        restorePrompt();
    } else {
        _savedPrompt.reset();
    }
    changed();
}

void SessionTerminalController::trackIntegratedInputActions(
    const std::vector<NovaTerm::TerminalInputAction>& actions)
{
    constexpr unsigned CtrlMask = static_cast<unsigned>(NovaTerm::KeyModifier::Ctrl);
    constexpr unsigned AltMask = static_cast<unsigned>(NovaTerm::KeyModifier::Alt);
    const auto previousPending = _expectedPrompts;
    int submittedLines = 0;
    bool submittedText = false;
    const auto submitLine = [&] {
        submittedText |= _typedSincePrompt;
        _typedSincePrompt = false;
        if (_expectedPrompts < 64) {
            ++_expectedPrompts;
        } else {
            _inputContextUncertain = true;
        }
        ++submittedLines;
    };
    for (const auto& action : actions) {
        if (action.kind == NovaTerm::TerminalInputAction::Kind::Key) {
            _inputWasCr = false;
            if (action.key == NovaTerm::Key::Enter) {
                submitLine();
            } else if (action.modifiers == CtrlMask && action.key == NovaTerm::Key::None
                       && (action.text == "c" || action.text == "C")) {
                // Ctrl+C 放弃此前未提交输入。这里只丢弃本地输入跟踪，
                // 仍须收到新的可信提示符才能恢复 command 就绪。
                _typedSincePrompt = false;
                _expectedPrompts = 0;
                _inputContextUncertain = false;
                clearCandidateCommand();
            } else if ((action.modifiers & (CtrlMask | AltMask)) != 0U) {
                _inputContextUncertain = true;
            } else if (action.key != NovaTerm::Key::None || !action.text.empty()) {
                _typedSincePrompt = true;
            }
        } else {
            for (const auto byte : action.text) {
                if (byte == '\r') {
                    submitLine();
                    _inputWasCr = true;
                } else if (byte == '\n') {
                    if (!_inputWasCr) {
                        submitLine();
                    }
                    _inputWasCr = false;
                } else {
                    _typedSincePrompt = true;
                    _inputWasCr = false;
                }
            }
        }
    }
    if (submittedLines || _typedSincePrompt) {
        clearCandidateCommand();
    }
    if (!previousPending && submittedLines == 1 && submittedText
        && !_typedSincePrompt && !_inputContextUncertain && _framer) {
        // 仅等待提示符完成证据；换行输入本身不创建命令记录。
        _candidateExecution = QUuid::createUuid().toString(QUuid::WithoutBraces);
        _framer->beginTransaction();
    }
}

bool SessionTerminalController::matches(const TaskInputGuard& guard) const
{
    return _owner == guard.client && userGeneration() == guard.user
        && _controlGeneration == guard.control && _execution == guard.execution
        && (guard.execution.isEmpty() || _commandActive);
}

quint64 SessionTerminalController::nextId()
{
    static std::atomic<quint64> id{quint64(1) << 63};
    return ++id;
}

void SessionTerminalController::changed()
{
    ++_revision;
    if (onChanged) {
        onChanged();
    }
}

void SessionTerminalController::invalidatePromptEvidence()
{
    ++_promptEvidenceRevision;
    _coordinator->invalidatePromptReadiness();
}

void SessionTerminalController::restorePrompt()
{
    // 编码等待期间的新输出/reset/提示符优先于此前保存的证据。
    if (_savedPrompt && !_commandActive
        && _savedPrompt->evidenceRevision == _promptEvidenceRevision
        && _savedPrompt->promptUserGeneration == userGeneration()) {
        _coordinator->restorePromptEvidence(
            _savedPrompt->promptGeneration, _savedPrompt->promptUserGeneration);
        _typedSincePrompt = _savedPrompt->typedSincePrompt;
        _expectedPrompts = _savedPrompt->expectedPrompts;
        _inputContextUncertain = _savedPrompt->inputContextUncertain;
        _inputWasCr = _savedPrompt->inputWasCr;
    }
    _savedPrompt.reset();
}

void SessionTerminalController::finish(std::optional<int> code)
{
    _commandActive = false;
    _commandState = QStringLiteral("finished");
    _terminated = true;
    _exit = code;
    _recentCommand = commandRecord();
    _commandRetention.start(std::chrono::milliseconds(std::chrono::minutes(10)));
    if (_framer) {
        _framer->endTransaction();
    }
}

QJsonObject SessionTerminalController::commandRecord() const
{
    return {
        {"state", _commandState},
        {"executionId", _execution},
        {"terminationConfirmed", _terminated},
        {"exitCode", _exit ? QJsonValue(*_exit) : QJsonValue(QJsonValue::Null)},
        {"result", _exit ? (*_exit == 0 ? "success" : "failure") : "unknown"},
        {"evidence", _commandEvidence},
        {"outputAttribution", "shared_terminal"}
    };
}

void SessionTerminalController::clearCurrentRecord()
{
    _execution.clear();
    _commandState = QStringLiteral("none");
    _exit.reset();
    _terminated = false;
    _commandEvidence = QStringLiteral("none");
}

void SessionTerminalController::clearCandidateCommand()
{
    if (!_candidateExecution.isEmpty() && _framer) {
        _framer->endTransaction();
    }
    _candidateExecution.clear();
}

void SessionTerminalController::adoptCandidateCommand()
{
    if (_candidateExecution.isEmpty() || _pending || _operationStatus != "submitted") {
        return;
    }
    _execution = std::exchange(_candidateExecution, QString{});
    _commandActive = true;
    _commandState = QStringLiteral("running");
    _exit.reset();
    _terminated = false;
    _commandEvidence = QStringLiteral("shell_integration");
}

void SessionTerminalController::ready(
    quint64 generation, std::optional<int> code, bool completed)
{
    ++_promptEvidenceRevision;
    if (_integrated && !_pending) {
        if (_expectedPrompts) {
            --_expectedPrompts;
        }
        if (_typedSincePrompt || _expectedPrompts || _inputContextUncertain) {
            clearCandidateCommand();
            invalidatePromptEvidence();
            changed();
            return;
        }
    }
    if (completed) {
        adoptCandidateCommand();
    }
    // 后续输入（如 Ctrl+C）仍在编码时，完成提示符必须先结束原命令，
    // 使其任务输入守卫失效；尚未送出的新命令则不能被该提示符完成。
    const bool completesExistingCommand = completed && _pending && !_pendingStartsCommand;
    if (_commandActive && (completesExistingCommand
        || (!_pending && _operationStatus == QStringLiteral("submitted")))) {
        finish(completed ? code : std::nullopt);
    }
    clearCandidateCommand();
    if (!_pending) {
        _typedSincePrompt = false;
    }
    _coordinator->notePromptReady(generation, userGeneration());
    changed();
}
