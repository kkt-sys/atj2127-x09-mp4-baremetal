/*
 * Bare-metal MIPS32 Textured 3D Raycasting FPS: DOOM X09
 * Target: Actions ATJ2127 (X09 / XLX-27530)
 * - Display: 240x320 RGB565 (8080 Parallel LCD @ 0xc00d0000)
 *            120x160 full-textured 3D framebuffer (2x horiz stretch -> 240x160 viewport)
 *            Distance-shaded walls, Z-buffered 3D demons/fireballs/items,
 *            3 first-person weapons with muzzle flash, animated Doomguy HUD face & minimap!
 * - Input:   CST816 Touch (GPIOA31 + GPIOB11 auto-probe) + Side Physical Trigger Keys
 * - Audio:   Zero-blocking 48kHz DAC synthesizer (Metal riff BGM + shotgun blast + screams)
 */

#include <stdint.h>
#include <stddef.h>

#define MEM4(addr) (*(volatile uint32_t *)(addr))
#define MEM1(addr) (*(volatile uint8_t *)(addr))

#define LCD_W       240
#define LCD_H       320

/* Vertical screen bands */
#define TOP_H       20
#define VIEW_Y      20
#define FB_W        120     /* Stretched 2x horizontally -> 240 px wide */
#define FB_H        160     /* Full vertical resolution: y = 20..179 */
#define STATUS_Y    180
#define STATUS_H    44      /* Classic DOOM status bar: y = 180..223 */
#define PAD_Y       224
#define PAD_H       96      /* Big touch gamepad: y = 224..319 */

/* Map dimensions (16 x 16 cells, each cell = 256 fixed-point units) */
#define MAP_W       16
#define MAP_H       16

/* ============================================================
 * Color Helpers
 * ============================================================ */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xf8u) << 8) | ((g & 0xfcu) << 3) | (b >> 3));
}

/* Fast RGB565 dimming: level 0=100%, 1=75%, 2=50%, 3=25% */
static inline uint16_t dim565(uint16_t c, uint8_t lvl) {
    if (lvl == 0) return c;
    uint16_t half = (c >> 1) & 0x7befu;
    if (lvl == 2) return half;
    uint16_t qtr = (c >> 2) & 0x39e7u;
    if (lvl == 3) return qtr;
    return (uint16_t)(half + qtr); /* 75% */
}

#define COL_BLACK       0x0000u
#define COL_WHITE       0xffffu
#define COL_RED         0xf8a4u
#define COL_DARK_RED    0x8800u
#define COL_BLOOD       0xc000u
#define COL_GREEN       0x2f68u
#define COL_CYAN        0x07ffu
#define COL_YELLOW      0xffe0u
#define COL_GOLD        0xfe40u
#define COL_ORANGE      0xfbe2u
#define COL_METAL       0x528au
#define COL_METAL_DK    0x2945u
#define COL_METAL_HI    0x8c51u

/* ============================================================
 * Watchdog, RNG & Raw Delay
 * ============================================================ */
static uint32_t rng_state = 0xD0066609u;

static inline void wd_clear(void) {
    MEM4(0xc012001c) |= 1u;
}

static inline uint32_t rng_next(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void delay_loops(uint32_t n) {
    while (n--) {
        __asm__ __volatile__("");
    }
}

static void delay_ms_raw(uint32_t ms) {
    while (ms--) {
        wd_clear();
        delay_loops(8000);
    }
}

/* ============================================================
 * Zero-Blocking 48 kHz DAC Audio Engine (Metal Riff + Gun SFX)
 * ============================================================ */
static uint8_t  sound_enabled = 1;
static uint8_t  audio_ready = 0;
static uint32_t g_audio_samples = 0;
static uint8_t  dac_ch = 0;
static int32_t  dac_cur_s = 0;

static uint8_t  bgm_active = 0;
static uint32_t bgm_phase = 0;
static uint32_t bgm_lead_phase = 0;
static uint32_t bgm_step_cnt = 0;
static uint8_t  bgm_step = 0;

/* Foreground SFX */
static uint8_t  sfx_type = 0; /* 1=tone, 2=sweep, 3=shotgun/blast, 4=pistol/chain, 5=demon_die */
static uint32_t sfx_phase = 0;
static uint32_t sfx_inc = 0;
static int32_t  sfx_delta = 0;
static uint32_t sfx_rem = 0;
static uint32_t sfx_total = 1;
static uint32_t sfx_lfsr = 0xBEEFu;

#define FREQ_TO_INC(hz) ((uint32_t)(hz) * 89478u)

/* Fast aggressive 32-step metal bass riff inspired by 90s hell-shooter energy (E Phrygian) */
static const uint16_t METAL_BASS[32] = {
    82, 82, 165, 82,  82, 147, 82, 82,
    131, 82, 82, 117, 82, 82, 123, 131,
    82, 82, 165, 82,  82, 147, 82, 82,
    131, 82, 82, 117, 98, 92, 87, 82
};
static const uint16_t METAL_LEAD[32] = {
    0, 0, 330, 0,  0, 294, 0, 0,
    262, 0, 0, 233, 0, 0, 247, 262,
    0, 0, 330, 0,  0, 294, 0, 0,
    262, 0, 330, 349, 330, 294, 247, 0
};

static void speaker_pa_set(uint8_t on) {
    MEM4(0xc0090004) &= ~0x2u;
    MEM4(0xc0090000) |= 0x2u;
    MEM4(0xc0090018) &= ~0x2u;
    MEM4(0xc0090014) |= 0x2u;
    if (on) {
        MEM4(0xc0090008) |= 0x2u;
        MEM4(0xc009001c) |= 0x2u;
    } else {
        MEM4(0xc0090008) &= ~0x2u;
        MEM4(0xc009001c) &= ~0x2u;
    }
}

static __attribute__((noinline)) int32_t audio_next_sample(void) {
    if (!sound_enabled) return 0;

    int32_t mix = 0;

    /* 1. Distorted Heavy Metal Riff BGM (~155 BPM => 4650 samples per 16th) */
    if (bgm_active) {
        if (++bgm_step_cnt >= 4650u) {
            bgm_step_cnt = 0;
            bgm_step = (uint8_t)((bgm_step + 1u) & 31u);
        }
        uint32_t binc = FREQ_TO_INC(METAL_BASS[bgm_step]);
        bgm_phase += binc;
        if (bgm_step_cnt < 3200u) {
            /* Crunchy palm-muted distorted guitar timbre (clipped saw + pulse) */
            int32_t raw = (int32_t)(bgm_phase >> 24) - 128;
            int32_t sq  = (bgm_phase & 0x60000000u) ? 75 : -75;
            int32_t g   = (raw + sq) * 14;
            if (g > 2200) g = 2200;
            if (g < -2200) g = -2200;
            int32_t env = (int32_t)(3200u - bgm_step_cnt);
            mix += (g * (env >> 6)) >> 6;
        }
        uint16_t lhz = METAL_LEAD[bgm_step];
        if (lhz && bgm_step_cnt < 2600u) {
            bgm_lead_phase += FREQ_TO_INC(lhz);
            int32_t lenv = (int32_t)(2600u - bgm_step_cnt) >> 1;
            mix += (bgm_lead_phase & 0x80000000u) ? lenv : -lenv;
        }
    }

    /* 2. High-Impact Gunshots, Explosions & Demon Screams */
    if (sfx_rem > 0) {
        sfx_rem--;
        if (sfx_type == 1) {
            sfx_phase += sfx_inc;
            int32_t env = (int32_t)((sfx_rem * 6500u) / sfx_total);
            mix += (sfx_phase & 0x80000000u) ? env : -env;
        } else if (sfx_type == 2) {
            sfx_phase += sfx_inc;
            int32_t ninc = (int32_t)sfx_inc + sfx_delta;
            if (ninc > 3000000) sfx_inc = (uint32_t)ninc;
            int32_t env = (int32_t)((sfx_rem * 6800u) / sfx_total);
            mix += (sfx_phase & 0x80000000u) ? env : -env;
        } else if (sfx_type == 3) {
            /* Heavy Shotgun Boom: crunchy noise + massive sub-bass kick */
            if ((sfx_rem & 3u) == 0) {
                uint32_t bit = ((sfx_lfsr >> 0) ^ (sfx_lfsr >> 2) ^ (sfx_lfsr >> 3) ^ (sfx_lfsr >> 5)) & 1u;
                sfx_lfsr = (sfx_lfsr >> 1) | (bit << 15);
            }
            sfx_phase += sfx_inc;
            if (sfx_inc > 4000000u) sfx_inc -= 1800u;
            int32_t env = (int32_t)((sfx_rem * 10500u) / sfx_total);
            int32_t nval = (sfx_lfsr & 1u) ? env : -env;
            int32_t punch = (sfx_phase & 0x80000000u) ? (env >> 1) : -(env >> 1);
            mix += nval + punch;
        } else if (sfx_type == 4) {
            /* Snappy Pistol / Chaingun Crack */
            if ((sfx_rem & 1u) == 0) {
                uint32_t bit = ((sfx_lfsr >> 0) ^ (sfx_lfsr >> 2) ^ (sfx_lfsr >> 3) ^ (sfx_lfsr >> 5)) & 1u;
                sfx_lfsr = (sfx_lfsr >> 1) | (bit << 15);
            }
            sfx_phase += sfx_inc;
            int32_t env = (int32_t)((sfx_rem * 8500u) / sfx_total);
            int32_t nval = (sfx_lfsr & 1u) ? env : -env;
            int32_t snap = (sfx_phase & 0x80000000u) ? (env >> 2) : -(env >> 2);
            mix += nval + snap;
        } else if (sfx_type == 5) {
            /* Demon Growl / Death Roar */
            if ((sfx_rem & 7u) == 0) {
                uint32_t bit = ((sfx_lfsr >> 0) ^ (sfx_lfsr >> 3) ^ (sfx_lfsr >> 5)) & 1u;
                sfx_lfsr = (sfx_lfsr >> 1) | (bit << 15);
            }
            sfx_phase += sfx_inc;
            if (sfx_inc > 3200000u) sfx_inc -= 900u;
            int32_t env = (int32_t)((sfx_rem * 8000u) / sfx_total);
            int32_t raw = ((sfx_phase & 0x80000000u) ? env : -env);
            if (sfx_lfsr & 1u) raw = (raw * 3) >> 2;
            mix += raw;
        }
    }

    if (mix > 16000) mix = 16000;
    if (mix < -16000) mix = -16000;
    return mix << 14;
}

static __attribute__((noinline)) void audio_pump_slow(void) {
    int guard = 64;
    while (!(MEM4(0xc0050004) & 0x10u) && guard--) {
        if (dac_ch == 0) {
            dac_cur_s = audio_next_sample();
            MEM4(0xc0050008) = (uint32_t)dac_cur_s;
            dac_ch = 1;
        } else {
            MEM4(0xc0050008) = (uint32_t)dac_cur_s;
            dac_ch = 0;
            g_audio_samples++;
        }
    }
}

static inline void audio_pump(void) {
    if (audio_ready && !(MEM4(0xc0050004) & 0x10u)) {
        audio_pump_slow();
    }
}

static void sfx_shotgun(void) {
    sfx_type = 3;
    sfx_inc = FREQ_TO_INC(170);
    sfx_total = 13500;
    sfx_rem = 13500;
}
static void sfx_pistol(void) {
    sfx_type = 4;
    sfx_inc = FREQ_TO_INC(260);
    sfx_total = 4600;
    sfx_rem = 4600;
}
static void sfx_chaingun(void) {
    sfx_type = 4;
    sfx_inc = FREQ_TO_INC(210);
    sfx_total = 2800;
    sfx_rem = 2800;
}
static void sfx_demon_hit(void) {
    sfx_type = 5;
    sfx_inc = FREQ_TO_INC(220);
    sfx_total = 5500;
    sfx_rem = 5500;
}
static void sfx_demon_die(void) {
    sfx_type = 5;
    sfx_inc = FREQ_TO_INC(165);
    sfx_total = 14000;
    sfx_rem = 14000;
}
static void sfx_player_hurt(void) {
    sfx_type = 2;
    sfx_inc = FREQ_TO_INC(195);
    sfx_delta = -2400;
    sfx_total = 7500;
    sfx_rem = 7500;
}
static void sfx_pickup(void) {
    sfx_type = 2;
    sfx_inc = FREQ_TO_INC(520);
    sfx_delta = 5800;
    sfx_total = 6200;
    sfx_rem = 6200;
}
static void sfx_door(void) {
    sfx_type = 2;
    sfx_inc = FREQ_TO_INC(95);
    sfx_delta = 900;
    sfx_total = 9500;
    sfx_rem = 9500;
}
static void sfx_tone(uint32_t hz, uint32_t ms) {
    sfx_type = 1;
    sfx_inc = FREQ_TO_INC(hz);
    sfx_total = ms * 48u;
    if (sfx_total < 48u) sfx_total = 48u;
    sfx_rem = sfx_total;
}

static void audio_wait_ms(uint32_t ms) {
    uint32_t target = g_audio_samples + ms * 48u;
    uint32_t fallback = ms * 9000u;
    while ((int32_t)(g_audio_samples - target) < 0 && fallback--) {
        wd_clear();
        audio_pump();
    }
}

static void audio_init(void) {
    MEM4(0xc0000008) |= 0x2000u;
    MEM4(0xc0000000) |= 0x0800u;

    MEM4(0xc000010c) = 0x0c00u;
    MEM4(0xc000010c) |= 0x0100u;
    delay_ms_raw(5);

    MEM4(0xc0050010) |= 0x00000800u;
    MEM4(0xc0050000) = 0x00000003u;
    MEM4(0xc0050004) = 0x1bc00001u;
    MEM4(0xc0050010) |= 0xc0000000u;
    MEM4(0xc0050010) |= 0x20000000u;
    MEM4(0xc0050010) &= 0xffc0ffffu;
    MEM4(0xc0050014) |= 0x00004000u;
    MEM4(0xc0050014) = (MEM4(0xc0050014) & ~0x3000u) | 0x3000u;
    delay_ms_raw(10);
    MEM4(0xc0050010) |= 0x00400000u;
    delay_ms_raw(10);
    MEM4(0xc0050014) |= 0x00008000u;
    delay_ms_raw(10);
    MEM4(0xc0050014) |= 0x00000200u;
    MEM4(0xc0050014) &= ~0x0000c000u;

    MEM4(0xc0050010) = (MEM4(0xc0050010) & 0xfcffffffu) | 0x01000000u;
    MEM4(0xc0050010) &= ~0x000007f8u;
    MEM4(0xc0050010) |= 0x04000000u;
    MEM4(0xc0050010) = (MEM4(0xc0050010) & 0xffc0ffffu) | (38u << 16);

    MEM4(0xc0050018) = (MEM4(0xc0050018) & ~0x3fu) | 0x3fu;
    MEM4(0xc0050000) = 0x00000003u;
    MEM4(0xc0050004) = (MEM4(0xc0050004) & 0xf00ffff0u) | 0x8bc00001u;

    speaker_pa_set(1);
    delay_ms_raw(15);

    audio_ready = 1;
    audio_pump();
}

/* ============================================================
 * LCD Driver & 120x160 3D Framebuffer (38,400 bytes in BSS)
 * ============================================================ */
static uint16_t fb[FB_H][FB_W];
static uint16_t zbuf[FB_W];

static void lcd_bus_acquire(void) {
    MEM4(0xc009002c) = (MEM4(0xc009002c) & 0xfc03ffffu) | 0x01140000u;
    MEM4(0xc0090030) = (MEM4(0xc0090030) & 0xc003ffffu) | 0x09240000u;
    MEM4(0xc0090034) = (MEM4(0xc0090034) & ~0x00000fffu) | 0x00000249u;

    MEM4(0xc0090000) |= 0x8000u;
    MEM4(0xc00d0008) = (MEM4(0xc00d0008) & 0x1fffffffu) | 0xa0000000u;
    MEM4(0xc0090008) &= ~0x8000u;
}

static void lcd_cmd(uint8_t c) {
    MEM4(0xc00d0008) &= ~1u;
    MEM4(0xc00d0010) = c;
    delay_loops(26);
}

static void lcd_data(uint8_t d) {
    MEM4(0xc00d0008) |= 1u;
    MEM4(0xc00d0010) = d;
}

static void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    lcd_cmd(0x2a);
    MEM4(0xc00d0008) |= 1u;
    MEM4(0xc00d0010) = x0 >> 8;
    MEM4(0xc00d0010) = x0 & 0xff;
    MEM4(0xc00d0010) = x1 >> 8;
    MEM4(0xc00d0010) = x1 & 0xff;

    lcd_cmd(0x2b);
    MEM4(0xc00d0008) |= 1u;
    MEM4(0xc00d0010) = y0 >> 8;
    MEM4(0xc00d0010) = y0 & 0xff;
    MEM4(0xc00d0010) = y1 >> 8;
    MEM4(0xc00d0010) = y1 & 0xff;

    lcd_cmd(0x2c);
    MEM4(0xc00d0008) |= 1u;
}

static void fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color) {
    if (w == 0 || h == 0) return;
    lcd_set_window(x, y, (uint16_t)(x + w - 1), (uint16_t)(y + h - 1));
    uint32_t total = (uint32_t)w * (uint32_t)h;
    uint8_t hi = (uint8_t)(color >> 8);
    uint8_t lo = (uint8_t)(color & 0xffu);
    for (uint32_t i = 0; i < total; i++) {
        if ((i & 0x3fu) == 0) {
            audio_pump();
            if ((i & 0xfffu) == 0) wd_clear();
        }
        MEM4(0xc00d0010) = hi;
        MEM4(0xc00d0010) = lo;
    }
}

static void draw_frame(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t c) {
    fill_rect(x, y, w, 1, c);
    fill_rect(x, (uint16_t)(y + h - 1), w, 1, c);
    fill_rect(x, y, 1, h, c);
    fill_rect((uint16_t)(x + w - 1), y, 1, h, c);
}

/* Push 120x160 framebuffer stretched 2x horizontally into 240x160 viewport */
static void flush_fb_3d(void) {
    lcd_set_window(0, VIEW_Y, LCD_W - 1, VIEW_Y + FB_H - 1);
    for (int y = 0; y < FB_H; y++) {
        const uint16_t *row = fb[y];
        for (int x = 0; x < FB_W; x++) {
            if ((x & 0x1fu) == 0) audio_pump();
            uint16_t c = row[x];
            uint8_t hi = (uint8_t)(c >> 8);
            uint8_t lo = (uint8_t)(c & 0xffu);
            MEM4(0xc00d0010) = hi;
            MEM4(0xc00d0010) = lo;
            MEM4(0xc00d0010) = hi;
            MEM4(0xc00d0010) = lo;
        }
        if ((y & 15) == 0) wd_clear();
    }
}

static void backlight_on(uint8_t level) {
    MEM4(0xc0000008) |= 0x00010000u;
    MEM4(0xc0000000) |= 0x00001000u;
    MEM4(0xc0000028) |= 1u;
    MEM4(0xc0000028) = (MEM4(0xc0000028) & ~0x1feu) | 0x1eu;
    MEM4(0xc0090028) |= 0x10u;
    delay_ms_raw(15);
    MEM4(0xc0090000) &= ~0x00010000u;
    MEM4(0xc0090030) = (MEM4(0xc0090030) & ~7u) | 4u;
    MEM4(0xc0090028) = (MEM4(0xc0090028) & ~0x0fu) | (level & 0x0fu);
}

static void lcd_init(void) {
    MEM4(0xc0000008) |= 0x100u;
    MEM4(0xc0000000) |= 0x80u;
    MEM4(0xc0000020) &= ~7u;
    MEM4(0xc00d0004) = 0;
    MEM4(0xc00d000c) = 0;
    MEM4(0xc0000008) |= 1u;

    MEM4(0xc0090000) |= 1u;
    MEM4(0xc0090008) |= 1u;
    delay_ms_raw(25);
    MEM4(0xc0090008) &= ~1u;
    delay_ms_raw(25);
    MEM4(0xc0090008) |= 1u;
    delay_ms_raw(45);

    lcd_bus_acquire();

    static const uint8_t seq[] = {
        0xdd, 0xfe, 0xdd, 0xfe, 0xdd, 0xef,
        0xdd, 0x36, 0x48,
        0xdd, 0x3a, 0x05,
        0xdd, 0xa4, 0x44, 0x44,
        0xdd, 0xa5, 0x42, 0x42,
        0xdd, 0xaa, 0x88, 0x88,
        0xdd, 0xe8, 0x13, 0x00,
        0xdd, 0xff, 0x61,
        0xdd, 0xac, 0x00,
        0xdd, 0xad, 0x33,
        0xdd, 0xaf, 0x77,
        0xdd, 0xae, 0x2b,
        0xdd, 0xec, 0x33, 0x12, 0x88,
        0xdd, 0xa6, 0x2a, 0x2a,
        0xdd, 0xa7, 0x2b, 0x2b,
        0xdd, 0xa8, 0x18, 0x18,
        0xdd, 0xa9, 0x2a, 0x2a,
        0xdd, 0xf0, 0x02, 0x00, 0x00, 0x01, 0x02, 0x07,
        0xdd, 0xf1, 0x01, 0x02, 0x00, 0x0d, 0x17, 0x14,
        0xdd, 0xf2, 0x08, 0x06, 0x24, 0x05, 0x06, 0x34,
        0xdd, 0xf3, 0x16, 0x0c, 0x58, 0x02, 0x00, 0x68,
        0xdd, 0xf4, 0x0f, 0x19, 0x18, 0x08, 0x09, 0x0f,
        0xdd, 0xf5, 0x00, 0x0f, 0x0f, 0x35, 0x37, 0x0f,
        0xdd, 0x11,
        0xde, 0x78,
        0xdd, 0x29,
        0xdd, 0x2c,
        0xdf
    };
    uint32_t i = 0;
    while (seq[i] != 0xdf) {
        if (seq[i] == 0xdd) { i++; lcd_cmd(seq[i++]); }
        else if (seq[i] == 0xde) { i++; delay_ms_raw(seq[i++]); }
        else { lcd_data(seq[i++]); }
    }
    backlight_on(12);
}

/* ============================================================
 * Proven CST816 Touch Driver (GPIOA31 + GPIOB11, Auto-Probe)
 * ============================================================ */
#define TP_P0_INEN   0xc0090004u
#define TP_P0_OUTEN  0xc0090000u
#define TP_P0_DAT    0xc0090008u
#define TP_P0_MASK   0x80000000u  /* GPIOA31 */

#define TP_P1_INEN   0xc0090018u
#define TP_P1_OUTEN  0xc0090014u
#define TP_P1_DAT    0xc009001cu
#define TP_P1_MASK   0x00000800u  /* GPIOB11 */

#define TP_RST_MASK  0x00400000u  /* GPIOA22 */

static uint8_t  tp_pin_swap = 0;
static uint8_t  tp_detected = 0;
static uint32_t idle_pwr_bit = 0;

static inline void i2c_delay(void) { delay_loops(28); }

static void pin_out_high(uint32_t inen, uint32_t outen, uint32_t dat, uint32_t mask) {
    MEM4(inen)  &= ~mask;
    MEM4(outen) |= mask;
    MEM4(dat)   |= mask;
}
static void pin_out_low(uint32_t inen, uint32_t outen, uint32_t dat, uint32_t mask) {
    MEM4(inen)  &= ~mask;
    MEM4(outen) |= mask;
    MEM4(dat)   &= ~mask;
}
static void pin_in_mode(uint32_t inen, uint32_t outen, uint32_t mask) {
    MEM4(outen) &= ~mask;
    MEM4(inen)  |= mask;
}
static uint8_t pin_read(uint32_t dat, uint32_t mask) {
    return (MEM4(dat) & mask) ? 1 : 0;
}

static void scl_high(void) {
    if (!tp_pin_swap) pin_out_high(TP_P0_INEN, TP_P0_OUTEN, TP_P0_DAT, TP_P0_MASK);
    else              pin_out_high(TP_P1_INEN, TP_P1_OUTEN, TP_P1_DAT, TP_P1_MASK);
}
static void scl_low(void) {
    if (!tp_pin_swap) pin_out_low(TP_P0_INEN, TP_P0_OUTEN, TP_P0_DAT, TP_P0_MASK);
    else              pin_out_low(TP_P1_INEN, TP_P1_OUTEN, TP_P1_DAT, TP_P1_MASK);
}
static void sda_high(void) {
    if (!tp_pin_swap) pin_out_high(TP_P1_INEN, TP_P1_OUTEN, TP_P1_DAT, TP_P1_MASK);
    else              pin_out_high(TP_P0_INEN, TP_P0_OUTEN, TP_P0_DAT, TP_P0_MASK);
}
static void sda_low(void) {
    if (!tp_pin_swap) pin_out_low(TP_P1_INEN, TP_P1_OUTEN, TP_P1_DAT, TP_P1_MASK);
    else              pin_out_low(TP_P0_INEN, TP_P0_OUTEN, TP_P0_DAT, TP_P0_MASK);
}
static void sda_in(void) {
    if (!tp_pin_swap) pin_in_mode(TP_P1_INEN, TP_P1_OUTEN, TP_P1_MASK);
    else              pin_in_mode(TP_P0_INEN, TP_P0_OUTEN, TP_P0_MASK);
}
static uint8_t sda_read(void) {
    if (!tp_pin_swap) return pin_read(TP_P1_DAT, TP_P1_MASK);
    else              return pin_read(TP_P0_DAT, TP_P0_MASK);
}

static void i2c_start(void) {
    sda_high(); scl_high(); i2c_delay();
    sda_low();  i2c_delay();
    scl_low();  i2c_delay();
}
static void i2c_stop(void) {
    sda_low();  i2c_delay();
    scl_high(); i2c_delay();
    sda_high(); i2c_delay();
}

static uint8_t i2c_write_byte(uint8_t b) {
    for (int i = 0; i < 8; i++) {
        if (b & 0x80) sda_high();
        else          sda_low();
        i2c_delay();
        scl_high(); i2c_delay();
        scl_low();  i2c_delay();
        b <<= 1;
    }
    sda_in();   i2c_delay();
    scl_high(); i2c_delay();
    uint8_t ack = (sda_read() == 0);
    scl_low();  i2c_delay();
    audio_pump();
    return ack;
}

static uint8_t i2c_read_byte(uint8_t send_ack) {
    uint8_t b = 0;
    sda_in();
    for (int i = 0; i < 8; i++) {
        b <<= 1;
        scl_high(); i2c_delay();
        if (sda_read()) b |= 1;
        scl_low();  i2c_delay();
    }
    if (send_ack) sda_low();
    else          sda_high();
    i2c_delay();
    scl_high(); i2c_delay();
    scl_low();  i2c_delay();
    audio_pump();
    return b;
}

static uint8_t cst816_write_reg(uint8_t reg, uint8_t val) {
    i2c_start();
    if (!i2c_write_byte(0x2a)) { i2c_stop(); return 0; }
    if (!i2c_write_byte(reg))  { i2c_stop(); return 0; }
    if (!i2c_write_byte(val))  { i2c_stop(); return 0; }
    i2c_stop();
    return 1;
}

static uint8_t cst816_read_regs(uint8_t start_reg, uint8_t *buf, int len) {
    i2c_start();
    if (!i2c_write_byte(0x2a))      { i2c_stop(); return 0; }
    if (!i2c_write_byte(start_reg)) { i2c_stop(); return 0; }
    i2c_stop();

    i2c_start();
    if (!i2c_write_byte(0x2b))      { i2c_stop(); return 0; }
    for (int i = 0; i < len; i++) {
        buf[i] = i2c_read_byte(i < (len - 1));
    }
    i2c_stop();
    return 1;
}

static uint8_t touch_probe_current_pins(void) {
    uint8_t tmp[2];
    if (cst816_read_regs(0x02, tmp, 2)) {
        tp_detected = 1;
        cst816_write_reg(0xFE, 0xFF);
        cst816_write_reg(0xFA, 0x60);
        return 1;
    }
    return 0;
}

static uint8_t  tp_down = 0;
static uint8_t  tp_miss_cnt = 0;
static uint16_t tp_x = 120;
static uint16_t tp_y = 200;

static void touch_poll(void) {
    if (!tp_detected) {
        tp_pin_swap = 0;
        if (!touch_probe_current_pins()) {
            tp_pin_swap = 1;
            touch_probe_current_pins();
        }
        if (!tp_detected) return;
    }

    uint8_t buf[5];
    uint8_t ok = cst816_read_regs(0x02, buf, 5);
    if (ok && buf[0] != 0 && buf[0] != 0xff) {
        uint16_t x = (uint16_t)(((buf[1] & 0x0fu) << 8) | buf[2]);
        uint16_t y = (uint16_t)(((buf[3] & 0x0fu) << 8) | buf[4]);
        if (x >= LCD_W) x = LCD_W - 1;
        if (y >= LCD_H) y = LCD_H - 1;
        tp_x = x;
        tp_y = y;
        tp_down = 1;
        tp_miss_cnt = 0;
    } else {
        if (tp_down) {
            if (++tp_miss_cnt >= 3) {
                tp_down = 0;
                tp_miss_cnt = 0;
            }
        }
    }
}

static void input_init(void) {
    MEM4(0xc0020030) |= 0x20u;
    MEM1(0xc0020018) &= (uint8_t)~0x20u;
    MEM4(0xc0090030) |= 0x00030000u;

    MEM4(0xc0090000) |= TP_RST_MASK;
    MEM4(0xc0090008) |= TP_RST_MASK;
    delay_ms_raw(5);
    MEM4(0xc0090008) &= ~TP_RST_MASK;
    delay_ms_raw(25);
    MEM4(0xc0090008) |= TP_RST_MASK;
    delay_ms_raw(45);

    tp_detected = 0;
    for (int attempt = 0; attempt < 4 && !tp_detected; attempt++) {
        tp_pin_swap = (uint8_t)(attempt & 1);
        scl_high();
        sda_high();
        delay_ms_raw(4);
        if (touch_probe_current_pins()) break;
        delay_ms_raw(12);
    }

    delay_ms_raw(15);
    idle_pwr_bit = MEM4(0xc0020054) & 0x80000000u;
}

static uint8_t side_key_plus(void)  { return (MEM1(0xc002003c) & 0x3fu) < 0x06u; }
static uint8_t side_key_minus(void) { uint8_t v = MEM1(0xc002003c) & 0x3fu; return (v >= 0x06u && v < 0x10u); }
static uint8_t side_key_mid(void)   { return (MEM4(0xc0020054) & 0x80000000u) != idle_pwr_bit; }

/* ============================================================
 * Compact 5x5 Pixel Font
 * ============================================================ */
static uint32_t glyph5x5(char ch) {
    switch (ch) {
        case '0': return 0x0e9ce2eu;
        case '1': return 0x046108eu;
        case '2': return 0x0e8991fu;
        case '3': return 0x1e0b83eu;
        case '4': return 0x1297c42u;
        case '5': return 0x1f8783eu;
        case '6': return 0x0f87c2eu;
        case '7': return 0x1f08884u;
        case '8': return 0x0e8ba2eu;
        case '9': return 0x0e8bc3eu;
        case 'A': return 0x0e8fe31u;
        case 'B': return 0x1e8fa3eu;
        case 'C': return 0x0f8420fu;
        case 'D': return 0x1e8c63eu;
        case 'E': return 0x1f87a1fu;
        case 'F': return 0x1f87a10u;
        case 'G': return 0x0f85e2fu;
        case 'H': return 0x118fe31u;
        case 'I': return 0x0e2108eu;
        case 'J': return 0x07108c6u;
        case 'K': return 0x1197251u;
        case 'L': return 0x108421fu;
        case 'M': return 0x11dd551u;
        case 'N': return 0x11cd671u;
        case 'O': return 0x0e8c62eu;
        case 'P': return 0x1e8f840u;
        case 'R': return 0x1e8fa51u;
        case 'S': return 0x0f8383eu;
        case 'T': return 0x1f21084u;
        case 'U': return 0x118c62eu;
        case 'V': return 0x118c544u;
        case 'W': return 0x118d771u;
        case 'X': return 0x1151151u;
        case 'Y': return 0x1151084u;
        case '!': return 0x0421004u;
        case ':': return 0x0020080u;
        case '+': return 0x0023880u;
        case '-': return 0x0003800u;
        case '/': return 0x0111110u;
        case '<': return 0x0222082u;
        case '>': return 0x0820888u;
        case '^': return 0x0454400u;
        case 'v': return 0x0044544u;
        default:  return 0u;
    }
}

static void draw_text(uint16_t x, uint16_t y, const char *s, uint16_t sc, uint16_t fg, uint16_t bg) {
    uint16_t cx = x;
    while (*s) {
        uint32_t bits = glyph5x5(*s++);
        for (uint16_t r = 0; r < 5; r++) {
            for (uint16_t c = 0; c < 5; c++) {
                uint16_t col = (bits & (1u << (24 - (r * 5 + c)))) ? fg : bg;
                fill_rect((uint16_t)(cx + c * sc), (uint16_t)(y + r * sc), sc, sc, col);
            }
        }
        cx = (uint16_t)(cx + 6 * sc);
    }
}

static void draw_number(uint16_t x, uint16_t y, uint32_t val, int digits, uint16_t sc, uint16_t fg, uint16_t bg) {
    char buf[10];
    if (digits > 8) digits = 8;
    buf[digits] = '\0';
    for (int i = digits - 1; i >= 0; i--) {
        buf[i] = (char)('0' + (val % 10));
        val /= 10;
    }
    draw_text(x, y, buf, sc, fg, bg);
}

/* ============================================================
 * Fixed-Point Math (256-step Sine Table, Range -256..+256)
 * ============================================================ */
static const int16_t SIN_Q[65] = {
      0,   6,  13,  19,  25,  31,  38,  44,
     50,  56,  62,  68,  74,  80,  86,  92,
     98, 104, 109, 115, 121, 126, 132, 137,
    142, 147, 152, 157, 162, 167, 172, 177,
    181, 185, 190, 194, 198, 202, 206, 209,
    213, 216, 220, 223, 226, 229, 231, 234,
    237, 239, 241, 243, 245, 247, 248, 250,
    251, 252, 253, 254, 255, 255, 256, 256,
    256
};

static inline int32_t sin256(uint8_t a) {
    if (a < 64)  return  SIN_Q[a];
    if (a < 128) return  SIN_Q[128 - a];
    if (a < 192) return -SIN_Q[a - 128];
    return -SIN_Q[256 - a];
}

static inline int32_t cos256(uint8_t a) {
    return sin256((uint8_t)(a + 64u));
}

/* ============================================================
 * Procedural 16x16 Wall Textures & 16x16 Demon/Item Sprites
 * ============================================================ */
/* Wall IDs: 1=Hell Brick, 2=Tech Metal, 3=Blood Stone, 4=Exit Portal, 5=Sliding Door */
static uint16_t wall_tex[5][16][16];

/* Sprite IDs:
 * 0=Imp, 1=Pinky Demon, 2=Cacodemon, 3=Fireball, 4=Medkit, 5=AmmoBox, 6=Corpse
 */
static uint16_t spr_tex[7][16][16]; /* 0x0000 = transparent */

static void build_textures_and_sprites(void) {
    /* ---- 5 Wall Textures (16x16) ---- */
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            uint32_t h = (uint32_t)((x * 37 + y * 91) ^ (x * y * 13));

            /* Tex 0 (Wall 1): Hell Red Brick */
            {
                int row = y >> 2;
                int bx = (x + ((row & 1) ? 4 : 0)) & 7;
                if ((y & 3) == 0 || bx == 0) {
                    wall_tex[0][y][x] = rgb565(58, 22, 18); /* Mortar */
                } else {
                    int n = (int)(h & 15u);
                    wall_tex[0][y][x] = rgb565((uint8_t)(148 + n * 3), (uint8_t)(42 + n), (uint8_t)(30 + n));
                }
            }

            /* Tex 1 (Wall 2): UAC Tech Steel Panel + Hazard Trim */
            {
                if (y == 0 || y == 15 || x == 0 || x == 15) {
                    wall_tex[1][y][x] = rgb565(42, 50, 62);
                } else if (y >= 12 && y <= 14) {
                    wall_tex[1][y][x] = (((x + y) & 4) ? rgb565(210, 175, 25) : rgb565(30, 32, 36));
                } else if ((x == 2 || x == 13) && (y == 2 || y == 10)) {
                    wall_tex[1][y][x] = rgb565(180, 195, 210); /* Rivets */
                } else if (y == 6 && x >= 3 && x <= 12) {
                    wall_tex[1][y][x] = rgb565(25, 165, 195);  /* Tech cyan light strip */
                } else {
                    int n = (int)(h & 7u);
                    wall_tex[1][y][x] = rgb565((uint8_t)(86 + n * 3), (uint8_t)(98 + n * 3), (uint8_t)(114 + n * 3));
                }
            }

            /* Tex 2 (Wall 3): Dungeon Grey Stone with Blood Splatters */
            {
                int n = (int)(h & 15u);
                uint16_t st = ((y & 7) == 0 || ((x + (y & 8)) & 7) == 0)
                            ? rgb565(46, 46, 50)
                            : rgb565((uint8_t)(95 + n * 2), (uint8_t)(92 + n * 2), (uint8_t)(88 + n * 2));
                /* Dripping blood streaks */
                if ((x >= 4 && x <= 7 && y >= 5 && y <= 11) || (x == 6 && y >= 11 && y <= 14)) {
                    st = rgb565((uint8_t)(170 + (n & 7) * 6), 14, 18);
                }
                wall_tex[2][y][x] = st;
            }

            /* Tex 3 (Wall 4): Glowing Green/Cyan EXIT Portal */
            {
                int dx = x - 8; if (dx < 0) dx = -dx;
                int dy = y - 8; if (dy < 0) dy = -dy;
                if (x <= 1 || x >= 14 || y <= 1 || y >= 14) {
                    wall_tex[3][y][x] = rgb565(65, 72, 82);
                } else if (dx + dy <= 5) {
                    wall_tex[3][y][x] = rgb565(180, 255, 220);
                } else if (((dx + dy) & 2) == 0) {
                    wall_tex[3][y][x] = rgb565(30, 235, 120);
                } else {
                    wall_tex[3][y][x] = rgb565(15, 130, 85);
                }
            }

            /* Tex 4 (Wall 5): Blast Door */
            {
                if (x == 7 || x == 8) {
                    wall_tex[4][y][x] = rgb565(25, 25, 28); /* Center seam */
                } else if (y == 1 || y == 14) {
                    wall_tex[4][y][x] = ((x & 2) ? COL_GOLD : rgb565(30, 30, 34));
                } else {
                    wall_tex[4][y][x] = ((x & 1) ? rgb565(115, 86, 56) : rgb565(96, 70, 46));
                }
            }
        }
    }

    /* Clear all sprites to transparent 0 */
    for (int s = 0; s < 7; s++)
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                spr_tex[s][y][x] = 0;

    /* ---- Sprite 0: IMP (Brown horned demon with glowing yellow eyes & fireball hands) ---- */
    static const char *IMP_ART[16] = {
        "....W......W....",
        "....BW....WB....",
        ".....BBBBBB.....",
        "....BBYBBYBB....",
        "....BBBBBBBB....",
        ".....BBRRBB.....",
        "...BBBBBBBBBB...",
        "..OBBBBBBBBBBO..",
        ".OOBBDDDDDDBBOO.",
        "..BBBBBBBBBBBB..",
        "....BBBBBBBB....",
        "....BBB..BBB....",
        "...BBBB..BBBB...",
        "...BBB....BBB...",
        "..DDD......DDD..",
        "................"
    };
    /* ---- Sprite 1: PINKY (Bulky charging pink demon with white tusks) ---- */
    static const char *PINKY_ART[16] = {
        "................",
        "....PPPPPPPP....",
        "...PPPPPPPPPP...",
        "..PPYPPPPPPYPP..",
        "..PPPPPPPPPPPP..",
        ".PPPWWRRRRWWPPP.",
        ".PPPWWDDDDWWPPP.",
        ".PPPPPPPPPPPPPP.",
        ".PPPPDDDDDDPPPP.",
        "..PPPPPPPPPPPP..",
        "..PPPP....PPPP..",
        "..PPPP....PPPP..",
        "..PPP......PPP..",
        ".DDDD......DDDD.",
        "................",
        "................"
    };
    /* ---- Sprite 2: CACODEMON (Floating red spiked orb with huge green cyclops eye) ---- */
    static const char *CACO_ART[16] = {
        "....W..WW..W....",
        "...RRRRRRRRRR...",
        "..RRRRRRRRRRRR..",
        ".RRRRRGGGGRRRRR.",
        ".RRRRGYYYYGRRRR.",
        "RRRRRGGBBGGRRRRR",
        "RRRRRRGGGGRRRRRR",
        "RRRRRRRRRRRRRRRR",
        ".RRRRWBBBBWRRRR.",
        ".RRRWWBBBBWWRRR.",
        "..RRRRBBBBBRRR..",
        "..RRRRRRRRRRRR..",
        "...RRRRRRRRRR...",
        "....R..RR..R....",
        "................",
        "................"
    };
    /* ---- Sprite 3: Glowing Fireball ---- */
    static const char *FIRE_ART[16] = {
        "................",
        "................",
        "......OOOO......",
        "....OOYYYYOO....",
        "...OYYWWWWYYO...",
        "..OYWWWWWWWWYO..",
        "..OYWWWWWWWWYO..",
        "..OYWWWWWWWWYO..",
        "...OYYWWWWYYO...",
        "....OOYYYYOO....",
        "......OOOO......",
        "................",
        "................",
        "................",
        "................",
        "................"
    };
    /* ---- Sprite 4: Medkit ---- */
    static const char *MED_ART[16] = {
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "...DDDDDDDDDD...",
        "..DWWWWWWWWWWd..",
        "..DWWWWRRWWWWd..",
        "..DWWWRRRRWWWd..",
        "..DWWWWRRWWWWd..",
        "..DWWWWWWWWWWd..",
        "...DDDDDDDDDD...",
        "................",
        "................",
        "................"
    };
    /* ---- Sprite 5: Ammo Box ---- */
    static const char *AMMO_ART[16] = {
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "..DDDDDDDDDDDD..",
        ".DGGGGGGGGGGGGD.",
        ".DGYYYYYYYYYYGD.",
        ".DGGGGGGGGGGGGD.",
        ".DGGYYGYYGYYGGD.",
        ".DGGGGGGGGGGGGD.",
        "..DDDDDDDDDDDD..",
        "................",
        "................",
        "................"
    };
    /* ---- Sprite 6: Demon Corpse Pile ---- */
    static const char *CORPSE_ART[16] = {
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        ".....RRRRRR.....",
        "...RRBBBBBBBR...",
        "..RRRRBBRRBRRR..",
        ".RRRRRRRRRRRRRR.",
        "..RRRRRRRRRRRR..",
        "................"
    };

    const char **arts[7] = { IMP_ART, PINKY_ART, CACO_ART, FIRE_ART, MED_ART, AMMO_ART, CORPSE_ART };
    for (int s = 0; s < 7; s++) {
        for (int y = 0; y < 16; y++) {
            for (int x = 0; x < 16; x++) {
                char c = arts[s][y][x];
                uint16_t col = 0;
                switch (c) {
                    case 'B': col = (s == 2) ? rgb565(35, 70, 215) : rgb565(145, 72, 42); break;
                    case 'D': col = rgb565(62, 32, 26); break;
                    case 'd': col = rgb565(135, 140, 148); break;
                    case 'R': col = rgb565(220, 32, 36); break;
                    case 'P': col = rgb565(235, 108, 145); break;
                    case 'G': col = (s == 5) ? rgb565(65, 130, 52) : rgb565(50, 235, 95); break;
                    case 'Y': col = COL_YELLOW; break;
                    case 'O': col = COL_ORANGE; break;
                    case 'W': col = COL_WHITE; break;
                    default:  col = 0; break;
                }
                spr_tex[s][y][x] = col;
            }
        }
    }
}

/* ============================================================
 * 3 Classic Hell-Base Maps (16 x 16)
 *   '.'=empty, '1'=HellBrick, '2'=TechMetal, '3'=BloodStone,
 *   '4'=EXIT Portal, '5'=Sliding Door,
 *   'S'=Player Start, 'I'=Imp, 'P'=Pinky, 'C'=Cacodemon,
 *   'H'=Medkit, 'A'=Ammo
 * ============================================================ */
static const char *LEVEL_MAPS[3][16] = {
    /* E1M1: UAC HANGAR (Grand opening corridor straight into demon hall!) */
    {
        "2222222222222222",
        "2..H2..A...I...2",
        "2S......I.22...2",
        "2...2.....22..P2",
        "22522..........2",
        "2......I.......2",
        "2..11......11..2",
        "2..11..A...11..2",
        "2..............2",
        "2...P......I...2",
        "2225222222522222",
        "3..H..3..A..3..3",
        "3..I..5.....5..3",
        "3.....3..C..3..4",
        "3.....3.....3..4",
        "3333333333333333"
    },
    /* E1M2: BLOOD HALL */
    {
        "1111111111111111",
        "1S....1..A..H..1",
        "1..2..5.....I..1",
        "1..2..1..1111..1",
        "1..2..1........1",
        "1151111...P....1",
        "3....A.........3",
        "3..I...3333....3",
        "3......3H.5..C.3",
        "3..P...3A.3....3",
        "3......3333....3",
        "3353333333335333",
        "1..I...........1",
        "1..C...2222....4",
        "1..A...2..2....4",
        "1111111111111111"
    },
    /* E1M3: HELL GATE (Boss Arena!) */
    {
        "3333333333333333",
        "3S..A..3...H..A3",
        "3......5.......3",
        "3..11..3..11...3",
        "3353333333335333",
        "1..............1",
        "1..I...11...I..1",
        "1..A........H..1",
        "1.....C..C.....1",
        "1..P........P..1",
        "1..H...11...A..1",
        "1..............1",
        "1111115555111111",
        "3..A...C....H..3",
        "3......44......3",
        "3333333333333333"
    }
};

static uint8_t cur_map[MAP_H][MAP_W];

/* ============================================================
 * Entities: Enemies, Projectiles, Pickups
 * ============================================================ */
#define MAX_ENTITIES  24
#define MAX_PROJ      10

typedef struct {
    uint8_t active;
    uint8_t kind;       /* 0=Imp, 1=Pinky, 2=Caco, 4=Medkit, 5=Ammo, 6=Corpse */
    int32_t x, y;       /* 8.8 fixed point (1 cell = 256) */
    int16_t hp;
    uint8_t cd;         /* attack cooldown */
    uint8_t flash;      /* hit flash frames */
} Entity;

typedef struct {
    uint8_t active;
    int32_t x, y;
    int32_t vx, vy;
    uint8_t life;
} Fireball;

static Entity   ents[MAX_ENTITIES];
static Fireball projs[MAX_PROJ];

/* Player State */
static int32_t  pl_x, pl_y;     /* 8.8 fixed point */
static uint8_t  pl_ang;         /* 0..255 */
static int16_t  pl_hp;          /* 0..100 */
static uint8_t  pl_weapon;      /* 0=Pistol, 1=Shotgun, 2=Chaingun */
static uint16_t pl_shells;
static uint16_t pl_bullets;
static uint8_t  gun_cd;
static uint8_t  gun_flash;      /* muzzle flash frames */
static uint8_t  hurt_flash;     /* red screen border flash */
static uint8_t  pickup_flash;   /* gold tint flash */
static uint8_t  walk_phase;
static uint8_t  cur_level;
static uint32_t total_kills;
static uint32_t total_score;
static uint8_t  show_minimap = 1;
static uint32_t frame_cnt;

/* HUD / Pad caches */
static int16_t  ui_last_hp;
static uint16_t ui_last_ammo;
static uint8_t  ui_last_weap;
static uint8_t  ui_last_face_st;
static uint8_t  ui_last_foes;
static uint8_t  ui_last_sfx;
static uint8_t  ui_last_tp;
static uint8_t  ui_last_pad_mask;

static uint8_t  prev_mute_tap = 0;
static uint8_t  prev_gun_tap  = 0;
static uint8_t  prev_map_tap  = 0;
static uint8_t  prev_side_minus = 0;
static uint8_t  prev_view_drag = 0;
static int16_t  prev_view_x = 120;

/* ============================================================
 * Level Loader
 * ============================================================ */
static void load_level(uint8_t lvl) {
    cur_level = lvl;
    for (int i = 0; i < MAX_ENTITIES; i++) ents[i].active = 0;
    for (int i = 0; i < MAX_PROJ; i++) projs[i].active = 0;

    int ec = 0;
    pl_x = 384; pl_y = 384; pl_ang = 0;

    for (int my = 0; my < MAP_H; my++) {
        for (int mx = 0; mx < MAP_W; mx++) {
            char ch = LEVEL_MAPS[lvl][my][mx];
            uint8_t tile = 0;
            if (ch >= '1' && ch <= '5') {
                tile = (uint8_t)(ch - '0');
            } else if (ch == 'S') {
                pl_x = (mx << 8) + 128;
                pl_y = (my << 8) + 128;
                pl_ang = 0; /* Face East */
            } else if (ec < MAX_ENTITIES) {
                Entity *e = &ents[ec];
                if (ch == 'I') {
                    e->active = 1; e->kind = 0; e->hp = 45;
                } else if (ch == 'P') {
                    e->active = 1; e->kind = 1; e->hp = 75;
                } else if (ch == 'C') {
                    e->active = 1; e->kind = 2; e->hp = 105;
                } else if (ch == 'H') {
                    e->active = 1; e->kind = 4; e->hp = 1;
                } else if (ch == 'A') {
                    e->active = 1; e->kind = 5; e->hp = 1;
                }
                if (e->active) {
                    e->x = (mx << 8) + 128;
                    e->y = (my << 8) + 128;
                    e->cd = (uint8_t)(20 + (rng_next() & 31u));
                    e->flash = 0;
                    ec++;
                }
            }
            cur_map[my][mx] = tile;
        }
    }
    gun_cd = 0;
    gun_flash = 0;
    hurt_flash = 0;
    pickup_flash = 0;
}

static uint8_t count_alive_foes(void) {
    uint8_t n = 0;
    for (int i = 0; i < MAX_ENTITIES; i++) {
        if (ents[i].active && ents[i].kind <= 2) n++;
    }
    return n;
}

/* ============================================================
 * Fast 3D Textured Raycaster + Z-Buffered Sprite Renderer
 * ============================================================ */
static __attribute__((noinline)) void fb_rect(int x, int y, int w, int h, uint16_t col) {
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > FB_W) x1 = FB_W;
    if (y1 > FB_H) y1 = FB_H;
    for (int py = y; py < y1; py++) {
        uint16_t *row = fb[py];
        for (int px = x; px < x1; px++) row[px] = col;
    }
}

/* Draw first-person weapon centered at bottom of 120x160 viewport */
static void draw_weapon_fp(void) {
    int bob_x = (sin256(walk_phase) * 3) >> 8;
    int bob_y = ((cos256((uint8_t)(walk_phase * 2u)) + 256) * 3) >> 9;
    int recoil = gun_flash ? (gun_flash * 4) : (gun_cd > 6 ? 4 : 0);
    int cx = 60 + bob_x;
    int by = FB_H + bob_y + recoil;

    /* Bright Muzzle Flash */
    if (gun_flash > 0) {
        int fy = by - (pl_weapon == 2 ? 52 : (pl_weapon == 1 ? 56 : 50));
        fb_rect(cx - 10, fy - 12, 20, 14, COL_ORANGE);
        fb_rect(cx - 6,  fy - 16, 12, 18, COL_YELLOW);
        fb_rect(cx - 3,  fy - 10, 6,  10, COL_WHITE);
    }

    if (pl_weapon == 0) {
        /* 1. Classic Pistol */
        fb_rect(cx - 6, by - 46, 12, 26, rgb565(95, 102, 114));
        fb_rect(cx - 4, by - 48, 8,  26, rgb565(145, 152, 165));
        fb_rect(cx - 1, by - 49, 2,  4,  COL_WHITE); /* Front sight */
        fb_rect(cx - 7, by - 22, 14, 24, rgb565(62, 54, 48)); /* Grip */
        fb_rect(cx - 9, by - 16, 18, 18, rgb565(205, 150, 118)); /* Hands */
    } else if (pl_weapon == 1) {
        /* 2. Classic Centered Double-Barrel Shotgun */
        fb_rect(cx - 8, by - 52, 7, 30, rgb565(72, 78, 88));
        fb_rect(cx + 1, by - 52, 7, 30, rgb565(72, 78, 88));
        fb_rect(cx - 6, by - 52, 3, 28, rgb565(145, 152, 165));
        fb_rect(cx + 3, by - 52, 3, 28, rgb565(145, 152, 165));
        fb_rect(cx - 1, by - 54, 2, 4,  COL_GOLD); /* Brass bead sight */
        /* Pump & wooden stock */
        fb_rect(cx - 10, by - 26, 20, 14, rgb565(135, 72, 32));
        fb_rect(cx - 12, by - 14, 24, 18, rgb565(110, 56, 24));
        fb_rect(cx - 8,  by - 12, 16, 12, rgb565(198, 142, 112));
    } else {
        /* 3. Rotating Multi-Barrel Chaingun */
        int spin = (int)((frame_cnt & 1u) && gun_flash);
        fb_rect(cx - 14, by - 48, 28, 26, rgb565(58, 62, 72));
        for (int b = -11; b <= 9; b += 5) {
            uint16_t bc = ((b + spin * 5) & 1) ? rgb565(165, 172, 185) : rgb565(92, 98, 110);
            fb_rect(cx + b, by - 50, 4, 26, bc);
        }
        fb_rect(cx - 15, by - 36, 30, 5, rgb565(190, 145, 45)); /* Brass collar */
        fb_rect(cx - 16, by - 22, 32, 24, rgb565(42, 46, 54));  /* Receiver housing */
        fb_rect(cx - 6,  by - 18, 12, 14, rgb565(145, 35, 35)); /* Red ammo belt accent */
    }
}

/* Draw tiny semi-clean radar minimap in top-left of 3D viewport */
static void draw_minimap(void) {
    if (!show_minimap) return;
    const int ox = 2, oy = 2;
    for (int my = 0; my < MAP_H; my++) {
        for (int mx = 0; mx < MAP_W; mx++) {
            uint8_t t = cur_map[my][mx];
            uint16_t c = (t == 0) ? rgb565(14, 16, 24)
                       : (t == 4) ? COL_GREEN
                       : (t == 5) ? COL_GOLD
                                  : rgb565(95, 100, 115);
            fb_rect(ox + mx * 2, oy + my * 2, 2, 2, c);
        }
    }
    /* Enemies on radar */
    for (int i = 0; i < MAX_ENTITIES; i++) {
        if (ents[i].active && ents[i].kind <= 2) {
            int ex = ox + ((ents[i].x >> 8) * 2);
            int ey = oy + ((ents[i].y >> 8) * 2);
            fb_rect(ex, ey, 2, 2, COL_RED);
        }
    }
    /* Player dot + view direction tip */
    int px = ox + ((pl_x >> 7));
    int py = oy + ((pl_y >> 7));
    fb_rect(px - 1, py - 1, 3, 3, COL_CYAN);
    int dx = px + (cos256(pl_ang) >> 6);
    int dy = py + (sin256(pl_ang) >> 6);
    if (dx >= 0 && dx < FB_W && dy >= 0 && dy < FB_H) fb[dy][dx] = COL_WHITE;
}

static void render_3d_scene(void) {
    /* 1. Ceiling & Floor vertical gradients (Hell crimson-slate ceiling + stone floor) */
    for (int y = 0; y < FB_H / 2; y++) {
        int d = (FB_H / 2) - y;
        uint8_t v = (uint8_t)(16 + (d >> 2));
        uint16_t ceil_c = rgb565((uint8_t)(v + 16), v, (uint8_t)(v + 2));
        uint16_t *row = fb[y];
        for (int x = 0; x < FB_W; x++) row[x] = ceil_c;
    }
    for (int y = FB_H / 2; y < FB_H; y++) {
        int d = y - (FB_H / 2);
        uint8_t v = (uint8_t)(18 + ((d * 52) >> 7));
        uint16_t flr_c = rgb565(v, (uint8_t)(v - 2), (uint8_t)(v - 4));
        uint16_t *row = fb[y];
        for (int x = 0; x < FB_W; x++) row[x] = flr_c;
    }

    audio_pump();

    /* Camera vectors (60 deg FOV: plane length ~= 0.66 * dir length) */
    int32_t dir_x   = cos256(pl_ang);
    int32_t dir_y   = sin256(pl_ang);
    int32_t plane_x = -(dir_y * 170) >> 8;
    int32_t plane_y =  (dir_x * 170) >> 8;

    /* 2. Textured DDA Raycasting across all 120 columns */
    for (int col = 0; col < FB_W; col++) {
        if ((col & 15) == 0) audio_pump();

        /* cam_x in [-256, +256] */
        int32_t cam_x = ((col * 512) / FB_W) - 256;
        int32_t rdx = dir_x + ((plane_x * cam_x) >> 8);
        int32_t rdy = dir_y + ((plane_y * cam_x) >> 8);

        int map_x = pl_x >> 8;
        int map_y = pl_y >> 8;

        int32_t abs_rdx = (rdx < 0) ? -rdx : rdx;
        int32_t abs_rdy = (rdy < 0) ? -rdy : rdy;
        if (abs_rdx < 1) abs_rdx = 1;
        if (abs_rdy < 1) abs_rdy = 1;

        /* 16.8 fixed point delta distances */
        int32_t delta_x = 65536 / abs_rdx;
        int32_t delta_y = 65536 / abs_rdy;

        int step_x, step_y;
        int32_t side_x, side_y;

        if (rdx < 0) {
            step_x = -1;
            side_x = ((pl_x & 255) * delta_x) >> 8;
        } else {
            step_x = 1;
            side_x = ((256 - (pl_x & 255)) * delta_x) >> 8;
        }

        if (rdy < 0) {
            step_y = -1;
            side_y = ((pl_y & 255) * delta_y) >> 8;
        } else {
            step_y = 1;
            side_y = ((256 - (pl_y & 255)) * delta_y) >> 8;
        }

        uint8_t hit = 0;
        uint8_t side = 0;
        for (int iter = 0; iter < 24; iter++) {
            if (side_x < side_y) {
                side_x += delta_x;
                map_x += step_x;
                side = 0;
            } else {
                side_y += delta_y;
                map_y += step_y;
                side = 1;
            }
            if (map_x < 0 || map_x >= MAP_W || map_y < 0 || map_y >= MAP_H) {
                hit = 1;
                break;
            }
            hit = cur_map[map_y][map_x];
            if (hit > 0) break;
        }

        /* Perpendicular wall distance (avoids fisheye!) */
        int32_t perp = (side == 0) ? (side_x - delta_x) : (side_y - delta_y);
        if (perp < 28) perp = 28;
        if (perp > 65000) perp = 65000;
        zbuf[col] = (uint16_t)perp;

        /* Projected column height */
        int line_h = (int)((FB_H * 256) / perp);
        int draw_s = (FB_H / 2) - (line_h / 2);
        int draw_e = draw_s + line_h;
        int y0 = (draw_s < 0) ? 0 : draw_s;
        int y1 = (draw_e > FB_H) ? FB_H : draw_e;

        /* Texture U coordinate (0..15) */
        int32_t wall_hit;
        if (side == 0) wall_hit = pl_y + ((perp * rdy) >> 8);
        else           wall_hit = pl_x + ((perp * rdx) >> 8);
        int tex_u = (wall_hit >> 4) & 15;

        int tex_id = (hit >= 1 && hit <= 5) ? (hit - 1) : 0;

        /* Distance lighting + N/S vs E/W ambient shading + muzzle flash boost! */
        uint8_t dim = 0;
        if (perp > 1250)      dim = 3;
        else if (perp > 760)  dim = 2;
        else if (perp > 420)  dim = 1;
        if (side == 1 && dim < 3) dim++;
        if (gun_flash > 0 && dim > 0) dim--; /* Muzzle flash illuminates dungeon! */

        /* Vertical texture stepping (16.16 fixed point) */
        if (line_h < 1) line_h = 1;
        uint32_t v_step = (16u << 16) / (uint32_t)line_h;
        uint32_t v_pos  = (uint32_t)(y0 - draw_s) * v_step;

        for (int y = y0; y < y1; y++) {
            int tex_v = (int)((v_pos >> 16) & 15u);
            v_pos += v_step;
            uint16_t tc = wall_tex[tex_id][tex_v][tex_u];
            fb[y][col] = dim565(tc, dim);
        }
    }

    audio_pump();

    /* 3. Z-Buffered 3D Sprites (Demons, Fireballs, Pickups, Corpses) */
    typedef struct {
        uint8_t  spr_id;
        uint8_t  flash;
        int32_t  depth;  /* transform Y */
        int32_t  tx;     /* transform X */
    } SprDraw;
    SprDraw slist[MAX_ENTITIES + MAX_PROJ];
    int scount = 0;

    /* Inverse camera determinant: inv_det = 256 / (plane_x*dir_y - dir_x*plane_y) */
    int32_t det = (plane_x * dir_y - dir_x * plane_y) >> 8;
    if (det == 0) det = 1;

    for (int i = 0; i < MAX_ENTITIES; i++) {
        if (!ents[i].active) continue;
        int32_t sx = ents[i].x - pl_x;
        int32_t sy = ents[i].y - pl_y;
        int32_t ty = (-plane_y * sx + plane_x * sy) / det;
        if (ty < 36) continue;
        int32_t tx = (dir_y * sx - dir_x * sy) / det;
        slist[scount].spr_id = ents[i].kind;
        slist[scount].flash  = ents[i].flash;
        slist[scount].depth  = ty;
        slist[scount].tx     = tx;
        scount++;
    }
    for (int i = 0; i < MAX_PROJ; i++) {
        if (!projs[i].active) continue;
        int32_t sx = projs[i].x - pl_x;
        int32_t sy = projs[i].y - pl_y;
        int32_t ty = (-plane_y * sx + plane_x * sy) / det;
        if (ty < 32) continue;
        int32_t tx = (dir_y * sx - dir_x * sy) / det;
        slist[scount].spr_id = 3; /* Fireball */
        slist[scount].flash  = 0;
        slist[scount].depth  = ty;
        slist[scount].tx     = tx;
        scount++;
    }

    /* Sort sprites far -> near */
    for (int i = 1; i < scount; i++) {
        SprDraw key = slist[i];
        int j = i - 1;
        while (j >= 0 && slist[j].depth < key.depth) {
            slist[j + 1] = slist[j];
            j--;
        }
        slist[j + 1] = key;
    }

    /* Rasterize each sprite column against Z-Buffer */
    for (int i = 0; i < scount; i++) {
        int32_t depth = slist[i].depth;
        int scr_x = (FB_W / 2) + (int)((slist[i].tx * (FB_W / 2)) / depth);
        int spr_h = (int)((FB_H * 235) / depth);
        if (slist[i].spr_id == 3) spr_h = (spr_h * 2) / 3; /* Smaller fireball */
        if (spr_h < 4) continue;
        if (spr_h > 220) spr_h = 220;
        int spr_w = spr_h; /* Square 16x16 sprites */

        int x0 = scr_x - spr_w / 2;
        int x1 = x0 + spr_w;
        int y0 = (FB_H / 2) - spr_h / 2;
        if (slist[i].spr_id == 2) y0 -= (sin256((uint8_t)(frame_cnt * 6u)) >> 6); /* Cacodemon bob! */
        int y1 = y0 + spr_h;

        int cx0 = (x0 < 0) ? 0 : x0;
        int cx1 = (x1 > FB_W) ? FB_W : x1;
        int cy0 = (y0 < 0) ? 0 : y0;
        int cy1 = (y1 > FB_H) ? FB_H : y1;
        if (cx0 >= cx1 || cy0 >= cy1) continue;

        uint8_t dim = (slist[i].spr_id == 3) ? 0 : (depth > 1200 ? 3 : (depth > 720 ? 2 : (depth > 400 ? 1 : 0)));
        uint8_t sid = slist[i].spr_id;
        uint8_t fl  = slist[i].flash;

        for (int x = cx0; x < cx1; x++) {
            if ((uint16_t)depth >= zbuf[x]) continue; /* Occluded by wall! */
            int u = ((x - x0) * 16) / spr_w;
            for (int y = cy0; y < cy1; y++) {
                int v = ((y - y0) * 16) / spr_h;
                uint16_t c = spr_tex[sid][v][u];
                if (c != 0) {
                    fb[y][x] = fl ? COL_WHITE : dim565(c, dim);
                }
            }
        }
    }

    /* 4. Center Crosshair */
    fb[FB_H / 2][FB_W / 2 - 2] = COL_GREEN;
    fb[FB_H / 2][FB_W / 2 + 2] = COL_GREEN;
    fb[FB_H / 2 - 3][FB_W / 2] = COL_GREEN;
    fb[FB_H / 2 + 3][FB_W / 2] = COL_GREEN;

    /* 5. First-Person Weapon Overlay */
    draw_weapon_fp();

    /* 6. Minimap */
    draw_minimap();

    /* 7. Screen-edge Red Hurt Flash / Gold Pickup Flash */
    if (hurt_flash > 0) {
        uint16_t hc = (hurt_flash > 3) ? COL_RED : COL_BLOOD;
        fb_rect(0, 0, FB_W, 4, hc);
        fb_rect(0, FB_H - 4, FB_W, 4, hc);
        fb_rect(0, 0, 3, FB_H, hc);
        fb_rect(FB_W - 3, 0, 3, FB_H, hc);
    } else if (pickup_flash > 0) {
        fb_rect(0, 0, FB_W, 2, COL_GOLD);
        fb_rect(0, FB_H - 2, FB_W, 2, COL_GOLD);
    }

    flush_fb_3d();
}

/* ============================================================
 * Classic DOOM Status Bar + Animated Doomguy Face + Touch Gamepad
 * ============================================================ */
static void draw_doomguy_face(uint8_t state) {
    /* state: 0=healthy-center, 1=look-left, 2=look-right, 3=shooting grin, 4=hurt, 5=bloodied (<50hp), 6=critical (<25hp) */
    uint16_t x = 102, y = STATUS_Y + 3;
    uint16_t bg = rgb565(34, 36, 42);
    fill_rect(x, y, 36, 38, bg);
    draw_frame(x, y, 36, 38, COL_METAL_HI);

    uint16_t skin = (state == 4) ? rgb565(255, 160, 145) : rgb565(225, 175, 138);
    uint16_t hair = rgb565(75, 48, 28);
    uint16_t armor = rgb565(42, 115, 52);

    /* Green marine collar */
    fill_rect(x + 4, y + 31, 28, 6, armor);
    /* Neck & square jaw */
    fill_rect(x + 12, y + 27, 12, 5, rgb565(180, 132, 102));
    fill_rect(x + 8,  y + 8,  20, 21, skin);
    fill_rect(x + 10, y + 28, 16, 2,  skin);

    /* Brown crew-cut hair */
    fill_rect(x + 7, y + 4, 22, 6, hair);
    fill_rect(x + 7, y + 8, 3,  6, hair);
    fill_rect(x + 26, y + 8, 3, 6, hair);

    /* Eyes (look around!) */
    int ex = (state == 1) ? -2 : (state == 2 ? 2 : 0);
    fill_rect(x + 11, y + 14, 5, 3, COL_WHITE);
    fill_rect(x + 20, y + 14, 5, 3, COL_WHITE);
    fill_rect((uint16_t)(x + 13 + ex), y + 15, 2, 2, rgb565(25, 40, 80));
    fill_rect((uint16_t)(x + 22 + ex), y + 15, 2, 2, rgb565(25, 40, 80));

    /* Furrowed eyebrows */
    fill_rect(x + 10, y + 12, 6, 2, hair);
    fill_rect(x + 20, y + 12, 6, 2, hair);

    /* Nose */
    fill_rect(x + 17, y + 17, 2, 4, rgb565(175, 125, 95));

    /* Mouth expression */
    if (state == 3) {
        /* Fierce firing grin */
        fill_rect(x + 12, y + 23, 12, 3, COL_WHITE);
        fill_rect(x + 12, y + 24, 12, 1, rgb565(80, 20, 20));
    } else if (state == 4) {
        /* Screaming hurt O-mouth */
        fill_rect(x + 14, y + 22, 8, 5, rgb565(130, 15, 20));
    } else {
        /* Stoic Marine grimace */
        fill_rect(x + 13, y + 24, 10, 2, rgb565(120, 65, 55));
    }

    /* Battle blood marks when injured */
    if (state >= 4) {
        fill_rect(x + 22, y + 10, 3, 5, COL_RED);
        fill_rect(x + 10, y + 20, 4, 3, COL_BLOOD);
    }
    if (state >= 6) {
        fill_rect(x + 11, y + 14, 5, 4, COL_BLOOD); /* Swollen bloody eye */
        fill_rect(x + 15, y + 25, 6, 4, COL_RED);
    }
}

static void draw_top_bar(void) {
    fill_rect(0, 0, LCD_W, TOP_H, rgb565(16, 12, 16));
    fill_rect(0, TOP_H - 1, LCD_W, 1, COL_DARK_RED);
    char lvl_str[5] = { 'E', '1', 'M', (char)('1' + cur_level), '\0' };
    draw_text(4, 5, lvl_str, 2, COL_RED, rgb565(16, 12, 16));
    draw_text(64, 5, "FOES", 2, rgb565(180, 185, 195), rgb565(16, 12, 16));
}

static void draw_top_badges(void) {
    /* TP status */
    uint16_t tbg = tp_detected ? rgb565(14, 72, 118) : rgb565(40, 40, 48);
    uint16_t tfg = tp_detected ? COL_CYAN : rgb565(135, 135, 150);
    fill_rect(174, 2, 24, 15, tbg);
    draw_frame(174, 2, 24, 15, tfg);
    draw_text(180, 7, "TP", 1, tfg, tbg);

    /* SFX button */
    uint16_t sbg = sound_enabled ? rgb565(20, 88, 56) : rgb565(92, 22, 28);
    uint16_t sbd = sound_enabled ? COL_GREEN : COL_RED;
    fill_rect(202, 2, 34, 15, sbg);
    draw_frame(202, 2, 34, 15, sbd);
    draw_text(210, 7, sound_enabled ? "SFX" : "OFF", 1, COL_WHITE, sbg);
}

static void draw_gamepad_btn(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const char *lbl, uint16_t sc, uint16_t base_bg, uint8_t pressed) {
    uint16_t bg = pressed ? rgb565(45, 150, 245) : base_bg;
    uint16_t bd = pressed ? COL_WHITE : COL_METAL_HI;
    fill_rect(x, y, w, h, bg);
    draw_frame(x, y, w, h, bd);
    int len = 0;
    while (lbl[len]) len++;
    uint16_t tw = (uint16_t)(len * 6 * sc - sc);
    uint16_t th = (uint16_t)(5 * sc);
    draw_text((uint16_t)(x + (w - tw) / 2), (uint16_t)(y + (h - th) / 2), lbl, sc, COL_WHITE, bg);
}

static void draw_static_chrome(void) {
    draw_top_bar();
    draw_top_badges();

    /* Classic DOOM metallic status bar */
    fill_rect(0, STATUS_Y, LCD_W, STATUS_H, COL_METAL);
    draw_frame(0, STATUS_Y, LCD_W, STATUS_H, COL_METAL_HI);
    fill_rect(4, STATUS_Y + 4, 94, 36, COL_METAL_DK);
    draw_frame(4, STATUS_Y + 4, 94, 36, COL_METAL_HI);
    fill_rect(142, STATUS_Y + 4, 94, 36, COL_METAL_DK);
    draw_frame(142, STATUS_Y + 4, 94, 36, COL_METAL_HI);

    draw_text(10, STATUS_Y + 6, "AMMO", 1, COL_METAL_HI, COL_METAL_DK);
    draw_text(148, STATUS_Y + 6, "HEALTH", 1, COL_METAL_HI, COL_METAL_DK);

    /* Bottom Touch Gamepad Deck */
    fill_rect(0, PAD_Y, LCD_W, PAD_H, rgb565(12, 14, 22));
    fill_rect(0, PAD_Y, LCD_W, 2, COL_DARK_RED);

    ui_last_hp       = -1;
    ui_last_ammo     = 0xffffu;
    ui_last_weap     = 0xffu;
    ui_last_face_st  = 0xffu;
    ui_last_foes     = 0xffu;
    ui_last_sfx      = sound_enabled;
    ui_last_tp       = tp_detected;
    ui_last_pad_mask = 0xffu;
}

/* pad_mask bits: 0=UP, 1=DOWN, 2=LEFT, 3=RIGHT, 4=FIRE, 5=GUN, 6=MAP */
static void update_chrome(uint8_t pad_mask) {
    uint8_t foes = count_alive_foes();
    if (foes != ui_last_foes) {
        ui_last_foes = foes;
        draw_number(118, 5, foes, 2, 2, foes ? COL_GOLD : COL_GREEN, rgb565(16, 12, 16));
    }
    if (tp_detected != ui_last_tp || sound_enabled != ui_last_sfx) {
        ui_last_tp  = tp_detected;
        ui_last_sfx = sound_enabled;
        draw_top_badges();
    }

    uint16_t cur_ammo = (pl_weapon == 0) ? 999 : (pl_weapon == 1 ? pl_shells : pl_bullets);
    if (cur_ammo != ui_last_ammo || pl_weapon != ui_last_weap) {
        ui_last_ammo = cur_ammo;
        ui_last_weap = pl_weapon;
        if (pl_weapon == 0) draw_text(10, STATUS_Y + 14, "INF", 2, COL_GOLD, COL_METAL_DK);
        else                draw_number(10, STATUS_Y + 14, cur_ammo, 3, 2, cur_ammo > 4 ? COL_RED : COL_YELLOW, COL_METAL_DK);
        const char *wn = (pl_weapon == 0) ? "PISTOL" : (pl_weapon == 1 ? "SHOTGN" : "CHAIN ");
        draw_text(10, STATUS_Y + 30, wn, 1, COL_CYAN, COL_METAL_DK);
    }

    if (pl_hp != ui_last_hp) {
        ui_last_hp = pl_hp;
        uint16_t hcol = (pl_hp > 50) ? COL_RED : (pl_hp > 25 ? COL_ORANGE : COL_YELLOW);
        draw_number(148, STATUS_Y + 14, (uint32_t)(pl_hp < 0 ? 0 : pl_hp), 3, 2, hcol, COL_METAL_DK);
        draw_text(148, STATUS_Y + 30, "MARINE", 1, COL_GREEN, COL_METAL_DK);
    }

    /* Animated Doomguy Face State */
    uint8_t fst = 0;
    if (hurt_flash > 0)        fst = 4;
    else if (gun_flash > 0)    fst = 3;
    else if (pl_hp <= 25)      fst = 6;
    else if (pl_hp <= 55)      fst = 5;
    else {
        uint8_t cyc = (uint8_t)((frame_cnt >> 4) & 3u);
        fst = (cyc == 1) ? 1 : (cyc == 3 ? 2 : 0);
    }
    if (fst != ui_last_face_st) {
        ui_last_face_st = fst;
        draw_doomguy_face(fst);
    }

    /* Redraw changed gamepad buttons */
    if (pad_mask != ui_last_pad_mask) {
        uint8_t diff = pad_mask ^ ui_last_pad_mask;
        ui_last_pad_mask = pad_mask;
        uint16_t dbg = rgb565(26, 30, 44);
        if (diff & 0x01u) draw_gamepad_btn(48,  PAD_Y + 4,  44, 30, "^", 3, dbg, (pad_mask & 0x01u) != 0);
        if (diff & 0x02u) draw_gamepad_btn(48,  PAD_Y + 62, 44, 30, "v", 3, dbg, (pad_mask & 0x02u) != 0);
        if (diff & 0x04u) draw_gamepad_btn(4,   PAD_Y + 32, 44, 32, "<", 3, dbg, (pad_mask & 0x04u) != 0);
        if (diff & 0x08u) draw_gamepad_btn(92,  PAD_Y + 32, 44, 32, ">", 3, dbg, (pad_mask & 0x08u) != 0);
        if (diff & 0x10u) draw_gamepad_btn(142, PAD_Y + 4,  94, 52, "FIRE", 3, rgb565(175, 22, 28), (pad_mask & 0x10u) != 0);
        if (diff & 0x20u) draw_gamepad_btn(142, PAD_Y + 60, 45, 32, "GUN", 2, rgb565(32, 58, 92), (pad_mask & 0x20u) != 0);
        if (diff & 0x40u) draw_gamepad_btn(191, PAD_Y + 60, 45, 32, "MAP", 2, rgb565(32, 72, 56), (pad_mask & 0x40u) != 0);
    }
}

/* ============================================================
 * Gameplay Logic: Collision, Doors, Weapons & Demon AI
 * ============================================================ */
static uint8_t is_solid_tile(int mx, int my) {
    if (mx < 0 || mx >= MAP_W || my < 0 || my >= MAP_H) return 1;
    uint8_t t = cur_map[my][mx];
    return (t >= 1 && t <= 5) ? 1 : 0;
}

static void try_open_nearby_doors(void) {
    int px = pl_x >> 8;
    int py = pl_y >> 8;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int nx = px + dx, ny = py + dy;
            if (nx >= 0 && nx < MAP_W && ny >= 0 && ny < MAP_H) {
                if (cur_map[ny][nx] == 5) {
                    cur_map[ny][nx] = 0; /* Slide blast door open! */
                    sfx_door();
                }
            }
        }
    }
}

static uint8_t near_exit_portal(void) {
    int px = pl_x >> 8;
    int py = pl_y >> 8;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int nx = px + dx, ny = py + dy;
            if (nx >= 0 && nx < MAP_W && ny >= 0 && ny < MAP_H) {
                if (cur_map[ny][nx] == 4) return 1;
            }
        }
    }
    return 0;
}

static void move_player(int32_t dx, int32_t dy) {
    const int32_t R = 56; /* Player collision radius */
    int32_t nx = pl_x + dx;
    if (!is_solid_tile((nx - R) >> 8, (pl_y - R) >> 8) &&
        !is_solid_tile((nx + R) >> 8, (pl_y - R) >> 8) &&
        !is_solid_tile((nx - R) >> 8, (pl_y + R) >> 8) &&
        !is_solid_tile((nx + R) >> 8, (pl_y + R) >> 8)) {
        pl_x = nx;
    }
    int32_t ny = pl_y + dy;
    if (!is_solid_tile((pl_x - R) >> 8, (ny - R) >> 8) &&
        !is_solid_tile((pl_x + R) >> 8, (ny - R) >> 8) &&
        !is_solid_tile((pl_x - R) >> 8, (ny + R) >> 8) &&
        !is_solid_tile((pl_x + R) >> 8, (ny + R) >> 8)) {
        pl_y = ny;
    }
}

/* Check line-of-sight from (x0,y0) to (x1,y1) */
static uint8_t has_los(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    for (int s = 1; s < 16; s++) {
        int32_t ix = x0 + ((x1 - x0) * s) / 16;
        int32_t iy = y0 + ((y1 - y0) * s) / 16;
        if (is_solid_tile(ix >> 8, iy >> 8)) return 0;
    }
    return 1;
}

static void fire_weapon(void) {
    if (gun_cd > 0) return;

    /* Auto-fallback to pistol if out of ammo */
    if (pl_weapon == 1 && pl_shells == 0)  pl_weapon = 0;
    if (pl_weapon == 2 && pl_bullets == 0) pl_weapon = 0;

    int dmg = 20;
    int spread_deg = 12; /* Cone half-width in 256-angle units */
    if (pl_weapon == 0) {
        gun_cd = 9;
        gun_flash = 3;
        dmg = 22;
        spread_deg = 10;
        sfx_pistol();
    } else if (pl_weapon == 1) {
        pl_shells--;
        gun_cd = 17;
        gun_flash = 4;
        dmg = 58; /* Devastating shotgun blast! */
        spread_deg = 22;
        sfx_shotgun();
    } else {
        pl_bullets--;
        gun_cd = 4;
        gun_flash = 2;
        dmg = 16;
        spread_deg = 14;
        sfx_chaingun();
    }

    /* Hitscan ray check against visible alive enemies */
    int32_t dir_x = cos256(pl_ang);
    int32_t dir_y = sin256(pl_ang);
    int best_idx = -1;
    int32_t best_dist = 0x7fffffff;

    for (int i = 0; i < MAX_ENTITIES; i++) {
        Entity *e = &ents[i];
        if (!e->active || e->kind > 2) continue;
        int32_t dx = e->x - pl_x;
        int32_t dy = e->y - pl_y;
        /* Forward projection & perpendicular offset */
        int32_t fwd  = (dx * dir_x + dy * dir_y) >> 8;
        int32_t side = (dx * (-dir_y) + dy * dir_x) >> 8;
        if (side < 0) side = -side;
        if (fwd < 20 || fwd > 1800) continue;

        /* Generous arcade hit cone scaled by distance */
        int32_t max_side = 55 + ((fwd * spread_deg) >> 6);
        if (side <= max_side && fwd < best_dist && has_los(pl_x, pl_y, e->x, e->y)) {
            best_dist = fwd;
            best_idx = i;
        }
    }

    if (best_idx >= 0) {
        Entity *e = &ents[best_idx];
        int actual_dmg = dmg;
        if (pl_weapon == 1 && best_dist > 700) actual_dmg = 34; /* Shotgun falloff */
        e->hp = (int16_t)(e->hp - actual_dmg);
        e->flash = 4;
        if (e->hp <= 0) {
            e->kind = 6; /* Corpse */
            total_kills++;
            total_score += 200;
            sfx_demon_die();
        } else {
            /* Knockback slightly */
            int32_t kx = e->x + ((dir_x * 26) >> 8);
            int32_t ky = e->y + ((dir_y * 26) >> 8);
            if (!is_solid_tile(kx >> 8, ky >> 8)) { e->x = kx; e->y = ky; }
            sfx_demon_hit();
        }
    }
}

static void update_world(void) {
    /* 1. Update Enemies & Pickups */
    for (int i = 0; i < MAX_ENTITIES; i++) {
        Entity *e = &ents[i];
        if (!e->active) continue;
        if (e->flash > 0) e->flash--;

        int32_t dx = pl_x - e->x;
        int32_t dy = pl_y - e->y;
        int32_t adx = (dx < 0) ? -dx : dx;
        int32_t ady = (dy < 0) ? -dy : dy;
        int32_t dist = (adx > ady) ? (adx + (ady >> 1)) : (ady + (adx >> 1));

        /* Pickups */
        if (e->kind == 4 || e->kind == 5) {
            if (dist < 130) {
                if (e->kind == 4 && pl_hp < 100) {
                    pl_hp += 30;
                    if (pl_hp > 100) pl_hp = 100;
                    e->active = 0;
                    pickup_flash = 6;
                    total_score += 50;
                    sfx_pickup();
                } else if (e->kind == 5) {
                    pl_shells += 10;
                    pl_bullets += 28;
                    e->active = 0;
                    pickup_flash = 6;
                    total_score += 50;
                    sfx_pickup();
                }
            }
            continue;
        }

        if (e->kind > 2) continue; /* Corpse */
        if (dist > 1700) continue; /* Sleep when far */

        uint8_t see = has_los(e->x, e->y, pl_x, pl_y);
        if (!see) continue;

        /* Move toward player */
        int32_t spd = (e->kind == 1) ? 14 : (e->kind == 2 ? 9 : 8);
        if (dist > 135) {
            int32_t vx = (dx * spd) / (dist + 1);
            int32_t vy = (dy * spd) / (dist + 1);
            if (!is_solid_tile((e->x + vx) >> 8, e->y >> 8)) e->x += vx;
            if (!is_solid_tile(e->x >> 8, (e->y + vy) >> 8)) e->y += vy;
        }

        /* Attack behavior */
        if (e->cd > 0) {
            e->cd--;
        } else {
            if (dist < 165) {
                /* Melee bite/claw */
                pl_hp -= (e->kind == 1) ? 14 : 10;
                hurt_flash = 6;
                sfx_player_hurt();
                e->cd = 28;
            } else if ((e->kind == 0 || e->kind == 2) && dist < 1350) {
                /* Shoot glowing hell fireball! */
                for (int p = 0; p < MAX_PROJ; p++) {
                    if (!projs[p].active) {
                        projs[p].active = 1;
                        projs[p].x = e->x;
                        projs[p].y = e->y;
                        int32_t pspd = (e->kind == 2) ? 28 : 22;
                        projs[p].vx = (dx * pspd) / (dist + 1);
                        projs[p].vy = (dy * pspd) / (dist + 1);
                        projs[p].life = 75;
                        break;
                    }
                }
                e->cd = (e->kind == 2) ? 42 : 52;
            }
        }
    }

    /* 2. Update Fireballs */
    for (int p = 0; p < MAX_PROJ; p++) {
        Fireball *f = &projs[p];
        if (!f->active) continue;
        f->x += f->vx;
        f->y += f->vy;
        if (f->life > 0) f->life--;
        if (f->life == 0 || is_solid_tile(f->x >> 8, f->y >> 8)) {
            f->active = 0;
            continue;
        }
        int32_t dx = pl_x - f->x; if (dx < 0) dx = -dx;
        int32_t dy = pl_y - f->y; if (dy < 0) dy = -dy;
        if (dx + dy < 110) {
            pl_hp -= 12;
            hurt_flash = 7;
            sfx_player_hurt();
            f->active = 0;
        }
    }
}

/* ============================================================
 * Title, Stage Clear, Victory & Death Screens
 * ============================================================ */
static void wait_any_tap(void) {
    audio_wait_ms(220);
    for (;;) {
        touch_poll();
        if (!tp_down && !side_key_plus() && !side_key_minus() && !side_key_mid()) break;
        audio_wait_ms(15);
    }
    for (;;) {
        wd_clear();
        rng_next();
        touch_poll();
        if (tp_down || side_key_plus() || side_key_minus() || side_key_mid()) break;
        audio_wait_ms(15);
    }
    for (;;) {
        touch_poll();
        if (!tp_down && !side_key_plus() && !side_key_minus() && !side_key_mid()) break;
        audio_wait_ms(15);
    }
}

static void show_title_screen(void) {
    bgm_active = 0;
    fill_rect(0, 0, LCD_W, LCD_H, rgb565(18, 6, 8));

    /* Fiery hell sky stripes */
    for (int y = 0; y < 110; y++) {
        uint8_t r = (uint8_t)(28 + y);
        uint8_t g = (uint8_t)(6 + (y >> 2));
        fill_rect(0, (uint16_t)y, LCD_W, 1, rgb565(r, g, 8));
    }

    draw_text(39, 18, "DOOM", 7, COL_GOLD, rgb565(58, 14, 8));
    draw_text(36, 66, "X09 3D", 5, COL_RED, rgb565(100, 24, 8));

    fill_rect(12, 114, 216, 118, rgb565(24, 14, 18));
    draw_frame(12, 114, 216, 118, COL_RED);
    draw_text(24, 126, "PAD OR DRAG TO", 2, COL_WHITE, rgb565(24, 14, 18));
    draw_text(24, 146, "MOVE AND AIM!",  2, COL_GOLD,  rgb565(24, 14, 18));
    draw_text(24, 168, "FIRE / GUN / MAP", 2, COL_CYAN, rgb565(24, 14, 18));
    draw_text(24, 188, "FIND GREEN EXIT!", 2, COL_GREEN, rgb565(24, 14, 18));
    draw_text(24, 210, tp_detected ? "TOUCH: READY!  " : "TOUCH: TAP WAKE",
              2, tp_detected ? COL_GREEN : COL_ORANGE, rgb565(24, 14, 18));

    fill_rect(26, 250, 188, 50, rgb565(175, 24, 28));
    draw_frame(26, 250, 188, 50, COL_GOLD);
    draw_text(54, 269, "TAP TO PLAY", 2, COL_WHITE, rgb565(175, 24, 28));

    sfx_shotgun();
    wait_any_tap();
}

static void show_intermission(uint8_t mode) {
    /* mode: 0=stage clear, 1=victory, 2=you died */
    bgm_active = 0;
    uint16_t bg = (mode == 2) ? rgb565(38, 6, 8) : rgb565(10, 22, 18);
    uint16_t bd = (mode == 2) ? COL_RED : COL_GREEN;
    fill_rect(18, 64, 204, 154, bg);
    draw_frame(18, 64, 204, 154, bd);
    draw_frame(19, 65, 202, 152, COL_GOLD);

    if (mode == 0) {
        draw_text(38, 80, "STAGE CLEAR", 2, COL_GREEN, bg);
        sfx_pickup();
    } else if (mode == 1) {
        draw_text(44, 80, "VICTORY!!", 3, COL_GOLD, bg);
        sfx_pickup();
    } else {
        draw_text(44, 80, "YOU DIED!", 3, COL_RED, bg);
        sfx_demon_die();
    }

    draw_text(34, 118, "KILLS", 2, COL_WHITE, bg);
    draw_number(128, 118, total_kills, 4, 2, COL_CYAN, bg);
    draw_text(34, 144, "SCORE", 2, COL_WHITE, bg);
    draw_number(116, 144, total_score, 6, 2, COL_GOLD, bg);

    fill_rect(38, 176, 164, 30, (mode == 2) ? rgb565(165, 25, 28) : rgb565(24, 138, 68));
    draw_frame(38, 176, 164, 30, COL_WHITE);
    draw_text(52, 186, (mode == 0) ? "NEXT LEVEL" : "TAP RETRY ", 2, COL_WHITE,
              (mode == 2) ? rgb565(165, 25, 28) : rgb565(24, 138, 68));

    wait_any_tap();
}

/* ============================================================
 * Main Entry
 * ============================================================ */
extern uint8_t __bss_start[];
extern uint8_t __bss_end[];

void entry_main(void) {
    __asm__ __volatile__("di");

    for (uint8_t *p = __bss_start; p < __bss_end; p++) {
        *p = 0;
    }

    uint32_t cnt = 0;
    __asm__ __volatile__("mfc0 %0, $9, 0" : "=r"(cnt));
    rng_state ^= (cnt | 1u);

    build_textures_and_sprites();
    lcd_init();
    input_init();
    audio_init();

    show_title_screen();

    for (;;) {
        pl_hp = 100;
        pl_weapon = 1; /* Start with Shotgun ready! */
        pl_shells = 20;
        pl_bullets = 50;
        total_kills = 0;
        total_score = 0;
        cur_level = 0;

        for (;;) {
            load_level(cur_level);
            draw_static_chrome();
            update_chrome(0);
            bgm_step = 0;
            bgm_step_cnt = 0;
            bgm_active = 1;

            const uint32_t FRAME_SAMPLES = 34u * 48u; /* ~29 FPS target */
            uint32_t next_frame_sample = g_audio_samples + FRAME_SAMPLES;
            uint8_t stage_won = 0;

            for (;;) {
                wd_clear();
                rng_next();
                frame_cnt++;

                /* 1. Touch & Physical Side Keys */
                touch_poll();

                uint8_t mute_tap = (tp_down && tp_y < TOP_H + 6 && tp_x >= 198);
                if (mute_tap && !prev_mute_tap) {
                    sound_enabled = !sound_enabled;
                    speaker_pa_set(sound_enabled);
                }
                prev_mute_tap = mute_tap;

                uint8_t pad_mask = 0;
                int32_t move_fwd = 0;
                int32_t turn_dir = 0;
                uint8_t want_fire = 0;

                if (tp_down && !mute_tap) {
                    if (tp_y >= PAD_Y) {
                        if (tp_x < 138) {
                            /* Analog-feel D-pad centered at (70, PAD_Y + 48) */
                            int dx = (int)tp_x - 70;
                            int dy = (int)tp_y - (PAD_Y + 48);
                            if (dy < -12) { move_fwd =  1; pad_mask |= 0x01u; }
                            if (dy >  12) { move_fwd = -1; pad_mask |= 0x02u; }
                            if (dx < -16) { turn_dir = -1; pad_mask |= 0x04u; }
                            if (dx >  16) { turn_dir =  1; pad_mask |= 0x08u; }
                        } else {
                            if (tp_y < PAD_Y + 58) {
                                want_fire = 1;
                                pad_mask |= 0x10u;
                            } else if (tp_x < 189) {
                                pad_mask |= 0x20u;
                            } else {
                                pad_mask |= 0x40u;
                            }
                        }
                        prev_view_drag = 0;
                    } else if (tp_y >= VIEW_Y && tp_y < STATUS_Y) {
                        /* Direct drag on 3D screen to look/turn smoothly! */
                        if (prev_view_drag) {
                            int ddx = (int)tp_x - prev_view_x;
                            pl_ang = (uint8_t)(pl_ang + (ddx >> 1));
                        }
                        prev_view_x = (int16_t)tp_x;
                        prev_view_drag = 1;
                    } else {
                        prev_view_drag = 0;
                    }
                } else {
                    prev_view_drag = 0;
                }

                /* Edge-triggered GUN & MAP buttons */
                uint8_t gun_tap = (pad_mask & 0x20u) != 0;
                uint8_t sm = side_key_minus();
                if ((gun_tap && !prev_gun_tap) || (sm && !prev_side_minus)) {
                    pl_weapon = (uint8_t)((pl_weapon + 1u) % 3u);
                    sfx_tone(640, 45);
                }
                prev_gun_tap = gun_tap;
                prev_side_minus = sm;

                uint8_t map_tap = (pad_mask & 0x40u) != 0;
                if (map_tap && !prev_map_tap) {
                    show_minimap = !show_minimap;
                    sfx_tone(520, 35);
                }
                prev_map_tap = map_tap;

                /* Side physical trigger keys (+ = forward, mid = FIRE!) */
                if (side_key_plus()) { move_fwd = 1; pad_mask |= 0x01u; }
                if (side_key_mid())  { want_fire = 1; pad_mask |= 0x10u; }

                /* 2. Apply Player Movement & Turning */
                if (turn_dir != 0) {
                    pl_ang = (uint8_t)(pl_ang + (turn_dir * 4));
                }
                if (move_fwd != 0) {
                    int32_t spd = (move_fwd > 0) ? 26 : -18;
                    move_player((cos256(pl_ang) * spd) >> 8, (sin256(pl_ang) * spd) >> 8);
                    walk_phase = (uint8_t)(walk_phase + 14u);
                }

                try_open_nearby_doors();

                /* 3. Firing & Timers */
                if (gun_cd > 0) gun_cd--;
                if (gun_flash > 0) gun_flash--;
                if (hurt_flash > 0) hurt_flash--;
                if (pickup_flash > 0) pickup_flash--;

                if (want_fire) fire_weapon();

                /* 4. Update Demons, Fireballs & Pickups */
                update_world();

                /* 5. Render 3D Scene & Update Status Bar / Gamepad */
                render_3d_scene();
                touch_poll();
                update_chrome(pad_mask);

                /* 6. Check Death or Exit Portal Reached */
                if (pl_hp <= 0) {
                    show_intermission(2);
                    break;
                }
                if (near_exit_portal()) {
                    total_score += 500;
                    stage_won = 1;
                    break;
                }

                /* 7. Hardware Audio-Clock Pacing */
                uint32_t guard = 60000;
                while ((int32_t)(g_audio_samples - next_frame_sample) < 0 && guard--) {
                    wd_clear();
                    audio_pump();
                }
                next_frame_sample = g_audio_samples + FRAME_SAMPLES;
            }

            if (stage_won) {
                if (cur_level < 2) {
                    show_intermission(0);
                    cur_level++;
                    pl_hp += 25;
                    if (pl_hp > 100) pl_hp = 100;
                    pl_shells += 8;
                    pl_bullets += 20;
                } else {
                    show_intermission(1);
                    break; /* Restart campaign from E1M1 */
                }
            } else {
                break; /* Dead -> restart campaign */
            }
        }
    }
}
