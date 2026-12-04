/**
 * @file   ConPtyApi.cpp
 * @brief  ConPTY API 动态解析与错误描述实现。
 *
 * resolve() 优先加载 NovaTerm.exe 同目录随包的 conpty.dll（需同目录有
 * OpenConsole.exe），解析 ConptyCreate/Resize/ClosePseudoConsole；失败时回退
 * kernel32 的 CreatePseudoConsole/ResizePseudoConsole/ClosePseudoConsole。
 * 两套函数不混用，用 QMutex 保护，原子发布完整解析集。windowsErrorMessage 通过 FormatMessageW
 * 取系统本地化描述。
 */
#include "ConPtyApi.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>

namespace NovaTerm::Windows {
namespace {

QMutex apiMutex;
CreatePseudoConsoleFunction createFunction = nullptr;
ResizePseudoConsoleFunction resizeFunction = nullptr;
ClosePseudoConsoleFunction closeFunction = nullptr;
ConPtyBackend resolvedBackend = ConPtyBackend::None;

struct FunctionSet {
    CreatePseudoConsoleFunction create = nullptr;
    ResizePseudoConsoleFunction resize = nullptr;
    ClosePseudoConsoleFunction close = nullptr;
    [[nodiscard]] bool complete() const noexcept { return create && resize && close; }
};

FunctionSet lookup(HMODULE module, const char* createName, const char* resizeName, const char* closeName)
{
    return {reinterpret_cast<CreatePseudoConsoleFunction>(GetProcAddress(module, createName)),
            reinterpret_cast<ResizePseudoConsoleFunction>(GetProcAddress(module, resizeName)),
            reinterpret_cast<ClosePseudoConsoleFunction>(GetProcAddress(module, closeName))};
}

// 随包 conpty.dll 只按 NovaTerm.exe 目录的绝对路径加载，依赖只从该目录与 System32
// 解析，不走当前目录或 PATH，避免 DLL 劫持。模块加载后常驻进程：已创建的伪控制台
// 在进程退出前都可能调用其中的代码。
FunctionSet loadBundled()
{
    if (qEnvironmentVariable("NOVATERM_CONPTY").compare(QStringLiteral("system"), Qt::CaseInsensitive) == 0)
        return {};
    if (!QCoreApplication::instance())
        return {};
    const QDir directory(QCoreApplication::applicationDirPath());
    const QString dll = directory.absoluteFilePath(QStringLiteral("conpty.dll"));
    // conpty.dll 从自身目录启动 OpenConsole.exe；缺少它时会退回 conhost 行为，
    // 这里直接不用随包版本，避免"已加载但行为等同系统版"的半套状态。
    if (!QFileInfo::exists(dll) || !QFileInfo::exists(directory.absoluteFilePath(QStringLiteral("OpenConsole.exe"))))
        return {};
    const HMODULE module = LoadLibraryExW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(dll).utf16()), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module)
        return {};
    const auto functions = lookup(module, "ConptyCreatePseudoConsole", "ConptyResizePseudoConsole",
                                  "ConptyClosePseudoConsole");
    if (!functions.complete()) {
        FreeLibrary(module);
        return {};
    }
    return functions;
}

} // namespace

QString windowsErrorMessage(unsigned long error)
{
    wchar_t* message = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
            | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, 0, reinterpret_cast<wchar_t*>(&message), 0, nullptr);
    const QString result = length > 0 && message
        ? QString::fromWCharArray(message, static_cast<qsizetype>(length)).trimmed()
        : QStringLiteral("Windows error %1").arg(error);
    if (message)
        LocalFree(message);
    return result;
}

QString hresultMessage(HRESULT result)
{
    return windowsErrorMessage(static_cast<unsigned long>(result));
}

bool ConPtyApi::resolve(QString* error)
{
    QMutexLocker locker(&apiMutex);
    if (createFunction && resizeFunction && closeFunction)
        return true;

    auto functions = loadBundled();
    auto backend = ConPtyBackend::Bundled;
    if (!functions.complete()) {
        const HMODULE module = GetModuleHandleW(L"kernel32.dll");
        if (!module) {
            if (error)
                *error = windowsErrorMessage(GetLastError());
            return false;
        }
        functions = lookup(module, "CreatePseudoConsole", "ResizePseudoConsole", "ClosePseudoConsole");
        backend = ConPtyBackend::System;
    }
    if (!functions.complete()) {
        if (error)
            *error = QStringLiteral("ConPTY requires Windows 10 version 1809 or newer");
        return false;
    }

    // 仅在三个函数指针全部就绪后才发布，部分查找绝不污染全局缓存，
    // 保证后续重试不会观察到被污染的中间状态。
    createFunction = functions.create;
    resizeFunction = functions.resize;
    closeFunction = functions.close;
    resolvedBackend = backend;
    return true;
}

ConPtyBackend ConPtyApi::backend()
{
    QMutexLocker locker(&apiMutex);
    return resolvedBackend;
}

CreatePseudoConsoleFunction ConPtyApi::create()
{
    QMutexLocker locker(&apiMutex);
    return createFunction;
}

ResizePseudoConsoleFunction ConPtyApi::resize()
{
    QMutexLocker locker(&apiMutex);
    return resizeFunction;
}

ClosePseudoConsoleFunction ConPtyApi::close()
{
    QMutexLocker locker(&apiMutex);
    return closeFunction;
}

void PseudoConsoleHandle::reset(HPCON handle) noexcept
{
    if (_handle) {
        if (const auto closePseudoConsole = ConPtyApi::close())
            closePseudoConsole(_handle);
    }
    _handle = handle;
}

} // namespace NovaTerm::Windows
