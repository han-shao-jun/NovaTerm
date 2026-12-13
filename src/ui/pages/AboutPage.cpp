/**
 * @file   AboutPage.cpp
 * @brief  关于页面实现：纯 ElaWidgetTools 品牌卡片（ElaImageCard + ElaScrollPageArea + ElaText）。
 */
#include "AboutPage.h"
#include "ElaImageCard.h"
#include "ElaScrollPageArea.h"
#include "ElaText.h"
#include "service/LanguageManager.h"
#include "ui/widgets/DialogThemeHelper.h"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QVBoxLayout>
#include <algorithm>

AboutPage::AboutPage(QWidget* parent) : ElaScrollPage(parent)
{
    // 清除 ElaScrollPage 默认 (20, 20, 0, 0) 外边距，使关于弹窗内容紧凑对称。
    setContentsMargins(0, 0, 0, 0);

    _centralWidget = new QWidget(this);
    auto* layout = new QVBoxLayout(_centralWidget);
    layout->setContentsMargins(24, 20, 24, 16);
    layout->setSpacing(12);

    // ── 顶部品牌卡片：ElaImageCard + ElaText 标题与版本号 ───
    auto* brandCard = NovaTerm::Ui::createCardArea(_centralWidget);
    auto* headerRow = new QHBoxLayout(brandCard);
    headerRow->setContentsMargins(NovaTerm::Ui::Metrics::CardInsets);
    headerRow->setSpacing(14);

    auto* logoCard = new ElaImageCard(brandCard);
    // ElaImageCard 把图片平滑缩放到控件矩形；按 52px × 2~3 倍栅格化 SVG，
    // 使 100%~300% 缩放屏幕都由高分辨率源图缩小绘制，避免放大发虚。
    constexpr int LogoSize = 52;
    const qreal logoScale = std::clamp(devicePixelRatioF(), 2.0, 3.0);
    logoCard->setCardImage(QIcon(QStringLiteral(":/icons/app_logo.svg"))
        .pixmap(QSize(LogoSize, LogoSize), logoScale).toImage());
    logoCard->setBorderRadius(8);
    logoCard->setIsPreserveAspectCrop(false);
    logoCard->setFixedSize(LogoSize, LogoSize);
    headerRow->addWidget(logoCard, 0, Qt::AlignVCenter);

    auto* titleCol = new QVBoxLayout;
    titleCol->setContentsMargins(0, 0, 0, 0);
    titleCol->setSpacing(4);

    _titleText = new ElaText(brandCard);
    _titleText->setTextStyle(ElaTextType::Title);
    _titleText->setTextPixelSize(22);
    _titleText->setWordWrap(false);
    titleCol->addWidget(_titleText);

    _versionText = NovaTerm::Ui::createCaptionText(QString{}, brandCard, 13);
    _versionText->setWordWrap(false);
    _versionText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    titleCol->addWidget(_versionText);

    headerRow->addLayout(titleCol, 1);
    layout->addWidget(brandCard);

    // ── 简介与核心组件卡片 ──────────────────────────────────
    auto* infoCard = NovaTerm::Ui::createCardArea(_centralWidget);
    auto* cardLayout = new QVBoxLayout(infoCard);
    cardLayout->setContentsMargins(NovaTerm::Ui::Metrics::CardInsets);
    cardLayout->setSpacing(8);

    _descText = new ElaText(infoCard);
    _descText->setTextStyle(ElaTextType::Body);
    _descText->setTextPixelSize(NovaTerm::Ui::Metrics::Body);
    _descText->setWordWrap(true);
    _descText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cardLayout->addWidget(_descText);
    layout->addWidget(infoCard);

    // ── 底部许可证说明 ──────────────────────────────────────
    _licenseText = NovaTerm::Ui::createCaptionText(QString{}, _centralWidget, 12);
    _licenseText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(_licenseText);

    layout->addStretch();

    addCentralWidget(_centralWidget, true, false, 0);

    // 动态语言切换
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });

    retranslateUi();
}

void AboutPage::retranslateUi()
{
    setWindowTitle(tr("About"));
    if (_centralWidget) _centralWidget->setWindowTitle(tr("About"));
    if (_titleText) _titleText->setText(tr("NovaTerm"));
    if (_versionText) {
        _versionText->setText(
            tr("Version %1").arg(QCoreApplication::applicationVersion()));
    }
    if (_descText) _descText->setText(
        tr("A cross-platform GPU terminal emulator & SSH client\n"
           "with FluentUI design.\n\n"
           "Built with:\n"
           "  • Qt %1  •  ElaWidgetTools (FluentUI)\n"
           "  • libvterm-0.3.3 (terminal emulation)\n"
           "  • libssh (SSH/SFTP)  •  libtelnet  •  LZ4")
            .arg(QLatin1String(qVersion())));
    if (_licenseText) _licenseText->setText(tr("License: GPLv2+"));
}
