// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef SECURITYQUESTIONMANAGER_H
#define SECURITYQUESTIONMANAGER_H

#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTimer>

#include <sys/types.h>

// 在固定可信路径中查找可执行文件。greeter 会继承启动器环境，
// 因此不能用 PATH 选择安全问题相关的基础设施。
QString findTrustedHelperExecutable(const QString &name);

class SessionBaseModel;

class SecurityQuestionManager : public QObject
{
    Q_OBJECT
public:
    explicit SecurityQuestionManager(SessionBaseModel *model, QObject *parent = nullptr);
    ~SecurityQuestionManager();

    bool hasResetPasswordDialog() const { return m_hasResetPasswordDialog; }
    bool isFlowInProgress() const { return m_flowInProgress; }
    void handleRequestReset(uid_t uid);
    void startSecurityQuestionFlow(const QString &payloadData);
    void setDialogState(bool visible);
    void cleanup();

signals:
    void resetPasswordDialogStateChanged(bool visible);
    void requestTryGrabKeyboard(bool exitIfFailed);
    void resetPasswordComplete(bool passwordChanged);

private:
    QString securityQuestionHelperExecutable() const;
    bool startSecurityQuestionHelper(const QString &payload);
    void cleanupSecurityQuestionHelper();
    void stopImeInfrastructure();
    void setFcitxSocketAcl(const QString &user, quint32 uid, bool enable);
    void onHelperFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onHelperError(QProcess::ProcessError error);
    void resetDialogState();
    void startImeAsync();
    void continueImeSetup();
    void startHelperAfterIme();
    void onImeTimeout();
    QString prepareIsolatedImeHome();
    void applyImeEnvironment(QProcessEnvironment &env) const;

    SessionBaseModel *m_model;
    QProcess *m_securityQuestionHelperProcess = nullptr;
    QProcess *m_securityQuestionBusProcess = nullptr;
    QProcess *m_securityQuestionFcitxProcess = nullptr;
    QProcess *m_fcitxRemoteCheck = nullptr;
    QString m_securityQuestionBusAddress;
    QString m_fcitxExecutable;
    QString m_fcitxRemoteExecutable;
    QString m_imeHome;
    QString m_pendingPayload;
    QTimer *m_imePollTimer = nullptr;
    int m_imeStage = 0;
    int m_imePollCount = 0;
    bool m_securityQuestionFcitxAclSet = false;
    quint32 m_securityQuestionFcitxAclUid = 0;
    bool m_hasResetPasswordDialog = false;
    bool m_flowInProgress = false;
};

#endif // SECURITYQUESTIONMANAGER_H
