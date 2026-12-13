/**
 * @file   SshHostKeyDialog.cpp
 * @brief  主机密钥验证对话框实现：纯 ElaWidgetTools 控件（ElaDialog + ElaScrollPageArea + ElaText + ElaPushButton）。
 */
#include "SshHostKeyDialog.h"
#include "DialogThemeHelper.h"

#include "ElaPushButton.h"
#include "ElaScrollPageArea.h"
#include "ElaText.h"

#include <QFontDatabase>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>

SshHostKeyDialog::SshHostKeyDialog(const SshHostKeyInfo& info, QWidget* parent)
    : ElaDialog(parent)
{
    setWindowTitle(tr("Confirm SSH Host Key"));
    setModal(true);
    setIsStayTop(false);
    setMinimumWidth(520);
    setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
    setAppBarHeight(NovaTerm::Ui::Metrics::DialogBarHeight);

    const bool changed = info.status == SshHostKeyStatus::Changed;

    auto* layout = new QVBoxLayout(this);
    // ElaAppBar 已通过窗口 contentsMargins 预留标题栏高度，此处只留舒适的顶部留白。
    layout->setContentsMargins(24, 14, 24, 20);
    layout->setSpacing(14);

    // ── 标题 + Ela 图标 ─────────────────────────────────────
    auto* titleRow = new QHBoxLayout;
    titleRow->setSpacing(12);
    auto* iconLabel = NovaTerm::Ui::createIconText(
        changed ? ElaIconType::TriangleExclamation : ElaIconType::ShieldHalved, 26, this);
    iconLabel->setFixedSize(34, 34);
    titleRow->addWidget(iconLabel, 0, Qt::AlignTop);

    const QString title = (changed
        ? tr("Warning: the host key for %1:%2 has changed!")
        : tr("The authenticity of host %1:%2 cannot be established."))
            .arg(info.host)
            .arg(info.port);
    auto* titleLabel = new ElaText(title, this);
    titleLabel->setTextStyle(ElaTextType::BodyStrong);
    titleLabel->setTextPixelSize(NovaTerm::Ui::Metrics::Section);
    titleLabel->setWordWrap(true);
    titleRow->addWidget(titleLabel, 1, Qt::AlignVCenter);
    layout->addLayout(titleRow);

    if (changed) {
        layout->addWidget(NovaTerm::Ui::createWarningBannerCard(
            ElaIconType::TriangleExclamation,
            tr("This may indicate a man-in-the-middle attack. Do not continue "
               "unless you have a reason to expect this change."),
            this));
    } else {
        auto* hint = NovaTerm::Ui::createCaptionText(
            tr("Verify the server fingerprint below before trusting this host."),
            this, 12);
        layout->addWidget(hint);
    }

    // ── 密钥详情卡片（原装 ElaScrollPageArea，解除 75px 高度限制）──
    auto* detailsArea = NovaTerm::Ui::createCardArea(this);
    auto* detailsLayout = new QGridLayout(detailsArea);
    detailsLayout->setContentsMargins(NovaTerm::Ui::Metrics::CardInsets);
    detailsLayout->setHorizontalSpacing(16);
    detailsLayout->setVerticalSpacing(10);
    detailsLayout->setColumnStretch(1, 1);

    const auto addRow = [detailsLayout, detailsArea](const QString& key,
                                                     const QString& value,
                                                     bool mono = false) {
        const int row = detailsLayout->rowCount();
        auto* keyLabel = NovaTerm::Ui::createCaptionText(key, detailsArea, 12);
        keyLabel->setWordWrap(false);
        detailsLayout->addWidget(keyLabel, row, 0, Qt::AlignLeft | Qt::AlignTop);

        auto* valueLabel = new ElaText(value, detailsArea);
        valueLabel->setTextStyle(ElaTextType::Body);
        valueLabel->setWordWrap(true);
        valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        if (mono) {
            QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
            monoFont.setPixelSize(13);
            valueLabel->setFont(monoFont);
        }
        detailsLayout->addWidget(valueLabel, row, 1, Qt::AlignLeft | Qt::AlignTop);
    };

    addRow(tr("Server:"), QStringLiteral("%1:%2").arg(info.host).arg(info.port));
    addRow(tr("Key type:"), info.keyType);
    addRow(tr("Fingerprint (SHA-256):"), info.fingerprint, true);

    layout->addWidget(detailsArea);

    // ── 按钮行（密钥变更态默认聚焦 Reject 防误触）───────────
    auto* buttonRow = new QHBoxLayout;
    buttonRow->setSpacing(10);
    buttonRow->addStretch();

    auto* rejectButton = new ElaPushButton(tr("Reject"), this);
    rejectButton->setMinimumSize(96, 36);

    auto* acceptButton = new ElaPushButton(
        changed ? tr("Update and Connect") : tr("Trust and Connect"), this);
    acceptButton->setMinimumSize(136, 36);

    if (changed) {
        NovaTerm::Ui::stylePrimaryButton(rejectButton);
        rejectButton->setDefault(true);
        rejectButton->setFocus();
        NovaTerm::Ui::styleDangerButton(acceptButton);
        acceptButton->setDefault(false);
    } else {
        NovaTerm::Ui::styleSecondaryButton(rejectButton);
        rejectButton->setDefault(false);
        NovaTerm::Ui::stylePrimaryButton(acceptButton);
        acceptButton->setDefault(true);
    }

    buttonRow->addWidget(rejectButton);
    buttonRow->addWidget(acceptButton);
    layout->addLayout(buttonRow);

    connect(rejectButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(acceptButton, &QPushButton::clicked, this, &QDialog::accept);
}
