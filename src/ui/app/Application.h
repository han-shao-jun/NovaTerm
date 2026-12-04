/**
 * @file   Application.h
 * @brief  进程级应用程序外观（单例）。
 *
 * 持有 MainWindow 并将一次性启动逻辑集中在 init() 中，使 main() 保持简洁。
 * 通过 instance() 访问。shutdown() 必须在 QApplication 析构前调用，
 * 避免 Meyers 单例延迟析构导致 Qt 全局状态已失效时触发 SIGSEGV。
 */
#pragma once
#include <QObject>
#include <QPalette>
#include <memory>
namespace NovaTerm::Recording { class HistoryService; }
namespace NovaTerm::Resources { class ResourceSharingService; }

class MainWindow;
namespace NovaTerm { class HistoryCompressionService; }
namespace NovaTerm::Mcp { class Service; }

/**
 * @brief 进程级应用程序外观（单例）。
 *
 * 持有 MainWindow 并集中一次性启动逻辑，使 main() 保持简洁。
 */
class Application : public QObject
{
    Q_OBJECT
public:
    /**
     * @brief 获取单例实例。
     * @return Application 单例引用。
     */
    static Application& instance();
    ~Application() override;

    /**
     * @brief 一次性启动：初始化 ElaApplication，加载翻译，构建 MainWindow。
     * @note 在显示窗口之前调用，仅调用一次。
     */
    void init();

    /**
     * @brief 获取所持有的主窗口。
     * @return 主窗口引用（仅在 init() 之后有效）。
     */
    MainWindow& mainWindow() { return *_mainWindow; }
    [[nodiscard]] NovaTerm::Mcp::Service* mcpService() const { return _mcpService.get(); }
    [[nodiscard]] NovaTerm::Recording::HistoryService* historyRecording() const { return _historyRecording.get(); }
    [[nodiscard]] std::shared_ptr<NovaTerm::Resources::ResourceSharingService> resourceSharing() const { return _resourceSharing; }

    /** @brief 构建与当前深/浅应用主题匹配的完整 16 角色调色板（与终端配色严格分离）。 */
    [[nodiscard]] static QPalette makePalette(bool darkMode);

    /**
     * @brief 在 QApplication 仍存活时主动销毁 MainWindow。
     *
     * 必须在 main() 中 a.exec() 返回后、QApplication 析构前调用。
     *
     * 根因：Application 是函数内 static 单例（Meyers 单例），它通过
     * unique_ptr 持有 MainWindow，默认要到进程 atexit 阶段才析构 —— 那时
     * 栈上的 QApplication 早已析构。MainWindow 的子 widget 链在此时析构会
     * 触发 destroyed 信号并访问已失效的 Qt 全局状态（platform plugin /
     * eTheme 单例等），导致退出时 SIGSEGV。提前 reset 可让窗口在
     * QApplication 生命周期内安全销毁。
     */
    void shutdown();

private:
    Application() = default;
    std::shared_ptr<NovaTerm::HistoryCompressionService> _historyRuntime;
    std::unique_ptr<NovaTerm::Recording::HistoryService> _historyRecording;
    std::shared_ptr<NovaTerm::Resources::ResourceSharingService> _resourceSharing;
    std::unique_ptr<MainWindow> _mainWindow;
    std::unique_ptr<NovaTerm::Mcp::Service> _mcpService;
};
