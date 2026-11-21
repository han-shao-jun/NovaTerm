#pragma once

#include <QByteArray>
#include <QRhiWidget>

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

} // namespace NovaTerm
