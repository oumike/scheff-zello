// The M5Stack Cardputer-Adv's keyboard: a TCA8418 scanning the Cardputer's
// 4x14 matrix, through the CardputerZero's key interface (cp0_keys.h) so
// input_keys.c drives both the same way. Register setup and the key map
// follow monster-cyberspace (hal/cardputer_adv, input/keymap_cardputer_adv),
// which took them from M5Cardputer 1.1.x.
//
// Layers: shift types the printed upper characters; with fn held, ; . , /
// are the arrows, ` is ` (otherwise Esc; shift gives ~), backspace is
// delete, and = and - are volume up and down. Space comes as a press and a
// release so it can be held to talk.

#include "cp0_keys.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "board.h"

static const char *TAG = "adv_keys";

#define REG_CFG       0x01
#define REG_INT_STAT  0x02
#define REG_KEY_LCK_EC 0x03
#define REG_KEY_EVENT 0x04
#define CFG_KE_IEN    0x01

#define REPEAT_DELAY_MS 500
#define REPEAT_MS       70
#define READY_LEN       16

enum { K_BACKSPACE = 1, K_TAB, K_FN, K_SHIFT, K_ENTER, K_CTRL, K_OPT, K_ALT };

// Normal and shifted, by layout row and column (M5Cardputer's _key_value_map).
static const char s_map[4][14][2] = {
    {{'`', '~'}, {'1', '!'}, {'2', '@'}, {'3', '#'}, {'4', '$'}, {'5', '%'}, {'6', '^'},
     {'7', '&'}, {'8', '*'}, {'9', '('}, {'0', ')'}, {'-', '_'}, {'=', '+'}, {K_BACKSPACE, K_BACKSPACE}},
    {{K_TAB, K_TAB}, {'q', 'Q'}, {'w', 'W'}, {'e', 'E'}, {'r', 'R'}, {'t', 'T'}, {'y', 'Y'},
     {'u', 'U'}, {'i', 'I'}, {'o', 'O'}, {'p', 'P'}, {'[', '{'}, {']', '}'}, {'\\', '|'}},
    {{K_FN, K_FN}, {K_SHIFT, K_SHIFT}, {'a', 'A'}, {'s', 'S'}, {'d', 'D'}, {'f', 'F'}, {'g', 'G'},
     {'h', 'H'}, {'j', 'J'}, {'k', 'K'}, {'l', 'L'}, {';', ':'}, {'\'', '"'}, {K_ENTER, K_ENTER}},
    {{K_CTRL, K_CTRL}, {K_OPT, K_OPT}, {K_ALT, K_ALT}, {'z', 'Z'}, {'x', 'X'}, {'c', 'C'}, {'v', 'V'},
     {'b', 'B'}, {'n', 'N'}, {'m', 'M'}, {',', '<'}, {'.', '>'}, {'/', '?'}, {' ', ' '}},
};

static i2c_master_dev_handle_t s_dev;
static bool s_shift, s_fn;
static uint8_t s_held_num;  // the key number repeating, 0 for none
static uint32_t s_held_key;
static int64_t s_next_repeat_ms;
static cp0_key_event_t s_ready[READY_LEN];
static uint8_t s_ready_head, s_ready_len;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static esp_err_t reg_write(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = {reg, val};
    return i2c_master_transmit(s_dev, b, sizeof(b), 50);
}

static esp_err_t reg_read(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, val, 1, 50);
}

// The layout cell for a TCA8418 key number (1 + 10 * row + column of its
// 7x8 matrix), or NULL if that number isn't wired.
static const char *lookup(uint8_t num)
{
    if (num < 1) return NULL;
    uint8_t row = (num - 1) / 10, col = (num - 1) % 10;
    if (row > 6 || col > 7) return NULL;
    return s_map[col % 4][row * 2 + (col > 3 ? 1 : 0)];
}

static bool repeats(uint32_t key)
{
    return key == CP0_K_BACKSPACE || key == CP0_K_UP || key == CP0_K_DOWN || key == CP0_K_LEFT ||
           key == CP0_K_RIGHT;
}

static uint32_t fn_key(char c)
{
    switch (c) {
    case ';': return CP0_K_UP;
    case '.': return CP0_K_DOWN;
    case ',': return CP0_K_LEFT;
    case '/': return CP0_K_RIGHT;
    case '`': return '`';
    case K_BACKSPACE: return CP0_K_DELETE;
    case '=': return CP0_K_VOL_UP;
    case '-': return CP0_K_VOL_DOWN;
    default: return 0;
    }
}

static void push(uint32_t key, bool down)
{
    if (s_ready_len == READY_LEN) return;
    s_ready[(s_ready_head + s_ready_len++) % READY_LEN] = (cp0_key_event_t){key, down};
}

static void on_event(uint8_t num, bool down)
{
    const char *k = lookup(num);
    if (!k) return;
    char c = k[0];
    if (c == K_SHIFT || c == K_FN) {
        *(c == K_SHIFT ? &s_shift : &s_fn) = down;
        return;
    }
    if (c == ' ' && !s_fn) {
        push(CP0_K_SPACE, down);
        return;
    }
    if (!down) {
        if (num == s_held_num) s_held_num = 0;
        return;
    }
    uint32_t key = 0;
    if (s_fn) {
        key = fn_key(c);
    } else {
        switch (c) {
        case K_ENTER: key = CP0_K_ENTER; break;
        case K_BACKSPACE: key = CP0_K_BACKSPACE; break;
        case K_TAB: key = s_shift ? CP0_K_BACKTAB : CP0_K_TAB; break;
        case '`': key = s_shift ? '~' : CP0_K_ESC; break;
        case K_CTRL: case K_OPT: case K_ALT: break;
        default: key = (unsigned char)k[s_shift ? 1 : 0]; break;
        }
    }
    if (!key) return;
    push(key, true);
    if (repeats(key)) {
        s_held_num = num;
        s_held_key = key;
        s_next_repeat_ms = now_ms() + REPEAT_DELAY_MS;
    }
}

// Reads every event the TCA8418 has queued.
static void drain(void)
{
    uint8_t n;
    if (reg_read(REG_KEY_LCK_EC, &n) != ESP_OK) return;
    n &= 0x0F;
    reg_write(REG_INT_STAT, 0x03);
    for (uint8_t i = 0; i < n; i++) {
        uint8_t ev;
        if (reg_read(REG_KEY_EVENT, &ev) != ESP_OK || !ev) break;
        on_event(ev & 0x7F, ev & 0x80);
    }
}

esp_err_t cp0_keys_start(void)
{
    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_KB_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(board_main_i2c_bus(), &dev, &s_dev), TAG, "add");

    // Every pin a key-matrix row or column: rows 0-6, columns 0-7. No GPIO
    // interrupts, debounce on, events into the FIFO.
    static const uint8_t zero[] = {0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B};
    static const uint8_t ones[] = {0x20, 0x21, 0x22, 0x1A, 0x1B, 0x1C};
    for (size_t i = 0; i < sizeof(zero); i++) ESP_RETURN_ON_ERROR(reg_write(zero[i], 0x00), TAG, "TCA8418 not responding");
    for (size_t i = 0; i < sizeof(ones); i++) ESP_RETURN_ON_ERROR(reg_write(ones[i], 0xFF), TAG, "init");
    ESP_RETURN_ON_ERROR(reg_write(0x1D, 0x7F), TAG, "rows");
    ESP_RETURN_ON_ERROR(reg_write(0x1E, 0xFF), TAG, "cols");
    ESP_RETURN_ON_ERROR(reg_write(0x1F, 0x00), TAG, "cols");
    for (int i = 0; i < 16; i++) {  // whatever was queued before now
        uint8_t ev;
        if (reg_read(REG_KEY_EVENT, &ev) != ESP_OK || !ev) break;
    }
    ESP_RETURN_ON_ERROR(reg_write(REG_INT_STAT, 0x03), TAG, "int");
    ESP_RETURN_ON_ERROR(reg_write(REG_CFG, CFG_KE_IEN), TAG, "cfg");

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOARD_KB_INT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
    ESP_LOGI(TAG, "TCA8418 ready");
    return ESP_OK;
}

bool cp0_keys_next(cp0_key_event_t *ev)
{
    if (!s_dev) return false;
    if (!s_ready_len && gpio_get_level(BOARD_KB_INT) == 0) drain();
    if (s_ready_len) {
        *ev = s_ready[s_ready_head];
        s_ready_head = (s_ready_head + 1) % READY_LEN;
        s_ready_len--;
        return true;
    }
    int64_t now = now_ms();
    if (!s_held_num || now < s_next_repeat_ms) return false;
    s_next_repeat_ms = now + REPEAT_MS;
    *ev = (cp0_key_event_t){s_held_key, true};
    return true;
}

uint32_t cp0_keys_esc_held_ms(void)
{
    return 0;
}
