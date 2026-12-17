// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef RESETPASSWORDHELPER_H
#define RESETPASSWORDHELPER_H

#include <QObject>
#include <QTimer>
#include <QDBusPendingCallWatcher>

#include <DConfig>

#include <sys/types.h>

class ResetPasswordHelper : public QObject
{
    Q_OBJECT
public:
    enum ResetMethod {
        NoResetMethod = 0,
        VerificationCodeReset = 1,
        SecurityQuestionReset = 2,
        OfflineKeyReset = 4
    };

    explicit ResetPasswordHelper(QObject *parent = nullptr);

    void setCurrentUid(uid_t uid);
    bool isShowResetPasswordMessage() const;
    QString securityQuestionsConfig();
    void triggerResetPasswordByMethod(int method);

    void refreshAvailableMethods();
    void clearCache();
    void requestRefresh(bool force = false);
    int cachedResetMethods() const { return m_cachedResetMethods; }
    bool isMethodsCached() const { return m_methodsCached; }

signals:
    void requestSecurityQuestionReset();
    void resetDialogStateChanged(bool visible);
    void availableMethodsChanged(int methods);

private:
    void onAsyncQueryFinished(int gen = 0);
    void reloadDConfig();
    void onDConfigValueChanged(const QString &key);

    uid_t m_currentUid = 0;
    QString m_securityQuestionsConfig;
    bool m_securityQuestionsChecked = false;
    bool m_securityQuestionsConfigured = false;
    bool m_deferRefresh = false;

    int m_cachedResetMethods = NoResetMethod;
    bool m_methodsCached = false;
    int m_pendingAsyncCalls = 0;

    int m_cacheGeneration = 0;
    bool m_isRefreshingMethods = false;
    bool m_queryFailed = false;

    Dtk::Core::DConfig *m_dconfig = nullptr;
};

#endif // RESETPASSWORDHELPER_H
