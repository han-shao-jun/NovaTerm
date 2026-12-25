#include "ConfigManager.h"
#include "TerminalSchemeStore.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QDebug>
#include <QSaveFile>

#include <cmath>

namespace {

constexpr qint64 MaximumConfigFileSize = 1024 * 1024;
constexpr qsizetype MaximumDockStateTextSize = 256 * 1024;
constexpr auto ConfigFileName = "novaterm.json";

// 用户级配置路径。创建失败仍保留目标路径，让 save() 正确报告写入失败。
QString userConfigFilePath()
{
    QString base = QStandardPaths::writableLocation(
        QStandardPaths::GenericConfigLocation);
    if (base.isEmpty())
        base = QDir::homePath() + QStringLiteral("/.config");
    QDir directory(QDir(base).filePath(QStringLiteral("NovaTerm")));
    if (!directory.mkpath(QStringLiteral(".")))
        qWarning() << "无法创建用户配置目录：" << directory.path();
    return directory.filePath(QString::fromUtf8(ConfigFileName));
}

bool validateKnownValueTypes(const QJsonObject& schema,
                             QJsonObject& target)
{
    bool repaired = false;
    for (auto it = schema.constBegin(); it != schema.constEnd(); ++it) {
        if (!target.contains(it.key()))
            continue;

        const QJsonValue expected = it.value();
        const QJsonValue actual = target.value(it.key());
        // 配色引用允许单个名称或终端自身深浅分类的 light/dark 名称对。
        if (it.key() == QStringLiteral("colorScheme") && actual.isObject()) {
            auto pair = actual.toObject();
            for (const auto& key : {QStringLiteral("light"), QStringLiteral("dark")}) {
                if (!pair.value(key).isString() || pair.value(key).toString().isEmpty()) {
                    pair[key] = key == QStringLiteral("light")
                        ? QStringLiteral("One Half Light") : QStringLiteral("Campbell");
                    repaired = true;
                }
            }
            target[it.key()] = pair;
            continue;
        }
        if (expected.isObject() && actual.isObject()) {
            QJsonObject child = actual.toObject();
            repaired |= validateKnownValueTypes(expected.toObject(), child);
            target[it.key()] = child;
            continue;
        }

        if (expected.isArray() && actual.isArray()) {
            const QJsonArray expectedArray = expected.toArray();
            const QJsonArray actualArray = actual.toArray();
            // 空的默认数组代表变长集合；方案字段由配色服务逐项校验。
            if (expectedArray.isEmpty())
                continue;
            bool arrayValid = expectedArray.size() == actualArray.size();
            for (qsizetype index = 0;
                 arrayValid && index < expectedArray.size(); ++index) {
                arrayValid = expectedArray.at(index).type()
                    == actualArray.at(index).type();
            }
            if (!arrayValid) {
                target[it.key()] = expected;
                repaired = true;
            }
            continue;
        }

        // 已知字段必须与默认配置具有相同 JSON 类型，避免字符串被宽松
        // 转换成数字或布尔值后产生不可预期的窗口和终端参数。
        if (expected.type() != actual.type()) {
            target[it.key()] = expected;
            repaired = true;
        }
    }
    return repaired;
}

bool repairIntegerRange(QJsonObject& object, const QString& key,
                        int minimum, int maximum, int defaultValue)
{
    const double number = object.value(key).toDouble();
    if (std::isfinite(number) && std::floor(number) == number
        && number >= minimum && number <= maximum) {
        return false;
    }

    object[key] = defaultValue;
    return true;
}

bool validateKnownValueRanges(QJsonObject& root,
                              const QJsonObject& defaults)
{
    bool repaired = false;

    QJsonObject ui = root.value(QStringLiteral("ui")).toObject();
    const QJsonObject defaultUi = defaults.value(
        QStringLiteral("ui")).toObject();
    const QString language = ui.value(QStringLiteral("language")).toString();
    if (language != QStringLiteral("en")
        && language != QStringLiteral("zh_CN")) {
        ui[QStringLiteral("language")] = defaultUi.value(
            QStringLiteral("language"));
        repaired = true;
    }
    const QString theme = ui.value(QStringLiteral("theme")).toString();
    if (theme != QStringLiteral("auto")
        && theme != QStringLiteral("light")
        && theme != QStringLiteral("dark")) {
        ui[QStringLiteral("theme")] = defaultUi.value(
            QStringLiteral("theme"));
        repaired = true;
    }
    root[QStringLiteral("ui")] = ui;

    QJsonObject terminal = root.value(QStringLiteral("terminal")).toObject();
    const QJsonObject defaultTerminal = defaults.value(
        QStringLiteral("terminal")).toObject();
    const QString appearance = terminal.value(QStringLiteral("appearance")).toString();
    if (appearance != QStringLiteral("dark") && appearance != QStringLiteral("light")) {
        terminal[QStringLiteral("appearance")] = QStringLiteral("dark");
        repaired = true;
    }
    repaired |= repairIntegerRange(
        terminal, QStringLiteral("fontSize"), 6, 96,
        defaultTerminal.value(QStringLiteral("fontSize")).toInt());
    if (terminal.value(QStringLiteral("fontFamily")).toString().trimmed()
        .isEmpty()) {
        terminal[QStringLiteral("fontFamily")] = defaultTerminal.value(
            QStringLiteral("fontFamily"));
        repaired = true;
    }
    root[QStringLiteral("terminal")] = terminal;

    QJsonObject window = root.value(QStringLiteral("window")).toObject();
    const QJsonObject defaultWindow = defaults.value(
        QStringLiteral("window")).toObject();
    repaired |= repairIntegerRange(
        window, QStringLiteral("width"), 640, 16384,
        defaultWindow.value(QStringLiteral("width")).toInt());
    repaired |= repairIntegerRange(
        window, QStringLiteral("height"), 480, 16384,
        defaultWindow.value(QStringLiteral("height")).toInt());
    repaired |= repairIntegerRange(
        window, QStringLiteral("sessionPanelExpandedWidth"), 190, 4096,
        defaultWindow.value(
            QStringLiteral("sessionPanelExpandedWidth")).toInt());
    repaired |= repairIntegerRange(
        window, QStringLiteral("leftDockExpandedWidth"), 200, 560,
        defaultWindow.value(QStringLiteral("leftDockExpandedWidth")).toInt());
    repaired |= repairIntegerRange(
        window, QStringLiteral("rightDockExpandedWidth"), 200, 560,
        defaultWindow.value(QStringLiteral("rightDockExpandedWidth")).toInt());
    repaired |= repairIntegerRange(
        window, QStringLiteral("topDockExpandedHeight"), 140, 420,
        defaultWindow.value(QStringLiteral("topDockExpandedHeight")).toInt());
    repaired |= repairIntegerRange(
        window, QStringLiteral("bottomDockExpandedHeight"), 140, 420,
        defaultWindow.value(QStringLiteral("bottomDockExpandedHeight")).toInt());
    for (const auto& areaKey : {QStringLiteral("sftpDockArea"), QStringLiteral("systemMonitorDockArea")}) {
        const QString area = window.value(areaKey).toString();
        if (area != QStringLiteral("left") && area != QStringLiteral("right")
            && area != QStringLiteral("top") && area != QStringLiteral("bottom")) {
            window[areaKey] = defaultWindow.value(areaKey);
            repaired = true;
        }
    }
    if (window.value(QStringLiteral("dockState")).toString().size()
        > MaximumDockStateTextSize) {
        window[QStringLiteral("dockState")] = QString{};
        repaired = true;
    }
    root[QStringLiteral("window")] = window;

    QJsonObject monitor = root.value(QStringLiteral("monitor")).toObject();
    const QJsonObject defaultMonitor = defaults.value(
        QStringLiteral("monitor")).toObject();
    const int fastIntervalMs = monitor.value(
        QStringLiteral("fastIntervalMs")).toInt();
    if (fastIntervalMs != 1000 && fastIntervalMs != 2000) {
        monitor[QStringLiteral("fastIntervalMs")] = defaultMonitor.value(
            QStringLiteral("fastIntervalMs"));
        repaired = true;
    }
    root[QStringLiteral("monitor")] = monitor;

    return repaired;
}

} // namespace

ConfigManager& ConfigManager::instance()
{
    static ConfigManager mgr;
    return mgr;
}

QStringList ConfigManager::splitPath(const QString& path)
{
    return path.split('.', Qt::SkipEmptyParts);
}

QJsonValue ConfigManager::valueAt(const QString& path) const
{
    const QStringList keys = splitPath(path);
    QJsonValue cur = _root;
    for (const QString& key : keys) {
        if (!cur.isObject())
            return QJsonValue::Undefined;
        cur = cur[key];
    }
    return cur;
}

// 辅助函数：递归确保嵌套对象路径存在，然后设置叶子节点的值。
// 返回修改后的对象（按值返回 —— QJsonObject 为隐式共享 / CoW）。
static QJsonObject setNested(QJsonObject obj, const QStringList& keys, int depth,
                              const QVariant& value)
{
    if (depth >= keys.size())
        return obj;

    const QString& k = keys[depth];
    if (depth == keys.size() - 1) {
        // 叶子节点 —— 设置值
        obj[k] = QJsonValue::fromVariant(value);
    } else {
        // 中间节点 —— 确保对象存在，递归处理
        QJsonObject child = obj[k].toObject();  // 缺失或非对象时返回空 {}
        child = setNested(child, keys, depth + 1, value);
        obj[k] = child;
    }
    return obj;
}

void ConfigManager::setValueAt(const QString& path, const QVariant& value)
{
    const QStringList keys = splitPath(path);
    if (keys.isEmpty())
        return;
    _root = setNested(_root, keys, 0, value);
}

void ConfigManager::applyDefaults(const QJsonObject& def, QJsonObject& target)
{
    for (auto it = def.begin(); it != def.end(); ++it) {
        if (!target.contains(it.key())) {
            // 键缺失 — 从默认值填充
            target[it.key()] = it.value();
        } else if (it.value().isObject() && target[it.key()].isObject()) {
            // 递归处理嵌套对象
            QJsonObject sub = target[it.key()].toObject();
            applyDefaults(it.value().toObject(), sub);
            target[it.key()] = sub;
        }
        // 否则已有非对象值 — 保留不变
    }
}

QJsonObject ConfigManager::defaults()
{
    return QJsonObject{
        {"ui", QJsonObject{
            {"language", "zh_CN"},
            {"theme", "auto"},
            {"lightUiThemeId", "snow"},
            {"darkUiThemeId", "midnight"},
            {"accentMode", "theme"},
            {"customAccent", "221.2 83.2% 53.3%"},
            {"animation", true}
        }},
        {"terminal", QJsonObject{
            {"fontFamily", "Cascadia Code"},
            {"fontSize", 12},
            {"appearance", "dark"},
            {"colorScheme", "Campbell"},
            // OSC 52 读取查询默认关闭：应答等于允许远端程序读走本机剪贴板。
            {"osc52ClipboardRead", false},
            {"copyOnDoubleClick", true},
            {"historyCompression", QJsonObject{{"enabled", false}}}
        }},
        {"schemes", QJsonArray{}},
        {"mcp", QJsonObject{
            // 默认仅回环；局域网访问必须由用户在 MCP 设置中显式开启并选择地址。
            {"lanAccess", false},
            {"listenAddress", "127.0.0.1"}
        }},
        {"monitor", QJsonObject{
            {"fastIntervalMs", 2000}
        }},
        {"window", QJsonObject{
            {"width", 1280},
            {"height", 800},
            {"maximized", false},
            {"confirmExit", true},
            {"dockState", ""},
            {"sessionPanelCollapsed", false},
            {"sessionPanelExpandedWidth", 260},
            {"sftpPanelVisible", true},
            {"systemMonitorPanelVisible", true},
            {"sftpPanelCollapsed", false},
            {"systemMonitorPanelCollapsed", false},
            {"sftpDockArea", "left"},
            {"systemMonitorDockArea", "right"},
            {"leftDockExpandedWidth", 260},
            {"rightDockExpandedWidth", 290},
            {"topDockExpandedHeight", 220},
            {"bottomDockExpandedHeight", 220}
        }}
    };
}

void ConfigManager::load(const QString& filePath)
{
    if (_loaded)
        return;
    _loaded = true;

    // 用户目录独立初始化，不读取或迁移程序目录中的旧配置。
    _filePath = filePath.isEmpty() ? userConfigFilePath() : filePath;

    QFile file(_filePath);
    if (file.open(QIODevice::ReadOnly)) {
        QByteArray raw;
        if (file.size() <= MaximumConfigFileSize)
            raw = file.readAll();
        file.close();

        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
        if (!raw.isEmpty() && err.error == QJsonParseError::NoError
            && doc.isObject()) {
            _root = doc.object();
            qDebug() << "配置已加载：" << _filePath;
        } else {
            qWarning() << "配置文件为空、过大或解析失败："
                       << err.errorString() << "— 使用默认值";
            _root = QJsonObject{};
        }
    } else {
        qDebug() << "未找到配置文件 — 使用默认值创建";
        _root = QJsonObject{};
    }

    // 先修复已知字段的类型，再填充缺失字段并校验关键取值范围。
    // 未识别的扩展字段原样保留，兼顾向前兼容与损坏配置恢复。
    TerminalSchemeStore::migrate(_root);
    // 历史不再按固定行数淘汰，移除旧键，避免旧配置重新启用行数上限。
    if (_root.value(QStringLiteral("terminal")).isObject()) {
        auto terminal = _root.value(QStringLiteral("terminal")).toObject();
        terminal.remove(QStringLiteral("scrollbackLines"));
        _root[QStringLiteral("terminal")] = terminal;
    }
    const QJsonObject def = defaults();
    bool repaired = validateKnownValueTypes(def, _root);
    applyDefaults(def, _root);
    repaired |= validateKnownValueRanges(_root, def);
    if (repaired)
        qWarning() << "配置包含无效字段，已使用安全默认值修复";
    save();
}

bool ConfigManager::save()
{
    TerminalSchemeStore::materialize(_root);
    if (_filePath.isEmpty())
        return true;

    // QSaveFile 先写临时文件再原子替换，避免断电或异常退出留下半个 JSON。
    QSaveFile file(_filePath);
    if (file.open(QIODevice::WriteOnly)) {
        const QByteArray data = QJsonDocument(_root).toJson(
            QJsonDocument::Indented);
        if (file.write(data) != data.size() || !file.commit()) {
            qWarning() << "提交配置失败：" << _filePath;
            return false;
        }
    } else {
        qWarning() << "写入配置失败：" << _filePath;
        return false;
    }
    return true;
}

void ConfigManager::set(const QString& path, const QVariant& value)
{
    instance().setValueAt(path, value);
    instance().save();
    emit instance().configChanged(path);
}

bool ConfigManager::setValues(const QVariantMap& values)
{
    ConfigManager& manager = instance();
    const QJsonObject previous = manager._root;
    for (auto it = values.constBegin(); it != values.constEnd(); ++it)
        manager.setValueAt(it.key(), it.value());

    // 一组相关状态只落盘一次，保证关闭时保存的窗口和面板布局相互一致。
    if (!manager.save()) {
        manager._root = previous;
        return false;
    }
    for (auto it = values.constBegin(); it != values.constEnd(); ++it)
        emit manager.configChanged(it.key());
    return true;
}
