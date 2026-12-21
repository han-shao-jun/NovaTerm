/**
 * @file   HistoryRecordingPanel.cpp
 * @brief  终端历史录制、保留策略与本地日志导入弹窗实现。
 */
#include "HistoryRecordingPanel.h"
#include "DialogThemeHelper.h"
#include "MessagePrompts.h"
#include "service/LanguageManager.h"
#include "ui/models/HistoryCaptureModel.h"
#include <ElaPushButton.h>
#include <ElaScrollPageArea.h>
#include <ElaSpinBox.h>
#include <ElaTableView.h>
#include <ElaText.h>
#include <QFileDialog>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QPointer>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

using namespace NovaTerm::Recording;

/** @brief 按“前缀 + 最长取值 + 后缀”设定数值框宽度，避免中文后缀被截断。 */
static void fitSpinBoxToText(ElaSpinBox* spin)
{
    const QFontMetrics metrics(spin->font());
    int widest = 0;
    for (const int value : {spin->minimum(), spin->maximum()}) {
        widest = std::max(widest, metrics.horizontalAdvance(
            spin->prefix() + QString::number(value) + spin->suffix()));
    }
    // ElaSpinBox Inline 模式：文本左侧 10px 内边距，右侧并排两个与控件等高的方形按钮。
    const int buttons = 2 * std::max(0, spin->minimumHeight() - 2);
    spin->setFixedWidth(widest + 10 + 12 + buttons);
}

HistoryRecordingPanel::HistoryRecordingPanel(HistoryService* service, QWidget* parent)
    : ElaDialog(parent), _model(new HistoryCaptureModel(service, this))
{
    setWindowTitle(tr("History recording"));
    setModal(false);
    setIsStayTop(false);
    setIsDefaultClosed(false);
    setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
    setAppBarHeight(NovaTerm::Ui::Metrics::DialogBarHeight);
    setMinimumSize(760, 520);
    NovaTerm::Ui::clampDialogToScreen(this, QSize(980, 680));
    // 面板由终端页复用；关闭只隐藏窗口，不停止录制或销毁界面状态。
    connect(this, &ElaDialog::closeButtonClicked, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 12, 20, 18);
    layout->setSpacing(12);

    // ── 顶部隐私与共享提示卡片（原装 ElaScrollPageArea + ElaText）──
    layout->addWidget(NovaTerm::Ui::createInfoBannerCard(
        ElaIconType::CircleInfo, QString{}, this, &_bannerText));

    // ── 当前终端目标与录制操作栏 ────────────────────────────
    auto* toolbar = new QHBoxLayout;
    toolbar->setSpacing(8);

    toolbar->addWidget(NovaTerm::Ui::createIconText(ElaIconType::Terminal, 15, this));

    _targetLabel = new ElaText(this);
    _targetLabel->setTextStyle(ElaTextType::BodyStrong);
    _targetLabel->setTextPixelSize(NovaTerm::Ui::Metrics::Body);
    _targetLabel->setWordWrap(false);
    toolbar->addWidget(_targetLabel, 1);

    _start = new ElaPushButton(this);
    _start->setProperty("historyCaptureRole", "historyStart");
    NovaTerm::Ui::stylePrimaryButton(_start);

    _stop = new ElaPushButton(this);
    _stop->setProperty("historyCaptureRole", "historyStop");
    NovaTerm::Ui::styleSecondaryButton(_stop);

    _keep = new ElaPushButton(this);
    NovaTerm::Ui::styleSecondaryButton(_keep);

    _remove = new ElaPushButton(this);
    _remove->setProperty("historyCaptureRole", "historyDelete");
    NovaTerm::Ui::styleDangerButton(_remove);

    for (auto* button : {_start, _stop, _keep, _remove})
        toolbar->addWidget(button);
    layout->addLayout(toolbar);

    // ── 录制目录表格 ────────────────────────────────────────
    _table = new ElaTableView(this);
    _table->setProperty("historyCaptureRole", "historyCaptures");
    _table->setModel(_model);
    _table->setSelectionBehavior(QAbstractItemView::SelectRows);
    _table->setSelectionMode(QAbstractItemView::SingleSelection);
    _table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    _table->setAlternatingRowColors(true);
    _table->setShowGrid(false);
    _table->verticalHeader()->setVisible(false);
    _table->verticalHeader()->setDefaultSectionSize(52);
    _table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    // 首列两行展示时间戳与录制 ID；ElaTableView 额外左缩进会导致 ResizeToContents 轻度裁切秒数。
    _table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    const QFontMetrics tableMetrics(_table->font());
    const int timeColWidth = std::max(
        186, tableMetrics.horizontalAdvance(QStringLiteral("2026-12-21 23:59:59")) + 40);
    _table->setColumnWidth(0, timeColWidth);
    _table->horizontalHeader()->setStretchLastSection(true);
    _table->horizontalHeader()->setMinimumSectionSize(96);
    layout->addWidget(_table, 1);

    _status = NovaTerm::Ui::createCaptionText(QString{}, this, 12);
    _status->hide();
    layout->addWidget(_status);

    // ── 保留策略设置卡片（原装 ElaScrollPageArea + 图标标题）──
    auto* retentionCard = NovaTerm::Ui::createCardArea(this);
    auto* retentionLayout = new QVBoxLayout(retentionCard);
    retentionLayout->setContentsMargins(NovaTerm::Ui::Metrics::CardInsets);
    retentionLayout->setSpacing(10);

    retentionLayout->addLayout(NovaTerm::Ui::createSectionHeader(
        ElaIconType::Database, QString{}, retentionCard, &_retentionTitle));

    auto* limits = new QHBoxLayout;
    limits->setSpacing(10);

    _global = new ElaSpinBox(retentionCard);
    _global->setRange(1, 65536);

    _capture = new ElaSpinBox(retentionCard);
    _capture->setRange(1, 16384);

    _days = new ElaSpinBox(retentionCard);
    _days->setRange(1, 365);

    _apply = new ElaPushButton(retentionCard);
    NovaTerm::Ui::styleSecondaryButton(_apply);

    for (auto* spin : {_global, _capture, _days})
        limits->addWidget(spin);
    limits->addStretch();
    limits->addWidget(_apply);
    retentionLayout->addLayout(limits);

    _retentionNote = NovaTerm::Ui::createCaptionText(QString{}, retentionCard, 12);
    retentionLayout->addWidget(_retentionNote);
    layout->addWidget(retentionCard);

    // ── AI 共享与本地日志导入卡片 ──────────────────────────
    _sharingPanel = NovaTerm::Ui::createCardArea(this);
    auto* sharing = new QVBoxLayout(_sharingPanel);
    sharing->setContentsMargins(NovaTerm::Ui::Metrics::CardInsets);
    sharing->setSpacing(8);

    sharing->addLayout(NovaTerm::Ui::createSectionHeader(
        ElaIconType::Robot, QString{}, _sharingPanel, &_sharingTitle));

    _sharingNote = NovaTerm::Ui::createCaptionText(QString{}, _sharingPanel, 12);
    sharing->addWidget(_sharingNote);

    _shareStatus = NovaTerm::Ui::createCaptionText(QString{}, _sharingPanel, 12);
    sharing->addWidget(_shareStatus);

    auto* imports = new QHBoxLayout;
    imports->setSpacing(8);
    _importFile = new ElaPushButton(_sharingPanel);
    _importFile->setProperty("historyCaptureRole", "historyImportFile");
    NovaTerm::Ui::styleSecondaryButton(_importFile);

    _clearImports = new ElaPushButton(_sharingPanel);
    _clearImports->setProperty("historyCaptureRole", "historyClearImports");
    NovaTerm::Ui::styleSecondaryButton(_clearImports);

    imports->addWidget(_importFile);
    imports->addWidget(_clearImports);
    imports->addStretch();
    sharing->addLayout(imports);
    layout->addWidget(_sharingPanel);
    _sharingPanel->hide();

    // ── 信号连接 ────────────────────────────────────────────
    connect(_importFile, &ElaPushButton::clicked, this, [this] {
        if (!_sharing.importFile || !sharingCurrent())
            return;
        const auto currentSharing = _sharing;
        const QPointer<HistoryRecordingPanel> self(this);
        const auto selected = QFileDialog::getOpenFileName(this, tr("Import a local log (up to 16 MiB)"));
        if (!self || selected.isEmpty())
            return;
        if (!sharingCurrent()
            || _sharing.principalId != currentSharing.principalId
            || _sharing.identityVersion != currentSharing.identityVersion
            || (currentSharing.isCurrent && !currentSharing.isCurrent())) {
            updateActions();
            _hasCustomShareFeedback = true;
            _shareStatus->setText(tr("MCP access changed. Select the file again to import it."));
            _shareStatus->show();
            return;
        }
        currentSharing.importFile(currentSharing.principalId, selected,
            [self, principal = currentSharing.principalId, identity = currentSharing.identityVersion](QString message) {
                if (self && self->sharingCurrent()
                    && self->_sharing.principalId == principal
                    && self->_sharing.identityVersion == identity) {
                    self->_hasCustomShareFeedback = true;
                    self->_shareStatus->setText(std::move(message));
                    self->_shareStatus->setVisible(!self->_shareStatus->text().isEmpty());
                }
            });
    });
    connect(_clearImports, &ElaPushButton::clicked, this, [this] {
        if (_sharing.clearImports && sharingCurrent()) {
            _sharing.clearImports(_sharing.principalId);
            _hasCustomShareFeedback = true;
            _shareStatus->setText(tr("Imported resources have been cleared."));
            _shareStatus->show();
        }
    });
    connect(_model, &HistoryCaptureModel::statusChanged, this, [this](const QString& message) {
        _status->setText(message);
        _status->setVisible(!message.trimmed().isEmpty());
        syncSettings();
    });
    connect(_model, &QAbstractItemModel::modelReset, this, &HistoryRecordingPanel::updateActions);
    connect(_model, &QAbstractItemModel::dataChanged, this, [this] { updateActions(); });
    connect(_model, &HistoryCaptureModel::settingsChanged, this, &HistoryRecordingPanel::syncSettings);
    connect(_model, &HistoryCaptureModel::settingsApplied, this, [this](bool success) {
        if (success) {
            _settingsEdited = false;
            syncSettings();
        }
    });
    for (auto* spin : {_global, _capture, _days}) {
        connect(spin, &QSpinBox::valueChanged, this, [this] { _settingsEdited = true; });
        if (auto* edit = spin->findChild<QLineEdit*>())
            connect(edit, &QLineEdit::textEdited, this, [this] { _settingsEdited = true; });
    }
    connect(_table->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { updateActions(); });
    connect(_start, &ElaPushButton::clicked, this, [this] {
        if (_resolveTarget) {
            _target = _resolveTarget();
            if (_target.sessionId.isNull()) {
                _connected = false;
                updateActions();
                return;
            }
        }
        _model->start(_target);
        updateActions();
    });
    connect(_stop, &ElaPushButton::clicked, this, [this] { _model->stop(selectedRow()); });
    connect(_keep, &ElaPushButton::clicked, this, [this] {
        if (const auto d = _model->capture(selectedRow()))
            _model->retain(selectedRow(), !d->retained);
    });
    connect(_remove, &ElaPushButton::clicked, this, [this] {
        const auto d = _model->capture(selectedRow());
        if (!d || d->active)
            return;
        const bool confirmed = NovaTerm::Ui::confirm(
            this, tr("Delete recording"),
            tr("Delete this recording and its derived files?\n%1").arg(d->id.text()));
        if (confirmed) {
            // 模态事件循环期间目录可能刷新或重排，按不可变 id 重新定位行。
            for (int row = 0; row < _model->rowCount(); ++row) {
                if (_model->capture(row)->id == d->id) {
                    _model->remove(row);
                    break;
                }
            }
        }
    });
    connect(_apply, &ElaPushButton::clicked, this, [this] {
        _model->configure({
            quint64(_global->value()) * 1024 * 1024,
            quint64(_capture->value()) * 1024 * 1024,
            qint64(_days->value()) * 24 * 60 * 60 * 1000
        });
    });

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });

    retranslateUi();
    syncSettings();
    updateActions();
}

int HistoryRecordingPanel::selectedRow() const { return _table->currentIndex().row(); }

void HistoryRecordingPanel::setSharingActions(HistorySharingActions actions)
{
    _sharing = std::move(actions);
    _hasCustomShareFeedback = false;
    _sharingPanel->setVisible(bool(_sharing.importFile));
    updateActions();
}

bool HistoryRecordingPanel::sharingCurrent() const
{
    return !_sharing.principalId.isEmpty()
        && _sharing.identityVersion
        && (!_sharing.isCurrent || _sharing.isCurrent());
}

void HistoryRecordingPanel::setRecordingTarget(RecordingIntent intent, bool connected, const QString& title)
{
    _target = intent;
    _connected = connected;
    _targetTitle = title.trimmed();
    const QString display = _targetTitle.isEmpty() ? tr("None") : _targetTitle;
    _targetLabel->setText(tr("Current terminal: %1").arg(display));
    updateActions();
}

void HistoryRecordingPanel::retranslateUi()
{
    setWindowTitle(tr("History recording"));
    if (_bannerText) {
        _bannerText->setText(
            tr("Recording starts only when you choose Start. Enabling MCP access makes existing recordings readable and searchable by all AI connections. "
               "Remote output may contain passwords or other secrets; automatic masking is unavailable. File transfers are omitted and marked as gaps."));
    }
    const QString display = _targetTitle.isEmpty() ? tr("None") : _targetTitle;
    if (_targetLabel)
        _targetLabel->setText(tr("Current terminal: %1").arg(display));
    if (_start) {
        _start->setText(tr("Start for current terminal"));
        NovaTerm::Ui::fitButtonToText(_start);
    }
    if (_stop) {
        _stop->setText(tr("Stop selected"));
        NovaTerm::Ui::fitButtonToText(_stop);
    }
    if (_keep) {
        _keep->setText(tr("Keep / release selected"));
        // 文案随选中项在“保留 / 取消保留”间切换，按最长文案固定最小宽度，避免工具栏横向跳动。
        NovaTerm::Ui::fitButtonToText(_keep, {tr("Release selected"), tr("Keep selected")});
    }
    if (_remove) {
        _remove->setText(tr("Delete selected"));
        NovaTerm::Ui::fitButtonToText(_remove);
    }
    if (_retentionTitle)
        _retentionTitle->setText(tr("Retention limits"));
    if (_global) {
        _global->setSuffix(tr(" MiB total"));
        fitSpinBoxToText(_global);
    }
    if (_capture) {
        _capture->setSuffix(tr(" MiB / capture"));
        fitSpinBoxToText(_capture);
    }
    if (_days) {
        _days->setSuffix(tr(" days"));
        fitSpinBoxToText(_days);
    }
    if (_apply) {
        _apply->setText(tr("Apply retention limits"));
        NovaTerm::Ui::fitButtonToText(_apply);
    }
    if (_retentionNote) {
        _retentionNote->setText(
            tr("Kept captures are excluded from automatic cleanup and still count toward the total limit. "
               "If space cannot be reclaimed, recording stops with an unknown tail."));
    }
    if (_sharingTitle)
        _sharingTitle->setText(tr("AI access & local log import"));
    if (_sharingNote) {
        // MCP 可读取既有录制的说明已在顶部横幅给出，此处只说明导入用途，避免同一段话重复出现。
        _sharingNote->setText(
            tr("Import a local log file to create an independent resource for this run. Recordings stay readable after their terminal closes."));
    }
    if (_importFile) {
        _importFile->setText(tr("Import local log file…"));
        NovaTerm::Ui::fitButtonToText(_importFile);
    }
    if (_clearImports) {
        _clearImports->setText(tr("Clear imported files"));
        NovaTerm::Ui::fitButtonToText(_clearImports);
    }
    if (_model)
        _model->retranslate();
    updateActions();
}

void HistoryRecordingPanel::updateActions()
{
    bool active = false;
    for (int row = 0; row < _model->rowCount(); ++row) {
        const auto d = _model->capture(row);
        if (d->active && d->sessionId == _target.sessionId)
            active = true;
    }
    const auto selected = _model->capture(selectedRow());
    _start->setEnabled(_model->settingsReady() && _connected && _target.sessionId != QUuid{}
                       && !active && !_model->busy());
    _stop->setEnabled(selected && selected->active);
    _remove->setEnabled(selected && !selected->active && !_model->busy());
    _keep->setEnabled(bool(selected) && !_model->busy());
    if (selected) {
        _keep->setText(selected->retained ? tr("Release selected") : tr("Keep selected"));
    } else {
        _keep->setText(tr("Keep / release selected"));
    }

    const bool current = sharingCurrent();
    _importFile->setEnabled(current && bool(_sharing.importFile));
    _clearImports->setEnabled(current && bool(_sharing.clearImports));
    if (!_hasCustomShareFeedback || current != _lastSharingCurrent) {
        _lastSharingCurrent = current;
        _hasCustomShareFeedback = false;
        // 可用状态的说明已由顶部横幅与卡片说明给出，这里只在不可用时提示下一步。
        _shareStatus->setText(current ? QString{}
            : tr("Enable MCP access to read existing recordings or import files."));
    }
    _shareStatus->setVisible(!_shareStatus->text().isEmpty());
}

void HistoryRecordingPanel::syncSettings()
{
    const bool ready = _model->settingsReady();
    for (auto* spin : {_global, _capture, _days})
        spin->setEnabled(ready && !_model->busy());
    _apply->setEnabled(ready && !_model->busy());
    if (ready && !_settingsEdited) {
        const QSignalBlocker global(_global);
        const QSignalBlocker capture(_capture);
        const QSignalBlocker days(_days);
        const auto settings = _model->settings();
        _global->setValue(int(settings.globalBytes / (1024 * 1024)));
        _capture->setValue(int(settings.captureBytes / (1024 * 1024)));
        _days->setValue(int(settings.retentionMs / (24ll * 60 * 60 * 1000)));
    }
    updateActions();
}
