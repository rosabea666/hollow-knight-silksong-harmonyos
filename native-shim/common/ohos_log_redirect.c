/*
 * Redirects POSIX stdout/stderr to HarmonyOS hilog so Unity/IL2CPP native
 * prints are always visible via `scripts/capture_hilog.py`.
 */

#include <hilog/log.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern void ohand_log_append(int32_t level, const char* tag, const char* msg);

#define LOG_REDIRECT_DOMAIN 0xD001100

static int g_pipe_fds[2] = {-1, -1};
static int g_redirect_started = 0;

static void* log_reader_thread(void* arg) {
    (void)arg;
    char buf[1024];
    ssize_t n;
    while ((n = read(g_pipe_fds[0], buf, sizeof(buf) - 1)) > 0) {
        buf[n] = '\0';
        char* line = buf;
        while (line && *line) {
            char* nl = strchr(line, '\n');
            if (nl) *nl = '\0';
            if (line[0] != '\0') {
                OH_LOG_Print(LOG_APP, LOG_INFO, LOG_REDIRECT_DOMAIN, "UnityStdout", "%{public}s", line);
                ohand_log_append(1, "UnityStdout", line);
            }
            line = nl ? (nl + 1) : NULL;
        }
    }
    return NULL;
}

void ohos_init_log_redirect(void) {
    if (g_redirect_started) return;
    if (pipe(g_pipe_fds) != 0) return;
    g_redirect_started = 1;

    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    dup2(g_pipe_fds[1], STDOUT_FILENO);
    dup2(g_pipe_fds[1], STDERR_FILENO);

    pthread_t tid;
    if (pthread_create(&tid, NULL, log_reader_thread, NULL) == 0) {
        pthread_detach(tid);
    }
}
