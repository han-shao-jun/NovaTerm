/**
 * @file InteractiveCommandProfile.h
 * @brief 交互命令提示符与隐藏 framing 的可信 Profile 数据。
 */
#pragma once

#include <QByteArray>
#include <QRegularExpression>
#include <optional>
#include <QtTypes>

/** @brief Session 交互命令使用的 framing 基础配置。 */
struct InteractiveCommandProfile
{
    QByteArray markerPrefix{QByteArrayLiteral("\x1b]633;NT;")};
    QByteArray lineEnding{QByteArrayLiteral("\r")};
    std::optional<QRegularExpression> promptMatcher; ///< 配置解析时校验并编译，供会话共享。
    int promptSilenceMs{150};
    bool remoteEcho{true};
    bool shellIntegration{false};
    bool allowUnverifiedPrompt{false}; ///< 仅被动观察标记，不将其作为可信 Shell 集成。
    qsizetype maxMarkerBytes{4096};

    /** @brief 配置是否满足有界解析的最低要求。 */
    [[nodiscard]] bool isValid() const noexcept;
};
