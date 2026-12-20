#pragma once

#include <QByteArray>
#ifdef QT_WIDGETS_LIB
#include <QRhiWidget>
#endif
#ifdef QT_QUICK_LIB
#include <QQuickWindow>
#include <QtGlobal>
#include <QSGRendererInterface>
#endif

namespace NovaTerm {

inline QByteArray normalizedRhiBackend(const QByteArray& value)
{
    const QByteArray backend = value.trimmed().toLower();
    if (backend == "d3d" || backend == "direct3d11")
        return "d3d11";
    if (backend == "direct3d12")
        return "d3d12";
    if (backend == "gl")
        return "opengl";
    return backend;
}

#ifdef QT_WIDGETS_LIB
inline QRhiWidget::Api preferredRhiApi()
{
    const auto backend = normalizedRhiBackend(qgetenv("NOVATERM_RHI_API"));
    if (backend == "d3d11")
        return QRhiWidget::Api::Direct3D11;
    if (backend == "d3d12")
        return QRhiWidget::Api::Direct3D12;
    if (backend == "opengl")
        return QRhiWidget::Api::OpenGL;
#if QT_CONFIG(metal)
    if (backend == "metal")
        return QRhiWidget::Api::Metal;
#endif
    if (backend == "vulkan")
        return QRhiWidget::Api::Vulkan;
    if (backend == "null")
        return QRhiWidget::Api::Null;

#ifdef Q_OS_WIN
    return QRhiWidget::Api::Direct3D11;
#elif defined(Q_OS_MACOS) || defined(Q_OS_IOS)
    return QRhiWidget::Api::Metal;
#else
    return QRhiWidget::Api::OpenGL;
#endif
}
#endif

#ifdef QT_QUICK_LIB
/**
 * @brief 将 NOVATERM_RHI_API 环境变量映射到 Qt Quick 的图形后端枚举。
 *
 * 未显式指定时按平台选择默认后端（Windows D3D11、macOS Metal、Linux OpenGL），
 * 不强制覆盖为单一后端。须在创建首个 QQuickWindow 之前调用。
 */
inline QSGRendererInterface::GraphicsApi preferredQuickGraphicsApi()
{
    const auto backend = normalizedRhiBackend(qgetenv("NOVATERM_RHI_API"));
    if (backend == "d3d11")
        return QSGRendererInterface::Direct3D11;
    if (backend == "d3d12")
        return QSGRendererInterface::Direct3D12;
    if (backend == "opengl")
        return QSGRendererInterface::OpenGL;
#if QT_CONFIG(metal)
    if (backend == "metal")
        return QSGRendererInterface::Metal;
#endif
    if (backend == "vulkan")
        return QSGRendererInterface::Vulkan;
    // 终端 TerminalRenderNode 依赖 QRhi；非 RHI 的 software 后端下终端不会渲染，
    // 因此忽略该请求并回落到平台默认后端。null 是 RHI 空后端，可用于无界面测试。
    if (backend == "software")
        qWarning("NOVATERM_RHI_API=software is not supported by the terminal renderer; using the platform default");
    if (backend == "null")
        return QSGRendererInterface::Null;

#ifdef Q_OS_WIN
    return QSGRendererInterface::Direct3D11;
#elif defined(Q_OS_MACOS) || defined(Q_OS_IOS)
    return QSGRendererInterface::Metal;
#else
    return QSGRendererInterface::OpenGL;
#endif
}

inline const char* quickGraphicsApiName(QSGRendererInterface::GraphicsApi api)
{
    switch (api) {
    case QSGRendererInterface::Direct3D11: return "Direct3D 11";
    case QSGRendererInterface::Direct3D12: return "Direct3D 12";
    case QSGRendererInterface::OpenGL:     return "OpenGL";
    case QSGRendererInterface::Vulkan:     return "Vulkan";
    case QSGRendererInterface::Metal:      return "Metal";
    case QSGRendererInterface::Software:   return "Software";
    case QSGRendererInterface::Null:       return "Null";
    default:                               return "Unknown";
    }
}
#endif

} // namespace NovaTerm
