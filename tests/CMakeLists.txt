# NovaTerm 测试、人工检查与性能基准目标。
# 本文件由根 CMakeLists.txt 通过 add_subdirectory(tests) 引入。

if(WIN32)
    set(_novaterm_clink_src_dir
        "${PROJECT_SOURCE_DIR}/third_party/clink.1.9.27.83514e"
    )
endif()

option(NOVATERM_BUILD_BENCHMARKS "Build NovaTerm performance baseline tools" ON)
option(NOVATERM_RUN_GPU_ACCEPTANCE_TESTS
    "Register hardware-dependent GPU acceptance benchmarks with CTest" OFF)

set(NOVATERM_P5_RENDERER_SOURCES
    ${PROJECT_SOURCE_DIR}/src/renderer/font/FontManager.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphAtlas.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphCache.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphRasterizer.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/gpu/BufferBudget.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/gpu/MaterialBatcher.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/gpu/RendererCapabilities.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/gpu/RowSlotMap.cpp
)

if(BUILD_TESTING)
add_subdirectory(history)
add_subdirectory(recording)
add_subdirectory(historysearch)
include(mcp/History.cmake)
add_subdirectory(evidence)
add_subdirectory(resources)
    qt_add_executable(novaterm_mcp_local_file_io_tests mcp/LocalFileAccessTests.cpp)
    target_link_libraries(novaterm_mcp_local_file_io_tests PRIVATE novaterm_mcp_file_io Qt6::Test)
    set_target_properties(novaterm_mcp_local_file_io_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_local_file_io_tests COMMAND novaterm_mcp_local_file_io_tests)
    set_tests_properties(novaterm_mcp_local_file_io_tests PROPERTIES LABELS "mcp;p8;security" TIMEOUT 30)
    qt_add_executable(novaterm_mcp_serial_file_source_tests mcp/SerialFileSourceTests.cpp)
    target_link_libraries(novaterm_mcp_serial_file_source_tests PRIVATE novaterm_mcp_file_io novaterm_serial_transfer Qt6::Test)
    set_target_properties(novaterm_mcp_serial_file_source_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_serial_file_source_tests COMMAND novaterm_mcp_serial_file_source_tests)
    set_tests_properties(novaterm_mcp_serial_file_source_tests PROPERTIES LABELS "mcp;p8;serial;filetransfer;security" TIMEOUT 60)
    # 测试以 QT_QPA_PLATFORM=offscreen 运行，而 windeployqt 只部署 qwindows，
    # 这里把 offscreen 平台插件复制到 bin/platforms，避免"no Qt platform plugin"。
    if(WIN32 AND TARGET Qt${QT_VERSION_MAJOR}::QOffscreenIntegrationPlugin)
        add_custom_target(novaterm_deploy_offscreen_plugin ALL
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "${CMAKE_BINARY_DIR}/bin/platforms"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:Qt${QT_VERSION_MAJOR}::QOffscreenIntegrationPlugin>"
                "${CMAKE_BINARY_DIR}/bin/platforms/"
            COMMENT "Deploying qoffscreen platform plugin for tests"
            VERBATIM
        )
    endif()

    # 提供一个输出更完整的统一测试入口：
    #   cmake --build <build-dir> --target check
    # 多配置生成器（Visual Studio、Ninja Multi-Config）需要显式传递配置。
    set(_novaterm_ctest_config_args)
    if(CMAKE_CONFIGURATION_TYPES)
        list(APPEND _novaterm_ctest_config_args --build-config $<CONFIG>)
    endif()

    add_custom_target(check
        COMMAND ${CMAKE_CTEST_COMMAND}
            --test-dir "${CMAKE_BINARY_DIR}"
            ${_novaterm_ctest_config_args}
            --output-on-failure
            --verbose
            --progress
        USES_TERMINAL
        COMMENT "Running NovaTerm tests with detailed CTest output"
    )
    add_dependencies(check novaterm_mcp_serial_file_source_tests novaterm_mcp_local_file_io_tests novaterm_history_contracts_tests novaterm_history_authorization_tests
        novaterm_history_search_tests novaterm_evidence_tests)

    add_subdirectory(filetransfer)

    qt_add_executable(novaterm_capabilities_tests capabilities/CapabilityRuntimeTests.cpp)
    target_link_libraries(novaterm_capabilities_tests PRIVATE novaterm_capabilities Qt6::Test)
    set_target_properties(novaterm_capabilities_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_capabilities_tests COMMAND novaterm_capabilities_tests)
    set_tests_properties(novaterm_capabilities_tests PROPERTIES LABELS "capabilities;mcp;p8" TIMEOUT 30)
    add_dependencies(check novaterm_capabilities_tests)



    # 契约与解码边界：目录 fixture、参数接受/拒绝集合、强类型 ID 与错误映射。
    qt_add_executable(novaterm_mcp_clear_operations_tests mcp/ClearOperationsTests.cpp)
    target_link_libraries(novaterm_mcp_clear_operations_tests PRIVATE novaterm_mcp_application Qt6::Test)
    set_target_properties(novaterm_mcp_clear_operations_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_clear_operations_tests COMMAND novaterm_mcp_clear_operations_tests)
    set_tests_properties(novaterm_mcp_clear_operations_tests PROPERTIES LABELS "mcp;p8;security" TIMEOUT 30)
    add_dependencies(check novaterm_mcp_clear_operations_tests)

    qt_add_executable(novaterm_mcp_contracts_tests mcp/ContractsTests.cpp)
    target_link_libraries(novaterm_mcp_contracts_tests PRIVATE
        novaterm_mcp_protocol novaterm_capabilities Qt6::Test)
    target_compile_definitions(novaterm_mcp_contracts_tests PRIVATE
        NOVATERM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    set_target_properties(novaterm_mcp_contracts_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_contracts_tests COMMAND novaterm_mcp_contracts_tests)
    set_tests_properties(novaterm_mcp_contracts_tests PROPERTIES
        LABELS "mcp;p8;contracts" TIMEOUT 30)
    add_dependencies(check novaterm_mcp_contracts_tests)

    # 授权事务：绑定/版本拒绝、级联规则、重连语义与版本推进（纯应用层，无 Session）。
    qt_add_executable(novaterm_mcp_authorization_tests mcp/AuthorizationTests.cpp)
    target_link_libraries(novaterm_mcp_authorization_tests PRIVATE
        novaterm_mcp_application Qt6::Test)
    set_target_properties(novaterm_mcp_authorization_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_authorization_tests COMMAND novaterm_mcp_authorization_tests)
    set_tests_properties(novaterm_mcp_authorization_tests PROPERTIES
        LABELS "mcp;p8;security" TIMEOUT 30)
    add_dependencies(check novaterm_mcp_authorization_tests)

    # 只读应用用例只通过值契约/假端口测试，不链接 Session、HTTP 或 Widgets。
    qt_add_executable(novaterm_mcp_read_use_cases_tests mcp/ReadUseCasesTests.cpp)
    target_link_libraries(novaterm_mcp_read_use_cases_tests PRIVATE
        novaterm_mcp_application Qt6::Test)
    set_target_properties(novaterm_mcp_read_use_cases_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_read_use_cases_tests COMMAND novaterm_mcp_read_use_cases_tests)
    set_tests_properties(novaterm_mcp_read_use_cases_tests PROPERTIES
        LABELS "mcp;p8" TIMEOUT 30)
    add_dependencies(check novaterm_mcp_read_use_cases_tests)

    qt_add_executable(novaterm_mcp_observation_state_tests mcp/ObservationStateTests.cpp)
    target_link_libraries(novaterm_mcp_observation_state_tests PRIVATE novaterm_mcp_application Qt6::Test)
    set_target_properties(novaterm_mcp_observation_state_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_observation_state_tests COMMAND novaterm_mcp_observation_state_tests)
    set_tests_properties(novaterm_mcp_observation_state_tests PROPERTIES LABELS "mcp;p8" TIMEOUT 30)
    add_dependencies(check novaterm_mcp_observation_state_tests)

    qt_add_executable(novaterm_mcp_wire_tests mcp/WireSessionTests.cpp)
    target_link_libraries(novaterm_mcp_wire_tests PRIVATE novaterm_mcp_protocol Qt6::Test)
    set_target_properties(novaterm_mcp_wire_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_wire_tests COMMAND novaterm_mcp_wire_tests)
    set_tests_properties(novaterm_mcp_wire_tests PROPERTIES LABELS "mcp;p8" TIMEOUT 30)
    qt_add_executable(novaterm_mcp_http_tests mcp/HttpMcpServerTests.cpp)
    target_link_libraries(novaterm_mcp_http_tests PRIVATE novaterm_mcp_http Qt6::Test)
    set_target_properties(novaterm_mcp_http_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_http_tests COMMAND novaterm_mcp_http_tests)
    set_tests_properties(novaterm_mcp_http_tests PROPERTIES LABELS "mcp;p8;http" TIMEOUT 60)
    qt_add_executable(novaterm_mcp_endpoint_tests mcp/HttpMcpEndpointTests.cpp)
    target_link_libraries(novaterm_mcp_endpoint_tests PRIVATE novaterm_mcp_http Qt6::Test)
    set_target_properties(novaterm_mcp_endpoint_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_endpoint_tests COMMAND novaterm_mcp_endpoint_tests)
    set_tests_properties(novaterm_mcp_endpoint_tests PROPERTIES LABELS "mcp;p8;http" TIMEOUT 60)
    add_dependencies(check novaterm_mcp_wire_tests novaterm_mcp_http_tests novaterm_mcp_endpoint_tests)

    find_package(Qt${QT_VERSION_MAJOR} 6.8 REQUIRED COMPONENTS Test)

    qt_add_executable(novaterm_mcp_tests
        mcp/McpTests.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/McpSettingsDialog.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/McpSettingsDialog.h
        ${PROJECT_SOURCE_DIR}/src/ui/models/SessionPermissionModel.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/models/SessionPermissionModel.h
        ${PROJECT_SOURCE_DIR}/src/ui/models/SettingsController.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/models/SettingsController.h
        ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
        ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.cpp
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.h
        ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
        ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
        ${PROJECT_SOURCE_DIR}/src/session/TerminalSession.cpp
        ${PROJECT_SOURCE_DIR}/src/session/TerminalSession.h
        ${PROJECT_SOURCE_DIR}/src/session/SftpSession.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SftpSession.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionInputPump.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionInputPump.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionInputArbiter.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionInputArbiter.h
        ${PROJECT_SOURCE_DIR}/src/session/InteractiveCommandProfile.cpp
        ${PROJECT_SOURCE_DIR}/src/session/InteractiveCommandProfile.h
        ${PROJECT_SOURCE_DIR}/src/session/InteractiveStreamFramer.cpp
        ${PROJECT_SOURCE_DIR}/src/session/InteractiveStreamFramer.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionCommandCoordinator.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionCommandCoordinator.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionTerminalController.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionTerminalController.h
        ${PROJECT_SOURCE_DIR}/src/session/ShellIntegration.cpp
        ${PROJECT_SOURCE_DIR}/src/session/ShellIntegration.h
        ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.h
        ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
        # performance_check.py 需要在同轮负载里同时观测终端吞吐与 CPU 帧时间，
        # 因此把渲染器编进本测试目标。渲染器只在 --perf-* 夹具路径上被实例化，
        # 常规 QTest 路径不创建窗口，ctest 仍可保持 QT_QPA_PLATFORM=offscreen。
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.h
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.h
        ${NOVATERM_P5_RENDERER_SOURCES}
    )
    target_include_directories(novaterm_mcp_tests PRIVATE
        ${PROJECT_SOURCE_DIR}/src
        "${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui")
    qt_add_shaders(novaterm_mcp_tests
        novaterm_mcp_tests_shaders
        BASE ${PROJECT_SOURCE_DIR}
        PREFIX "/shaders"
        FILES
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
    )
    target_link_libraries(novaterm_mcp_tests PRIVATE novaterm_mcp_runtime Qt6::Test Qt6::Gui Qt6::Widgets Qt6::Network ElaWidgetTools
        ssh::ssh OpenSSL::Crypto OpenSSL::SSL ${NOVATERM_SECRET_SERVICE_LIBS})
    if(WIN32)
        target_link_libraries(novaterm_mcp_tests PRIVATE ws2_32 crypt32 advapi32)
    endif()
    set_target_properties(novaterm_mcp_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_tests COMMAND novaterm_mcp_tests)
    set_tests_properties(novaterm_mcp_tests PROPERTIES LABELS "mcp;p8" TIMEOUT 180
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_dependencies(check novaterm_mcp_tests)

    # Reuse only Session/transport/credential sources; no renderer, UI or live services.
    get_target_property(_mcp_test_sources novaterm_mcp_tests SOURCES)
    set(_mcp_access_sources)
    foreach(_mcp_source IN LISTS _mcp_test_sources)
        if(_mcp_source MATCHES "[/\\\\]src[/\\\\](session|transport|credential)[/\\\\]")
            list(APPEND _mcp_access_sources "${_mcp_source}")
        endif()
    endforeach()
    qt_add_executable(novaterm_mcp_access_interaction_tests
        mcp/McpAccessInteractionTests.cpp ${_mcp_access_sources})
    target_include_directories(novaterm_mcp_access_interaction_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(novaterm_mcp_access_interaction_tests PRIVATE novaterm_mcp_runtime
        Qt6::Test Qt6::Gui Qt6::Widgets ssh::ssh OpenSSL::Crypto OpenSSL::SSL ${NOVATERM_SECRET_SERVICE_LIBS})
    if(WIN32)
        target_link_libraries(novaterm_mcp_access_interaction_tests PRIVATE ws2_32 crypt32 advapi32)
    endif()
    set_target_properties(novaterm_mcp_access_interaction_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_mcp_access_interaction_tests COMMAND novaterm_mcp_access_interaction_tests)
    set_tests_properties(novaterm_mcp_access_interaction_tests PROPERTIES LABELS "mcp;p8;security" TIMEOUT 30)
    add_dependencies(check novaterm_mcp_access_interaction_tests)

    qt_add_executable(novaterm_upload_confirmations_tests
        mcp/UploadConfirmationsTests.cpp
        ${PROJECT_SOURCE_DIR}/src/mcp/UploadConfirmations.cpp)
    target_link_libraries(novaterm_upload_confirmations_tests PRIVATE novaterm_mcp_protocol Qt6::Test)
    set_target_properties(novaterm_upload_confirmations_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_upload_confirmations_tests COMMAND novaterm_upload_confirmations_tests)
    set_tests_properties(novaterm_upload_confirmations_tests PROPERTIES LABELS "mcp;p8" TIMEOUT 30)
    add_dependencies(check novaterm_upload_confirmations_tests)

    foreach(_workflow_test IN ITEMS text_wait terminal_tasks file_transfers serial_file_transfers)
        if(_workflow_test STREQUAL "text_wait")
            set(_workflow_source mcp/TextWaitTests.cpp)
        elseif(_workflow_test STREQUAL "file_transfers")
            set(_workflow_source mcp/FileTransfersTests.cpp)
        elseif(_workflow_test STREQUAL "serial_file_transfers")
            set(_workflow_source mcp/SerialFileTransfersTests.cpp)
        else()
            set(_workflow_source mcp/TerminalTaskTests.cpp)
        endif()
        qt_add_executable(novaterm_mcp_${_workflow_test}_tests ${_workflow_source} ${_mcp_access_sources})
        target_include_directories(novaterm_mcp_${_workflow_test}_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
        target_link_libraries(novaterm_mcp_${_workflow_test}_tests PRIVATE novaterm_mcp_runtime
            Qt6::Test Qt6::Gui Qt6::Widgets ssh::ssh OpenSSL::Crypto OpenSSL::SSL ${NOVATERM_SECRET_SERVICE_LIBS})
        if(WIN32)
            target_link_libraries(novaterm_mcp_${_workflow_test}_tests PRIVATE ws2_32 crypt32 advapi32)
        endif()
        set_target_properties(novaterm_mcp_${_workflow_test}_tests PROPERTIES WIN32_EXECUTABLE FALSE)
        add_test(NAME novaterm_mcp_${_workflow_test}_tests COMMAND novaterm_mcp_${_workflow_test}_tests)
        set_tests_properties(novaterm_mcp_${_workflow_test}_tests PROPERTIES LABELS "mcp;p8" TIMEOUT 30
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        add_dependencies(check novaterm_mcp_${_workflow_test}_tests)
    endforeach()

    qt_add_executable(novaterm_sftp_session_safety_tests
        mcp/SftpSessionSafetyTests.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SftpSession.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SftpSession.h)
    target_include_directories(novaterm_sftp_session_safety_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(novaterm_sftp_session_safety_tests PRIVATE
        novaterm_core Qt6::Core Qt6::Gui Qt6::SerialPort Qt6::Test ssh::ssh OpenSSL::Crypto OpenSSL::SSL)
    set_target_properties(novaterm_sftp_session_safety_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_sftp_session_safety_tests COMMAND novaterm_sftp_session_safety_tests)
    set_tests_properties(novaterm_sftp_session_safety_tests PROPERTIES LABELS "mcp;p8;security" TIMEOUT 30)

    if(WIN32)
        target_link_libraries(novaterm_sftp_session_safety_tests PRIVATE ws2_32 crypt32)
    endif()
    add_dependencies(check novaterm_sftp_session_safety_tests)

    add_executable(novaterm_core_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/core/TerminalCoreTests.cpp
    )
    target_link_libraries(novaterm_core_tests
        PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Test
    )
    # KeyMapper.h 在 VTAdapter 边界暴露 VTermKey/VTermModifier；该测试直接
    # 验证到 libvterm 键码的映射，故需要 libvterm 头目录（仅测试目标可见，
    # 不改变生产分层）。
    target_include_directories(novaterm_core_tests
        PRIVATE ${PROJECT_SOURCE_DIR}/third_party/libvterm-0.3.3/include)
    add_test(NAME novaterm_core_tests COMMAND novaterm_core_tests)
    set_tests_properties(novaterm_core_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "unit;core"
        TIMEOUT 60
    )
    add_dependencies(check novaterm_core_tests)

    # 常见终端操作用例（参考 esctest2 / vttest 覆盖面）。
    add_executable(novaterm_terminal_ops_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/core/TerminalOpsTests.cpp
    )
    target_link_libraries(novaterm_terminal_ops_tests
        PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Test
    )
    add_test(NAME novaterm_terminal_ops_tests COMMAND novaterm_terminal_ops_tests)
    set_tests_properties(novaterm_terminal_ops_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "unit;core;conformance"
        TIMEOUT 60
    )
    add_dependencies(check novaterm_terminal_ops_tests)

    add_executable(novaterm_scrollback_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/core/ScrollbackTests.cpp
    )
    target_link_libraries(novaterm_scrollback_tests
        PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Test
    )
    add_test(NAME novaterm_scrollback_tests COMMAND novaterm_scrollback_tests)
    set_tests_properties(novaterm_scrollback_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "unit;core;scrollback"
        TIMEOUT 60
    )
    add_dependencies(check novaterm_scrollback_tests)

    qt_add_executable(novaterm_session_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/session/SessionTests.cpp
        ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.cpp
        ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.h
        ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.cpp
        ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.h
        ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.cpp
        ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionInputPump.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionInputPump.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionInputArbiter.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionInputArbiter.h
        ${PROJECT_SOURCE_DIR}/src/session/InteractiveCommandProfile.cpp
        ${PROJECT_SOURCE_DIR}/src/session/InteractiveCommandProfile.h
        ${PROJECT_SOURCE_DIR}/src/session/InteractiveStreamFramer.cpp
        ${PROJECT_SOURCE_DIR}/src/session/InteractiveStreamFramer.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionCommandCoordinator.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionCommandCoordinator.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionTerminalController.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionTerminalController.h
        ${PROJECT_SOURCE_DIR}/src/session/ShellIntegration.cpp
        ${PROJECT_SOURCE_DIR}/src/session/ShellIntegration.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionStore.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionStore.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionTypes.h
        ${PROJECT_SOURCE_DIR}/src/session/TerminalSession.cpp
        ${PROJECT_SOURCE_DIR}/src/session/TerminalSession.h
        ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
    )
    target_include_directories(novaterm_session_tests
        PRIVATE ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(novaterm_session_tests
        PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::Test
            ${NOVATERM_SECRET_SERVICE_LIBS}
    )
    add_test(NAME novaterm_session_tests COMMAND novaterm_session_tests)
    target_sources(novaterm_session_tests PRIVATE
        ${PROJECT_SOURCE_DIR}/src/service/HistoryRecordingBinding.cpp)
    target_link_libraries(novaterm_session_tests PRIVATE novaterm_history_recording)
    set_tests_properties(novaterm_session_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "unit;session;p6"
        TIMEOUT 60
    )
    add_dependencies(check novaterm_session_tests)

    add_executable(novaterm_renderer_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/renderer/RendererP3Tests.cpp
        ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
        ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.h
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.h
        ${NOVATERM_P5_RENDERER_SOURCES}
    )
    novaterm_add_scheme_resources(novaterm_renderer_tests)
    qt_add_shaders(novaterm_renderer_tests novaterm_renderer_test_shaders
        BASE ${PROJECT_SOURCE_DIR}
        PREFIX "/shaders"
        FILES
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
    )
    target_include_directories(novaterm_renderer_tests PRIVATE
        ${PROJECT_SOURCE_DIR}/src
        "${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui"
    )
    target_link_libraries(novaterm_renderer_tests
        PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Widgets
            Qt${QT_VERSION_MAJOR}::Test
    )
    add_test(NAME novaterm_renderer_tests COMMAND novaterm_renderer_tests)
    set_tests_properties(novaterm_renderer_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit;renderer"
        TIMEOUT 60
    )
    # 标签切换需要原生窗口和帧缓冲；单独注册，常规 CTest 也会执行。
    set(_tab_switch_launcher)
    set(_tab_switch_platform)
    if(WIN32)
        set(_tab_switch_platform -platform windows)
    elseif(APPLE)
        set(_tab_switch_platform -platform cocoa)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # 在测试启动时检查显示服务，兼容构建后通过 xvfb-run 运行 CTest。
        set(_tab_switch_launcher sh -c [=[
            test -n "$DISPLAY$WAYLAND_DISPLAY" || exit 77
            if test "$QT_QPA_PLATFORM" = offscreen || test "$QT_QPA_PLATFORM" = minimal
            then
                unset QT_QPA_PLATFORM
            fi
            exec "$@"
        ]=] sh)
    endif()
    add_test(NAME novaterm_renderer_tab_switch
        COMMAND ${_tab_switch_launcher} $<TARGET_FILE:novaterm_renderer_tests>
                ${_tab_switch_platform} alternateScreenSurvivesTabSwitch)
    set_tests_properties(novaterm_renderer_tab_switch PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "integration;renderer"
        SKIP_RETURN_CODE 77
        TIMEOUT 60
    )
    add_dependencies(check novaterm_renderer_tests)

    add_executable(novaterm_renderer_p5_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/renderer/RendererP5Tests.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SerialHighlightRules.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/font/FontManager.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphAtlas.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphCache.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphRasterizer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/gpu/BufferBudget.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/gpu/MaterialBatcher.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/gpu/RowSlotMap.cpp
    )
    target_include_directories(novaterm_renderer_p5_tests
        PRIVATE ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(novaterm_renderer_p5_tests
        PRIVATE
            # RowBlockDamageTracker 的回归测试改用 TerminalCore 快照提供块指纹，
            # 故本目标不再是"只编译 renderer 源文件"的纯头文件消费者。
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Test
    )
    add_test(NAME novaterm_renderer_p5_tests
             COMMAND novaterm_renderer_p5_tests)
    set_tests_properties(novaterm_renderer_p5_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit;renderer;p5"
        TIMEOUT 60
    )
    add_dependencies(check novaterm_renderer_p5_tests)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        qt_add_executable(novaterm_pty_tests
            ${CMAKE_CURRENT_SOURCE_DIR}/transport/PtyTransportTests.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
            ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.h
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.cpp
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.h
            ${PROJECT_SOURCE_DIR}/src/platform/linux/pty/PtySession.cpp
            ${PROJECT_SOURCE_DIR}/src/platform/linux/pty/PtySession.h
        )
        target_include_directories(novaterm_pty_tests
            PRIVATE ${PROJECT_SOURCE_DIR}/src
        )
        target_link_libraries(novaterm_pty_tests
            PRIVATE
                Qt${QT_VERSION_MAJOR}::Core
                Qt${QT_VERSION_MAJOR}::Test
                util
        )
        add_test(NAME novaterm_pty_tests COMMAND novaterm_pty_tests)
        set_tests_properties(novaterm_pty_tests PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            LABELS "integration;pty;linux"
            TIMEOUT 30
        )
        add_dependencies(check novaterm_pty_tests)
    endif()

    if(WIN32)
        qt_add_executable(novaterm_conpty_test_child
            ${CMAKE_CURRENT_SOURCE_DIR}/transport/ConPtyTestChild.cpp
        )

        add_executable(novaterm_conpty_residue_repro
            ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/repro/ConPtyResidueRepro.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.h
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.h
            ${NOVATERM_P5_RENDERER_SOURCES}
            ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
            ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.h
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.cpp
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.h
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtyApi.cpp
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtyApi.h
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtySession.cpp
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtySession.h
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/WinHandle.h
        )
        target_include_directories(novaterm_conpty_residue_repro PRIVATE
            ${PROJECT_SOURCE_DIR}/src
            "${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui"
        )
        target_link_libraries(novaterm_conpty_residue_repro
            PRIVATE
                novaterm_core
                Qt${QT_VERSION_MAJOR}::Core
                Qt${QT_VERSION_MAJOR}::Gui
                Qt${QT_VERSION_MAJOR}::Widgets
                kernel32 user32
        )
        qt_add_shaders(novaterm_conpty_residue_repro
            novaterm_conpty_residue_repro_shaders
            BASE ${PROJECT_SOURCE_DIR}
            PREFIX "/shaders"
            FILES
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
        )
        add_custom_command(TARGET novaterm_conpty_residue_repro POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${_novaterm_clink_src_dir}/clink.bat"
                "${_novaterm_clink_src_dir}/clink.lua"
                "${_novaterm_clink_src_dir}/clink_arm64.exe"
                "${_novaterm_clink_src_dir}/clink_x64.exe"
                "${_novaterm_clink_src_dir}/clink_x86.exe"
                "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
        )

        qt_add_executable(novaterm_conpty_tests
            ${CMAKE_CURRENT_SOURCE_DIR}/transport/ConPtyTransportTests.cpp
            # ConPtySession.cpp 为四个工作线程设置线程名；本目标直接编译生产
            # 源文件、不链接 novaterm_core，故显式带上该实现。
            ${PROJECT_SOURCE_DIR}/src/core/ThreadNaming.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
            ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.h
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.cpp
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.h
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtyApi.cpp
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtyApi.h
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtySession.cpp
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtySession.h
            ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/WinHandle.h
        )
        target_include_directories(novaterm_conpty_tests
            PRIVATE ${PROJECT_SOURCE_DIR}/src
        )
        target_compile_definitions(novaterm_conpty_tests
            PRIVATE NOVATERM_CONPTY_TESTING
        )
        target_link_libraries(novaterm_conpty_tests
            PRIVATE
                Qt${QT_VERSION_MAJOR}::Core
                Qt${QT_VERSION_MAJOR}::Test
                shell32
        )
        add_dependencies(novaterm_conpty_tests novaterm_conpty_test_child)
        if(TARGET novaterm_conpty_runtime)
            add_dependencies(novaterm_conpty_tests novaterm_conpty_runtime)
        endif()
        add_test(NAME novaterm_conpty_tests COMMAND novaterm_conpty_tests)
        set_tests_properties(novaterm_conpty_tests PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            LABELS "integration;conpty"
            # duplex 用例受 conhost 吞吐限制单独约 40 s，整套约 130 s。
            TIMEOUT 240
        )
        add_dependencies(check novaterm_conpty_tests)
    endif()

    if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        qt_add_executable(novaterm_terminal_session_tests
            ${CMAKE_CURRENT_SOURCE_DIR}/renderer/TerminalSessionSmokeTests.cpp
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.h
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.h
            ${NOVATERM_P5_RENDERER_SOURCES}
            ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
            ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/LocalShellTransport.h
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.cpp
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.h
            ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.h
            ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.h
            ${PROJECT_SOURCE_DIR}/src/session/SessionInputPump.cpp
            ${PROJECT_SOURCE_DIR}/src/session/SessionInputPump.h
            ${PROJECT_SOURCE_DIR}/src/session/SessionInputArbiter.cpp
            ${PROJECT_SOURCE_DIR}/src/session/SessionInputArbiter.h
            ${PROJECT_SOURCE_DIR}/src/session/InteractiveCommandProfile.cpp
            ${PROJECT_SOURCE_DIR}/src/session/InteractiveCommandProfile.h
            ${PROJECT_SOURCE_DIR}/src/session/InteractiveStreamFramer.cpp
            ${PROJECT_SOURCE_DIR}/src/session/InteractiveStreamFramer.h
            ${PROJECT_SOURCE_DIR}/src/session/SessionCommandCoordinator.cpp
            ${PROJECT_SOURCE_DIR}/src/session/SessionCommandCoordinator.h
            ${PROJECT_SOURCE_DIR}/src/session/SessionTerminalController.cpp
            ${PROJECT_SOURCE_DIR}/src/session/SessionTerminalController.h
            ${PROJECT_SOURCE_DIR}/src/session/ShellIntegration.cpp
            ${PROJECT_SOURCE_DIR}/src/session/ShellIntegration.h
            ${PROJECT_SOURCE_DIR}/src/session/TerminalSession.cpp
            ${PROJECT_SOURCE_DIR}/src/session/TerminalSession.h
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
            ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.cpp
            ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.h
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalView.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.h
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalView.h
            ${PROJECT_SOURCE_DIR}/src/ui/widgets/SshHostKeyDialog.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/widgets/SshHostKeyDialog.h
        )
        novaterm_add_scheme_resources(novaterm_terminal_session_tests)
        set_target_properties(novaterm_terminal_session_tests PROPERTIES WIN32_EXECUTABLE FALSE)
        target_include_directories(novaterm_terminal_session_tests PRIVATE
            ${PROJECT_SOURCE_DIR}/src
            "${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui"
        )
        target_link_libraries(novaterm_terminal_session_tests
            PRIVATE
                novaterm_core
                ElaWidgetTools
                Qt${QT_VERSION_MAJOR}::Core
                Qt${QT_VERSION_MAJOR}::Gui
                Qt${QT_VERSION_MAJOR}::Widgets
                Qt${QT_VERSION_MAJOR}::SerialPort
                Qt${QT_VERSION_MAJOR}::Test
                ssh::ssh
                OpenSSL::Crypto
                OpenSSL::SSL
        )
        if(WIN32)
            target_sources(novaterm_terminal_session_tests PRIVATE
                ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtyApi.cpp
                ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtySession.cpp
            )
            target_link_libraries(novaterm_terminal_session_tests
                PRIVATE ws2_32 crypt32 user32)
        else()
            target_sources(novaterm_terminal_session_tests PRIVATE
                ${PROJECT_SOURCE_DIR}/src/platform/linux/pty/PtySession.cpp
            )
            target_link_libraries(novaterm_terminal_session_tests PRIVATE util)
        endif()
        qt_add_shaders(novaterm_terminal_session_tests
            novaterm_terminal_session_test_shaders
            BASE ${PROJECT_SOURCE_DIR}
            PREFIX "/shaders"
            FILES
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
        )
        if(WIN32)
            add_custom_command(TARGET novaterm_terminal_session_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_novaterm_clink_src_dir}/clink.bat"
                    "${_novaterm_clink_src_dir}/clink.lua"
                    "${_novaterm_clink_src_dir}/clink_x64.exe"
                    "${_novaterm_clink_src_dir}/clink_dll_x64.dll"
                    $<TARGET_FILE_DIR:novaterm_terminal_session_tests>
            )
            add_dependencies(novaterm_terminal_session_tests novaterm_conpty_test_child)
            add_test(NAME novaterm_terminal_session_tests COMMAND novaterm_terminal_session_tests)
            set_tests_properties(novaterm_terminal_session_tests PROPERTIES
                WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
                LABELS "integration;terminal-session" TIMEOUT 120)
        endif()
        # 仅快捷键用例使用进程内剪贴板，保留 Windows 集成测试的原生窗口和 GPU 后端。
        add_test(NAME novaterm_terminal_shortcut_tests
            COMMAND novaterm_terminal_session_tests -platform offscreen
                terminalViewNormalModeScrollAndClipboardShortcuts
        )
        set_tests_properties(novaterm_terminal_shortcut_tests PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            LABELS "ui;terminal-session" TIMEOUT 30)
        if(TARGET novaterm_deploy_offscreen_plugin)
            add_dependencies(novaterm_terminal_session_tests novaterm_deploy_offscreen_plugin)
        endif()
        add_dependencies(check novaterm_terminal_session_tests)
    endif()

    # ── SshTransport 失败路径控制台检查（无需真实 SSH 服务器）──
    add_executable(novaterm_ssh_transport_check
        ${CMAKE_CURRENT_SOURCE_DIR}/transport/SshTransportFailureCheck.cpp
        # SshTransport.cpp 给工作线程设置线程名；本目标直接编译生产源文件、
        # 不链接 novaterm_core，故显式带上该实现。
        ${PROJECT_SOURCE_DIR}/src/core/ThreadNaming.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/SshCommandCompletion.h
        ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.h
        ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.h
        ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionTypes.h
    )
    target_include_directories(novaterm_ssh_transport_check
        PRIVATE ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(novaterm_ssh_transport_check
        PRIVATE
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Network
            Qt${QT_VERSION_MAJOR}::SerialPort
            ssh::ssh
            OpenSSL::Crypto
            OpenSSL::SSL
    )
    if(WIN32)
        target_link_libraries(novaterm_ssh_transport_check
            PRIVATE ws2_32 crypt32 user32)
    endif()
    add_test(NAME novaterm_ssh_transport_check
             COMMAND novaterm_ssh_transport_check)
    set_tests_properties(novaterm_ssh_transport_check
                         PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
                             LABELS "transport;ssh"
                             TIMEOUT 30)
    add_dependencies(check novaterm_ssh_transport_check)

    # 使用本机历史会话的 SSH 资源监控人工集成检查；不注册到 ctest。
    add_executable(novaterm_ssh_monitor_integration_check
        ${CMAKE_CURRENT_SOURCE_DIR}/transport/SshMonitorIntegrationCheck.cpp
        # 同上：SshTransport.cpp 依赖线程命名工具。
        ${PROJECT_SOURCE_DIR}/src/core/ThreadNaming.cpp
        ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.cpp
        ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.h
        ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.cpp
        ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionStore.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionStore.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionTypes.h
        ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.h
        ${PROJECT_SOURCE_DIR}/src/transport/SshCommandCompletion.h
        ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.h
        ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
    )
    target_include_directories(novaterm_ssh_monitor_integration_check
        PRIVATE ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(novaterm_ssh_monitor_integration_check
        PRIVATE
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::SerialPort
            ${NOVATERM_SECRET_SERVICE_LIBS}
            ssh::ssh
            OpenSSL::Crypto
            OpenSSL::SSL
    )
    if(WIN32)
        target_link_libraries(novaterm_ssh_monitor_integration_check
            PRIVATE ws2_32 crypt32 user32 advapi32)
    endif()

    # UI 回归：终端标签动作/紧凑标题、系统信息滚动范围，以及 SSH 主机密钥
    # 对话框的 Ela 控件与端点标题。仅需 Qt Widgets + offscreen。
    add_executable(novaterm_ui_dialog_layout_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/ui/SystemInformationDialogLayoutTests.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/TerminalSchemeSettings.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/TerminalSchemeSettings.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.h
        ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
        ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
        ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
        ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/TerminalTabWidget.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/TerminalTabWidget.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SshHostKeyDialog.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SshHostKeyDialog.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SystemInformationDialog.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SystemInformationDialog.h
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.cpp
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.h
    )
    novaterm_add_scheme_resources(novaterm_ui_dialog_layout_tests)
    target_include_directories(novaterm_ui_dialog_layout_tests
        PRIVATE ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(novaterm_ui_dialog_layout_tests
        PRIVATE
            ElaWidgetTools
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::Widgets
    )
    add_test(NAME novaterm_ui_dialog_layout_tests
             COMMAND novaterm_ui_dialog_layout_tests)
    set_tests_properties(novaterm_ui_dialog_layout_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "ui"
        TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )
    add_dependencies(check novaterm_ui_dialog_layout_tests)

    # QML 重构 UI 迁移至 QWidget 版本的专项回归：UI 主题、一体化标题栏标签条、双栏设置页与浮层。
    qt_add_executable(novaterm_qwidget_ui_refactor_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/ui/QWidgetUiRefactorTests.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/app/UiThemeApplier.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/app/UiThemeApplier.h
        ${PROJECT_SOURCE_DIR}/src/ui/pages/SettingsPage.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/pages/SettingsPage.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/DraggableDockWidget.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/DraggableDockWidget.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SessionPanel.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SessionPanel.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/TerminalSchemeSettings.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/TerminalSchemeSettings.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/TitleBarTabStrip.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/TitleBarTabStrip.h
        ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
        ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.cpp
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.h
        ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
        ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
        ${PROJECT_SOURCE_DIR}/src/service/UiThemeStore.cpp
        ${PROJECT_SOURCE_DIR}/src/service/UiThemeStore.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionStore.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionStore.h
        ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.cpp
        ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.h
        ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.cpp
        ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.h
    )
    novaterm_add_scheme_resources(novaterm_qwidget_ui_refactor_tests)
    novaterm_add_ui_theme_resources(novaterm_qwidget_ui_refactor_tests)
    target_include_directories(novaterm_qwidget_ui_refactor_tests
        PRIVATE ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(novaterm_qwidget_ui_refactor_tests
        PRIVATE
            ElaWidgetTools
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::Test
            Qt${QT_VERSION_MAJOR}::Widgets
            ${NOVATERM_SECRET_SERVICE_LIBS}
    )
    set_target_properties(novaterm_qwidget_ui_refactor_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_qwidget_ui_refactor_tests
             COMMAND novaterm_qwidget_ui_refactor_tests)
    set_tests_properties(novaterm_qwidget_ui_refactor_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "ui"
        TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )
    add_dependencies(check novaterm_qwidget_ui_refactor_tests)

    # SFTP 面板会话路径回归；无真实 SSH 连接。
    qt_add_executable(novaterm_sftp_panel_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/ui/SftpPanelTests.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SftpPanel.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SftpPanel.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SshPanelStack.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SystemMonitorPanel.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SystemMonitorPanel.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SystemInformationDialog.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SystemInformationDialog.h
        ${PROJECT_SOURCE_DIR}/src/service/ResourcePrefetch.cpp
        ${PROJECT_SOURCE_DIR}/src/service/ResourcePrefetch.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.cpp
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SftpSession.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SftpSession.h
        ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.h
        ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
        ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.cpp
        ${PROJECT_SOURCE_DIR}/src/core/ThreadNaming.cpp
    )
    target_include_directories(novaterm_sftp_panel_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(novaterm_sftp_panel_tests PRIVATE
        ElaWidgetTools Qt${QT_VERSION_MAJOR}::Widgets
        Qt${QT_VERSION_MAJOR}::SerialPort Qt${QT_VERSION_MAJOR}::Test
        ssh::ssh OpenSSL::Crypto OpenSSL::SSL
    )
    if(WIN32)
        target_link_libraries(novaterm_sftp_panel_tests PRIVATE ws2_32 crypt32 user32)
    endif()
    add_test(NAME novaterm_sftp_panel_tests COMMAND novaterm_sftp_panel_tests
        -o "${CMAKE_CURRENT_BINARY_DIR}/sftp-panel.ctest.txt,txt")
    set_tests_properties(novaterm_sftp_panel_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "ui;sftp"
        TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )
    add_dependencies(check novaterm_sftp_panel_tests)

    # ── SessionPanel 选区回归 ──
    # 单独成目标而非并入上面的 ui 目标：SessionPanel 拖入 SessionStore /
    # ProfileStore / MessagePrompts / CredentialStore 一整条依赖链，其中
    # CredentialStore 在 UNIX 上要 QtDBus（NOVATERM_SECRET_SERVICE_LIBS），
    # 与 ui 目标刻意保持的「只链 Ela+Qt」轻量闭包不同。
    qt_add_executable(novaterm_session_panel_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/ui/SessionPanelTests.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/pages/SessionPage.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/pages/SessionPage.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/VerticalTabWidget.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/VerticalTabWidget.h
        ${PROJECT_SOURCE_DIR}/src/transport/serialport_info.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/serialport_info.h
        ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SessionPanel.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SessionPanel.h
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionStore.cpp
        ${PROJECT_SOURCE_DIR}/src/session/SessionStore.h
        ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.cpp
        ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.h
        ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.cpp
        ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.h
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.cpp
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.h
    )
    target_include_directories(novaterm_session_panel_tests
        PRIVATE ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(novaterm_session_panel_tests
        PRIVATE
            ElaWidgetTools
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Widgets
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::Test
            ${NOVATERM_SECRET_SERVICE_LIBS}
    )
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(novaterm_session_panel_tests PRIVATE udev)
    elseif(WIN32)
        target_link_libraries(novaterm_session_panel_tests PRIVATE user32 cfgmgr32)
    endif()
    add_test(NAME novaterm_session_panel_tests
             COMMAND novaterm_session_panel_tests)
    set_tests_properties(novaterm_session_panel_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "ui"
        TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )
    add_dependencies(check novaterm_session_panel_tests)

    # ── TelnetTransport 协议与失败路径测试 ──
    # 用 loopback QTcpServer 充当服务端，不需要真实 telnetd。
    qt_add_executable(novaterm_telnet_transport_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/transport/TelnetTransportTests.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/TelnetTransport.cpp
        ${PROJECT_SOURCE_DIR}/src/transport/TelnetTransport.h
        ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
        ${PROJECT_SOURCE_DIR}/src/session/SessionTypes.h
    )
    target_include_directories(novaterm_telnet_transport_tests
        PRIVATE ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(novaterm_telnet_transport_tests
        PRIVATE
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Network
            Qt${QT_VERSION_MAJOR}::Test
            # SessionTypes.h 引入 QSerialPort 的枚举（SerialConfig）。
            Qt${QT_VERSION_MAJOR}::SerialPort
            libtelnet
    )
    add_test(NAME novaterm_telnet_transport_tests
             COMMAND novaterm_telnet_transport_tests)
    set_tests_properties(novaterm_telnet_transport_tests
                         PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
                             LABELS "transport;telnet"
                             TIMEOUT 60)
    add_dependencies(check novaterm_telnet_transport_tests)
endif()

if(NOVATERM_BUILD_BENCHMARKS)
    # Win32 进程 CPU 计时与计时器精度策略；手工运行，不加入默认 CTest。
    if(WIN32)
        if(BUILD_TESTING)
            qt_add_executable(novaterm_renderer_large_input_tests
                ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/renderer/RendererLargeInputBenchmarkTests.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/renderer/RendererLargeInputBenchmarkSupport.h
            )
            target_link_libraries(novaterm_renderer_large_input_tests PRIVATE
                Qt${QT_VERSION_MAJOR}::Core
                Qt${QT_VERSION_MAJOR}::Test
            )
            add_test(NAME novaterm_renderer_large_input_tests
                COMMAND novaterm_renderer_large_input_tests)
            set_tests_properties(novaterm_renderer_large_input_tests PROPERTIES
                LABELS "unit;renderer;benchmark"
                TIMEOUT 30
            )
            add_dependencies(check novaterm_renderer_large_input_tests)
        endif()

        qt_add_executable(novaterm_renderer_large_input_benchmark
            ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/renderer/RendererLargeInputBenchmark.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.h
            ${NOVATERM_P5_RENDERER_SOURCES}
        )
        set_target_properties(novaterm_renderer_large_input_benchmark PROPERTIES
            WIN32_EXECUTABLE FALSE
        )
        target_include_directories(novaterm_renderer_large_input_benchmark PRIVATE
            ${PROJECT_SOURCE_DIR}/src
            "${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui"
        )
        target_link_libraries(novaterm_renderer_large_input_benchmark PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Widgets
            winmm
        )
        qt_add_shaders(novaterm_renderer_large_input_benchmark
            novaterm_renderer_large_input_benchmark_shaders
            BASE ${PROJECT_SOURCE_DIR}
            PREFIX "/shaders"
            FILES
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
        )
    endif()

    # Manual history GUI latency probe: requires a real exposed GPU window.
    qt_add_executable(novaterm_history_gui_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/history/lz4/HistoryGuiScrollBenchmark.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
        ${NOVATERM_P5_RENDERER_SOURCES}
    )
    target_compile_definitions(novaterm_history_gui_benchmark PRIVATE
        NOVATERM_GUI_BENCHMARK_BUILD_TYPE="$<CONFIG>"
        NOVATERM_GUI_BENCHMARK_COMPILER="${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}"
    )
    target_include_directories(novaterm_history_gui_benchmark PRIVATE
        ${PROJECT_SOURCE_DIR}/src
        "${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui"
    )
    target_link_libraries(novaterm_history_gui_benchmark PRIVATE
        novaterm_core
        Qt${QT_VERSION_MAJOR}::Core
        Qt${QT_VERSION_MAJOR}::Gui
        Qt${QT_VERSION_MAJOR}::Widgets
    )
    qt_add_shaders(novaterm_history_gui_benchmark
        novaterm_history_gui_benchmark_shaders
        BASE ${PROJECT_SOURCE_DIR}
        PREFIX "/shaders"
        FILES
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
    )

    add_executable(novaterm_renderer_p5_gpu_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/renderer/RendererP5GpuBenchmark.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
        ${NOVATERM_P5_RENDERER_SOURCES}
    )
    target_include_directories(novaterm_renderer_p5_gpu_benchmark PRIVATE
        ${PROJECT_SOURCE_DIR}/src
        "${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui"
    )
    target_link_libraries(novaterm_renderer_p5_gpu_benchmark PRIVATE
        novaterm_core
        Qt${QT_VERSION_MAJOR}::Core
        Qt${QT_VERSION_MAJOR}::Gui
        Qt${QT_VERSION_MAJOR}::Widgets
    )
    qt_add_shaders(novaterm_renderer_p5_gpu_benchmark
        novaterm_renderer_p5_gpu_benchmark_shaders
        BASE ${PROJECT_SOURCE_DIR}
        PREFIX "/shaders"
        FILES
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
    )
    if(NOVATERM_BUILD_QML)
        qt_add_executable(novaterm_render_compare
            benchmarks/renderer/RenderCompare.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/scenegraph/TerminalRenderNode.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.cpp
            ${NOVATERM_P5_RENDERER_SOURCES}
        )
        target_include_directories(novaterm_render_compare PRIVATE ${PROJECT_SOURCE_DIR}/src)
        target_link_libraries(novaterm_render_compare PRIVATE novaterm_core Qt6::Quick Qt6::Widgets Qt6::GuiPrivate)
        qt_add_shaders(novaterm_render_compare compare_shaders
            BASE ${PROJECT_SOURCE_DIR}
            PREFIX "/shaders"
            FILES
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_sg.vert
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_sg.frag
        )
    endif()
    if(BUILD_TESTING AND NOVATERM_RUN_GPU_ACCEPTANCE_TESTS)
        add_test(NAME novaterm_renderer_p5_gpu_acceptance
            COMMAND novaterm_renderer_p5_gpu_benchmark
                --duration-ms 5000
                --refresh-rate 60
                --scrollback-limit 100000
                --prefill-lines 100000
        )
        set_tests_properties(novaterm_renderer_p5_gpu_acceptance
            PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
                LABELS "integration;renderer;gpu;benchmark"
                RUN_SERIAL TRUE
                TIMEOUT 180
        )
        add_dependencies(check novaterm_renderer_p5_gpu_benchmark)
    endif()

    add_executable(novaterm_renderer_p3_gpu_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/renderer/RendererP3GpuBenchmark.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.h
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.h
        ${NOVATERM_P5_RENDERER_SOURCES}
    )
    target_include_directories(novaterm_renderer_p3_gpu_benchmark PRIVATE
        ${PROJECT_SOURCE_DIR}/src
        "${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui"
    )
    target_link_libraries(novaterm_renderer_p3_gpu_benchmark
        PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Widgets
    )
    qt_add_shaders(novaterm_renderer_p3_gpu_benchmark
        novaterm_renderer_p3_gpu_benchmark_shaders
        BASE ${PROJECT_SOURCE_DIR}
        PREFIX "/shaders"
        FILES
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
    )

    add_executable(novaterm_residue_repro
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/repro/ResidueRepro.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.h
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.h
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/TerminalRenderer.h
        ${NOVATERM_P5_RENDERER_SOURCES}
    )
    target_include_directories(novaterm_residue_repro PRIVATE
        ${PROJECT_SOURCE_DIR}/src
        "${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui"
    )
    target_link_libraries(novaterm_residue_repro
        PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Widgets
    )
    qt_add_shaders(novaterm_residue_repro
        novaterm_residue_repro_shaders
        BASE ${PROJECT_SOURCE_DIR}
        PREFIX "/shaders"
        FILES
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.vert
            ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_texture.frag
    )

    add_executable(novaterm_renderer_p3_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/renderer/RendererP3Benchmark.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.cpp
        ${PROJECT_SOURCE_DIR}/src/renderer/RenderCommandBuffer.h
    )
    target_include_directories(novaterm_renderer_p3_benchmark
        PRIVATE ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(novaterm_renderer_p3_benchmark
        PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Gui
    )

    add_executable(novaterm_core_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/core/CoreBenchmark.cpp
    )
    target_link_libraries(novaterm_core_benchmark PRIVATE novaterm_core)

    add_executable(novaterm_scrollback_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/core/ScrollbackBenchmark.cpp
    )
    target_link_libraries(novaterm_scrollback_benchmark PRIVATE novaterm_core)

    # tailFrom near-tail 缩放护栏：与其它 benchmark 不同，这是带 PASS/FAIL 的
    # 回归门（尾部访问必须与分块数解耦，保护 f72bad4 的双端 lineAt）。用比值
    # 判据、与绝对机器速度无关，故注册为 CTest 测试；回退到 O(chunks) 时退出码
    # 非零即失败。运行数秒。
    add_test(NAME novaterm_scrollback_tailfrom_scale
        COMMAND novaterm_scrollback_benchmark --tailfrom-scale)
    set_tests_properties(novaterm_scrollback_tailfrom_scale PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        LABELS "scrollback;perf")

    add_custom_target(scrollback_benchmark_matrix
        COMMAND $<TARGET_FILE:novaterm_scrollback_benchmark>
            --matrix
            --matrix-lines 1000,10000,100000,1000000
            --columns 80
            --chunk-lines 1024
            --max-bytes 268435456
        DEPENDS novaterm_scrollback_benchmark
        USES_TERMINAL
        COMMENT "Running isolated NovaTerm P4 scrollback size/RSS/latency matrix"
    )

    # Benchmark 使用自己的分区性能报告，不经过 CTest。参数对应 P2/P4
    # 设计文档中的 20 MiB Parser 与 10 万行 Scrollback 基线。
    add_custom_target(benchmarks
        COMMAND $<TARGET_FILE:novaterm_renderer_p3_benchmark>
            --iterations 20000
        COMMAND $<TARGET_FILE:novaterm_core_benchmark>
            --bytes 20971520
            --lines 100000
        COMMAND $<TARGET_FILE:novaterm_scrollback_benchmark>
            --lines 100000
            --columns 80
            --chunk-lines 1024
            --max-bytes 268435456
        DEPENDS
            novaterm_core_benchmark
            novaterm_renderer_p3_benchmark
            novaterm_scrollback_benchmark
        USES_TERMINAL
        COMMENT "Running NovaTerm P2/P4 performance benchmarks"
    )
endif()


if(BUILD_TESTING)
    # 三个既有目标直接编译 Session/TerminalView，必须链接新串口门面。
    foreach(_serial_consumer novaterm_session_tests novaterm_mcp_tests
            novaterm_mcp_access_interaction_tests novaterm_terminal_session_tests
            novaterm_mcp_text_wait_tests novaterm_mcp_terminal_tasks_tests novaterm_mcp_file_transfers_tests novaterm_mcp_serial_file_transfers_tests)
        if(TARGET ${_serial_consumer})
            target_link_libraries(${_serial_consumer} PRIVATE novaterm_serial_transfer)
            target_sources(${_serial_consumer} PRIVATE
                ${PROJECT_SOURCE_DIR}/src/transport/SerialTransport.cpp)
        endif()
    endforeach()
    if(TARGET novaterm_terminal_session_tests)
        target_sources(novaterm_terminal_session_tests PRIVATE
            ${PROJECT_SOURCE_DIR}/src/ui/widgets/SerialFileTransferDialog.cpp
        )
    endif()
    qt_add_executable(novaterm_serial_file_transfer_tests session/SerialFileTransferTests.cpp)
    target_link_libraries(novaterm_serial_file_transfer_tests PRIVATE
        novaterm_serial_transfer Qt${QT_VERSION_MAJOR}::Test)
    set_target_properties(novaterm_serial_file_transfer_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_serial_file_transfer_tests COMMAND novaterm_serial_file_transfer_tests)
    set_tests_properties(novaterm_serial_file_transfer_tests PROPERTIES
        LABELS "session;serial;filetransfer;p9" TIMEOUT 120)
    qt_add_executable(novaterm_serial_file_transfer_ui_tests
        ui/SerialFileTransferDialogTests.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SerialFileTransferDialog.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/SerialTransferPanel.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/MessagePrompts.cpp
        ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.cpp
    )
    target_link_libraries(novaterm_serial_file_transfer_ui_tests PRIVATE
        novaterm_serial_transfer ElaWidgetTools Qt${QT_VERSION_MAJOR}::Widgets Qt${QT_VERSION_MAJOR}::Test)
    set_target_properties(novaterm_serial_file_transfer_ui_tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME novaterm_serial_file_transfer_ui_tests COMMAND novaterm_serial_file_transfer_ui_tests)
    set_tests_properties(novaterm_serial_file_transfer_ui_tests PROPERTIES
        LABELS "ui;serial;filetransfer;p9" TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_dependencies(check novaterm_serial_file_transfer_tests novaterm_serial_file_transfer_ui_tests)
    # Link the worker's I/O dependency only into targets that compile it;
    # TerminalCore must not depend on MCP or filesystem transfer adapters.
    get_property(_sftp_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_sftp_test_target IN LISTS _sftp_test_targets)
        get_target_property(_sftp_test_sources ${_sftp_test_target} SOURCES)
        if(_sftp_test_sources MATCHES "src/session/SftpSession.cpp")
            target_link_libraries(${_sftp_test_target} PRIVATE novaterm_mcp_file_io)
        endif()
    endforeach()

    if(NOVATERM_BUILD_QML)
        qt_add_executable(novaterm_sg_tests
            scenegraph/SceneGraphRenderNodeTests.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.h
            ${PROJECT_SOURCE_DIR}/src/renderer/font/FontManager.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphAtlas.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphCache.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphRasterizer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/scenegraph/TerminalRenderNode.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/scenegraph/TerminalRenderNode.h
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.h
        )
        qt_add_shaders(novaterm_sg_tests novaterm_sg_tests_shaders
            BASE ${PROJECT_SOURCE_DIR}
            PREFIX "/shaders"
            FILES
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_sg.vert
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_sg.frag
        )
        target_include_directories(novaterm_sg_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
        # 仅 SG 回归测试编译 M1 固定字符集 fixture；生产目标未绑定核心时只画背景。
        target_compile_definitions(novaterm_sg_tests PRIVATE NOVATERM_SG_TEST_FIXTURE=1)
        target_link_libraries(novaterm_sg_tests PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Qml
            Qt${QT_VERSION_MAJOR}::Quick
            Qt${QT_VERSION_MAJOR}::GuiPrivate
            Qt${QT_VERSION_MAJOR}::Test
        )
        set_target_properties(novaterm_sg_tests PROPERTIES WIN32_EXECUTABLE FALSE)
        add_test(NAME novaterm_sg_tests COMMAND novaterm_sg_tests)
        set_tests_properties(novaterm_sg_tests PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            LABELS "scenegraph;qml;m1"
            TIMEOUT 60
        )
        add_dependencies(check novaterm_sg_tests)

        qt_add_executable(novaterm_sg_frame_handoff_tests
            scenegraph/FrameHandoffTests.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.h
        )
        target_include_directories(novaterm_sg_frame_handoff_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
        target_link_libraries(novaterm_sg_frame_handoff_tests PRIVATE
            novaterm_core
            Qt${QT_VERSION_MAJOR}::Test
        )
        set_target_properties(novaterm_sg_frame_handoff_tests PROPERTIES WIN32_EXECUTABLE FALSE)
        add_test(NAME novaterm_sg_frame_handoff_tests COMMAND novaterm_sg_frame_handoff_tests)
        set_tests_properties(novaterm_sg_frame_handoff_tests PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            LABELS "scenegraph;renderer;m2"
            TIMEOUT 30
        )
        add_dependencies(check novaterm_sg_frame_handoff_tests)

        set(_pane_platform_sources)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            list(APPEND _pane_platform_sources
                ${PROJECT_SOURCE_DIR}/src/platform/linux/pty/PtySession.cpp
                ${PROJECT_SOURCE_DIR}/src/platform/linux/pty/PtySession.h
            )
        elseif(WIN32)
            list(APPEND _pane_platform_sources
                ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtyApi.cpp
                ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtyApi.h
                ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtySession.cpp
                ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/ConPtySession.h
                ${PROJECT_SOURCE_DIR}/src/platform/windows/conpty/WinHandle.h
            )
        endif()

        qt_add_executable(novaterm_pane_and_prompt_tests
            session/PaneControllerAndPromptTests.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/TerminalPaneController.cpp
            ${PROJECT_SOURCE_DIR}/src/session/SerialHighlightRules.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/TerminalPaneController.h
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.h
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.h
            ${PROJECT_SOURCE_DIR}/src/renderer/font/FontManager.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphAtlas.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphCache.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphRasterizer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/scenegraph/TerminalRenderNode.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/scenegraph/TerminalRenderNode.h
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.cpp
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
            ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
            ${_pane_platform_sources}
        )
        target_include_directories(novaterm_pane_and_prompt_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
        target_link_libraries(novaterm_pane_and_prompt_tests PRIVATE
            novaterm_core
            novaterm_session_automation
            novaterm_serial_transfer
            Qt${QT_VERSION_MAJOR}::Qml
            Qt${QT_VERSION_MAJOR}::Quick
            Qt${QT_VERSION_MAJOR}::GuiPrivate
            Qt${QT_VERSION_MAJOR}::Network
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::Test
            ssh::ssh
            OpenSSL::Crypto
            OpenSSL::SSL
        )
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_libraries(novaterm_pane_and_prompt_tests PRIVATE util)
        elseif(WIN32)
            target_link_libraries(novaterm_pane_and_prompt_tests PRIVATE ws2_32 crypt32 user32)
        endif()
        set_target_properties(novaterm_pane_and_prompt_tests PROPERTIES WIN32_EXECUTABLE FALSE)
        add_test(NAME novaterm_pane_and_prompt_tests COMMAND novaterm_pane_and_prompt_tests)
        set_tests_properties(novaterm_pane_and_prompt_tests PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            LABELS "session;security;m2"
            TIMEOUT 60
        )
        add_dependencies(check novaterm_pane_and_prompt_tests)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET Qt6::QOffscreenIntegrationPlugin)
            add_test(NAME novaterm_terminal_screen_change_tests
                COMMAND novaterm_pane_and_prompt_tests
                    -platform "offscreen:configfile=${CMAKE_CURRENT_SOURCE_DIR}/session/terminal-screens.json"
                    gridFollowsWindowScreen)
            set_tests_properties(novaterm_terminal_screen_change_tests PROPERTIES
                LABELS "qml;session;dpi" TIMEOUT 30)
        endif()

        qt_add_executable(novaterm_m3_workspace_tests
            ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.cpp
            qml/M3WorkspaceTests.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
            ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.cpp
            ${PROJECT_SOURCE_DIR}/src/service/LanguageManager.h
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
            ${PROJECT_SOURCE_DIR}/src/service/UiThemeStore.cpp
            ${PROJECT_SOURCE_DIR}/src/service/UiThemeStore.h
            ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.cpp
            ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/AppController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/AppController.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/TerminalPaneController.cpp
            ${PROJECT_SOURCE_DIR}/src/session/SerialHighlightRules.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/TerminalPaneController.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/WorkspaceController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/WorkspaceController.h
            ${PROJECT_SOURCE_DIR}/src/ui/models/SessionHistoryModel.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/models/SessionHistoryModel.h
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.h
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.h
            ${PROJECT_SOURCE_DIR}/src/renderer/font/FontManager.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphAtlas.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphCache.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphRasterizer.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/scenegraph/TerminalRenderNode.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/scenegraph/TerminalRenderNode.h
            ${PROJECT_SOURCE_DIR}/src/session/LocalShellProfile.cpp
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
            ${_pane_platform_sources}
        )
        novaterm_add_scheme_resources(novaterm_m3_workspace_tests)
        novaterm_add_ui_theme_resources(novaterm_m3_workspace_tests)
        target_include_directories(novaterm_m3_workspace_tests PRIVATE
            ${PROJECT_SOURCE_DIR}/src
            ${PROJECT_SOURCE_DIR}/third_party/libtelnet
        )
        target_compile_definitions(novaterm_m3_workspace_tests PRIVATE
            BUILD_HUSKARUI_STATIC_LIBRARY
            HUSKARUI_IMPORT_PATH="${CMAKE_BINARY_DIR}/HuskarUI/qml"
            NOVATERM_DIALOG_PATH="${PROJECT_SOURCE_DIR}/src/ui/qml/dialogs/ConnectionDialog.qml"
            NOVATERM_TOKENS_PATH="${PROJECT_SOURCE_DIR}/src/ui/qml/Tokens.qml"
        )
        target_link_libraries(novaterm_m3_workspace_tests PRIVATE
            ${NOVATERM_SECRET_SERVICE_LIBS}
            HuskarUIBasic HuskarUIImplPlugin HuskarUIBasicPlugin
            Qt${QT_VERSION_MAJOR}::QuickControls2
            novaterm_core
            novaterm_session_automation
            novaterm_serial_transfer
            libtelnet
            Qt${QT_VERSION_MAJOR}::Qml
            Qt${QT_VERSION_MAJOR}::Quick
            Qt${QT_VERSION_MAJOR}::GuiPrivate
            Qt${QT_VERSION_MAJOR}::Network
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::Test
            ssh::ssh
            OpenSSL::Crypto
            OpenSSL::SSL
        )
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_libraries(novaterm_m3_workspace_tests PRIVATE util)
        elseif(WIN32)
            target_link_libraries(novaterm_m3_workspace_tests PRIVATE ws2_32 crypt32 user32 advapi32)
        endif()
        set_target_properties(novaterm_m3_workspace_tests PROPERTIES WIN32_EXECUTABLE FALSE)
        add_test(NAME novaterm_m3_workspace_tests COMMAND novaterm_m3_workspace_tests)
        set_tests_properties(novaterm_m3_workspace_tests PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            LABELS "qml;workspace;m3"
            TIMEOUT 60
        )
        add_dependencies(check novaterm_m3_workspace_tests)

        qt_add_executable(novaterm_m4_controllers_tests
            qml/M4ControllersTests.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.cpp
            ${PROJECT_SOURCE_DIR}/src/profile/ProfileStore.h
            ${PROJECT_SOURCE_DIR}/src/service/ResourcePrefetch.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ResourcePrefetch.h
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
            ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/SshTransport.h
            ${PROJECT_SOURCE_DIR}/src/transport/SshMonitorProtocol.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/SerialTransport.cpp
            ${PROJECT_SOURCE_DIR}/src/transport/ITransport.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SerialTransferBridge.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SerialTransferBridge.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SftpPanelController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SftpPanelController.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SystemMonitorController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SystemMonitorController.h
            ${PROJECT_SOURCE_DIR}/src/ui/models/SessionHistoryModel.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/models/SessionHistoryModel.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/HistoryRecordingController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/HistoryRecordingController.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/McpAccessController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/McpAccessController.h
            ${PROJECT_SOURCE_DIR}/src/ui/models/HistoryCaptureModel.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/models/HistoryCaptureModel.h
            ${PROJECT_SOURCE_DIR}/src/ui/models/SessionPermissionModel.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/models/SessionPermissionModel.h
            ${PROJECT_SOURCE_DIR}/src/ui/models/SettingsController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/models/SettingsController.h
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.cpp
            ${PROJECT_SOURCE_DIR}/src/service/TerminalSchemeStore.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.cpp
            ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.h
        )
        target_include_directories(novaterm_m4_controllers_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
        target_link_libraries(novaterm_m4_controllers_tests PRIVATE
            ${NOVATERM_SECRET_SERVICE_LIBS}
            novaterm_core
            novaterm_session_automation
            novaterm_serial_transfer
            novaterm_mcp_file_io
            novaterm_mcp_runtime
            novaterm_history_recording
            novaterm_resource_sharing
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Network
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::Test
            ssh::ssh
            OpenSSL::Crypto
            OpenSSL::SSL
        )
        if(WIN32)
            # CredentialStore 的 Windows 后端使用凭据管理器。
            target_link_libraries(novaterm_m4_controllers_tests PRIVATE crypt32 advapi32)
        endif()
        set_target_properties(novaterm_m4_controllers_tests PROPERTIES WIN32_EXECUTABLE FALSE)
        add_test(NAME novaterm_m4_controllers_tests COMMAND novaterm_m4_controllers_tests)
        set_tests_properties(novaterm_m4_controllers_tests PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            LABELS "qml;controllers;m4"
            TIMEOUT 60
        )
        add_dependencies(check novaterm_m4_controllers_tests)

        qt_add_executable(novaterm_qml_dock_drag_tests
            qml/DockDragTests.cpp
            ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.cpp
            ${PROJECT_SOURCE_DIR}/src/credential/CredentialStore.h
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.cpp
            ${PROJECT_SOURCE_DIR}/src/service/ConfigManager.h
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
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/AppController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/AppController.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/PromptService.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SftpPanelController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SftpPanelController.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SystemMonitorController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/SystemMonitorController.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/TerminalPaneController.cpp
            ${PROJECT_SOURCE_DIR}/src/session/SerialHighlightRules.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/TerminalPaneController.h
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/WorkspaceController.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/controllers/WorkspaceController.h
            ${PROJECT_SOURCE_DIR}/src/ui/models/SessionHistoryModel.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/models/SessionHistoryModel.h
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.cpp
            ${PROJECT_SOURCE_DIR}/src/ui/terminal/TerminalItem.h
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/RenderScheduler.h
            ${PROJECT_SOURCE_DIR}/src/renderer/TerminalColorScheme.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/engine/FrameHandoffCoordinator.h
            ${PROJECT_SOURCE_DIR}/src/renderer/font/FontManager.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphAtlas.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphCache.cpp
            ${PROJECT_SOURCE_DIR}/src/renderer/glyph/GlyphRasterizer.cpp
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
            ${_pane_platform_sources}
        )
        qt_add_shaders(novaterm_qml_dock_drag_tests novaterm_dock_sg_shaders
            BASE ${PROJECT_SOURCE_DIR}
            PREFIX "/shaders"
            FILES
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_sg.vert
                ${PROJECT_SOURCE_DIR}/src/renderer/shaders/terminal_sg.frag
        )
        novaterm_add_scheme_resources(novaterm_qml_dock_drag_tests)
        novaterm_add_ui_theme_resources(novaterm_qml_dock_drag_tests)
        qt_add_resources(novaterm_qml_dock_drag_tests "novaterm_dock_test_icons"
            PREFIX "/"
            BASE "${PROJECT_SOURCE_DIR}/resources"
            FILES ${PROJECT_SOURCE_DIR}/resources/icons/app_logo.svg
        )
        target_include_directories(novaterm_qml_dock_drag_tests PRIVATE
            ${PROJECT_SOURCE_DIR}/src
            ${PROJECT_SOURCE_DIR}/third_party/libtelnet
        )
        target_compile_definitions(novaterm_qml_dock_drag_tests PRIVATE
            BUILD_HUSKARUI_STATIC_LIBRARY
            HUSKARUI_IMPORT_PATH="${CMAKE_BINARY_DIR}/HuskarUI/qml"
            NOVATERM_APPSHELL_PATH="${PROJECT_SOURCE_DIR}/src/ui/qml/AppShell.qml"
            NOVATERM_TOKENS_PATH="${PROJECT_SOURCE_DIR}/src/ui/qml/Tokens.qml"
        )
        target_link_libraries(novaterm_qml_dock_drag_tests PRIVATE
            ${NOVATERM_SECRET_SERVICE_LIBS}
            HuskarUIBasic HuskarUIImplPlugin HuskarUIBasicPlugin
            Qt${QT_VERSION_MAJOR}::QuickControls2
            novaterm_core
            novaterm_session_automation
            novaterm_serial_transfer
            novaterm_mcp_file_io
            libtelnet
            Qt${QT_VERSION_MAJOR}::Qml
            Qt${QT_VERSION_MAJOR}::Quick
            Qt${QT_VERSION_MAJOR}::GuiPrivate
            Qt${QT_VERSION_MAJOR}::Network
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::Test
            ssh::ssh
            OpenSSL::Crypto
            OpenSSL::SSL
        )
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_libraries(novaterm_qml_dock_drag_tests PRIVATE util)
        elseif(WIN32)
            target_link_libraries(novaterm_qml_dock_drag_tests PRIVATE ws2_32 crypt32 user32 advapi32)
        endif()
        set_target_properties(novaterm_qml_dock_drag_tests PROPERTIES WIN32_EXECUTABLE FALSE)
        add_test(NAME novaterm_qml_dock_drag_tests COMMAND novaterm_qml_dock_drag_tests)
        set_tests_properties(novaterm_qml_dock_drag_tests PROPERTIES
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            LABELS "qml;ui;dock"
            TIMEOUT 60
        )
        add_dependencies(check novaterm_qml_dock_drag_tests)
    endif()
endif()
