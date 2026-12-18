// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QQueue>
#include <QTimer>

// Adapts the shared password-change form to LightDM's conversation for local
// accounts and to the direct PAM transaction for domain accounts. Only a
// completed PAM password change can authorize starting a session.
class GreeterPasswordChange : public QObject
{
    Q_OBJECT
public:
    explicit GreeterPasswordChange(QObject *parent = nullptr);
    bool active() const { return m_active; }
    bool busy() const { return m_busy; }
    bool currentRequired() const { return m_currentRequired; }
    bool domainAccount() const { return m_domainAccount; }
    bool passwordless() const { return m_passwordless; }
    static bool isReplacementPrompt(const QString &text, const QString &locale = {});
    static bool isExpiryMessage(const QString &text);
    // Prompt kinds are public so the direct pam_chauthtok fallback can answer
    // the same credential role that the LightDM conversation asks for.
    enum class Input { None, Current, New, Confirmation };
    static Input classifyPrompt(const QString &text, const QString &locale = {});
    // Passwordless accounts have a valid empty credential, rather than a
    // missing cached password. Do not infer this from current.isEmpty().
    void start(const QString &current = {}, const QString &locale = {}, bool passwordless = false,
               bool domainAccount = false);
    // Collect a complete PAM batch and respond on the next event turn.
    void prompt(const QString &text, bool secret);
    void message(bool error, const QString &translatedError = {});
    void submit(const QString &current, const QString &password,
                const QString &confirmation, const QString &hint);
    void resetIdleTimer();
    void cancel();
    void reset();
    // Preserve the verified current password while clearing the rejected
    // replacement after a terminal failure. Used by the direct PAM retry.
    void retry(const QString &current, const QString &error)
    {
        retry(current, error, m_passwordless, m_domainAccount, m_locale);
    }
    void retry(const QString &current, const QString &error, bool passwordless,
               bool domainAccount, const QString &locale);
    // Returns true only after both replacement-password responses were sent.
    bool finish(bool authenticated);
    QString takeHint();
    QString takeErrorDetail();
    QString currentSecret() const { return m_current; }
    bool currentRejected() const { return m_currentErrorReceived; }

signals:
    void formChanged(bool currentRequired, bool busy, const QString &error);
    void inputsCleared();
    void respond(const QString &password);
    void canceled();
    // Emitted after local validation. LightDM mode ignores it and follows PAM
    // prompts; direct PAM mode starts a new pam_chauthtok transaction.
    void credentialsReady(const QString &current, const QString &password, const QString &hint);

private:
    void respondToPrompts();
    void clearSecrets();
    bool m_currentRequired = true;
    bool m_passwordless = false;
    bool m_domainAccount = false;
    bool m_active = false;
    bool m_busy = false;
    bool m_submitted = false;
    bool m_confirmationSent = false;
    bool m_replacementSent = false;
    bool m_currentErrorReceived = false;
    bool m_errorReceived = false;
    QQueue<Input> m_pending;
    Input m_expected = Input::Current;
    quint64 m_generation = 0;

    QString m_current;
    QString m_password;
    QString m_hint;
    QString m_locale;
    // Most recent non-empty PAM error; a later empty message keeps it. Cleared
    // on submit() and reset(), and preserved by finish() for the caller.
    QString m_errorDetail;
    QTimer m_idleTimer;
    QTimer m_operationTimer;
    QTimer m_promptTimer;
};
