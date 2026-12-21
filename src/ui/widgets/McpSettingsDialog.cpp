/** @file McpSettingsDialog.cpp
 *  @brief 本机MCP接入、统一接入与独立会话授权。
 */
#include "McpSettingsDialog.h"
#include "DialogThemeHelper.h"
#include "mcp/McpService.h"
#include "mcp/CapabilityAdapter.h"
#include "ui/models/SettingsController.h"
#include "session/SessionTerminalController.h"
#include "service/ConfigManager.h"
#include "service/LanguageManager.h"
#include "ElaCheckBox.h"
#include "ElaComboBox.h"
#include "ElaIcon.h"
#include "ElaLineEdit.h"
#include "ElaPushButton.h"
#include "ElaText.h"
#include "ElaTreeWidget.h"
#include "ElaTheme.h"
#include <QScrollBar>
#include <QApplication>
#include <QClipboard>
#include <QHeaderView>
#include <QJsonDocument>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegion>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

namespace {

/* 授权列来自 SessionPermissionModel 的具名枚举，委托不写业务列号。
 * 本文件仍避免在匿名命名空间新增类型/枚举声明：Qt lupdate 的 C++ 解析器靠
 * 花括号嵌套推断 tr() 的 context，声明会让既有译文被误判成新条目而清空。
 * 列与权限种类的对应关系由 McpTests 的对话框权限用例逐项守住。 */

class PermissionCellDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        if (!index.data(Qt::CheckStateRole).isValid()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        QStyleOptionViewItem cell(option);
        initStyleOption(&cell, index);
        auto* style = cell.widget ? cell.widget->style() : QApplication::style();
        const QRect indicator = style->subElementRect(QStyle::SE_ItemViewItemCheckIndicator,
            &cell, cell.widget);
        if (!indicator.isValid()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        const bool available = cell.state.testFlag(QStyle::State_Enabled)
            && index.flags().testFlag(Qt::ItemIsEnabled)
            && index.flags().testFlag(Qt::ItemIsUserCheckable)
            && index.data(Qt::UserRole).toBool();
        if (!available) cell.state &= ~QStyle::State_Enabled;
        const QRect indicatorArea = indicator.adjusted(-2, -2, 2, 2).intersected(cell.rect);

        // 保留 Ela 的行背景、文字、选中与焦点绘制，只替换复选框颜色。
        painter->save();
        painter->setClipRect(indicatorArea, Qt::IntersectClip);
        style->drawPrimitive(QStyle::PE_PanelItemViewItem, &cell, painter, cell.widget);
        painter->restore();
        painter->save();
        painter->setClipRegion(QRegion(cell.rect).subtracted(QRegion(indicatorArea)), Qt::IntersectClip);
        QStyledItemDelegate::paint(painter, cell, index);
        painter->restore();

        const auto mode = eTheme->getThemeMode();
        const bool selected = cell.checkState != Qt::Unchecked;
        const bool highlighted = available && (cell.state.testFlag(QStyle::State_MouseOver)
            || cell.state.testFlag(QStyle::State_HasFocus));
        QColor fill = available ? ElaThemeColor(mode, BasicBase) : ElaThemeColor(mode, BasicDisable);
        QColor border = available ? ElaThemeColor(mode, PrimaryNormal) : ElaThemeColor(mode, BasicBorder);
        if (available && selected) {
            fill = ElaThemeColor(mode, PrimaryNormal);
            border = fill;
        } else if (highlighted) {
            border = ElaThemeColor(mode, PrimaryHover);
        }
        painter->save();
        painter->setClipRect(cell.rect, Qt::IntersectClip);
        painter->setRenderHint(QPainter::Antialiasing);
        const QRectF box = QRectF(indicator).adjusted(0.75, 0.75, -0.75, -0.75);
        painter->setPen(QPen(border, available ? 1.5 : 1.0));
        painter->setBrush(fill);
        painter->drawRoundedRect(box, 3, 3);
        if (selected) {
            const QColor mark = !available ? ElaThemeColor(mode, BasicTextDisable)
                : fill.lightness() > 128 ? ElaThemeColor(ElaThemeType::Light, BasicText)
                : ElaThemeColor(ElaThemeType::Dark, BasicText);
            painter->setPen(QPen(mark, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            if (cell.checkState == Qt::PartiallyChecked) {
                painter->drawLine(QPointF(box.left() + box.width() * 0.25, box.center().y()),
                    QPointF(box.right() - box.width() * 0.25, box.center().y()));
            } else {
                QPainterPath tick;
                tick.moveTo(box.left() + box.width() * 0.23, box.top() + box.height() * 0.52);
                tick.lineTo(box.left() + box.width() * 0.43, box.top() + box.height() * 0.72);
                tick.lineTo(box.left() + box.width() * 0.78, box.top() + box.height() * 0.30);
                painter->drawPath(tick);
            }
        }
        painter->restore();
    }

    bool editorEvent(QEvent* event, QAbstractItemModel* model,
                     const QStyleOptionViewItem& option,
                     const QModelIndex& index) override
    {
        // QTreeWidgetItem 的 flags 作用于整行；各权限列在 Qt::UserRole 记录当前是否可编辑。
        if (NovaTerm::Ui::SessionPermissionModel::isPermissionColumn(index.column())
            && !index.data(Qt::UserRole).toBool()) {
            return false;
        }
        if (NovaTerm::Ui::SessionPermissionModel::isPermissionColumn(index.column())
            && index.flags().testFlag(Qt::ItemIsEnabled)
            && index.flags().testFlag(Qt::ItemIsUserCheckable)
            && model->data(index, Qt::CheckStateRole).isValid()
            && event->type() == QEvent::MouseButtonRelease) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton
                && option.rect.contains(mouse->position().toPoint())) {
                const auto state = model->data(index, Qt::CheckStateRole).toInt();
                return model->setData(index,
                    state == Qt::Checked ? Qt::Unchecked : Qt::Checked,
                    Qt::CheckStateRole);
            }
        }
        return QStyledItemDelegate::editorEvent(event, model, option, index);
    }
};

class SessionTitleDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        QStyleOptionViewItem padded(option);
        padded.rect = option.rect.adjusted(0, 0, -10, 0);
        QStyledItemDelegate::paint(painter, padded, index);
    }
};

} // namespace

McpSettingsDialog::McpSettingsDialog(NovaTerm::Mcp::Service* service, QWidget* parent)
    : ElaDialog(parent), _service(service),
      _model(std::make_unique<NovaTerm::Ui::SessionPermissionModel>()),
      _controller(std::make_unique<NovaTerm::Ui::SettingsController>(service))
{
    setAttribute(Qt::WA_DeleteOnClose);
    setIsStayTop(false);
    setWindowTitle(tr("AI MCP access"));
    setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
    setAppBarHeight(NovaTerm::Ui::Metrics::DialogBarHeight);
    setMinimumSize(820, 520);
    NovaTerm::Ui::clampDialogToScreen(this, QSize(1060, 680));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 12, 20, 18);
    layout->setSpacing(12);

    // ── 顶部 MCP 服务配置与接入操作卡片 ─────────────────────
    auto* serviceCard = NovaTerm::Ui::createCardArea(this);
    auto* serviceLayout = new QVBoxLayout(serviceCard);
    serviceLayout->setContentsMargins(NovaTerm::Ui::Metrics::CardInsets);
    serviceLayout->setSpacing(10);

    _enabled = new ElaCheckBox(tr("Enable local MCP access"), serviceCard);
    // 顶部单行：总开关、局域网开关和监听地址选择。
    auto* topRow = new QHBoxLayout;
    topRow->setSpacing(12);
    topRow->addWidget(_enabled);
    topRow->addSpacing(12);
    _lanAccess = new ElaCheckBox(tr("允许局域网访问"), serviceCard);
    _lanAccess->setObjectName("mcpLanAccess");
    topRow->addWidget(_lanAccess);
    _listenAddress = new ElaComboBox(serviceCard);
    _listenAddress->setObjectName("mcpListenAddress");
    _listenAddress->setMinimumWidth(220);
    _listenAddress->setToolTip(tr("监听地址"));
    _listenAddress->setAccessibleName(tr("监听地址"));
    topRow->addWidget(_listenAddress);
    topRow->addStretch();
    serviceLayout->addLayout(topRow);

    _status = NovaTerm::Ui::createCaptionText(QString{}, serviceCard, 12);
    _status->setObjectName(QStringLiteral("mcpStatus"));
    _status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    serviceLayout->addWidget(_status);

    auto* actions = new QHBoxLayout;
    actions->setSpacing(8);
    _copy = new ElaPushButton(tr("Copy MCP configuration"), serviceCard);
    NovaTerm::Ui::stylePrimaryButton(_copy);
    _copyForCcSwitch = new ElaPushButton(tr("Copy for CC Switch"), serviceCard);
    NovaTerm::Ui::styleSecondaryButton(_copyForCcSwitch);
    _rotate = new ElaPushButton(tr("Reset access token"), serviceCard);
    _rotate->setObjectName("mcpRotateAccessToken");
    NovaTerm::Ui::styleSecondaryButton(_rotate);
    _forgetUploads = new ElaPushButton(tr("清除上传确认记忆"), serviceCard);
    _forgetUploads->setObjectName("mcpClearUploadMemory");
    NovaTerm::Ui::styleSecondaryButton(_forgetUploads);
    actions->addWidget(_copy);
    actions->addWidget(_copyForCcSwitch);
    actions->addStretch();
    actions->addWidget(_forgetUploads);
    actions->addWidget(_rotate);
    serviceLayout->addLayout(actions);
    layout->addWidget(serviceCard);

    // ── 会话授权区域标题行 ──────────────────────────────────
    auto* sessionsHeader = NovaTerm::Ui::createSectionHeader(
        ElaIconType::ShieldHalved, tr("会话授权"), this, &_sessionsTitle);
    _takeOver = new ElaPushButton(tr("接管选中会话"), this);
    NovaTerm::Ui::styleSecondaryButton(_takeOver);
    sessionsHeader->addWidget(_takeOver);
    layout->addLayout(sessionsHeader);

    _sessions = new ElaTreeWidget(this);
    _sessions->setColumnCount(NovaTerm::Ui::SessionPermissionModel::ColumnCount);
    _sessions->setHeaderLabels({tr("Session"), tr("State"), tr("Read output"),
        tr("允许文件传输"), tr("允许执行命令"), tr("允许托管提权"), tr("允许清空终端"), tr("宽松权限"), tr("提权凭据"), tr("当前操作")});
    _sessions->headerItem()->setToolTip(NovaTerm::Ui::SessionPermissionModel::index(
        NovaTerm::Ui::SessionPermissionModel::Column::FileTransfer),
        tr("独立允许 SFTP 上传/下载与串口文件发送；不要求共享终端读取。新建或重连后的连接默认允许，可在此取消授权。"));
    _sessions->headerItem()->setToolTip(NovaTerm::Ui::SessionPermissionModel::index(
        NovaTerm::Ui::SessionPermissionModel::Column::RelaxedPermissions),
        tr("普通命令已授权，AI 无需逐条询问；客户端强制审批仍由客户端控制。"));
    // 授权列整格均可点击，避免仅命中小尺寸复选框时才能切换状态。
    _sessions->setTextElideMode(Qt::ElideRight);
    _sessions->setItemDelegateForColumn(0, new SessionTitleDelegate(_sessions));
    auto* permissionDelegate = new PermissionCellDelegate(_sessions);
    for (int column = 0; column < NovaTerm::Ui::SessionPermissionModel::ColumnCount; ++column) {
        if (NovaTerm::Ui::SessionPermissionModel::isPermissionColumn(column))
            _sessions->setItemDelegateForColumn(column, permissionDelegate);
    }
    _sessions->setRootIsDecorated(false);
    _sessions->setItemHeight(38);
    connect(eTheme, &ElaTheme::themeModeChanged, _sessions,
        [this] { updateElevationWarningIcons(); });
    auto* sessionHeader = _sessions->header();
    sessionHeader->setStretchLastSection(false);
    sessionHeader->setMinimumSectionSize(76);
    sessionHeader->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int column = 1;
         column < NovaTerm::Ui::SessionPermissionModel::index(
             NovaTerm::Ui::SessionPermissionModel::Column::Operation); ++column)
        sessionHeader->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    sessionHeader->setSectionResizeMode(NovaTerm::Ui::SessionPermissionModel::index(
        NovaTerm::Ui::SessionPermissionModel::Column::Operation), QHeaderView::ResizeToContents);
    layout->addWidget(_sessions, 1);

    connect(_forgetUploads, &QPushButton::clicked, this, [this] {
        if (!_service || !_service->clearUploadMemory()) { reportFailure(); return; }
        _status->setText(tr("已清除上传确认记忆，下次上传时会在 AI 对话中确认一次。"));
    });
    connect(_enabled, &QCheckBox::toggled, this, [this](bool enabled) {
        if (!_refreshing && _controller && !_controller->setEnabled(enabled)) { refresh(); reportFailure(); }
    });
    connect(_lanAccess, &QCheckBox::toggled, this, [this](bool enabled) {
        if (_refreshing || !_service) return;
        if (!enabled) { applyListenAddress(QStringLiteral("127.0.0.1")); return; }
        auto address = _listenAddress->currentData().toString();
        if (address.isEmpty() || address == QStringLiteral("127.0.0.1")) {
            if (_listenAddress->count() < 2) {
                refresh();
                _status->setText(tr("未找到可用的局域网地址。"));
                return;
            }
            address = _listenAddress->itemData(1).toString();
        }
        applyListenAddress(address);
    });
    connect(_listenAddress, QOverload<int>::of(&ElaComboBox::currentIndexChanged), this, [this](int) {
        if (_refreshing || !_service || !_lanAccess->isChecked()) return;
        applyListenAddress(_listenAddress->currentData().toString());
    });
    connect(_rotate, &QPushButton::clicked, this, [this] {
        if (!_controller || !_controller->rotateToken()) { reportFailure(); return; }
        refresh();
        _status->setText(tr("Access token reset. Copy the updated configuration for all AI connections."));
    });
    connect(_copy, &QPushButton::clicked, this, [this] {
        if (!_service) return;
        const auto configuration = _service->clientConfiguration();
        if (configuration.isEmpty()) { reportConfigurationFailure(); return; }
        QApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(configuration).toJson()));
        _status->setText(tr("Configuration copied. It contains an access token; keep it private."));
    });
    connect(_copyForCcSwitch, &QPushButton::clicked, this, [this] {
        if (!_service) return;
        const auto configuration = _service->ccSwitchConfiguration();
        if (configuration.isEmpty()) { reportConfigurationFailure(); return; }
        QApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(configuration).toJson()));
        _status->setText(tr("CC Switch configuration copied. It contains an access token; keep it private."));
    });
    connect(_takeOver, &QPushButton::clicked, this, [this] {
        if (!_service || !_sessions->currentItem()) return;
        const auto* item = _sessions->currentItem();
        const auto entry = _service->directory().find(item->data(0, Qt::UserRole).toString());
        if (entry && entry->session)
            entry->session->terminalController()->release({}, QStringLiteral("preempted"));
        refresh();
    });
    connect(_sessions, &QTreeWidget::currentItemChanged, this,
        [this](QTreeWidgetItem*, QTreeWidgetItem*) { updateTakeOverState(); });
    connect(_sessions, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        if (_refreshing || !_service || !_model || !_controller
            || !NovaTerm::Ui::SessionPermissionModel::isPermissionColumn(column)) {
            return;
        }
        using Model = NovaTerm::Ui::SessionPermissionModel;
        const int readColumn = Model::index(Model::Column::ReadOutput);
        const int fileTransferColumn = Model::index(Model::Column::FileTransfer);
        const int terminalColumn = Model::index(Model::Column::TerminalInput);
        const int elevationColumn = Model::index(Model::Column::Elevation);
        auto* root = item;
        const auto id = root->data(0, Qt::UserRole).toString();
        const auto* row = _model->find(id);
        if (!row || row->client.str() != _service->access().accessId()
            || _accessIdentity != _service->access().identityVersion(row->client.str())) {
            // 刷新排队期间可能已重连或重置接入令牌。旧行的“撤权”不能把其他仍勾选
            // 的权限写到新连接；也不能在 Qt setData 发射栈里删除旧行。
            QMetaObject::invokeMethod(this, [this] { refresh(); }, Qt::QueuedConnection);
            return;
        }
        {
            // 完整终端输入在现有界面语义里同时选择读取共享；取消输入则撤销提权。
            const QSignalBlocker blocker(_sessions);
            if (column == terminalColumn && root->checkState(terminalColumn) == Qt::Checked)
                root->setCheckState(readColumn, Qt::Checked);
            if (column == terminalColumn && root->checkState(terminalColumn) != Qt::Checked)
                root->setCheckState(elevationColumn, Qt::Unchecked);
        }
        const bool read = root->checkState(readColumn) == Qt::Checked;
        if (!read && column != readColumn && column != fileTransferColumn) {
            // 读取未共享时，依赖读取的执行类授权不可保存；文件传输是独立权限，
            // 只要求连接就绪，因此不在此拦截。排队刷新复原控件，不提交事务。
            QMetaObject::invokeMethod(this, [this] { refresh(); }, Qt::QueuedConnection);
            return;
        }
        bool applied = true;
        if (column == readColumn) {
            if (!read) {
                const QSignalBlocker blocker(_sessions);
                for (int current = terminalColumn; current < Model::ColumnCount; ++current)
                    if (Model::isPermissionColumn(current))
                        root->setCheckState(current, Qt::Unchecked);
            }
            applied = applyPermission(root, *row,
                NovaTerm::Mcp::PermissionKind::ReadOutput, read);
        } else {
            const auto kind = NovaTerm::Ui::SessionPermissionModel::permissionForColumn(column);
            applied = kind && applyPermission(root, *row, *kind,
                root->checkState(column) == Qt::Checked);
        }
        if (!applied) {
            // itemChanged 位于 QTreeWidgetItem::setData 的发射栈内；此处
            // 同步 clear/rebuild 会删除 Qt 尚在访问的 item。退回事件循环后刷新。
            QMetaObject::invokeMethod(this, [this] {
                refresh();
                reportFailure();
            }, Qt::QueuedConnection);
        }
    });

    if (_service) connect(_service, &NovaTerm::Mcp::Service::changed,
        this, &McpSettingsDialog::refresh, Qt::QueuedConnection);
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });
    refresh();
}

McpSettingsDialog::~McpSettingsDialog() = default;

void McpSettingsDialog::retranslateUi()
{
    setWindowTitle(tr("AI MCP access"));
    if (_enabled) _enabled->setText(tr("Enable local MCP access"));
    if (_lanAccess) _lanAccess->setText(tr("允许局域网访问"));
    if (_listenAddress) {
        _listenAddress->setToolTip(tr("监听地址"));
        _listenAddress->setAccessibleName(tr("监听地址"));
    }
    if (_copy) {
        _copy->setText(tr("Copy MCP configuration"));
        NovaTerm::Ui::fitButtonToText(_copy);
    }
    if (_copyForCcSwitch) {
        _copyForCcSwitch->setText(tr("Copy for CC Switch"));
        NovaTerm::Ui::fitButtonToText(_copyForCcSwitch);
    }
    if (_rotate) {
        _rotate->setText(tr("Reset access token"));
        NovaTerm::Ui::fitButtonToText(_rotate);
    }
    if (_forgetUploads) {
        _forgetUploads->setText(tr("清除上传确认记忆"));
        NovaTerm::Ui::fitButtonToText(_forgetUploads);
    }
    if (_sessionsTitle) _sessionsTitle->setText(tr("会话授权"));
    if (_takeOver) {
        _takeOver->setText(tr("接管选中会话"));
        NovaTerm::Ui::fitButtonToText(_takeOver);
    }
    if (_sessions) {
        _sessions->setHeaderLabels({tr("Session"), tr("State"), tr("Read output"),
            tr("允许文件传输"), tr("允许执行命令"), tr("允许托管提权"), tr("允许清空终端"), tr("宽松权限"), tr("提权凭据"), tr("当前操作")});
        _sessions->headerItem()->setToolTip(NovaTerm::Ui::SessionPermissionModel::index(
            NovaTerm::Ui::SessionPermissionModel::Column::FileTransfer),
            tr("独立允许 SFTP 上传/下载与串口文件发送；不要求共享终端读取。新建或重连后的连接默认允许，可在此取消授权。"));
        _sessions->headerItem()->setToolTip(NovaTerm::Ui::SessionPermissionModel::index(
            NovaTerm::Ui::SessionPermissionModel::Column::RelaxedPermissions),
            tr("普通命令已授权，AI 无需逐条询问；客户端强制审批仍由客户端控制。"));
    }
    refresh();
}

void McpSettingsDialog::editElevationCredentials(const QString& sessionId)
{
    if (!_service) return;
    const auto entry = _service->directory().find(sessionId);
    if (!entry || !entry->session) return;
    const auto binding = *entry;
    const auto matchesBinding = [binding](const SessionDirectory::Entry& current) {
        return binding.session && current.session == binding.session
            && current.id == binding.id && current.attachmentId == binding.attachmentId
            && current.epoch == binding.epoch && current.generation == binding.generation
            && current.targetFingerprint == binding.targetFingerprint
            && current.transport == binding.transport && current.kind == binding.kind
            && current.state == SessionState::Running;
    };
    auto* dialog = new ElaDialog(this);
    dialog->setObjectName(QStringLiteral("mcpElevationCredentialsDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setIsStayTop(false);
    dialog->setWindowTitle(tr("提权凭据 — %1").arg(entry->title));
    dialog->setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
    dialog->setAppBarHeight(NovaTerm::Ui::Metrics::DialogBarHeight);
    dialog->setMinimumSize(500, 360);
    NovaTerm::Ui::clampDialogToScreen(dialog, QSize(580, 410));

    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(20, 12, 20, 18);
    layout->setSpacing(12);

    layout->addWidget(NovaTerm::Ui::createInfoBannerCard(
        ElaIconType::ShieldHalved,
        tr("sudo 认证密码和 su root 密码分别保存，不使用 SSH 登录密码。保存后不回填。只有明确授权且可信适配器可用时才能托管认证；当前适配器不可用。撤销授权不会退出已经获得的 root Shell。"),
        dialog));

    const auto storagePersistent = _controller->elevationCredentialsPersistent();
    auto* status = NovaTerm::Ui::createCaptionText(!storagePersistent.has_value()
        ? tr("存储：尚未确认。保存密码后显示实际存储方式。密码仅在本机设置，不对 MCP 客户端开放。")
        : *storagePersistent ? tr("存储：系统凭据库。密码仅在本机设置，不对 MCP 客户端开放。")
        : tr("存储：仅本次运行。密码仅在本机设置，不对 MCP 客户端开放。"), dialog, 12);
    status->setObjectName(QStringLiteral("mcpElevationCredentialStorageStatus"));
    layout->addWidget(status);

    for (const auto& method : {QStringLiteral("sudo"), QStringLiteral("su")}) {
        auto* methodCard = NovaTerm::Ui::createCardArea(dialog);
        auto* cardLayout = new QVBoxLayout(methodCard);
        cardLayout->setContentsMargins(NovaTerm::Ui::Metrics::CardInsets);
        cardLayout->setSpacing(8);

        cardLayout->addLayout(NovaTerm::Ui::createSectionHeader(
            ElaIconType::Key,
            method == "sudo" ? tr("sudo 认证密码") : tr("su root 密码"),
            methodCard));
        auto* row = new QHBoxLayout;
        row->setSpacing(8);
        auto* password = new ElaLineEdit(methodCard);
        password->setObjectName(QStringLiteral("mcpElevationPassword_") + method);
        password->setEchoMode(QLineEdit::Password);
        password->setMaxLength(1024);
        password->setMinimumHeight(34);
        password->setPlaceholderText(tr("输入新密码；留空不会删除"));
        auto* save = new ElaPushButton(tr("保存 / 替换"), methodCard);
        NovaTerm::Ui::stylePrimaryButton(save);
        auto* remove = new ElaPushButton(tr("删除"), methodCard);
        NovaTerm::Ui::styleDangerButton(remove);
        save->setObjectName(QStringLiteral("mcpElevationSave_") + method);
        remove->setObjectName(QStringLiteral("mcpElevationRemove_") + method);
        remove->setEnabled(_controller->hasElevationCredential(*entry, method));
        row->addWidget(password, 1);
        row->addWidget(save);
        row->addWidget(remove);
        cardLayout->addLayout(row);
        layout->addWidget(methodCard);
        const auto update = [this, sessionId, binding, matchesBinding, method, password, save, remove, status,
                             guard = QPointer<ElaDialog>(dialog)](bool deleting) {
            if (!guard || !_service || !_controller) return;
            auto* controller = _controller.get();
            const auto current = _service->directory().find(sessionId);
            if (!current || !matchesBinding(*current)) {
                password->clear();
                save->setEnabled(false);
                remove->setEnabled(false);
                status->setText(tr("会话连接或目标已变化，未提交凭据操作。请关闭并重新打开设置。"));
                return;
            }
            QByteArray secret = deleting ? QByteArray{} : password->text().toUtf8();
            password->clear();
            save->setEnabled(false);
            remove->setEnabled(false);
            status->setText(tr("正在访问本机凭据库；可以关闭此窗口。"));
            const auto completed = [guard, service = _service, controller, sessionId,
                                    matchesBinding, method, save, remove, status](bool ok) {
                if (!guard || !service) return;
                const auto active = service->directory().find(sessionId);
                if (!active || !matchesBinding(*active)) {
                    save->setEnabled(false);
                    remove->setEnabled(false);
                    status->setText(McpSettingsDialog::tr("会话连接或目标已变化；凭据操作针对打开窗口时的原目标。请关闭并重新打开设置。"));
                    return;
                }
                save->setEnabled(true);
                remove->setEnabled(controller->hasElevationCredential(*active, method));
                const auto persistent = controller->elevationCredentialsPersistent();
                status->setText(ok
                    ? (!persistent.has_value()
                        ? McpSettingsDialog::tr("已更新，存储方式尚未确认。托管提权授权已撤销，请按需重新授权。")
                        : *persistent ? McpSettingsDialog::tr("已更新系统凭据库。托管提权授权已撤销，请按需重新授权。")
                        : McpSettingsDialog::tr("已更新，仅本次运行保存。托管提权授权已撤销，请按需重新授权。"))
                    : McpSettingsDialog::tr("凭据操作失败；请检查会话身份、密码是否为空及凭据库权限。"));
            };
            if (!controller->configureElevationCredentialAsync(
                    binding, method, std::move(secret), deleting, completed)) completed(false);
        };
        connect(save, &QPushButton::clicked, dialog, [update] { update(false); });
        connect(remove, &QPushButton::clicked, dialog, [update] { update(true); });
    }
    layout->addStretch();

    auto* footer = new QHBoxLayout;
    footer->addStretch();
    auto* closeButton = new ElaPushButton(tr("关闭"), dialog);
    NovaTerm::Ui::styleSecondaryButton(closeButton);
    closeButton->setMinimumWidth(88);
    connect(closeButton, &QPushButton::clicked, dialog, &QDialog::close);
    footer->addWidget(closeButton);
    layout->addLayout(footer);

    dialog->open();
}

bool McpSettingsDialog::applyPermission(QTreeWidgetItem* root,
    const NovaTerm::Ui::SessionPermissionRow& row,
    NovaTerm::Mcp::PermissionKind kind, bool selected)
{
    if (!_model || !_controller || !root)
        return false;
    const auto outcome = _controller->submit(row, kind, selected);
    if (outcome.status != NovaTerm::Ui::SettingsController::Status::Applied)
        return false;
    if (!_model->replaceRow(outcome.row))
        return false;
    const auto& updated = outcome.row;
    using Model = NovaTerm::Ui::SessionPermissionModel;
    const int readColumn = Model::index(Model::Column::ReadOutput);
    const int fileTransferColumn = Model::index(Model::Column::FileTransfer);
    const int terminalColumn = Model::index(Model::Column::TerminalInput);
    const int elevationColumn = Model::index(Model::Column::Elevation);
    const int clearColumn = Model::index(Model::Column::ClearTerminal);
    const int relaxedColumn = Model::index(Model::Column::RelaxedPermissions);
    // 服务端级联结果回写控件；整个过程屏蔽信号，避免在 itemChanged 栈内递归。
    const QSignalBlocker blocker(_sessions);
    root->setCheckState(readColumn, updated.selection.read ? Qt::Checked : Qt::Unchecked);
    root->setData(readColumn, Qt::UserRole, true);
    root->setCheckState(fileTransferColumn,
        updated.selection.fileTransfer ? Qt::Checked : Qt::Unchecked);
    root->setData(fileTransferColumn, Qt::UserRole, updated.fileTransferSelectable);
    root->setCheckState(terminalColumn,
        updated.selection.fullTerminalInput ? Qt::Checked : Qt::Unchecked);
    root->setData(terminalColumn, Qt::UserRole, true);
    root->setCheckState(elevationColumn,
        updated.selection.elevation ? Qt::Checked : Qt::Unchecked);
    root->setData(elevationColumn, Qt::UserRole, updated.elevationSelectable);
    root->setCheckState(clearColumn,
        updated.selection.clearTerminal ? Qt::Checked : Qt::Unchecked);
    root->setData(clearColumn, Qt::UserRole, updated.clearTerminalSelectable);
    root->setCheckState(relaxedColumn,
        updated.selection.relaxedPermissions ? Qt::Checked : Qt::Unchecked);
    root->setData(relaxedColumn, Qt::UserRole, updated.relaxedPermissionsSelectable);
    return true;
}

void McpSettingsDialog::reportFailure()
{
    // AccessStore 把最近一次保存失败的原因留在 lastSaveFailure()，这里取用后
    // 立刻清空，避免上一次失败的原因被下一次无关失败误读。目录未加固与被别的
    // 实例持锁占用是两种最常见也最难自察的成因，处置完全不同，因此各自给一条
    // 可操作的提示。
    if (!_service) return;
    using Failure = NovaTerm::Ui::SettingsController::SaveFailure;
    const Failure reason = _controller->lastSaveFailure();
    _controller->clearSaveFailure();
    if (reason == Failure::Locked) {
        _status->setText(tr("Cannot update MCP access settings: another NovaTerm instance is holding the shared access file. Close that instance and try again."));
        return;
    }
    if (reason == Failure::Directory) {
        _status->setText(tr("Cannot update MCP access settings: the MCP state directory is not private to this user. Fix its permissions and owner, then try again."));
        return;
    }
    if (reason == Failure::Revision) {
        _status->setText(tr("无法更新 MCP 接入设置：共享配置文件已被另一个实例改写，请重新打开设置后重试。"));
        return;
    }
    if (reason == Failure::Write) {
        _status->setText(tr("无法写入 MCP 接入设置：请检查 MCP 状态目录是否可写。"));
        return;
    }
    _status->setText(tr("Operation failed. Check access settings, storage permissions, and active commands."));
}

QString McpSettingsDialog::serviceStartupFailureText() const
{
    if (!_service) return {};
    const QString state = _service->status();
    if (state == QStringLiteral("HTTP startup failed")) {
        return tr("MCP HTTP 服务启动失败：端口 %1 已被占用。请关闭另一个 NovaTerm 实例或占用该端口的程序后重试；如确需同时运行多个实例，请为当前实例设置 NOVATERM_MCP_HTTP_PORT。")
            .arg(_service->configuredPort());
    }
    if (state == QStringLiteral("Cannot secure HTTP endpoint directory")) {
        return tr("MCP HTTP 服务无法启动：运行时目录未通过权限校验。请检查用户本地数据目录的属主与 0700 权限。");
    }
    return {};
}

void McpSettingsDialog::reportConfigurationFailure()
{
    if (!_service) return;
    const QString startupFailure = serviceStartupFailureText();
    if (!startupFailure.isEmpty()) {
        _status->setText(startupFailure);
        return;
    }
    const QString state = _service->status();
    if (state == QStringLiteral("Disabled")) {
        _status->setText(tr("请先勾选“启用本机 MCP 接入”，再复制配置。"));
        return;
    }
    if (state == QStringLiteral("Starting")) {
        _status->setText(tr("MCP 服务正在启动，请稍后重试。"));
        return;
    }
    _status->setText(tr("无法读取接入令牌：系统凭据库不可用或令牌已失效。请重置接入令牌后重试。"));
}

void McpSettingsDialog::applyListenAddress(const QString& address)
{
    if (!_service) return;
    const auto normalized = address.trimmed().isEmpty()
        ? QStringLiteral("127.0.0.1") : address.trimmed();
    if (!_service->setListenAddress(normalized)) {
        refresh();
        _status->setText(tr("无法监听所选地址；请确认该地址仍属于本机且端口可用。"));
        return;
    }
    const bool lan = normalized != QStringLiteral("127.0.0.1");
    static_cast<void>(ConfigManager::setValues({{QStringLiteral("mcp.lanAccess"), lan},
                                                {QStringLiteral("mcp.listenAddress"), normalized}}));
    refresh();
    if (lan)
        _status->setText(_status->text() + '\n'
            + tr("已切换监听地址；现有 MCP 客户端连接已断开，需要重新连接。"));
}
void McpSettingsDialog::refresh()
{
    if (_refreshing || !_service) return;
    _refreshing = true;
    const QSignalBlocker sessionsBlocker(_sessions), enabledBlocker(_enabled),
        lanBlocker(_lanAccess), addressBlocker(_listenAddress);
    _enabled->setChecked(_controller->enabled());
    // 监听地址：未启用局域网时显示保存的局域网候选，但服务端仍只监听回环。
    const auto lanAddresses = NovaTerm::Mcp::Service::availableLanAddresses();
    const auto currentAddress = _service->listenAddress();
    const bool lanEnabled = currentAddress != QStringLiteral("127.0.0.1");
    _listenAddress->clear();
    _listenAddress->addItem(tr("仅本机（127.0.0.1）"), QStringLiteral("127.0.0.1"));
    for (const auto& address : lanAddresses)
        _listenAddress->addItem(address, address);
    auto selected = lanEnabled ? currentAddress : QStringLiteral("127.0.0.1");
    int addressIndex = _listenAddress->findData(selected);
    if (addressIndex < 0) addressIndex = 0;
    _listenAddress->setCurrentIndex(addressIndex);
    _listenAddress->setEnabled(lanEnabled && !lanAddresses.isEmpty());
    _lanAccess->setChecked(lanEnabled);
    _lanAccess->setEnabled(!lanAddresses.isEmpty() || lanEnabled);
    QString state = _service->status();
    const QString startupFailure = serviceStartupFailureText();
    QString statusText;
    if (!startupFailure.isEmpty()) {
        statusText = startupFailure;
    } else {
        if (state == "Disabled") state = tr("Disabled");
        else if (state == "Listening") state = tr("Listening");
        else if (state == "Starting") state = tr("Starting");
        statusText = tr("Status: %1; instance: %2").arg(state, _service->instanceId());
        for (const auto& endpoint : _service->httpEndpoints()) statusText += '\n' + endpoint;
    }
    _status->setText(statusText);
    // 服务启动失败时无法生成有效端点与令牌配置；禁用复制并保留原因提示。
    const bool canCopyConfiguration = startupFailure.isEmpty();
    if (_copy) {
        _copy->setEnabled(canCopyConfiguration);
        _copy->setToolTip(canCopyConfiguration ? QString{} : startupFailure);
    }
    if (_copyForCcSwitch) {
        _copyForCcSwitch->setEnabled(canCopyConfiguration);
        _copyForCcSwitch->setToolTip(canCopyConfiguration ? QString{} : startupFailure);
    }
    const auto clientId = _service->access().accessId();
    _accessIdentity = _service->access().identityVersion(clientId);
    QString currentSession;
    if (const auto* current = _sessions->currentItem())
        currentSession = current->data(0, Qt::UserRole).toString();
    const int scrollPosition = _sessions->verticalScrollBar()->value();
    _sessions->clear();
    _model->rebuild(_controller->rows(clientId));
    using Model = NovaTerm::Ui::SessionPermissionModel;
    const int readColumn = Model::index(Model::Column::ReadOutput);
    const int fileTransferColumn = Model::index(Model::Column::FileTransfer);
    const int terminalColumn = Model::index(Model::Column::TerminalInput);
    const int elevationColumn = Model::index(Model::Column::Elevation);
    const int clearColumn = Model::index(Model::Column::ClearTerminal);
    const int relaxedColumn = Model::index(Model::Column::RelaxedPermissions);
    const int credentialsColumn = Model::index(Model::Column::Credentials);
    const int operationColumn = Model::index(Model::Column::Operation);
    for (const auto& row : _model->rows()) {
        auto* item = new QTreeWidgetItem(_sessions, {row.title, row.state, {}, {}, {}, {}});
        item->setData(0, Qt::UserRole, row.key.sessionId);
        item->setToolTip(0, row.title + '\n' + row.key.sessionId);
        item->setCheckState(readColumn,
            row.selection.read ? Qt::Checked : Qt::Unchecked);
        item->setData(readColumn, Qt::UserRole, true);
        item->setCheckState(fileTransferColumn,
            row.selection.fileTransfer ? Qt::Checked : Qt::Unchecked);
        item->setData(fileTransferColumn, Qt::UserRole, row.fileTransferSelectable);
        item->setToolTip(fileTransferColumn, tr("独立允许 SFTP 上传/下载与串口文件发送。不要求共享终端读取；执行类权限，重连后需重新授权。新建或重连后的连接默认允许，可在此取消授权。首次上传仍需在 AI 对话中确认一次。"));
        item->setCheckState(terminalColumn,
            row.selection.fullTerminalInput ? Qt::Checked : Qt::Unchecked);
        item->setData(terminalColumn, Qt::UserRole, true);
        item->setToolTip(terminalColumn, tr("允许所有使用此令牌的 AI 在本次连接输入文本、按键并执行命令。新建或重连后的连接默认允许，可在此取消授权。"));
        item->setCheckState(relaxedColumn,
            row.selection.relaxedPermissions ? Qt::Checked : Qt::Unchecked);
        item->setData(relaxedColumn, Qt::UserRole, row.relaxedPermissionsSelectable);
        item->setToolTip(relaxedColumn, tr("须先允许执行命令。勾选后，当前任务内的普通命令一律放行，AI 无需逐条询问；客户端强制审批仍由客户端控制。默认关闭。历史会话会记住此选择，重连就绪后自动恢复。取消勾选或撤销读取、执行权限会清除保存的选择。不自动应答终端提示，不扩大提权、破坏性操作或上传授权。"));
        item->setCheckState(clearColumn,
            row.selection.clearTerminal ? Qt::Checked : Qt::Unchecked);
        item->setData(clearColumn, Qt::UserRole, row.clearTerminalSelectable);
        item->setToolTip(clearColumn, tr("须先共享读取且会话已连接。独立允许清空本机屏幕或滚动历史，影响人的本机显示；不向设备发送字节、不停止远端程序，也不删除独立历史录制。新建或重连后的连接默认允许，可在此取消授权。"));
        item->setCheckState(elevationColumn,
            row.selection.elevation ? Qt::Checked : Qt::Unchecked);
        // 已有授权始终允许撤销；不满足条件时仅禁止新勾选，不能锁住整行。
        item->setData(elevationColumn, Qt::UserRole, row.elevationSelectable);
        const auto& elevationDisabled = row.capability.elevationGrantDisabledReason;
        const auto& elevationUnavailable = row.capability.elevationDisabledReason;
        QString elevationStatus, elevationReason;
        bool elevationWarning = false;
        if (elevationDisabled == "SESSION_NOT_READY") {
            elevationStatus = tr("未连接");
            elevationReason = tr("会话未连接，暂不能授权托管提权。");
        } else if (elevationDisabled == "TERMINAL_PERMISSION_REQUIRED") {
            elevationStatus = tr("需执行权限");
            elevationReason = tr("请先勾选允许执行命令，再授权托管提权。");
        } else if (elevationDisabled == "CREDENTIAL_UPDATE_IN_PROGRESS") {
            elevationStatus = tr("凭据更新中");
            elevationReason = tr("正在更新提权凭据，请稍后重新授权。");
        } else if (elevationUnavailable == "TARGET_IDENTITY_UNVERIFIED") {
            elevationStatus = tr("身份未验证");
            elevationWarning = true;
            elevationReason = tr("可以保存提权授权，但目标身份尚未验证，不能绑定凭据或实际提权。");
        } else if (elevationUnavailable == "ELEVATION_ADAPTER_UNAVAILABLE") {
            elevationStatus = tr("适配器不可用");
            elevationWarning = true;
            elevationReason = tr("可以保存提权授权，但当前没有可信认证适配器，不会读取或发送密码。");
        }
        item->setText(elevationColumn, elevationStatus);
        // 阻止实际提权的状态加警示图标；Ela 表格样式忽略文字前景色，只能用图标区分。
        item->setData(elevationColumn, ElevationWarningRole, elevationWarning);
        const auto elevationHelp = tr("须先允许执行命令；勾选仅保存授权。实际提权还需要可信目标身份及认证适配器，保存密码不会自动启用提权。");
        item->setToolTip(elevationColumn, elevationReason.isEmpty() ? elevationHelp
            : elevationReason + '\n' + elevationHelp);
        // 单元格控件会被拉伸到整行高度；放入居中布局的容器，使按钮在行内垂直居中且不被裁切。
        auto* credentialsCell = new QWidget(_sessions);
        auto* credentialsLayout = new QHBoxLayout(credentialsCell);
        credentialsLayout->setContentsMargins(4, 0, 4, 0);
        auto* credentials = new ElaPushButton(row.sudoSaved && row.suSaved ? tr("sudo / su")
            : row.sudoSaved ? tr("sudo") : row.suSaved ? tr("su") : tr("未配置"), credentialsCell);
        credentials->setObjectName(QStringLiteral("mcpElevationCredentials"));
        QFont credentialsFont = credentials->font();
        credentialsFont.setPixelSize(13);
        credentials->setFont(credentialsFont);
        credentials->setBorderRadius(5);
        credentials->setFixedHeight(30);
        NovaTerm::Ui::fitButtonToText(credentials);
        credentialsLayout->addWidget(credentials, 0, Qt::AlignCenter);
        credentialsCell->setEnabled(elevationUnavailable != "TARGET_IDENTITY_UNVERIFIED");
        credentials->setToolTip(!row.credentialsPersistent.has_value()
            ? tr("密码存储方式尚未确认；保存后显示实际存储方式。保存不代表授权使用，也不启用认证适配器。")
            : *row.credentialsPersistent ? tr("密码保存在系统凭据库；保存不代表授权使用，也不启用认证适配器。")
            : tr("密码仅本次运行保留；保存不代表授权使用，也不启用认证适配器。"));
        connect(credentials, &QPushButton::clicked, this,
            [this, id = row.key.sessionId] { editElevationCredentials(id); });
        _sessions->setItemWidget(item, credentialsColumn, credentialsCell);
        // 会话与命令状态来自协议层的英文标识（SessionDirectory::stateName 等），界面显示译文。
        QString sessionState = row.state;
        if (row.state == "created") sessionState = tr("Created");
        else if (row.state == "connecting") sessionState = tr("Connecting");
        else if (row.state == "running") sessionState = tr("Connected");
        else if (row.state == "reconnecting") sessionState = tr("Reconnecting");
        else if (row.state == "failed") sessionState = tr("Failed");
        else if (row.state == "closing") sessionState = tr("Closing");
        else if (row.state == "closed") sessionState = tr("Closed");
        item->setText(Model::index(Model::Column::State), sessionState);
        QString operation = row.terminalOwner.isEmpty() ? tr("空闲") : tr("Agent 操作");
        if (row.controlState == "preempted") operation = tr("用户接管");
        // "none" 表示没有命令，不再拼接；其余命令状态显示译文，未知标识原样保留。
        if (!row.commandState.isEmpty() && row.commandState != "none") {
            QString command = row.commandState;
            if (command == "submitted") command = tr("Command submitted");
            else if (command == "running") command = tr("Command running");
            else if (command == "finished") command = tr("Command finished");
            else if (command == "unknown") command = tr("Command state unknown");
            operation += " / " + command;
        }
        item->setText(operationColumn, operation);
    }
    _sessions->setEnabled(!clientId.isEmpty() && _controller->enabled());
    if (!currentSession.isEmpty()) {
        for (int i = 0; i < _sessions->topLevelItemCount(); ++i) {
            if (_sessions->topLevelItem(i)->data(0, Qt::UserRole).toString()
                == currentSession) {
                _sessions->setCurrentItem(_sessions->topLevelItem(i));
                break;
            }
        }
    }
    _sessions->verticalScrollBar()->setValue(scrollPosition);
    _refreshing = false;
    updateElevationWarningIcons();
    updateTakeOverState();
}

void McpSettingsDialog::updateElevationWarningIcons()
{
    if (!_sessions)
        return;
    const int elevationColumn = NovaTerm::Ui::SessionPermissionModel::index(
        NovaTerm::Ui::SessionPermissionModel::Column::Elevation);
    const QIcon warning = ElaIcon::getInstance()->getElaIcon(
        ElaIconType::TriangleExclamation, NovaTerm::Ui::cautionColor(eTheme->getThemeMode()));
    // 只改图标，不触发 itemChanged 的授权写回。
    const QSignalBlocker blocker(_sessions);
    for (int i = 0; i < _sessions->topLevelItemCount(); ++i) {
        auto* item = _sessions->topLevelItem(i);
        item->setIcon(elevationColumn, item->data(elevationColumn, ElevationWarningRole).toBool()
            ? warning : QIcon{});
    }
    _sessions->viewport()->update();
}

void McpSettingsDialog::updateTakeOverState()
{
    if (!_takeOver)
        return;
    _takeOver->setEnabled(_sessions && _sessions->isEnabled() && _sessions->currentItem() != nullptr);
}
