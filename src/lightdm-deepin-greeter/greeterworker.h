// SPDX-FileCopyrightText: 2022 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef GREETERWORKEK_H
#define GREETERWORKEK_H

#include "authinterface.h"
#include "dbuslockservice.h"
#include "dbuslogin1manager.h"
#include "deepinauthframework.h"
#include "passwordupdater.h"
#include "sessionbasemodel.h"

#include <QLightDM/Greeter>
#include <QLightDM/SessionsModel>
#include <QObject>
#include <QQueue>

#ifndef ENABLE_DSS_SNIPE
#include <com_deepin_api_soundthemeplayer.h>

using SoundThemePlayerInter = com::deepin::api::SoundThemePlayer;
#endif

#ifdef ENABLE_DSS_SNIPE
#include <optional>
#endif

class GreeterPasswordChange;

class GreeterWorker : public Auth::AuthInterface
{
    Q_OBJECT
public:
    enum AuthFlag {
        Password = 1 << 0,
        Fingerprint = 1 << 1,
        Face = 1 << 2,
        ActiveDirectory = 1 << 3
    };

    explicit GreeterWorker(SessionBaseModel *const model, QObject *parent = nullptr);
    ~GreeterWorker() override;

    void switchToUser(std::shared_ptr<User> user) override;
    bool isSecurityEnhanceOpen();
    bool isDirectPasswordChange() const;
#ifdef ENABLE_DSS_SNIPE
    void watchSessionActivity();
#endif

signals:
    void accountEntryActivated();
    void greeterActiveChanged(bool active);
    void requestUpdateBackground(const QString &path);
    void requestShowPrompt(const QString &prompt);
    void requestShowMessage(const QString &message);
    void requestShowUsersWithTheSameName(const QString nativeUserName, const QString &doMainAccountDetail);

public slots:
    /* New authentication framework */
    void createAuthentication(const QString &account);
    void destroyAuthentication(const QString &account);
    void startAuthentication(const QString &account, const AuthFlags authType);
    void endAuthentication(const QString &account, const AuthFlags authType);
    void sendTokenToAuth(const QString &account, const AuthType authType, const QString &token);

    void checkAccount(const QString &account, bool switchUser);
    void checkSameNameAccount(const QString &account, bool switchUser);
    void restartResetSessionTimer();
    void onAuthFinished();
    void submitPasswordChange(const QString &current, const QString &password,
                              const QString &confirmation, const QString &hint);
    void cancelPasswordChange();
    void onNoPasswordLoginChanged(const QString &account, bool noPassword);

private slots:
#ifdef ENABLE_DSS_SNIPE
    void sessionPropertiesChanged(const QString &interface, const QVariantMap &changed,
                                  const QStringList &invalidated);
#endif
    void onAuthStateChanged(const int type, const int state, const QString &message);
    void onReceiptChanged(bool state);
    void onCurrentUserChanged(const std::shared_ptr<User> &user);
    void onSessionCreated();
    void terminalLockedChanged(const QDBusMessage &msg);
    void resetAuth(const QString &);
    void sendExtraInfo(const QString &account, AuthCommon::AuthType authType, const QString &info);
    void onPasswordUpdateFinished(quint64 generation,
                                  PasswordUpdater::Result result,
                                  const QStringList &messages);

protected:
    // Test seam and extension point for the direct PAM transaction.
    virtual quint64 startPasswordUpdate(const QString &current, const QString &password);
    // Domain accounts whose backend is served by the pam_sss-only service.
    virtual bool supportsDirectPasswordChange(const std::shared_ptr<User> &user) const;

private:
    void initConnections();
    void initData();
    void initConfiguration();

    void doPowerAction(const SessionBaseModel::PowerAction action);
    void setCurrentUser(const std::shared_ptr<User> user);

    void checkDBusServer(bool isValid);
    void showPrompt(const QString &text, const QLightDM::Greeter::PromptType type);
    void showMessage(const QString &text, const QLightDM::Greeter::MessageType type);
    void authenticationComplete();
    void handleAuthenticationComplete(bool result, const QString &account);
    void saveNumLockState(std::shared_ptr<User> user, bool on);
    int getNumLockState(const QString &userName);
    void recoveryUserKBState(std::shared_ptr<User> user);
    void startGreeterAuth(const QString &account = QString());
    void respondToGreeter(const QString &response);
    void respondWithPendingLoginPassword();
    QString authenticationLocale() const;
    bool authenticationPageVisible() const;
    bool passwordChangeFlowActive() const;
    void finishAutoLoginAfterChange();
    void failAutoLoginAfterChange(const QString &message);
    void changePasswd();
    bool ensurePasswordChangeAllowed();
    void leavePasswordChange(bool restart);
    // Clear everything tied to an in-flight direct PAM change and return to the
    // LightDM backend. Shared by change startup and cancellation paths so new
    // state fields cannot be left behind in only one of them.
    void resetPasswordUpdateState();
    void restorePasswordChangeUI();
    void scheduleAuthenticationRestart();
    void startDirectPasswordChange(const QString &current, const QString &password,
                                   const QString &hint);
    void finishPasswordChangeSuccess(const QString &hint);
    void blockIncompletePasswordChange(const QString &current,
                                       bool passwordless, bool domainAccount,
                                       const QString &locale);
    void screenSwitchByWldpms(bool active);
    void updatePasswordExpiredStateBySPName(const QString &account);
#ifdef ENABLE_DSS_SNIPE
    void prepareShutdownSound();
    void readSessionActivity();
    void updateSessionActivity(bool active);

    std::optional<bool> m_sessionActive;
    bool m_sessionWasActive = false;
#endif

private:
    DeepinAuthFramework *m_authFramework;
    QLightDM::Greeter *m_greeter;
    DBusLockService *m_lockInter;
    QDBusInterface *m_systemDaemon;
#ifndef ENABLE_DSS_SNIPE
    SoundThemePlayerInter *m_soundPlayerInter;
#endif
    QTimer *m_resetSessionTimer;
    QTimer *m_limitsUpdateTimer;
    QString m_account;
    QString m_authenticationLocale;
    QQueue<QPair<QString, QLightDM::Greeter::PromptType>> m_unansweredGreeterPrompts;
    QString m_password;
    bool m_retryAuth;
    bool m_restartGreeterAuth = false;
    bool m_passwordVerified = false;
    bool m_directPamPassword = false;
    GreeterPasswordChange *m_passwordChange;
    bool m_discardGreeterCompletion = false;
    bool m_restartAfterCancel = false;
    QString m_savedAuthAccount;
    AuthFlags m_savedAuthType = AT_None;
    bool m_savedMFA = false;

    enum class PasswordChangeBackend {
        Lightdm,
        DirectPam,
    };
    PasswordChangeBackend m_passwordChangeBackend = PasswordChangeBackend::Lightdm;
    PasswordUpdater m_passwordUpdater;
    quint64 m_passwordUpdaterGeneration = 0;
    QString m_pendingLoginPassword;
    QString m_pendingLoginAccount;
    QString m_pendingChangeHint;
    bool m_autoRespondLoginPassword = false;
    bool m_autoLoginAfterChange = false;
    bool m_requirePasswordChange = false;
};

#endif  // GREETERWORKEK_H
