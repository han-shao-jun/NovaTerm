pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 1:1 复刻原 AboutPage + About 弹窗：品牌卡片（52x52 Logo + 标题与版本）+ 简介卡片 + GPLv2+ + 单个 OK 按钮。
Item {
    id: aboutOverlay
    objectName: "aboutDialog"

    property bool open: false
    property bool escapeShortcutEnabled: true
    property var appController: null
    signal closed()

    anchors.fill: parent
    visible: open
    focus: open
    z: 960

    onOpenChanged: {
        if (open)
            forceActiveFocus();
        else
            closed();
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: aboutOverlay.escapeShortcutEnabled && aboutOverlay.open
        onActivated: aboutOverlay.open = false
    }

    ModalFrame {
        cardWidth: Math.min(480, parent.width - 48)
        cardHeight: Math.min(aboutCol.implicitHeight + 48, parent.height - 32)
        onDismissRequested: aboutOverlay.open = false

        ColumnLayout {
            id: aboutCol
            anchors.fill: parent
            anchors.margins: 24
            spacing: 12

            // 品牌卡片
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 76
                radius: Tokens.radiusCard
                color: HusTheme.Primary.colorBgElevated
                border.width: 1
                border.color: HusTheme.Primary.colorBorderSecondary

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 12

                    Image {
                        source: "qrc:/icons/app_logo.svg"
                        Layout.preferredWidth: 52
                        Layout.preferredHeight: 52
                        sourceSize.width: 104
                        sourceSize.height: 104
                        fillMode: Image.PreserveAspectFit
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        HusText { text: qsTr("NovaTerm"); font.pixelSize: Tokens.fontDisplay; font.weight: Font.DemiBold }
                        HusText {
                            text: qsTr("Version %1").arg(aboutOverlay.appController ? aboutOverlay.appController.appVersion : "")
                            font.pixelSize: Tokens.fontEmphasis
                            color: HusTheme.Primary.colorTextSecondary
                        }
                    }
                }
            }

            // 简介与核心组件卡片
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: descText.implicitHeight + 24
                radius: Tokens.radiusCard
                color: HusTheme.Primary.colorBgElevated
                border.width: 1
                border.color: HusTheme.Primary.colorBorderSecondary

                HusText {
                    id: descText
                    anchors.fill: parent
                    anchors.margins: 12
                    wrapMode: Text.WordWrap
                    font.pixelSize: Tokens.fontEmphasis
                    text: qsTr("A cross-platform GPU terminal emulator & SSH client.\n\nBuilt with:\n  • Qt %1  •  Qt Quick / HuskarUI\n  • libvterm-0.3.3 (terminal emulation)\n  • libssh (SSH/SFTP)  •  libtelnet  •  LZ4")
                        .arg(aboutOverlay.appController ? aboutOverlay.appController.qtVersion : "")
                }
            }

            HusText {
                text: qsTr("License: GPLv2+")
                font.pixelSize: Tokens.fontBody
                color: HusTheme.Primary.colorTextSecondary
            }

            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                HusButton {
                    objectName: "aboutOkButton"
                    type: HusButton.Type_Primary
                    text: qsTr("OK")
                    onClicked: aboutOverlay.open = false
                }
            }
        }
    }
}
