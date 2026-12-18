// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "greeterpasswordchange.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QThread>

// Runs the direct pam_chauthtok transaction for domain accounts. LightDM runs
// its own pam_chauthtok as root and races local policy modules before sssd is
// reached, so the greeter changes domain passwords in this process from the
// first submission instead of resuming LightDM's conversation.
class PasswordUpdater : public QObject
{
    Q_OBJECT
public:
    // Outcome of a direct pam_chauthtok transaction. The distinction lets the
    // caller keep the verified current password only when PAM accepted it.
    enum class Result {
        Success,
        CurrentPasswordRejected, // failed before the replacement was accepted
        NewPasswordRejected,     // failed after the replacement was sent
        ProcessError,            // PAM setup or account-management failure
    };
    Q_ENUM(Result)

    struct PromptState
    {
        bool sentNew = false;
        bool sentConfirmation = false;
    };

    // Shared, testable prompt-to-credential mapping. Unknown or out-of-order
    // prompts abort instead of sending a credential to the wrong question.
    static bool planResponse(GreeterPasswordChange::Input role, PromptState &state,
                             const QString &current, const QString &replacement,
                             QString *response);

    // Only credential/policy rejections should clear the verified current
    // password. Service or setup failures must not masquerade as a bad current
    // password.
    static Result classifyPamFailure(int pamStatus, bool replacementSent);

    explicit PasswordUpdater(QObject *parent = nullptr);
    ~PasswordUpdater() override;

    // Starts a new transaction and returns its generation. The caller must not
    // retain the password after this call.
    quint64 start(const QString &user, const QString &current, const QString &password,
                  const QString &locale);
    void abort();

signals:
    // Ordered PAM_ERROR_MSG / PAM_TEXT_INFO texts collected during the
    // transaction (never prompts or credentials). Translation decides which
    // known message to show; unknown text is never returned raw.
    void finished(quint64 generation, PasswordUpdater::Result result,
                  const QStringList &messages);

private:
    bool hasRunningThreads() const;
    quint64 m_generation = 0;
    QList<QPointer<QThread>> m_threads;
};
