// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "security_question_manager.h"
#include "sessionbasemodel.h"
#include "authcommon.h"
#include "dbusconstant.h"

#include <memory>
#include <signal.h>
#include <unistd.h>

#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusReply>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcessEnvironment>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>

namespace {

void stopProcessAsync(QProcess *process, bool killImmediately, int graceMs)
{
    if (!process) {
        return;
    }

    process->disconnect();
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
        return;
    }

    QObject::connect(process, &QProcess::finished, process, &QObject::deleteLater);
    if (killImmediately) {
        process->kill();
    } else {
        process->terminate();
    }

    QTimer::singleShot(graceMs, process, [process]() {
        if (process->state() != QProcess::NotRunning) {
            process->kill();
        }
    });
    QTimer::singleShot(graceMs + 1500, process, [process]() {
        if (process->state() != QProcess::NotRunning) {
            qCWarning(DDE_SHELL) << "Security question process is still running after cleanup:"
                                 << process->program() << process->processId();
        }
    });
}

// Sogou/CPIS 是通过私有会话总线 D-Bus 激活的服务，会脱离 fcitx5 继续驻留并
// 保持与私有总线的连接，导致 Sogou 状态栏残留、私有 dbus-daemon 无法退出。
// 仅终止连接到本次私有总线的 CPIS 服务。
void terminatePrivateBusServices(const QString &busAddress)
{
    if (busAddress.isEmpty()) {
        return;
    }

    const QString cpisBinPrefix = QStringLiteral("/opt/apps/com.cpis/bin/");
    const QStringList cpisServices {
        QStringLiteral("cpis-panel-service"),
        QStringLiteral("cpis-engine-service"),
        QStringLiteral("cpis-hotkey-service")
    };
    const uid_t currentUid = ::geteuid();
    const QString connectionName = QStringLiteral("dde-session-shell-sq-cleanup-%1").arg(qHash(busAddress));
    QDBusConnection privateBus = QDBusConnection::connectToBus(busAddress, connectionName);
    if (!privateBus.isConnected()) {
        QDBusConnection::disconnectFromBus(connectionName);
        return;
    }

    const QDBusMessage listNamesMsg = QDBusMessage::createMethodCall(
            QStringLiteral("org.freedesktop.DBus"),
            QStringLiteral("/org/freedesktop/DBus"),
            QStringLiteral("org.freedesktop.DBus"),
            QStringLiteral("ListNames"));
    const QDBusMessage listNamesReply = privateBus.call(listNamesMsg, QDBus::Block, 1000);
    if (listNamesReply.type() != QDBusMessage::ReplyMessage || listNamesReply.arguments().isEmpty()) {
        QDBusConnection::disconnectFromBus(connectionName);
        return;
    }

    const QStringList names = listNamesReply.arguments().constFirst().toStringList();
    QSet<qint64> terminatedPids;
    for (const QString &name : names) {
        if (name == QLatin1String("org.freedesktop.DBus")) {
            continue;
        }

        QDBusMessage pidMsg = QDBusMessage::createMethodCall(
                QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("/org/freedesktop/DBus"),
                QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("GetConnectionUnixProcessID"));
        pidMsg << name;
        const QDBusMessage pidReply = privateBus.call(pidMsg, QDBus::Block, 1000);
        if (pidReply.type() != QDBusMessage::ReplyMessage || pidReply.arguments().isEmpty()) {
            continue;
        }

        bool ok = false;
        const qint64 pid = pidReply.arguments().constFirst().toLongLong(&ok);
        if (!ok || pid <= 1 || pid == ::getpid() || terminatedPids.contains(pid)) {
            continue;
        }

        const QFileInfo procEntry(QStringLiteral("/proc/%1").arg(pid));
        if (!procEntry.exists() || procEntry.ownerId() != static_cast<uint>(currentUid)) {
            continue;
        }
        const QString exePath = QFileInfo(QStringLiteral("/proc/%1/exe").arg(pid)).symLinkTarget();
        if (!exePath.startsWith(cpisBinPrefix)) {
            continue;
        }
        const QString serviceName = QFileInfo(exePath).fileName();
        if (!cpisServices.contains(serviceName)) {
            continue;
        }

        qCInfo(DDE_SHELL) << "Stopping private bus IME service:" << serviceName << "pid:" << pid;
        ::kill(static_cast<pid_t>(pid), SIGTERM);
        terminatedPids.insert(pid);
    }

    QDBusConnection::disconnectFromBus(connectionName);
}

bool isWritableDir(const QString &path)
{
    QDir dir;
    if (!dir.mkpath(path)) {
        return false;
    }
    const QString probePath = QDir(path).filePath(QStringLiteral(".dde-session-shell-write-test-XXXXXX"));
    QTemporaryFile probe(probePath);
    probe.setAutoRemove(true);
    return probe.open();
}

}

QString findTrustedHelperExecutable(const QString &name)
{
    // Greeter inherits environment variables from its launcher. Do not allow
    // user-writable PATH entries to select security-question infrastructure.
    const QStringList trustedPaths {
        QStringLiteral("/usr/bin"),
        QStringLiteral("/usr/sbin"),
        QStringLiteral("/usr/libexec")
    };
    const QString executable = QStandardPaths::findExecutable(name, trustedPaths);
    if (executable.isEmpty()) {
        return {};
    }

    const QFileInfo info(executable);
    if (!info.isFile() || !info.isExecutable()) {
        return {};
    }
    return info.canonicalFilePath();
}


SecurityQuestionManager::SecurityQuestionManager(SessionBaseModel *model, QObject *parent)
    : QObject(parent)
    , m_model(model)
{
}

SecurityQuestionManager::~SecurityQuestionManager()
{
    blockSignals(true);
    cleanup();
}

void SecurityQuestionManager::cleanup()
{
    const bool hadDialog = m_hasResetPasswordDialog || m_flowInProgress;
    m_flowInProgress = false;
    m_imeStage = 0;
    m_pendingPayload.clear();

    if (m_imePollTimer) {
        m_imePollTimer->stop();
    }

    if (m_securityQuestionHelperProcess) {
        m_securityQuestionHelperProcess->disconnect();
    }

    cleanupSecurityQuestionHelper();
    m_imeHome.clear();
    stopImeInfrastructure();

    m_hasResetPasswordDialog = false;
    if (hadDialog) {
        emit resetPasswordDialogStateChanged(false);
        emit requestTryGrabKeyboard(false);
    }
}

QString SecurityQuestionManager::prepareIsolatedImeHome()
{
    const QString home = QDir::homePath();
    const QString configDir = QDir(home).filePath(QStringLiteral(".config"));
    if (isWritableDir(configDir)) {
        return QString();
    }

    // lightdm 的 $HOME/.config 可能由 root 创建且不可写，导致 fcitx5 无法创建
    // profile、Sogou/CPIS 无法初始化用户配置（Engine not initialized）。
    // 仅对 greeter 场景的私有总线/fcitx 子进程切换到可写的 HOME/XDG 目录，
    // 不修改 greeter 本身及 helper 的环境。
    QStringList candidates;
    candidates << QDir(home).filePath(QStringLiteral(".local/share/dde-session-shell/ime-home"));
    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!runtimeDir.isEmpty()) {
        candidates << QDir(runtimeDir).filePath(QStringLiteral("dde-session-shell/ime-home"));
    }
    candidates << QDir::tempPath() + QStringLiteral("/dde-session-shell-ime-home-%1").arg(::geteuid());

    for (const QString &candidate : candidates) {
        if (!isWritableDir(candidate)) {
            continue;
        }
        const QFileInfo info(candidate);
        if (!info.isDir() || info.isSymLink()
            || info.ownerId() != static_cast<uint>(::geteuid())) {
            continue;
        }
        const QString config = QDir(candidate).filePath(QStringLiteral(".config"));
        const QString data = QDir(candidate).filePath(QStringLiteral(".local/share"));
        const QString cache = QDir(candidate).filePath(QStringLiteral(".cache"));
        if (!isWritableDir(config) || !isWritableDir(data) || !isWritableDir(cache)) {
            continue;
        }
        QFile::setPermissions(candidate, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                           | QFileDevice::ExeOwner);
        qCInfo(DDE_SHELL) << "IME config dir is not writable, using isolated IME home:" << candidate;
        return candidate;
    }

    qCWarning(DDE_SHELL) << "Failed to prepare a writable IME home, keep original HOME:" << home;
    return QString();
}

void SecurityQuestionManager::applyImeEnvironment(QProcessEnvironment &env) const
{
    if (m_imeHome.isEmpty()) {
        return;
    }
    env.insert(QStringLiteral("HOME"), m_imeHome);
    env.insert(QStringLiteral("XDG_CONFIG_HOME"), QDir(m_imeHome).filePath(QStringLiteral(".config")));
    env.insert(QStringLiteral("XDG_DATA_HOME"), QDir(m_imeHome).filePath(QStringLiteral(".local/share")));
    env.insert(QStringLiteral("XDG_CACHE_HOME"), QDir(m_imeHome).filePath(QStringLiteral(".cache")));
}

void SecurityQuestionManager::resetDialogState()
{
    if (m_imePollTimer) {
        m_imePollTimer->stop();
    }
    m_imeStage = 0;
    m_flowInProgress = false;
    m_hasResetPasswordDialog = false;
    emit resetPasswordDialogStateChanged(false);
    emit requestTryGrabKeyboard(false);
}

void SecurityQuestionManager::setDialogState(bool visible)
{
    m_hasResetPasswordDialog = visible;
    emit resetPasswordDialogStateChanged(visible);
}

void SecurityQuestionManager::handleRequestReset(uid_t uid)
{
    std::shared_ptr<User> currentUser = m_model->currentUser();
    if (!currentUser) {
        qCWarning(DDE_SHELL) << "handleRequestReset: currentUser is null, abort reset";
        resetDialogState();
        return;
    }

    qCInfo(DDE_SHELL) << "Security question reset requested for user:"
                       << currentUser->name()
                       << "uid:" << uid;

    QDBusInterface userInter(DSS_DBUS::accountsService,
                             QString(DSS_DBUS::accountsUserPath).arg(uid),
                             DSS_DBUS::accountsUserInterface,
                             QDBusConnection::systemBus());
    QDBusReply<QList<int>> questionsReply = userInter.call("GetSecretQuestions");

    if (!questionsReply.isValid() || (questionsReply.value().size() == 1 && questionsReply.value().first() == -1)) {
        qCWarning(DDE_SHELL) << "No security questions set for current user, skip reset password";
        resetDialogState();
        return;
    }

    QJsonArray questionArray;
    for (const int index : questionsReply.value()) {
        questionArray.append(index);
    }

    bool sqLocked = false;
    int sqMaxTries = 0;
    int sqNumFailures = 0;
    QString sqUnlockTime;
    QDBusMessage sqLimitsMsg = QDBusMessage::createMethodCall(
        DSS_DBUS::accountsService,
        QString(DSS_DBUS::accountsUserPath).arg(uid),
        DSS_DBUS::accountsUserInterface,
        "GetSqLimits");
    QDBusMessage sqLimitsReply = QDBusConnection::systemBus().call(sqLimitsMsg);
    if (sqLimitsReply.type() == QDBusMessage::ReplyMessage && sqLimitsReply.arguments().size() >= 4) {
        sqLocked = sqLimitsReply.arguments().at(0).toBool();
        sqMaxTries = sqLimitsReply.arguments().at(1).toInt();
        sqNumFailures = sqLimitsReply.arguments().at(2).toInt();
        sqUnlockTime = sqLimitsReply.arguments().at(3).toString();
    }

    if (sqMaxTries <= 0)
        sqMaxTries = 10;

    int remainingAttempts = sqMaxTries - sqNumFailures;
    if (sqLocked) remainingAttempts = 0;

    qCInfo(DDE_SHELL) << "Security question limits: locked=" << sqLocked
                       << "maxTries=" << sqMaxTries << "numFailures=" << sqNumFailures
                       << "remainingAttempts=" << remainingAttempts
                       << "unlockTime=" << sqUnlockTime;

    QJsonObject payload {
        { QStringLiteral("questions"), questionArray },
        { QStringLiteral("isLock"), m_model->appType() == AuthCommon::Lock },
        { QStringLiteral("uid"), static_cast<int>(uid) },
        { QStringLiteral("userName"), currentUser->name() },
        { QStringLiteral("fullName"), currentUser->displayName() },
        { QStringLiteral("remainingAttempts"), remainingAttempts },
        { QStringLiteral("maxTries"), sqMaxTries },
        { QStringLiteral("locked"), sqLocked },
        { QStringLiteral("unlockTime"), sqUnlockTime }
    };

    const QByteArray payloadData = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    startSecurityQuestionFlow(QString::fromUtf8(payloadData));
}

void SecurityQuestionManager::startSecurityQuestionFlow(const QString &payloadData)
{
    if (m_flowInProgress) {
        qCWarning(DDE_SHELL) << "Security question flow already in progress, skipping";
        return;
    }

    const bool isLock = (m_model->appType() == AuthCommon::Lock);

    m_flowInProgress = true;
    m_hasResetPasswordDialog = true;
    m_pendingPayload = payloadData;
    emit resetPasswordDialogStateChanged(true);

    if (isLock) {
        qCInfo(DDE_SHELL) << "Security question (lock): using existing session bus for IME,"
                           << "bus:" << QProcessEnvironment::systemEnvironment().value("DBUS_SESSION_BUS_ADDRESS");
        startHelperAfterIme();
    } else {
        qCInfo(DDE_SHELL) << "Security question (greeter): starting IME infrastructure asynchronously";
        startImeAsync();
    }
}

void SecurityQuestionManager::startImeAsync()
{
    stopImeInfrastructure();
    m_imeStage = 0;
    m_imePollCount = 0;
    m_imeHome = prepareIsolatedImeHome();

    const QString dbusDaemon = findTrustedHelperExecutable(QStringLiteral("dbus-daemon"));
    if (dbusDaemon.isEmpty()) {
        qCWarning(DDE_SHELL) << "dbus-daemon not found, cannot start IME infrastructure";
        resetDialogState();
        return;
    }

    auto *busProcess = new QProcess(this);
    busProcess->setProcessChannelMode(QProcess::MergedChannels);
    // 私有总线上的 D-Bus 激活服务（如 Sogou/CPIS）会继承 dbus-daemon 的环境，
    // 因此隔离 HOME 也需要应用到私有总线进程。
    if (!m_imeHome.isEmpty()) {
        QProcessEnvironment busEnv = QProcessEnvironment::systemEnvironment();
        applyImeEnvironment(busEnv);
        busProcess->setProcessEnvironment(busEnv);
    }
    m_securityQuestionBusProcess = busProcess;

    connect(busProcess, &QProcess::started, this, [this, busProcess]() {
        if (m_securityQuestionBusProcess != busProcess) return;
        if (m_imeStage < 1) m_imeStage = 1;
    });
    connect(busProcess, &QProcess::readyReadStandardOutput, this, [this, busProcess]() {
        if (m_securityQuestionBusProcess != busProcess) return;
        if (m_imeStage > 1) return;
        const QString address = QString::fromLocal8Bit(busProcess->readAllStandardOutput().split('\n').first()).trimmed();
        if (address.isEmpty()) return;
        m_imeStage = 2;
        m_securityQuestionBusAddress = address;
        continueImeSetup();
    });
    connect(busProcess, QOverload<QProcess::ProcessError>::of(&QProcess::errorOccurred), this, [this, busProcess](QProcess::ProcessError) {
        if (m_securityQuestionBusProcess != busProcess) return;
        qCWarning(DDE_SHELL) << "Failed to start private session bus";
        stopImeInfrastructure();
        m_imeStage = -1;
        resetDialogState();
    });

    busProcess->start(dbusDaemon, QStringList()
                      << QStringLiteral("--session")
                      << QStringLiteral("--nofork")
                      << QStringLiteral("--print-address=1"));

    const QPointer<QProcess> busGuard(busProcess);
    QTimer::singleShot(3000, this, [this, busGuard] {
        if (busGuard && m_securityQuestionBusProcess == busGuard) {
            onImeTimeout();
        }
    });
}

void SecurityQuestionManager::continueImeSetup()
{
    if (!m_flowInProgress) {
        return;
    }

    if (m_imeStage == 2) {
        qCInfo(DDE_SHELL) << "Private session bus ready, address:" << m_securityQuestionBusAddress
                           << "original bus:" << QProcessEnvironment::systemEnvironment().value("DBUS_SESSION_BUS_ADDRESS");

        m_fcitxExecutable = findTrustedHelperExecutable(QStringLiteral("fcitx5"));
        m_fcitxRemoteExecutable = findTrustedHelperExecutable(QStringLiteral("fcitx5-remote"));
        bool isFcitx5 = !m_fcitxExecutable.isEmpty() && !m_fcitxRemoteExecutable.isEmpty();
        if (!isFcitx5) {
            m_fcitxExecutable = findTrustedHelperExecutable(QStringLiteral("fcitx"));
            m_fcitxRemoteExecutable = findTrustedHelperExecutable(QStringLiteral("fcitx-remote"));
        }
        if (m_fcitxExecutable.isEmpty() || m_fcitxRemoteExecutable.isEmpty()) {
            qCWarning(DDE_SHELL) << "fcitx executable or remote command not found";
            stopImeInfrastructure();
            m_imeStage = -1;
            resetDialogState();
            return;
        }

        auto *fcitxProcess = new QProcess(this);
        QProcessEnvironment fcitxEnv = QProcessEnvironment::systemEnvironment();
        applyImeEnvironment(fcitxEnv);
        fcitxEnv.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), m_securityQuestionBusAddress);
        fcitxEnv.insert(QStringLiteral("DBUS_FATAL_WARNINGS"), QStringLiteral("0"));
        fcitxProcess->setProcessEnvironment(fcitxEnv);
        m_securityQuestionFcitxProcess = fcitxProcess;

        connect(fcitxProcess, &QProcess::started, this, [this, fcitxProcess]() {
            if (m_securityQuestionFcitxProcess != fcitxProcess) return;
            m_imeStage = 3;
            m_imePollCount = 0;
            if (!m_imePollTimer) {
                m_imePollTimer = new QTimer(this);
                m_imePollTimer->setInterval(300);
                connect(m_imePollTimer, &QTimer::timeout, this, &SecurityQuestionManager::continueImeSetup);
            }
            m_imePollTimer->start();
        });
        connect(fcitxProcess, QOverload<QProcess::ProcessError>::of(&QProcess::errorOccurred), this, [this, fcitxProcess](QProcess::ProcessError) {
            if (m_securityQuestionFcitxProcess != fcitxProcess) return;
            qCWarning(DDE_SHELL) << "Failed to start fallback fcitx";
            stopImeInfrastructure();
            m_imeStage = -1;
            resetDialogState();
        });
        connect(fcitxProcess, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
                [this, fcitxProcess](int exitCode, QProcess::ExitStatus exitStatus) {
            if (m_securityQuestionFcitxProcess != fcitxProcess) return;
            if (m_imeStage >= 3 && m_flowInProgress) {
                qCWarning(DDE_SHELL) << "Security question fcitx exited unexpectedly, exitCode:"
                                     << exitCode << "exitStatus:" << exitStatus;
            }
        });

        const QString daemonFlag = isFcitx5 ? QStringLiteral("-D") : QStringLiteral("-d");
        fcitxProcess->start(m_fcitxExecutable, {daemonFlag});
        return;
    }

    if (m_imeStage == 3) {
        if (!m_imePollTimer
            || !m_securityQuestionFcitxProcess
            || m_fcitxRemoteExecutable.isEmpty()) {
            return;
        }

        if (m_imePollCount * 300 >= 5000) {
            m_imePollTimer->stop();
            qCWarning(DDE_SHELL) << "Fallback fcitx did not become reachable within 5s";
            m_imeStage = 4;
            startHelperAfterIme();
            return;
        }

        m_imePollCount++;
        if (m_fcitxRemoteCheck) {
            QProcess *previousCheck = m_fcitxRemoteCheck;
            m_fcitxRemoteCheck = nullptr;
            previousCheck->disconnect(this);
            previousCheck->kill();
            previousCheck->waitForFinished(500);
            previousCheck->deleteLater();
        }
        auto *remoteCheck = new QProcess(this);
        m_fcitxRemoteCheck = remoteCheck;
        QProcessEnvironment remoteEnv = QProcessEnvironment::systemEnvironment();
        applyImeEnvironment(remoteEnv);
        remoteEnv.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), m_securityQuestionBusAddress);
        remoteCheck->setProcessEnvironment(remoteEnv);
        remoteCheck->setProgram(m_fcitxRemoteExecutable);
        remoteCheck->setArguments(QStringList());

        connect(remoteCheck, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, [this, remoteCheck]() {
            const QString state = QString::fromLocal8Bit(remoteCheck->readAllStandardOutput().trimmed());
            remoteCheck->deleteLater();
            if (m_fcitxRemoteCheck == remoteCheck) {
                m_fcitxRemoteCheck = nullptr;
            }
            if (m_imeStage != 3) return;
            if (!state.isEmpty()) {
                m_imePollTimer->stop();
                qCInfo(DDE_SHELL) << "Fallback fcitx is reachable, state:" << state;
                m_imeStage = 4;
                startHelperAfterIme();
            }
        });

        remoteCheck->start();
        return;
    }
}

void SecurityQuestionManager::onImeTimeout()
{
    if (m_imeStage >= 0 && m_imeStage < 4) {
        qCWarning(DDE_SHELL) << "IME infrastructure setup timed out, stage:" << m_imeStage;
        stopImeInfrastructure();
        m_imeStage = -1;
        resetDialogState();
    }
}

void SecurityQuestionManager::startHelperAfterIme()
{
    if (!startSecurityQuestionHelper(m_pendingPayload)) {
        qCWarning(DDE_SHELL) << "Failed to start security question helper process";
        stopImeInfrastructure();
        resetDialogState();
        return;
    }

    if (!m_securityQuestionHelperProcess) {
        qCWarning(DDE_SHELL) << "Security question helper process is null after start";
        cleanupSecurityQuestionHelper();
        stopImeInfrastructure();
        resetDialogState();
        return;
    }

    connect(m_securityQuestionHelperProcess, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, &SecurityQuestionManager::onHelperFinished);
    connect(m_securityQuestionHelperProcess, &QProcess::errorOccurred,
            this, &SecurityQuestionManager::onHelperError);

    m_securityQuestionHelperProcess->start();
    qCInfo(DDE_SHELL) << "Security question helper started asynchronously";
}

void SecurityQuestionManager::onHelperFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    if (!m_flowInProgress) return;
    m_flowInProgress = false;

    const QByteArray stdOut = m_securityQuestionHelperProcess->readAllStandardOutput().trimmed();
    const QByteArray stdErr = m_securityQuestionHelperProcess->readAllStandardError().trimmed();
    qCInfo(DDE_SHELL) << "Security question helper finished, exitCode:" << exitCode << "exitStatus:" << exitStatus;
    if (!stdErr.isEmpty()) {
        qCInfo(DDE_SHELL) << "Security question helper stderr:\n" << QString::fromLocal8Bit(stdErr);
    }

    stopImeInfrastructure();

    cleanupSecurityQuestionHelper();
    m_hasResetPasswordDialog = false;
    emit resetPasswordDialogStateChanged(false);
    emit requestTryGrabKeyboard(false);

    if (stdOut.isEmpty()) {
        qCInfo(DDE_SHELL) << "Security question dialog cancelled";
        emit resetPasswordComplete(false);
        return;
    }

    QJsonParseError parseError;
    const QJsonDocument resultDoc = QJsonDocument::fromJson(stdOut, &parseError);
    if (parseError.error != QJsonParseError::NoError || !resultDoc.isObject()) {
        qCWarning(DDE_SHELL) << "Failed to parse security question helper output:" << parseError.errorString();
        emit resetPasswordComplete(false);
        return;
    }

    const QJsonObject result = resultDoc.object();

    if (result.value(QStringLiteral("passwordChanged")).toBool()) {
        qCInfo(DDE_SHELL) << "Security question reset: password changed successfully";
        m_model->setPasswordResetByRequest(false);
        emit resetPasswordComplete(true);
        return;
    }

    if (!result.value(QStringLiteral("accepted")).toBool()) {
        qCInfo(DDE_SHELL) << "Security question dialog cancelled";
        emit resetPasswordComplete(false);
        return;
    }

    if (!result.value(QStringLiteral("verified")).toBool(true)) {
        qCWarning(DDE_SHELL) << "Security question verification failed in helper";
        emit resetPasswordComplete(false);
        return;
    }

    emit resetPasswordComplete(false);
}

void SecurityQuestionManager::onHelperError(QProcess::ProcessError error)
{
    if (!m_flowInProgress) return;

    qCWarning(DDE_SHELL) << "Security question helper error:" << error;
    if (m_securityQuestionHelperProcess) {
        m_securityQuestionHelperProcess->disconnect();
    }
    stopImeInfrastructure();
    cleanupSecurityQuestionHelper();
    resetDialogState();
    emit resetPasswordComplete(false);
}

QString SecurityQuestionManager::securityQuestionHelperExecutable() const
{
    return findTrustedHelperExecutable(QStringLiteral("dde-security-question-helper"));
}

bool SecurityQuestionManager::startSecurityQuestionHelper(const QString &payload)
{
    cleanupSecurityQuestionHelper();

    const QString helperExecutable = securityQuestionHelperExecutable();
    const QStringList helperArgs = {QStringLiteral("--payload-stdin")};
    if (helperExecutable.isEmpty()) {
        return false;
    }

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    process->setInputChannelMode(QProcess::ManagedInputChannel);

    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();

    QString imModule = QStringLiteral("fcitx");
    if (!findTrustedHelperExecutable(QStringLiteral("fcitx5")).isEmpty()) {
        imModule = QStringLiteral("fcitx5");
    }

    environment.insert(QStringLiteral("GTK_IM_MODULE"), imModule);
    environment.insert(QStringLiteral("QT_IM_MODULE"), imModule);
    environment.insert(QStringLiteral("XMODIFIERS"), QStringLiteral("@im=%1").arg(imModule));
    environment.insert(QStringLiteral("INPUT_METHOD"), imModule);

    if (m_model->appType() != AuthCommon::Lock && !m_securityQuestionBusAddress.isEmpty()) {
        environment.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), m_securityQuestionBusAddress);
    }

    process->setProcessEnvironment(environment);
    process->setProgram(helperExecutable);
    process->setArguments(helperArgs);

    struct PayloadWriteState {
        QByteArray payload;
        qsizetype offset = 0;
        bool closed = false;
    };
    const auto writeState = std::make_shared<PayloadWriteState>();
    writeState->payload = payload.toUtf8();

    const auto writeNextChunk = [process, writeState]() {
        if (writeState->closed) {
            return;
        }

        while (writeState->offset < writeState->payload.size()) {
            const qint64 written = process->write(writeState->payload.constData() + writeState->offset,
                                                  writeState->payload.size() - writeState->offset);
            if (written < 0) {
                process->closeWriteChannel();
                writeState->closed = true;
                return;
            }
            if (written == 0) {
                return;
            }
            writeState->offset += written;
        }

        process->closeWriteChannel();
        writeState->closed = true;
    };

    connect(process, &QProcess::started, process, [writeNextChunk] {
        writeNextChunk();
    });
    connect(process, &QProcess::bytesWritten, process, [writeNextChunk](qint64) {
        writeNextChunk();
    });

    m_securityQuestionHelperProcess = process;
    return true;
}

void SecurityQuestionManager::cleanupSecurityQuestionHelper()
{
    if (m_securityQuestionHelperProcess) {
        QProcess *process = m_securityQuestionHelperProcess;
        m_securityQuestionHelperProcess = nullptr;
        if (process->state() != QProcess::NotRunning) {
            const qint64 pid = process->processId();
            qCInfo(DDE_SHELL) << "Cleaning up security question helper asynchronously, pid:" << pid;
            stopProcessAsync(process, false, 500);
        } else {
            process->disconnect();
            process->deleteLater();
        }

        if (m_securityQuestionFcitxAclSet) {
            setFcitxSocketAcl(QStringLiteral("deepin-daemon"), m_securityQuestionFcitxAclUid, false);
            m_securityQuestionFcitxAclSet = false;
            m_securityQuestionFcitxAclUid = 0;
        }
    }
}

void SecurityQuestionManager::stopImeInfrastructure()
{
    if (m_imePollTimer) {
        m_imePollTimer->stop();
    }

    m_imeHome.clear();

    if (m_fcitxRemoteCheck) {
        QProcess *remoteCheck = m_fcitxRemoteCheck;
        m_fcitxRemoteCheck = nullptr;
        stopProcessAsync(remoteCheck, true, 500);
    }

    if (m_securityQuestionFcitxProcess) {
        QProcess *fcitxProcess = m_securityQuestionFcitxProcess;
        m_securityQuestionFcitxProcess = nullptr;
        qCInfo(DDE_SHELL) << "Stopping fallback fcitx asynchronously";
        stopProcessAsync(fcitxProcess, true, 500);
    }

    if (m_securityQuestionBusProcess) {
        QProcess *busProcess = m_securityQuestionBusProcess;
        m_securityQuestionBusProcess = nullptr;
        terminatePrivateBusServices(m_securityQuestionBusAddress);
        qCInfo(DDE_SHELL) << "Stopping private session bus asynchronously";
        stopProcessAsync(busProcess, false, 500);
    }

    m_securityQuestionBusAddress.clear();
    m_fcitxExecutable.clear();
    m_fcitxRemoteExecutable.clear();
}

void SecurityQuestionManager::setFcitxSocketAcl(const QString &user, quint32 uid, bool enable)
{
    const QString setfacl = findTrustedHelperExecutable(QStringLiteral("setfacl"));
    if (setfacl.isEmpty()) {
        qCWarning(DDE_SHELL) << "setfacl not found in trusted system paths";
        return;
    }

    const QString flag = enable ? QStringLiteral("-m") : QStringLiteral("-x");
    const QString perms = enable ? QStringLiteral(":rwx") : QString();
    const QString runDir = QStringLiteral("/run/user/%1").arg(uid);

    for (const QString &subdir : {QStringLiteral("fcitx5"), QStringLiteral("fcitx")}) {
        const QString socketDir = runDir + QLatin1Char('/') + subdir;
        if (!QDir(socketDir).exists()) {
            continue;
        }
        QProcess aclProcess;
        aclProcess.start(setfacl,
                         {flag, QStringLiteral("u:%1%2").arg(user, perms), socketDir});
        aclProcess.waitForFinished(3000);
        if (aclProcess.exitCode() != 0) {
            qCWarning(DDE_SHELL) << "setfacl" << flag << "on" << socketDir << "failed:"
                                 << QString::fromLocal8Bit(aclProcess.readAllStandardError()).trimmed();
        }
    }
}
