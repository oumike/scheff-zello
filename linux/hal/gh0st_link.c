// Gh0st OS's shell link: a socketpair end the shell leaves open in the app,
// one tab-separated message per packet. On it the app keeps the screen on
// (the shell otherwise goes dark by itself and stops the app with it, network
// and all) and, behind other apps, runs on without drawing or reading keys.
// The stock launcher gives no link, and none of this happens.

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include "esp_log.h"
#include "linux_hal.h"
#include "zello_client.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0  // main() ignores SIGPIPE
#endif

static const char *TAG = "gh0st";

static int s_fd = -1;

static void tell(const char *message)
{
    if (send(s_fd, message, strlen(message), MSG_NOSIGNAL) < 0) ESP_LOGW(TAG, "send: %s", strerror(errno));
}

static void go_behind(void)
{
    cp0_keys_set_behind(true);
    zello_set_ptt(false);  // a latched talk key would keep the channel open
    hal_display_set_behind(true);
}

static void come_back(void)
{
    hal_display_set_behind(false);
    cp0_keys_set_behind(false);
}

static void *link_thread(void *arg)
{
    (void)arg;
    // The shell's own hello may have gone to this app before it restarted
    // itself (esp_restart), so don't wait for it.
    tell("hello\t5");
    tell("awake\t1");
    char message[8193];
    for (;;) {
        ssize_t n = recv(s_fd, message, sizeof(message) - 1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd p = {.fd = s_fd, .events = POLLIN};
            poll(&p, 1, -1);
            continue;
        }
        if (n <= 0) break;
        message[n] = 0;
        message[strcspn(message, "\t")] = 0;
        if (!strcmp(message, "pause")) {
            go_behind();
            tell("paused");
            ESP_LOGI(TAG, "behind");
        } else if (!strcmp(message, "resume")) {
            come_back();
            tell("awake\t1");
            ESP_LOGI(TAG, "in front");
        }
    }
    ESP_LOGW(TAG, "the shell closed its link");
    return NULL;
}

void gh0st_link_start(void)
{
    const char *value = getenv("GH0ST_SHELL_FD");
    if (!value || !*value || s_fd >= 0) return;
    char *end;
    long fd = strtol(value, &end, 10);
    int type;
    socklen_t size = sizeof(type);
    if (*end || fd < 3 || fd > 65535 || getsockopt((int)fd, SOL_SOCKET, SO_TYPE, &type, &size) != 0) {
        ESP_LOGW(TAG, "no link on GH0ST_SHELL_FD=%s", value);
        return;
    }
    fcntl((int)fd, F_SETFD, FD_CLOEXEC);
    s_fd = (int)fd;
    pthread_t thread;
    if (pthread_create(&thread, NULL, link_thread, NULL) != 0) {
        s_fd = -1;
        return;
    }
    pthread_detach(thread);
}

void gh0st_link_keep_for_exec(void)
{
    if (s_fd >= 0) fcntl(s_fd, F_SETFD, 0);
}
