// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "auth_password.h"
#include "dlineeditex.h"

#include <QApplication>
#include <QCoreApplication>
#include <QStringList>
#include <QTest>
#include <DTipLabel>
#include <gtest/gtest.h>

namespace {

QStringList visibleTipTexts(AuthPassword &password)
{
    QStringList texts;
    const auto collect = [&texts](QObject *root) {
        for (DTipLabel *label : root->findChildren<DTipLabel *>()) {
            if (label->isVisible() && !label->text().isEmpty())
                texts << label->text();
        }
    };
    collect(&password);
    for (QWidget *widget : QApplication::topLevelWidgets())
        collect(widget);
    texts.removeDuplicates();
    return texts;
}

} // namespace

TEST(UT_AuthPassword, FailureShowsRemainingChancesInVisibleAlert)
{
    AuthPassword password;
    password.m_canShowPasswordErrorTips = false;
    password.show();

    const QList<QPair<int, QString>> cases = {
        {1, QStringLiteral("Wrong Password, 4 chances left")},
        {2, QStringLiteral("Wrong Password, 3 chances left")},
        {3, QStringLiteral("Wrong Password, 2 chances left")},
        {4, QStringLiteral("Wrong Password, only one chance left")},
    };
    for (const auto &[numFailures, expected] : cases) {
        LimitsInfo limits;
        limits.maxTries = 5;
        limits.numFailures = static_cast<uint>(numFailures);
        limits.locked = false;
        password.setLimitsInfo(limits);
        password.m_lineEdit->setText(QStringLiteral("wrong-password"));

        password.setAuthState(AuthCommon::AS_Failure, QStringLiteral("Wrong Password"));
        QCoreApplication::processEvents();

        EXPECT_TRUE(password.m_lineEdit->isAlert());
        EXPECT_TRUE(visibleTipTexts(password).contains(expected))
            << "numFailures=" << numFailures << " tips=" << visibleTipTexts(password).join(" | ").toStdString();
        password.m_lineEdit->hideAlertMessage();
        QCoreApplication::processEvents();
    }
}

TEST(UT_AuthPassword, FailureDoesNotShowAlertWhenLocked)
{
    AuthPassword password;
    password.m_canShowPasswordErrorTips = false;
    password.show();

    LimitsInfo limits;
    limits.maxTries = 5;
    limits.numFailures = 5;
    limits.locked = true;
    password.setLimitsInfo(limits);

    password.setAuthState(AuthCommon::AS_Failure, QStringLiteral("Wrong Password"));
    QCoreApplication::processEvents();

    EXPECT_FALSE(password.m_lineEdit->isAlert());
    for (const QString &text : visibleTipTexts(password))
        EXPECT_FALSE(text.contains(QStringLiteral("Wrong Password"))) << text.toStdString();
}
