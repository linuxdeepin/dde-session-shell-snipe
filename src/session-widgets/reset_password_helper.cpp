// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "reset_password_helper.h"
#include "authcommon.h"
#include "auth_module.h"
#include "constants.h"
#include "dbusconstant.h"
#include "dconfig_helper.h"
#include "security_question_manager.h"

#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusReply>
#include <QFile>

#include <cstring>
#include <fcntl.h>
#include <unistd.h>

DCORE_USE_NAMESPACE

using namespace AuthCommon;

ResetPasswordHelper::ResetPasswordHelper(QObject *parent)
    : QObject(parent)
{
    m_dconfig = DConfig::create("org.deepin.dde.control-center",
                                "org.deepin.dde.control-center.accounts",
                                "", this);
    if (m_dconfig && m_dconfig->isValid()) {
        connect(m_dconfig, &DConfig::valueChanged, this, &ResetPasswordHelper::onDConfigValueChanged);
        m_securityQuestionsConfig = m_dconfig->value("securityQuestions", QStringLiteral("Enabled")).toString();
    } else {
        qCWarning(DDE_SHELL) << "DConfig::create failed, use default Enabled";
        m_securityQuestionsConfig = QStringLiteral("Enabled");
    }
}

void ResetPasswordHelper::reloadDConfig()
{
    if (!m_dconfig || !m_dconfig->isValid()) {
        qCWarning(DDE_SHELL) << "DConfig not available";
        return;
    }

    const QString newValue = m_dconfig->value("securityQuestions", QStringLiteral("Enabled")).toString();
    if (m_securityQuestionsConfig == newValue)
        return;

    const QString oldValue = m_securityQuestionsConfig;
    m_securityQuestionsConfig = newValue;

    if (!m_methodsCached)
        return;

    if (newValue == "Hidden") {
        if (m_cachedResetMethods & SecurityQuestionReset) {
            m_cachedResetMethods &= ~SecurityQuestionReset;
            emit availableMethodsChanged(m_cachedResetMethods);
        }
        return;
    }

    if (oldValue == "Hidden") {
        m_securityQuestionsChecked = false;
        m_securityQuestionsConfigured = false;
        return;
    }

    if (m_cachedResetMethods & SecurityQuestionReset) {
        emit availableMethodsChanged(m_cachedResetMethods);
    }
}

void ResetPasswordHelper::onDConfigValueChanged(const QString &key)
{
    if (key != "securityQuestions")
        return;

    const QString oldConfig = m_securityQuestionsConfig;
    reloadDConfig();
    if (m_securityQuestionsConfig == oldConfig)
        return;

    if (!m_methodsCached || m_securityQuestionsConfig == "Hidden")
        return;

    if (oldConfig == "Hidden") {
        refreshAvailableMethods();
    }
}

void ResetPasswordHelper::clearCache()
{
    m_securityQuestionsChecked = false;
    m_securityQuestionsConfigured = false;
    m_methodsCached = false;
    m_cachedResetMethods = NoResetMethod;
    m_pendingAsyncCalls = 0;
    m_isRefreshingMethods = false;
    m_queryFailed = false;

    m_deferRefresh = true;
    m_cacheGeneration++;
}

void ResetPasswordHelper::requestRefresh(bool force)
{
    m_deferRefresh = false;

    if (force) {
        m_methodsCached = false;
        m_cachedResetMethods = NoResetMethod;
        m_securityQuestionsChecked = false;
        m_securityQuestionsConfigured = false;
    }

    if (!m_methodsCached) {
        refreshAvailableMethods();
    }
}

void ResetPasswordHelper::setCurrentUid(uid_t uid)
{
    clearCache();
    m_currentUid = uid;
}

void ResetPasswordHelper::refreshAvailableMethods()
{
    if (m_deferRefresh) {
        return;
    }

    if (m_isRefreshingMethods) {
        return;
    }
    m_isRefreshingMethods = true;

    if (m_pendingAsyncCalls > 0) {
        m_isRefreshingMethods = false;
        return;
    }

    m_cachedResetMethods = NoResetMethod;
    m_methodsCached = false;
    m_pendingAsyncCalls = 0;
    m_securityQuestionsChecked = false;
    m_securityQuestionsConfigured = false;
    m_queryFailed = false;

    reloadDConfig();

    if (m_securityQuestionsConfig != "Hidden") {
        QDBusInterface accountsInter(DSS_DBUS::accountsService,
                                     QString(DSS_DBUS::accountsUserPath).arg(m_currentUid),
                                     DSS_DBUS::accountsUserInterface,
                                     QDBusConnection::systemBus());
        if (accountsInter.isValid()) {
            m_pendingAsyncCalls++;
            QDBusPendingCall asyncCall = accountsInter.asyncCall("GetSecretQuestions");
            QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(asyncCall, this);
            connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, gen = m_cacheGeneration] {
                if (gen != m_cacheGeneration) { watcher->deleteLater(); return; }
                QDBusPendingReply<QList<int>> reply = *watcher;
                if (reply.isValid()) {
                    const QList<int> questions = reply.value();
                    m_securityQuestionsConfigured = !(questions.size() == 1 && questions.first() == -1) && !questions.isEmpty();
                    m_securityQuestionsChecked = true;
                } else {
                    qCWarning(DDE_SHELL) << "Async GetSecretQuestions failed:" << reply.error().message();
                    m_queryFailed = true;
                }
                watcher->deleteLater();
                onAsyncQueryFinished();
            });
        } else {
            qCWarning(DDE_SHELL) << "Accounts interface is invalid for GetSecretQuestions";
            m_queryFailed = true;
        }
    }

    if (m_pendingAsyncCalls == 0) {
        m_isRefreshingMethods = false;
        if (m_queryFailed) {
            m_methodsCached = false;
            m_cachedResetMethods = NoResetMethod;
            emit availableMethodsChanged(m_cachedResetMethods);
            return;
        }

        int methods = NoResetMethod;
        if (m_securityQuestionsConfig != "Hidden" && m_securityQuestionsConfigured) {
            methods |= SecurityQuestionReset;
        }

        m_cachedResetMethods = methods;
        m_methodsCached = true;
        emit availableMethodsChanged(m_cachedResetMethods);
    }
}

void ResetPasswordHelper::onAsyncQueryFinished(int)
{
    if (m_pendingAsyncCalls <= 0) {
        m_pendingAsyncCalls = 0;
        m_isRefreshingMethods = false;
        return;
    }

    m_pendingAsyncCalls--;

    if (m_pendingAsyncCalls > 0) {
        return;
    }

    m_isRefreshingMethods = false;
    if (m_queryFailed) {
        m_methodsCached = false;
        m_cachedResetMethods = NoResetMethod;
        m_securityQuestionsChecked = false;
        m_securityQuestionsConfigured = false;
        emit availableMethodsChanged(m_cachedResetMethods);
        return;
    }

    int methods = NoResetMethod;

    if (m_securityQuestionsConfig != "Hidden" && m_securityQuestionsConfigured) {
        methods |= SecurityQuestionReset;
    }

    m_cachedResetMethods = methods;
    m_methodsCached = true;

    emit availableMethodsChanged(m_cachedResetMethods);
}

void ResetPasswordHelper::triggerResetPasswordByMethod(int method)
{
    if (method == SecurityQuestionReset) {
        reloadDConfig();
        if (m_securityQuestionsConfig == "Disabled")
            return;
        emit resetDialogStateChanged(true);
        emit requestSecurityQuestionReset();
    }
}

bool ResetPasswordHelper::isShowResetPasswordMessage() const
{
    return QFile::exists(DEEPIN_DEEPINID_DAEMON_PATH)
            && !findTrustedHelperExecutable(QStringLiteral("dde-security-question-helper")).isEmpty()
            && m_currentUid <= 9999
            && !IsCommunitySystem;
}

QString ResetPasswordHelper::securityQuestionsConfig()
{
    if (m_dconfig && m_dconfig->isValid()) {
        m_securityQuestionsConfig = m_dconfig->value("securityQuestions", QStringLiteral("Enabled")).toString();
    }
    return m_securityQuestionsConfig;
}
