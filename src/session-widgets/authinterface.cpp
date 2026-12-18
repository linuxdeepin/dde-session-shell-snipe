// SPDX-FileCopyrightText: 2022 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "authinterface.h"
#include "sessionbasemodel.h"
#include "userinfo.h"
#include "dbusconstant.h"

#include <QProcessEnvironment>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFile>
#include <QSet>

#define POWER_CAN_SLEEP "POWER_CAN_SLEEP"
#define POWER_CAN_HIBERNATE "POWER_CAN_HIBERNATE"

using namespace Auth;

namespace {
QVariant sessionProperty(const QVariantMap &properties, const QString &name)
{
    const QVariant value = properties.value(name);
    return value.canConvert<QDBusVariant>() ? value.value<QDBusVariant>().variant() : value;
}

bool remoteSessionUid(const QVariantMap &properties, uint &uid)
{
    const QString type = sessionProperty(properties, QStringLiteral("Type")).toString();
    if ((type != QLatin1String("x11")
         && type != QLatin1String("wayland"))
        || !sessionProperty(properties, QStringLiteral("Remote")).toBool()) {
        return false;
    }

    const QVariant user = sessionProperty(properties, QStringLiteral("User"));
    if (!user.canConvert<QDBusArgument>()) {
        return false;
    }

    QDBusObjectPath userPath;
    quint32 sessionUid = 0;
    const QDBusArgument argument = user.value<QDBusArgument>();
    argument.beginStructure();
    argument >> sessionUid >> userPath;
    argument.endStructure();
    uid = sessionUid;
    return true;
}
}

AuthInterface::AuthInterface(SessionBaseModel *const model, QObject *parent)
    : QObject(parent)
    , m_model(model)
    , m_accountsInter(new AccountsInter(DSS_DBUS::accountsService, DSS_DBUS::accountsPath, QDBusConnection::systemBus(), this))
    , m_loginedInter(new LoginedInter(DSS_DBUS::accountsService, DSS_DBUS::loginedPath, QDBusConnection::systemBus(), this))
    , m_login1Inter(new DBusLogin1Manager("org.freedesktop.login1", "/org/freedesktop/login1", QDBusConnection::systemBus(), this))
    , m_dbusInter(new DBusObjectInter("org.freedesktop.DBus", "/org/freedesktop/DBus", QDBusConnection::systemBus(), this))
    , m_lastLogoutUid(0)
    , m_currentUserUid(0)
    , m_loginUserList(0)
    , m_isVM(detectVirtualMachine())
{
#ifndef ENABLE_DSS_SNIPE
    // 需要先初始化m_gsettings
    if (QGSettings::isSchemaInstalled("com.deepin.dde.session-shell")) {
        m_gsettings = new QGSettings("com.deepin.dde.session-shell", "/com/deepin/dde/session-shell/", this);
    }
#else
    if (!m_dConfig) {
        m_dConfig = Dtk::Core::DConfig::create("org.deepin.dde.session-shell", "org.deepin.dde.session-shell", QString(), this);
    }
#endif


    if (m_login1Inter->isValid()) {
        QDBusReply<QDBusObjectPath> session = m_login1Inter->GetSessionByPID(0);
        // A systemd user service runs outside the graphical session's cgroup.
        // Its inherited session ID still identifies the desktop it belongs to.
        if (!session.isValid() && !qEnvironmentVariableIsEmpty("XDG_SESSION_ID")) {
            session = m_login1Inter->GetSession(qEnvironmentVariable("XDG_SESSION_ID"));
        }
        if (!session.isValid()) {
            qCWarning(DDE_SHELL) << "Failed to find login session:" << session.error();
        }
        m_login1SessionSelf = new Login1SessionSelf("org.freedesktop.login1", session.value().path(), QDBusConnection::systemBus(), this);
        m_login1SessionSelf->setSync(false);
    } else {
        qCWarning(DDE_SHELL) << "Login interface is invalid, error:" << m_login1Inter->lastError().type();
    }

    connect(m_login1Inter, &DBusLogin1Manager::SessionNew,
            this, &AuthInterface::queryRemoteLoginSession);
    connect(m_login1Inter, &DBusLogin1Manager::SessionRemoved,
            this, &AuthInterface::removeRemoteLoginSession);

    updateRemoteLoginStatus();
}

void AuthInterface::updateRemoteLoginStatus()
{
    auto *sessionsWatcher = new QDBusPendingCallWatcher(m_login1Inter->ListSessions(), this);
    connect(sessionsWatcher, &QDBusPendingCallWatcher::finished, this,
            [this](QDBusPendingCallWatcher *watcher) {
        const QDBusPendingReply<SessionList> reply = *watcher;
        watcher->deleteLater();

        if (!reply.isValid()) {
            qCWarning(DDE_SHELL) << "Failed to list login1 sessions:" << reply.error().message();
            return;
        }

        const QList<SessionInfo> sessions = reply.value();
        qCDebug(DDE_SHELL) << "Start scan remote login sessions, total:" << sessions.size();
        for (const SessionInfo &session : sessions) {
            queryRemoteLoginSession(session.session, session.path);
        }
    });
}

void AuthInterface::queryRemoteLoginSession(const QString &sessionId, const QDBusObjectPath &path)
{
    m_pendingRemoteSessions.insert(sessionId);

    QDBusMessage message = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.login1"), path.path(),
        QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("GetAll"));
    message << QStringLiteral("org.freedesktop.login1.Session");

    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::systemBus().asyncCall(message), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, sessionId](QDBusPendingCallWatcher *watcher) {
        const QDBusPendingReply<QVariantMap> reply = *watcher;
        watcher->deleteLater();

        if (!m_pendingRemoteSessions.remove(sessionId)) {
            qCDebug(DDE_SHELL) << "Remote session query discarded, session removed:" << sessionId;
            return;
        }

        uint uid = 0;
        if (!reply.isValid()) {
            qCWarning(DDE_SHELL) << "Failed to query session properties:" << sessionId << reply.error().message();
            return;
        }
        if (!remoteSessionUid(reply.value(), uid)) {
            return;
        }

        m_remoteSessions.insert(sessionId, uid);
        qCDebug(DDE_SHELL) << "Remote login session detected, session:" << sessionId << "uid:" << uid;
        updateRemoteLoginUser(uid, true);
    });
}

void AuthInterface::removeRemoteLoginSession(const QString &sessionId)
{
    m_pendingRemoteSessions.remove(sessionId);

    const auto session = m_remoteSessions.find(sessionId);
    if (session == m_remoteSessions.end()) {
        return;
    }

    const uint uid = session.value();
    m_remoteSessions.erase(session);
    qCDebug(DDE_SHELL) << "Remote login session removed, session:" << sessionId << "uid:" << uid;
    updateRemoteLoginUser(uid, false);
}

void AuthInterface::updateRemoteLoginUser(uint uid, bool remote)
{
    const auto user = m_model->findUserByUid(uid);
    if (user) {
        user->updateRemoteLoginState(remote);
    }
}

void AuthInterface::setKeyboardLayout(std::shared_ptr<User> user, const QString &layout)
{
    user->setKeyboardLayout(layout);
}

void AuthInterface::onUserListChanged(const QStringList &list)
{
    m_model->setUserListSize(list.size());

    QStringList tmpList;
    for (std::shared_ptr<User> u : m_model->userList()) {
        if (u->type() == User::Native)
            tmpList << QString(DSS_DBUS::accountsUserPath).arg(QString::number(u->uid()));
    }

    for (const QString &u : list) {
        if (!tmpList.contains(u)) {
            tmpList << u;
            onUserAdded(u);
        }
    }

    for (const QString &u : tmpList) {
        if (!list.contains(u)) {
            onUserRemove(u);
        }
    }

    m_loginedInter->userList();
}

void AuthInterface::onUserAdded(const QString &user)
{
    std::shared_ptr<User> user_ptr(new NativeUser(user));
    user_ptr->updateLoginState(isLogined(user_ptr->uid()));
    m_model->addUser(user_ptr);
}

void AuthInterface::onUserRemove(const QString &user)
{
    QList<std::shared_ptr<User>> list = m_model->userList();

    for (auto u : list) {
        if (u->path() == user && u->type() == User::Native) {
            m_model->removeUser(u);
            break;
        }
    }
}

void AuthInterface::initData()
{
    onUserListChanged(m_accountsInter->userList());
    onLoginUserListChanged(m_loginedInter->userList());
    // m_accountsInter->userList();
    // m_loginedInter->lastLogoutUser();

    checkConfig();
    checkPowerInfo();
}

void AuthInterface::initDBus()
{
    // m_accountsInter->setSync(false);
    // m_loginedInter->setSync(false);

    connect(m_accountsInter, &AccountsInter::UserListChanged, this, &AuthInterface::onUserListChanged, Qt::QueuedConnection);
    connect(m_accountsInter, &AccountsInter::UserAdded, this, &AuthInterface::onUserAdded, Qt::QueuedConnection);
    connect(m_accountsInter, &AccountsInter::UserDeleted, this, &AuthInterface::onUserRemove, Qt::QueuedConnection);

    connect(m_loginedInter, &LoginedInter::UserListChanged, this, &AuthInterface::onLoginUserListChanged);
}

void AuthInterface::onLoginUserListChanged(const QString &list)
{
    m_loginUserList.clear();

    std::list<uint> availableUidList;
    std::transform(std::begin(m_model->userList()), std::end(m_model->userList()), std::back_inserter(availableUidList),
                   [](std::shared_ptr<User> user) -> uint { return user->uid(); });

    QJsonObject userList = QJsonDocument::fromJson(list.toUtf8()).object();
    for (auto it = userList.constBegin(); it != userList.constEnd(); ++it) {
        const bool haveDisplay = checkHaveDisplay(it.value().toArray());
        const uint uid         = it.key().toUInt();

        // skip not have display users
        if (haveDisplay) {
            m_loginUserList.push_back(uid);
        }

        auto find_it = std::find_if(
            availableUidList.begin(), availableUidList.end(),
            [=](const uint find_adDomain_uid) { return find_adDomain_uid == uid; });

        if (haveDisplay && find_it == availableUidList.end()) {
            // init adDomain user
            std::shared_ptr<User> u(new ADDomainUser(uid));
            u->updateLoginState(true);

            if (uid == m_currentUserUid && m_model->currentUser().get() == nullptr) {
                m_model->updateCurrentUser(u);
            }
            m_model->addUser(u);
            availableUidList.push_back(uid);
        }
    }

    QList<std::shared_ptr<User>> uList = m_model->userList();
    for (auto it = uList.begin(); it != uList.end();) {
        std::shared_ptr<User> user = *it;
        user->updateLoginState(isLogined(user->uid()));
        ++it;
    }

    if (m_model->isServerModel()) {
        emit m_model->userListLoginedChanged(m_model->loginedUserList());
    }
}

bool AuthInterface::checkHaveDisplay(const QJsonArray &array)
{
    for (auto it = array.constBegin(); it != array.constEnd(); ++it) {
        const QJsonObject &obj = (*it).toObject();

        // If user without desktop or display, this is system service, need skip.
        if (!obj["Display"].toString().isEmpty() &&
            !obj["Desktop"].toString().isEmpty()) {
            return true;
        }
    }

    return false;
}

#ifndef ENABLE_DSS_SNIPE
QVariant AuthInterface::getGSettings(const QString& node, const QString& key)
{
    QVariant value = valueByQSettings<QVariant>(node, key, true);
    if (m_gsettings != nullptr && m_gsettings->keys().contains(key)) {
        value = m_gsettings->get(key);
    }
    return value;
}
#else
QVariant AuthInterface::getDconfigValue(const QString &key, const QVariant &fallbackValue)
{
    if (m_dConfig) {
        return m_dConfig->value(key, fallbackValue);
    }

    return fallbackValue;
}
#endif

bool AuthInterface::isLogined(uint uid)
{
    return std::any_of(m_loginUserList.begin(), m_loginUserList.end(),
                       [uid](const uint UID) { return UID == uid; });
}

bool AuthInterface::isDeepin()
{
    // 这是临时的选项，只在Deepin下启用同步认证功能，其他发行版下禁用。
#ifdef QT_DEBUG
    return true;
#else

#ifndef ENABLE_DSS_SNIPE
    return getGSettings("","useDeepinAuth").toBool();
#else
    return getDconfigValue("useDeepinAuth", true).toBool();
#endif

#endif
}

void AuthInterface::checkConfig()
{
#ifndef ENABLE_DSS_SNIPE
    m_model->setAlwaysShowUserSwitchButton(getGSettings("","switchuser").toInt() == AuthInterface::Always);
    m_model->setAllowShowUserSwitchButton(getGSettings("","switchuser").toInt() == AuthInterface::Ondemand);
#else
    m_model->setAlwaysShowUserSwitchButton(getDconfigValue("switchUser", Ondemand).toInt() == AuthInterface::Always);
    m_model->setAllowShowUserSwitchButton(getDconfigValue("switchUser", Ondemand).toInt() == AuthInterface::Ondemand);
#endif
}

void AuthInterface::checkPowerInfo()
{
    // 替换接口org.freedesktop.login1 为com.deepin.sessionManager,原接口的是否支持待机和休眠的信息不准确
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifndef ENABLE_DSS_SNIPE
    bool can_sleep = getGSettings("Power","sleep").toBool() && canSuspend();
    bool can_hibernate = getGSettings("Power","hibernate").toBool() && canHibernate();
#else
    bool can_sleep = getDconfigValue("sleep", true).toBool() && canSuspend();
    bool can_hibernate = getDconfigValue("hibernate", true).toBool() && canHibernate();
#endif

    m_model->setCanSleep(can_sleep);
    m_model->setHasSwap(can_hibernate);
}

bool AuthInterface::checkIsADDomain()
{
    //只有加入AD域后，才会生成此文件
    return QFile::exists("/etc/krb5.keytab");
}

bool AuthInterface::canSuspend()
{
    if (QString(getenv("POWER_CAN_SLEEP")) == "0" || m_isVM)
        return false; 

    // 检查内存休眠支持文件是否存在
    if (!QFile::exists("/sys/power/mem_sleep"))
        return false;
    
    QString canSuspend = m_login1Inter->CanSuspend();
    return canSuspend == "yes" || canSuspend == "challenge";
}

bool AuthInterface::canHibernate()
{
    if (QString(getenv("POWER_CAN_HIBERNATE")) == "0" || m_isVM)
        return false;
    
    QString canHibernate = m_login1Inter->CanHibernate();
    return canHibernate == "yes" || canHibernate == "challenge";
}

bool AuthInterface::detectVirtualMachine()
{
    QProcess process;
    process.start("/usr/bin/systemd-detect-virt", QStringList());
    // 添加超时限制，例如 3000ms
    if (!process.waitForFinished(3000)) {
        qWarning() << "Timeout detecting virtual machine";
        return false;
    }
    
    if (process.exitCode() != 0) {
        qWarning() << "Failed to detect virtual machine, error:" << process.errorString();
        return false;
    }
    
    QString name = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    return name != "none" && !name.isEmpty();
}
