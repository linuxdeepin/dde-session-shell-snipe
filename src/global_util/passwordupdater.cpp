// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "passwordupdater.h"

#include <QAtomicInt>
#include <QByteArray>
#include <QDebug>
#include <QFile>
#include <QSharedPointer>
#include <QStringList>
#include <QThread>

#include <security/pam_appl.h>

#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <utility>

namespace {
// Domain accounts go straight to sssd/AD. Local password policy modules
// (pam_pwquality, pam_unix, pam_udcp) must not abort the transaction before
// pam_sss is reached. The dedicated service must exist; silently falling back
// to the shared login stack would reintroduce those local policy modules.
constexpr auto kPamService = "deepin-greeter-password";
constexpr auto kPamServiceDir = "/etc/pam.d/";

struct ChauthtokContext
{
    QString user;
    QString current;
    QString password;
    QString locale;
    PasswordUpdater::PromptState promptState;
    QAtomicInt aborted { 0 };
    QStringList messages;

    ~ChauthtokContext()
    {
        current.fill(QChar(0));
        current.clear();
        password.fill(QChar(0));
        password.clear();
    }
};

void freeResponses(int count, pam_response *responses)
{
    if (!responses)
        return;
    for (int i = 0; i < count; ++i) {
        if (responses[i].resp) {
            explicit_bzero(responses[i].resp, std::strlen(responses[i].resp));
            free(responses[i].resp);
        }
    }
    free(responses);
}

int conversation(int count, const pam_message **messages, pam_response **responses, void *data)
{
    auto *context = static_cast<ChauthtokContext *>(data);
    auto *reply = static_cast<pam_response *>(calloc(size_t(count), sizeof(pam_response)));
    if (!reply)
        return PAM_BUF_ERR;

    for (int i = 0; i < count; ++i) {
        const auto *message = messages[i];
        if (!message)
            continue;
        if (context->aborted.loadAcquire())
            break;
        if (message->msg_style == PAM_ERROR_MSG || message->msg_style == PAM_TEXT_INFO) {
            if (message->msg && message->msg[0] != '\0')
                context->messages.append(QString::fromUtf8(message->msg));
            continue;
        }
        if (message->msg_style != PAM_PROMPT_ECHO_OFF) {
            freeResponses(count, reply);
            return PAM_CONV_ERR;
        }

        const QString text = QString::fromUtf8(message->msg ? message->msg : "");
        const auto role = GreeterPasswordChange::classifyPrompt(text, context->locale);
        QString value;
        if (!PasswordUpdater::planResponse(role, context->promptState, context->current,
                                                 context->password, &value)) {
            freeResponses(count, reply);
            return PAM_CONV_ERR;
        }
        QByteArray valueBytes = value.toUtf8();
        reply[i].resp = strdup(valueBytes.constData());
        valueBytes.fill('\0');
        value.fill(QChar(0));
        value.clear();
        reply[i].resp_retcode = 0;
        if (!reply[i].resp) {
            freeResponses(count, reply);
            return PAM_BUF_ERR;
        }
    }

    if (context->aborted.loadAcquire()) {
        freeResponses(count, reply);
        return PAM_CONV_ERR;
    }
    *responses = reply;
    return PAM_SUCCESS;
}

QString pamError(pam_handle_t *handle, int result)
{
    return QString::fromUtf8(pam_strerror(handle, result));
}

class ChauthtokThread : public QThread
{
public:
    explicit ChauthtokThread(QSharedPointer<ChauthtokContext> context, QObject *parent)
        : QThread(parent)
        , m_context(std::move(context))
    {
    }

    PasswordUpdater::Result result = PasswordUpdater::Result::ProcessError;
    QStringList messages;

    void abort() { m_context->aborted.storeRelease(1); }

protected:
    void run() override
    {
        const QString servicePath = QString::fromLatin1(kPamServiceDir) + QLatin1String(kPamService);
        if (!QFile::exists(servicePath)) {
            qWarning() << "Required PAM service is missing:" << servicePath;
            result = PasswordUpdater::Result::ProcessError;
        } else {
            pam_handle_t *handle = nullptr;
            pam_conv conv { &conversation, m_context.data() };
            const QByteArray user = m_context->user.toUtf8();
            const QByteArray service(kPamService);
            int pamStatus = pam_start(service.constData(), user.constData(), &conv, &handle);
            if (pamStatus != PAM_SUCCESS) {
                messages = m_context->messages;
                if (messages.isEmpty())
                    messages.append(pamError(handle, pamStatus));
                if (handle)
                    pam_end(handle, pamStatus);
            } else {
                const QByteArray display = qgetenv("DISPLAY");
                pamStatus = pam_set_item(handle, PAM_TTY,
                                         display.isEmpty() ? ":0" : display.constData());
                if (pamStatus != PAM_SUCCESS) {
                    messages.append(pamError(handle, pamStatus));
                } else {
                    pamStatus = pam_authenticate(handle, 0);
                    if (pamStatus != PAM_SUCCESS && pamStatus != PAM_NEW_AUTHTOK_REQD) {
                        result = PasswordUpdater::classifyPamFailure(pamStatus, false);
                        messages = m_context->messages;
                        if (messages.isEmpty())
                            messages.append(pamError(handle, pamStatus));
                    } else {
                        const int account = pam_acct_mgmt(handle, 0);
                        if (account != PAM_SUCCESS && account != PAM_NEW_AUTHTOK_REQD) {
                            pamStatus = account;
                            messages = m_context->messages;
                            if (messages.isEmpty())
                                messages.append(pamError(handle, account));
                        } else {
                            // Force a change even if sssd has already cached the
                            // account as non-expired. That cache is the reason
                            // LightDM's retry no longer reaches pam_chauthtok.
                            pamStatus = pam_chauthtok(handle, 0);
                            if (pamStatus == PAM_SUCCESS && !m_context->promptState.sentNew) {
                                // No replacement was sent, so success cannot mean
                                // the password changed. Do not auto-login with
                                // stale data.
                                result = PasswordUpdater::Result::ProcessError;
                            } else if (pamStatus == PAM_SUCCESS) {
                                result = PasswordUpdater::Result::Success;
                            } else {
                                messages = m_context->messages;
                                if (messages.isEmpty())
                                    messages.append(pamError(handle, pamStatus));
                                result = PasswordUpdater::classifyPamFailure(
                                    pamStatus, m_context->promptState.sentNew);
                            }
                        }
                    }
                }
                pam_end(handle, pamStatus);
            }
        }

        m_context->current.fill(QChar(0));
        m_context->current.clear();
        m_context->password.fill(QChar(0));
        m_context->password.clear();
    }

private:
    QSharedPointer<ChauthtokContext> m_context;
};
}

bool PasswordUpdater::planResponse(GreeterPasswordChange::Input role,
                                         PromptState &state, const QString &current,
                                         const QString &replacement, QString *response)
{
    if (!response)
        return false;

    switch (role) {
    case GreeterPasswordChange::Input::Current:
        *response = current;
        return true;
    case GreeterPasswordChange::Input::New:
        if (state.sentNew)
            return false;
        state.sentNew = true;
        *response = replacement;
        return true;
    case GreeterPasswordChange::Input::Confirmation:
        if (!state.sentNew || state.sentConfirmation)
            return false;
        state.sentConfirmation = true;
        *response = replacement;
        return true;
    default:
        return false;
    }
}

PasswordUpdater::Result PasswordUpdater::classifyPamFailure(int pamStatus,
                                                             bool replacementSent)
{
    switch (pamStatus) {
    case PAM_AUTH_ERR:
    case PAM_CRED_INSUFFICIENT:
    case PAM_PERM_DENIED:
    case PAM_AUTHTOK_ERR:
    case PAM_MAXTRIES:
        return replacementSent ? Result::NewPasswordRejected
                               : Result::CurrentPasswordRejected;
    default:
        return Result::ProcessError;
    }
}

PasswordUpdater::PasswordUpdater(QObject *parent)
    : QObject(parent)
{
}

PasswordUpdater::~PasswordUpdater()
{
    abort();
    for (const auto &thread : std::as_const(m_threads)) {
        if (!thread)
            continue;
        if (thread->isRunning() && !thread->wait(5000)) {
            // Never delete a running QThread: Qt aborts the process. Leaking
            // the thread at shutdown is safer than crashing the greeter.
            qWarning() << "Leaving a running PAM transaction at shutdown";
            continue;
        }
        delete thread;
    }
    m_threads.clear();
}

bool PasswordUpdater::hasRunningThreads() const
{
    for (const auto &thread : m_threads) {
        if (thread && thread->isRunning())
            return true;
    }
    return false;
}

quint64 PasswordUpdater::start(const QString &user, const QString &current,
                                     const QString &password, const QString &locale)
{
    abort();
    if (hasRunningThreads()) {
        qWarning() << "Cannot start a password change while a previous PAM transaction is running";
        return 0;
    }
    const quint64 generation = ++m_generation;
    auto context = QSharedPointer<ChauthtokContext>::create();
    context->user = user;
    context->current = current;
    context->password = password;
    context->locale = locale;

    auto *thread = new ChauthtokThread(context, nullptr);
    m_threads.append(thread);
    connect(thread, &QThread::finished, this, [this, thread, generation] {
        for (auto it = m_threads.begin(); it != m_threads.end(); ++it) {
            if (it->data() == thread) {
                m_threads.erase(it);
                break;
            }
        }
        const auto result = thread->result;
        const QStringList messages = thread->messages;
        if (generation != m_generation) {
            if (result == PasswordUpdater::Result::Success)
                qWarning() << "PAM password change committed after cancellation";
            thread->deleteLater();
            return;
        }
        thread->deleteLater();
        emit finished(generation, result, messages);
    });
    thread->start();
    return generation;
}

void PasswordUpdater::abort()
{
    ++m_generation;
    for (const auto &thread : std::as_const(m_threads)) {
        if (auto *chauthtok = static_cast<ChauthtokThread *>(thread.data()))
            chauthtok->abort();
    }
}
