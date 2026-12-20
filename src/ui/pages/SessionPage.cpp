/**
 * @file   SessionPage.cpp
 * @brief  会话选择页面实现：多协议标签页 UI 构建与配置收集。
 *
 * 按 4 个标签页（本地 Shell / SSH / 串口 / Telnet）构建控件，Confirm 时
 * 从控件收集配置并通过信号上报。applyRuntimeConfig() 用于编辑已有会话时回填。
 */
#include "SessionPage.h"
#include "session/RuntimeConfigCodec.h"
#include "ElaComboBox.h"
#include "ElaIcon.h"
#include "ElaPushButton.h"
#include "ElaScrollArea.h"
#include "ElaScrollPageArea.h"
#include "ElaText.h"
#include "ElaTheme.h"
#include "transport/serialport_info.h"
#include "ui/widgets/DialogThemeHelper.h"
#include "ui/widgets/MessagePrompts.h"
#include <QAction>
#include <QFileDialog>
#include <QDir>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QLineEdit>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QSerialPort>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace {

QString serialPortNameFromDisplay(const QString& displayName)
{
    return displayName.section(QLatin1Char(':'), 0, 0).trimmed();
}

// QComboBox 默认 UserRole 保存 Shell 类型，额外角色保存 WSL 发行版名称。
constexpr int WslDistributionRole = Qt::UserRole + 1;

constexpr int CompactFormFieldHeight = 35;
constexpr int CompactFormCheckHeight = 28;

void applyCompactFormHeights(QWidget* page)
{
    for (auto* edit : page->findChildren<ElaLineEdit*>())
        edit->setFixedHeight(CompactFormFieldHeight);
    for (auto* combo : page->findChildren<ElaComboBox*>())
        combo->setFixedHeight(CompactFormFieldHeight);
    for (auto* multiCombo : page->findChildren<ElaMultiSelectComboBox*>())
        multiCombo->setFixedHeight(CompactFormFieldHeight);
    for (auto* spin : page->findChildren<ElaSpinBox*>())
        spin->setFixedHeight(CompactFormFieldHeight);
    for (auto* button : page->findChildren<ElaPushButton*>())
        button->setFixedHeight(CompactFormFieldHeight);
    for (auto* check : page->findChildren<ElaCheckBox*>())
        check->setFixedHeight(CompactFormCheckHeight);
}

void addScrollableSessionTab(VerticalTabWidget* tabs, QWidget* page,
                             const QString& label,
                             ElaIconType::IconName icon = ElaIconType::None)
{
    applyCompactFormHeights(page);
    auto* scroll = new ElaScrollArea(tabs);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->viewport()->setAutoFillBackground(false);
    scroll->setWidget(page);
    page->setAutoFillBackground(false);
    tabs->addTab(scroll, label, icon);
}

void setHostValidator(QLineEdit* lineEdit)
{
    // 允许域名、主机名、IPv4 与 IPv6 字面量，仅禁止空白与控制字符；
    // 方括号形式的 IPv6 由 normalizedHost() 在提交前剥离。
    static const QRegularExpression hostPattern(QStringLiteral(R"(^[^\s]{0,255}$)"));
    lineEdit->setMaxLength(255);
    lineEdit->setValidator(new QRegularExpressionValidator(hostPattern, lineEdit));
}

/** @brief 去除首尾空白及 URL 风格的 IPv6 方括号（libssh 与 QTcpSocket 均不接受 "[::1]"）。 */
QString normalizedHost(const QString& text)
{
    QString host = text.trimmed();
    if (host.size() > 2 && host.startsWith(QLatin1Char('['))
        && host.endsWith(QLatin1Char(']')))
        host = host.mid(1, host.size() - 2);
    return host;
}

// Ela 下拉框的可见边框左右各内缩 6px（为弹出阴影预留），ElaLineEdit / ElaSpinBox
// 只内缩 1px，ElaPushButton 内缩 3px。表单中的输入类控件统一补齐差值，
// 使同一列各行控件的左右边缘对齐。
constexpr int ComboFaceInset = 6;
constexpr int EditFaceInset = 1;
constexpr int ButtonFaceInset = 3;
constexpr int EditAlignMargin = ComboFaceInset - EditFaceInset;
constexpr int ButtonAlignMargin = ComboFaceInset - ButtonFaceInset;

/** @brief 把输入框类控件加入表单第 1 列，左右补齐到下拉框边框位置。 */
void addFormField(QGridLayout* grid, int row, QWidget* field,
                  Qt::Alignment alignment = {})
{
    auto* box = new QHBoxLayout;
    box->setContentsMargins(EditAlignMargin, 0, EditAlignMargin, 0);
    box->setSpacing(0);
    box->addWidget(field, alignment ? 0 : 1, alignment);
    if (alignment)
        box->addStretch(1);
    grid->addLayout(box, row, 1);
}

/**
 * @brief 把“输入框 + 按钮”等组合行加入表单第 1 列。
 * @param endsWithButton 末尾控件为 ElaPushButton 时右侧按按钮边框补齐。
 */
void addFormRow(QGridLayout* grid, int row, QHBoxLayout* rowLayout,
                bool endsWithButton)
{
    rowLayout->setContentsMargins(EditAlignMargin, 0,
                                  endsWithButton ? ButtonAlignMargin : EditAlignMargin, 0);
    grid->addLayout(rowLayout, row, 1);
}

ElaText* addFormLabel(QGridLayout* grid, int row, const QString& text,
                      QWidget* parent)
{
    auto* label = new ElaText(text, parent);
    label->setWordWrap(false);
    label->setTextPixelSize(NovaTerm::Ui::Metrics::Body);
    label->setMinimumWidth(148);
    grid->addWidget(label, row, 0, Qt::AlignVCenter | Qt::AlignLeft);
    return label;
}

QGridLayout* addSectionCard(QVBoxLayout* pageLayout,
                            ElaIconType::IconName icon,
                            const QString& title,
                            QWidget* parent)
{
    auto* card = NovaTerm::Ui::createCardArea(parent);
    auto* cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(14, 10, 14, 10);
    cardLayout->setSpacing(6);
    cardLayout->addLayout(NovaTerm::Ui::createSectionHeader(icon, title, card));

    auto* grid = new QGridLayout;
    grid->setContentsMargins(0, 2, 0, 0);
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(8);
    grid->setColumnStretch(1, 1);
    cardLayout->addLayout(grid);

    pageLayout->addWidget(card);
    return grid;
}

void configurePortSpinBox(ElaSpinBox* spinBox, int defaultPort)
{
    spinBox->setRange(1, 65535);
    spinBox->setValue(defaultPort);
    spinBox->setMinimumWidth(130);
    spinBox->setAlignment(Qt::AlignLeft);
}

void populateTerminalTypes(ElaComboBox* comboBox)
{
    comboBox->setEditable(true);
    comboBox->addItems({QStringLiteral("xterm-256color"),
                        QStringLiteral("xterm"),
                        QStringLiteral("vt100")});
}

} // namespace

SessionPage::SessionPage(QWidget* parent)
    : ElaScrollPage(parent)
{
    setWindowTitle(tr("Session"));
    // 消除 ElaScrollPage 默认 (20, 20, 0, 0) 外边距，使左右双栏与底部操作栏贴合对称。
    setContentsMargins(0, 0, 0, 0);

    // ── 主容器 ────────────────────────────────────────
    _centralWidget = new QWidget(this);

    // 滚动内容只包含协议选择与表单，按钮栏单独固定在页面底部。
    auto* centralLayout = new QVBoxLayout(_centralWidget);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);

    // ── 左侧选项卡 + 右侧堆栈页面 ──────────────────
    _tabWidget = new VerticalTabWidget(_centralWidget);

    centralLayout->addWidget(_tabWidget, 1);

    initShellUi();
    initSshUi();
    initSerialUi();
    initTelnetUi();

    // ── 底部按钮行（左取消右主确认）──────────────────────
    auto* footerContainer = new QWidget(this);
    _footerWidget = footerContainer;
    footerContainer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* btnLayout = new QHBoxLayout(footerContainer);
    btnLayout->setContentsMargins(20, 10, 20, 14);
    btnLayout->setSpacing(10);
    btnLayout->addStretch();

    auto* cancelBtn = new ElaPushButton(tr("Cancel"), footerContainer);
    NovaTerm::Ui::styleSecondaryButton(cancelBtn);
    cancelBtn->setMinimumWidth(92);
    btnLayout->addWidget(cancelBtn);

    auto* confirmBtn = new ElaPushButton(tr("Confirm"), footerContainer);
    confirmBtn->setObjectName(QStringLiteral("sessionConfirmButton"));
    NovaTerm::Ui::stylePrimaryButton(confirmBtn);
    confirmBtn->setMinimumWidth(104);
    confirmBtn->setDefault(true);
    btnLayout->addWidget(confirmBtn);

    // ── 信号连接 ──
    connect(cancelBtn, &QPushButton::clicked,
            this, &SessionPage::dialogRejected);
    connect(confirmBtn, &QPushButton::clicked, this, [this]() {
        if (_tabWidget->currentIndex() == 2) {
            const QStringList selectedPorts = selectedSerialPortNames();
            SerialConfig config;
            config.portName = selectedPorts.value(0);
            config.baudRate = _baudRateCombo->currentText().toInt();
            config.parity = static_cast<QSerialPort::Parity>(
                _parityCombo->currentData().toInt());
            config.dataBits = static_cast<QSerialPort::DataBits>(
                _dataBitsCombo->currentData().toInt());
            config.stopBits = static_cast<QSerialPort::StopBits>(
                _stopBitsCombo->currentData().toInt());
            config.flowControl = static_cast<QSerialPort::FlowControl>(
                _flowControlCombo->currentData().toInt());
            config.label = _serialLabel->text().trimmed();
            config.reconnectSeconds = _serialReconnectTime->value();
            config.lfImpliesCr = _serialLfImpliesCr->isChecked();
            config.interactivePromptPattern = _serialPromptPattern->text();
            config.interactiveLineEnding = _serialCommandLineEnding->currentData().toString();
            config.interactiveRemoteEcho = _serialRemoteEcho->isChecked();

            if (!config.hasValidPromptPattern()) {
                NovaTerm::Ui::warn(this, tr("Serial Session"),
                    tr("Provide a valid MCP prompt regular expression, or leave it empty to disable commands."));
                return;
            }

            if (!config.hasValidPortSettings() || !config.hasValidSessionSettings()) {
                NovaTerm::Ui::warn(this, tr("Serial Session"),
                                   tr("Select a serial port and provide a valid baud rate."));
                return;
            }
            // 一次确认构造多份独立快照，仅端口名不同；其余参数完全共用。
            for (const QString& selectedPort : selectedPorts) {
                config.portName = selectedPort;
                emit serialSessionRequested(config);
            }
            return;
        }

        if (_tabWidget->currentIndex() == 1) {
            // ── SSH 标签页（local shell=0, ssh=1, serial=2, telnet=3）──
            SshConfig config;
            config.host = normalizedHost(_sshIp->text());
            config.port = static_cast<quint16>(_sshPort->value());
            config.username = _sshUserName->text().trimmed();
            config.authMethod = _sshAuthMethod->currentData().toString();
            config.password = _sshPassword->text();
            config.privateKeyPath = _sshPrivateKey->text().trimmed();
            config.keyPassphrase = _sshKeyPassphrase->text();
            config.terminalType = _sshTerminalType->currentText().trimmed();
            config.keepAliveSeconds = _sshKeepAlive->value();
            config.label = _sshLabel->text().trimmed();

            if (!config.isValid()) {
                NovaTerm::Ui::warn(
                    this, tr("SSH Session"),
                    tr("Provide a host, user name and the credentials for the "
                       "selected authentication method."));
                return;
            }
            emit sshSessionRequested(config);
            return;
        }

        if (_tabWidget->currentIndex() == 3) {
            TelnetConfig config;
            config.host = normalizedHost(_telnetIp->text());
            config.port = static_cast<quint16>(_telnetPort->value());
            config.terminalType = _telnetTerminalType->currentText().trimmed();
            config.naws = _telnetNaws->isChecked();
            config.binaryMode = _telnetBinaryMode->isChecked();
            config.keepAliveSeconds = _telnetKeepAlive->value();
            config.label = _telnetLabel->text().trimmed();

            if (!config.isValid()) {
                NovaTerm::Ui::warn(this, tr("Telnet Session"),
                                   tr("Provide a host address and a valid port."));
                return;
            }
            emit telnetSessionRequested(config);
            return;
        }

        const auto type = static_cast<TerminalView::LocalShellType>(
            _shellTypeCombo->currentData().toInt());
        const QString wslDistribution = type == TerminalView::LocalShellType::Wsl
            ? _shellTypeCombo->currentData(WslDistributionRole).toString()
            : QString{};
        emit localSessionRequested(type, wslDistribution,
                                   _shellLabel->text().trimmed(),
                                   _shellWorkingDirectory->text().trimmed());
    });

    addCentralWidget(_centralWidget, true, false, 0);
    layout()->addWidget(footerContainer);
}

void SessionPage::selectTransport(TransportKind kind)
{
    int index = 0;
    switch (kind) {
    case TransportKind::Ssh:
        index = 1;
        break;
    case TransportKind::Serial:
        index = 2;
        break;
    case TransportKind::Telnet:
        index = 3;
        break;
    case TransportKind::LocalShell:
    case TransportKind::Custom:
        break;
    }
    _tabWidget->setCurrentIndex(index);
}

int SessionPage::requiredContentHeight() const
{
    int maxFormHeight = 0;
    if (_tabWidget) {
        for (int index = 0; index < _tabWidget->count(); ++index) {
            auto* scroll = qobject_cast<ElaScrollArea*>(_tabWidget->widget(index));
            QWidget* form = scroll ? scroll->widget() : _tabWidget->widget(index);
            if (!form)
                continue;
            if (form->layout())
                form->layout()->activate();
            int formHeight = form->sizeHint().height();
            // 串口页包含可折叠的 MCP 抽屉，将其展开后的内容高度也一并计入，
            // 确保展开时仍可完整显示全部表单项而无需滚动。
            if (_serialMcpContent && form->isAncestorOf(_serialMcpContent)
                && !_serialMcpContent->isVisibleTo(form)) {
                if (_serialMcpContent->layout())
                    _serialMcpContent->layout()->activate();
                formHeight += _serialMcpContent->sizeHint().height();
            }
            maxFormHeight = std::max(maxFormHeight, formHeight);
        }
    }
    int footerHeight = 60;
    if (_footerWidget) {
        if (_footerWidget->layout())
            _footerWidget->layout()->activate();
        footerHeight = std::max(footerHeight, _footerWidget->sizeHint().height());
    }
    // 加上 VerticalTabWidget 上下留白（20px）与少量安全余量（16px），
    // 使四个协议页均无需出现垂直滚动条。
    constexpr int TabVerticalChrome = 20;
    constexpr int SafetyMargin = 16;
    return maxFormHeight + footerHeight + TabVerticalChrome + SafetyMargin;
}

void SessionPage::applyRuntimeConfig(const RuntimeConfig& runtime,
                                     const QByteArray& secret)
{
    selectTransport(runtime.transportKind);
    const QVariantMap& values = runtime.transport;

    switch (runtime.transportKind) {
    case TransportKind::LocalShell: {
        const auto shellType = static_cast<TerminalView::LocalShellType>(
            values.value(QStringLiteral("shellType")).toInt());
        const QString wslDistribution = values.value(
            QStringLiteral("wslDistribution")).toString();
        int shellIndex = -1;
        for (int index = 0; index < _shellTypeCombo->count(); ++index) {
            const auto itemType = static_cast<TerminalView::LocalShellType>(
                _shellTypeCombo->itemData(index).toInt());
            const bool sameDistribution = itemType != TerminalView::LocalShellType::Wsl
                || _shellTypeCombo->itemData(index, WslDistributionRole).toString()
                    == wslDistribution;
            if (itemType == shellType && sameDistribution) {
                shellIndex = index;
                break;
            }
        }
        if (shellIndex < 0 && shellType == TerminalView::LocalShellType::Wsl
            && !wslDistribution.isEmpty()) {
            // 编辑历史会话时，即使对应发行版当前已被移除，也保留原配置供用户识别。
            _shellTypeCombo->addItem(
                QStringLiteral("WSL (%1)").arg(wslDistribution),
                static_cast<int>(TerminalView::LocalShellType::Wsl));
            shellIndex = _shellTypeCombo->count() - 1;
            _shellTypeCombo->setItemData(shellIndex, wslDistribution,
                                         WslDistributionRole);
        }
        _shellTypeCombo->setCurrentIndex(shellIndex >= 0 ? shellIndex : 0);
        _shellLabel->setText(values.value(QStringLiteral("label")).toString());
        _shellWorkingDirectory->setText(values.value(
            QStringLiteral("workingDirectory"), QDir::homePath()).toString());
        break;
    }
    case TransportKind::Ssh: {
        const SshConfig config = NovaTerm::RuntimeConfigCodec::toSsh(
            runtime, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        _sshIp->setText(config.host);
        _sshPort->setValue(config.port);
        _sshUserName->setText(config.username);
        const int authIndex = _sshAuthMethod->findData(config.authMethod);
        _sshAuthMethod->setCurrentIndex(authIndex >= 0 ? authIndex : 0);
        _sshPassword->clear();
        _sshKeyPassphrase->clear();
        if (_sshAuthMethod->currentData().toString()
            == QStringLiteral("password")) {
            _sshPassword->setText(QString::fromUtf8(secret));
        } else {
            _sshKeyPassphrase->setText(QString::fromUtf8(secret));
        }
        _sshPrivateKey->setText(config.privateKeyPath);
        _sshTerminalType->setCurrentText(config.terminalType);
        _sshKeepAlive->setValue(config.keepAliveSeconds);
        _sshLabel->setText(config.label);
        break;
    }
    case TransportKind::Serial: {
        const SerialConfig config = NovaTerm::RuntimeConfigCodec::toSerial(
            runtime, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        _historicalSerialPort = config.portName;
        refreshSerialPorts(_serialPortInfo->currentPorts(), {config.portName});
        _baudRateCombo->setCurrentText(QString::number(config.baudRate));
        const auto setCurrentData = [](QComboBox* combo, int value) {
            const int index = combo->findData(value);
            if (index >= 0)
                combo->setCurrentIndex(index);
        };
        setCurrentData(_dataBitsCombo, static_cast<int>(config.dataBits));
        setCurrentData(_parityCombo, static_cast<int>(config.parity));
        setCurrentData(_stopBitsCombo, static_cast<int>(config.stopBits));
        setCurrentData(_flowControlCombo, static_cast<int>(config.flowControl));
        _serialReconnectTime->setValue(config.reconnectSeconds);
        _serialLfImpliesCr->setChecked(config.lfImpliesCr);
        _serialPromptPattern->setText(config.interactivePromptPattern);
        const int endingIndex = _serialCommandLineEnding->findData(config.interactiveLineEnding);
        _serialCommandLineEnding->setCurrentIndex(endingIndex >= 0 ? endingIndex : 0);
        _serialRemoteEcho->setChecked(config.interactiveRemoteEcho);
        _serialLabel->setText(config.label);
        break;
    }
    case TransportKind::Telnet: {
        const TelnetConfig config = NovaTerm::RuntimeConfigCodec::toTelnet(runtime);
        _telnetIp->setText(config.host);
        _telnetPort->setValue(config.port);
        _telnetTerminalType->setCurrentText(config.terminalType);
        _telnetNaws->setChecked(config.naws);
        _telnetBinaryMode->setChecked(config.binaryMode);
        _telnetKeepAlive->setValue(config.keepAliveSeconds);
        _telnetLabel->setText(config.label);
        break;
    }
    case TransportKind::Custom:
        break;
    }
}


void SessionPage::initShellUi()
{
    // ── 右侧 Stacked 页面：本地 Shell 配置 ──────────────
    auto* page = new QWidget(_tabWidget);
    auto* pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(14, 10, 16, 10);
    pageLayout->setSpacing(8);

    auto* grid = addSectionCard(pageLayout, ElaIconType::Terminal, tr("Local Shell"), page);
    auto* card = grid->parentWidget();

    // ── Shell 类型选择 ─────────────────────────────────
    addFormLabel(grid, 0, tr("Type"), card);

    _shellTypeCombo = new ElaComboBox(card);
#ifdef Q_OS_WIN
    // Windows：cmd / PowerShell / 已安装的 WSL 发行版。
    _shellTypeCombo->addItem(
        QStringLiteral("cmd"),
        static_cast<int>(TerminalView::LocalShellType::Cmd));
    _shellTypeCombo->addItem(
        QStringLiteral("PowerShell"),
        static_cast<int>(TerminalView::LocalShellType::PowerShell));
    // 仅把 wsl.exe 实际返回的发行版加入列表；功能未启用或尚未安装实例时
    // 不提供一个必然启动失败的通用 WSL 选项。
    const auto wslResult = LocalShellProfiles::discoverWslDistributions();
    for (const QString& distribution : wslResult.distributions) {
        _shellTypeCombo->addItem(
            QStringLiteral("WSL (%1)").arg(distribution),
            static_cast<int>(TerminalView::LocalShellType::Wsl));
        _shellTypeCombo->setItemData(_shellTypeCombo->count() - 1,
                                     distribution, WslDistributionRole);
    }
    if (wslResult.status == LocalShellProfiles::WslDiscoveryStatus::Unavailable) {
        _shellTypeCombo->setToolTip(
            tr("WSL is unavailable on this Windows system."));
    } else if (wslResult.status
               == LocalShellProfiles::WslDiscoveryStatus::NoDistributions) {
        _shellTypeCombo->setToolTip(
            tr("WSL is enabled, but no distribution is installed."));
    }
#else
    const auto defaultShell = LocalShellProfiles::platformDefault();
    _shellTypeCombo->addItem(
        QStringLiteral("%1 (%2)").arg(defaultShell.name,
                                      defaultShell.executable),
        static_cast<int>(TerminalView::LocalShellType::Cmd));
#endif
    _shellTypeCombo->setMinimumWidth(180);
    grid->addWidget(_shellTypeCombo, 0, 1);

    // 启动目录行（支持手动输入与目录浏览）
    addFormLabel(grid, 1, tr("Startup Directory"), card);
    auto* dirRow = new QHBoxLayout;
    dirRow->setContentsMargins(0, 0, 0, 0);
    dirRow->setSpacing(8);
    _shellWorkingDirectory = new ElaLineEdit(card);
    _shellWorkingDirectory->setText(QDir::homePath());
    _shellWorkingDirectory->setPlaceholderText(QDir::homePath());
    _shellWorkingDirectory->setClearButtonEnabled(true);
    auto* browseDirButton = new ElaPushButton(tr("Browse..."), card);
    NovaTerm::Ui::styleSecondaryButton(browseDirButton, CompactFormFieldHeight);
    dirRow->addWidget(_shellWorkingDirectory, 1);
    dirRow->addWidget(browseDirButton);
    addFormRow(grid, 1, dirRow, true);

    connect(browseDirButton, &QPushButton::clicked, this, [this, page]() {
        const QString dir = QFileDialog::getExistingDirectory(
            page, tr("Select Startup Directory"),
            _shellWorkingDirectory->text().trimmed().isEmpty()
                ? QDir::homePath() : _shellWorkingDirectory->text().trimmed());
        if (!dir.isEmpty())
            _shellWorkingDirectory->setText(QDir::toNativeSeparators(dir));
    });

    // 标签行
    addFormLabel(grid, 2, tr("Label"), card);
    _shellLabel = new ElaLineEdit(card);
    _shellLabel->setPlaceholderText(tr("Optional session name"));
    addFormField(grid, 2, _shellLabel);

    pageLayout->addStretch();

    addScrollableSessionTab(_tabWidget, page, tr("Local Shell"), ElaIconType::Terminal);
}

void SessionPage::initSshUi()
{
    // ── 右侧 Stacked 页面：SSH 配置 ──────────────────────
    auto* page = new QWidget(_tabWidget);
    auto* pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(14, 10, 16, 10);
    pageLayout->setSpacing(8);

    // 卡片 1：连接
    auto* connGrid = addSectionCard(pageLayout, ElaIconType::NetworkWired, tr("Connection"), page);
    auto* connCard = connGrid->parentWidget();

    addFormLabel(connGrid, 0, tr("Host"), connCard);
    _sshIp = new ElaLineEdit(connCard);
    _sshIp->setPlaceholderText(tr("Hostname or IP address, e.g. 192.168.0.1"));
    _sshIp->setClearButtonEnabled(true);
    setHostValidator(_sshIp);
    addFormField(connGrid, 0, _sshIp);

    addFormLabel(connGrid, 1, tr("Port"), connCard);
    _sshPort = new ElaSpinBox(connCard);
    configurePortSpinBox(_sshPort, 22);
    addFormField(connGrid, 1, _sshPort, Qt::AlignLeft);

    // 卡片 2：认证
    auto* authGrid = addSectionCard(pageLayout, ElaIconType::Key, tr("Authentication"), page);
    auto* authCard = authGrid->parentWidget();

    addFormLabel(authGrid, 0, tr("Authentication"), authCard);
    _sshAuthMethod = new ElaComboBox(authCard);
    _sshAuthMethod->addItem(tr("Password"), QStringLiteral("password"));
    _sshAuthMethod->addItem(tr("Private Key"), QStringLiteral("publickey"));
    authGrid->addWidget(_sshAuthMethod, 0, 1);

    addFormLabel(authGrid, 1, tr("User Name"), authCard);
    _sshUserName = new ElaLineEdit(authCard);
    _sshUserName->setPlaceholderText(tr("User name"));
    _sshUserName->setClearButtonEnabled(true);
    addFormField(authGrid, 1, _sshUserName);

    auto* passwordLabel = addFormLabel(authGrid, 2, tr("Password"), authCard);
    _sshPassword = new ElaLineEdit(authCard);
    _sshPassword->setPlaceholderText(tr("Password"));
    auto* passwordToggle = _sshPassword->addAction(QIcon(), QLineEdit::TrailingPosition);
    passwordToggle->setCheckable(true);
    const auto updatePasswordVisibility = [this, passwordToggle]() {
        const bool visible = passwordToggle->isChecked();
        _sshPassword->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
        passwordToggle->setText(visible ? tr("Hide password") : tr("Show password"));
        passwordToggle->setIcon(ElaIcon::getInstance()->getElaIcon(
            visible ? ElaIconType::EyeSlash : ElaIconType::Eye, 16,
            ElaThemeColor(eTheme->getThemeMode(), BasicText)));
    };
    connect(passwordToggle, &QAction::toggled, this, updatePasswordVisibility);
    connect(eTheme, &ElaTheme::themeModeChanged, passwordToggle, updatePasswordVisibility);
    updatePasswordVisibility();
    addFormField(authGrid, 2, _sshPassword);

    auto* privateKeyLabel = addFormLabel(authGrid, 3, tr("Private Key"), authCard);
    auto* privateKeyLayout = new QHBoxLayout;
    privateKeyLayout->setContentsMargins(0, 0, 0, 0);
    privateKeyLayout->setSpacing(8);
    _sshPrivateKey = new ElaLineEdit(authCard);
    _sshPrivateKey->setPlaceholderText(tr("Private key file"));
    _sshPrivateKey->setClearButtonEnabled(true);
    auto* browseKeyButton = new ElaPushButton(tr("Browse..."), authCard);
    NovaTerm::Ui::styleSecondaryButton(browseKeyButton, CompactFormFieldHeight);
    privateKeyLayout->addWidget(_sshPrivateKey, 1);
    privateKeyLayout->addWidget(browseKeyButton);
    addFormRow(authGrid, 3, privateKeyLayout, true);

    auto* passphraseLabel = addFormLabel(authGrid, 4, tr("Key Passphrase"), authCard);
    _sshKeyPassphrase = new ElaLineEdit(authCard);
    _sshKeyPassphrase->setPlaceholderText(tr("Optional passphrase"));
    auto* passphraseToggle = _sshKeyPassphrase->addAction(QIcon(), QLineEdit::TrailingPosition);
    passphraseToggle->setCheckable(true);
    const auto updatePassphraseVisibility = [this, passphraseToggle]() {
        const bool visible = passphraseToggle->isChecked();
        _sshKeyPassphrase->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
        passphraseToggle->setText(visible ? tr("Hide passphrase") : tr("Show passphrase"));
        passphraseToggle->setIcon(ElaIcon::getInstance()->getElaIcon(
            visible ? ElaIconType::EyeSlash : ElaIconType::Eye, 16,
            ElaThemeColor(eTheme->getThemeMode(), BasicText)));
    };
    connect(passphraseToggle, &QAction::toggled, this, updatePassphraseVisibility);
    connect(eTheme, &ElaTheme::themeModeChanged, passphraseToggle, updatePassphraseVisibility);
    updatePassphraseVisibility();
    addFormField(authGrid, 4, _sshKeyPassphrase);

    // 卡片 3：终端与会话
    auto* termGrid = addSectionCard(pageLayout, ElaIconType::Sliders, tr("Terminal & Session"), page);
    auto* termCard = termGrid->parentWidget();

    addFormLabel(termGrid, 0, tr("Terminal Type"), termCard);
    _sshTerminalType = new ElaComboBox(termCard);
    populateTerminalTypes(_sshTerminalType);
    termGrid->addWidget(_sshTerminalType, 0, 1);

    addFormLabel(termGrid, 1, tr("Keep Alive"), termCard);
    _sshKeepAlive = new ElaSpinBox(termCard);
    _sshKeepAlive->setRange(0, 3600);
    _sshKeepAlive->setValue(30);
    _sshKeepAlive->setMinimumWidth(130);
    _sshKeepAlive->setSuffix(tr(" s"));
    _sshKeepAlive->setSpecialValueText(tr("Disabled"));
    addFormField(termGrid, 1, _sshKeepAlive, Qt::AlignLeft);

    addFormLabel(termGrid, 2, tr("Label"), termCard);
    _sshLabel = new ElaLineEdit(termCard);
    _sshLabel->setPlaceholderText(tr("Optional session name"));
    addFormField(termGrid, 2, _sshLabel);

    const auto updateAuthenticationFields = [this, browseKeyButton, passwordToggle, passphraseToggle,
                                             passwordLabel, privateKeyLabel, passphraseLabel](int index) {
        // 只显示当前认证方式需要的字段；隐藏行在网格中不占空间也不留间距。
        const bool usePrivateKey = index == 1;
        if (usePrivateKey)
            passwordToggle->setChecked(false);
        else
            passphraseToggle->setChecked(false);
        passwordLabel->setVisible(!usePrivateKey);
        _sshPassword->setVisible(!usePrivateKey);
        privateKeyLabel->setVisible(usePrivateKey);
        _sshPrivateKey->setVisible(usePrivateKey);
        passphraseLabel->setVisible(usePrivateKey);
        _sshKeyPassphrase->setVisible(usePrivateKey);
        browseKeyButton->setVisible(usePrivateKey);
    };
    connect(_sshAuthMethod, qOverload<int>(&QComboBox::currentIndexChanged),
            this, updateAuthenticationFields);
    connect(browseKeyButton, &QPushButton::clicked, this, [this, page]() {
        const QString path = QFileDialog::getOpenFileName(
            page, tr("Select SSH Private Key"), QString(),
            tr("Private keys (*)"));
        if (!path.isEmpty())
            _sshPrivateKey->setText(path);
    });
    updateAuthenticationFields(_sshAuthMethod->currentIndex());

    pageLayout->addStretch();

    addScrollableSessionTab(_tabWidget, page, tr("SSH"), ElaIconType::NetworkWired);
}


QStringList SessionPage::selectedSerialPortNames() const
{
    QStringList selectedPorts;
    for (int index : _portCombo->getCurrentSelectionIndex()) {
        if (index >= 0 && index < _portCombo->count())
            selectedPorts.append(_portCombo->itemData(index).toString());
    }
    return selectedPorts;
}

void SessionPage::refreshSerialPorts(const QStringList& ports, const QStringList& selectedPorts)
{
    const QSignalBlocker blocker(_portCombo);
    _portCombo->clear();
    for (const QString& displayName : ports)
        _portCombo->addItem(displayName, serialPortNameFromDisplay(displayName));

    if (!_historicalSerialPort.isEmpty() && _portCombo->findData(_historicalSerialPort) < 0) {
        _portCombo->addItem(tr("%1 (unavailable)").arg(_historicalSerialPort),
                            _historicalSerialPort);
    }
    _portCombo->setPlaceholderText(ports.isEmpty() ? tr("No serial ports detected")
                                                   : tr("Select one or more serial ports"));

    // 批量更新屏蔽了控件信号，先同步内部选择向量的容量。
    _portCombo->setCurrentSelection(QList<int>{});
    QList<int> selectedIndices;
    for (const QString& portName : selectedPorts) {
        const int index = _portCombo->findData(portName);
        if (index >= 0)
            selectedIndices.append(index);
    }
    _portCombo->setCurrentSelection(selectedIndices);
}

void SessionPage::initSerialUi()
{
    // ── 右侧 Stacked 页面：串口配置 ──────────────────────
    auto* page = new QWidget(_tabWidget);
    auto* pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(14, 10, 16, 10);
    pageLayout->setSpacing(8);

    // 卡片 1：串口设备与帧格式
    auto* portGrid = addSectionCard(pageLayout, ElaIconType::UsbDrive, tr("Serial port & framing"), page);
    auto* portCard = portGrid->parentWidget();

    addFormLabel(portGrid, 0, tr("Port"), portCard);
    _portCombo = new ElaMultiSelectComboBox(portCard);
    _portCombo->setToolTip(tr("Select one or more serial ports"));
    portGrid->addWidget(_portCombo, 0, 1);

    _serialPortInfo = new SerialPortInfo(page);
    connect(_serialPortInfo, &SerialPortInfo::update, this, [this](const QStringList& ports) {
        refreshSerialPorts(ports, selectedSerialPortNames());
    });
    const QStringList ports = _serialPortInfo->currentPorts();
    refreshSerialPorts(ports, {serialPortNameFromDisplay(ports.value(0))});

    addFormLabel(portGrid, 1, tr("Baud Rate"), portCard);
    _baudRateCombo = new ElaComboBox(portCard);
    _baudRateCombo->setEditable(true);
    _baudRateCombo->setInsertPolicy(QComboBox::NoInsert);
    _baudRateCombo->addItems({QStringLiteral("110"), QStringLiteral("300"),
                              QStringLiteral("600"), QStringLiteral("1200"),
                              QStringLiteral("2400"), QStringLiteral("4800"),
                              QStringLiteral("9600"), QStringLiteral("19200"),
                              QStringLiteral("38400"), QStringLiteral("57600"),
                              QStringLiteral("115200"), QStringLiteral("230400"),
                              QStringLiteral("460800"), QStringLiteral("921600")});
    _baudRateCombo->lineEdit()->setValidator(
        new QIntValidator(1, 4000000, _baudRateCombo));
    _baudRateCombo->setCurrentText(QStringLiteral("115200"));
    portGrid->addWidget(_baudRateCombo, 1, 1);

    addFormLabel(portGrid, 2, tr("Parity"), portCard);
    _parityCombo = new ElaComboBox(portCard);
    _parityCombo->addItem(tr("None"), QSerialPort::NoParity);
    _parityCombo->addItem(tr("Even"), QSerialPort::EvenParity);
    _parityCombo->addItem(tr("Odd"), QSerialPort::OddParity);
    _parityCombo->addItem(tr("Mark"), QSerialPort::MarkParity);
    _parityCombo->addItem(tr("Space"), QSerialPort::SpaceParity);
    portGrid->addWidget(_parityCombo, 2, 1);

    addFormLabel(portGrid, 3, tr("Data Bits"), portCard);
    _dataBitsCombo = new ElaComboBox(portCard);
    _dataBitsCombo->addItem(QStringLiteral("5"), QSerialPort::Data5);
    _dataBitsCombo->addItem(QStringLiteral("6"), QSerialPort::Data6);
    _dataBitsCombo->addItem(QStringLiteral("7"), QSerialPort::Data7);
    _dataBitsCombo->addItem(QStringLiteral("8"), QSerialPort::Data8);
    _dataBitsCombo->setCurrentIndex(3);
    portGrid->addWidget(_dataBitsCombo, 3, 1);

    addFormLabel(portGrid, 4, tr("Stop Bits"), portCard);
    _stopBitsCombo = new ElaComboBox(portCard);
    _stopBitsCombo->addItem(QStringLiteral("1"), QSerialPort::OneStop);
    _stopBitsCombo->addItem(QStringLiteral("1.5"), QSerialPort::OneAndHalfStop);
    _stopBitsCombo->addItem(QStringLiteral("2"), QSerialPort::TwoStop);
    portGrid->addWidget(_stopBitsCombo, 4, 1);

    addFormLabel(portGrid, 5, tr("Flow Control"), portCard);
    _flowControlCombo = new ElaComboBox(portCard);
    _flowControlCombo->addItem(tr("None"), QSerialPort::NoFlowControl);
    _flowControlCombo->addItem(tr("Hardware (RTS/CTS)"),
                               QSerialPort::HardwareControl);
    _flowControlCombo->addItem(tr("Software (XON/XOFF)"),
                               QSerialPort::SoftwareControl);
    portGrid->addWidget(_flowControlCombo, 5, 1);

    // 卡片 2：会话与重连
    auto* sessionGrid = addSectionCard(pageLayout, ElaIconType::Sliders, tr("Session & Reconnect"), page);
    auto* sessionCard = sessionGrid->parentWidget();

    addFormLabel(sessionGrid, 0, tr("Reconnect Time"), sessionCard);
    // 与 SSH / Telnet 的“保持连接”一致：整秒数值框，0 显示为“禁用”。
    _serialReconnectTime = new ElaSpinBox(sessionCard);
    _serialReconnectTime->setRange(0, 86400);
    _serialReconnectTime->setValue(0);
    _serialReconnectTime->setMinimumWidth(130);
    _serialReconnectTime->setSuffix(tr(" s"));
    _serialReconnectTime->setSpecialValueText(tr("Disabled"));
    _serialReconnectTime->setToolTip(
        tr("Optional reconnect interval in whole seconds; 0 disables reconnection"));
    addFormField(sessionGrid, 0, _serialReconnectTime, Qt::AlignLeft);

    addFormLabel(sessionGrid, 1, tr("Label"), sessionCard);
    _serialLabel = new ElaLineEdit(sessionCard);
    _serialLabel->setPlaceholderText(tr("Optional session name"));
    addFormField(sessionGrid, 1, _serialLabel);

    _serialLfImpliesCr = new ElaCheckBox(tr("LF automatic carriage return (LF → CRLF)"), sessionCard);
    _serialLfImpliesCr->setChecked(false);
    addFormField(sessionGrid, 2, _serialLfImpliesCr);

    // 卡片 3：MCP 交互命令（使用原装 ElaDrawerArea Fluent 折叠抽屉卡片）
    auto* mcpDrawer = NovaTerm::Ui::createDrawerCard(
        ElaIconType::Robot,
        tr("MCP interactive commands"),
        tr("Optional prompt regex, line ending and echo settings for AI tools"),
        page);
    mcpDrawer->setHeaderHeight(48);
    auto* mcpCard = new QWidget(mcpDrawer);
    _serialMcpContent = mcpCard;
    auto* mcpGrid = new QGridLayout(mcpCard);
    mcpGrid->setContentsMargins(14, 8, 14, 10);
    mcpGrid->setHorizontalSpacing(12);
    mcpGrid->setVerticalSpacing(8);
    mcpGrid->setColumnStretch(1, 1);

    addFormLabel(mcpGrid, 0, tr("MCP command prompt (regex)"), mcpCard);
    _serialPromptPattern = new ElaLineEdit(mcpCard);
    _serialPromptPattern->setObjectName(QStringLiteral("serialMcpPromptPattern"));
    _serialPromptPattern->setMaxLength(256);
    _serialPromptPattern->setPlaceholderText(tr("Leave empty to finish by idle detection"));
    _serialPromptPattern->setToolTip(tr("Optional. Leave empty to finish commands by idle silence without exit status; set a prompt regex such as ^device> $ for verified completion. Commands also require separate MCP permission."));
    addFormField(mcpGrid, 0, _serialPromptPattern);

    addFormLabel(mcpGrid, 1, tr("MCP command line ending"), mcpCard);
    _serialCommandLineEnding = new ElaComboBox(mcpCard);
    _serialCommandLineEnding->setObjectName(QStringLiteral("serialMcpLineEnding"));
    _serialCommandLineEnding->addItem(QStringLiteral("CR"), QStringLiteral("cr"));
    _serialCommandLineEnding->addItem(QStringLiteral("LF"), QStringLiteral("lf"));
    _serialCommandLineEnding->addItem(QStringLiteral("CRLF"), QStringLiteral("crlf"));
    mcpGrid->addWidget(_serialCommandLineEnding, 1, 1);

    _serialRemoteEcho = new ElaCheckBox(tr("Device echoes command input"), mcpCard);
    _serialRemoteEcho->setObjectName(QStringLiteral("serialMcpRemoteEcho"));
    _serialRemoteEcho->setChecked(true);
    addFormField(mcpGrid, 2, _serialRemoteEcho);

    mcpDrawer->addDrawer(mcpCard);
    pageLayout->addWidget(mcpDrawer);

    pageLayout->addStretch();

    addScrollableSessionTab(_tabWidget, page, tr("Serial Port"), ElaIconType::UsbDrive);
}


void SessionPage::initTelnetUi()
{
    // ── 右侧 Stacked 页面：Telnet 配置 ───────────────────
    auto* page = new QWidget(_tabWidget);
    auto* pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(14, 10, 16, 10);
    pageLayout->setSpacing(8);

    pageLayout->addWidget(NovaTerm::Ui::createWarningBannerCard(
        ElaIconType::TriangleExclamation,
        tr("Warning: Telnet sends all data without encryption."), page));

    // 卡片 1：连接
    auto* connGrid = addSectionCard(pageLayout, ElaIconType::Globe, tr("Connection"), page);
    auto* connCard = connGrid->parentWidget();

    addFormLabel(connGrid, 0, tr("Host"), connCard);
    _telnetIp = new ElaLineEdit(connCard);
    _telnetIp->setPlaceholderText(tr("Hostname or IP address, e.g. 192.168.0.1"));
    _telnetIp->setClearButtonEnabled(true);
    setHostValidator(_telnetIp);
    addFormField(connGrid, 0, _telnetIp);

    addFormLabel(connGrid, 1, tr("Port"), connCard);
    _telnetPort = new ElaSpinBox(connCard);
    configurePortSpinBox(_telnetPort, 23);
    addFormField(connGrid, 1, _telnetPort, Qt::AlignLeft);

    // 卡片 2：协议与会话
    auto* protoGrid = addSectionCard(pageLayout, ElaIconType::Sliders, tr("Protocol & Session"), page);
    auto* protoCard = protoGrid->parentWidget();

    addFormLabel(protoGrid, 0, tr("Terminal Type"), protoCard);
    _telnetTerminalType = new ElaComboBox(protoCard);
    populateTerminalTypes(_telnetTerminalType);
    protoGrid->addWidget(_telnetTerminalType, 0, 1);

    addFormLabel(protoGrid, 1, tr("Negotiation"), protoCard);
    auto* negotiationLayout = new QHBoxLayout;
    negotiationLayout->setContentsMargins(EditAlignMargin, 0, 0, 0);
    negotiationLayout->setSpacing(16);
    _telnetNaws = new ElaCheckBox(tr("Window size (NAWS)"), protoCard);
    _telnetNaws->setChecked(true);
    _telnetBinaryMode = new ElaCheckBox(tr("Binary mode"), protoCard);
    negotiationLayout->addWidget(_telnetNaws);
    negotiationLayout->addWidget(_telnetBinaryMode);
    negotiationLayout->addStretch();
    protoGrid->addLayout(negotiationLayout, 1, 1);

    addFormLabel(protoGrid, 2, tr("Keep Alive"), protoCard);
    _telnetKeepAlive = new ElaSpinBox(protoCard);
    _telnetKeepAlive->setRange(0, 3600);
    _telnetKeepAlive->setValue(0);
    _telnetKeepAlive->setMinimumWidth(130);
    _telnetKeepAlive->setSuffix(tr(" s"));
    _telnetKeepAlive->setSpecialValueText(tr("Disabled"));
    addFormField(protoGrid, 2, _telnetKeepAlive, Qt::AlignLeft);

    addFormLabel(protoGrid, 3, tr("Label"), protoCard);
    _telnetLabel = new ElaLineEdit(protoCard);
    _telnetLabel->setPlaceholderText(tr("Optional session name"));
    addFormField(protoGrid, 3, _telnetLabel);

    pageLayout->addStretch();

    addScrollableSessionTab(_tabWidget, page, tr("Telnet"), ElaIconType::Globe);
}
