#pragma once
#include "Budget.h"
#include <QDir>
#include <optional>
#include <utility>

namespace NovaTerm::Mcp {
struct TransferPath { QString root, name, absolute; };
// Pure syntax only. Fixed-handle workers perform filesystem validation.
inline std::optional<TransferPath> splitTransferPath(QString path, bool remote)
{
    if (!remote) path = QDir::fromNativeSeparators(path);
    const auto encoded = path.toUtf8();
    if (path.isEmpty() || encoded.size() > Budget::MaxFileRootPathBytes
        || QString::fromUtf8(encoded) != path || path.startsWith("//")
        || path.contains('\\') || path.endsWith('/')) return std::nullopt;
    for (const auto c : path) if (c.category() == QChar::Other_Control) return std::nullopt;
    if (remote) {
        if (!path.startsWith('/') || path.contains(':')) return std::nullopt;
    } else {
#ifdef Q_OS_WIN
        if (path.size() < 4 || !((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'))
            || path[1] != ':' || path[2] != '/' || path.mid(2).contains(':')) return std::nullopt;
        path[0] = path[0].toUpper();
#else
        if (!path.startsWith('/') || path.contains(':')) return std::nullopt;
#endif
    }
    if (QDir::cleanPath(path) != path) return std::nullopt;
    const auto slash = path.lastIndexOf('/');
    auto root = path.left(slash);
    if (root.isEmpty()) root = "/";
    else if (!remote && root.size() == 2 && root[1] == ':') root += '/';
    const auto name = path.mid(slash + 1);
    if (name.isEmpty() || name == "." || name == ".." || name.toUtf8().size() > 255) return std::nullopt;
    return TransferPath{root, name, path};
}

/** @brief 路径在输入边界赋值时解析，之后请求副本共用同一组规范路径、目录和文件名。 */
template<bool Remote>
class TransferRequestPath {
public:
    TransferRequestPath& operator=(QString path)
    {
        _parts = splitTransferPath(std::move(path), Remote).value_or(TransferPath{});
        return *this;
    }
    bool isValid() const { return !_parts.absolute.isEmpty(); }
    const QString& absolute() const { return _parts.absolute; }
    const QString& root() const { return _parts.root; }
    const QString& name() const { return _parts.name; }
private:
    TransferPath _parts;
};
using LocalTransferPath = TransferRequestPath<false>;
using RemoteTransferPath = TransferRequestPath<true>;
}
