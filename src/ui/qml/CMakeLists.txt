# NovaTerm 并行 Qt Quick / QML + HuskarUI 主程序（1:1 复刻原 UI 布局与全部业务能力）。
# 本目标独立于旧 Widgets 主程序 NovaTerm，不链接 Qt6::Widgets 或 ElaWidgetTools。

if(QT_KNOWN_POLICY_QTP0001)
    qt_policy(SET QTP0001 NEW)
endif()
if(QT_KNOWN_POLICY_QTP0004)
    qt_policy(SET QTP0004 NEW)
endif()

set(_qml_platform_sources)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND _qml_platform_sources
        ${PROJECT_SOURCE_DIR}/src/platform/linux/pty/PtySession.cpp
        ${PROJECT_SOURCE_DIR}/src/platform/linux/pty/PtySession.h
    )
elseif(WIN32)
    list(APPEND _qml_platform_sources
        ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtyApi.cpp
        ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtyApi.h
        ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtySession.cpp
        ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtySession.h
        ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/WinHandle.h
        ${PROJECT_SOURCE_DIR}/resources/novaterm.rc
    )
endif()

qt_add_executable(NovaTermQml
    ${PROJECT_SOURCE_DIR}/src/main_qml.cpp
    ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.cpp
    ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.h
    ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
    ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
    ${PROJECT_SOURCE_DIR}/src/service/HistoryRecordingBinding.cpp
    ${PROJECT_SOURCE_DIR}/src/service/HistoryRecordingBinding.h
    ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.cpp
    ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.h
    ${PROJECT_SOURCE_DIR}/src/service/ResourcePrefetch.cpp
    ${PROJECT_SOURCE_DIR}/src/service/ResourcePrefetch.h
    ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
    ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
    ${PROJECT_SOURCE_DIR}/src/service/UiThemeStore.cpp
    ${PROJECT_SOURCE_DIR}/src/service/UiThemeStore.h
    ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.cpp
    ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.h
    ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
    ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.h
    ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.h
    ${PROJECT_SOURCE_DIR}/src/renderer/font/FontManager.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/font/FontManager.h
    ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphAtlas.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphAtlas.h
    ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphCache.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphCache.h
    ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphRasterizer.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphRasterizer.h
    ${PROJECT_SOURCE_DIR}/src/renderer/scenegraph/TerminalRenderNode.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/scenegraph/TerminalRenderNode.h
    ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.cpp
    ${PROJECT_SOURCE_DIR}/src/session/SftpSession.cpp
    ${PROJECT_SOURCE_DIR}/src/session/SftpSession.h
    ${PROJECT_SOURCE_DIR}/src/session/SessionStore.cpp
    ${PROJECT_SOURCE_DIR}/src/session/SessionStore.h
    ${PROJECT_SOURCE_DIR}/src/session/SessionInputPump.cpp
    ${PROJECT_SOURCE_DIR}/src/session/SessionInputArbiter.cpp
    ${PROJECT_SOURCE_DIR}/src/session/InteractiveCommandProfile.cpp
    ${PROJECT_SOURCE_DIR}/src/session/InteractiveStreamFramer.cpp
    ${PROJECT_SOURCE_DIR}/src/session/SessionCommandCoordinator.cpp
    ${PROJECT_SOURCE_DIR}/src/session/SessionTerminalController.cpp
    ${PROJECT_SOURCE_DIR}/src/session/ShellIntegration.cpp
    ${PROJECT_SOURCE_DIR}/src/session/TerminalSession.cpp
    ${PROJECT_SOURCE_DIR}/src/session/TerminalSession.h
    ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.cpp
    ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.h
    ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.cpp
    ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.h
    ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.cpp
    ${PROJECT_SOURCE_DIR}/src/transport/SerialTransport.cpp
    ${PROJECT_SOURCE_DIR}/src/transport/TelnetTransport.cpp
    ${PROJECT_SOURCE_DIR}/src/transport/TelnetTransport.h
    ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/AppController.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/AppController.h
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/HistoryRecordingController.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/HistoryRecordingController.h
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/McpAccessController.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/McpAccessController.h
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.h
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/SerialTransferBridge.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/SerialTransferBridge.h
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/SftpPanelController.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/SftpPanelController.h
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/SystemMonitorController.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/SystemMonitorController.h
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/TerminalPaneController.cpp
    ${PROJECT_SOURCE_DIR}/src/session/SerialHighlightRules.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/TerminalPaneController.h
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/WorkspaceController.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/controllers/WorkspaceController.h
    ${PROJECT_SOURCE_DIR}/src/ui/models/HistoryCaptureModel.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/models/HistoryCaptureModel.h
    ${PROJECT_SOURCE_DIR}/src/ui/models/SessionHistoryModel.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/models/SessionHistoryModel.h
    ${PROJECT_SOURCE_DIR}/src/ui/models/SessionPermissionModel.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/models/SessionPermissionModel.h
    ${PROJECT_SOURCE_DIR}/src/ui/models/SettingsController.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/models/SettingsController.h
    ${_qml_platform_sources}
)

novaterm_add_scheme_resources(NovaTermQml)
novaterm_add_ui_theme_resources(NovaTermQml)

qt_add_resources(NovaTermQml "novaterm_app_icons"
    PREFIX "/"
    BASE "${PROJECT_SOURCE_DIR}/resources"
    FILES
        ${PROJECT_SOURCE_DIR}/resources/icons/app_logo.svg
)

# 设计令牌单例；测试按源码路径加载 QML 时以 qmlRegisterSingletonType 注册同一文件。
set_source_files_properties(Tokens.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(NovaTermQml
    URI NovaTerm.App
    VERSION 1.0
    RESOURCE_PREFIX "/"
    DEPENDENCIES
        QtQuick
    QML_FILES
        AppShell.qml
        Tokens.qml
        ElevationShadow.qml
        FocusRing.qml
        EmptyState.qml
        ToolIconButton.qml
        workspace/SessionSidebar.qml
        workspace/TerminalPane.qml
        workspace/TitleBarTabs.qml
        panels/DockDropOverlay.qml
        panels/DockPanelHeader.qml
        panels/SftpPane.qml
        panels/SerialTransferPane.qml
        panels/SystemMonitorPane.qml
        dialogs/ConnectionDialog.qml
        dialogs/SessionChoice.qml
        dialogs/LocalShellForm.qml
        dialogs/SshForm.qml
        dialogs/SerialForm.qml
        dialogs/TelnetForm.qml
        dialogs/SettingsDialog.qml
        dialogs/AboutDialog.qml
        dialogs/McpSettingsDialog.qml
        dialogs/HistoryRecordingDialog.qml
        dialogs/SystemInformationDialog.qml
        dialogs/SftpPermissionsDialog.qml
        dialogs/SerialFileTransferDialog.qml
        dialogs/ExitConfirmDialog.qml
        dialogs/HostKeyConfirmation.qml
        dialogs/ModalFrame.qml
        dialogs/ModalStack.js
        dialogs/DangerButton.qml
    SOURCES
        ControllerTypes.h
        ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.h
)

qt_add_shaders(NovaTermQml novaterm_sg_shaders
    BASE ${PROJECT_SOURCE_DIR}
    PREFIX "/shaders"
    FILES
        ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_sg.vert
        ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_sg.frag
)

target_include_directories(NovaTermQml PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/ui/terminal
)

target_compile_definitions(NovaTermQml PRIVATE
    BUILD_HUSKARUI_STATIC_LIBRARY
    # 静态 HuskarUI 模块嵌入资源根目录，发行包不依赖构建机路径。
    HUSKARUI_IMPORT_PATH="qrc:/"
    NOVATERM_VERSION="${PROJECT_VERSION}"
)

# MSVC Release (/O2) 编译 qmlcache 生成文件时，后端优化会在 Qt 头文件
# （qmetatype.h / qvariant.h / qjsengine.h）内触发 C4702，/external:W0 无法屏蔽。
target_compile_options(NovaTermQml PRIVATE
    "$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:MSVC>>:/wd4702>"
)

target_link_libraries(NovaTermQml PRIVATE
    novaterm_core
    novaterm_session_automation
    novaterm_serial_transfer
    novaterm_mcp_runtime
    novaterm_capabilities
    novaterm_history_recording
    Qt${QT_VERSION_MAJOR}::Qml
    Qt${QT_VERSION_MAJOR}::Quick
    Qt${QT_VERSION_MAJOR}::QuickControls2
    Qt${QT_VERSION_MAJOR}::Svg
    Qt${QT_VERSION_MAJOR}::GuiPrivate
    Qt${QT_VERSION_MAJOR}::Network
    Qt${QT_VERSION_MAJOR}::SerialPort
    ${NOVATERM_SECRET_SERVICE_LIBS}
    HuskarUIBasic
    HuskarUIImplPlugin
    HuskarUIBasicPlugin
    libtelnet
    ssh::ssh
    OpenSSL::Crypto
    OpenSSL::SSL
)

# 与 QWidget 版一致，历史索引仅需 SQLite，避免引入其他数据库的客户端依赖。
qt_import_plugins(NovaTermQml INCLUDE_BY_TYPE sqldrivers Qt6::QSQLiteDriverPlugin)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_target_properties(NovaTermQml PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
    target_link_libraries(NovaTermQml PRIVATE util)
elseif(APPLE)
    set_target_properties(NovaTermQml PROPERTIES
        MACOSX_BUNDLE_BUNDLE_NAME "NovaTerm QML"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.novaterm.qml"
    )
elseif(WIN32)
    target_link_libraries(NovaTermQml PRIVATE ws2_32 crypt32 user32 advapi32 cfgmgr32)
endif()

set_target_properties(NovaTermQml PROPERTIES
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
