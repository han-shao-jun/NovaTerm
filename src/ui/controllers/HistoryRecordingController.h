/**
 * @file HistoryRecordingController.h
 * @brief M4 终端历史录制、保留策略与本地日志导入 QML 控制器（NTQ-403）。
 *
 * 复用既有 HistoryService、HistoryCaptureModel 与 ResourceSharingService，
 * 不复制任何录制格式或保留策略逻辑。
 */
#pragma once

#include "mcp/McpService.h"
#include "recording/HistoryService.h"
#include "ui/models/HistoryCaptureModel.h"

#include <QAbstractListModel>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <memory>

class TerminalSession;

namespace NovaTerm::Ui {

class PromptService;

/** @brief 将 HistoryCaptureModel 的表格列映射为具名 QML role，供列表/表格直接绑定。 */
class HistoryCaptureListProxy final : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
    enum Roles
    {
        SessionRole = Qt::UserRole + 1,
        StatusRole,
        StartedRole,
        SizeRole,
        KeptRole,
        CaptureIdRole,
        IsRecordingRole,
        IsKeptRole,
    };

    explicit HistoryCaptureListProxy(HistoryCaptureModel* source, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

signals:
    void countChanged();

private:
    QPointer<HistoryCaptureModel> _source;
};

class HistoryRecordingController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString targetLabel READ targetLabel NOTIFY targetChanged)
    Q_PROPERTY(bool canStart READ canStart NOTIFY targetChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(int globalLimitMiB READ globalLimitMiB NOTIFY settingsChanged)
    Q_PROPERTY(int captureLimitMiB READ captureLimitMiB NOTIFY settingsChanged)
    Q_PROPERTY(int retentionDays READ retentionDays NOTIFY settingsChanged)
    Q_PROPERTY(bool sharingVisible READ sharingVisible NOTIFY sharingChanged)
    Q_PROPERTY(QString shareStatus READ shareStatus NOTIFY sharingChanged)
    Q_PROPERTY(QObject* capturesModel READ capturesModelObject CONSTANT)

public:
    explicit HistoryRecordingController(
        NovaTerm::Recording::HistoryService* historyService,
        NovaTerm::Mcp::Service* mcpService = nullptr,
        PromptService* promptService = nullptr,
        QObject* parent = nullptr);
    ~HistoryRecordingController() override = default;

    /** @brief 更新当前活动终端目标（标题 + SessionId + 传输标签）。 */
    void setActiveTarget(TerminalSession* session,
                         const QString& title,
                         const QString& transportName);

    [[nodiscard]] QString targetLabel() const;
    [[nodiscard]] bool canStart() const noexcept;
    [[nodiscard]] QString statusMessage() const { return _statusMessage; }
    [[nodiscard]] bool busy() const noexcept { return _model && _model->busy(); }
    [[nodiscard]] int globalLimitMiB() const noexcept;
    [[nodiscard]] int captureLimitMiB() const noexcept;
    [[nodiscard]] int retentionDays() const noexcept;
    [[nodiscard]] bool sharingVisible() const noexcept;
    [[nodiscard]] QString shareStatus() const { return _shareStatus; }
    [[nodiscard]] QObject* capturesModelObject() const noexcept { return _proxy; }

    /** @brief 语言切换后刷新依赖 tr() 的目标标签与状态绑定。 */
    void retranslate()
    {
        emit targetChanged();
        emit stateChanged();
        emit sharingChanged();
    }

    Q_INVOKABLE void startForCurrentTerminal();
    /**
     * @brief 以下操作均按不可变 captureId 定位：目录刷新会重置模型并可能重排，
     *        QML 侧只保存 captureId，控制器在执行时（含确认回调内）重新查行。
     */
    Q_INVOKABLE void stopCapture(const QString& captureId);
    Q_INVOKABLE void toggleKeepCapture(const QString& captureId);
    /** @brief 经 PromptService 危险确认后删除录制；确认期间目录变化时按 id 重新定位。 */
    Q_INVOKABLE void deleteCapture(const QString& captureId);
    /** @brief captureId 是否仍在当前目录中。 */
    Q_INVOKABLE bool hasCapture(const QString& captureId) const;
    Q_INVOKABLE void applyRetentionLimits(int globalMiB, int captureMiB, int days);
    /** @brief 选择文件前锁定共享身份，确认时仅接受同一身份的一次导入。 */
    Q_INVOKABLE bool beginLogImport();
    Q_INVOKABLE void importLocalLogUrl(const QUrl& url);
    Q_INVOKABLE void clearImportedFiles();

signals:
    void targetChanged();
    void stateChanged();
    void settingsChanged();
    void sharingChanged();

private:
    void refreshSharingState();
    [[nodiscard]] int rowForCapture(const QString& captureId) const;

    QPointer<NovaTerm::Recording::HistoryService> _historyService;
    QPointer<PromptService> _promptService;
    QPointer<NovaTerm::Mcp::Service> _mcpService;
    HistoryCaptureModel* _model{nullptr};
    HistoryCaptureListProxy* _proxy{nullptr};

    QPointer<TerminalSession> _activeSession;
    QString _activeTitle;
    QString _activeTransport;
    QString _statusMessage;
    QString _shareStatus;
    QString _importPrincipal;
    quint64 _importIdentity{0};
};

} // namespace NovaTerm::Ui
