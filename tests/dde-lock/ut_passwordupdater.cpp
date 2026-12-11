// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "passwordupdater.h"
#include "greeterpasswordchange.h"

#include <QString>
#include <gtest/gtest.h>
#include <security/pam_appl.h>

using Role = GreeterPasswordChange::Input;

TEST(UT_PasswordUpdater, PlansCredentialResponsesByRole)
{
    PasswordUpdater::PromptState state;
    QString response;

    EXPECT_TRUE(PasswordUpdater::planResponse(Role::Current, state, "old", "newSecret!", &response));
    EXPECT_EQ(response, "old");

    EXPECT_TRUE(PasswordUpdater::planResponse(Role::New, state, "old", "newSecret!", &response));
    EXPECT_EQ(response, "newSecret!");
    EXPECT_TRUE(state.sentNew);

    EXPECT_TRUE(PasswordUpdater::planResponse(Role::Confirmation, state, "old", "newSecret!", &response));
    EXPECT_EQ(response, "newSecret!");
    EXPECT_TRUE(state.sentConfirmation);
}

TEST(UT_PasswordUpdater, RejectsUnknownAndOutOfOrderPrompts)
{
    PasswordUpdater::PromptState state;
    QString response;
    EXPECT_FALSE(PasswordUpdater::planResponse(Role::None, state, "old", "new", &response));
    EXPECT_FALSE(PasswordUpdater::planResponse(Role::Confirmation, state, "old", "new", &response));
    EXPECT_TRUE(PasswordUpdater::planResponse(Role::New, state, "old", "new", &response));
    EXPECT_FALSE(PasswordUpdater::planResponse(Role::New, state, "old", "new", &response));
    EXPECT_TRUE(PasswordUpdater::planResponse(Role::Confirmation, state, "old", "new", &response));
    EXPECT_FALSE(PasswordUpdater::planResponse(Role::Confirmation, state, "old", "new", &response));
}

TEST(UT_PasswordUpdater, AllowsCurrentPromptToRepeat)
{
    PasswordUpdater::PromptState state;
    QString response;
    EXPECT_TRUE(PasswordUpdater::planResponse(Role::Current, state, "old", "new", &response));
    EXPECT_TRUE(PasswordUpdater::planResponse(Role::Current, state, "old", "new", &response));
    EXPECT_EQ(response, "old");
}

TEST(UT_PasswordUpdater, ClassifiesOnlyCredentialFailuresAsRejected)
{
    using Result = PasswordUpdater::Result;
    EXPECT_EQ(PasswordUpdater::classifyPamFailure(PAM_AUTH_ERR, false),
              Result::CurrentPasswordRejected);
    EXPECT_EQ(PasswordUpdater::classifyPamFailure(PAM_AUTHTOK_ERR, false),
              Result::CurrentPasswordRejected);
    EXPECT_EQ(PasswordUpdater::classifyPamFailure(PAM_SYSTEM_ERR, false),
              Result::ProcessError);
    EXPECT_EQ(PasswordUpdater::classifyPamFailure(PAM_AUTHINFO_UNAVAIL, false),
              Result::ProcessError);
    EXPECT_EQ(PasswordUpdater::classifyPamFailure(PAM_AUTHTOK_ERR, true),
              Result::NewPasswordRejected);
    EXPECT_EQ(PasswordUpdater::classifyPamFailure(PAM_SERVICE_ERR, true),
              Result::ProcessError);
}
