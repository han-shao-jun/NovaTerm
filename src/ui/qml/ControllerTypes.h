#pragma once

#include "session/TerminalSession.h"
#include "ui/controllers/AppController.h"
#include "ui/controllers/SftpPanelController.h"
#include "ui/controllers/TerminalPaneController.h"
#include "ui/controllers/WorkspaceController.h"
#include "ui/models/SessionHistoryModel.h"
#include <QtQml/qqmlregistration.h>

// QML 只引用现有对象。所有权仍在应用和工作台，注册信息不进入业务层。
namespace NovaTerm::Ui {

struct AppControllerRegistration
{
    Q_GADGET
    QML_FOREIGN(AppController)
    QML_NAMED_ELEMENT(AppController)
    QML_UNCREATABLE("由应用提供")
};

struct SessionHistoryModelRegistration
{
    Q_GADGET
    QML_FOREIGN(SessionHistoryModel)
    QML_NAMED_ELEMENT(SessionHistoryModel)
    QML_UNCREATABLE("由应用提供")
};

struct WorkspaceControllerRegistration
{
    Q_GADGET
    QML_FOREIGN(WorkspaceController)
    QML_NAMED_ELEMENT(WorkspaceController)
    QML_UNCREATABLE("由应用提供")
};

struct TerminalPaneControllerRegistration
{
    Q_GADGET
    QML_FOREIGN(TerminalPaneController)
    QML_NAMED_ELEMENT(TerminalPaneController)
    QML_UNCREATABLE("由应用提供")
};

struct SftpFileListModelRegistration
{
    Q_GADGET
    QML_FOREIGN(SftpFileListModel)
    QML_NAMED_ELEMENT(SftpFileListModel)
    QML_UNCREATABLE("由文件面板提供")
};

struct SftpPanelControllerRegistration
{
    Q_GADGET
    QML_FOREIGN(SftpPanelController)
    QML_NAMED_ELEMENT(SftpPanelController)
    QML_UNCREATABLE("由应用提供")
};

} // namespace NovaTerm::Ui
