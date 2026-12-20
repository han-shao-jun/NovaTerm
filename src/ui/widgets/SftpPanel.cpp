/**
 * @file SftpPanel.cpp
 * @brief SFTP 文件浏览与传输面板。
 */
#include "SftpPanel.h"

#include "ElaCheckBox.h"
#include "ElaDialog.h"
#include "ElaIcon.h"
#include "ElaIconButton.h"
#include "ElaLineEdit.h"
#include "ElaMenu.h"
#include "ElaProgressBar.h"
#include "ElaPushButton.h"
#include "ElaText.h"
#include "ElaTheme.h"
#include "ElaTreeWidget.h"
#include "service/LanguageManager.h"
#include "session/SftpSession.h"
#include "transport/SshTransport.h"
#include "ui/widgets/DialogThemeHelper.h"
#include "ui/widgets/MessagePrompts.h"

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QCollator>
#include <QDateTime>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
#include <QMimeData>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QSet>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStyleOptionMenuItem>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace {

enum ItemDataRole {
    RemotePathRole = Qt::UserRole,
    DirectoryRole,
    SymbolicLinkRole,
    HardLinkRole,
    PermissionsRole,
    /** 原始字节数。Size 列存的是 QLocale 格式化后的文本，进度条要用原始值。 */
    SizeRole
};

/** 在 Ela 菜单原有绘制之上，仅将危险操作重绘为主题危险色。 */
class SftpContextMenu final : public ElaMenu
{
public:
    explicit SftpContextMenu(QWidget* parent = nullptr)
        : ElaMenu(parent)
    {
    }

    void setDangerAction(QAction* action) noexcept
    {
        _dangerAction = action;
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        ElaMenu::paintEvent(event);
        if (!_dangerAction || !_dangerAction->isVisible())
            return;

        QStyleOptionMenuItem option;
        initStyleOption(&option, _dangerAction);
        option.rect = actionGeometry(_dangerAction);
        const QColor dangerColor = ElaThemeColor(
            eTheme->getThemeMode(), StatusDanger);
        option.palette.setColor(QPalette::Text, dangerColor);
        option.palette.setColor(QPalette::ButtonText, dangerColor);
        option.palette.setColor(QPalette::HighlightedText, dangerColor);

        QPainter painter(this);
        style()->drawControl(QStyle::CE_MenuItem, &option, &painter, this);
    }

private:
    QAction* _dangerAction{nullptr};
};

/** 文件权限编辑对话框：复选框与八进制权限值保持双向同步。 */
class SftpPermissionsDialog final : public ElaDialog
{
public:
    SftpPermissionsDialog(const QString& fileName, quint32 permissions,
                          QWidget* parent = nullptr)
        : ElaDialog(parent)
        , _permissions(permissions & 07777u)
    {
        // 标题栏直接说明操作，正文不再重复一个大标题。
        setWindowTitle(SftpPanel::tr("Modify file permissions"));
        setWindowModality(Qt::ApplicationModal);
        setIsStayTop(false);
        setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
        setAppBarHeight(NovaTerm::Ui::Metrics::DialogBarHeight);
        setMinimumWidth(520);
        resize(540, 410);

        auto* rootLayout = new QVBoxLayout(this);
        rootLayout->setContentsMargins(24, 14, 24, 20);
        rootLayout->setSpacing(12);

        auto* fileNameLabel = new ElaText(fileName, this);
        fileNameLabel->setTextStyle(ElaTextType::BodyStrong);
        fileNameLabel->setTextPixelSize(14);
        fileNameLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        rootLayout->addWidget(fileNameLabel);

        auto* permCard = NovaTerm::Ui::createCardArea(this);
        auto* permissionsLayout = new QGridLayout(permCard);
        permissionsLayout->setContentsMargins(NovaTerm::Ui::Metrics::CardInsets);
        permissionsLayout->setHorizontalSpacing(24);
        permissionsLayout->setVerticalSpacing(6);
        addPermissionGroup(permissionsLayout, 0,
                           SftpPanel::tr("Owner"), 0, permCard);
        addPermissionGroup(permissionsLayout, 2,
                           SftpPanel::tr("Group"), 3, permCard);
        addPermissionGroup(permissionsLayout, 4,
                           SftpPanel::tr("Others"), 6, permCard);
        rootLayout->addWidget(permCard);

        auto* octalCard = NovaTerm::Ui::createCardArea(this);
        auto* octalLayout = new QHBoxLayout(octalCard);
        octalLayout->setContentsMargins(16, 10, 16, 10);
        octalLayout->setSpacing(16);
        auto* octalLabel = new ElaText(
            SftpPanel::tr("Octal (&O)"), octalCard);
        octalLabel->setTextStyle(ElaTextType::BodyStrong);
        octalLabel->setWordWrap(false);
        _octalEdit = new ElaLineEdit(octalCard);
        _octalEdit->setMaxLength(4);
        _octalEdit->setAlignment(Qt::AlignLeft);
        _octalEdit->setValidator(new QRegularExpressionValidator(
            QRegularExpression(QStringLiteral("[0-7]{1,4}")),
            _octalEdit));
        octalLabel->setBuddy(_octalEdit);
        octalLayout->addWidget(octalLabel);
        octalLayout->addWidget(_octalEdit, 1);
        rootLayout->addWidget(octalCard);
        rootLayout->addStretch();

        auto* buttonLayout = new QHBoxLayout;
        buttonLayout->setSpacing(10);
        buttonLayout->addStretch();
        auto* cancelButton = new ElaPushButton(
            SftpPanel::tr("Cancel"), this);
        NovaTerm::Ui::styleSecondaryButton(cancelButton);
        cancelButton->setMinimumWidth(92);
        _confirmButton = new ElaPushButton(
            SftpPanel::tr("Confirm"), this);
        NovaTerm::Ui::stylePrimaryButton(_confirmButton);
        _confirmButton->setMinimumWidth(96);
        _confirmButton->setDefault(true);
        buttonLayout->addWidget(cancelButton);
        buttonLayout->addWidget(_confirmButton);
        rootLayout->addLayout(buttonLayout);

        connect(cancelButton, &QPushButton::clicked,
                this, &QDialog::reject);
        connect(_confirmButton, &QPushButton::clicked,
                this, &QDialog::accept);
        connect(_octalEdit, &QLineEdit::textEdited,
                this, [this](const QString& text) {
            bool valid = false;
            const uint value = text.toUInt(&valid, 8);
            _confirmButton->setEnabled(valid && value <= 07777u);
            if (!valid || value > 07777u)
                return;
            _permissions = value;
            updateChecksFromPermissions();
        });

        updateChecksFromPermissions();
        updateOctalFromChecks();
        _octalEdit->setFocus();
        _octalEdit->selectAll();
    }

    [[nodiscard]] quint32 permissions() const noexcept
    {
        return _permissions;
    }

private:
    void addPermissionGroup(QGridLayout* layout, int row,
                            const QString& groupName, int firstCheckBox,
                            QWidget* container)
    {
        auto* groupLabel = new ElaText(groupName, container);
        groupLabel->setTextStyle(ElaTextType::BodyStrong);
        // 除第一组外，组标题上方留出间距，使所有者 / 组 / 其他三组在视觉上分开。
        if (row > 0)
            groupLabel->setContentsMargins(0, 10, 0, 0);
        layout->addWidget(groupLabel, row, 0, 1, 3);

        const std::array<QString, 3> labels{
            SftpPanel::tr("Read"),
            SftpPanel::tr("Write"),
            SftpPanel::tr("Execute")};
        for (int column = 0; column < 3; ++column) {
            auto* checkBox = new ElaCheckBox(labels[column], container);
            _checkBoxes[static_cast<size_t>(firstCheckBox + column)] =
                checkBox;
            layout->addWidget(checkBox, row + 1, column);
            connect(checkBox, &QCheckBox::toggled,
                    this, [this](bool) { updateOctalFromChecks(); });
        }
    }

    void updateChecksFromPermissions()
    {
        static constexpr std::array<quint32, 9> permissionBits{{
            0400u, 0200u, 0100u,
            0040u, 0020u, 0010u,
            0004u, 0002u, 0001u}};
        for (size_t index = 0; index < _checkBoxes.size(); ++index) {
            const QSignalBlocker blocker(_checkBoxes[index]);
            _checkBoxes[index]->setChecked(
                (_permissions & permissionBits[index]) != 0);
        }
    }

    void updateOctalFromChecks()
    {
        static constexpr std::array<quint32, 9> permissionBits{{
            0400u, 0200u, 0100u,
            0040u, 0020u, 0010u,
            0004u, 0002u, 0001u}};
        quint32 basicPermissions = 0;
        for (size_t index = 0; index < _checkBoxes.size(); ++index) {
            if (_checkBoxes[index] && _checkBoxes[index]->isChecked())
                basicPermissions |= permissionBits[index];
        }
        // 九个复选框仅修改 rwx 位，保留八进制栏中设置的特殊权限位。
        _permissions = (_permissions & 07000u) | basicPermissions;
        if (_octalEdit) {
            const QSignalBlocker blocker(_octalEdit);
            _octalEdit->setText(QStringLiteral("%1").arg(
                _permissions, 4, 8, QLatin1Char('0')));
        }
        if (_confirmButton)
            _confirmButton->setEnabled(true);
    }

    std::array<ElaCheckBox*, 9> _checkBoxes{};
    ElaLineEdit* _octalEdit{nullptr};
    ElaPushButton* _confirmButton{nullptr};
    quint32 _permissions{0};
};

QString parentRemotePath(const QString& path)
{
    const QString cleaned = QDir::cleanPath(path);
    if (cleaned == QStringLiteral("/") || cleaned == QStringLiteral("."))
        return cleaned;
    const qsizetype slash = cleaned.lastIndexOf(QLatin1Char('/'));
    return slash <= 0 ? QStringLiteral("/") : cleaned.left(slash);
}

bool isValidRemoteName(const QString& name)
{
    return !name.isEmpty() && name != QStringLiteral(".")
        && name != QStringLiteral("..")
        && !name.contains(QLatin1Char('/'));
}

/**
 * @brief 使用 Ela 控件请求远端条目名称。
 * @param parent 父窗口。
 * @param title 对话框标题。
 * @param prompt 输入框说明。
 * @param initialValue 初始名称。
 * @return 用户确认后的名称；取消时返回空值。
 */
std::optional<QString> requestRemoteName(QWidget* parent,
                                         const QString& title,
                                         const QString& prompt,
                                         const QString& initialValue = {})
{
    ElaDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setWindowModality(Qt::ApplicationModal);
    dialog.setIsStayTop(false);
    dialog.setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
    dialog.setAppBarHeight(NovaTerm::Ui::Metrics::DialogBarHeight);
    dialog.setMinimumWidth(420);
    dialog.resize(440, 196);

    auto* rootLayout = new QVBoxLayout(&dialog);
    // ElaAppBar 已预留标题栏高度，避免再次叠加 44px 顶部空白。
    rootLayout->setContentsMargins(24, 14, 24, 18);
    rootLayout->setSpacing(10);

    auto* promptText = new ElaText(prompt, &dialog);
    promptText->setTextStyle(ElaTextType::BodyStrong);
    rootLayout->addWidget(promptText);

    auto* nameEdit = new ElaLineEdit(&dialog);
    nameEdit->setText(initialValue);
    nameEdit->setMinimumHeight(34);
    promptText->setBuddy(nameEdit);
    rootLayout->addWidget(nameEdit);
    rootLayout->addStretch();

    auto* buttonLayout = new QHBoxLayout;
    buttonLayout->setSpacing(10);
    buttonLayout->addStretch();
    auto* cancelButton = new ElaPushButton(SftpPanel::tr("Cancel"), &dialog);
    auto* confirmButton = new ElaPushButton(SftpPanel::tr("Confirm"), &dialog);
    NovaTerm::Ui::styleSecondaryButton(cancelButton);
    cancelButton->setMinimumWidth(88);
    NovaTerm::Ui::stylePrimaryButton(confirmButton);
    confirmButton->setMinimumWidth(92);
    confirmButton->setDefault(true);
    buttonLayout->addWidget(cancelButton);
    buttonLayout->addWidget(confirmButton);
    rootLayout->addLayout(buttonLayout);

    QObject::connect(cancelButton, &QPushButton::clicked,
                     &dialog, &QDialog::reject);
    QObject::connect(confirmButton, &QPushButton::clicked,
                     &dialog, &QDialog::accept);
    QObject::connect(nameEdit, &QLineEdit::returnPressed,
                     &dialog, &QDialog::accept);

    nameEdit->setFocus();
    nameEdit->selectAll();
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    return nameEdit->text().trimmed();
}

QString compactUploadError(const QString& message)
{
    // 单行区域优先完整显示常见短错误，异常长的服务端文本再截断。
    constexpr qsizetype MaxCharacters = 100;
    const QString compact = message.simplified();
    return compact.size() <= MaxCharacters
        ? compact
        : compact.left(MaxCharacters - 1) + QChar(0x2026);
}

QStringList localEntriesFromMimeData(const QMimeData* mimeData)
{
    QStringList entries;
    if (!mimeData || !mimeData->hasUrls())
        return entries;
    for (const QUrl& url : mimeData->urls()) {
        if (!url.isLocalFile())
            continue;
        const QString path = QDir::cleanPath(url.toLocalFile());
        const QFileInfo info(path);
        if (info.exists() && !info.isSymLink()
            && (info.isFile() || info.isDir())) {
            entries.push_back(path);
        }
    }
    return entries;
}

} // namespace

SftpPanel::SftpPanel(QWidget* parent)
    : QWidget(parent)
    , _sftpSession(new SftpSession(this))
{
    buildUi();
    connectToolbarActions();
    connectSftpSessionSignals();

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });
    connect(eTheme, &ElaTheme::themeModeChanged, this,
            [this](ElaThemeType::ThemeMode) { updateFileTreeIcons(); });
    retranslateUi();
    refreshAvailability();
}

void SftpPanel::buildUi()
{
    setMinimumSize(220, 180);
    setAcceptDrops(true);

    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(10, 10, 10, 10);
    rootLayout->setSpacing(8);

    // 用 ElaText 而非 QLabel：ElaText 自带 themeModeChanged 自愈机制，避免浅/深色切换残留旧字色。
    _availabilityLabel = new ElaText(this);
    _availabilityLabel->setTextStyle(ElaTextType::Body);
    _availabilityLabel->setWordWrap(true);
    _availabilityLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    rootLayout->addWidget(_availabilityLabel);

    _deleteStatusLabel = new ElaText(this);
    _deleteStatusLabel->setTextStyle(ElaTextType::Body);
    _deleteStatusLabel->setWordWrap(true);
    _deleteStatusIcon = NovaTerm::Ui::addStatusRow(rootLayout, _deleteStatusLabel);
    _deleteStatusIcon->hide();
    _deleteStatusLabel->hide();

    // 进度条延迟显示：快速上传在 400ms 内完成时始终保持隐藏，避免界面闪烁。
    _transferProgressBar = new ElaProgressBar(this);
    _transferProgressBar->setRange(0, TransferProgressScale);
    _transferProgressBar->setValue(0);
    _transferProgressBar->setTextVisible(true);
    _transferProgressBar->hide();
    rootLayout->addWidget(_transferProgressBar);

    _transferProgressDelay = new QTimer(this);
    _transferProgressDelay->setSingleShot(true);
    _transferProgressDelay->setInterval(TransferProgressDelayMs);
    connect(_transferProgressDelay, &QTimer::timeout, this, [this]() {
        if (isTransferActive())
            _transferProgressBar->show();
    });

    // 高频操作保留在紧凑工具栏，低频文件管理操作放到右键菜单。
    auto* toolbarLayout = new QHBoxLayout;
    toolbarLayout->setContentsMargins(0, 0, 0, 0);
    // 最小宽度 220 = 两侧留白 20 + 七个按钮 182 + 六个间距 18。
    toolbarLayout->setSpacing(3);

    _parentDirectoryButton = new ElaIconButton(
        ElaIconType::ArrowUp, 13, 26, 30, this);
    _refreshButton = new ElaIconButton(
        ElaIconType::ArrowRotateRight, 13, 26, 30, this);
    // 三个路径操作采用不同语义的 Ela 图标，避免相似旋转箭头难以区分方向。
    _pastePathButton = new ElaIconButton(
        ElaIconType::SquareArrowRight, 13, 26, 30, this);
    _synchronizePathButton = new ElaIconButton(
        ElaIconType::LocationDot, 13, 26, 30, this);
    _synchronizeFromTerminalPathButton = new ElaIconButton(
        ElaIconType::MapLocationDot, 13, 26, 30, this);
    _uploadButton = new ElaIconButton(
        ElaIconType::Upload, 13, 26, 30, this);
    _downloadButton = new ElaIconButton(
        ElaIconType::Download, 13, 26, 30, this);
    toolbarLayout->addWidget(_parentDirectoryButton);
    toolbarLayout->addWidget(_refreshButton);
    toolbarLayout->addWidget(_pastePathButton);
    toolbarLayout->addWidget(_synchronizePathButton);
    toolbarLayout->addWidget(_synchronizeFromTerminalPathButton);
    toolbarLayout->addStretch();
    toolbarLayout->addWidget(_uploadButton);
    toolbarLayout->addWidget(_downloadButton);
    rootLayout->addLayout(toolbarLayout);

    // SSH 激活时路径框可直接输入绝对路径；非 SSH 状态仍保持原有禁用外观。
    _pathEdit = new ElaLineEdit(this);
    _pathEdit->setText(QStringLiteral("/"));
    rootLayout->addWidget(_pathEdit);

    _fileTree = new ElaTreeWidget(this);
    _fileTree->setColumnCount(2);
    _fileTree->setRootIsDecorated(false);
    _fileTree->setUniformRowHeights(true);
    _fileTree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    _fileTree->setItemHeight(24);
    _fileTree->setItemLeftPadding(1);
    _fileTree->setIconSize(QSize(18, 18));
    _fileTree->setContextMenuPolicy(Qt::CustomContextMenu);
    _fileTree->header()->setStretchLastSection(false);
    _fileTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    _fileTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    _fileTree->header()->setSectionsClickable(true);
    _fileTree->header()->setSortIndicatorShown(true);
    _fileTree->header()->setSortIndicator(0, _nameSortOrder);
    // Delete 键删除多选：焦点始终在树上，事件过滤是唯一可靠的接入点。
    _fileTree->installEventFilter(this);
    rootLayout->addWidget(_fileTree, 1);

    // 空状态提示挂在树的视口上并居中；ElaText 独立跟随主题，不受树禁用态影响。
    _fileTreeHint = new ElaText(_fileTree->viewport());
    _fileTreeHint->setTextStyle(ElaTextType::Body);
    _fileTreeHint->setAlignment(Qt::AlignCenter);
    _fileTreeHint->setAttribute(Qt::WA_TransparentForMouseEvents);
    _fileTreeHint->hide();
    auto* hintLayout = new QVBoxLayout(_fileTree->viewport());
    hintLayout->setContentsMargins(12, 12, 12, 12);
    hintLayout->addWidget(_fileTreeHint, 0, Qt::AlignCenter);
}

void SftpPanel::connectToolbarActions()
{
    connect(_parentDirectoryButton, &QAbstractButton::clicked, this, [this]() {
        requestDirectory(parentRemotePath(_currentPath));
    });
    connect(_refreshButton, &QAbstractButton::clicked,
            this, &SftpPanel::handleRefreshClicked);
    connect(_pastePathButton, &QAbstractButton::clicked, this, [this]() {
        emit pastePathToTerminalRequested(_currentPath);
    });
    connect(_synchronizePathButton, &QAbstractButton::clicked,
            this, [this]() {
        emit synchronizeTerminalPathRequested(_currentPath);
    });
    connect(_synchronizeFromTerminalPathButton, &QAbstractButton::clicked,
            this, [this]() {
        setBusy(true, tr("Reading terminal directory…"));
        emit synchronizeSftpPathFromTerminalRequested();
    });
    connect(_uploadButton, &QAbstractButton::clicked,
            this, &SftpPanel::uploadFile);
    connect(_downloadButton, &QAbstractButton::clicked,
            this, &SftpPanel::downloadSelectedEntries);
    connect(_pathEdit, &QLineEdit::returnPressed, this, [this]() {
        const QString path = _pathEdit->text().trimmed();
        if (!path.isEmpty())
            requestDirectory(path);
    });
    connect(_fileTree, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem* item, int) {
        if (!item || _busy)
            return;
        if (item->data(0, DirectoryRole).toBool())
            requestDirectory(item->data(0, RemotePathRole).toString());
        else
            // 显式传双击命中的那条，不依赖"按下已把选区收敛为一条"这一隐式行为。
            downloadEntry(item);
    });
    connect(_fileTree, &QTreeWidget::itemSelectionChanged,
            this, &SftpPanel::updateSelectionActions);
    connect(_fileTree, &QWidget::customContextMenuRequested,
            this, &SftpPanel::showFileContextMenu);
    connect(_fileTree->header(), &QHeaderView::sectionClicked,
            this, [this](int logicalIndex) {
        if (logicalIndex != 0 && logicalIndex != 1)
            return;
        const Qt::SortOrder nextOrder = (_sortColumn == logicalIndex)
            ? (_nameSortOrder == Qt::AscendingOrder ? Qt::DescendingOrder : Qt::AscendingOrder)
            : Qt::AscendingOrder;
        _sortColumn = logicalIndex;
        sortFileTree(nextOrder);
    });
}

void SftpPanel::connectSftpSessionSignals()
{
    // 后端信号已经通过 QueuedConnection 回到 GUI 线程，可直接更新控件。
    connect(_sftpSession, &SftpSession::connected,
            this, &SftpPanel::handleSessionConnected);
    connect(_sftpSession, &SftpSession::authorizedFileFinished, this,
        [this](const SftpFileUploadResult& result) {
            if (_authorizedUploadId != result.requestId)
                return;
            _authorizedUploadId = 0;
            stopTransferProgress();
            refreshAvailability();
        });
    connect(_sftpSession, &SftpSession::directoryListed,
            this, &SftpPanel::handleDirectoryListed);
    connect(_sftpSession, &SftpSession::directoryRemovalProgress, this,
            [this](const QString& path, quint64 done, quint64 total, bool removing) {
        if (!_deleteBatchActive || _activeDeleteName.isEmpty())
            return;
        Q_UNUSED(path);
        _deleteStatusLabel->setText(removing
            ? tr("Deleting %1: %2 / %3 entries").arg(_activeDeleteName).arg(done).arg(total)
            : tr("Scanning %1: %2 entries").arg(_activeDeleteName).arg(done));
    });
    connect(_sftpSession, &SftpSession::transferProgress, this,
            [this](const QString&, quint64 transferred, quint64 total) {
        handleTransferProgress(transferred, total);
    });
    connect(_sftpSession, &SftpSession::operationFinished, this,
            [this](const QString& operation, const QString&) {
        handleOperationFinished(operation);
    });
    connect(_sftpSession, &SftpSession::errorOccurred,
            this, &SftpPanel::handleSessionError);
    connect(_sftpSession, &SftpSession::disconnected,
            this, &SftpPanel::handleSessionDisconnected);
}

void SftpPanel::handleRefreshClicked()
{
    if (!_backendConnected) {
        if (!_sshTransport || !_sshTransport->isConnected()
            || _sshTransport->connectionGeneration() != _connectionGeneration
            || _sshTransport->serverHostKeyFingerprint() != _hostKeyFingerprint
            || _hostKeyFingerprint.isEmpty()) {
            return;
        }
        if (!_sftpSession->canStartConnection()) {
            _availabilityLabel->setText(
                tr("The previous SFTP session is still shutting down; please try again shortly."));
            return;
        }
        _restorePathOnConnect = true;
        _hasError = false;
        _availabilityLabel->setText(tr("Connecting to SFTP…"));
        _sftpSession->connectToHost(
            _sshTransport->sessionConfig(),
            _hostKeyFingerprint,
            _sshTransport->knownHostsPath());
        return;
    }
    requestDirectory(_currentPath);
}

void SftpPanel::handleSessionConnected(const QString& homePath)
{
    _backendConnected = true;
    _directoryCurrent = false;
    _hasError = false;
    const QString path = _restorePathOnConnect ? _currentPath : homePath;
    _restorePathOnConnect = false;
    requestDirectory(path);
}

void SftpPanel::handleDirectoryListed(const QString& path,
                                      const QVector<SftpFileInfo>& entries)
{
    ++_viewRevision;
    _fileTree->clear();
    for (const auto& entry : entries) {
        if (!isSafeSftpEntryName(entry.name)) {
            _directoryCurrent = false;
            _hasError = true;
            setFileTreeHint(tr("Directory listing contains an unsafe file name."));
            setBusy(false, tr("Error: unsafe remote file name."));
            return;
        }
    }
    _directoryCurrent = true;
    setFileTreeHint(entries.isEmpty() ? tr("This folder is empty") : QString{});
    for (const SftpFileInfo& entry : entries) {
        const QString size = entry.directory
            ? QStringLiteral("—")
            : QLocale().formattedDataSize(static_cast<qint64>(entry.size));
        auto* item = new QTreeWidgetItem(_fileTree, {entry.name, size});
        item->setData(0, RemotePathRole, entry.path);
        item->setData(0, DirectoryRole, entry.directory);
        item->setData(0, SymbolicLinkRole, entry.symbolicLink);
        item->setData(0, HardLinkRole, entry.hardLink);
        item->setData(0, PermissionsRole, entry.permissions);
        item->setData(0, SizeRole, entry.size);
        QStringList details;
        if (entry.symbolicLink) {
            details.push_back(tr("Symbolic link"));
            if (entry.brokenSymbolicLink) {
                details.push_back(entry.linkTarget.isEmpty()
                    ? tr("Link target unavailable")
                    : tr("Link target unavailable: %1").arg(entry.linkTarget));
            } else if (entry.linkTargetDirectory) {
                details.push_back(tr("Target folder: %1").arg(entry.linkTarget));
            } else {
                details.push_back(tr("Target file: %1").arg(entry.linkTarget));
            }
        } else if (entry.hardLink) {
            details.push_back(tr("Hard link"));
        }
        if (entry.modifiedSeconds > 0) {
            details.push_back(tr("Modified: %1").arg(
                QLocale().toString(QDateTime::fromSecsSinceEpoch(
                    entry.modifiedSeconds), QLocale::ShortFormat)));
        }
        item->setToolTip(0, details.join(QLatin1Char('\n')));
    }
    sortFileTree(_nameSortOrder);
    updateFileTreeIcons();
    _currentPath = path;
    _pathEdit->setText(path);
    // 上传批次与删除批次都把摘要存到 _statusAfterNextDirectoryList，等这次
    // 列表到达时再显示，否则会被下面的 "N items" 覆盖掉。
    const bool pendingStatus = !_statusAfterNextDirectoryList.isEmpty();
    const QString status = !pendingStatus
        ? tr("%1 items").arg(entries.size())
        : _statusAfterNextDirectoryList;
    _statusAfterNextDirectoryList.clear();
    // 批次摘要里已经写明成败；目录列表本身到达不代表出错。两种批次的
    // 失败计数都要看，只看上传的会在删除失败后误清 _hasError。
    const bool batchFailed = _uploadFailed > 0 || _deleteFailed > 0;
    if (!pendingStatus || !batchFailed)
        _hasError = false;
    setBusy(false, status);
    if (pendingStatus) {
        _uploadTotal = 0;
        _uploadCompleted = 0;
        _uploadFailed = 0;
        _uploadSkipped = 0;
        _deleteTotal = 0;
        _deleteCompleted = 0;
        _deleteFailed = 0;
        // 下载批次不在这里复位：下载不刷新远端目录，摘要在
        // finishDownloadBatch 里就地显示，计数由它自己清。
        _lastUploadLog.clear();
        _lastUploadError.clear();
        _lastUploadErrorDetail.clear();
    }
}

void SftpPanel::handleTransferProgress(quint64 transferred, quint64 total)
{
    const int percent = total > 0
        ? static_cast<int>((transferred * 100) / total) : 0;
    if (_uploadBatchActive) {
        updateTransferProgress(transferred, total);
        return;
    }
    // 下载批次期间的传输必然是下载（上传/下载由 _busy 互斥），无需再按
    // 远端路径区分。逐条串行下发，所以当前条目的序号即已完成+失败+1。
    if (_downloadBatchActive && !_activeDownloadName.isEmpty()) {
        updateTransferProgress(transferred, total);
        const QString progress = total > 0
            ? tr("Downloading: %1 (%2/%3) — %4%")
                .arg(_activeDownloadName)
                .arg(_downloadCompleted + _downloadFailed + 1)
                .arg(_downloadTotal).arg(percent)
            : tr("Downloading: %1 (%2/%3) — %4")
                .arg(_activeDownloadName)
                .arg(_downloadCompleted + _downloadFailed + 1)
                .arg(_downloadTotal)
                .arg(QLocale().formattedDataSize(
                    static_cast<qint64>(transferred)));
        _availabilityLabel->setText(progress);
        return;
    }
    _availabilityLabel->setText(total > 0
        ? tr("Transferring… %1%").arg(percent)
        : tr("Transferring… %1").arg(
            QLocale().formattedDataSize(
                static_cast<qint64>(transferred))));
}

void SftpPanel::handleOperationFinished(const QString& operation)
{
    if (operation == QStringLiteral("upload") && _uploadBatchActive) {
        stopTransferProgress();
        _lastUploadLog = tr("Uploaded: %1")
            .arg(QFileInfo(_activeUploadLocalPath).fileName());
        _availabilityLabel->setText(_lastUploadLog);
        ++_uploadCompleted;
        _activeUploadLocalPath.clear();
        _activeUploadRemotePath.clear();
        _activeTransferSize = 0;
        startNextUpload();
        return;
    }
    // 删除同样走批次：单个和多选共用这一条路径，摘要最后由
    // finishDeleteBatch 汇总，避免每个条目都触发一次目录枚举。
    if (operation == QStringLiteral("remove") && _deleteBatchActive) {
        ++_deleteCompleted;
        _activeDeleteName.clear();
        startNextDelete();
        return;
    }
    // 下载批次同理：逐条串行下发，摘要由 finishDownloadBatch 汇总。
    // 下载不改动远端目录，因此不走下面的 requestDirectory。
    if (operation == QStringLiteral("download") && _downloadBatchActive) {
        ++_downloadCompleted;
        _activeDownloadName.clear();
        stopTransferProgress();
        startNextDownload();
        return;
    }
    if (operation == QStringLiteral("download"))
        setBusy(false, tr("Download completed."));
    else
        requestDirectory(_currentPath);
}

void SftpPanel::handleSessionError(const QString& message)
{
    _hasError = true;
    _pathEdit->setText(_currentPath);
    if (_uploadBatchActive && !_activeUploadRemotePath.isEmpty()) {
        stopTransferProgress();
        ++_uploadFailed;
        _lastUploadError = compactUploadError(message);
        _lastUploadErrorDetail = message.simplified();
        _lastUploadLog = tr("Upload failed: %1 — %2")
            .arg(QFileInfo(_activeUploadLocalPath).fileName(),
                 _lastUploadError);
        _availabilityLabel->setText(_lastUploadLog);
        _availabilityLabel->setToolTip(_lastUploadErrorDetail);
        _activeUploadLocalPath.clear();
        _activeUploadRemotePath.clear();
        _activeTransferSize = 0;
        startNextUpload();
        return;
    }
    // 删除失败按活动条目归属并继续下一条，单条失败不中断整批。
    if (_deleteBatchActive && !_activeDeleteName.isEmpty()) {
        ++_deleteFailed;
        NovaTerm::Ui::setStatusIcon(_deleteStatusIcon, NovaTerm::Ui::Status::Error);
        _deleteStatusLabel->setText(tr("Delete failed: %1").arg(message));
        _deleteStatusLabel->setToolTip(message);
        _activeDeleteName.clear();
        if (!_sftpSession->isConnected())
            _pendingDeletes.clear();
        startNextDelete();
        return;
    }
    // 下载失败同样不中断整批。
    if (_downloadBatchActive && !_activeDownloadName.isEmpty()) {
        ++_downloadFailed;
        _availabilityLabel->setText(tr("Download failed: %1 — %2")
            .arg(_activeDownloadName, compactUploadError(message)));
        _availabilityLabel->setToolTip(message.simplified());
        _activeDownloadName.clear();
        stopTransferProgress();
        startNextDownload();
        return;
    }
    if (_backendConnected && !_directoryCurrent)
        setFileTreeHint(tr("Directory listing unavailable. Refresh or choose another path."));
    setBusy(false, tr("Error: %1").arg(message));
}

void SftpPanel::handleSessionDisconnected()
{
    ++_viewRevision;
    _directoryCurrent = false;
    if (_deleteBatchActive) {
        NovaTerm::Ui::setStatusIcon(_deleteStatusIcon, NovaTerm::Ui::Status::Error);
        _deleteStatusLabel->setText(
            tr("Delete interrupted; remote contents may be partially removed."));
        _deleteStatusIcon->show();
        _deleteStatusLabel->show();
    }
    _backendConnected = false;
    _busy = false;
    _pendingUploads.clear();
    _activeUploadLocalPath.clear();
    _activeUploadRemotePath.clear();
    _activeTransferSize = 0;
    _uploadBatchActive = false;
    resetDeleteBatch();
    resetDownloadBatch();
    stopTransferProgress();
    setDropActive(false);
    if (!_hasError && _sshTransport)
        _availabilityLabel->setText(tr("The SFTP connection was closed."));
    refreshAvailability();
}

void SftpPanel::dragEnterEvent(QDragEnterEvent* event)
{
    if (!_backendConnected || !_directoryCurrent || _busy || _authorizedUploadId || _deleteBatchActive
        || localEntriesFromMimeData(event->mimeData()).isEmpty()) {
        event->ignore();
        return;
    }

    // 文件拖入属于复制语义；用边框和文字共同反馈，不能只依赖颜色。
    event->setDropAction(Qt::CopyAction);
    event->accept();
    setDropActive(true);
}

void SftpPanel::dragMoveEvent(QDragMoveEvent* event)
{
    if (_dropActive && _backendConnected && _directoryCurrent && !_busy && !_authorizedUploadId && !_deleteBatchActive) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    event->ignore();
}

void SftpPanel::dragLeaveEvent(QDragLeaveEvent* event)
{
    setDropActive(false);
    event->accept();
}

void SftpPanel::dropEvent(QDropEvent* event)
{
    const QStringList localEntries = localEntriesFromMimeData(event->mimeData());
    setDropActive(false);
    if (!_backendConnected || !_directoryCurrent || _busy || _authorizedUploadId || _deleteBatchActive || localEntries.isEmpty()) {
        event->ignore();
        return;
    }

    event->setDropAction(Qt::CopyAction);
    event->accept();
    queueUploads(localEntries);
}

void SftpPanel::paintEvent(QPaintEvent* event)
{
    QWidget::paintEvent(event);
    if (!_dropActive)
        return;

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    QPen pen(palette().color(QPalette::Highlight), 2.0, Qt::DashLine);
    pen.setCapStyle(Qt::RoundCap);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(rect().adjusted(2, 2, -3, -3), 6, 6);
}

bool SftpPanel::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == _fileTree && event->type() == QEvent::KeyPress) {
        // 行内编辑时 Delete 属于编辑器，不能连带删掉远端条目。
        // QAbstractItemView::state() 是 protected，取不到，改用焦点判定：
        // 编辑器是视口的子控件且持有焦点；树自己有焦点时 isAncestorOf 对自身
        // 也返回 true，所以必须先排除 focus == _fileTree。
        // 注：QTreeWidgetItem 的默认 flags 不含 ItemIsEditable，本面板走的是
        // requestRemoteName 对话框重命名，因此这条分支目前进不去，保留是为了
        // 将来有人给 item 补上 ItemIsEditable 时不会静默删数据。
        const QWidget* focus = QApplication::focusWidget();
        const bool editing = focus && focus != _fileTree
            && _fileTree->isAncestorOf(focus);
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (!editing) {
            const auto mods = keyEvent->modifiers();
            if (keyEvent->key() == Qt::Key_Delete && mods == Qt::NoModifier) {
                deleteSelectedEntries();
                return true;
            }
            if ((keyEvent->key() == Qt::Key_Backspace && mods == Qt::NoModifier)
                || (keyEvent->key() == Qt::Key_Up && mods == Qt::AltModifier)) {
                if (_parentDirectoryButton && _parentDirectoryButton->isEnabled())
                    _parentDirectoryButton->click();
                return true;
            }
            if (keyEvent->key() == Qt::Key_R && mods == Qt::ControlModifier) {
                if (_refreshButton && _refreshButton->isEnabled())
                    _refreshButton->click();
                return true;
            }
            if ((keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter)
                && mods == Qt::NoModifier) {
                const auto selected = _fileTree->selectedItems();
                if (selected.size() == 1 && !_busy) {
                    QTreeWidgetItem* item = selected.first();
                    if (item->data(0, DirectoryRole).toBool())
                        requestDirectory(item->data(0, RemotePathRole).toString());
                    else
                        downloadEntry(item);
                }
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

bool SftpPanel::hasPendingOperations() const
{
    return _sshTransport && (!_backendConnected || _busy || _authorizedUploadId || _uploadBatchActive
        || _deleteBatchActive || _downloadBatchActive || !_pendingUploads.isEmpty()
        || _sftpSession->hasPendingOperations());
}
bool SftpPanel::hasPendingUserOperations() const
{
    return _sshTransport && (!_backendConnected || _busy || _uploadBatchActive
        || _deleteBatchActive || _downloadBatchActive || !_pendingUploads.isEmpty()
        || (!_authorizedUploadId && !_sftpSession->isCommandQueueIdle()));
}
SftpSession* SftpPanel::fileTransferSession(SshTransport* expected) const
{
    return expected && expected == _sshTransport && _backendConnected && _sftpSession->isConnected()
        && !_hostKeyFingerprint.isEmpty() && expected->connectionGeneration() == _connectionGeneration
        && expected->serverHostKeyFingerprint() == _hostKeyFingerprint
        && !hasPendingUserOperations() && !_authorizedUploadId ? _sftpSession : nullptr;
}
SftpSession* SftpPanel::directoryBrowsingSession(SshTransport* expected)
{
    if (!expected || expected != _sshTransport || !expected->isConnected()
        || _hostKeyFingerprint.isEmpty() || expected->connectionGeneration() != _connectionGeneration
        || expected->serverHostKeyFingerprint() != _hostKeyFingerprint) return nullptr;
    if (!_sftpSession->isConnected() && _sftpSession->canStartConnection()) {
        _hasError = false;
        _availabilityLabel->setText(tr("Connecting to SFTP…"));
        _sftpSession->connectToHost(expected->sessionConfig(), _hostKeyFingerprint, expected->knownHostsPath());
    }
    return _sftpSession;
}

SftpSession* SftpPanel::prepareFileTransferSession(SshTransport* expected)
{
    auto* backend = directoryBrowsingSession(expected);
    return backend && !_backendConnected && _hasError ? nullptr : backend;
}

bool SftpPanel::uploadAuthorizedFile(const SftpFileUploadRequest& request)
{
    if (!fileTransferSession(_sshTransport) || !request.requestId) return false;
    _authorizedUploadId = request.requestId;
    if (!_sftpSession->uploadAuthorizedFile(request)) { _authorizedUploadId = 0; return false; }
    refreshAvailability();
    return true;
}

QMetaObject::Connection SftpPanel::onFileTransferConnectionFailure(QObject* context, std::function<void()> failure)
{
    return connect(_sftpSession, &SftpSession::errorOccurred, context,
        [backend = QPointer<SftpSession>(_sftpSession), failure = std::move(failure)](const QString&) {
            // Directory/manual-operation failures do not close the connection.
            // A queued transfer can still use its explicitly supplied path.
            if (!backend || !backend->isConnected()) failure();
        });
}

void SftpPanel::setSessionContext(const QString& sessionLabel,
                                  SshTransport* transport)
{
    if (transport && _sshTransport == transport && transport->connectionGeneration() == _connectionGeneration
        && transport->serverHostKeyFingerprint() == _hostKeyFingerprint) {
        _sessionName = sessionLabel;
        refreshAvailability();
        return;
    }

    if (_sshTransport)
        disconnect(_sshTransport, nullptr, this, nullptr);
    ++_viewRevision;
    setDropActive(false);
    stopTransferProgress();
    _sftpSession->disconnectFromHost();
    _authorizedUploadId = 0;
    _sshTransport = transport;
    _connectionGeneration = transport ? transport->connectionGeneration() : 0;
    _hostKeyFingerprint = transport ? transport->serverHostKeyFingerprint() : QString{};
    _sessionName = sessionLabel;
    _backendConnected = false;
    _directoryCurrent = false;
    _restorePathOnConnect = false;
    _busy = false;
    _hasError = false;
    _pendingUploads.clear();
    _activeUploadLocalPath.clear();
    _activeUploadRemotePath.clear();
    _activeTransferSize = 0;
    _lastUploadLog.clear();
    _lastUploadError.clear();
    _lastUploadErrorDetail.clear();
    _statusAfterNextDirectoryList.clear();
    _uploadTotal = 0;
    _uploadCompleted = 0;
    _uploadFailed = 0;
    _uploadSkipped = 0;
    _uploadBatchActive = false;
    resetDeleteBatch();
    _deleteStatusIcon->hide();
    _deleteStatusLabel->hide();
    resetDownloadBatch();
    _currentPath = QStringLiteral("/");
    _pathEdit->setText(_currentPath);

    if (_sshTransport) {
        // 终端对象销毁或断开时立即撤销面板能力，避免继续使用失效凭据上下文。
        connect(_sshTransport, &QObject::destroyed, this, [this]() {
            setSessionContext(_sessionName, nullptr);
        });
        connect(_sshTransport, &ITransport::disconnected, this, [this]() {
            setSessionContext(_sessionName, nullptr);
        });
        _fileTree->clear();
        setFileTreeHint(tr("Connecting to SFTP…"));
        _availabilityLabel->setText(tr("Connecting to SFTP…"));
        refreshAvailability();
        _sftpSession->connectToHost(_sshTransport->sessionConfig(), _hostKeyFingerprint, _sshTransport->knownHostsPath());
        return;
    }

    refreshAvailability();
}

void SftpPanel::synchronizePathFromTerminal(SshTransport* source, const QString& path)
{
    if (!source || source != _sshTransport || !_backendConnected || path.isEmpty())
        return;
    requestDirectory(path);
}

void SftpPanel::terminalPathLookupFailed(SshTransport* source)
{
    if (source && source == _sshTransport && _backendConnected)
        setBusy(false, tr("Unable to read terminal directory."));
}

void SftpPanel::retranslateUi()
{
    setAccessibleName(tr("SFTP file transfer panel"));
    _parentDirectoryButton->setAccessibleName(tr("Parent directory"));
    _parentDirectoryButton->setToolTip(tr("Parent directory"));
    _refreshButton->setAccessibleName(tr("Refresh"));
    _refreshButton->setToolTip(tr("Refresh"));
    _pastePathButton->setAccessibleName(tr("Paste path to terminal"));
    _pastePathButton->setToolTip(tr("Paste current SFTP path to terminal"));
    _synchronizePathButton->setAccessibleName(
        tr("Synchronize terminal path"));
    _synchronizePathButton->setToolTip(
        tr("Change terminal directory to current SFTP path"));
    _synchronizeFromTerminalPathButton->setAccessibleName(
        tr("Synchronize SFTP path"));
    _synchronizeFromTerminalPathButton->setToolTip(
        tr("Change SFTP path to current terminal directory"));
    _uploadButton->setAccessibleName(tr("Upload"));
    _uploadButton->setToolTip(tr("Upload, or drop local files onto this panel"));
    _downloadButton->setAccessibleName(tr("Download"));
    _downloadButton->setToolTip(tr("Download"));
    _transferProgressBar->setAccessibleName(tr("Transfer progress"));
    _pathEdit->setAccessibleName(tr("Remote path"));
    _fileTree->setHeaderLabels({tr("Name"), tr("Size")});
    _fileTree->setToolTip(
        tr("Drop local files here to upload them to the current directory"));
    if (_sshTransport && _backendConnected && _directoryCurrent
        && _fileTree->topLevelItemCount() == 0) {
        setFileTreeHint(tr("This folder is empty"));
    }
    refreshAvailability();
}

void SftpPanel::refreshAvailability()
{
    const bool enabled = _sshTransport && _backendConnected && !_busy && !_authorizedUploadId && !_deleteBatchActive;
    _parentDirectoryButton->setEnabled(enabled);
    _refreshButton->setEnabled(enabled || (_sshTransport && !_backendConnected && !_deleteBatchActive));
    _pastePathButton->setEnabled(enabled);
    _synchronizePathButton->setEnabled(enabled);
    _synchronizeFromTerminalPathButton->setEnabled(enabled);
    _uploadButton->setEnabled(enabled && _directoryCurrent);
    _pathEdit->setEnabled(enabled);
    _fileTree->setEnabled(enabled && _directoryCurrent);
    // 通过 QWidget 的标题属性向外发布会话文案，由主窗口合并到停靠标题。
    setWindowTitle(_sessionName.isEmpty()
        ? tr("No active SSH session")
        : _sessionName);

    if (!_sshTransport) {
        _downloadButton->setEnabled(false);
        _availabilityLabel->setText(
            tr("Select a connected SSH terminal to browse remote files."));
        _fileTree->clear();
        setFileTreeHint(tr("Waiting for an SSH session"));
        return;
    }

    updateSelectionActions();
    if (enabled)
        emit fileTransferReadinessChanged();
}

void SftpPanel::setFileTreeHint(const QString& text)
{
    if (!_fileTreeHint)
        return;
    _fileTreeHint->setText(text);
    _fileTreeHint->setVisible(!text.isEmpty());
}

void SftpPanel::setBusy(bool busy, const QString& message)
{
    _busy = busy;
    if (!message.isEmpty())
        _availabilityLabel->setText(message);
    refreshAvailability();
}

void SftpPanel::setDropActive(bool active)
{
    if (_dropActive == active)
        return;
    _dropActive = active;
    if (active) {
        _statusBeforeDrop = _availabilityLabel->text();
        _availabilityLabel->setText(
            tr("Release to upload files to %1").arg(_currentPath));
    } else if (!_statusBeforeDrop.isEmpty()) {
        _availabilityLabel->setText(_statusBeforeDrop);
        _statusBeforeDrop.clear();
    }
    update();
}

void SftpPanel::requestDirectory(const QString& path)
{
    if (!_backendConnected || _authorizedUploadId || path.trimmed().isEmpty())
        return;
    _directoryCurrent = false;
    setBusy(true, tr("Loading remote directory…"));
    _sftpSession->listDirectory(path.trimmed());
}

QString SftpPanel::remotePathForName(const QString& name) const
{
    return _currentPath == QStringLiteral("/")
        ? _currentPath + name
        : _currentPath + QLatin1Char('/') + name;
}

void SftpPanel::updateSelectionActions()
{
    // 下载支持多选（只选一次目标路径），因此只要有选区且不含纯软链接即可用；
    // 全是软链接时仍置灰 —— 那批没有任何可下载的东西。
    const QList<QTreeWidgetItem*> selected = _fileTree->selectedItems();
    bool hasDownloadable = false;
    for (const QTreeWidgetItem* item : selected) {
        if (item && !item->data(0, SymbolicLinkRole).toBool()) {
            hasDownloadable = true;
            break;
        }
    }
    const bool downloadable =
        _sshTransport && _backendConnected && _directoryCurrent && !_busy && !_authorizedUploadId && !_deleteBatchActive && hasDownloadable;
    _downloadButton->setEnabled(downloadable);
}

void SftpPanel::updateFileTreeIcons()
{
    // 使用主题色生成目录和文件图标，切换明暗主题时同步刷新。
    const auto themeMode = eTheme->getThemeMode();
    const QIcon folderIcon = ElaIcon::getInstance()->getElaIcon(
        ElaIconType::FolderClosed, 16, 18, 18,
        ElaThemeColor(themeMode, PrimaryNormal));
    const QIcon fileIcon = ElaIcon::getInstance()->getElaIcon(
        ElaIconType::File, 15, 18, 18,
        ElaThemeColor(themeMode, BasicText));
    const QIcon symbolicLinkIcon = ElaIcon::getInstance()->getElaIcon(
        ElaIconType::LinkSimple, 15, 18, 18,
        ElaThemeColor(themeMode, PrimaryNormal));
    const QIcon hardLinkIcon = ElaIcon::getInstance()->getElaIcon(
        ElaIconType::LinkHorizontal, 15, 18, 18,
        ElaThemeColor(themeMode, BasicText));

    for (int index = 0; index < _fileTree->topLevelItemCount(); ++index) {
        QTreeWidgetItem* item = _fileTree->topLevelItem(index);
        if (!item->data(0, RemotePathRole).isValid())
            continue;
        if (item->data(0, SymbolicLinkRole).toBool())
            item->setIcon(0, symbolicLinkIcon);
        else if (item->data(0, HardLinkRole).toBool())
            item->setIcon(0, hardLinkIcon);
        else
            item->setIcon(0, item->data(0, DirectoryRole).toBool()
                ? folderIcon : fileIcon);
    }
}

void SftpPanel::sortFileTree(Qt::SortOrder order)
{
    // 重新排列会经 rowsAboutToBeRemoved 清空选区，而点击表头排序时用户往往
    // 只是想换个观看角度，不该丢掉刚选好的一批条目。按远端路径而不是文件名
    // 记录：路径是远端唯一标识，不受显示文本影响。
    QSet<QString> selectedPaths;
    for (const QTreeWidgetItem* item : _fileTree->selectedItems()) {
        if (item)
            selectedPaths.insert(item->data(0, RemotePathRole).toString());
    }

    QList<QTreeWidgetItem*> items;
    items.reserve(_fileTree->topLevelItemCount());
    while (_fileTree->topLevelItemCount() > 0)
        items.push_back(_fileTree->takeTopLevelItem(0));

    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    collator.setNumericMode(true);
    const int sortColumn = _sortColumn;
    std::stable_sort(items.begin(), items.end(),
                     [&collator, order, sortColumn](const QTreeWidgetItem* left,
                                                    const QTreeWidgetItem* right) {
        const bool leftDirectory =
            left->data(0, DirectoryRole).toBool();
        const bool rightDirectory =
            right->data(0, DirectoryRole).toBool();
        if (leftDirectory != rightDirectory)
            return leftDirectory;

        if (sortColumn == 1 && !leftDirectory && !rightDirectory) {
            const quint64 leftSize = left->data(0, SizeRole).toULongLong();
            const quint64 rightSize = right->data(0, SizeRole).toULongLong();
            if (leftSize != rightSize)
                return order == Qt::AscendingOrder ? leftSize < rightSize : leftSize > rightSize;
        }

        const int comparison = collator.compare(
            left->text(0), right->text(0));
        return order == Qt::AscendingOrder
            ? comparison < 0
            : comparison > 0;
    });

    _fileTree->insertTopLevelItems(0, items);
    if (!selectedPaths.isEmpty()) {
        for (int index = 0; index < items.size(); ++index) {
            if (selectedPaths.contains(
                    items.at(index)->data(0, RemotePathRole).toString())) {
                items.at(index)->setSelected(true);
            }
        }
    }
    _nameSortOrder = order;
    _fileTree->header()->setSortIndicator(_sortColumn, order);
    updateSelectionActions();
}

void SftpPanel::uploadFile()
{
    if (!_backendConnected || !_directoryCurrent || _busy || _authorizedUploadId || _deleteBatchActive)
        return;

    const quint64 revision = _viewRevision;
    SftpContextMenu menu(this);
    QAction* filesAction = menu.addAction(tr("Upload files"));
    QAction* directoryAction = menu.addAction(tr("Upload folder"));
    QAction* selectedAction = menu.exec(_uploadButton->mapToGlobal(
        QPoint(0, _uploadButton->height())));
    if (!selectedAction || !isViewCurrent(revision))
        return;

    if (selectedAction == filesAction) {
        const auto paths = QFileDialog::getOpenFileNames(this, tr("Upload files"));
        if (isViewCurrent(revision)) queueUploads(paths);
    } else if (selectedAction == directoryAction) {
        const QString directory = QFileDialog::getExistingDirectory(
            this, tr("Upload folder"));
        if (!directory.isEmpty() && isViewCurrent(revision))
            queueUploads({directory});
    }
}

bool SftpPanel::remotePathExists(const QString& path) const
{
    for (int index = 0; index < _fileTree->topLevelItemCount(); ++index) {
        if (_fileTree->topLevelItem(index)
                ->data(0, RemotePathRole).toString() == path) {
            return true;
        }
    }
    return false;
}

bool SftpPanel::isViewCurrent(quint64 revision) const
{
    return revision == _viewRevision && _sshTransport && _sshTransport->isConnected()
        && _sshTransport->connectionGeneration() == _connectionGeneration
        && _sshTransport->serverHostKeyFingerprint() == _hostKeyFingerprint
        && _backendConnected && _directoryCurrent && !_busy && !_authorizedUploadId && !_deleteBatchActive;
}

void SftpPanel::queueUploads(const QStringList& localPaths)
{
    if (!_backendConnected || !_directoryCurrent || _busy || _authorizedUploadId || _deleteBatchActive || localPaths.isEmpty())
        return;

    const quint64 revision = _viewRevision;
    QQueue<UploadRequest> requests;
    QSet<QString> remotePaths;
    int overwriteCount = 0;
    qsizetype skippedCount = 0;
    for (const QString& localPath : localPaths) {
        const QFileInfo fileInfo(localPath);
        if (!fileInfo.exists() || fileInfo.isSymLink()
            || (!fileInfo.isFile() && !fileInfo.isDir())) {
            ++skippedCount;
            continue;
        }

        const QString remotePath = remotePathForName(fileInfo.fileName());
        // 不允许同批次中两个同名本地文件互相覆盖，保留首次出现的文件。
        if (remotePaths.contains(remotePath)) {
            ++skippedCount;
            continue;
        }
        remotePaths.insert(remotePath);
        if (remotePathExists(remotePath))
            ++overwriteCount;
        requests.enqueue({fileInfo.absoluteFilePath(), remotePath,
                          fileInfo.isFile()
                              ? static_cast<quint64>(fileInfo.size()) : 0,
                          fileInfo.isDir()});
    }

    if (requests.isEmpty()) {
        _availabilityLabel->setText(
            tr("No local files or folders were available to upload."));
        return;
    }
    if (overwriteCount > 0
        && !NovaTerm::Ui::confirm(
            this, tr("Replace remote files"),
            tr("%1 remote item(s) already exist. Merge or replace them?")
                .arg(overwriteCount))) {
        return;
    }

    if (!isViewCurrent(revision)) return;
    _pendingUploads = std::move(requests);
    _uploadTotal = _pendingUploads.size();
    _uploadCompleted = 0;
    _uploadFailed = 0;
    _uploadSkipped = skippedCount;
    _lastUploadLog.clear();
    _lastUploadError.clear();
    _lastUploadErrorDetail.clear();
    _availabilityLabel->setToolTip({});
    _uploadBatchActive = true;
    setBusy(true);
    startNextUpload();
}

void SftpPanel::startNextUpload()
{
    if (!_uploadBatchActive)
        return;
    if (!_backendConnected || !_sftpSession->isConnected()) {
        // worker 的断线状态先于 GUI 通知可见；保留当前失败详情，
        // 未发送的条目记为跳过，避免再次入队的错误覆盖原始原因。
        _uploadSkipped += _pendingUploads.size();
        _pendingUploads.clear();
        finishUploadBatch();
        return;
    }
    if (_pendingUploads.isEmpty()) {
        finishUploadBatch();
        return;
    }

    const UploadRequest request = _pendingUploads.dequeue();
    _activeUploadLocalPath = request.localPath;
    _activeUploadRemotePath = request.remotePath;
    _activeTransferSize = request.size;
    const qsizetype current = _uploadCompleted + _uploadFailed + 1;
    _lastUploadLog = _uploadTotal > 1
        ? tr("Uploading: %1 (%2/%3)")
            .arg(QFileInfo(request.localPath).fileName())
            .arg(current)
            .arg(_uploadTotal)
        : tr("Uploading: %1")
            .arg(QFileInfo(request.localPath).fileName());
    _availabilityLabel->setToolTip({});
    setBusy(true, _lastUploadLog);
    startTransferProgress(request.size);
    if (request.directory) {
        _sftpSession->uploadDirectory(
            request.localPath, request.remotePath);
    } else {
        _sftpSession->uploadFile(request.localPath, request.remotePath);
    }
}

void SftpPanel::finishUploadBatch()
{
    _uploadBatchActive = false;
    stopTransferProgress();
    _activeUploadLocalPath.clear();
    _activeUploadRemotePath.clear();
    _activeTransferSize = 0;

    if (_uploadTotal == 1 && !_lastUploadLog.isEmpty()) {
        _statusAfterNextDirectoryList = _lastUploadLog;
    } else if (_uploadFailed == 0 && _uploadSkipped == 0) {
        _statusAfterNextDirectoryList =
            tr("Uploaded %1 files").arg(_uploadCompleted);
    } else {
        _statusAfterNextDirectoryList =
            tr("Uploaded %1, failed %2, skipped %3")
                .arg(_uploadCompleted)
                .arg(_uploadFailed)
                .arg(_uploadSkipped);
        if (!_lastUploadError.isEmpty())
            _statusAfterNextDirectoryList +=
                tr(" — %1").arg(_lastUploadError);
        _availabilityLabel->setToolTip(_lastUploadErrorDetail);
    }

    // 整批完成后只刷新一次目录，避免多文件上传时重复枚举远端目录。
    if (_backendConnected && _sftpSession->isConnected())
        requestDirectory(_currentPath);
    else
        setBusy(false, _statusAfterNextDirectoryList);
}

void SftpPanel::resetDeleteBatch()
{
    _pendingDeletes.clear();
    _activeDeleteName.clear();
    _deleteBatchActive = false;
    _deleteTotal = 0;
    _deleteCompleted = 0;
    _deleteFailed = 0;
}

void SftpPanel::deleteSelectedEntries()
{
    if (!_backendConnected || !_directoryCurrent || _busy || _authorizedUploadId || _deleteBatchActive)
        return;

    const quint64 revision = _viewRevision;
    const QList<QTreeWidgetItem*> selected = _fileTree->selectedItems();
    if (selected.isEmpty())
        return;

    // 一次确认覆盖整批：逐条弹确认框会让多选删除变得无法使用。
    QString confirmation;
    if (selected.size() == 1) {
        const QTreeWidgetItem* item = selected.constFirst();
        const QString name = item->text(0);
        confirmation = item->data(0, DirectoryRole).toBool()
            ? tr("Delete folder %1 and all its contents? "
                 "This action cannot be undone.").arg(name)
            : tr("Delete %1?").arg(name);
    } else {
        confirmation = tr("Delete %1 selected items? "
                          "This action cannot be undone.")
            .arg(selected.size());
    }
    if (!NovaTerm::Ui::confirm(this,
            selected.size() == 1 ? tr("Delete remote entry")
                                 : tr("Delete remote items"),
            confirmation)) {
        return;
    }

    if (!isViewCurrent(revision)) return;
    for (const QTreeWidgetItem* item : selected) {
        if (!item)
            continue;
        _pendingDeletes.enqueue(
            {item->data(0, RemotePathRole).toString(), item->text(0),
             item->data(0, DirectoryRole).toBool()});
    }
    if (_pendingDeletes.isEmpty())
        return;

    _deleteTotal = _pendingDeletes.size();
    _deleteCompleted = 0;
    _deleteFailed = 0;
    _deleteBatchActive = true;
    _deleteStatusLabel->setToolTip({});
    NovaTerm::Ui::setStatusIcon(_deleteStatusIcon, NovaTerm::Ui::Status::Busy);
    _deleteStatusLabel->setText(tr("Preparing to delete selected items…"));
    _deleteStatusIcon->show();
    _deleteStatusLabel->show();
    setBusy(true);
    startNextDelete();
}

void SftpPanel::startNextDelete()
{
    if (!_deleteBatchActive)
        return;
    if (!_backendConnected || !_sftpSession->isConnected()) {
        _pendingDeletes.clear();
        _activeDeleteName.clear();
        _deleteBatchActive = false;
        _backendConnected = false;
        NovaTerm::Ui::setStatusIcon(_deleteStatusIcon, NovaTerm::Ui::Status::Error);
        _deleteStatusLabel->setText(tr("Delete interrupted; remote contents may be partially removed."));
        setBusy(false);
        return;
    }
    if (_pendingDeletes.isEmpty()) {
        finishDeleteBatch();
        return;
    }

    const DeleteRequest request = _pendingDeletes.dequeue();
    _activeDeleteName = request.name;
    const int current = _deleteCompleted + _deleteFailed + 1;
    NovaTerm::Ui::setStatusIcon(_deleteStatusIcon, NovaTerm::Ui::Status::Busy);
    _deleteStatusLabel->setText(_deleteTotal > 1
        ? tr("Deleting: %1 (%2/%3)")
            .arg(request.name).arg(current).arg(_deleteTotal)
        : tr("Deleting: %1").arg(request.name));
    _sftpSession->removeEntry(request.remotePath, request.directory);
}

void SftpPanel::finishDeleteBatch()
{
    _deleteBatchActive = false;
    _activeDeleteName.clear();

    if (_deleteFailed == 0) {
        NovaTerm::Ui::setStatusIcon(_deleteStatusIcon, NovaTerm::Ui::Status::Success);
        _deleteStatusLabel->setText(tr("Deleted %1 items")
            .arg(_deleteCompleted));
        // 全成功：清掉可能残留的上一次失败详情。
        _deleteStatusLabel->setToolTip({});
    } else {
        NovaTerm::Ui::setStatusIcon(_deleteStatusIcon, NovaTerm::Ui::Status::Error);
        _deleteStatusLabel->setText(tr("Deleted %1, failed %2").arg(_deleteCompleted)
                .arg(_deleteFailed));
        // 失败详情已在 errorOccurred 里写进 tooltip，保留给用户展开查看。
    }

    // 与上传批次同理：整批只刷新一次目录。
    if (_backendConnected && _sftpSession->isConnected())
        requestDirectory(_currentPath);
    else
        setBusy(false);
}

void SftpPanel::startTransferProgress(quint64 totalBytes)
{
    stopTransferProgress();
    _activeTransferSize = totalBytes;
    _transferProgressBar->setRange(0, TransferProgressScale);
    _transferProgressBar->setValue(0);
    _transferProgressBar->setFormat(QStringLiteral("%p%"));
    _transferProgressDelay->start();
}

void SftpPanel::updateTransferProgress(quint64 transferred,
                                       quint64 totalBytes)
{
    const quint64 total = totalBytes > 0 ? totalBytes : _activeTransferSize;
    if (total == 0) {
        // 服务端没给出总长度（部分实现 fstat 返回 0），算不出百分比。
        // 退化成不确定态忙碌指示器，而不是把条钉死在 0% 让人以为卡住。
        if (_transferProgressBar->maximum() != 0)
            _transferProgressBar->setRange(0, 0);
        return;
    }
    if (_transferProgressBar->maximum() == 0)
        _transferProgressBar->setRange(0, TransferProgressScale);

    const long double ratio = static_cast<long double>(transferred)
        / static_cast<long double>(total);
    const int value = std::clamp(
        static_cast<int>(ratio * TransferProgressScale),
        0, TransferProgressScale);
    _transferProgressBar->setValue(value);
}

bool SftpPanel::isTransferActive() const
{
    if (_uploadBatchActive && !_activeUploadRemotePath.isEmpty())
        return true;
    return _downloadBatchActive && !_activeDownloadName.isEmpty();
}

void SftpPanel::stopTransferProgress()
{
    if (_transferProgressDelay)
        _transferProgressDelay->stop();
    if (_transferProgressBar) {
        _transferProgressBar->hide();
        _transferProgressBar->setValue(0);
    }
}

void SftpPanel::resetDownloadBatch()
{
    _pendingDownloads.clear();
    _activeDownloadName.clear();
    _downloadDestination.clear();
    _downloadBatchActive = false;
    _downloadTotal = 0;
    _downloadCompleted = 0;
    _downloadFailed = 0;
    _downloadSkipped = 0;
}
void SftpPanel::downloadSelectedEntries()
{
    if (!_backendConnected || !_directoryCurrent || _busy || _authorizedUploadId || _deleteBatchActive)
        return;
    const quint64 revision = _viewRevision;
    const QList<QTreeWidgetItem*> selected = _fileTree->selectedItems();
    if (selected.isEmpty())
        return;

    // 选区里一条非软链接都没有时直接说明，不要先弹一次目录对话框再反悔。
    bool hasDownloadable = false;
    for (const QTreeWidgetItem* item : selected) {
        if (item && !item->data(0, SymbolicLinkRole).toBool()) {
            hasDownloadable = true;
            break;
        }
    }
    if (!hasDownloadable) {
        _availabilityLabel->setText(
            tr("Symbolic links cannot be downloaded directly. Select other "
               "items, or follow the link on the remote host."));
        return;
    }

    QString suggestedDirectory =
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (suggestedDirectory.isEmpty())
        suggestedDirectory = QDir::homePath();

    // 目标路径只选一次：单文件用保存对话框，其余情况一律选目录。
    // 覆盖统一由 queueDownloads 确认，避免系统保存框和应用重复询问。
    QString destination;
    bool destinationIsExactFilePath = false;
    if (selected.size() == 1
        && !selected.constFirst()->data(0, DirectoryRole).toBool()
        && !selected.constFirst()->data(0, SymbolicLinkRole).toBool()) {
        destination = QFileDialog::getSaveFileName(
            this, tr("Download file"),
            QDir(suggestedDirectory).filePath(selected.constFirst()->text(0)),
            QString{}, nullptr, QFileDialog::DontConfirmOverwrite);
        if (destination.isEmpty())
            return;
        destinationIsExactFilePath = true;
    } else {
        destination = QFileDialog::getExistingDirectory(
            this, tr("Select download directory"), suggestedDirectory);
        if (destination.isEmpty())
            return;
    }
    if (isViewCurrent(revision)) queueDownloads(selected, destination, destinationIsExactFilePath);
}

void SftpPanel::downloadEntry(QTreeWidgetItem* item)
{
    if (!item || item->data(0, SymbolicLinkRole).toBool()
        || !_backendConnected || !_directoryCurrent || _busy || _authorizedUploadId || _deleteBatchActive) {
        return;
    }

    const quint64 revision = _viewRevision;
    QString suggestedDirectory =
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (suggestedDirectory.isEmpty())
        suggestedDirectory = QDir::homePath();

    const bool directory = item->data(0, DirectoryRole).toBool();
    QString destination;
    bool destinationIsExactFilePath = false;
    if (directory) {
        destination = QFileDialog::getExistingDirectory(
            this, tr("Select download directory"), suggestedDirectory);
        if (destination.isEmpty())
            return;
    } else {
        destination = QFileDialog::getSaveFileName(
            this, tr("Download file"),
            QDir(suggestedDirectory).filePath(item->text(0)),
            QString{}, nullptr, QFileDialog::DontConfirmOverwrite);
        if (destination.isEmpty())
            return;
        destinationIsExactFilePath = true;
    }
    if (isViewCurrent(revision)) queueDownloads({item}, destination, destinationIsExactFilePath);
}

void SftpPanel::queueDownloads(const QList<QTreeWidgetItem*>& items,
                               const QString& destination,
                               bool destinationIsExactFilePath)
{
    if (!_backendConnected || !_directoryCurrent || _busy || _authorizedUploadId || _deleteBatchActive || items.isEmpty())
        return;

    const quint64 revision = _viewRevision;
    QQueue<DownloadRequest> requests;
    int skippedCount = 0;
    // destinationIsExactFilePath 为真时，destination 就是用户在保存对话框里
    // 敲定的目标文件全路径（可能与远端同名不同名），必须原样使用 —— 用远端
    // 文件名重新拼会悄悄丢掉用户的输入。该标志只由单条非目录项置位，所以
    // 只对第一条生效。
    const QString destinationDirectory =
        destinationIsExactFilePath ? QFileInfo(destination).absolutePath()
                                  : destination;
    for (const QTreeWidgetItem* item : items) {
        if (!item)
            continue;
        // 软链接按既有规则不下载：单选时是禁用动作，多选时改为跳过并计数，
        // 否则一个软链接会让整批都发不出去。
        if (item->data(0, SymbolicLinkRole).toBool()) {
            ++skippedCount;
            continue;
        }
        const QString name = item->text(0);
        const auto childPath = sftpDownloadChildPath(destinationDirectory, name);
        if (!childPath) {
            _hasError = true;
            setBusy(false, tr("Error: unsafe remote file name."));
            return;
        }
        const QString localPath = (destinationIsExactFilePath
                                   && requests.isEmpty())
            ? destination
            : *childPath;
        requests.enqueue(
            {item->data(0, RemotePathRole).toString(), name, localPath,
             item->data(0, SizeRole).toULongLong(),
             item->data(0, DirectoryRole).toBool()});
    }

    if (requests.isEmpty()) {
        _availabilityLabel->setText(
            tr("Symbolic links cannot be downloaded directly. Select other "
               "items, or follow the link on the remote host."));
        return;
    }

    // QSaveFile 提交时会静默覆盖同名文件，而多选场景下逐条询问不现实，
    // 因此这里只问一次 —— 与上传批次的"覆盖远端文件"确认对称。
    int overwriteCount = 0;
    for (const DownloadRequest& request : requests) {
        if (QFileInfo::exists(request.localPath))
            ++overwriteCount;
    }
    if (overwriteCount > 0
        && !NovaTerm::Ui::confirm(
            this, tr("Replace local files"),
            tr("%1 local item(s) already exist. Overwrite them?")
                .arg(overwriteCount))) {
        return;
    }

    if (!isViewCurrent(revision)) return;
    _pendingDownloads = std::move(requests);
    _downloadDestination = destination;
    _downloadTotal = _pendingDownloads.size();
    _downloadCompleted = 0;
    _downloadFailed = 0;
    _downloadSkipped = skippedCount;
    _downloadBatchActive = true;
    _availabilityLabel->setToolTip({});
    setBusy(true);
    startNextDownload();
}

void SftpPanel::startNextDownload()
{
    if (!_downloadBatchActive)
        return;
    if (!_backendConnected) {
        resetDownloadBatch();
        stopTransferProgress();
        setBusy(false,
                tr("Download stopped because the SFTP connection closed."));
        return;
    }
    if (_pendingDownloads.isEmpty()) {
        finishDownloadBatch();
        return;
    }

    const DownloadRequest request = _pendingDownloads.dequeue();
    _activeDownloadName = request.name;
    const int current = _downloadCompleted + _downloadFailed + 1;
    setBusy(true, _downloadTotal > 1
        ? tr("Downloading: %1 (%2/%3)")
            .arg(request.name).arg(current).arg(_downloadTotal)
        : tr("Downloading: %1").arg(request.name));
    // 目录下载由 SftpSession 递归枚举后才能报出总量，这里先按条目上的原始
    // 字节数起；首个 transferProgress 到达后进度条会自行切到确定态或忙碌态。
    startTransferProgress(request.size);
    if (request.directory)
        _sftpSession->downloadDirectory(request.remotePath, request.localPath);
    else
        _sftpSession->downloadFile(request.remotePath, request.localPath);
}

void SftpPanel::finishDownloadBatch()
{
    // 摘要只用计数：operationFinished 分支已把 _activeDownloadName 清空
    // （那正是为了让随后的 errorOccurred 不会误记到已完成的条目上），
    // 因此这里不能再拿它拼"Downloaded: <名字>"。
    QString summary;
    if (_downloadFailed == 0 && _downloadSkipped == 0)
        summary = tr("Downloaded %1 items").arg(_downloadCompleted);
    else
        summary = tr("Downloaded %1, failed %2, skipped %3")
            .arg(_downloadCompleted).arg(_downloadFailed)
            .arg(_downloadSkipped);

    // 目标位置对用户有实际用处（"下载到哪儿去了"），放进 tooltip 供展开查看。
    _availabilityLabel->setToolTip(_downloadDestination);
    resetDownloadBatch();
    stopTransferProgress();
    // 下载不改动远端目录，因此就地显示摘要，不进 _statusAfterNextDirectoryList
    // 那条"等下一次列表到达再显示"的旁路。
    setBusy(false, summary);
}

void SftpPanel::copySelectedPaths(const QList<QTreeWidgetItem*>& selected)
{
    QStringList paths;
    paths.reserve(selected.size());
    for (const QTreeWidgetItem* entry : selected) {
        if (entry)
            paths.push_back(entry->data(0, RemotePathRole).toString());
    }
    if (paths.isEmpty())
        return;
    const QString text = paths.join(QLatin1Char('\n'));
    QApplication::clipboard()->setText(text);
    _availabilityLabel->setText(
        paths.size() == 1 ? tr("Path copied.")
                          : tr("%1 paths copied.").arg(paths.size()));
    _availabilityLabel->setToolTip(text);
}

void SftpPanel::showFileContextMenu(const QPoint& position)
{
    if (!_backendConnected || !_directoryCurrent || _busy || _authorizedUploadId || _deleteBatchActive)
        return;

    const quint64 revision = _viewRevision;
    QTreeWidgetItem* item = _fileTree->itemAt(position);
    // setCurrentItem 在 ExtendedSelection 下等价于 ClearAndSelect：无修饰键的
    // 右键会清掉已有的多选。因此仅当右键点中未选中的条目时才切换选区，
    // 点在已选条目上则保持原选区不变。
    if (item) {
        if (!item->isSelected())
            _fileTree->setCurrentItem(item);
    } else {
        _fileTree->clearSelection();
    }

    // 动作一律以"当前选区"为依据而不是光标下的那一条，多选才有一致语义。
    const QList<QTreeWidgetItem*> selected = _fileTree->selectedItems();
    const bool single = selected.size() == 1;
    const bool hasSelection = !selected.isEmpty();
    QTreeWidgetItem* singleItem = single ? selected.constFirst() : nullptr;
    const bool symbolicLink = singleItem
        && singleItem->data(0, SymbolicLinkRole).toBool();

    // 文件操作在前、目录创建与刷新在后；空白处右键时保留完整菜单结构。
    SftpContextMenu menu(this);
    QAction* downloadAction = menu.addAction(tr("Download"));
    QAction* renameAction = menu.addAction(tr("Rename"));
    QAction* permissionsAction = menu.addAction(tr("Permissions"));
    QAction* copyPathAction = menu.addAction(tr("Copy path"));
    QAction* removeAction = menu.addAction(tr("Delete"));
    menu.setDangerAction(removeAction);
    menu.addSeparator();
    QAction* createDirectoryAction = menu.addAction(tr("New folder"));
    QAction* createFileAction = menu.addAction(tr("New file"));
    menu.addSeparator();
    QAction* refreshAction = menu.addAction(tr("Refresh"));

    // 下载与删除天然支持多选：多选时只选一次目标路径。软链接在多选里被
    // 跳过并计入 skipped，所以这里不因选区含软链接而禁用。
    downloadAction->setEnabled(hasSelection);
    // 重命名与改权限在语义上只作用于单条，多选时置灰而不是只处理第一条。
    renameAction->setEnabled(single);
    permissionsAction->setEnabled(single && !symbolicLink);
    copyPathAction->setEnabled(hasSelection);
    removeAction->setEnabled(hasSelection);

    QAction* selectedAction = menu.exec(_fileTree->viewport()->mapToGlobal(position));
    if (!selectedAction || !isViewCurrent(revision))
        return;
    if (selectedAction == downloadAction) {
        downloadSelectedEntries();
        return;
    }
    if (selectedAction == createDirectoryAction) {
        const auto name = requestRemoteName(
            this, tr("New folder"), tr("Folder name:"));
        if (name && isViewCurrent(revision) && isValidRemoteName(*name)) {
            setBusy(true, tr("Creating folder…"));
            _sftpSession->createDirectory(remotePathForName(*name));
        }
        return;
    }
    if (selectedAction == createFileAction) {
        const auto name = requestRemoteName(
            this, tr("New file"), tr("File name:"));
        if (name && isViewCurrent(revision) && isValidRemoteName(*name)) {
            setBusy(true, tr("Creating file…"));
            _sftpSession->createFile(remotePathForName(*name));
        }
        return;
    }
    if (selectedAction == refreshAction) {
        requestDirectory(_currentPath);
        return;
    }
    if (selectedAction == copyPathAction) {
        copySelectedPaths(selected);
        return;
    }
    if (selectedAction == removeAction) {
        // 确认与逐条下发都集中在 deleteSelectedEntries()，右键与 Delete 键共用。
        deleteSelectedEntries();
        return;
    }
    if (!singleItem)
        return;

    const QString oldPath = singleItem->data(0, RemotePathRole).toString();
    if (selectedAction == renameAction) {
        const auto name = requestRemoteName(
            this, tr("Rename"), tr("New name:"), singleItem->text(0));
        if (name && isViewCurrent(revision) && isValidRemoteName(*name)
            && *name != singleItem->text(0)) {
            setBusy(true, tr("Renaming…"));
            _sftpSession->renameEntry(oldPath, remotePathForName(*name));
        }
        return;
    }
    if (selectedAction == permissionsAction) {
        const quint32 currentPermissions =
            singleItem->data(0, PermissionsRole).toUInt() & 07777u;
        SftpPermissionsDialog dialog(
            singleItem->text(0), currentPermissions, this);
        if (dialog.exec() != QDialog::Accepted || !isViewCurrent(revision))
            return;
        setBusy(true, tr("Changing permissions…"));
        _sftpSession->changePermissions(oldPath, dialog.permissions());
    }
}
