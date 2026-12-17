#include "/tmp/Ndless/ndless-sdk/include/keys.h"
#include <libndls.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "casio_font.h"
#include "display.h"
#include "emu.h"
#include "g3a.h"
#include "keys.h"
#include "platform.h"

#define SLICE_MS 16
#define FRAME_SKIP 3
#define MAX_GAMES 64
#define DOWN_SZ 256
#define PATH_SZ 256
#define NAME_SZ 64
#define DIR_CNT 3
#define G3A_PATH_SZ 512
#define ERR_MSG_SZ 256
#define FONT_CHARS 95
#define FONT_ROWS 8
#define ZERO_IDX 0
#define ONE_IDX 1

/* Direct RGB565 VRAM buffer for fast lcd_blit() without SDL overhead */
static uint16_t vram[320 * 240] __attribute__((aligned(32)));

static int g_lang = LANG_EN;
static int g_battery = BATTERY_CENTIVOLTS;
static int g_font = FONT_STYLE_CLASSIC;
static uint32_t g_last_hash = 0;

/* Live FPS counter state */
static uint32_t g_fps_frames = 0;
static uint32_t g_fps_last_ms = 0;
static int g_current_fps = 0;
static char g_fps_str[16] = "FPS:--";
static bool g_fps_dirty = true;

static const uint8_t FONT8X8[FONT_CHARS][FONT_ROWS] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00},
    {0x36,0x36,0x00,0x00,0x00,0x00,0x00,0x00},{0x36,0x36,0x7F,0x36,0x7F,0x36,0x36,0x00},
    {0x0C,0x3E,0x03,0x1E,0x30,0x1F,0x0C,0x00},{0x00,0x63,0x33,0x18,0x0C,0x66,0x63,0x00},
    {0x1C,0x36,0x1C,0x6E,0x3B,0x33,0x6E,0x00},{0x06,0x06,0x03,0x00,0x00,0x00,0x00,0x00},
    {0x18,0x0C,0x06,0x06,0x06,0x0C,0x18,0x00},{0x06,0x0C,0x18,0x18,0x18,0x0C,0x06,0x00},
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00},{0x00,0x0C,0x0C,0x3F,0x0C,0x0C,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C,0x06},{0x00,0x00,0x00,0x3F,0x00,0x00,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C,0x00},{0x60,0x30,0x18,0x0C,0x06,0x03,0x01,0x00},
    {0x3E,0x63,0x73,0x7B,0x6F,0x67,0x3E,0x00},{0x0C,0x0E,0x0C,0x0C,0x0C,0x0C,0x3F,0x00},
    {0x1E,0x33,0x30,0x1C,0x06,0x33,0x3F,0x00},{0x1E,0x33,0x30,0x1C,0x30,0x33,0x1E,0x00},
    {0x38,0x3C,0x36,0x33,0x7F,0x30,0x78,0x00},{0x3F,0x03,0x1F,0x30,0x30,0x33,0x1E,0x00},
    {0x1C,0x06,0x03,0x1F,0x33,0x33,0x1E,0x00},{0x3F,0x33,0x30,0x18,0x0C,0x0C,0x0C,0x00},
    {0x1E,0x33,0x33,0x1E,0x33,0x33,0x1E,0x00},{0x1E,0x33,0x33,0x3E,0x30,0x18,0x0E,0x00},
    {0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x00},{0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x06},
    {0x18,0x0C,0x06,0x03,0x06,0x0C,0x18,0x00},{0x00,0x00,0x3F,0x00,0x00,0x3F,0x00,0x00},
    {0x06,0x0C,0x18,0x30,0x18,0x0C,0x06,0x00},{0x1E,0x33,0x30,0x18,0x0C,0x00,0x0C,0x00},
    {0x3E,0x63,0x7B,0x7B,0x7B,0x03,0x1E,0x00},{0x0C,0x1E,0x33,0x33,0x3F,0x33,0x33,0x00},
    {0x3F,0x66,0x66,0x3E,0x66,0x66,0x3F,0x00},{0x3C,0x66,0x03,0x03,0x03,0x66,0x3C,0x00},
    {0x1F,0x36,0x66,0x66,0x66,0x36,0x1F,0x00},{0x7F,0x46,0x16,0x1E,0x16,0x46,0x7F,0x00},
    {0x7F,0x46,0x16,0x1E,0x16,0x06,0x0F,0x00},{0x3C,0x66,0x03,0x03,0x73,0x66,0x7C,0x00},
    {0x33,0x33,0x33,0x3F,0x33,0x33,0x33,0x00},{0x1E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00},
    {0x78,0x30,0x30,0x30,0x33,0x33,0x1E,0x00},{0x67,0x66,0x36,0x1E,0x36,0x66,0x67,0x00},
    {0x0F,0x06,0x06,0x06,0x46,0x66,0x7F,0x00},{0x63,0x77,0x7F,0x7F,0x6B,0x63,0x63,0x00},
    {0x63,0x67,0x6F,0x7B,0x73,0x63,0x63,0x00},{0x1C,0x36,0x63,0x63,0x63,0x36,0x1C,0x00},
    {0x3F,0x66,0x66,0x3E,0x06,0x06,0x0F,0x00},{0x1E,0x33,0x33,0x33,0x3B,0x1E,0x38,0x00},
    {0x3F,0x66,0x66,0x3E,0x36,0x66,0x67,0x00},{0x1E,0x33,0x07,0x0E,0x38,0x33,0x1E,0x00},
    {0x3F,0x2D,0x0C,0x0C,0x0C,0x0C,0x1E,0x00},{0x33,0x33,0x33,0x33,0x33,0x33,0x3F,0x00},
    {0x33,0x33,0x33,0x33,0x33,0x1E,0x0C,0x00},{0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00},
    {0x63,0x63,0x36,0x1C,0x1C,0x36,0x63,0x00},{0x33,0x33,0x33,0x1E,0x0C,0x0C,0x1E,0x00},
    {0x7F,0x61,0x31,0x18,0x4C,0x46,0x7F,0x00},{0x1E,0x06,0x06,0x06,0x06,0x06,0x1E,0x00},
    {0x03,0x06,0x0C,0x18,0x30,0x60,0x40,0x00},{0x1E,0x18,0x18,0x18,0x18,0x18,0x1E,0x00},
    {0x08,0x1C,0x36,0x63,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF},
    {0x0C,0x0C,0x18,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x1E,0x30,0x3E,0x33,0x6E,0x00},
    {0x07,0x06,0x06,0x3E,0x66,0x66,0x3B,0x00},{0x00,0x00,0x1E,0x33,0x03,0x33,0x1E,0x00},
    {0x38,0x30,0x30,0x3E,0x33,0x33,0x6E,0x00},{0x00,0x00,0x1E,0x33,0x3F,0x03,0x1E,0x00},
    {0x1C,0x36,0x06,0x0F,0x06,0x06,0x0F,0x00},{0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x1F},
    {0x07,0x06,0x36,0x6E,0x66,0x66,0x67,0x00},{0x0C,0x00,0x0E,0x0C,0x0C,0x0C,0x1E,0x00},
    {0x30,0x00,0x30,0x30,0x30,0x33,0x33,0x1E},{0x07,0x06,0x66,0x36,0x1E,0x36,0x67,0x00},
    {0x0E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00},{0x00,0x00,0x33,0x7F,0x7F,0x6B,0x63,0x00},
    {0x00,0x00,0x1F,0x33,0x33,0x33,0x33,0x00},{0x00,0x00,0x1E,0x33,0x33,0x33,0x1E,0x00},
    {0x00,0x00,0x3B,0x66,0x66,0x3E,0x06,0x0F},{0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x78},
    {0x00,0x00,0x3B,0x6E,0x66,0x06,0x0F,0x00},{0x00,0x00,0x3E,0x03,0x1E,0x30,0x1F,0x00},
    {0x08,0x0C,0x3E,0x0C,0x0C,0x2C,0x18,0x00},{0x00,0x00,0x33,0x33,0x33,0x33,0x6E,0x00},
    {0x00,0x00,0x33,0x33,0x33,0x1E,0x0C,0x00},{0x00,0x00,0x63,0x6B,0x7F,0x7F,0x36,0x00},
    {0x00,0x00,0x63,0x36,0x1C,0x36,0x63,0x00},{0x00,0x00,0x33,0x33,0x33,0x3E,0x30,0x1F},
    {0x00,0x00,0x3F,0x19,0x0C,0x26,0x3F,0x00},{0x38,0x0C,0x0C,0x07,0x0C,0x0C,0x38,0x00},
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00},{0x07,0x0C,0x0C,0x38,0x0C,0x0C,0x07,0x00},
    {0x6E,0x3B,0x00,0x00,0x00,0x00,0x00,0x00}
};

/* Hardware 32,768 Hz free-running timer on TI-Nspire CX / CX II -> milliseconds */
uint64_t platform_ticks_ms(void) {
    static uint32_t last_raw = 0;
    static uint64_t total_ticks = 0;
    volatile uint32_t *timer_val = (volatile uint32_t *)0x900D000C;
    uint32_t now = *timer_val;
    uint32_t delta = (now >= last_raw) ? (now - last_raw) : (0xFFFFFFFFU - last_raw + now + 1U);
    last_raw = now;
    total_ticks += delta;
    return (total_ticks * 1000ULL) >> 15;
}

void platform_delay_ms(uint32_t ms) {
    msleep(ms);
}

const uint8_t *platform_glyph(char c) {
    unsigned char u = (unsigned char)c;
    if (u < 0x20 || u >= 0x20 + FONT_CHARS) u = '?';
    return FONT8X8[u - 0x20];
}

static void draw_str(int x, int y, const char *s, uint16_t fg) {
    for (; *s && x < 312; s++, x += 8) {
        const uint8_t *g = platform_glyph(*s);
        for (int row = 0; row < 8 && y + row < 240; row++) {
            uint8_t bits = g[row];
            uint16_t *dst_row = &vram[(y + row) * 320 + x];
            for (int col = 0; col < 8; col++) {
                if (bits & (1 << col))
                    dst_row[col] = fg;
            }
        }
    }
}

static void fill_rect(int x, int y, int w, int h, uint16_t color) {
    for (int r = y; r < y + h && r < 240; r++) {
        uint16_t *dst_row = &vram[r * 320 + x];
        for (int c = 0; c < w && (x + c) < 320; c++) {
            dst_row[c] = color;
        }
    }
}

static inline void present_vram(void) {
    lcd_blit(vram, SCR_320x240_565);
}

static bool show_pause_menu(void) {
    while (isKeyPressed(KEY_NSPIRE_MENU)) msleep(15);

    int sel = 0;
    for (;;) {
        if (isKeyPressed(KEY_NSPIRE_UP) && sel > 0) {
            sel = 0;
            msleep(140);
        }
        if (isKeyPressed(KEY_NSPIRE_DOWN) && sel < 1) {
            sel = 1;
            msleep(140);
        }
        if (isKeyPressed(KEY_NSPIRE_ESC) || isKeyPressed(KEY_NSPIRE_MENU)) {
            while (isKeyPressed(KEY_NSPIRE_ESC) || isKeyPressed(KEY_NSPIRE_MENU)) msleep(15);
            g_last_hash = 0;
            g_fps_dirty = true;
            return false;
        }
        if (isKeyPressed(KEY_NSPIRE_ENTER) || isKeyPressed(KEY_NSPIRE_CLICK)) {
            while (isKeyPressed(KEY_NSPIRE_ENTER) || isKeyPressed(KEY_NSPIRE_CLICK)) msleep(15);
            g_last_hash = 0;
            g_fps_dirty = true;
            return sel == 1;
        }

        fill_rect(58, 68, 204, 104, 0xFFFF);
        fill_rect(60, 70, 200, 100, 0x1082);
        fill_rect(60, 70, 200, 22, 0x2A69);
        draw_str(108, 77, "GAME PAUSED", 0xFFFF);

        if (sel == 0) {
            fill_rect(72, 102, 176, 18, 0x04BF);
            draw_str(116, 107, "Resume", 0xFFFF);
            draw_str(92, 131, "Exit Emulator", 0xDEFB);
        } else {
            draw_str(116, 107, "Resume", 0xDEFB);
            fill_rect(72, 126, 176, 18, 0xC800);
            draw_str(92, 131, "Exit Emulator", 0xFFFF);
        }
        draw_str(74, 154, "Up/Dn: Move  Enter: OK", 0xBDF7);

        present_vram();
        msleep(20);
    }
}

void platform_present(const uint16_t *fb, int w, int h) {
    if (!fb) return;

    /* Update live FPS counter every 500ms */
    g_fps_frames++;
    uint32_t now_ms = (uint32_t)platform_ticks_ms();
    if (g_fps_last_ms == 0) {
        g_fps_last_ms = now_ms;
    } else if (now_ms - g_fps_last_ms >= 500) {
        g_current_fps = (int)((g_fps_frames * 1000U) / (now_ms - g_fps_last_ms));
        snprintf(g_fps_str, sizeof(g_fps_str), "FPS:%d", g_current_fps);
        g_fps_frames = 0;
        g_fps_last_ms = now_ms;
        g_fps_dirty = true;
    }

    /* Fast XOR-shift hash (avoids slow ARM9 32-bit multiply per sample) */
    uint32_t hash = 0x811C9DC5u;
    const uint32_t *fb32 = (const uint32_t *)fb;
    int words = (w * h) >> 1;
    for (int i = 0; i < words; i += 64) {
        hash = ((hash << 5) | (hash >> 27)) ^ fb32[i];
    }

    /* Skip full screen redraw if frame didn't change and FPS text didn't update */
    if (hash == g_last_hash && !g_fps_dirty) return;
    g_last_hash = hash;
    g_fps_dirty = false;

    static int sx[320], sy[240], last_w = 0, last_h = 0;
    if (w != last_w || h != last_h) {
        for (int x = 0; x < 320; x++) sx[x] = (x * w) / 320;
        for (int y = 0; y < 240; y++) sy[y] = (y * h) / 240;
        last_w = w;
        last_h = h;
    }

    for (int y = 0; y < 240; y++) {
        const uint16_t *src_row = fb + sy[y] * w;
        uint16_t *dst_row = vram + y * 320;
        for (int x = 0; x < 320; x += 4) {
            dst_row[x]     = src_row[sx[x]];
dst_row[x + 1] = src_row[sx[x + 1]];
dst_row[x + 2] = src_row[sx[x + 2]];
dst_row[x + 3] = src_row[sx[x + 3]];
}
}
/* Draw dark badge + green FPS readout in top-left corner */
int badge_w = (int)strlen(g_fps_str) * 8 + 6;
fill_rect(2, 2, badge_w, 12, 0x0000);
draw_str(5, 4, g_fps_str, 0x07E0);
present_vram();
}
static void set_key_name(bool *down, const char *name) {
int idx = key_find(name);
if (idx >= 0 && idx < DOWN_SZ) down[idx] = true;
}
bool platform_poll(bool *down) {
memset(down, 0, DOWN_SZ);
if (isKeyPressed(KEY_NSPIRE_MENU)) {
if (show_pause_menu()) return false;
}
if (isKeyPressed(KEY_NSPIRE_ENTER) || isKeyPressed(KEY_NSPIRE_CLICK)) set_key_name(down, "EXE");
if (isKeyPressed(KEY_NSPIRE_ESC)) set_key_name(down, "EXIT");
if (isKeyPressed(KEY_NSPIRE_SCRATCHPAD)) set_key_name(down, "MENU");
if (isKeyPressed(KEY_NSPIRE_SHIFT)) set_key_name(down, "SHIFT");
if (isKeyPressed(KEY_NSPIRE_CTRL)) set_key_name(down, "ALPHA");
if (isKeyPressed(KEY_NSPIRE_VAR)) set_key_name(down, "VARS");
if (isKeyPressed(KEY_NSPIRE_DOC)) set_key_name(down, "OPTN");
if (isKeyPressed(KEY_NSPIRE_DEL)) set_key_name(down, "DEL");
if (isKeyPressed(KEY_NSPIRE_TAB)) set_key_name(down, "AC");
if (isKeyPressed(KEY_NSPIRE_UP)) set_key_name(down, "UP");
if (isKeyPressed(KEY_NSPIRE_DOWN)) set_key_name(down, "DOWN");
if (isKeyPressed(KEY_NSPIRE_LEFT)) set_key_name(down, "LEFT");
if (isKeyPressed(KEY_NSPIRE_RIGHT)) set_key_name(down, "RIGHT");
if (isKeyPressed(KEY_NSPIRE_A)) set_key_name(down, "F1");
if (isKeyPressed(KEY_NSPIRE_B)) set_key_name(down, "F2");
if (isKeyPressed(KEY_NSPIRE_C)) set_key_name(down, "F3");
if (isKeyPressed(KEY_NSPIRE_D)) set_key_name(down, "F4");
if (isKeyPressed(KEY_NSPIRE_E)) set_key_name(down, "F5");
if (isKeyPressed(KEY_NSPIRE_F)) set_key_name(down, "F6");
if (isKeyPressed(KEY_NSPIRE_0)) set_key_name(down, "0");
if (isKeyPressed(KEY_NSPIRE_1)) set_key_name(down, "1");
if (isKeyPressed(KEY_NSPIRE_2)) set_key_name(down, "2");
if (isKeyPressed(KEY_NSPIRE_3)) set_key_name(down, "3");
if (isKeyPressed(KEY_NSPIRE_4)) set_key_name(down, "4");
if (isKeyPressed(KEY_NSPIRE_5)) set_key_name(down, "5");
if (isKeyPressed(KEY_NSPIRE_6)) set_key_name(down, "6");
if (isKeyPressed(KEY_NSPIRE_7)) set_key_name(down, "7");
if (isKeyPressed(KEY_NSPIRE_8)) set_key_name(down, "8");
if (isKeyPressed(KEY_NSPIRE_9)) set_key_name(down, "9");
if (isKeyPressed(KEY_NSPIRE_PERIOD)) set_key_name(down, "DP");
if (isKeyPressed(KEY_NSPIRE_NEGATIVE)) set_key_name(down, "NEG");
if (isKeyPressed(KEY_NSPIRE_G)) set_key_name(down, "PLUS");
if (isKeyPressed(KEY_NSPIRE_H)) set_key_name(down, "MINUS");
if (isKeyPressed(KEY_NSPIRE_I)) set_key_name(down, "MULT");
if (isKeyPressed(KEY_NSPIRE_J)) set_key_name(down, "DIV");
if (isKeyPressed(KEY_NSPIRE_K)) set_key_name(down, "LPAR");
if (isKeyPressed(KEY_NSPIRE_L)) set_key_name(down, "RPAR");
if (isKeyPressed(KEY_NSPIRE_M)) set_key_name(down, "COMMA");
if (isKeyPressed(KEY_NSPIRE_N)) set_key_name(down, "SQUARE");
if (isKeyPressed(KEY_NSPIRE_O)) set_key_name(down, "POWER");
if (isKeyPressed(KEY_NSPIRE_P)) set_key_name(down, "LOG");
if (isKeyPressed(KEY_NSPIRE_Q)) set_key_name(down, "LN");
if (isKeyPressed(KEY_NSPIRE_R)) set_key_name(down, "SIN");
if (isKeyPressed(KEY_NSPIRE_S)) set_key_name(down, "COS");
if (isKeyPressed(KEY_NSPIRE_T)) set_key_name(down, "TAN");
return true;
}
int platform_wait_key_timeout(uint32_t ms) {
uint64_t start = platform_ticks_ms();
bool down[DOWN_SZ];
while (platform_ticks_ms() - start < ms) {
if (!platform_poll(down)) return -1;
for (int i = 0; i < KEY_COUNT; i++) {
if (down[i]) {
msleep(60);
return i;
}
}
msleep(10);
}
return -2;
}
int platform_wait_key(void) {
bool down[DOWN_SZ];
for (;;) {
if (!platform_poll(down)) return -1;
for (int i = 0; i < KEY_COUNT; i++) {
if (down[i]) {
msleep(80);
return i;
}
}
msleep(15);
}
}
void platform_clock(uint64_t emu_ms) { (void)emu_ms; }
void platform_set_key_mode(bool shift, int alpha) { (void)shift; (void)alpha; }
void platform_set_os_status(const char *msg) { (void)msg; }
void platform_set_status_area_shown(bool shown) { (void)shown; }
void platform_set_language(int lang) { g_lang = lang; }
int platform_language(void) { return g_lang; }
void platform_flash(const char *msg) { (void)msg; }
bool platform_save_bmp(const char *path, const uint16_t *pixels, int w, int h) {
(void)path; (void)pixels; (void)w; (void)h;
return false;
}
bool platform_save_image(const char *path, const uint16_t *pixels, int w, int h, int scale) {
(void)path; (void)pixels; (void)w; (void)h; (void)scale;
return false;
}
static bool pick_g3a_file(char *out, size_t cap) {
static char paths[MAX_GAMES][PATH_SZ];
static char names[MAX_GAMES][NAME_SZ];
int count = 0;
const char *dirs[DIR_CNT] = {"/documents/casio", "/documents", "."};
for (int d = 0; d < DIR_CNT && count < MAX_GAMES; d++) {
DIR *dir = opendir(dirs[d]);
if (!dir) continue;
struct dirent *ent;
while ((ent = readdir(dir)) != NULL && count < MAX_GAMES) {
if (strstr(ent->d_name, ".g3a")) {
snprintf(paths[count], sizeof(paths[ZERO_IDX]), "%s/%s", dirs[d], ent->d_name);
snprintf(names[count], sizeof(names[ZERO_IDX]), "%s", ent->d_name);
count++;
}
}
closedir(dir);
}
if (count == 0) return false;
if (count == 1) {
snprintf(out, cap, "%s", paths[ZERO_IDX]);
return true;
}
int sel = 0, scroll = 0;
const int visible = 11;
for (;;) {
if (isKeyPressed(KEY_NSPIRE_ESC)) return false;
if (isKeyPressed(KEY_NSPIRE_UP) && sel > 0) {
sel--;
if (sel < scroll) scroll = sel;
msleep(120);
}
if (isKeyPressed(KEY_NSPIRE_DOWN) && sel < count - 1) {
sel++;
if (sel >= scroll + visible) scroll = sel - visible + 1;
msleep(120);
}
if (isKeyPressed(KEY_NSPIRE_ENTER) || isKeyPressed(KEY_NSPIRE_CLICK)) {
msleep(150);
snprintf(out, cap, "%s", paths[sel]);
return true;
}
fill_rect(0, 0, 320, 240, 0x1082);
fill_rect(0, 0, 320, 22, 0x2A69);
draw_str(8, 7, "emuCasioCalc by ianthesussy", 0xFFFF);
for (int i = 0; i < visible && scroll + i < count; i++) {
int idx = scroll + i;
int y = 30 + i * 17;
if (idx == sel) {
fill_rect(6, y - 2, 308, 14, 0x04BF);
draw_str(12, y + 1, names[idx], 0xFFFF);
} else {
draw_str(12, y + 1, names[idx], 0xDEFB);
}
}
fill_rect(0, 222, 320, 18, 0x0841);
draw_str(8, 227, "Up/Down: Move  Enter: Run  Menu: Pause", 0xBDF7);
present_vram();
msleep(20);
}
}
int main(int argc, char **argv) {
lcd_init(SCR_320x240_565);
mkdir("/documents/casio", 0755);
mkdir("/documents/casio/storage", 0755);
char g3a_path[G3A_PATH_SZ] = {0};
if (argc > 1 && argv[ONE_IDX]) {
snprintf(g3a_path, sizeof(g3a_path), "%s", argv[ONE_IDX]);
} else if (!pick_g3a_file(g3a_path, sizeof(g3a_path))) {
bool canceled = isKeyPressed(KEY_NSPIRE_ESC);
lcd_init(SCR_TYPE_INVALID);
if (!canceled) {
show_msgbox("emuCasioCalc", "Place .g3a.tns files in /documents/casio/ and reopen!");
}
return 0;
}
static G3aFile file;
static Emu emu;
if (!g3a_read(g3a_path, &file)) {
lcd_init(SCR_TYPE_INVALID);
show_msgbox("Error", "Failed to read .g3a file.");
return 1;
}
memset(&emu, 0, sizeof(emu));
if (!emu_init(&emu, MODEL_CG50)) {
g3a_close(&file);
lcd_init(SCR_TYPE_INVALID);
show_msgbox("Error", "Out of RAM initializing emulator.");
return 1;
}
emu.data_dir = "/documents/casio/storage";
emu.battery_cv = g_battery;
emu.language = g_lang;
display_set_font_style(g_font);
if (!g3a_map(&emu, &file)) {
emu_free(&emu);
g3a_close(&file);
lcd_init(SCR_TYPE_INVALID);
show_msgbox("Error", "Failed to map .g3a into memory.");
return 1;
}
emu_start(&emu);
bool down[DOWN_SZ] = {0};
int frame_skip = 0;
while (emu.cpu.state == CPU_RUNNING) {
uint32_t hz = sh7305_iphi_hz(&emu.hw);
/* Run full 16ms slice (hz / 1000 instead of hz / 4000) */
emu_run(&emu, ((uint64_t)hz / 1000) * SLICE_MS);
if (!platform_poll(down)) break;
emu_update_keys(&emu, down);
if (++frame_skip >= FRAME_SKIP) {
frame_skip = 0;
emu_present(&emu);
}
}
int final_state = emu.cpu.state;
char err_msg[ERR_MSG_SZ] = {0};
if (final_state == CPU_ERROR) {
snprintf(err_msg, sizeof(err_msg), "CPU Error: %s\nPC: %08lX", emu.cpu.error, (unsigned long)emu.cpu.pc);
}
emu_free(&emu);
g3a_close(&file);
lcd_init(SCR_TYPE_INVALID);
if (final_state == CPU_ERROR) {
show_msgbox("Add-in Stopped", err_msg);
}
return 0;
}
