# 每次调用只声明一个安装组件。CPack 按组件取文件，包含 Qt 部署脚本及其运行时依赖。
function(novaterm_install_app target component package)
    set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME "${component}")
    set(docdir "${CMAKE_INSTALL_DATADIR}/doc/${package}")
    set(bindir "${CMAKE_INSTALL_BINDIR}")
    set(libdir "${CMAKE_INSTALL_LIBDIR}")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # 公共 bin 只放相对路径启动器，两版的 qt.conf、插件和运行库各自独立。
        set(runtime "${CMAKE_INSTALL_LIBDIR}/${package}")
        set(bindir "${runtime}/bin")
        set(libdir "${runtime}/lib")
        file(RELATIVE_PATH relative_bin "/${CMAKE_INSTALL_BINDIR}" "/${bindir}")
        set(launcher "${CMAKE_CURRENT_BINARY_DIR}/${package}-launcher")
        file(GENERATE OUTPUT "${launcher}" CONTENT
"#!/bin/sh
set -eu
launcher_dir=$(CDPATH= cd -- \"$(dirname -- \"$0\")\" && pwd)
exec \"$launcher_dir/${relative_bin}/$<TARGET_FILE_NAME:${target}>\" \"$@\"
")
        install(PROGRAMS "${launcher}" DESTINATION "${CMAKE_INSTALL_BINDIR}" RENAME ${package})
        install(FILES resources/${package}.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
        install(FILES resources/icons/app_logo.svg
            DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps" RENAME ${package}.svg)
        install(FILES LICENSE README.md DESTINATION "${docdir}")
    elseif(APPLE)
        set(bindir "${target}.app/Contents/MacOS")
        set(libdir "${target}.app/Contents/Frameworks")
    endif()

    install(TARGETS ${target} BUNDLE DESTINATION . RUNTIME DESTINATION "${bindir}")
    if(component STREQUAL "Widgets")
        install(TARGETS ElaWidgetTools RUNTIME DESTINATION "${bindir}" LIBRARY DESTINATION "${libdir}")
        qt_generate_deploy_app_script(TARGET ${target} OUTPUT_SCRIPT deploy_script
            NO_TRANSLATIONS DEPLOY_TOOL_OPTIONS ${_deploy_tool_options})
    else()
        qt_generate_deploy_qml_app_script(TARGET ${target} OUTPUT_SCRIPT deploy_script
            NO_TRANSLATIONS DEPLOY_TOOL_OPTIONS ${_deploy_tool_options})
        install(FILES third_party/HuskarUI/LICENSE DESTINATION "${docdir}" RENAME LICENSE.HuskarUI)
        if(TARGET QWKQuick)
            install(FILES third_party/HuskarUI/3rdparty/qwindowkit/LICENSE
                DESTINATION "${docdir}" RENAME LICENSE.QWindowKit)
        endif()
        # 上游将 MIT 许可全文放在项目说明末尾。
        install(FILES third_party/HuskarUI/3rdparty/QR-Code-generator/Readme.markdown
            DESTINATION "${docdir}" RENAME QR-Code-generator.md)
    endif()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        install(CODE "
            set(QT_DEPLOY_BIN_DIR \"${bindir}\")
            set(QT_DEPLOY_LIB_DIR \"${libdir}\")
            set(QT_DEPLOY_PLUGINS_DIR \"${runtime}/plugins\")
            set(QT_DEPLOY_QML_DIR \"${runtime}/qml\")
            include(\"${deploy_script}\")
        ")
        # Qt 依赖扫描不保证包含运行时按需加载的输入法与平台主题插件。
        get_filename_component(qt_plugins "${QT6_INSTALL_PLUGINS}" ABSOLUTE BASE_DIR "${QT6_INSTALL_PREFIX}")
        foreach(kind platforminputcontexts platformthemes)
            if(IS_DIRECTORY "${qt_plugins}/${kind}")
                install(DIRECTORY "${qt_plugins}/${kind}/" DESTINATION "${runtime}/plugins/${kind}"
                    FILES_MATCHING PATTERN "*.so")
            else()
                message(WARNING "Qt 插件目录缺失：${qt_plugins}/${kind}")
            endif()
        endforeach()
    else()
        install(SCRIPT "${deploy_script}")
    endif()

    if(WIN32)
        if(EXISTS "${CLINK_SRC_DIR}/clink_x64.exe")
            install(FILES "${CLINK_SRC_DIR}/clink_x64.exe" "${CLINK_SRC_DIR}/clink_dll_x64.dll"
                "${CLINK_SRC_DIR}/clink.html" "${CLINK_SRC_DIR}/clink.bat" DESTINATION "${bindir}")
            install(FILES resources/clink/novaterm_prompt.lua DESTINATION "${bindir}/clink-scripts")
        endif()
        if(NOVATERM_CONPTY_FILES)
            install(FILES ${NOVATERM_CONPTY_FILES} DESTINATION "${bindir}")
            install(FILES "${NOVATERM_CONPTY_DIR}/LICENSE" DESTINATION "${docdir}" RENAME LICENSE.conpty)
        endif()
        if(MSVC)
            install(FILES ${_msvc_runtime_dlls} ${_directx_runtime_dlls} DESTINATION "${bindir}")
        endif()
    endif()
    if(_NOVATERM_QTBASE_ZH_QM)
        install(FILES "${_NOVATERM_QTBASE_ZH_QM}" DESTINATION "${bindir}/translations")
    endif()
    install(FILES LICENSE.GPL3 DESTINATION "${docdir}")
    install(FILES third_party/lz4-1.10.0/lib/LICENSE DESTINATION "${docdir}" RENAME LICENSE.lz4)
endfunction()
