/* Snake Byte - native C port of the 2018 Apple II version (src/snakebyte.s).
 *
 * Original game (c) 1982 Chuck Sommerville / Sirius Software
 * ProDOS version 2018 Brutal Deluxe Software
 *
 * Game rules, graphics, sounds and speed follow the 6502 code. As there, the
 * 40x40 lo-res grid is the real playfield and the hi-res picture is a copy of
 * it. Keyboard handling is new: see press_play_key().
 */
#ifdef SNAKEBYTE_NO_SDL        /* included by mac/main.m or windows/main.c, which do the work of SDL */
#define NO_SDL 1
#else
#define NO_SDL 0
#include <SDL.h>
#endif
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "data.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#define WEB 1
#else
#define WEB 0
#endif

/* linux/saver.c plays only the demo and shows the pictures itself. */
#ifdef SNAKEBYTE_SAVER
#define SAVER 1
#else
#define SAVER 0
#endif

/* Hooks for test programs that include this file. */
#ifndef TRACE_MOVE
#define TRACE_MOVE()
#endif
#ifndef TRACE_SOUND
#define TRACE_SOUND()
#endif
#ifndef MENU_MS
#define MENU_MS 8000
#endif
#ifndef NO_WAIT
#define NO_WAIT 0
#endif

enum { GRID = 40, LINES = 192, DOTS = 560 };
enum { RIGHT = 1, UP, LEFT, DOWN };                 /* also body cell colors */
enum { EMPTY = 0, PLUM = 3, WALL = 5, HEAD = 7, GATE = 13, APPLE = 15 };
enum { HIT_EXIT = 0, HIT_APPLE = 15, HIT_SKIP = 0xFD, HIT_TIMEOUT = 0xFE, HIT_QUIT = 0xFF };
enum { SHAPE_APPLE = 1, SHAPE_SOLID = 0x15, SHAPE_PLUM = 0x1A };
enum { GATE_L = 18, GATE_X = 20, GATE_R = 22, LAST = GRID - 1 };

static const int dir_dx[5] = {0, 1, 0, -1, 0};
static const int dir_dy[5] = {0, 0, -1, 0, 1};

/* ------------------------------------------------------------------ */
/* Game state                                                          */

typedef struct { int x, y, dx, dy; } Plum;

static uint8_t grid[GRID][GRID];            /* lo-res colors, [y][x] */
static uint8_t screen[LINES][GRID];         /* hi-res bytes, [line][column] */
static uint8_t title[LINES][GRID];
static bool show_title, dirty = true;

/* What the V key switches: COLOR and CRT can be combined. */
enum { COLOR = 1, CRT = 2 };
static int view;

static int head_x, head_y, head_dir, tail_x, tail_y;
static int grow_count, timer_left, time_limit, level_time, speed;
static int turn_click, gulp_pitch;          /* sounds in progress */
static bool belly_flag, demo_mode, demo_shown, cheat, muted, demo_muted, paused;
static enum { ASK_NOTHING, ASK_PLUMS, ASK_CRASH } asking;
static bool classic_arrows = true;          /* left/right turn the snake */
static int num_plums, level_index, level_shown, rnd;
static int apples_left, apples_shown, apples_eaten, apples_quota;
static int snakes_left, snakes_at_start, apple_value;
static unsigned score, high_score;
static int demo_plums = 1, first_level = 1;
static Plum plums[4];

/* ------------------------------------------------------------------ */
/* Sound: the Apple II speaker flips on each access. A sound is a list   */
/* of waits, in CPU cycles, each followed by a flip, and a silent tail.  */
/* There is one speaker, so sounds follow each other and never mix.      */

#define CPU_HZ 1020484.0
enum { RATE = 44100, FLIPS_MAX = 8500, MAX_LAG = 40000 };

typedef struct { int wait[FLIPS_MAX]; int count, tail; } Sound;
static Sound draft;                 /* being built by add_wait() and flip() */
static Sound playing;               /* owned by the audio thread, as are these: */
static int play_pos;
static double play_left;            /* cycles to the next flip, or of the tail */
static bool cone;
#if NO_SDL
static bool audio;
#else
static SDL_AudioDeviceID audio;
#endif

/* The demo is running, not the menu, which also has demo_mode set. */
static bool in_demo(void)
{
    return demo_mode && asking != ASK_PLUMS;
}

static void render_sound(float *out, int count, double rate)
{
    static float last_in, last_out;
    const double sample = CPU_HZ / rate;
    for (int i = 0; i < count; i++) {
        double room = sample, high = 0;
        while (play_pos < playing.count && play_left <= room) {
            high += cone ? play_left : 0;
            room -= play_left;
            cone = !cone;
            play_pos++;
            play_left = play_pos < playing.count ? playing.wait[play_pos] : playing.tail;
        }
        high += cone ? room : 0;
        play_left = fmax(play_left - room, 0);
        float in = (float)(high / sample);
        last_out = in - last_in + 0.998f * last_out;    /* remove DC */
        last_in = in;
        out[i] = (in_demo() ? demo_muted : muted) ? 0 : 0.2f * last_out;
    }
}

#if WEB
/* The page plays each sound as a whole, right after the one before. SDL would
 * feed it in small pieces from the game's own thread, late and with gaps. */
EM_JS(double, web_audio_rate, (void), {
    const a = Module.audio;
    return a && a.state === 'running' ? a.sampleRate : 0;
});
EM_JS(void, web_audio_play, (const float *samples, int count), {
    const a = Module.audio, rate = a.sampleRate, soon = a.currentTime + 0.005;
    const b = a.createBuffer(1, count, rate), src = a.createBufferSource();
    b.copyToChannel(HEAPF32.subarray(samples >> 2, (samples >> 2) + count), 0);
    let at = Module.audioEnd || 0;
    if (at < soon || at > soon + 0.05) at = Math.ceil(soon * rate) / rate;
    src.buffer = b;
    src.connect(a.destination);
    src.start(at);
    Module.audioEnd = at + count / rate;
});

static void web_play(void)
{
    static float samples[200000];
    double rate = web_audio_rate(), total = play_left;
    if (rate == 0) {                            /* no key pressed yet */
        play_pos = playing.count;
        play_left = 0;
        return;
    }
    for (int i = 1; i < playing.count; i++) total += playing.wait[i];
    if (playing.count) total += playing.tail;
    int count = (int)fmin(total * rate / CPU_HZ, 200000);
    if (count < 1) return;
    render_sound(samples, count, rate);
    web_audio_play(samples, count);
}
static void lock_audio(void) {}
static void unlock_audio(void) { web_play(); }
#elif !NO_SDL
static void audio_callback(void *user, Uint8 *stream, int bytes)
{
    (void)user;
    render_sound((float *)stream, bytes / (int)sizeof(float), RATE);
}
static void lock_audio(void) { SDL_LockAudioDevice(audio); }
static void unlock_audio(void) { SDL_UnlockAudioDevice(audio); }
#endif

static void add_wait(int cycles) { draft.tail += cycles; }

static void flip(void)
{
    if (draft.count < FLIPS_MAX) {
        draft.wait[draft.count++] = draft.tail;
        draft.tail = 0;
    }
}

/* Play the draft right after the current sound; returns its length in ms. */
static double play(void)
{
    double total = draft.tail;
    for (int i = 0; i < draft.count; i++) total += draft.wait[i];
    TRACE_SOUND();
    if (audio || WEB) {
        lock_audio();
        /* The sound card runs a little behind the game: keep what is left,
         * unless that is too much. */
        int rest = playing.count - play_pos;
        double lag = play_left;
        for (int i = play_pos + 1; i < playing.count; i++) lag += playing.wait[i];
        if (rest > 0) lag += playing.tail;
        if (lag > MAX_LAG || rest + draft.count > FLIPS_MAX) {
            rest = 0;
            play_left = playing.tail = 0;
        }
        if (rest > 0) {
            memmove(playing.wait, playing.wait + play_pos, sizeof(int) * (size_t)rest);
            draft.wait[0] += draft.count ? playing.tail : 0;
        } else {
            draft.wait[0] += draft.count ? (int)play_left : 0;
            play_left = draft.count ? draft.wait[0] : play_left + draft.tail;
        }
        memcpy(playing.wait + rest, draft.wait, sizeof(int) * (size_t)draft.count);
        playing.tail = draft.count || rest == 0 ? draft.tail : playing.tail + draft.tail;
        playing.count = rest + draft.count;
        play_pos = 0;
        unlock_audio();
    }
    draft.count = draft.tail = 0;
    return total * 1000 / CPU_HZ;
}

/* ------------------------------------------------------------------ */
/* Window                                                              */

#if !NO_SDL
static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *pixels, *beam, *scanlines, *glow, *exact;

#if WEB
EM_JS(int, web_full_screen, (void), {
    return !!document.fullscreenElement || matchMedia('(display-mode: fullscreen)').matches;
});
static bool full_screen(void) { return web_full_screen(); }
#elif SAVER
static bool saver_exact = true;
static bool full_screen(void) { return saver_exact; }
static void show_picture(void);
#else
static bool full_screen(void) { return SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN; }
#endif
#endif

/* Where the picture goes. By NTSC timing (14.318 MHz dots, 12.27 MHz for square
 * pixels) a line is 7/3 as high as a dot (half an Apple II pixel) is wide, which
 * makes the picture 5:4. In a window it is as large as fits. In full screen it is
 * made of whole screen pixels: every dot is sx wide and every line sy high. The
 * largest sx wins for which sy is off by at most 8%. Only if there is none, as on
 * 1440 x 900, may lines be up to 15% too low. */
static SDL_Rect picture_rect(int w, int h, bool whole)
{
    SDL_Rect r = {0, 0, 0, 0};
    for (int pass = 0; whole && pass < 2 && !r.w; pass++) {
        double lowest = pass ? 0.85 : 0.92;
        for (int sx = w / DOTS; sx > 0 && !r.w; sx--) {
            double ideal = sx * 7 / 3.0, best = INFINITY;
            for (int sy = 1; sy * LINES <= h; sy++) {
                if (sy < ideal * lowest || sy > ideal * 1.08 || fabs(sy - ideal) >= best) continue;
                best = fabs(sy - ideal);
                r.w = sx * DOTS;
                r.h = sy * LINES;
            }
        }
    }
    if (!r.w) {                                 /* a window, or a tiny screen */
        double scale = fmin(w / 5.0, h / 4.0);
        r.w = (int)(5 * scale);
        r.h = (int)(4 * scale);
    }
    r.x = (w - r.w) / 2;
    r.y = (h - r.h) / 2;
    return r;
}

#if WEB
EM_JS(void, web_place, (int x, int y, int w, int h), {
    const s = Module.canvas.style, d = devicePixelRatio;
    s.left = x / d + 'px';
    s.top = y / d + 'px';
    s.width = w / d + 'px';
    s.height = h / d + 'px';
});

/* Make the canvas just as large as the picture in a page of w x h pixels: the
 * browser has to process every pixel of it. */
EMSCRIPTEN_KEEPALIVE void web_fit(int w, int h)
{
    SDL_Rect r = picture_rect(w, h, full_screen());
    web_place(r.x, r.y, SDL_max(r.w, 1), SDL_max(r.h, 1));
}
#endif

/* Color of hi-res dot pair x (0-279) on a color monitor: two neighbors make
 * white; a single one gets its color from its column and from bit 7 of its
 * byte, and also fills a one-pixel gap to the next. */
static uint32_t artifact_color(const uint8_t *row, int x)
{
    static const uint32_t colors[2][2] = {{0xFFBB36FF, 0xFF43C800},     /* violet, green */
                                          {0xFF07A8E0, 0xFFF9561D}};    /* blue, orange */
    #define LIT(i) ((i) >= 0 && (i) < GRID * 7 && (row[(i) / 7] >> (i) % 7 & 1))
    bool left = LIT(x - 1), right = LIT(x + 1);
    if (LIT(x)) return left || right ? 0xFFFFFFFF : colors[row[x / 7] >> 7][x & 1];
    return left && right ? colors[row[x / 7] >> 7][~x & 1] : 0;
    #undef LIT
}

/* A move changes only a few lines, so only those are drawn again: the picture as
 * dots, and which of its lines the textures made from it do not have yet. */
static uint32_t rgb[LINES][DOTS];
static bool redraw_all = true, pixels_old[LINES], exact_old[LINES], beam_old[LINES];

static void draw_dots(void)
{
    static uint8_t drawn[LINES][GRID];
    static bool drawn_title;
    static int drawn_view;
    const uint32_t green = 0xFF33FF33, white = 0xFFFFFFFF, off = 0xFF000000;
    if (show_title != drawn_title || (view ^ drawn_view) & COLOR) redraw_all = true;
    drawn_title = show_title;
    drawn_view = view;
    for (int y = 0; y < LINES; y++) {
        const uint8_t *row = show_title ? title[y] : screen[y];
        bool text = !show_title && y >= GRID * 4;
        if (!redraw_all && !memcmp(drawn[y], row, GRID)) continue;
        memcpy(drawn[y], row, GRID);
        pixels_old[y] = exact_old[y] = beam_old[y] = true;
        for (int x = 0; x < DOTS; x++) rgb[y][x] = off;
        for (int c = 0; c < GRID; c++)
            for (int b = 0; b < 7; b++) {
                uint32_t on = row[c] >> b & 1 ? (view & COLOR ? white : green) : 0;
                if ((view & COLOR) && !text) on = artifact_color(row, c * 7 + b);
                if (on) {
                    int x = c * 14 + b * 2 + (row[c] >> 7);
                    rgb[y][x] = on;
                    if (x + 1 < DOTS) rgb[y][x + 1] = on;
                }
            }
    }
    redraw_all = false;
}

#if !NO_SDL
/* Send the lines marked in `old` to a texture `w` wide, and clear the marks. */
static void upload_lines(SDL_Texture *t, const uint32_t *from, int w, bool *old, int lines)
{
    for (int y = 0; y < lines; y++) {
        if (!old[y]) continue;
        SDL_Rect part = {0, y, w, 0};
        while (y < lines && old[y]) old[y++] = false;
        part.h = y - part.y;
        SDL_UpdateTexture(t, &part, from + part.y * w, w * (int)sizeof *from);
    }
}

static SDL_Texture *new_texture(int w, int h, SDL_BlendMode blend, SDL_ScaleMode scale)
{
    SDL_Texture *t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    if (t) {
        SDL_SetTextureBlendMode(t, blend);
        SDL_SetTextureScaleMode(t, scale);
    }
    return t;
}
#endif

/* The CRT look: dots with soft edges, a round beam that leaves dark gaps
 * between the lines, and a glow around whatever is lit. */
enum { MAX_W = DOTS * 16, GLOW_W = DOTS / 4, GLOW_H = LINES / 2, GLOW_R = 3 };

/* For each column of the picture: the dot it shows, and how much of the dot
 * before, that dot and the dot after to mix. The weights add up to 256. */
static struct { int dot; uint32_t weight[3]; } column[MAX_W];

/* Each dot blends into its neighbors, from its center outwards. */
static void mix_columns(int w)
{
    for (int i = 0; i < w; i++) {
        double pos = (i + 0.5) * DOTS / w, sum = 0, part[3];
        column[i].dot = (int)pos;
        for (int k = 0; k < 3; k++) {
            double d = pos - column[i].dot - 0.5 - (k - 1);
            sum += part[k] = exp(-d * d / (2 * 0.45 * 0.45));
        }
        for (int k = 0; k < 3; k++) column[i].weight[k] = (uint32_t)(256 * part[k] / sum + 1e-9);
    }
}

/* One line of the CRT look without the glow, from column `from` up to `to`. */
static inline void draw_beam(int y, uint32_t *out, int from, int to)
{
    for (int i = from; i < to; i++) {
        int x = column[i].dot;
        uint32_t a = x ? rgb[y][x - 1] : 0, b = rgb[y][x], c = x + 1 < DOTS ? rgb[y][x + 1] : 0;
        if (a == b && b == c) { out[i] = b | 0xFF000000; continue; }
        /* Red and blue together, then green. */
        const uint32_t *w = column[i].weight;
        uint32_t rb = (a & 0xFF00FF) * w[0] + (b & 0xFF00FF) * w[1] + (c & 0xFF00FF) * w[2];
        uint32_t g = (a & 0x00FF00) * w[0] + (b & 0x00FF00) * w[1] + (c & 0x00FF00) * w[2];
        out[i] = 0xFF000000 | (rb >> 8 & 0xFF00FF) | (g >> 8 & 0x00FF00);
    }
}

/* Brightness of row y of the picture, h rows high. */
static double beam_light(int y, int h)
{
    if (h % LINES == 0 && h / LINES < 3) return y % (h / LINES) ? 0.45 : 1;
    int parts = h % LINES ? 16 : 1;             /* average uneven rows, or they form bands */
    double sum = 0;
    for (int i = 0; i < parts; i++) {
        double line = (y + (i + 0.5) / parts) * LINES / h, d = line - floor(line) - 0.5;
        sum += 0.15 + 0.85 * exp(-d * d / (2 * 0.22 * 0.22));
    }
    double contrast = fmin(1, fmax(0, (double)h / LINES - 1));  /* too small for gaps */
    return h % LINES ? 0.6 + (sum / parts - 0.6) * contrast : sum;
}

/* The light that one line adds to the glow. */
static void add_light(int y, int light[GLOW_W][3])
{
    memset(light, 0, sizeof *light * GLOW_W);
    for (int x = 0; x < DOTS; x++)
        for (int ch = 0; ch < 3; ch++) light[x / 4][ch] += rgb[y][x] >> (16 - 8 * ch) & 255;
}

/* The glow, from the lines marked in `beam_old`. */
static uint32_t halo[GLOW_H][GLOW_W];
static bool halo_old[GLOW_H];               /* rows its texture does not have yet */

static void draw_glow(void)
{
    static int light[LINES][GLOW_W][3];         /* of each line */
    static int side[GLOW_H][GLOW_W][3];         /* of two lines, blurred sideways */

    for (int y = 0; y < GLOW_H; y++) {
        if (!beam_old[2 * y] && !beam_old[2 * y + 1]) continue;
        for (int i = 2 * y; i < 2 * y + 2; i++)
            if (beam_old[i]) add_light(i, light[i]);
        for (int x = 0; x < GLOW_W; x++)
            for (int ch = 0; ch < 3; ch++) {
                int sum = 0;
                for (int u = SDL_max(x - GLOW_R, 0); u <= SDL_min(x + GLOW_R, GLOW_W - 1); u++)
                    sum += (light[2 * y][u][ch] + light[2 * y + 1][u][ch]) * (GLOW_R + 1 - abs(u - x));
                side[y][x][ch] = sum / 16;
            }
        for (int v = SDL_max(y - GLOW_R, 0); v <= SDL_min(y + GLOW_R, GLOW_H - 1); v++) halo_old[v] = true;
    }
    for (int y = 0; y < GLOW_H; y++) {
        if (!halo_old[y]) continue;
        int sum[GLOW_W][3] = {{0}};
        for (int v = SDL_max(y - GLOW_R, 0); v <= SDL_min(y + GLOW_R, GLOW_H - 1); v++)
            for (int x = 0; x < GLOW_W; x++)
                for (int ch = 0; ch < 3; ch++) sum[x][ch] += side[v][x][ch] * (GLOW_R + 1 - abs(v - y));
        for (int x = 0; x < GLOW_W; x++) {
            halo[y][x] = 0xFF;
            for (int ch = 0; ch < 3; ch++)
                halo[y][x] = halo[y][x] << 8 | (uint32_t)(sum[x][ch] / 16 / 8 * 2 / 5);
        }
    }
}

#if !NO_SDL
static uint32_t *beam_dots;             /* what the beam texture holds */

static bool crt_setup(int w, int h)
{
    static int old_w, old_h;
    if (w == old_w && h == old_h) return beam && scanlines && glow && beam_dots;
    old_w = w;
    old_h = h;
    if (beam) SDL_DestroyTexture(beam);
    if (scanlines) SDL_DestroyTexture(scanlines);
    if (!glow) glow = new_texture(GLOW_W, GLOW_H, SDL_BLENDMODE_ADD, SDL_ScaleModeLinear);
    beam = new_texture(w, LINES, SDL_BLENDMODE_NONE, SDL_ScaleModeNearest);
    scanlines = new_texture(1, h, SDL_BLENDMODE_MOD, SDL_ScaleModeNearest);
    free(beam_dots);
    beam_dots = malloc(sizeof *beam_dots * (size_t)(w * LINES));
    memset(beam_old, true, sizeof beam_old);
    if (!beam || !scanlines || !glow || !beam_dots) return false;

    mix_columns(w);
    uint32_t *line = malloc(sizeof *line * (size_t)h);
    if (!line) return false;
    for (int y = 0; y < h; y++) line[y] = 0xFF000000 | (uint32_t)(255 * beam_light(y, h)) * 0x010101u;
    SDL_UpdateTexture(scanlines, NULL, line, sizeof *line);
    free(line);
    return true;
}

static void draw_crt(const SDL_Rect *r)
{
    for (int y = 0; y < LINES; y++)
        if (beam_old[y]) draw_beam(y, beam_dots + y * r->w, 0, r->w);
    draw_glow();
    upload_lines(beam, beam_dots, r->w, beam_old, LINES);
    upload_lines(glow, halo[0], GLOW_W, halo_old, GLOW_H);

    SDL_RenderCopy(renderer, beam, NULL, r);
    SDL_RenderCopy(renderer, scanlines, NULL, r);
    SDL_RenderCopy(renderer, glow, NULL, r);
}

/* Dots of uneven size would look ragged. So draw them in whole pixels, at least
 * as large as needed, and shrink that smoothly. */
static bool draw_smooth(const SDL_Rect *r)
{
    static int old_w, old_h;
    int w = (r->w + DOTS - 1) / DOTS * DOTS, h = (r->h + LINES - 1) / LINES * LINES;
    if (!exact || w != old_w || h != old_h) {
        if (exact) SDL_DestroyTexture(exact);
        exact = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w, h);
        if (!exact) return false;
        SDL_SetTextureScaleMode(exact, SDL_ScaleModeLinear);
        memset(exact_old, true, sizeof exact_old);
        old_w = w;
        old_h = h;
    }
    if (SDL_SetRenderTarget(renderer, exact) < 0) return false;
    for (int y = 0; y < LINES; y++) {
        if (!exact_old[y]) continue;
        SDL_Rect from = {0, y, DOTS, 0};
        while (y < LINES && exact_old[y]) exact_old[y++] = false;
        from.h = y - from.y;
        SDL_Rect to = {0, from.y * (h / LINES), w, from.h * (h / LINES)};
        SDL_RenderCopy(renderer, pixels, &from, &to);
    }
    SDL_SetRenderTarget(renderer, NULL);
    SDL_RenderCopy(renderer, exact, NULL, r);
    return true;
}

static void present(void)
{
    dirty = false;
    if (!renderer) return;
    int w, h;
    SDL_GetRendererOutputSize(renderer, &w, &h);
    SDL_Rect r = picture_rect(w, h, full_screen());
    draw_dots();
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    if ((view & CRT) && r.w >= DOTS && r.w <= MAX_W && r.h >= LINES && crt_setup(r.w, r.h)) {
        draw_crt(&r);
    } else {
        upload_lines(pixels, rgb[0], DOTS, pixels_old, LINES);
        bool whole = r.w % DOTS == 0 && r.h % LINES == 0;
        if (whole || !draw_smooth(&r)) SDL_RenderCopy(renderer, pixels, NULL, &r);
    }
    SDL_RenderPresent(renderer);
#if SAVER
    show_picture();
#endif
}

static double now_ms(void)
{
    return (double)SDL_GetPerformanceCounter() * 1000 / (double)SDL_GetPerformanceFrequency();
}

static void toggle_full_screen(void)
{
    bool full = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP;
    SDL_SetWindowFullscreen(window, full ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
}
#endif

#if WEB
/* Sleep until a key, a resize or the deadline; ms < 0 means no deadline. SDL
 * would wake up every few ms instead, which costs time and is less exact. */
EM_ASYNC_JS(void, web_sleep, (double ms), {
    if (!Module.wake) {
        Module.wake = () => {};
        for (const type of ['keydown', 'resize', 'focus'])
            addEventListener(type, () => Module.wake());
    }
    await new Promise(done => {
        const timer = ms < 0 ? 0 : setTimeout(done, ms);
        Module.wake = () => { clearTimeout(timer); done(); };
    });
});

static int next_event(SDL_Event *e, double ms)
{
    if (SDL_PollEvent(e)) return 1;
    if (ms > 0) web_sleep(isinf(ms) ? -1 : ms);
    return SDL_PollEvent(e);
}
#elif SAVER
static int next_event(SDL_Event *e, double ms);
#elif !NO_SDL
static int next_event(SDL_Event *e, double ms)
{
    return isinf(ms) ? SDL_WaitEvent(e) : ms >= 1 ? SDL_WaitEventTimeout(e, (int)ms) : SDL_PollEvent(e);
}
#endif

typedef struct { SDL_Keycode sym; SDL_Scancode code; bool ctrl; } Key;
#if NO_SDL
static bool front_key(double ms, Key *k);
static bool in_background(void);
static void settings_path(char *path, size_t size);
#endif

static void update_high_score(void);
static void save_settings(void);
static void print_keys(void);

static bool quit_round;                 /* leave the game for the menu */
static bool skip_level;                 /* go to the next level of the demo */

/* A web page cannot close itself, so there it returns to the menu. */
static void quit_game(void)
{
    update_high_score();
    if (!WEB) exit(0);
    quit_round = true;
}

static double last_hotkey;          /* when get_key() last handled a key itself */

/* Wait for a new key press until `deadline`. False if there was none.
 * Auto-repeat is ignored. Keys that work everywhere are handled here. */
static bool get_key(double deadline, Key *k)
{
    if (NO_WAIT) return false;
    for (;;) {
        if (dirty) present();
        double left = deadline - now_ms();
#if NO_SDL
        if (!front_key(left, k)) {
            if (deadline <= now_ms()) return false;
            continue;
        }
#else
        SDL_Event e;
        if (!next_event(&e, left)) {
            left = deadline - now_ms();
            if (left <= 0) return false;
            if (left < 1 && !WEB) SDL_Delay(1);
            continue;
        }
        if (e.type == SDL_QUIT) quit_game();
        if (e.type == SDL_WINDOWEVENT) dirty = true;
        if (e.type == SDL_RENDER_DEVICE_RESET || e.type == SDL_RENDER_TARGETS_RESET) redraw_all = dirty = true;
        if (e.type != SDL_KEYDOWN || e.key.repeat) continue;
        k->sym = e.key.keysym.sym;
        k->code = e.key.keysym.scancode;
        k->ctrl = e.key.keysym.mod & KMOD_CTRL;
        if (k->code >= SDL_SCANCODE_LCTRL && k->code <= SDL_SCANCODE_RGUI) continue;
#endif
        if (k->ctrl && k->sym == SDLK_q) { quit_game(); return true; }
        last_hotkey = now_ms();
        if (k->sym == SDLK_v && !k->ctrl) {
            static const int next[4] = {CRT, COLOR | CRT, COLOR, 0};
            view = next[view];
            dirty = true;
            save_settings();
            continue;
        }
        /* Demo and game have a mute each. The menu makes no sound to mute. */
        if (k->sym == (k->ctrl ? SDLK_s : SDLK_m) && asking != ASK_PLUMS) {
            bool *mute = in_demo() ? &demo_muted : &muted;
            *mute = !*mute;
            print_keys();
            save_settings();
            continue;
        }
        if (k->sym == SDLK_F11 && WEB) continue;       /* up to the browser */
        if (k->sym == SDLK_F11) {
            toggle_full_screen();
            continue;
        }
        return true;
    }
}

/* Wait, dropping any keys. */
static void pause_ms(double ms)
{
    Key k;
    double end = now_ms() + ms;
    while (get_key(end, &k)) {}
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */

static int scrn(int x, int y)
{
    return x >= 0 && x < GRID && y >= 0 && y < GRID ? grid[y][x] : WALL;
}

static void draw_cell(int shape, int color, int x, int y)
{
    for (int i = 0; i < 4; i++)
        screen[y * 4 + i][x] = shapes[shape * 4 + i]
                             & color_patterns[color * 8 + (i & 1) * 4 + (x & 3)];
    dirty = true;
}

static void draw_hline(int shape, int color, int x1, int x2, int y)
{
    for (int x = x1; x <= x2; x++) draw_cell(shape, color, x, y);
}

static void draw_vline(int shape, int color, int y1, int y2, int x)
{
    for (int y = y1; y <= y2; y++) draw_cell(shape, color, x, y);
}

/* The lump in the snake after it swallowed an apple. */
static void overlay_apple(int x, int y)
{
    for (int i = 0; i < 4; i++)
        screen[y * 4 + i][x] |= shapes[SHAPE_APPLE * 4 + i]
                              & (color_patterns[3 * 8 + (x & 3)] ^ 0x7F);
}

static void print_at(int col, int row, const char *s, bool inverse)
{
    for (; *s && col < GRID; s++, col++)
        for (int i = 0; i < 8; i++)
            screen[row * 8 + i][col] = font[(*s - ' ') * 8 + i] ^ (inverse ? 0x7F : 0);
    dirty = true;
}

static void clear_row(int row)
{
    memset(screen[row * 8], 0, 8 * GRID);
    dirty = true;
}

/* The bottom line of the demo and of a paused game. */
static void print_keys(void)
{
    char s[GRID + 1];
    if (SAVER || (!demo_mode && !paused)) return;
    snprintf(s, sizeof s, "%s  M:SOUND %s  V:SCREEN%s", demo_mode ? "DEMO  " : "PAUSED",
             (demo_mode ? demo_muted : muted) ? "ON " : "OFF",
             demo_mode ? "  N:LEVEL" : WEB ? "  Q:MENU" : "  Q:QUIT");
    print_at(1, 23, s, false);
}

static void print_status(void)
{
    char s[48];
    for (int row = 20; row < 24; row++) clear_row(row);
    snprintf(s, sizeof s, "SCORE:  %u", score);
    print_at(0, 20, s, false);
    snprintf(s, sizeof s, "HI SCORE:  %u", high_score);
    print_at(20, 20, s, false);
    snprintf(s, sizeof s, "APPLES LEFT:  %d", apples_left);
    print_at(0, 21, s, false);
    snprintf(s, sizeof s, "VALUE:  %d", apple_value);
    print_at(20, 21, s, false);
    snprintf(s, sizeof s, "SNAKES LEFT:  %d", snakes_left);
    print_at(0, 22, s, false);
    snprintf(s, sizeof s, "LEVEL:  %d", level_shown);
    print_at(20, 22, s, false);
    print_keys();
}

/* ------------------------------------------------------------------ */
/* Saved file: the high score, the view (COLOR + CRT), mutes    */

/* Mutes: 1 for the demo, 2 for the game. */
static int get_mutes(void) { return demo_muted + 2 * muted; }
static void set_mutes(int m) { demo_muted = m & 1; muted = m >> 1 & 1; }

#if WEB
EM_JS(void, web_save, (unsigned score, int view, int mutes), {
    try { localStorage.setItem('snakebyte', score + ' ' + view + ' ' + mutes); } catch (e) {}
});
EM_JS(int, web_load, (int field), {
    try { return parseInt((localStorage.getItem('snakebyte') || '0 0').split(' ')[field]) || 0; }
    catch (e) { return 0; }
});

static void load_settings(void)
{
    high_score = (unsigned)web_load(0);
    view = web_load(1) & (COLOR | CRT);
    set_mutes(web_load(2));
}

static void save_settings(void) { web_save(high_score, view, get_mutes()); }

static void web_key(int sym)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_KEYDOWN;
    e.key.keysym.sym = sym;
    SDL_PushEvent(&e);
    EM_ASM({ if (Module.wake) Module.wake(); });
}

/* A finger at x (0-1): turns left or right; in the menu, picks 0-4 plums from
 * left to right; after a crash, continues. A second finger changes the screen. */
EMSCRIPTEN_KEEPALIVE void web_tap(double x, int second)
{
    if (second) web_key(SDLK_v);
    else if (asking == ASK_PLUMS) web_key(SDLK_0 + (int)fmin(x * 5, 4));
    else if (asking == ASK_CRASH) web_key(SDLK_SPACE);
    else web_key(x < 0.5 ? SDLK_LEFT : SDLK_RIGHT);
}

/* Full screen came or went. */
EMSCRIPTEN_KEEPALIVE void web_redraw(void)
{
    dirty = true;
    EM_ASM({ if (Module.wake) Module.wake(); });
}

/* The tab was hidden: browsers slow the game down then, so pause it. */
EMSCRIPTEN_KEEPALIVE void web_hidden(void)
{
    if (!demo_mode) web_key(SDLK_PAUSE);
}
#else
static char high_score_path[1024];

static void load_settings(void)
{
#if NO_SDL
    settings_path(high_score_path, sizeof high_score_path);
#else
    char *dir = SDL_GetPrefPath(NULL, "snakebyte");
    if (!dir) return;
    snprintf(high_score_path, sizeof high_score_path, "%shighscore", dir);
    SDL_free(dir);
#endif
    FILE *f = fopen(high_score_path, "r");
    if (!f) return;
    int v = 0, m = 0;
    if (fscanf(f, "%u %d %d", &high_score, &v, &m) < 1) high_score = 0;
    view = v & (COLOR | CRT);
    set_mutes(m);
    fclose(f);
}

static void save_settings(void)
{
#if SAVER                                       /* its plugin keeps the settings */
    printf("view=%d\n", view);
    return;
#endif
    FILE *f = high_score_path[0] ? fopen(high_score_path, "w") : NULL;
    if (!f) return;
    fprintf(f, "%u\n%d\n%d\n", high_score, view, get_mutes());
    fclose(f);
}
#endif

static void update_high_score(void)
{
    if (demo_mode || score <= high_score) return;     /* the demo plays too well to count */
    high_score = score;
    save_settings();
}

/* ------------------------------------------------------------------ */
/* Sounds                                                              */

/* All cycle counts below are those of the 6502 code. */

static double buzz(void)
{
    for (int i = 0; i < 32; i++)
        for (int x = 128; x > 0; x--) { add_wait(5 * x + (x == 128 && i ? 27 : 16)); flip(); }
    return play();
}

static double extra_snake_sound(void)
{
    for (int x = 256; x > 0; x--) { add_wait(5 * x + 16); flip(); }
    for (int x = 0; x < 256; x++) { add_wait(5 * (x ? x : 256) + 16); flip(); }
    return play();
}

static double crash_sound(void)
{
    for (int i = 0; i < 255; i++) {
        add_wait(5 * (crash_delays[i] ? crash_delays[i] : 256) + 18);
        flip();
    }
    return play();
}

/* The delay between moves. While it counts, it also buzzes after a turn or
 * while growing (turn_click) and plays the gulp of a swallowed apple, whose
 * clicks get longer and longer. So the gulp stops during the rest of a move. */
static void delay_loop(void)
{
    static uint8_t gulp_count;
    for (int unit = 0; unit < speed; unit++) {
        add_wait(12);
        for (int i = 0; i < 20; i++) {
            if (gulp_pitch == 0) {
                add_wait(7);
            } else if (--gulp_count) {
                add_wait(19);
            } else {
                add_wait(26);
                flip();
                gulp_pitch += 2;
                gulp_count = (uint8_t)gulp_pitch;
                add_wait(20);
            }
            if (gulp_pitch >= 0x80) {
                gulp_pitch = 0;
                add_wait(5);
            }
            add_wait(demo_mode ? 31 : 42);
        }
        add_wait(37);
        if (turn_click) {
            add_wait(10);
            flip();
            add_wait(10);
            turn_click--;
        } else {
            add_wait(3);
        }
        add_wait(11);
    }
}

/* The game logic of one move. The tail costs extra, and comes with a tick. */
static void logic_time(void)
{
    add_wait(1560 + 1363 * num_plums + (demo_mode ? 515 : 0));
}

static void tick_sound(bool tail_moved)
{
    logic_time();
    if (tail_moved) add_wait(1202);
    flip();
}

/* The rest of the move: the time bars, perhaps the closing gate, the delay. */
static double move_sound(bool gate_closed)
{
    add_wait(29193 + (gate_closed ? 2072 : 0));
    delay_loop();
    return play();
}

/* ------------------------------------------------------------------ */
/* Levels, apples and plums                                            */

static int random_cell(void)
{
    if (random_table[++rnd] == 0xFF) rnd = 0;
    return random_table[rnd];
}

static void place_apple(void)
{
    int x, y;
    do {
        x = random_cell();
        y = random_cell();
    } while (grid[y][x] != EMPTY);
    grid[y][x] = APPLE;
    draw_cell(SHAPE_APPLE, 9, x, y);
    apples_shown++;
}

/* Any wall color blocks the snake; color 0 cuts a hole. */
static void wall(int color, int x1, int y1, int x2, int y2)
{
    for (int y = y1; y <= y2; y++)
        for (int x = x1; x <= x2; x++) {
            grid[y][x] = color ? WALL : EMPTY;
            draw_cell(SHAPE_SOLID, color, x, y);
        }
}

static void draw_level(void)
{
    static const int corner[4][2] = {{1, 1}, {38, 1}, {1, 38}, {38, 38}};
    memset(screen, 0, sizeof screen);
    memset(grid, EMPTY, sizeof grid);
    gulp_pitch = 0;
    for (int i = 0; i < num_plums; i++) grid[corner[i][1]][corner[i][0]] = WALL;
    wall(GATE, 0, 0, LAST, 0);
    wall(GATE, 0, LAST, LAST, LAST);
    wall(GATE, 0, 0, 0, LAST);
    wall(GATE, LAST, 0, LAST, LAST);
    draw_hline(SHAPE_SOLID, 3, GATE_L, GATE_R, LAST);

    const uint8_t *p;
restart:
    p = levels;
    for (int i = 1; i < level_index; i++)
        while (*p++ != '*') {}
    for (;;) {
        switch (*p++) {
        case 'E': level_index = 1; goto restart;
        case 'H': wall(p[0], p[1], p[3], p[2], p[3]); p += 4; break;
        case 'V': wall(p[0], p[3], p[1], p[3], p[2]); p += 4; break;
        case 'P': wall(p[0], p[1], p[2], p[1], p[2]); p += 3; break;
        case 'T': level_time = *p++; break;
        case 'A':                               /* BCD, low byte first */
            apples_quota = (p[1] >> 4) * 1000 + (p[1] & 15) * 100 + (p[0] >> 4) * 10 + (p[0] & 15);
            p += 2;
            break;
        case '*': return;
        }
    }
}

static void move_plum(Plum *p)
{
    int nx = p->x + p->dx, ny = p->y + p->dy;
    if (scrn(nx, ny) != EMPTY) {
        bool side = scrn(nx, p->y) != EMPTY, ahead = scrn(p->x, ny) != EMPTY;
        if (!side && !ahead) side = ahead = true;       /* hit a corner */
        if (side) { nx = p->x; p->dx = -p->dx; }
        if (ahead) { ny = p->y; p->dy = -p->dy; }
    }
    draw_cell(0, 0, p->x, p->y);
    grid[p->y][p->x] = EMPTY;
    if (ny == 0) return;                                /* left by the gate */
    p->x = nx;
    p->y = ny;
    draw_cell(SHAPE_PLUM, PLUM, nx, ny);
    grid[ny][nx] = PLUM;
}

/* ------------------------------------------------------------------ */
/* Demo player                                                         */

/* The original player heads straight for an apple and looks one cell ahead, so
 * it soon traps itself. This one always has a loop it could follow forever: a way
 * back to a cell of its own body, with detours that take until the snake has left
 * that cell. From there it can follow its own trail. It goes to an apple, straight
 * or with detours that give the snake time to clear the way, only if there is such
 * a loop afterwards. Otherwise it stays on its loop, which opens up other ways. */

enum { CELLS = GRID * GRID, NEVER = 30000, FORESIGHT = 48, PATIENCE = 3000, TRIES = 4, HORIZON = 300 };
typedef int16_t Map[CELLS];                 /* the first move on which a cell can be entered */

/* The cells to go to. The last ones, from `loop` on, repeat. `good` is the number of
 * moves before a plum or a new apple gets in the way, or NEVER. */
typedef struct { int16_t cells[5 * CELLS]; int length, loop, at, apple, good; } Plan;

static int16_t body[3 * CELLS];             /* the snake from tail to head, then a way it may go */
static int body_length;
static Map ground;                          /* 0, or NEVER for walls, apples and gates */
static int plum_cells[FORESIGHT + 1][4];    /* on each of the next moves */
static Plan plans[2], *plan = &plans[0], *trial = &plans[1];

static int wrap_dir(int d) { return ((d - 1) & 3) + 1; }
static int cell_step(int cell, int dir) { return cell + dir_dx[dir] + GRID * dir_dy[dir]; }

static int dir_to(int from, int to)
{
    for (int d = 1; d <= 4; d++) if (cell_step(from, d) == to) return d;
    return 0;
}

/* Returns the number of cells searched for an apple by the original, which takes time. */
static int apple_search(void)
{
    int cells = 0;
    for (int dir = -1; dir <= 1; dir += 2)
        for (int x = head_x; x > 0 && x < LAST; x += dir)
            for (int y = 1; y < LAST; y++, cells++)
                if (grid[y][x] == APPLE) return cells;
    return cells;
}

static void look_around(void)
{
    int head = head_y * GRID + head_x;
    for (int i = 0; i < CELLS; i++) {
        int c = grid[i / GRID][i % GRID];
        ground[i] = c == WALL || c == GATE || c == APPLE || i < GRID || i >= LAST * GRID ? NEVER : 0;
    }
    body_length = 0;
    for (int i = tail_y * GRID + tail_x; ; i = cell_step(i, grid[i / GRID][i % GRID])) {
        body[body_length++] = (int16_t)i;
        if (i == head) break;
    }
}

/* move_plum() without the picture. */
static void foresee_plum(Plum *p, const bool *shut)
{
    int at = p->y * GRID + p->x;
    if (shut[at + p->dy * GRID + p->dx]) {
        bool side = shut[at + p->dx], ahead = shut[at + p->dy * GRID];
        if (!side && !ahead) side = ahead = true;
        if (side) p->dx = -p->dx;
        if (ahead) p->dy = -p->dy;
        if (!side) p->x += p->dx;
        if (!ahead) p->y += p->dy;
    } else {
        p->x += p->dx;
        p->y += p->dy;
    }
}

/* Where the plums will be on the next moves, as far as the playfield stays as it is. */
static void foresee_plums(void)
{
    static bool shut[CELLS];
    for (int i = 0; i < CELLS; i++) {
        int c = grid[i / GRID][i % GRID];
        shut[i] = c != EMPTY && c != PLUM;
    }
    for (int i = 0; i < 4; i++) {
        Plum p = plums[i];
        if (i >= num_plums) p.y = 0;
        for (int t = 1; t <= FORESIGHT; t++) {
            plum_cells[t][i] = p.y ? p.y * GRID + p.x : -1;
            if (p.y) foresee_plum(&p, shut);
        }
    }
}

static bool plum_at(int cell, int move)
{
    for (int i = 0; i < 4 && move <= FORESIGHT; i++)
        if (plum_cells[move][i] == cell) return true;
    return false;
}

/* Shortest ways from a cell, straight on where that is no longer. Returns the
 * number of cells reached, which are in `queue`. */
static int find_ways(const Map open, int start, int dir, bool avoid_plums,
                     Map dist, Map from, Map queue)
{
    int count = 0;
    memset(dist, -1, sizeof(Map));
    dist[start] = 0;
    from[start] = (int16_t)start;
    queue[count++] = (int16_t)start;
    for (int i = 0; i < count; i++) {
        int cell = queue[i], move = dist[cell] + 1;
        int ahead = cell == start ? dir : dir_to(from[cell], cell);
        if (cell != start && ground[cell] == NEVER) continue;       /* an apple or the exit */
        for (int k = 0; k < 4; k++) {
            int to = cell_step(cell, wrap_dir(ahead + k));
            if (to < 0 || to >= CELLS || dist[to] >= 0 || open[to] > move) continue;
            if (avoid_plums && plum_at(to, move)) continue;
            dist[to] = (int16_t)move;
            from[to] = (int16_t)cell;
            queue[count++] = (int16_t)to;
        }
    }
    return count;
}

/* Write the way to `cell`, start included. Returns its number of moves. */
static int trace_way(const Map dist, const Map from, int cell, int16_t *way)
{
    int moves = dist[cell];
    for (int i = moves; i >= 0; i--, cell = from[cell]) way[i] = (int16_t)cell;
    return moves;
}

/* Add detours of two moves each until a way takes at least `wanted` moves, or no
 * more fit. Later arrival never closes a cell. Returns the new number of moves. */
static int stretch_way(const Map open, int16_t *way, int moves, int wanted)
{
    static Map next;
    static bool used[CELLS];
    if (moves >= wanted) return moves;
    memset(used, false, sizeof used);
    for (int i = 0; i <= moves; i++) {
        used[way[i]] = true;
        if (i < moves) next[way[i]] = way[i + 1];
    }
    int start = way[0], end = way[moves];
    for (bool more = true; more && moves < wanted; ) {
        more = false;
        for (int a = start, move = 0; a != end && moves < wanted; a = next[a], move++) {
            int b = next[a], d = dir_to(a, b);
            for (int side = 1; side <= 3; side += 2) {
                int a2 = cell_step(a, wrap_dir(d + side)), b2 = cell_step(b, wrap_dir(d + side));
                if (a2 < GRID || a2 >= CELLS || b2 < GRID || b2 >= CELLS || used[a2] || used[b2]
                    || ground[a2] || ground[b2] || open[a2] > move + 1 || open[b2] > move + 2) continue;
                next[a] = (int16_t)a2;
                next[a2] = (int16_t)b2;
                next[b2] = (int16_t)b;
                used[a2] = used[b2] = more = true;
                moves += 2;
                break;
            }
        }
    }
    for (int i = 0, a = start; i <= moves; i++, a = next[a]) way[i] = (int16_t)a;
    return moves;
}

/* Play a plan through, with the plums, and set its `good`. */
static void check_plan(Plan *p)
{
    static bool shut[CELLS];
    static int16_t snake[CELLS + HORIZON];
    Plum moving[4];
    int tail = 0, end = body_length, grow = grow_count, at = p->at;
    memcpy(moving, plums, sizeof moving);
    memcpy(snake, body, (size_t)body_length * sizeof *body);
    for (int i = 0; i < CELLS; i++) {
        int c = grid[i / GRID][i % GRID];
        shut[i] = c != EMPTY && c != PLUM;
    }
    p->good = NEVER;
    for (int move = 0; move < HORIZON; move++) {
        int cell = p->cells[at];
        for (int i = 0; i < num_plums; i++) {
            Plum *m = &moving[i];
            if (!m->y) continue;
            if (move) {                     /* they have made the first one */
                shut[m->y * GRID + m->x] = false;
                foresee_plum(m, shut);
            }
            if (m->y) shut[m->y * GRID + m->x] = true;
        }
        if (shut[cell] && at != p->apple) { p->good = move; return; }
        shut[cell] = true;
        snake[end++] = (int16_t)cell;
        if (at == p->apple) grow += 10;
        else if (grow) grow--;
        else shut[snake[tail++]] = false;
        if (++at == p->length) at = p->loop;
    }
}

/* Make a trial plan that starts with this way and ends in a loop. False if no loop
 * is found. */
static bool make_plan(const int16_t *way, int moves, bool eats)
{
    static Map open, dist, from, queue;
    static int16_t back[CELLS + 1];
    /* The snake at the end of the way */
    memcpy(body + body_length, way + 1, (size_t)moves * sizeof *way);
    int tail_moves = moves - eats, left = tail_moves > grow_count ? tail_moves - grow_count : 0;
    int grow = grow_count - (tail_moves - left) + 10 * eats;
    const int16_t *snake = body + left;
    int length = body_length + moves - left, head = snake[length - 1];

    memcpy(open, ground, sizeof open);
    for (int i = 0; i < length; i++) open[snake[i]] = NEVER;
    find_ways(open, head, length > 1 ? dir_to(snake[length - 2], head) : UP, false, dist, from, queue);
    for (int i = 0, tries = 0; i < length - 1 && tries < 12; i++) {
        int gate = -1;                      /* next to a cell of the snake */
        for (int d = 1; d <= 4; d++) {
            int c = cell_step(snake[i], d);
            if (c >= 0 && c < CELLS && dist[c] >= 0 && (gate < 0 || dist[c] > dist[gate])) gate = c;
        }
        if (gate < 0) continue;
        int wanted = grow + i + 1, n = trace_way(dist, from, gate, back);
        n = stretch_way(open, back, n, wanted);
        if (n < wanted) {
            i += tries++;
            continue;
        }
        Plan *p = trial;
        p->length = p->at = 0;
        p->apple = eats ? moves - 1 : -1;
        for (int k = 1; k <= moves; k++) p->cells[p->length++] = way[k];
        for (int k = 1; k <= n; k++) p->cells[p->length++] = back[k];
        p->loop = p->length;
        for (int k = i; k < length; k++) p->cells[p->length++] = snake[k];
        for (int k = 1; k <= n; k++) p->cells[p->length++] = back[k];
        check_plan(p);
        return true;
    }
    return false;
}

static void take_trial(void)
{
    Plan *p = plan;
    plan = trial;
    trial = p;
}

static int demo_steer(void)
{
    static const int detours[] = {0, 8, 20, 40, 70};
    static Map open, dist, from, queue;
    static int16_t way[CELLS + 1];
    static int hungry, last_eaten, expected = -1;
    static unsigned seed;
    int head = head_y * GRID + head_x;
    look_around();
    foresee_plums();
    if (apples_eaten != last_eaten || head_y == LAST) hungry = 0;
    last_eaten = apples_eaten;
    hungry++;
    if (head != expected || head_y == LAST) plan->length = 0;       /* a new snake */

    for (int i = 0; i < CELLS; i++) open[i] = grid[i / GRID][i % GRID] == APPLE ? 0 : ground[i];
    if (grid[0][GATE_X] == EMPTY) open[GATE_X] = 0;
    for (int i = 0; i < body_length; i++)
        if (open[body[i]] != NEVER) open[body[i]] = (int16_t)(grow_count + i + 2);
    int count = find_ways(open, head, head_dir, true, dist, from, queue), to = 0;
    if (dist[GATE_X] > 0) {
        trace_way(dist, from, GATE_X, way);
        to = way[1];
        plan->length = 0;
    }

    /* The planned apple, or one that can be had sooner */
    int planned = NEVER;
    if (plan->length) check_plan(plan);
    else plan->good = -1;
    if (plan->good == NEVER && plan->apple >= plan->at) planned = plan->apple - plan->at + 1;
    bool found = false;
    for (int k = 0; !to && !found && k < (int)(sizeof detours / sizeof *detours); k++) {
        for (int i = 1, tries = 0; !found && i < count && tries < TRIES; i++) {
            int cell = queue[i];
            if (grid[cell / GRID][cell % GRID] != APPLE) continue;
            tries++;
            int moves = trace_way(dist, from, cell, way), wanted = moves + detours[k];
            moves = stretch_way(open, way, moves, wanted);
            if (moves < wanted || moves >= planned) continue;
            found = make_plan(way, moves, true) && trial->good == NEVER;
            if (!found && hungry > PATIENCE && !k) to = way[1];     /* rather risk it than go round forever */
        }
    }
    if (found) take_trial();

    /* An apple came up on the loop: eat it on the way if there is a loop after that */
    if (!to && plan->length && plan->good < NEVER && plan->apple < plan->at) {
        int moves = 0, at = plan->at, cell = head;
        way[0] = (int16_t)head;
        while (moves <= plan->good && moves < CELLS) {
            way[++moves] = (int16_t)(cell = plan->cells[at]);
            if (++at == plan->length) at = plan->loop;
        }
        if (grid[cell / GRID][cell % GRID] == APPLE && make_plan(way, moves, true)
            && trial->good > plan->good) take_trial();
    }
    /* No loop, or something is in its way: find another */
    for (int k = 0; !to && plan->good != NEVER && k < 4; k++) {
        way[0] = (int16_t)head;
        way[1] = (int16_t)cell_step(head, wrap_dir(head_dir + k));
        if (dist[way[1]] != 1 || ground[way[1]]) continue;
        if (make_plan(way, 1, false) && trial->good > plan->good) take_trial();
    }
    /* Nothing to eat for a while: go somewhere else, to open up other ways. Also if a
     * plum is still in the way. */
    bool restless = planned == NEVER && !found && hungry > 40 && hungry % 8 == 0;
    for (int k = 0; !to && (restless || plan->good < NEVER) && k < 8; k++) {
        seed = seed * 1103515245u + 12345;
        int cell = queue[(seed >> 16) % (unsigned)count];
        if (cell == head || ground[cell]) continue;
        int moves = trace_way(dist, from, cell, way);
        moves = stretch_way(open, way, moves, moves + (int)(seed >> 8 & 63));
        if (!make_plan(way, moves, false) || trial->good < plan->good) continue;
        if (trial->good == plan->good && !restless) continue;
        take_trial();
        restless = false;
    }
    if (to) plan->length = 0;
    if (!to && plan->length) {
        to = plan->cells[plan->at];
        if (dist[to] == 1) {
            if (plan->at == plan->apple) plan->apple = -1;
            if (++plan->at == plan->length) plan->at = plan->loop;
        } else {
            to = plan->length = 0;
        }
    }
    if (!to) {                              /* no way out: go where there is most room */
        static Map reach, unused, cells;
        int most = 0;
        for (int d = 1; d <= 4; d++) {
            int c = cell_step(head, d);
            if (c < 0 || c >= CELLS || dist[c] != 1) continue;
            int room = find_ways(open, c, d, false, reach, unused, cells);
            if (room > most) { most = room; to = c; }
        }
    }
    expected = to;
    return to ? dir_to(head, to) : head_dir;
}

/* ------------------------------------------------------------------ */
/* Steering                                                            */

enum { TURNS = 3 };
static int turns[TURNS], num_turns;     /* directions still to take */

/* The Apple II game queued up to 16 keys and used one per move, so repeated
 * or useless keys delayed the next real turn (and unknown keys stopped the
 * snake for a move). Here only presses that change the direction are queued. */
static void press_play_key(const Key *k)
{
    int from = num_turns ? turns[num_turns - 1] : head_dir;
    int to = 0;

    if (demo_mode) {
        if (k->sym == SDLK_n && !k->ctrl) skip_level = true;
        else quit_round = true;
        return;
    }
    if (k->ctrl) {
        if (k->sym == SDLK_r) quit_round = true;
        return;
    }
    switch (k->sym) {
    case SDLK_w: to = UP; break;
    case SDLK_a: to = LEFT; break;
    case SDLK_d: to = RIGHT; break;
    case SDLK_s: to = DOWN; break;
    case SDLK_UP: to = classic_arrows ? 0 : UP; break;
    case SDLK_DOWN: to = classic_arrows ? 0 : DOWN; break;
    case SDLK_LEFT: to = classic_arrows ? wrap_dir(from + 1) : LEFT; break;
    case SDLK_RIGHT: to = classic_arrows ? wrap_dir(from - 1) : RIGHT; break;
    case SDLK_PAUSE:                            /* only pauses, never resumes */
    case SDLK_ESCAPE: {
        Key any = {0};
        paused = true;
        print_keys();
        do get_key(INFINITY, &any); while (any.sym == SDLK_PAUSE);
        paused = false;
        if (any.sym == SDLK_q) quit_game();
        clear_row(23);
        return;
    }
    }
    if (to && ((to - from) & 1) && num_turns < TURNS) turns[num_turns++] = to;
}

/* ------------------------------------------------------------------ */
/* Moving the snake                                                    */

static double next_move;

/* Wait for the next move, taking key presses meanwhile. */
static void wait_move(double ms)
{
    Key k;
    next_move = fmax(next_move + ms, now_ms());
#if NO_SDL
    if (!demo_mode && in_background()) press_play_key(&(Key){.sym = SDLK_PAUSE});
#endif
    while (!quit_round && !skip_level && get_key(next_move, &k)) press_play_key(&k);
}

static bool move_tail(void)
{
    if (grow_count) {
        grow_count--;
        turn_click = 7;
        return false;
    }
    int dir = grid[tail_y][tail_x];             /* way the snake left this cell */
    grid[tail_y][tail_x] = EMPTY;
    draw_cell(0, 0, tail_x, tail_y);
    tail_x += dir_dx[dir];
    tail_y += dir_dy[dir];
    draw_cell(0x0C + grid[tail_y][tail_x], 12, tail_x, tail_y);
    return true;
}

/* Draw the time bars on the side walls. Closes the gate behind the snake;
 * returns true when it does. */
static bool draw_timer(void)
{
    random_cell();
    if (timer_left >= 0x80) timer_left = 0xFF;  /* unlimited */
    int end = (timer_left >= 0x80 ? 0x70 : timer_left) / 4 + 1;
    for (int x = 0; x <= LAST; x += LAST) {
        draw_vline(SHAPE_SOLID, 2, 1, end, x);
        draw_vline(SHAPE_SOLID, GATE, end + 1, LAST, x);
    }
    if (grid[LAST][GATE_X] != EMPTY) return false;
    draw_hline(SHAPE_SOLID, GATE, GATE_L, GATE_R, LAST);
    grid[LAST][GATE_X] = GATE;
    return true;
}

/* Move until something happens; returns HIT_... or the color crashed into. */
static int run_snake(void)
{
    for (;;) {
        if (quit_round) return HIT_QUIT;
        if (skip_level) return HIT_SKIP;
        TRACE_MOVE();
        for (int i = 0; i < num_plums; i++)
            if (plums[i].y) move_plum(&plums[i]);

        int dir = head_dir;
        if (demo_mode) {
            dir = demo_steer();
        } else if (num_turns) {
            dir = turns[0];
            num_turns--;
            memmove(turns, turns + 1, sizeof turns - sizeof turns[0]);
        }
        int turn = (dir - head_dir) & 3;        /* 1 = left, 3 = right */
        int shape = head_dir + (turn == 1 ? 0x04 : turn == 3 ? 0x10 : 0x08);
        if (turn == 1 || turn == 3) {
            head_dir = dir;
            turn_click = 16;
        }

        draw_cell(shape, 12, head_x, head_y);
        if (belly_flag) overlay_apple(head_x, head_y);
        belly_flag = false;
        grid[head_y][head_x] = (uint8_t)head_dir;
        head_x += dir_dx[head_dir];
        head_y += dir_dy[head_dir];
        int hit = scrn(head_x, head_y);
        draw_cell(head_dir, 12, head_x, head_y);

        if (hit == APPLE) {
            grid[head_y][head_x] = HEAD;
            belly_flag = true;
            turn_click = 32;
            gulp_pitch = 1;
            logic_time();
            return HIT_APPLE;
        }
        if (hit != EMPTY) {
            pause_ms(crash_sound());
            return hit;
        }
        grid[head_y][head_x] = HEAD;
        if (head_x == GATE_X && head_y == 0) return HIT_EXIT;

        tick_sound(move_tail());
        if (--timer_left == 0) return HIT_TIMEOUT;
        wait_move(move_sound(draw_timer()));
    }
}

/* ------------------------------------------------------------------ */
/* Game flow                                                           */

static void init_snake(void)
{
    static const Plum start[4] = {{1, 1, 1, 1}, {38, 1, -1, 1}, {1, 38, 1, -1}, {38, 38, -1, -1}};
    memcpy(plums, start, sizeof plums);
    head_x = tail_x = GATE_X;
    head_y = tail_y = LAST;
    head_dir = UP;
    grow_count = 10;
    timer_left = 100;
    num_turns = 0;
    belly_flag = false;
}

static void start_level(void)
{
    Key k;
    apples_shown = apples_eaten = 0;
    draw_level();
    if (!skip_level) {
        show_title = dirty = true;              /* any key skips the picture */
        bool key = get_key(now_ms() + 1300, &k);
        show_title = false;
        if (key && demo_mode && k.sym == SDLK_n) press_play_key(&k);
    } else {
        skip_level = false;
    }
    apples_left = apples_quota;
    time_limit = level_time;
    apple_value = level_index * (10 + 5 * num_plums);
    place_apple();
    speed = 0x52;
    print_status();
    init_snake();
    next_move = now_ms();
}

/* Gate at the top, open once all apples are eaten. */
static void open_exit(void)
{
    draw_hline(SHAPE_SOLID, 6, GATE_L, GATE_R, 0);
    draw_cell(SHAPE_SOLID, 0, GATE_X, 0);
    grid[0][GATE_X] = EMPTY;
    time_limit = 0xFF;
}

static void award_bonus(void)
{
    char s[24];
    score += 2 * (unsigned)apple_value;
    print_status();
    draw_hline(SHAPE_APPLE, 9, 13, 26, 16);
    draw_hline(SHAPE_APPLE, 9, 13, 26, 21);
    draw_vline(SHAPE_APPLE, 9, 16, 21, 26);
    draw_vline(SHAPE_APPLE, 9, 16, 21, 13);
    for (int y = 17; y <= 20; y++) draw_hline(0, 0, 14, 25, y);
    snprintf(s, sizeof s, "BONUS: %d", 2 * apple_value);
    print_at(15, 9, s, false);
    pause_ms(buzz());
}

static void next_level(void)
{
    snakes_at_start = snakes_left;
    apples_quota = 10;
    start_level();
}

/* After a crash. Returns 'q' for the menu, 'n' to skip the level, or ' '. */
static int crash_prompt(void)
{
    Key k;
    if (demo_mode) return ' ';
    clear_row(23);
    print_at(0, 23, "CRASH", true);
    print_at(5, 23, " PRESS SPACE TO CONTINUE", false);
    for (;;) {
        get_key(INFINITY, &k);
        if (k.sym == SDLK_SPACE || k.sym == SDLK_q || k.sym == SDLK_n) return (int)k.sym;
    }
}

/* Wait for a key for 8 seconds, starting again after keys such as V. */
static bool get_menu_key(Key *k)
{
    double end = now_ms() + MENU_MS;
    while (!get_key(end, k)) {
        if (last_hotkey + MENU_MS <= end) return false;
        end = last_hotkey + MENU_MS;
    }
    return true;
}

/* Ask for the number of plums. D, or no answer for 8 seconds, starts the demo. */
static void title_menu(void)
{
    Key k;
    demo_mode = true;
    num_plums = demo_plums;
    if (!demo_shown || SAVER) { demo_shown = true; return; }
prompt:
    clear_row(23);
    print_at(1, 23, WEB ? "HOW MANY PLUMS (0-4)?  D:DEMO  V:SCREEN" : "PLUMS (0-4)?  D:DEMO  V:SCREEN  Q:QUIT", false);
    while (get_menu_key(&k)) {
        int n = -1;
        if (k.sym >= SDLK_0 && k.sym <= SDLK_4) n = k.sym - SDLK_0;
        else if (k.code == SDL_SCANCODE_0 || k.code == SDL_SCANCODE_KP_0) n = 0;
        else if (k.code >= SDL_SCANCODE_1 && k.code <= SDL_SCANCODE_4) n = k.code - SDL_SCANCODE_1 + 1;
        else if (k.code >= SDL_SCANCODE_KP_1 && k.code <= SDL_SCANCODE_KP_4) n = k.code - SDL_SCANCODE_KP_1 + 1;
        if (n >= 0) {
            num_plums = n;
            demo_mode = false;
            return;
        }
        if (k.sym == SDLK_q) quit_game();
        if (k.sym == SDLK_d && !k.ctrl) return;
        if (k.sym == SDLK_c) {
            if (k.ctrl) {
                cheat = !cheat;
                buzz();
            } else {
                classic_arrows = !classic_arrows;
            }
            clear_row(23);
            print_at(4, 23, k.ctrl ? (cheat ? "CHEAT MODE ON" : "CHEAT MODE OFF")
                     : classic_arrows ? "ARROWS: TURN LEFT / TURN RIGHT"
                                      : "ARROWS: UP, DOWN, LEFT, RIGHT", false);
            pause_ms(1200);
            goto prompt;
        }
    }
}

static void new_game(void)
{
    update_high_score();
    asking = ASK_PLUMS;
    title_menu();
    asking = ASK_NOTHING;
    quit_round = skip_level = false;
    score = 0;
    level_index = first_level;
    level_shown = 1;
    snakes_left = 2;
    next_level();
}

static void continue_level(void)
{
    timer_left = time_limit;
    print_status();
    /* Time to print the status and to search the screen for the next apple,
     * which the original always does, even when it is not the demo. */
    add_wait(16400 + (int)(108.55 * apple_search()));
    wait_move(play());
    if (speed >= 3) speed -= 2;                 /* faster after every apple */
}

static void advance_level(bool skipped)
{
    level_shown++;
    level_index++;
    if (!skipped) {
        if (snakes_left == snakes_at_start) award_bonus();
        snakes_left++;
        pause_ms(extra_snake_sound());
    }
    next_level();
}

static void play_forever(void)
{
    new_game();
    for (;;) {
        int hit = run_snake();
        switch (hit) {
        case HIT_EXIT:
            advance_level(false);
            break;
        case HIT_APPLE:
            apples_shown--;
            apples_left--;
            if (++apples_eaten <= 10) score += (unsigned)apple_value;
            grow_count += 10;
            if (apples_left == 0) open_exit();
            else if (apples_shown == 0) place_apple();
            continue_level();
            break;
        case HIT_TIMEOUT:                       /* 3 more apples to eat */
            if (apples_left) {
                apples_quota += 3;
                apples_left += 3;
                for (int i = 0; i < 3; i++) place_apple();
            }
            continue_level();
            break;
        case HIT_SKIP:
            advance_level(true);
            break;
        case HIT_QUIT:
            new_game();
            break;
        default: {
            asking = ASK_CRASH;
            int key = crash_prompt();
            asking = ASK_NOTHING;
            if (key == SDLK_n) {
                advance_level(true);
            } else if (key == SDLK_q || (!cheat && snakes_left == 0)) {
                new_game();
            } else {
                if (!cheat) snakes_left--;
                start_level();
            }
        }
        }
    }
}

static void unpack_title(void)
{
    for (int y = 0; y < LINES; y++)
        memcpy(title[y], title_image + (y & 7) * 0x400 + (y >> 3 & 7) * 0x80 + (y >> 6) * 40, GRID);
}

#if !defined SNAKEBYTE_NO_MAIN && !NO_SDL
static void fail(const char *what)
{
    fprintf(stderr, "snakebyte: %s: %s\n", what, SDL_GetError());
    exit(1);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    SDL_SetHint(SDL_HINT_APP_NAME, "Snake Byte");
#if WEB
    SDL_SetHint(SDL_HINT_EMSCRIPTEN_ASYNCIFY, "0");     /* web_sleep() does all waiting */
    web_fit(EM_ASM_INT({ return Math.round(innerWidth * devicePixelRatio); }),
            EM_ASM_INT({ return Math.round(innerHeight * devicePixelRatio); }));
#endif
    if (SDL_Init(SDL_INIT_VIDEO) < 0) fail("cannot start SDL");
    atexit(SDL_Quit);
    window = SDL_CreateWindow("Snake Byte", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                              DOTS * 2, LINES * 5, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI
                              | (WEB ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP));
    if (!window) fail("cannot open a window");
    /* No vsync: it would hold up the keyboard. */
    renderer = SDL_CreateRenderer(window, -1, 0);
    if (!renderer) fail("cannot create a renderer");
    pixels = new_texture(DOTS, LINES, SDL_BLENDMODE_NONE, SDL_ScaleModeNearest);
    if (!pixels) fail("cannot create a texture");

#if !WEB
    SDL_AudioSpec want = {.freq = RATE, .format = AUDIO_F32SYS, .channels = 1, .samples = 256,
                          .callback = audio_callback};
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) audio = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    if (audio) SDL_PauseAudioDevice(audio, 0);
    else fprintf(stderr, "snakebyte: no sound: %s\n", SDL_GetError());
#endif

    unpack_title();
    load_settings();
    rnd = (int)(time(NULL) % (time_t)(sizeof random_table - 1));
    play_forever();
}
#endif
