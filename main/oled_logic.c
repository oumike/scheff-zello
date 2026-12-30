#include "oled_logic.h"

#include <string.h>

#define LONG_PRESS_MS 1000u
#define PWR_SETTLE_MS 2000u
#define SCREEN_ON_MS 60000u
#define WIFI_FALLBACK_MS 60000u
#define COMBO_MS 3000u

btn_event_t btn_poll(btn_t *b, bool down, uint32_t now_ms)
{
    if (down && !b->down) {
        b->down = true;
        b->long_sent = false;
        b->swallowed = false;
        b->since = now_ms;
        return BTN_NONE;
    }
    if (down) {
        if (!b->swallowed && !b->long_sent && now_ms - b->since >= LONG_PRESS_MS) {
            b->long_sent = true;
            return BTN_LONG;
        }
        return BTN_NONE;
    }
    if (!b->down) return BTN_NONE;
    b->down = false;
    return b->swallowed || b->long_sent ? BTN_NONE : BTN_SHORT;
}

void btn_swallow(btn_t *b)
{
    if (b->down) b->swallowed = true;
}

void pwr_key_init(pwr_key_t *k, int level, uint32_t now_ms)
{
    memset(k, 0, sizeof(*k));
    k->last_level = level;
    k->since = now_ms;
}

bool pwr_key_down(pwr_key_t *k, int level, uint32_t now_ms)
{
    if (!k->known) {
        if (level != k->last_level) {
            k->last_level = level;
            k->since = now_ms;
            return false;
        }
        if (now_ms - k->since < PWR_SETTLE_MS) return false;
        k->known = true;
        k->idle_level = level;
    }
    return level != k->idle_level;
}

void oled_saver_init(oled_saver_t *s, uint32_t now_ms)
{
    memset(s, 0, sizeof(*s));
    s->lit = true;
    s->button_at = now_ms;
    s->rx_end = now_ms - SCREEN_ON_MS;
}

void oled_saver_button(oled_saver_t *s, uint32_t now_ms)
{
    s->forced_off = false;
    s->button_at = now_ms;
    s->lit = true;
}

void oled_saver_receiving(oled_saver_t *s, bool receiving, uint32_t now_ms)
{
    if (receiving && !s->rx) {
        s->forced_off = false;
        s->lit = true;
    } else if (!receiving && s->rx) {
        s->rx_end = now_ms;
    }
    s->rx = receiving;
}

void oled_saver_force_off(oled_saver_t *s)
{
    s->forced_off = true;
    s->lit = false;
}

bool oled_saver_lit(oled_saver_t *s, uint32_t now_ms)
{
    s->lit = !s->forced_off &&
             (now_ms - s->button_at < SCREEN_ON_MS || s->rx || now_ms - s->rx_end < SCREEN_ON_MS);
    return s->lit;
}

bool wifi_fallback_poll(wifi_fallback_t *w, bool onboarded, bool has_ip, uint32_t now_ms)
{
    if (!onboarded || has_ip) {
        w->down = false;
        w->fired = false;
        return false;
    }
    if (!w->down) {
        w->down = true;
        w->since = now_ms;
    }
    if (w->fired || now_ms - w->since < WIFI_FALLBACK_MS) return false;
    w->fired = true;
    return true;
}

bool combo_poll(combo_t *c, bool menu_down, bool boot_down, uint32_t now_ms)
{
    if (!(menu_down && boot_down)) {
        c->held = false;
        c->fired = false;
        return false;
    }
    if (!c->held) {
        c->held = true;
        c->since = now_ms;
    }
    if (c->fired || now_ms - c->since < COMBO_MS) return false;
    c->fired = true;
    return true;
}

bool combo_engaged(const combo_t *c)
{
    return c->held;
}
