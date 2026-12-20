#pragma once
#include "recording/HistoryTypes.h"
#include <ElaDialog.h>
#include <functional>
#include <utility>

namespace NovaTerm::Recording { class HistoryService; }
class HistoryCaptureModel;
class QTableView;
class ElaText;
class ElaPushButton;
class ElaSpinBox;
class QLineEdit;
struct HistorySharingActions {
    QString principalId;
    quint64 identityVersion{0};
    std::function<bool()> isCurrent;
    std::function<void(QString, QString, std::function<void(QString)>)> importFile;
    std::function<void(QString)> clearImports;
};
class HistoryRecordingPanel final : public ElaDialog {
    Q_OBJECT
public:
    explicit HistoryRecordingPanel(NovaTerm::Recording::HistoryService*, QWidget* parent = nullptr);
    void setRecordingTarget(NovaTerm::Recording::RecordingIntent, bool connected, const QString& title);
    void setSharingActions(HistorySharingActions);
    void setTargetResolver(std::function<NovaTerm::Recording::RecordingIntent()> resolver) { _resolveTarget = std::move(resolver); }
private:
    HistoryCaptureModel* _model;
    QTableView* _table;
    ElaText* _bannerText{nullptr};
    ElaText* _status;
    ElaText* _targetLabel;
    ElaPushButton* _start;
    ElaPushButton* _stop;
    ElaPushButton* _remove;
    ElaPushButton* _keep;
    ElaText* _retentionTitle{nullptr};
    ElaText* _retentionNote{nullptr};
    ElaSpinBox* _global;
    ElaSpinBox* _capture;
    ElaSpinBox* _days;
    ElaPushButton* _apply;
    QWidget* _sharingPanel;
    ElaText* _sharingTitle{nullptr};
    ElaText* _sharingNote{nullptr};
    ElaText* _shareStatus;
    ElaPushButton* _importFile;
    ElaPushButton* _clearImports;
    HistorySharingActions _sharing;
    NovaTerm::Recording::RecordingIntent _target;
    QString _targetTitle;
    bool _connected{false};
    bool _settingsEdited{false};
    bool _hasCustomShareFeedback{false};
    bool _lastSharingCurrent{false};
    std::function<NovaTerm::Recording::RecordingIntent()> _resolveTarget;
    int selectedRow() const;
    bool sharingCurrent() const;
    void retranslateUi();
    void updateActions();
    void syncSettings();
};
