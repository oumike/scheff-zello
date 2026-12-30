import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
COMMON = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <setjmp.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_ARG -2
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define ESP_RETURN_ON_ERROR(expr, ...) do {int e=(expr); if(e) return e;} while(0)
#define ESP_ERROR_CHECK(expr) assert((expr)==0)
"""


def source_between(path, start, end):
    source = (ROOT / path).read_text()
    return start + source.split(start, 1)[1].split(end, 1)[0]


class RuntimeTests(unittest.TestCase):
    def run_c(self, source, headers=None, extra_sources=()):
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            for name, content in (headers or {}).items():
                path = directory / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content)
            binary = directory / "probe"
            command = [
                os.environ.get("CC", "cc"), "-std=c11", "-pthread",
                "-D_DEFAULT_SOURCE", "-I", str(directory), "-I", str(ROOT / "main"),
                "-x", "c", "-", *map(str, extra_sources), "-o", str(binary),
            ]
            result = subprocess.run(command, input=source, text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([binary], cwd=directory, text=True, capture_output=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_linux_http_server_answers_consecutive_requests(self):
        source = ROOT / "linux/compat/esp_http_server.c"
        self.run_c(f'#include "{source}"\n' + r"""
#include <arpa/inet.h>
#include <assert.h>
void esp_log_write_line(char level, const char *tag, const char *fmt, ...) {
    (void)level; (void)tag; (void)fmt;
}
static esp_err_t handler(httpd_req_t *req) {return httpd_resp_sendstr(req, "ok");}
static void expect(uint16_t port, const char *request, const char *status) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    struct timeval timeout = {.tv_sec = 3};
    assert(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(port),
                                  .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0);
    assert(send(fd, request, strlen(request), 0) == (ssize_t)strlen(request));
    char response[512] = {0};
    ssize_t size = recv(fd, response, sizeof(response) - 1, 0);
    if (size <= 0) fprintf(stderr, "no response to %s", request);
    assert(size > 0);
    assert(strstr(response, status));
    close(fd);
}
int main(void) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 0;  // any free port
    httpd_handle_t server;
    assert(httpd_start(&server, &config) == ESP_OK);
    httpd_uri_t page = {.uri = "/", .method = HTTP_GET, .handler = handler};
    httpd_uri_t unlock = {.uri = "/api/unlock", .method = HTTP_POST, .handler = handler};
    assert(httpd_register_uri_handler(server, &page) == ESP_OK);
    assert(httpd_register_uri_handler(server, &unlock) == ESP_OK);
    struct sockaddr_in6 bound;
    socklen_t length = sizeof(bound);
    assert(getsockname(server->listen_fd, (struct sockaddr *)&bound, &length) == 0);
    uint16_t port = ntohs(bound.sin6_port);
    for (int i = 0; i < 2; i++) {
        expect(port, "GET / HTTP/1.1\r\n\r\n", "200 OK");
        expect(port, "POST /api/unlock HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}", "200 OK");
        expect(port, "GET /api/unlock HTTP/1.1\r\n\r\n", "405 Method Not Allowed");
        expect(port, "GET /missing HTTP/1.1\r\n\r\n", "404 Not Found");
    }
    assert(httpd_stop(server) == ESP_OK);
}
""", extra_sources=("-I", ROOT / "linux/compat"))

    def test_linux_gh0st_link_keeps_screen_on_and_runs_quietly_behind(self):
        keys, link = ROOT / "linux/hal/cp0_keys.c", ROOT / "linux/hal/gh0st_link.c"
        self.run_c(f'#include <time.h>\n#include "{keys}"\n#define TAG LINK_TAG\n#include "{link}"\n' + r"""
#include <assert.h>
#include <stdarg.h>
#include <unistd.h>
static atomic_bool behind, talking;
void esp_log_write_line(char level, const char *tag, const char *fmt, ...) {
    (void)level; (void)tag; (void)fmt;
}
void hal_display_set_behind(bool on) {atomic_store(&behind, on);}
void hal_backlight_step(int delta) {(void)delta;}
bool hal_windowed(void) {return false;}
void zello_set_ptt(bool on) {atomic_store(&talking, on);}
static void expect(int fd, const char *want) {
    char got[64] = {0};
    assert(recv(fd, got, sizeof(got) - 1, 0) > 0);
    if (strcmp(got, want)) fprintf(stderr, "got %s, want %s\n", got, want);
    assert(!strcmp(got, want));
}
static void say(int fd, const char *text) {assert(send(fd, text, strlen(text), 0) > 0);}
int main(void) {
    cp0_key_event_t ev;
    gh0st_link_start();  // no shell: nothing happens
    assert(s_fd < 0);
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) == 0);
    struct timeval timeout = {.tv_sec = 3};
    setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    char number[16];
    snprintf(number, sizeof(number), "%d", pair[1]);
    setenv("GH0ST_SHELL_FD", number, 1);
    gh0st_link_start();
    assert(fcntl(pair[1], F_GETFD) & FD_CLOEXEC);
    expect(pair[0], "hello\t5");
    expect(pair[0], "awake\t1");

    // Shift and the talk key are down, and more is typed, when it goes behind.
    feed_mods(K_LEFTSHIFT, 1, 0, hal_now_ms());
    feed_mods(K_SPACE, 1, 0, hal_now_ms());
    assert(cp0_keys_next(&ev) && ev.key == CP0_K_SPACE && ev.down);
    atomic_store(&talking, true);
    feed_mods(K_A, 1, 0, hal_now_ms());
    say(pair[0], "hello\t5\tbar");
    say(pair[0], "unknown\tx");
    say(pair[0], "pause");
    expect(pair[0], "paused");
    assert(atomic_load(&behind) && !atomic_load(&talking));
    assert(cp0_keys_next(&ev) && ev.key == CP0_K_SPACE && !ev.down);
    assert(!cp0_keys_next(&ev));
    feed_mods(K_SPACE, 1, 0, hal_now_ms());  // typed in another app
    assert(!cp0_keys_next(&ev));

    say(pair[0], "resume");
    expect(pair[0], "awake\t1");
    assert(!atomic_load(&behind));
    assert(cp0_keys_next(&ev) && ev.key == CP0_K_SPACE && !ev.down);
    feed_mods(K_A, 1, 0, hal_now_ms());
    assert(cp0_keys_next(&ev) && ev.key == 'a');  // shift was let go
    gh0st_link_keep_for_exec();
    assert(!(fcntl(pair[1], F_GETFD) & FD_CLOEXEC));
    return 0;
}
""", extra_sources=("-I", ROOT / "linux/compat", "-I", ROOT / "linux/hal", "-I", ROOT / "linux", "-D_GNU_SOURCE"))

    def test_linux_nvs_concurrent_short_writes_and_durability_errors(self):
        self.run_c(r"""
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static _Thread_local bool split_write;
static atomic_bool half_written;
static bool fail_sync, fail_close;
static ssize_t probe_write(int fd, const void *data, size_t size) {
    if (split_write && size > 1) {
        split_write = false;
        ssize_t n = write(fd, data, size / 2);
        atomic_store(&half_written, true);
        usleep(150000);
        return n;
    }
    return write(fd, data, size);
}
static int probe_fsync(int fd) {
    struct stat st;
    assert(fstat(fd, &st) == 0);
    if (fail_sync && S_ISREG(st.st_mode)) {errno = EIO; return -1;}
    return fsync(fd);
}
static int probe_close(int fd) {
    struct stat st;
    assert(fstat(fd, &st) == 0);
    int result = close(fd);
    if (fail_close && S_ISREG(st.st_mode)) {errno = EIO; return -1;}
    return result;
}
#define write probe_write
#define fsync probe_fsync
#define close probe_close
""" + f'#include "{ROOT / "linux/compat/nvs.c"}"\n' + r"""
#undef write
#undef fsync
#undef close
static nvs_handle_t a, b;
static void *writer_a(void *arg) {
    (void)arg; unsigned char data[128]; memset(data, 'A', sizeof(data));
    split_write = true;
    assert(nvs_set_blob(a, "snapshot", data, sizeof(data)) == ESP_OK);
    assert(nvs_commit(a) == ESP_OK);
    return NULL;
}
static void *writer_b(void *arg) {
    (void)arg; unsigned char data[128]; memset(data, 'B', sizeof(data));
    while (!atomic_load(&half_written)) usleep(1000);
    assert(nvs_set_blob(b, "snapshot", data, sizeof(data)) == ESP_OK);
    assert(nvs_commit(b) == ESP_OK);
    return NULL;
}
int main(void) {
    assert(nvs_flash_init() == ESP_OK);
    assert(nvs_open("zello", NVS_READWRITE, &a) == ESP_OK);
    assert(nvs_open("zello", NVS_READWRITE, &b) == ESP_OK && a != b);
    pthread_t ta, tb;
    assert(pthread_create(&ta, NULL, writer_a, NULL) == 0);
    assert(pthread_create(&tb, NULL, writer_b, NULL) == 0);
    pthread_join(ta, NULL); pthread_join(tb, NULL);
    unsigned char got[128]; size_t size = sizeof(got);
    assert(nvs_get_blob(a, "snapshot", got, &size) == ESP_OK && size == sizeof(got));
    assert(got[0] == 'A' || got[0] == 'B');
    for (size_t i = 1; i < size; i++) assert(got[i] == got[0]);
    for (int which = 0; which < 2; which++) {
        nvs_close(b);
        assert(nvs_open("zello", NVS_READWRITE, &b) == ESP_OK);
        fail_sync = which == 0; fail_close = which == 1;
        assert(nvs_set_blob(b, "snapshot", "new", 3) != ESP_OK);
        assert(nvs_commit(b) != ESP_OK);
        fail_sync = fail_close = false;
        unsigned char after[128]; size_t n = sizeof(after);
        assert(nvs_get_blob(a, "snapshot", after, &n) == ESP_OK && n == size);
        assert(!memcmp(got, after, size));
    }
    nvs_close(a); nvs_close(b);
    assert(nvs_commit(a) != ESP_OK);
}
""")

    def test_websocket_continuations_and_interleaved_ping(self):
        body = (ROOT / "main/zello_client.c").read_text().split(
            "    case WEBSOCKET_EVENT_DATA: {", 1
        )[1].split("\n    default:", 1)[0]
        self.run_c(COMMON + r"""
#define MESSAGE_MAX 4096
typedef struct {
    int op_code, data_len, payload_len, payload_offset;
    bool fin;
    const char *data_ptr;
} event_t;
static uint8_t assembly[MESSAGE_MAX], *s_asm=assembly;
static size_t s_asm_len;
static int s_asm_op, calls;
static bool s_asm_dropping;
static char received[MESSAGE_MAX+1];
static uint8_t binary_received[4];
static int binary_calls;
static void handle_text(const char *text, size_t len) {
    memcpy(received,text,len); received[len]=0; calls++;
}
static void handle_binary(const uint8_t *data, size_t len) {
    assert(len==4);memcpy(binary_received,data,len);binary_calls++;
}
static void deliver(event_t *d) {switch(1) {case 1: {
""" + body + r"""
}}
int main(void) {
    const char *message="{\"command\":\"on_channel_status\",\"status\":\"online\"}";
    int length=(int)strlen(message), split=20;
    event_t first={1,split,length,0,true,message};
    event_t second={1,length-split,length,split,true,message+split};
    deliver(&first); assert(calls==0);
    deliver(&second); assert(calls==1 && !strcmp(received,message));
    calls=0; received[0]=0;
    first.payload_len=split; first.fin=false;
    second.op_code=0; second.payload_len=length-split; second.payload_offset=0;
    deliver(&first); assert(calls==0);
    event_t ping={9,0,0,0,true,""};
    deliver(&ping);
    deliver(&second); assert(calls==1 && !strcmp(received,message));
    calls=0;
    event_t partial={0,5,length-split,0,true,message+split};
    event_t tail={0,length-split-5,length-split,5,true,message+split+5};
    deliver(&first);deliver(&partial);assert(calls==0);
    deliver(&tail);assert(calls==1 && !strcmp(received,message));
    const uint8_t voice[]={0x01,0x00,0x02,0xff};
    event_t voice_start={2,2,2,0,false,(const char *)voice};
    event_t voice_end={0,2,2,0,true,(const char *)voice+2};
    deliver(&voice_start);assert(binary_calls==0);
    deliver(&voice_end);assert(binary_calls==1 && !memcmp(binary_received,voice,4));
    calls=0;
    char oversized[MESSAGE_MAX+1]; memset(oversized,'x',sizeof(oversized));
    event_t large={1,sizeof(oversized),sizeof(oversized),0,false,oversized};
    deliver(&large);
    event_t end={0,0,0,0,true,""};
    deliver(&end); assert(calls==0);
    event_t good={1,length,length,0,true,message};
    deliver(&good); assert(calls==1 && !strcmp(received,message));
}
""")

    def test_full_length_wifi_credentials_and_overflow_rejection(self):
        connect = source_between(
            "main/net_wifi.c", "esp_err_t net_wifi_connect", "\nbool net_wifi_wait_ip"
        )
        self.run_c(COMMON + r"""
#define WIFI_AUTH_WPA2_PSK 2
#define WIFI_AUTH_OPEN 0
#define WIFI_IF_STA 0
typedef struct {
    struct {
        uint8_t ssid[32],password[64];
        struct {int authmode;} threshold;
        struct {bool capable;} pmf_cfg;
    } sta;
} wifi_config_t;
static bool s_want_connect;
static wifi_config_t captured;
static int writes;
static int esp_wifi_disconnect(void) {return 0;}
static int esp_wifi_connect(void) {return 0;}
static int esp_wifi_set_config(int mode, wifi_config_t *config) {
    (void)mode; captured=*config; writes++; return 0;
}
""" + connect + r"""
int main(void) {
    const char ssid[]="12345678901234567890123456789012";
    const char psk[]="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    assert(net_wifi_connect(ssid,psk)==ESP_OK);
    assert(!memcmp(captured.sta.ssid,ssid,32));
    assert(!memcmp(captured.sta.password,psk,64));
    assert(net_wifi_connect("123456789012345678901234567890123","")==ESP_ERR_INVALID_ARG);
    assert(writes==1);
    assert(net_wifi_connect(" Home ","")==ESP_OK);
    assert(!strcmp((char *)captured.sta.ssid," Home "));
}
""")

    def test_short_received_audio_does_not_wait_for_another_transmission(self):
        play = source_between("main/audio.c", "static void play_task", "\nstatic void mic_task")
        self.run_c(COMMON + r"""
#define AUDIO_FRAME 960
#define AUDIO_FRAME_MS 60
#define AUDIO_STEREO_IO 0
#define FRAME_BYTES (AUDIO_FRAME*sizeof(int16_t))
#define IO_BYTES FRAME_BYTES
#define PLAY_START_BYTES (2*FRAME_BYTES)
#define PLAY_START_TIMEOUT_MS 120
#define pdMS_TO_TICKS(n) (n)
typedef unsigned TickType_t;
static int s_play;
static bool s_playing;
static uint8_t s_play_level;
static size_t available,drained;
static int writes;
static TickType_t now;
static jmp_buf done;
static TickType_t xTaskGetTickCount(void) {return now;}
static void vTaskDelete(void *arg) {(void)arg;abort();}
static size_t xStreamBufferBytesAvailable(int stream) {(void)stream;return available;}
static size_t xStreamBufferReceive(int stream,void *out,size_t cap,int wait) {
    (void)stream;(void)wait;
    size_t n=available<cap?available:cap;
    memset(out,1,n); available-=n;drained+=n;return n;
}
static uint8_t peak_percent(const int16_t *pcm,size_t n) {(void)pcm;(void)n;return 1;}
static void out_write(int16_t *frame,int16_t *io) {
    (void)frame;(void)io;now+=60;
    if(++writes==5) longjmp(done,1);
}
""" + play + r"""
int main(void) {
    available=FRAME_BYTES;
    if(setjmp(done)==0) play_task(NULL);
    assert(drained==FRAME_BYTES && available==0);
    available=2*FRAME_BYTES; writes=0;drained=0;now=0;s_playing=false;
    if(setjmp(done)==0) play_task(NULL);
    assert(drained==2*FRAME_BYTES);
}
""")

    def test_ota_release_tag_parsing_and_comparison(self):
        self.run_c(r"""
#include <assert.h>
#include <string.h>
#include "ota_logic.h"
int main(void) {
    assert(ota_tag_is_newer("3.3.1", "v3.3.2"));
    assert(ota_tag_is_newer("3.3.1", "v3.10.0"));
    assert(ota_tag_is_newer("3.9.9", "4.0.0"));
    assert(!ota_tag_is_newer("3.3.1", "v3.3.1"));
    assert(!ota_tag_is_newer("3.3.1", "v3.2.9"));
    assert(!ota_tag_is_newer("3.3.1", "v3.4.0-rc1"));
    assert(!ota_tag_is_newer("3.3.1-dirty", "v9.0.0"));
    assert(!ota_tag_is_newer("3.3.1", "v3.4"));
    char tag[24];
    assert(ota_tag_from_location("https://github.com/oumike/scheff-zello/releases/tag/v3.4.0", tag, sizeof(tag)));
    assert(!strcmp(tag, "v3.4.0"));
    assert(ota_tag_from_location("/oumike/scheff-zello/releases/tag/3.4.0?x=1", tag, sizeof(tag)));
    assert(!strcmp(tag, "3.4.0"));
    assert(!ota_tag_from_location("https://github.com/oumike/scheff-zello/releases", tag, sizeof(tag)) && !tag[0]);
    assert(!ota_tag_from_location("https://github.com/x/releases/tag/nightly", tag, sizeof(tag)) && !tag[0]);
    assert(!ota_tag_from_location(NULL, tag, sizeof(tag)) && !tag[0]);
    assert(!ota_tag_from_location("/releases/tag/v1.2.3", tag, 4) && !tag[0]);
}
""", extra_sources=(ROOT / "main/ota_logic.c",))

    def test_late_wifi_still_starts_automatic_login(self):
        app = (ROOT / "main/app_main.c").read_text().split('static const char *TAG = "main";', 1)[1]
        self.run_c(COMMON + r"""
static struct {bool auto_connect;char wifi_ssid[33],wifi_pass[65],username[33];int volume,mic_gain;} g_settings;
static bool console_ready;
static int logins;
static unsigned waited_ms;
static bool net_wifi_wait_ip(unsigned ms) {
    assert(console_ready);waited_ms+=ms;return waited_ms>=25000;
}
static bool net_wifi_wait_time(unsigned ms) {(void)ms;return true;}
static int zello_auto_connect(void) {logins++;return ESP_OK;}
#define crash_report_init() ((void)0)
#define settings_load() 0
#define board_init() 0
#define display_init() 0
#define channel_list_init() 0
#define audio_init(cb) 0
#define audio_set_volume(v) ((void)0)
#define audio_set_mic_gain(v) ((void)0)
#define zello_init() 0
#define net_wifi_init() 0
#define crash_report_start() ((void)0)
#define net_wifi_connect(a,b) 0
#define web_config_start() ((void)0)
#define ota_start() ((void)0)
#define ptt_button_start() ((void)0)
#define ui_start() ((void)0)
#define display_reveal() ((void)0)
#define console_start() (console_ready=true)
""" + app + r"""
int main(void) {
    g_settings.auto_connect=true;strcpy(g_settings.wifi_ssid,"Home");
    app_main();
    assert(logins==1 && waited_ms>=25000);
}
""")

    def test_failed_crash_file_close_preserves_flash_dump(self):
        tail = source_between(
            "main/crash_report.c", "    size_t addr = 0, size = 0;", "\n#endif"
        )
        self.run_c(COMMON + r"""
#define CRASH_DIR "/sd/crash"
#define ESP_PARTITION_TYPE_DATA 0
#define ESP_PARTITION_SUBTYPE_DATA_COREDUMP 0
typedef struct {size_t address;} esp_partition_t;
static esp_partition_t part_value={4096};
static int erased;
static const esp_partition_t *esp_partition_find_first(int a,int b,const char*c) {
    (void)a;(void)b;(void)c;return &part_value;
}
static int esp_core_dump_image_get(size_t *addr,size_t *size) {*addr=4096;*size=64;return ESP_OK;}
static int esp_partition_read(const esp_partition_t*p,size_t off,void*out,size_t n) {
    (void)p;(void)off;memset(out,0,n);return ESP_OK;
}
static int esp_core_dump_image_erase(void) {erased++;return ESP_OK;}
static FILE *output;
static FILE *probe_open(const char *path,const char *mode) {
    (void)path;(void)mode;output=tmpfile();return output;
}
static int probe_close(FILE *f) {int result=fclose(f);return f==output?EOF:result;}
#define fopen probe_open
#define fclose probe_close
static void write_coredump(FILE *f,int idx) {
""" + tail + r"""
int main(void) {
    FILE *report=tmpfile();
    write_coredump(report,1);
    assert(erased==0);
}
""")

    def test_automatic_login_cannot_override_a_manual_connection_action(self):
        lifecycle = source_between(
            "main/zello_client.c", "void zello_disconnect(void)", "\nstatic void reconfigure_task"
        )
        self.run_c(COMMON + r"""
#define portMAX_DELAY 0
#define WS_BUFFER_SIZE 2048
#define WS_TASK_STACK 8192
#define WEBSOCKET_EVENT_ANY 0
#define ZELLO_OFFLINE 0
#define ZELLO_FAILED 1
#define ZELLO_CONNECTING 2
static struct {bool auto_connect;} g_settings;
static bool s_auto_connect_allowed=true, s_want_connect;
static int s_conn_lock, connections;
static void *s_ws;
typedef struct {
    const char *uri;
    int buffer_size,task_stack,task_prio,reconnect_timeout_ms,network_timeout_ms,ping_interval_sec;
    bool keep_alive_enable,enable_close_reconnect;
    void *crt_bundle_attach;
} esp_websocket_client_config_t;
static void *esp_crt_bundle_attach;
#define xSemaphoreTake(a,b) ((void)0)
#define xSemaphoreGive(a) ((void)0)
static void disconnect_locked(void) {s_ws=NULL;}
static void set_state(int state,const char *why) {(void)state;(void)why;}
static bool account_ready(const char **why) {(void)why;return true;}
static void settings_ws_url(char *out,size_t cap) {snprintf(out,cap,"wss://example.test");}
static void *esp_websocket_client_init(const esp_websocket_client_config_t *c) {
    assert(!strcmp(c->uri,"wss://example.test"));connections++;return (void *)1;
}
static void on_ws_event(void) {}
static int esp_websocket_register_events(void*w,int e,void (*cb)(void),void*a) {return 0;}
static int esp_websocket_client_start(void*w) {return 0;}
#define log_add(...) ((void)0)
""" + lifecycle + r"""
int main(void) {
    g_settings.auto_connect=true;
    zello_disconnect();
    assert(zello_auto_connect()==ESP_OK && connections==0);
    s_auto_connect_allowed=true;
    assert(zello_connect()==ESP_OK && connections==1);
    assert(zello_auto_connect()==ESP_OK && connections==1);
    s_auto_connect_allowed=true;
    g_settings.auto_connect=false;
    assert(zello_auto_connect()==ESP_OK && connections==1);
    g_settings.auto_connect=true;
    assert(zello_auto_connect()==ESP_OK && connections==2);
    assert(zello_auto_connect()==ESP_OK && connections==2);
    assert(zello_connect()==ESP_OK && connections==3);
}
""")

    def test_decoder_reset_and_decode_do_not_overlap(self):
        headers = {
            "esp_err.h": "#pragma once\ntypedef int esp_err_t;\n#define ESP_OK 0\n#define ESP_FAIL -1\n#define ESP_ERR_NO_MEM -2\n",
            "esp_check.h": "#define ESP_RETURN_ON_FALSE(v,e,...) do {if(!(v)) return (e);} while(0)\n",
            "esp_log.h": "#define ESP_LOGI(...) ((void)0)\n",
            "sdkconfig.h": "#pragma once\n",
            "esp_heap_caps.h": "#pragma once\n",
            "freertos/FreeRTOS.h": "#pragma once\n#define portMAX_DELAY 0\n",
            "freertos/semphr.h": (
                "#pragma once\n#include <pthread.h>\n#include <stdlib.h>\n"
                "typedef pthread_mutex_t *SemaphoreHandle_t;\n"
                "static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) {"
                "SemaphoreHandle_t p=malloc(sizeof(*p));pthread_mutex_init(p,0);return p;}\n"
                "#define xSemaphoreTake(p,t) pthread_mutex_lock(p)\n"
                "#define xSemaphoreGive(p) pthread_mutex_unlock(p)\n"
            ),
            "mbedtls/base64.h": (
                "#include <stddef.h>\n"
                "static int mbedtls_base64_encode(unsigned char*out,size_t cap,size_t*n,"
                "const unsigned char*in,size_t len) {(void)cap;(void)in;(void)len;*n=1;out[0]='x';return 0;}\n"
            ),
            "opus.h": r"""
#pragma once
#include <stdint.h>
typedef struct {int unused;} OpusEncoder;
typedef struct {int unused;} OpusDecoder;
#define OPUS_OK 0
#define OPUS_APPLICATION_VOIP 0
#define OPUS_SIGNAL_VOICE 0
#define OPUS_RESET_STATE 1
#define OPUS_SET_BITRATE(v) 0
#define OPUS_SET_COMPLEXITY(v) 0
#define OPUS_SET_SIGNAL(v) 0
#define OPUS_SET_VBR(v) 0
#define OPUS_SET_INBAND_FEC(v) 0
#define OPUS_SET_PACKET_LOSS_PERC(v) 0
OpusEncoder *opus_encoder_create(int,int,int,int*);
OpusDecoder *opus_decoder_create(int,int,int*);
int opus_encoder_ctl(OpusEncoder*,int,...);
int opus_decoder_ctl(OpusDecoder*,int,...);
int opus_encode(OpusEncoder*,const int16_t*,int,unsigned char*,int);
int opus_decode(OpusDecoder*,const unsigned char*,int,int16_t*,int,int);
const char *opus_strerror(int);
""",
        }
        self.run_c(COMMON + r"""
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include "opus.h"
#include "opus_codec.h"
static OpusEncoder enc;
static OpusDecoder dec;
static atomic_int active,overlap;
static atomic_bool start;
OpusEncoder *opus_encoder_create(int a,int b,int c,int *e) {*e=0;return &enc;}
OpusDecoder *opus_decoder_create(int a,int b,int *e) {*e=0;return &dec;}
int opus_encoder_ctl(OpusEncoder*p,int c,...) {return 0;}
const char *opus_strerror(int e) {return "";}
int opus_encode(OpusEncoder*p,const int16_t*i,int frames,unsigned char*o,int n) {return 1;}
static void touch_state(void) {
    if(atomic_fetch_add(&active,1)) atomic_store(&overlap,1);
    struct timespec delay={0,1000000};nanosleep(&delay,NULL);
    atomic_fetch_sub(&active,1);
}
int opus_decode(OpusDecoder*p,const unsigned char*b,int n,int16_t*out,int max,int fec) {
    touch_state();return 1;
}
int opus_decoder_ctl(OpusDecoder*p,int c,...) {touch_state();return 0;}
static void *decode_worker(void *arg) {
    unsigned char packet=0;int16_t pcm[1920];
    while(!atomic_load(&start)) {}
    for(int i=0;i<30;i++) opus_codec_decode(&packet,1,pcm,1920);
    return NULL;
}
static void *reset_worker(void *arg) {
    while(!atomic_load(&start)) {}
    for(int i=0;i<30;i++) opus_codec_reset_decoder();
    return NULL;
}
int main(void) {
    assert(opus_codec_init()==ESP_OK);
    pthread_t a,b;pthread_create(&a,NULL,decode_worker,NULL);pthread_create(&b,NULL,reset_worker,NULL);
    atomic_store(&start,true);
    pthread_join(a,NULL);pthread_join(b,NULL);
    assert(!atomic_load(&overlap));
}
""", headers, [ROOT / "main/opus_codec.c"])

    def test_jwt_expiry_reads_exp_claim(self):
        self.run_c(r"""
#include <assert.h>
#include <stdint.h>
#include "jwt_util.h"
int main(void) {
    int64_t exp = 0;
    // {"alg":"RS256","typ":"JWT"} . {"iss":"x","exp":1730000000} . sig, unpadded base64url
    assert(jwt_expiry("eyJhbGciOiJSUzI1NiIsInR5cCI6IkpXVCJ9.eyJpc3MiOiJ4IiwiZXhwIjoxNzMwMDAwMDAwfQ.c2ln", &exp));
    assert(exp == 1730000000);
    // {"note":"\"exp\":5","exp" : 42}: "exp" inside a string value is skipped
    assert(jwt_expiry("h.eyJub3RlIjoiXCJleHBcIjo1IiwiZXhwIiA6IDQyfQ.s", &exp));
    assert(exp == 42);
    // {"iss":"x"}: no expiry
    assert(!jwt_expiry("h.eyJpc3MiOiJ4In0.s", &exp));
    // truncated paste: no second dot, or a bad character
    assert(!jwt_expiry("h.eyJleHAiOjF9", &exp));
    assert(!jwt_expiry("h.ey!J.s", &exp));
    assert(!jwt_expiry("not a token", &exp));
}
""", extra_sources=[ROOT / "main/jwt_util.c"])


if __name__ == "__main__":
    unittest.main()


class OledLogicTests(unittest.TestCase):
    """The Waveshare LR1121 OLED UI's timing rules (main/oled_logic.c)."""

    run_c = RuntimeTests.run_c

    def check(self, body):
        self.run_c('#include <assert.h>\n#include "oled_logic.h"\nint main(void) {\n' + body + "\nreturn 0;\n}\n",
                   extra_sources=(ROOT / "main/oled_logic.c",))

    def test_short_and_long_press(self):
        self.check(r"""
            for (uint32_t t0 = 0; t0 != 2; t0++) {
                uint32_t base = t0 ? 0xFFFFFFFFu - 500 : 0;
                btn_t b = {0};
                assert(btn_poll(&b, true, base) == BTN_NONE);
                assert(btn_poll(&b, false, base + 999) == BTN_SHORT);
                assert(btn_poll(&b, true, base + 2000) == BTN_NONE);
                assert(btn_poll(&b, true, base + 2999) == BTN_NONE);
                assert(btn_poll(&b, true, base + 3000) == BTN_LONG);
                assert(btn_poll(&b, true, base + 4000) == BTN_NONE);
                assert(btn_poll(&b, false, base + 4010) == BTN_NONE);
            }
        """)

    def test_pwr_held_at_boot(self):
        self.check(r"""
            pwr_key_t k;
            pwr_key_init(&k, 0, 0);
            for (uint32_t t = 0; t < 1500; t += 10) assert(!pwr_key_down(&k, 0, t));
            for (uint32_t t = 1500; t <= 3500; t += 10) assert(!pwr_key_down(&k, 1, t));
            assert(pwr_key_down(&k, 0, 3600));
            assert(!pwr_key_down(&k, 1, 3700));
        """)

    def test_pwr_idle_at_boot(self):
        self.check(r"""
            pwr_key_t k;
            pwr_key_init(&k, 1, 0);
            for (uint32_t t = 0; t <= 2000; t += 10) assert(!pwr_key_down(&k, 1, t));
            assert(pwr_key_down(&k, 0, 2100));
        """)

    def test_saver_timeout(self):
        self.check(r"""
            for (int w = 0; w < 2; w++) {
                uint32_t base = w ? 0xFFFFFFFFu - 500 : 0;
                oled_saver_t s;
                oled_saver_init(&s, base);
                assert(oled_saver_lit(&s, base + 59999));
                assert(!oled_saver_lit(&s, base + 60000));
                oled_saver_button(&s, base + 70000);
                assert(oled_saver_lit(&s, base + 70001));
                assert(!oled_saver_lit(&s, base + 130000));
            }
        """)

    def test_busy_channel_cannot_hold_screen(self):
        self.check(r"""
            oled_saver_t s;
            oled_saver_init(&s, 0);
            oled_saver_receiving(&s, true, 30000);
            assert(oled_saver_lit(&s, 150000));
            oled_saver_receiving(&s, false, 200000);
            assert(oled_saver_lit(&s, 200000 + 59999));
            assert(!oled_saver_lit(&s, 200000 + 60000));
            oled_saver_receiving(&s, true, 300000);
            assert(oled_saver_lit(&s, 300001));
            oled_saver_force_off(&s);
            assert(!oled_saver_lit(&s, 300002));
            oled_saver_receiving(&s, false, 310000);
            assert(!oled_saver_lit(&s, 310001));
            oled_saver_receiving(&s, true, 320000);
            assert(oled_saver_lit(&s, 320001));
            oled_saver_force_off(&s);
            oled_saver_button(&s, 330000);
            assert(oled_saver_lit(&s, 330001));
        """)

    def test_wifi_fallback(self):
        self.check(r"""
            wifi_fallback_t w = {0};
            assert(!wifi_fallback_poll(&w, true, false, 0));
            assert(!wifi_fallback_poll(&w, true, false, 59999));
            assert(wifi_fallback_poll(&w, true, false, 60000));
            assert(!wifi_fallback_poll(&w, true, false, 60010));
            assert(!wifi_fallback_poll(&w, true, true, 70000));
            assert(!wifi_fallback_poll(&w, true, false, 80000));
            assert(!wifi_fallback_poll(&w, true, false, 139999));
            assert(wifi_fallback_poll(&w, true, false, 140000));
            wifi_fallback_t n = {0};
            for (uint32_t t = 0; t < 300000; t += 1000) assert(!wifi_fallback_poll(&n, false, false, t));
        """)

    def test_combo_swallows_buttons(self):
        self.check(r"""
            combo_t c = {0};
            btn_t menu = {0}, boot = {0};
            int fired = 0;
            for (uint32_t t = 0; t <= 4000; t += 10) {
                bool down = t < 4000;
                if (combo_poll(&c, down, down, t)) fired++;
                if (combo_engaged(&c)) {btn_swallow(&menu); btn_swallow(&boot);}
                assert(btn_poll(&menu, down, t) == BTN_NONE);
                assert(btn_poll(&boot, down, t) == BTN_NONE);
            }
            assert(fired == 1);
            assert(btn_poll(&menu, true, 5000) == BTN_NONE);
            assert(btn_poll(&menu, false, 5100) == BTN_SHORT);
        """)
