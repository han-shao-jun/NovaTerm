pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

Rectangle {
    id: form
    required property AppController appController
    property int shellType: 0
    property string wslDistribution: ""
    signal submitRequested()

    function initialize(data) {
        shellType = data.shellType ?? 0;
        wslDistribution = data.wslDistribution ?? "";
        localDirInput.text = data.workingDirectory ?? (appController ? appController.homePath : "");
        localLabelInput.text = data.label ?? "";
    }

    function submit(workspaceController, editingSessionId, editingPaneId) {
        if (editingSessionId.length > 0) {
            if (!workspaceController.updateSavedLocalShell(
                editingSessionId, localLabelInput.text, localDirInput.text, shellType, wslDistribution))
                return qsTr("Could not save the session.");
        } else if (!workspaceController.createLocalShellTab(
            localLabelInput.text, localDirInput.text, !editingPaneId, shellType, wslDistribution, editingPaneId)) {
            return workspaceController.lastCreateError();
        }
        return "";
    }

    Layout.fillWidth: true
    implicitHeight: localGrid.implicitHeight + 28
    radius: Tokens.radiusCard
    color: HusTheme.Primary.colorBgElevated
    border.width: 1
    border.color: HusTheme.Primary.colorBorderSecondary

    ColumnLayout {
        id: localGrid
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        RowLayout {
            spacing: 8
            HusIconText { iconSource: HusIcon.CodeOutlined; iconSize: 15; colorIcon: HusTheme.Primary.colorPrimary }
            HusText { text: qsTr("Local Shell"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 12
            rowSpacing: 8

            HusText { text: qsTr("Type"); Layout.preferredWidth: 140 }
            HusInput {
                Layout.fillWidth: true
                readOnly: true
                text: form.appController ? form.appController.defaultShellDisplay : "bash (/bin/bash)"
            }

            HusText { text: qsTr("Startup Directory"); Layout.preferredWidth: 140 }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                HusInput {
                    id: localDirInput
                    Layout.fillWidth: true
                    clearEnabled: true
                    placeholderText: form.appController ? form.appController.homePath : ""
                    onAccepted: form.submitRequested()
                }
                HusButton {
                    text: qsTr("Browse...")
                    onClicked: startupDirDialog.open()
                }
            }

            HusText { text: qsTr("Label"); Layout.preferredWidth: 140 }
            HusInput {
                id: localLabelInput
                Layout.fillWidth: true
                placeholderText: qsTr("Optional session name")
                onAccepted: form.submitRequested()
            }
        }
    }

    FolderDialog {
        id: startupDirDialog
        title: qsTr("Select Startup Directory")
        onAccepted: {
            localDirInput.text = form.appController
                ? form.appController.urlToLocalPath(selectedFolder)
                : selectedFolder.toString().replace(/^file:\/\//, "");
        }
    }
}
