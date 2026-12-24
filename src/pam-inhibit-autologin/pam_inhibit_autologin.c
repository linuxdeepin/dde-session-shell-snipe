// SPDX-FileCopyrightText: 2011 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <security/pam_ext.h>
#include <security/pam_modules.h>
#include <security/_pam_types.h>
#include <errno.h>
#include <spawn.h>
#include <string.h>
#include <sys/syslog.h>
#include <sys/wait.h>
#include <stdio.h>
#include <unistd.h>

extern char **environ;

// PAM 认证函数
PAM_EXTERN int pam_sm_authenticate(pam_handle_t *pamh, int flags, int argc, const char **argv)
{
    // pre-greeter.sh脚本用于检查是否存在需要在greeter之前执行的程序，返回0：存在 返回非0：不存在
    const char *shell_path = "/usr/share/dde-session-shell/greeters.d/pre-greeter";
    FILE *file = fopen(shell_path, "r");
    if (file != NULL) {
        fclose(file);
        char *const script_argv[] = {(char *)shell_path, NULL};
        pid_t pid = 0;
        int error_code = -1;
        int spawn_err = posix_spawn(&pid, shell_path, NULL, NULL, script_argv, environ);
        if (spawn_err != 0) {
            pam_syslog(pamh, LOG_ERR, "spawn %s failed: %s", shell_path, strerror(spawn_err));
        } else {
            while (waitpid(pid, &error_code, 0) == -1) {
                error_code = -1;
                if (errno != EINTR)
                    break;
            }
        }
        pam_syslog(pamh, LOG_INFO, "run %s return %d", shell_path, error_code);
        // 如果脚本没有返回错误,则需要中断自动登录，跳转至greeter
        return error_code == 0 ? PAM_PERM_DENIED : PAM_SUCCESS;
    }
    pam_syslog(pamh, LOG_INFO, "%s not exist, continue auto login ", shell_path);
    return PAM_SUCCESS;
}

// PAM 设置环境函数
PAM_EXTERN int pam_sm_setcred(pam_handle_t *pamh, int flags, int argc, const char **argv) {
    // 在这里设置凭据（如果需要）
    return PAM_SUCCESS;
}