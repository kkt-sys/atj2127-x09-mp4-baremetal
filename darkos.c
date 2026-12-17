/*
 * =========================================================================
 *  CYBER-X09 DARK OS — Bare-Metal MIPS32 "Dimensional Strike" Firmware
 *  Target: Actions ATJ2127 (X09 / XLX-27530) — 100% In-SRAM, Zero Flash Risk
 * =========================================================================
 *  4 Integrated Shock Modes in ONE Single Bare-Metal Image:
 *   [0] DECOY MP4 TRAP -> Fake stock MP4 menu; touching ANY icon triggers
 *       violent VHS glitch, hardware PWM backlight strobe, real chip RAM/ROM
 *       hex breach dump, klaxon alarm, and hands control to THE EYE!
 *   [1] THE EYE        -> Giant bloodshot 3D living eye that smoothly tracks
 *       your finger anywhere on screen; poking the pupil triggers rage scream
 *       & violent hardware backlight strobe!
 *   [2] BACKROOMS 3D   -> First-person textured 3D horror maze with radial
 *       flashlight beam, flickering PWM backlight, VHS tape overlay, stalking
 *       "Smiler" entity with proximity heartbeat + VHS glitch + FULLSCREEN
 *       JUMPSCARE!
 *   [3] 3D ENGINE      -> Real 3D polygon pipeline (3D rotation matrices,
 *       backface culling, flat lighting, triangle rasterizer + wireframe +
 *       3D hyper-tunnel) with 360-deg touch-drag inertia & live FPS/MIPS HUD!
 *   [+] CYBERDECK OS   -> Matrix rain launcher with live hardware telemetry.
 * =========================================================================
 */

#include <stdint.h>
#include <stddef.h>

#define MEM4(addr) (*(volatile uint32_t *)(addr))
#define MEM1(addr) (*(volatile uint8_t *)(addr))

#define LCD_W       240
#define LCD_H       320

/* Shared 120x160 RGB565 framebuffer (stretched 2x horizontally -> 240x160) */
#define FB_W        120
#define FB_H        160

/* ============================================================
 * Color Helpers
 * ============================================================ */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xf8u) << 8) | ((g & 0xfcu) << 3) | (b >> 3));
}

/* Fast RGB565 brightness scale: br in 0..8 (0=black, 8=100%) */
static __attribute__((noinline)) uint16_t scale565(uint16_t c, uint8_t br) {
    if (br >= 8) return c;
    if (br == 0) return 0;
    uint32_t r = ((c >> 11) & 0x1fu) * br;
    uint32_t g = ((c >> 5)  & 0x3fu) * br;
    uint32_t b = ( c        & 0x1fu) * br;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 3) << 5) | (b >> 3));
}

#define COL_BLACK       0x0000u
#define COL_WHITE       0xffffu
#define COL_RED         0xf800u
#define COL_CRIMSON     0xc000u
#define COL_DARK_RED    0x6000u
#define COL_GREEN       0x07e0u
#define COL_NEON_GRN    0x2fe8u
#define COL_DARK_GRN    0x0320u
#define COL_CYAN        0x07ffu
#define COL_MAGENTA     0xf81fu
#define COL_YELLOW      0xffe0u
#define COL_GOLD        0xfe40u
#define COL_ORANGE      0xfbe0u
#define COL_BLUE        0x1b5fu
#define COL_SLATE       0x2966u
#define COL_GRAY        0x7befu

/* ============================================================
 * Watchdog, RNG & Raw Delays
 * ============================================================ */
static uint32_t rng_state = 0x66602127u;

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
    while (n--) __asm__ __volatile__("");
}

static void delay_ms_raw(uint32_t ms) {
    while (ms--) {
        wd_clear();
        delay_loops(8000);
    }
}

/* ============================================================
 * Multi-Mode Horror & Cyber 48 kHz Zero-Blocking Audio Engine
 * ============================================================ */
static uint8_t  sound_enabled = 1;
static uint8_t  audio_ready = 0;
static uint32_t g_audio_samples = 0;
static uint8_t  dac_ch = 0;
static int32_t  dac_cur_s = 0;

/* Ambient audio modes:
 * 0 = silent
 * 1 = cyberdeck synth ambient
 * 2 = horror heartbeat + proximity tension drone (Backrooms / Eye)
 * 3 = klaxon breach siren
 * 4 = 3D engine high-tech synthwave arpeggio
 */
static uint8_t  amb_mode = 0;
static uint8_t  horror_proximity = 0; /* 0..255: higher = faster heartbeat + violin shriek */
static uint32_t amb_timer = 0;
static uint32_t amb_p1 = 0;
static uint32_t amb_p2 = 0;
static uint8_t  amb_step = 0;
static uint32_t amb_hb_phase = 0;
static uint32_t amb_hb_env = 0;

/* Foreground one-shot SFX:
 * 1=tone, 2=sweep, 3=glitch_screech, 4=jumpscare_scream, 5=flash_boom
 */
static uint8_t  sfx_type = 0;
static uint32_t sfx_p1 = 0;
static uint32_t sfx_p2 = 0;
static uint32_t sfx_inc = 0;
static int32_t  sfx_delta = 0;
static uint32_t sfx_rem = 0;
static uint32_t sfx_total = 1;
static uint32_t sfx_lfsr = 0xDEAFu;

#define FREQ_TO_INC(hz) ((uint32_t)(hz) * 89478u)

static const uint16_t CYBER_ARP[16] = {
    220, 262, 330, 440,  196, 247, 294, 392,
    175, 220, 262, 349,  165, 196, 247, 330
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

    /* ---- Ambient Generator ---- */
    if (amb_mode == 1) {
        /* Dark eerie cyber hum */
        amb_p1 += FREQ_TO_INC(55);
        amb_p2 += FREQ_TO_INC(82);
        int32_t s1 = (int32_t)(amb_p1 >> 25) - 64;
        int32_t s2 = (amb_p2 & 0x80000000u) ? 45 : -45;
        mix += (s1 + s2) * 14;
    } else if (amb_mode == 2) {
        /* HORROR MODE: Dynamic LUB-DUB Heartbeat + Eerie High Violin Tension Drone */
        uint32_t hb_period = 44000u - ((uint32_t)horror_proximity * 115u); /* 0.9s -> 0.3s */
        if (++amb_timer >= hb_period) {
            amb_timer = 0;
            amb_hb_env = 4600; /* LUB */
        } else if (amb_timer == (hb_period >> 2)) {
            amb_hb_env = 3400; /* DUB */
        }
        if (amb_hb_env > 0) {
            amb_hb_env--;
            amb_hb_phase += FREQ_TO_INC(52 + (amb_hb_env >> 7));
            int32_t beat = (amb_hb_phase & 0x80000000u) ? (int32_t)amb_hb_env : -(int32_t)amb_hb_env;
            mix += beat + (beat >> 1);
        }
        /* Dread tension violin screech as entity gets close */
        if (horror_proximity > 45) {
            uint32_t vol = (uint32_t)(horror_proximity - 45) * 18u;
            amb_p1 += FREQ_TO_INC(620 + (horror_proximity << 1));
            amb_p2 += FREQ_TO_INC(657 + (horror_proximity << 1)); /* Dissonant tritone! */
            int32_t d1 = (amb_p1 & 0x80000000u) ? (int32_t)vol : -(int32_t)vol;
            int32_t d2 = (amb_p2 & 0x80000000u) ? (int32_t)vol : -(int32_t)vol;
            mix += (d1 + d2) >> 1;
        }
    } else if (amb_mode == 3) {
        /* Urgent Breach Klaxon Siren */
        if (++amb_timer >= 14000u) amb_timer = 0;
        uint32_t hz = (amb_timer < 7000u) ? (520u + (amb_timer >> 4)) : 960u;
        amb_p1 += FREQ_TO_INC(hz);
        if (amb_timer < 11000u) {
            mix += (amb_p1 & 0x80000000u) ? 5200 : -5200;
        }
    } else if (amb_mode == 4) {
        /* 3D Engine Sleek Synthwave Arpeggio */
        if (++amb_timer >= 5200u) {
            amb_timer = 0;
            amb_step = (uint8_t)((amb_step + 1u) & 15u);
        }
        amb_p1 += FREQ_TO_INC(CYBER_ARP[amb_step]);
        amb_p2 += FREQ_TO_INC(CYBER_ARP[amb_step] >> 1);
        if (amb_timer < 3800u) {
            int32_t env = (int32_t)(3800u - amb_timer) >> 1;
            mix += (amb_p1 & 0x80000000u) ? env : -env;
            mix += (amb_p2 & 0x80000000u) ? (env >> 1) : -(env >> 1);
        }
    }

    /* ---- Foreground SFX ---- */
    if (sfx_rem > 0) {
        sfx_rem--;
        if (sfx_type == 1) {
            sfx_p1 += sfx_inc;
            int32_t env = (int32_t)((sfx_rem * 6800u) / sfx_total);
            mix += (sfx_p1 & 0x80000000u) ? env : -env;
        } else if (sfx_type == 2) {
            sfx_p1 += sfx_inc;
            int32_t ni = (int32_t)sfx_inc + sfx_delta;
            if (ni > 2500000) sfx_inc = (uint32_t)ni;
            int32_t env = (int32_t)((sfx_rem * 7200u) / sfx_total);
            mix += (sfx_p1 & 0x80000000u) ? env : -env;
        } else if (sfx_type == 3) {
            /* Brutal Glitch / VHS Tape Static Screech */
            if ((sfx_rem & 1u) == 0) {
                uint32_t bit = ((sfx_lfsr >> 0) ^ (sfx_lfsr >> 2) ^ (sfx_lfsr >> 3) ^ (sfx_lfsr >> 5)) & 1u;
                sfx_lfsr = (sfx_lfsr >> 1) | (bit << 15);
            }
            sfx_p1 += FREQ_TO_INC(180 + ((sfx_rem >> 5) & 511u) * 3u);
            int32_t n = (sfx_lfsr & 1u) ? 7000 : -7000;
            int32_t b = (sfx_p1 & 0x80000000u) ? 4500 : -4500;
            mix += n + b;
        } else if (sfx_type == 4) {
            /* MAXIMUM TERRIFYING JUMPSCARE SHRIEK (Dissonant FM + Harsh Noise) */
            if ((sfx_rem & 1u) == 0) {
                uint32_t bit = ((sfx_lfsr >> 0) ^ (sfx_lfsr >> 2) ^ (sfx_lfsr >> 3) ^ (sfx_lfsr >> 5)) & 1u;
                sfx_lfsr = (sfx_lfsr >> 1) | (bit << 15);
            }
            uint32_t mod = (sfx_rem & 256u) ? 1680u : 1240u;
            sfx_p1 += FREQ_TO_INC(mod);
            sfx_p2 += FREQ_TO_INC(mod + 113u);
            int32_t env = (int32_t)((sfx_rem * 11500u) / sfx_total);
            int32_t sc = ((sfx_p1 & 0x80000000u) ? env : -env)
                       + ((sfx_p2 & 0x80000000u) ? (env >> 1) : -(env >> 1))
                       + ((sfx_lfsr & 1u) ? (env >> 1) : -(env >> 1));
            mix += sc;
        } else if (sfx_type == 5) {
            /* Flashlight Overdrive Emp Blast */
            sfx_p1 += sfx_inc;
            if (sfx_inc > 4000000u) sfx_inc -= 6500u;
            int32_t env = (int32_t)((sfx_rem * 8500u) / sfx_total);
            mix += (sfx_p1 & 0x80000000u) ? env : -env;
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

static void sfx_tone(uint32_t hz, uint32_t ms) {
    sfx_type = 1; sfx_inc = FREQ_TO_INC(hz);
    sfx_total = ms * 48u; if (sfx_total < 48u) sfx_total = 48u;
    sfx_rem = sfx_total;
}
static void sfx_sweep(uint32_t hz, int32_t delta, uint32_t ms) {
    sfx_type = 2; sfx_inc = FREQ_TO_INC(hz); sfx_delta = delta;
    sfx_total = ms * 48u; if (sfx_total < 48u) sfx_total = 48u;
    sfx_rem = sfx_total;
}
static void sfx_glitch(uint32_t ms) {
    sfx_type = 3; sfx_total = ms * 48u; sfx_rem = sfx_total;
}
static void sfx_jumpscare(uint32_t ms) {
    sfx_type = 4; sfx_total = ms * 48u; sfx_rem = sfx_total;
}
static void sfx_flash_emp(void) {
    sfx_type = 5; sfx_inc = FREQ_TO_INC(1650);
    sfx_total = 11000; sfx_rem = 11000;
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
    MEM4(0xc0050010) = (MEM4(0xc0050010) & 0xffc0ffffu) | (42u << 16);

    MEM4(0xc0050018) = (MEM4(0xc0050018) & ~0x3fu) | 0x3fu;
    MEM4(0xc0050000) = 0x00000003u;
    MEM4(0xc0050004) = (MEM4(0xc0050004) & 0xf00ffff0u) | 0x8bc00001u;

    speaker_pa_set(1);
    delay_ms_raw(15);

    audio_ready = 1;
    audio_pump();
}

/* ============================================================
 * LCD Driver + Hardware PWM Backlight Strobe + Shared 120x160 FB
 * ============================================================ */
static uint16_t fb[FB_H][FB_W]; /* 38,400 bytes shared across all 4 modes */
static uint16_t zbuf[FB_W];

static inline void backlight_set(uint8_t level) {
    /* Hardware PWM brightness level 0..15 for real-world strobe & horror flicker! */
    MEM4(0xc0090028) = (MEM4(0xc0090028) & ~0x0fu) | (level & 0x0fu);
}

static void backlight_init(uint8_t level) {
    MEM4(0xc0000008) |= 0x00010000u;
    MEM4(0xc0000000) |= 0x00001000u;
    MEM4(0xc0000028) |= 1u;
    MEM4(0xc0000028) = (MEM4(0xc0000028) & ~0x1feu) | 0x1eu;
    MEM4(0xc0090028) |= 0x10u;
    delay_ms_raw(15);
    MEM4(0xc0090000) &= ~0x00010000u;
    MEM4(0xc0090030) = (MEM4(0xc0090030) & ~7u) | 4u;
    backlight_set(level);
}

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

/* Flush 120x160 FB stretched 2x horizontally -> 240x160 at y_start */
static void flush_fb_2x1(uint16_t y_start) {
    lcd_set_window(0, y_start, LCD_W - 1, (uint16_t)(y_start + FB_H - 1));
    for (int y = 0; y < FB_H; y++) {
        const uint16_t *row = fb[y];
        for (int x = 0; x < FB_W; x++) {
            if ((x & 0x1fu) == 0) audio_pump();
            uint16_t c = row[x];
            uint8_t hi = (uint8_t)(c >> 8);
            uint8_t lo = (uint8_t)(c & 0xffu);
            MEM4(0xc00d0010) = hi; MEM4(0xc00d0010) = lo;
            MEM4(0xc00d0010) = hi; MEM4(0xc00d0010) = lo;
        }
        if ((y & 15) == 0) wd_clear();
    }
}

/* Flush 120x160 FB stretched 2x2 -> FULLSCREEN 240x320! (Great for Eye, Glitch, Jumpscare!) */
static void flush_fb_fullscreen(void) {
    lcd_set_window(0, 0, LCD_W - 1, LCD_H - 1);
    for (int y = 0; y < FB_H; y++) {
        const uint16_t *row = fb[y];
        for (int dup = 0; dup < 2; dup++) {
            for (int x = 0; x < FB_W; x++) {
                if ((x & 0x1fu) == 0) audio_pump();
                uint16_t c = row[x];
                uint8_t hi = (uint8_t)(c >> 8);
                uint8_t lo = (uint8_t)(c & 0xffu);
                MEM4(0xc00d0010) = hi; MEM4(0xc00d0010) = lo;
                MEM4(0xc00d0010) = hi; MEM4(0xc00d0010) = lo;
            }
        }
        if ((y & 7) == 0) wd_clear();
    }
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
    backlight_init(12);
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
    MEM4(inen) &= ~mask; MEM4(outen) |= mask; MEM4(dat) |= mask;
}
static void pin_out_low(uint32_t inen, uint32_t outen, uint32_t dat, uint32_t mask) {
    MEM4(inen) &= ~mask; MEM4(outen) |= mask; MEM4(dat) &= ~mask;
}
static void pin_in_mode(uint32_t inen, uint32_t outen, uint32_t mask) {
    MEM4(outen) &= ~mask; MEM4(inen) |= mask;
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

static void i2c_start(void) { sda_high(); scl_high(); i2c_delay(); sda_low(); i2c_delay(); scl_low(); i2c_delay(); }
static void i2c_stop(void)  { sda_low(); i2c_delay(); scl_high(); i2c_delay(); sda_high(); i2c_delay(); }

static uint8_t i2c_write_byte(uint8_t b) {
    for (int i = 0; i < 8; i++) {
        if (b & 0x80) sda_high(); else sda_low();
        i2c_delay(); scl_high(); i2c_delay(); scl_low(); i2c_delay();
        b <<= 1;
    }
    sda_in(); i2c_delay(); scl_high(); i2c_delay();
    uint8_t ack = (sda_read() == 0);
    scl_low(); i2c_delay();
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
        scl_low(); i2c_delay();
    }
    if (send_ack) sda_low(); else sda_high();
    i2c_delay(); scl_high(); i2c_delay(); scl_low(); i2c_delay();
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
    for (int i = 0; i < len; i++) buf[i] = i2c_read_byte(i < (len - 1));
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
static uint8_t  tp_miss = 0;
static uint16_t tp_x = 120;
static uint16_t tp_y = 160;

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
        tp_x = x; tp_y = y;
        tp_down = 1; tp_miss = 0;
    } else if (tp_down) {
        if (++tp_miss >= 3) { tp_down = 0; tp_miss = 0; }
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
    for (int a = 0; a < 4 && !tp_detected; a++) {
        tp_pin_swap = (uint8_t)(a & 1);
        scl_high(); sda_high();
        delay_ms_raw(4);
        if (touch_probe_current_pins()) break;
        delay_ms_raw(12);
    }
    delay_ms_raw(15);
    idle_pwr_bit = MEM4(0xc0020054) & 0x80000000u;
}

static uint8_t side_plus(void)  { return (MEM1(0xc002003c) & 0x3fu) < 0x06u; }
static uint8_t side_minus(void) { uint8_t v = MEM1(0xc002003c) & 0x3fu; return (v >= 0x06u && v < 0x10u); }
static uint8_t side_mid(void)   { return (MEM4(0xc0020054) & 0x80000000u) != idle_pwr_bit; }

static void wait_touch_release(void) {
    for (;;) {
        touch_poll();
        if (!tp_down && !side_plus() && !side_minus() && !side_mid()) break;
        audio_wait_ms(15);
    }
}

/* ============================================================
 * Compact 5x5 Pixel Font (LCD & Framebuffer variants)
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
        case 'Q': return 0x0e8c66du;
        case 'R': return 0x1e8fa51u;
        case 'S': return 0x0f8383eu;
        case 'T': return 0x1f21084u;
        case 'U': return 0x118c62eu;
        case 'V': return 0x118c544u;
        case 'W': return 0x118d771u;
        case 'X': return 0x1151151u;
        case 'Y': return 0x1151084u;
        case 'Z': return 0x1f0c41fu;
        case '!': return 0x0421004u;
        case ':': return 0x0020080u;
        case '.': return 0x0000004u;
        case '+': return 0x0023880u;
        case '-': return 0x0003800u;
        case '/': return 0x0111110u;
        case '<': return 0x0222082u;
        case '>': return 0x0820888u;
        case '^': return 0x0454400u;
        case 'v': return 0x0044544u;
        case '[': return 0x0e4210eu;
        case ']': return 0x0e1084eu;
        case '\'': return 0x0420000u;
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

static void draw_hex32(uint16_t x, uint16_t y, uint32_t val, uint16_t sc, uint16_t fg, uint16_t bg) {
    static const char HEX[17] = "0123456789ABCDEF";
    char buf[9];
    for (int i = 7; i >= 0; i--) { buf[i] = HEX[val & 0xfu]; val >>= 4; }
    buf[8] = '\0';
    draw_text(x, y, buf, sc, fg, bg);
}

static void draw_num(uint16_t x, uint16_t y, uint32_t val, int digits, uint16_t sc, uint16_t fg, uint16_t bg) {
    char buf[10];
    if (digits > 8) digits = 8;
    buf[digits] = '\0';
    for (int i = digits - 1; i >= 0; i--) {
        buf[i] = (char)('0' + (val % 10));
        val /= 10;
    }
    draw_text(x, y, buf, sc, fg, bg);
}

/* Framebuffer primitives (120x160) */
static __attribute__((noinline)) void fb_clear(uint16_t col) {
    for (int y = 0; y < FB_H; y++) {
        uint16_t *r = fb[y];
        for (int x = 0; x < FB_W; x++) r[x] = col;
    }
}

static __attribute__((noinline)) void fb_rect(int x, int y, int w, int h, uint16_t col) {
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > FB_W) x1 = FB_W;
    if (y1 > FB_H) y1 = FB_H;
    for (int py = y; py < y1; py++) {
        uint16_t *r = fb[py];
        for (int px = x; px < x1; px++) r[px] = col;
    }
}

static void fb_text(int x, int y, const char *s, uint16_t fg) {
    int cx = x;
    while (*s) {
        uint32_t bits = glyph5x5(*s++);
        for (int r = 0; r < 5; r++) {
            int py = y + r;
            if (py < 0 || py >= FB_H) continue;
            for (int c = 0; c < 5; c++) {
                int px = cx + c;
                if (px >= 0 && px < FB_W && (bits & (1u << (24 - (r * 5 + c))))) {
                    fb[py][px] = fg;
                }
            }
        }
        cx += 6;
    }
}

static __attribute__((noinline)) void fb_line(int x0, int y0, int x1, int y1, uint16_t col) {
    int dx = x1 - x0; if (dx < 0) dx = -dx;
    int dy = y1 - y0; if (dy < 0) dy = -dy;
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;
    for (int step = 0; step < 300; step++) {
        if (x0 >= 0 && x0 < FB_W && y0 >= 0 && y0 < FB_H) fb[y0][x0] = col;
        if (x0 == x1 && y0 == y1) break;
        int e2 = err << 1;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
    }
}

/* ============================================================
 * Fixed-Point Math (256-Step Sine Table)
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
 * Top Mode Switcher Enum
 * ============================================================ */
enum {
    MODE_DECOY      = 0,
    MODE_LAUNCHER   = 1,
    MODE_THE_EYE    = 2,
    MODE_BACKROOMS  = 3,
    MODE_3D_ENGINE  = 4
};

/* ============================================================
 * MODE 0: DECOY STOCK MP4 TRAP + VIOLENT HIJACK SEQUENCE!
 * ============================================================ */
static void play_hijack_sequence(void) {
    /* Phase 1: Violent VHS screen tear & hardware PWM backlight strobe! */
    amb_mode = 0;
    sfx_glitch(950);

    for (int f = 0; f < 16; f++) {
        wd_clear();
        /* Randomize hardware backlight strobe! */
        backlight_set((f & 1) ? 15 : 1);

        /* Corrupt random horizontal bands across LCD */
        for (int b = 0; b < 6; b++) {
            uint16_t y = (uint16_t)(rng_next() % (LCD_H - 18));
            uint16_t h = (uint16_t)(4 + (rng_next() % 18));
            uint16_t c = (b & 1) ? ((f & 2) ? COL_RED : COL_CYAN)
                                 : ((rng_next() & 1u) ? COL_WHITE : COL_BLACK);
            fill_rect(0, y, LCD_W, h, c);
        }
        if (f == 5)  draw_text(22, 130, "FATAL ERROR!", 3, COL_WHITE, COL_RED);
        if (f == 10) draw_text(14, 155, "MEM CORRUPT",  3, COL_YELLOW, COL_BLACK);
        audio_wait_ms(45);
    }

    /* Phase 2: Crimson KERNEL BREACH + Live Dump of REAL ATJ2127 SRAM/ROM Memory! */
    backlight_set(14);
    amb_mode = 3; /* Klaxon breach alarm! */
    fill_rect(0, 0, LCD_W, LCD_H, rgb565(32, 0, 4));
    fill_rect(0, 0, LCD_W, 38, COL_RED);
    draw_text(18, 12, "KERNEL BREACH!", 2, COL_WHITE, COL_RED);
    draw_frame(4, 42, LCD_W - 8, 224, COL_RED);
    draw_text(14, 50, "ATJ2127 ROOT HIJACK", 1, COL_YELLOW, rgb565(32, 0, 4));
    draw_text(14, 62, "DUMPING LIVE RAM:",   1, COL_ORANGE, rgb565(32, 0, 4));

    uint32_t dump_addr = 0xbfc20000u;
    for (int step = 0; step < 18; step++) {
        wd_clear();
        backlight_set((step & 2) ? 15 : 6);
        uint16_t ry = (uint16_t)(78 + (step % 11) * 16);
        fill_rect(10, ry, 220, 14, rgb565(32, 0, 4));
        draw_hex32(12, ry + 2, dump_addr, 1, COL_GOLD, rgb565(32, 0, 4));
        draw_text(64, ry + 2, ":", 1, COL_RED, rgb565(32, 0, 4));
        uint32_t w1 = MEM4(dump_addr);
        uint32_t w2 = MEM4(dump_addr + 4u);
        draw_hex32(74,  ry + 2, w1, 1, COL_WHITE, rgb565(32, 0, 4));
        draw_hex32(130, ry + 2, w2, 1, COL_CYAN,  rgb565(32, 0, 4));
        dump_addr += 16u;

        /* Bottom breach progress bar */
        uint16_t pw = (uint16_t)((step + 1) * 12);
        fill_rect(12, 276, 216, 24, rgb565(18, 4, 6));
        fill_rect(14, 278, pw, 20, COL_RED);
        draw_frame(12, 276, 216, 24, COL_WHITE);
        draw_text(44, 283, "OVERRIDING...", 2, COL_WHITE, (pw > 100) ? COL_RED : rgb565(18, 4, 6));

        audio_wait_ms(85);
    }

    /* Phase 3: Sudden Pitch-Black Silence -> Eerie Red Warning */
    amb_mode = 0;
    backlight_set(0);
    fill_rect(0, 0, LCD_W, LCD_H, COL_BLACK);
    audio_wait_ms(450);

    backlight_set(4);
    sfx_tone(120, 90);
    draw_text(22, 118, "SYSTEM", 4, COL_RED, COL_BLACK);
    audio_wait_ms(420);
    backlight_set(8);
    sfx_tone(95, 120);
    draw_text(10, 152, "HIJACKED", 4, COL_RED, COL_BLACK);
    audio_wait_ms(600);
    backlight_set(13);
    sfx_sweep(190, -1200, 350);
    draw_text(32, 210, "IT SEES YOU...", 2, COL_WHITE, COL_BLACK);
    audio_wait_ms(900);
}

static uint8_t run_decoy_trap(void) {
    amb_mode = 0;
    backlight_set(11);

    /* Innocent retro stock MP4 player desktop UI */
    fill_rect(0, 0, LCD_W, LCD_H, rgb565(16, 24, 42));
    /* Top status bar */
    fill_rect(0, 0, LCD_W, 28, rgb565(28, 52, 92));
    draw_text(8, 8, "12:00", 2, COL_WHITE, rgb565(28, 52, 92));
    draw_text(98, 8, "MP4", 2, rgb565(150, 210, 255), rgb565(28, 52, 92));
    /* Fake battery icon */
    draw_frame(198, 7, 32, 14, COL_WHITE);
    fill_rect(230, 10, 3, 8, COL_WHITE);
    fill_rect(200, 9, 24, 10, COL_GREEN);

    /* 4 Innocent App Tiles */
    static const char *T_LBL[4] = { "MUSIC", "EBOOK", "PHOTO", "SETUP" };
    static const uint16_t T_COL[4] = {
        0x1b5fu, /* Blue */
        0x1d48u, /* Green */
        0xeaa2u, /* Orange */
        0x79f8u  /* Purple */
    };
    for (int i = 0; i < 4; i++) {
        uint16_t x = (uint16_t)(16 + (i & 1) * 108);
        uint16_t y = (uint16_t)(52 + (i >> 1) * 108);
        fill_rect(x, y, 98, 92, T_COL[i]);
        draw_frame(x, y, 98, 92, COL_WHITE);
        /* Simple center icon graphic */
        fill_rect((uint16_t)(x + 34), (uint16_t)(y + 18), 30, 30, rgb565(255, 255, 255));
        fill_rect((uint16_t)(x + 40), (uint16_t)(y + 24), 18, 18, T_COL[i]);
        draw_text((uint16_t)(x + 19), (uint16_t)(y + 62), T_LBL[i], 2, COL_WHITE, T_COL[i]);
    }

    draw_text(28, 286, "X09 PLAYER V1.0", 2, rgb565(130, 155, 195), rgb565(16, 24, 42));

    wait_touch_release();

    for (;;) {
        wd_clear();
        rng_next();
        touch_poll();

        /* Secret shortcut for the owner: press side middle key -> go directly to DARK OS Launcher */
        if (side_mid()) {
            sfx_tone(900, 50);
            wait_touch_release();
            return MODE_LAUNCHER;
        }

        /* Victim taps ANYWHERE on the fake MP4 screen -> UNLEASH HIJACK! */
        if (tp_down || side_plus() || side_minus()) {
            /* Brief fake click beep, then total chaos */
            sfx_tone(1200, 35);
            audio_wait_ms(120);
            play_hijack_sequence();
            return MODE_THE_EYE;
        }
        audio_wait_ms(18);
    }
}

/* ============================================================
 * MODE 1: CYBERDECK OS LAUNCHER (Live Matrix Digital Rain!)
 * ============================================================ */
static uint8_t m_drop_y[30];
static uint8_t m_drop_spd[30];

static uint8_t run_launcher(void) {
    backlight_set(12);
    amb_mode = 1;
    horror_proximity = 0;

    for (int i = 0; i < 30; i++) {
        m_drop_y[i]   = (uint8_t)(rng_next() % 160);
        m_drop_spd[i] = (uint8_t)(2 + (rng_next() & 3u));
    }

    /* Read real MIPS32 CP0 PRId register for authentic cyber telemetry! */
    uint32_t prid = 0;
    __asm__ __volatile__("mfc0 %0, $15, 0" : "=r"(prid));

    wait_touch_release();

    /* Draw static lower button deck once; top 160px runs live 30FPS Matrix Rain! */
    fill_rect(0, 0, LCD_W, LCD_H, COL_BLACK);

    /* Bottom 4 Cyber Mode Cards (y = 148 .. 319) */
    static const char *M_TITLE[4] = {
        "1: THE EYE",
        "2: BACKROOMS 3D",
        "3: 3D ENGINE",
        "4: DECOY TRAP"
    };
    static const char *M_SUB[4] = {
        "LIVING HORROR EYE",
        "FLASHLIGHT + JUMPSCARE",
        "REAL 3D POLYGONS",
        "PRANK STOCK MP4 UI"
    };
    static const uint16_t M_COL[4] = {
        COL_RED,
        COL_ORANGE,
        COL_CYAN,
        COL_NEON_GRN
    };

    for (int i = 0; i < 4; i++) {
        uint16_t y = (uint16_t)(146 + i * 42);
        fill_rect(8, y, 224, 37, rgb565(10, 16, 22));
        draw_frame(8, y, 224, 37, M_COL[i]);
        fill_rect(10, (uint16_t)(y + 2), 4, 33, M_COL[i]);
        draw_text(20, (uint16_t)(y + 5),  M_TITLE[i], 2, M_COL[i], rgb565(10, 16, 22));
        draw_text(20, (uint16_t)(y + 22), M_SUB[i],   1, rgb565(175, 195, 205), rgb565(10, 16, 22));
    }

    for (;;) {
        wd_clear();
        rng_next();
        touch_poll();

        /* Render live Matrix Digital Rain in top banner (120x72 -> stretched 240x144) */
        for (int y = 0; y < 72; y++) {
            uint16_t *r = fb[y];
            for (int x = 0; x < FB_W; x++) {
                /* Gentle trail fade */
                r[x] = (r[x] >> 1) & 0x7befu;
            }
        }
        for (int i = 0; i < 30; i++) {
            int x = i * 4 + 1;
            int y = (int)m_drop_y[i];
            if (y < 70) {
                fb_rect(x, y, 2, 3, COL_WHITE);
                if (y >= 4)  fb_rect(x, y - 4,  2, 4, COL_NEON_GRN);
                if (y >= 10) fb_rect(x, y - 10, 2, 6, rgb565(0, 140, 35));
            }
            m_drop_y[i] = (uint8_t)(m_drop_y[i] + m_drop_spd[i]);
            if (m_drop_y[i] >= 84) {
                m_drop_y[i] = 0;
                m_drop_spd[i] = (uint8_t)(2 + (rng_next() & 3u));
            }
        }

        /* Cyber OS Banner overlay inside Matrix Rain */
        fb_rect(6, 8, 108, 56, rgb565(4, 14, 10));
        /* Glowing green border */
        fb_rect(6, 8, 108, 1, COL_NEON_GRN);
        fb_rect(6, 63, 108, 1, COL_NEON_GRN);
        fb_rect(6, 8, 1, 56, COL_NEON_GRN);
        fb_rect(113, 8, 1, 56, COL_NEON_GRN);

        fb_text(14, 14, "CYBER-X09 OS", COL_NEON_GRN);
        fb_text(14, 24, "MIPS32 M4K BARE", COL_CYAN);
        fb_text(14, 34, "PRID:00018769", COL_GOLD);
        fb_text(14, 44, tp_detected ? "TOUCH: ONLINE" : "TOUCH: WAIT..", tp_detected ? COL_GREEN : COL_ORANGE);
        fb_text(14, 54, sound_enabled ? "SFX: ON [TOP-R]" : "SFX: OFF", COL_WHITE);

        /* Push top 72 FB rows stretched 2x2 -> 240x144! */
        lcd_set_window(0, 0, LCD_W - 1, 143);
        for (int y = 0; y < 72; y++) {
            const uint16_t *row = fb[y];
            for (int d = 0; d < 2; d++) {
                for (int x = 0; x < FB_W; x++) {
                    if ((x & 0x1fu) == 0) audio_pump();
                    uint16_t c = row[x];
                    uint8_t hi = (uint8_t)(c >> 8), lo = (uint8_t)(c & 0xffu);
                    MEM4(0xc00d0010) = hi; MEM4(0xc00d0010) = lo;
                    MEM4(0xc00d0010) = hi; MEM4(0xc00d0010) = lo;
                }
            }
        }

        /* Handle Touch selection */
        if (tp_down) {
            if (tp_y < 140 && tp_x > 160) {
                /* Toggle SFX */
                sound_enabled = !sound_enabled;
                speaker_pa_set(sound_enabled);
                wait_touch_release();
            } else if (tp_y >= 146) {
                int idx = (int)(tp_y - 146) / 42;
                if (idx >= 0 && idx < 4) {
                    sfx_tone(980, 55);
                    wait_touch_release();
                    if (idx == 0) return MODE_THE_EYE;
                    if (idx == 1) return MODE_BACKROOMS;
                    if (idx == 2) return MODE_3D_ENGINE;
                    return MODE_DECOY;
                }
            }
        }
        /* Side keys fallback selection */
        if (side_plus())  { sfx_tone(880, 50); wait_touch_release(); return MODE_BACKROOMS; }
        if (side_minus()) { sfx_tone(880, 50); wait_touch_release(); return MODE_3D_ENGINE; }
        if (side_mid())   { sfx_tone(880, 50); wait_touch_release(); return MODE_THE_EYE; }

        (void)prid;
        audio_wait_ms(32);
    }
}

/* ============================================================
 * MODE 2: THE EYE — Giant Living Bloodshot Eye Tracking Finger!
 * ============================================================ */
static uint8_t run_the_eye(void) {
    backlight_set(11);
    amb_mode = 2; /* Heartbeat! */
    horror_proximity = 55;

    int32_t gaze_x_fp = 0; /* -16..+16 * 256 */
    int32_t gaze_y_fp = 0;
    int32_t target_gx = 0;
    int32_t target_gy = 0;
    uint8_t rage_timer = 0;
    uint8_t blink_timer = 0;
    uint32_t frame = 0;

    wait_touch_release();

    for (;;) {
        wd_clear();
        rng_next();
        frame++;
        touch_poll();

        /* Top-right [OS] exit corner or side middle key */
        if (side_mid() || (tp_down && tp_y < 36 && tp_x > 180)) {
            backlight_set(12);
            sfx_tone(700, 45);
            wait_touch_release();
            return MODE_LAUNCHER;
        }
        /* Top-left [3D] quick shortcut into Backrooms! */
        if (tp_down && tp_y < 36 && tp_x < 70) {
            backlight_set(12);
            sfx_tone(450, 60);
            wait_touch_release();
            return MODE_BACKROOMS;
        }

        if (tp_down) {
            /* Track victim's finger smoothly! */
            int32_t fx = ((int32_t)tp_x - 120);
            int32_t fy = ((int32_t)tp_y - 160);
            target_gx = (fx * 18) / 120;
            target_gy = (fy * 16) / 140;
            if (target_gx >  18) target_gx =  18;
            if (target_gx < -18) target_gx = -18;
            if (target_gy >  14) target_gy =  14;
            if (target_gy < -14) target_gy = -14;

            /* Poked right on the eye?! TRIGGER RAGE SCREAM & STROBE! */
            if (fx > -42 && fx < 42 && fy > -42 && fy < 42 && rage_timer == 0) {
                rage_timer = 26;
                sfx_jumpscare(750);
            }
            horror_proximity = rage_timer ? 255 : 155;
        } else {
            /* Idle: creepily dart around looking at the room */
            if ((frame & 31u) == 0) {
                target_gx = (int32_t)(rng_next() % 29) - 14;
                target_gy = (int32_t)(rng_next() % 19) - 9;
            }
            horror_proximity = rage_timer ? 240 : 60;
        }

        gaze_x_fp += ((target_gx << 8) - gaze_x_fp) >> 2;
        gaze_y_fp += ((target_gy << 8) - gaze_y_fp) >> 2;

        if (rage_timer > 0) {
            rage_timer--;
            backlight_set((rage_timer & 1u) ? 15 : 2);
        } else {
            /* Subtle breathing backlight */
            backlight_set((uint8_t)(10 + ((sin256((uint8_t)(frame * 3u)) + 256) >> 8)));
        }

        if (blink_timer > 0) blink_timer--;
        else if (rage_timer == 0 && (rng_next() & 127u) == 0) blink_timer = 10;

        /* Render Giant Living Eye into 120x160 FB (2x2 -> FULLSCREEN 240x320!) */
        int shake_x = rage_timer ? (((int)(rng_next() & 7u)) - 3) : 0;
        int shake_y = rage_timer ? (((int)(rng_next() & 7u)) - 3) : 0;
        int ecx = 60 + shake_x;
        int ecy = 80 + shake_y;
        int gx  = (gaze_x_fp >> 8);
        int gy  = (gaze_y_fp >> 8);
        int icx = ecx + gx;
        int icy = ecy + gy;

        int lid_open = 42;
        if (blink_timer > 0) {
            int b = (blink_timer > 5) ? (10 - blink_timer) : blink_timer;
            lid_open = 42 - b * 8;
            if (lid_open < 2) lid_open = 2;
        }

        int pupil_r2 = rage_timer ? 42 : (tp_down ? 75 : 105); /* Pupil contracts in terror/rage! */

        for (int y = 0; y < FB_H; y++) {
            uint16_t *row = fb[y];
            int dy = y - ecy;
            int ady = (dy < 0) ? -dy : dy;
            int idy = y - icy;
            int idy2 = idy * idy;

            for (int x = 0; x < FB_W; x++) {
                int dx = x - ecx;
                int dist2 = dx * dx + dy * dy;

                /* Almond-shaped eyelid opening */
                int max_y = (lid_open * (54 - ((dx < 0) ? -dx : dx))) / 54;
                if (dist2 > 50 * 50 || ady > max_y) {
                    /* Dark pulsing crimson flesh/void background */
                    if (dist2 < 56 * 56 && ady <= max_y + 4) {
                        row[x] = rage_timer ? COL_RED : rgb565(65, 8, 12);
                    } else {
                        uint8_t n = (uint8_t)((x * 17 + y * 31 + frame * 7) & 31u);
                        row[x] = (rage_timer && n < 5) ? COL_DARK_RED : rgb565(8, 2, 4);
                    }
                    continue;
                }

                /* Inside eyeball! Check Iris & Pupil */
                int idx = x - icx;
                int id2 = idx * idx + idy2;

                if (id2 < pupil_r2) {
                    /* Pitch-black dilated/contracted pupil with creepy white glint */
                    if (idx >= -6 && idx <= -3 && idy >= -6 && idy <= -3) row[x] = COL_WHITE;
                    else row[x] = COL_BLACK;
                } else if (id2 < 23 * 23) {
                    /* Fiery blood-red radiating iris fibers! */
                    uint8_t fiber = (uint8_t)(((idx ^ idy) + (id2 >> 4)) & 7u);
                    if (id2 > 20 * 20) row[x] = rgb565(85, 0, 0);
                    else if (rage_timer) row[x] = (fiber & 1) ? COL_YELLOW : COL_RED;
                    else row[x] = (fiber < 3) ? rgb565(240, 28, 20) : rgb565(175, 10, 14);
                } else {
                    /* Bloodshot sclera with animated red veins near edges */
                    uint16_t base = (dist2 > 38 * 38) ? rgb565(205, 155, 150) : rgb565(245, 232, 225);
                    if (rage_timer) base = rgb565(255, 165, 160);
                    if (dist2 > 28 * 28 && (((dx * 3 + dy * 7) ^ (dx - dy)) & 15) == 0) {
                        base = COL_RED; /* Bloodshot vein! */
                    }
                    row[x] = base;
                }
            }
        }

        /* Subtle HUD hints in corners */
        fb_text(3, 3, "BACKROOMS", rgb565(140, 45, 45));
        fb_text(96, 3, "[OS]", COL_RED);
        if (rage_timer) {
            fb_text(18, 146, "DON'T TOUCH ME!", COL_RED);
        } else {
            fb_text(14, 146, tp_down ? "I SEE YOUR HAND" : "TOUCH TO FEED..", rgb565(180, 40, 45));
        }

        /* Show finger target reticle faintly */
        if (tp_down) {
            int tx = (int)(tp_x >> 1), ty = (int)(tp_y >> 1);
            fb_rect(tx - 3, ty, 7, 1, COL_RED);
            fb_rect(tx, ty - 3, 1, 7, COL_RED);
        }

        flush_fb_fullscreen();
        audio_wait_ms(22);
    }
}

/* ============================================================
 * MODE 3: BACKROOMS 3D — Flashlight Horror + VHS Glitch + JUMPSCARE!
 * ============================================================ */
static uint16_t br_wall_tex[3][16][16]; /* 0=Yellow Backrooms Wallpaper, 1=Blood Grime, 2=Exit Door */
static uint16_t smiler_spr[16][16];     /* Pitch-black silhouette with glowing white eyes & wide grin! */
static uint16_t node_spr[16][16];       /* Glowing cyan energy core */

static void init_backrooms_assets(void) {
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            uint32_t h = (uint32_t)((x * 41 + y * 73) ^ (x * y * 19));
            /* 0: Iconic Sickly Yellow Backrooms Level 0 Wallpaper */
            {
                int stripe = ((x & 3) == 0);
                int mold = (y >= 13) ? 1 : 0;
                uint8_t n = (uint8_t)(h & 15u);
                if (mold) br_wall_tex[0][y][x] = rgb565((uint8_t)(72 + n), (uint8_t)(62 + n), 24);
                else if (stripe) br_wall_tex[0][y][x] = rgb565((uint8_t)(165 + n), (uint8_t)(150 + n), 58);
                else br_wall_tex[0][y][x] = rgb565((uint8_t)(205 + n), (uint8_t)(190 + n), 82);
            }
            /* 1: Damp Concrete with Blood Scrawls */
            {
                uint8_t n = (uint8_t)(h & 15u);
                uint16_t c = rgb565((uint8_t)(115 + n * 2), (uint8_t)(108 + n * 2), (uint8_t)(82 + n));
                if ((x == 4 || x == 8 || x == 11) && y >= 4 && y <= 12) c = rgb565(175, 16, 18);
                br_wall_tex[1][y][x] = c;
            }
            /* 2: Glowing Exit Door (Locked=Red / Unlocked=Green) */
            {
                if (x <= 1 || x >= 14 || y <= 1 || y >= 14) br_wall_tex[2][y][x] = rgb565(60, 62, 68);
                else br_wall_tex[2][y][x] = ((y & 2) ? rgb565(40, 235, 120) : rgb565(20, 145, 75));
            }
        }
    }

    /* Creepy "SMILER" Stalker Sprite: Pure Shadow + Piercing White Eyes + Wide Grin */
    static const char *SM_ART[16] = {
        "....KKKKKKKK....",
        "...KKKKKKKKKK...",
        "..KKKKKKKKKKKK..",
        "..KKWWKKKKWWKK..",
        "..KKWRKKKKRWKK..",
        "..KKKKKKKKKKKK..",
        "..KWWKKKKKKWWK..",
        "..KKWWWWWWWWKK..",
        "...KKWWKKWWKK...",
        "...KKKKKKKKKK...",
        "..KKKKKKKKKKKK..",
        ".KKKKKKKKKKKKKK.",
        ".KKK.KKKKKK.KKK.",
        ".KK..KKKKKK..KK.",
        ".....KK..KK.....",
        "................"
    };
    static const char *ND_ART[16] = {
        "................",
        "................",
        "......CCCC......",
        "....CCWWWWCC....",
        "...CWWCCCCWWC...",
        "...CWCCWWCCWC...",
        "...CWCCWWCCWC...",
        "...CWWCCCCWWC...",
        "....CCWWWWCC....",
        "......CCCC......",
        ".......CC.......",
        "......CCCC......",
        "................",
        "................",
        "................",
        "................"
    };
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            char c = SM_ART[y][x];
            smiler_spr[y][x] = (c == 'W') ? COL_WHITE
                             : (c == 'R') ? COL_RED
                             : (c == 'K') ? rgb565(12, 8, 12) : 0;
            char n = ND_ART[y][x];
            node_spr[y][x] = (n == 'W') ? COL_WHITE : (n == 'C' ? COL_CYAN : 0);
        }
    }
}

static const char *BR_MAP[16] = {
    "1111111111111111",
    "1S.....1.......1",
    "1..11..1..111..1",
    "1..1N.....1....1",
    "1..1111...1..111",
    "1.........1....1",
    "111..2222...1..1",
    "1....2..2...1..1",
    "1....2..2..N1..1",
    "1..112..22221..1",
    "1..1...........1",
    "1..1..111..11..1",
    "1.....1E1..1...1",
    "1..1111.1..1N..1",
    "1..............3",
    "1111111111111111"
};

/* TERRIFYING FULLSCREEN JUMPSCARE SEQUENCE! */
static void play_jumpscare(void) {
    amb_mode = 0;
    sfx_jumpscare(1150);

    for (int f = 0; f < 22; f++) {
        wd_clear();
        /* Insane hardware backlight lightning strobe! */
        backlight_set((f & 1) ? 15 : 0);

        int sx = ((int)(rng_next() % 11)) - 5;
        int sy = ((int)(rng_next() % 11)) - 5;
        fb_clear((f & 1) ? rgb565(35, 0, 0) : COL_BLACK);

        /* Giant Pale Distorted Horror Face filling 120x160 -> 240x320! */
        int cx = 60 + sx, cy = 78 + sy;
        for (int y = 8; y < 152; y++) {
            uint16_t *row = fb[y];
            int dy = y - cy;
            for (int x = 8; x < 112; x++) {
                int dx = x - cx;
                if (dx * dx * 3 + dy * dy * 2 < 46 * 46 * 2) {
                    uint8_t n = (uint8_t)((x * 19 + y * 37 + f * 29) & 31u);
                    row[x] = (n < 4) ? rgb565(135, 130, 125) : rgb565(225, 220, 210);
                }
            }
        }
        /* Hollow Pitch-Black Eye Sockets + Pinprick Glowing Red/White Pupils */
        fb_rect(cx - 28, cy - 26, 20, 22, COL_BLACK);
        fb_rect(cx + 8,  cy - 26, 20, 22, COL_BLACK);
        fb_rect(cx - 20, cy - 17, 5,  5,  (f & 1) ? COL_RED : COL_WHITE);
        fb_rect(cx + 15, cy - 17, 5,  5,  (f & 1) ? COL_RED : COL_WHITE);
        /* Dripping black tear streaks */
        fb_rect(cx - 24, cy - 4, 4, 24, COL_BLACK);
        fb_rect(cx + 20, cy - 4, 4, 24, COL_BLACK);
        /* Unhinged Screaming Jaw + Jagged Teeth */
        fb_rect(cx - 24, cy + 12, 48, 36, COL_BLACK);
        fb_rect(cx - 20, cy + 16, 40, 28, rgb565(75, 0, 6));
        for (int t = -18; t <= 16; t += 6) {
            fb_rect(cx + t, cy + 12, 4, 9, COL_WHITE);
            fb_rect(cx + t + 2, cy + 40, 4, 8, COL_WHITE);
        }

        flush_fb_fullscreen();
        audio_wait_ms(45);
    }

    backlight_set(12);
    fill_rect(0, 0, LCD_W, LCD_H, rgb565(22, 0, 4));
    draw_text(22, 108, "IT CAUGHT", 3, COL_RED, rgb565(22, 0, 4));
    draw_text(58, 140, "YOU...",    3, COL_WHITE, rgb565(22, 0, 4));
    draw_text(30, 210, "TAP TO RETRY", 2, COL_GOLD, rgb565(22, 0, 4));
    draw_text(30, 240, "MID KEY = OS", 2, COL_GRAY, rgb565(22, 0, 4));
    wait_touch_release();
    for (;;) {
        touch_poll();
        if (tp_down || side_plus() || side_minus() || side_mid()) break;
        audio_wait_ms(18);
    }
}

static uint8_t run_backrooms_3d(void) {
    init_backrooms_assets();
    backlight_set(12);
    amb_mode = 2; /* Heartbeat + tension drone! */

    uint8_t map[16][16];
    int32_t px = 384, py = 384;
    uint8_t pang = 0;
    int32_t ex = 7 * 256 + 128, ey = 12 * 256 + 128; /* Stalker entity */
    uint8_t stun_timer = 0;
    uint8_t flash_boost = 0;
    uint8_t flash_cd = 0;

    typedef struct { uint8_t active; int32_t x, y; } Node;
    Node nodes[3];
    int ncnt = 0;

    for (int my = 0; my < 16; my++) {
        for (int mx = 0; mx < 16; mx++) {
            char c = BR_MAP[my][mx];
            uint8_t t = 0;
            if (c >= '1' && c <= '3') t = (uint8_t)(c - '0');
            else if (c == 'S') { px = mx * 256 + 128; py = my * 256 + 128; pang = 0; }
            else if (c == 'E') { ex = mx * 256 + 128; ey = my * 256 + 128; }
            else if (c == 'N' && ncnt < 3) {
                nodes[ncnt].active = 1;
                nodes[ncnt].x = mx * 256 + 128;
                nodes[ncnt].y = my * 256 + 128;
                ncnt++;
            }
            map[my][mx] = t;
        }
    }
    uint8_t collected = 0;
    uint8_t walk_ph = 0;
    uint32_t frame = 0;

    /* Draw dark VHS Horror UI chrome */
    fill_rect(0, 0, LCD_W, LCD_H, COL_BLACK);
    /* Top bar (y=0..19) */
    fill_rect(0, 0, LCD_W, 20, rgb565(12, 10, 12));
    draw_text(4, 5, "CORES:0/3", 2, COL_CYAN, rgb565(12, 10, 12));
    fill_rect(188, 2, 48, 16, rgb565(65, 10, 14));
    draw_frame(188, 2, 48, 16, COL_RED);
    draw_text(196, 6, "[OS]", 1, COL_WHITE, rgb565(65, 10, 14));

    /* Bottom horror control deck (y=184..319) */
    fill_rect(0, 180, LCD_W, 140, rgb565(8, 8, 12));
    fill_rect(0, 180, LCD_W, 2, COL_DARK_RED);
    draw_text(10, 188, "DRAG VIEW TO LOOK BACK!", 1, rgb565(165, 130, 110), rgb565(8, 8, 12));

    /* D-pad + FLASH button */
    uint16_t dbg = rgb565(22, 22, 30);
    fill_rect(48,  204, 44, 34, dbg); draw_frame(48,  204, 44, 34, COL_GRAY); draw_text(62, 212, "^", 3, COL_WHITE, dbg);
    fill_rect(48,  276, 44, 34, dbg); draw_frame(48,  276, 44, 34, COL_GRAY); draw_text(62, 284, "v", 3, COL_WHITE, dbg);
    fill_rect(4,   238, 44, 38, dbg); draw_frame(4,   238, 44, 38, COL_GRAY); draw_text(18, 248, "<", 3, COL_WHITE, dbg);
    fill_rect(92,  238, 44, 38, dbg); draw_frame(92,  238, 44, 38, COL_GRAY); draw_text(106, 248, ">", 3, COL_WHITE, dbg);

    fill_rect(144, 206, 90, 56, rgb565(145, 110, 15));
    draw_frame(144, 206, 90, 56, COL_YELLOW);
    draw_text(158, 220, "FLASH", 2, COL_WHITE, rgb565(145, 110, 15));
    draw_text(152, 240, "STUN ENTITY", 1, COL_YELLOW, rgb565(145, 110, 15));

    fill_rect(144, 268, 90, 42, rgb565(25, 45, 55));
    draw_frame(144, 268, 90, 42, COL_CYAN);
    draw_text(158, 282, "180 TURN", 1, COL_CYAN, rgb565(25, 45, 55));

    uint8_t prev_turn_tap = 0;
    uint8_t prev_drag = 0;
    int16_t prev_dx = 120;
    uint8_t last_coll = 0;

    wait_touch_release();

    for (;;) {
        wd_clear();
        rng_next();
        frame++;
        touch_poll();

        /* Exit to OS Launcher */
        if (side_mid() || (tp_down && tp_y < 24 && tp_x > 180)) {
            backlight_set(12);
            sfx_tone(700, 45);
            wait_touch_release();
            return MODE_LAUNCHER;
        }

        int32_t move_fwd = 0, turn_dir = 0;
        uint8_t want_flash = 0, want_180 = 0;

        if (tp_down) {
            if (tp_y >= 198) {
                if (tp_x < 140) {
                    int dx = (int)tp_x - 70;
                    int dy = (int)tp_y - 257;
                    if (dy < -14) move_fwd =  1;
                    if (dy >  14) move_fwd = -1;
                    if (dx < -16) turn_dir = -1;
                    if (dx >  16) turn_dir =  1;
                } else if (tp_y < 265) {
                    want_flash = 1;
                } else {
                    want_180 = 1;
                }
                prev_drag = 0;
            } else if (tp_y >= 20 && tp_y < 180) {
                if (prev_drag) {
                    pang = (uint8_t)(pang + (((int)tp_x - prev_dx) >> 1));
                }
                prev_dx = (int16_t)tp_x;
                prev_drag = 1;
            }
        } else {
            prev_drag = 0;
        }
        if (side_plus())  move_fwd = 1;
        if (side_minus()) want_flash = 1;

        if (want_180 && !prev_turn_tap) {
            pang = (uint8_t)(pang + 128u); /* Instant creepy look-behind! */
            sfx_tone(320, 35);
        }
        prev_turn_tap = want_180;

        if (want_flash && flash_cd == 0) {
            flash_boost = 28;
            flash_cd = 85;
            sfx_flash_emp();
        }
        if (flash_boost > 0) flash_boost--;
        if (flash_cd > 0) flash_cd--;
        if (stun_timer > 0) stun_timer--;

        if (turn_dir != 0) pang = (uint8_t)(pang + turn_dir * 4);
        if (move_fwd != 0) {
            int32_t spd = (move_fwd > 0) ? 24 : -16;
            int32_t dx = (cos256(pang) * spd) >> 8;
            int32_t dy = (sin256(pang) * spd) >> 8;
            const int32_t R = 52;
            int32_t nx = px + dx;
            if (!map[(py - R) >> 8][(nx - R) >> 8] && !map[(py + R) >> 8][(nx + R) >> 8] &&
                !map[(py - R) >> 8][(nx + R) >> 8] && !map[(py + R) >> 8][(nx - R) >> 8]) px = nx;
            int32_t ny = py + dy;
            if (!map[(ny - R) >> 8][(px - R) >> 8] && !map[(ny + R) >> 8][(px + R) >> 8] &&
                !map[(ny - R) >> 8][(px + R) >> 8] && !map[(ny + R) >> 8][(px - R) >> 8]) py = ny;
            walk_ph = (uint8_t)(walk_ph + 14u);
        }

        /* Collect Energy Cores */
        for (int i = 0; i < 3; i++) {
            if (!nodes[i].active) continue;
            int32_t dx = px - nodes[i].x; if (dx < 0) dx = -dx;
            int32_t dy = py - nodes[i].y; if (dy < 0) dy = -dy;
            if (dx + dy < 150) {
                nodes[i].active = 0;
                collected++;
                sfx_sweep(520, 6200, 180);
            }
        }
        if (collected != last_coll) {
            last_coll = collected;
            draw_num(76, 5, collected, 1, 2, (collected >= 3) ? COL_GREEN : COL_CYAN, rgb565(12, 10, 12));
        }

        /* Check Escaped! */
        if (collected >= 3 && (px >> 8) >= 13 && (py >> 8) >= 13) {
            amb_mode = 0;
            backlight_set(14);
            fill_rect(0, 0, LCD_W, LCD_H, rgb565(8, 28, 16));
            draw_text(28, 110, "ESCAPED!!", 3, COL_GREEN, rgb565(8, 28, 16));
            draw_text(22, 155, "YOU SURVIVED", 2, COL_WHITE, rgb565(8, 28, 16));
            draw_text(30, 180, "THE BACKROOMS", 2, COL_GOLD, rgb565(8, 28, 16));
            sfx_sweep(440, 4800, 320);
            audio_wait_ms(1400);
            return MODE_LAUNCHER;
        }

        /* Update Stalking "Smiler" Entity */
        int32_t edx = px - ex;
        int32_t edy = py - ey;
        int32_t aex = (edx < 0) ? -edx : edx;
        int32_t aey = (edy < 0) ? -edy : edy;
        int32_t edist = (aex > aey) ? (aex + (aey >> 1)) : (aey + (aex >> 1));

        /* Flash Overdrive stuns & pushes back nearby entity! */
        if (flash_boost > 20 && edist < 1100) {
            stun_timer = 55;
            sfx_glitch(160);
        }

        if (stun_timer == 0) {
            int32_t espd = 10 + collected * 2;
            int32_t vx = (edx * espd) / (edist + 1);
            int32_t vy = (edy * espd) / (edist + 1);
            if (!map[ey >> 8][(ex + vx) >> 8]) ex += vx;
            if (!map[(ey + vy) >> 8][ex >> 8]) ey += vy;
        }

        /* Dynamic horror proximity (0..255) drives heartbeat speed, VHS glitch & backlight flicker! */
        if (edist < 1400) {
            int p = (1400 - edist) / 5;
            if (p > 255) p = 255;
            horror_proximity = (uint8_t)p;
        } else {
            horror_proximity = 20;
        }

        /* Caught by the Smiler -> FULLSCREEN JUMPSCARE! */
        if (edist < 115 && stun_timer == 0) {
            play_jumpscare();
            /* Restart Backrooms immediately (or return to OS if mid key pressed) */
            if (side_mid()) return MODE_LAUNCHER;
            return MODE_BACKROOMS;
        }

        /* Physical Hardware Backlight Flicker tied to Flashlight & Entity Proximity! */
        if (flash_boost > 0) {
            backlight_set(15);
        } else if (horror_proximity > 130 && (rng_next() & 7u) == 0) {
            backlight_set(2);
        } else if ((rng_next() & 63u) == 0) {
            backlight_set(4); /* Creepy battery dip */
        } else {
            backlight_set(11);
        }

        /* ---- Render 3D Flashlight Raycast Scene ---- */
        int bob_x = (sin256(walk_ph) * 4) >> 8;
        int bob_y = (cos256((uint8_t)(walk_ph * 2u)) * 3) >> 8;
        int light_cx = (FB_W / 2) + bob_x;
        int light_cy = (FB_H / 2) + bob_y;

        /* Dark damp ceiling & moldy carpet illuminated only by radial flashlight cone */
        for (int y = 0; y < FB_H; y++) {
            uint16_t *row = fb[y];
            int dy = y - light_cy;
            int dy2 = dy * dy;
            uint16_t base = (y < FB_H / 2) ? rgb565(70, 66, 42) : rgb565(92, 82, 46);
            for (int x = 0; x < FB_W; x++) {
                int dx = x - light_cx;
                int r2 = dx * dx + dy2;
                uint8_t br = 0;
                if (flash_boost > 0) br = (r2 < 4600) ? 7 : 3;
                else if (r2 < 700)   br = 6;
                else if (r2 < 1800)  br = 3;
                else if (r2 < 3200)  br = 1;
                row[x] = scale565(base, br);
            }
        }
        audio_pump();

        int32_t dir_x = cos256(pang), dir_y = sin256(pang);
        int32_t pln_x = -(dir_y * 170) >> 8, pln_y = (dir_x * 170) >> 8;

        for (int col = 0; col < FB_W; col++) {
            if ((col & 15) == 0) audio_pump();
            int32_t cam_x = ((col * 512) / FB_W) - 256;
            int32_t rdx = dir_x + ((pln_x * cam_x) >> 8);
            int32_t rdy = dir_y + ((pln_y * cam_x) >> 8);
            int mx = px >> 8, my = py >> 8;
            int32_t ax = (rdx < 0) ? -rdx : rdx; if (ax < 1) ax = 1;
            int32_t ay = (rdy < 0) ? -rdy : rdy; if (ay < 1) ay = 1;
            int32_t ddx = 65536 / ax, ddy = 65536 / ay;
            int sx, sy; int32_t side_x, side_y;
            if (rdx < 0) { sx = -1; side_x = ((px & 255) * ddx) >> 8; }
            else         { sx =  1; side_x = ((256 - (px & 255)) * ddx) >> 8; }
            if (rdy < 0) { sy = -1; side_y = ((py & 255) * ddy) >> 8; }
            else         { sy =  1; side_y = ((256 - (py & 255)) * ddy) >> 8; }

            uint8_t hit = 0, side = 0;
            for (int it = 0; it < 20; it++) {
                if (side_x < side_y) { side_x += ddx; mx += sx; side = 0; }
                else                 { side_y += ddy; my += sy; side = 1; }
                if (mx < 0 || mx >= 16 || my < 0 || my >= 16) { hit = 1; break; }
                hit = map[my][mx];
                if (hit) break;
            }
            int32_t perp = (side == 0) ? (side_x - ddx) : (side_y - ddy);
            if (perp < 28) perp = 28;
            if (perp > 65000) perp = 65000;
            zbuf[col] = (uint16_t)perp;

            int lh = (int)((FB_H * 256) / perp);
            int ds = (FB_H / 2) - (lh / 2);
            int y0 = (ds < 0) ? 0 : ds;
            int y1 = ds + lh; if (y1 > FB_H) y1 = FB_H;

            int32_t wh = (side == 0) ? (py + ((perp * rdy) >> 8)) : (px + ((perp * rdx) >> 8));
            int tu = (wh >> 4) & 15;
            int tid = (hit >= 1 && hit <= 3) ? (hit - 1) : 0;

            /* Flashlight Cone Falloff = distance falloff * angular beam falloff! */
            int col_d = col - light_cx;
            if (col_d < 0) col_d = -col_d;
            int br = 8 - (int)(perp >> 7) - (col_d >> 3);
            if (flash_boost > 0) br += 5;
            if (side) br -= 1;
            if (tid == 2) br += 4; /* Exit door glows faintly in dark */
            if (br < 0) br = 0;
            if (br > 8) br = 8;

            if (lh < 1) lh = 1;
            uint32_t vs = (16u << 16) / (uint32_t)lh;
            uint32_t vp = (uint32_t)(y0 - ds) * vs;

            for (int y = y0; y < y1; y++) {
                int tv = (int)((vp >> 16) & 15u);
                vp += vs;
                fb[y][col] = scale565(br_wall_tex[tid][tv][tu], (uint8_t)br);
            }
        }

        /* Project & Render 3D Energy Cores + Stalking SMILER Entity! */
        int32_t det = (pln_x * dir_y - dir_x * pln_y) >> 8;
        if (det == 0) det = 1;

        for (int idx = 0; idx < 4; idx++) {
            int32_t ox, oy;
            uint8_t is_smiler = (idx == 3);
            if (is_smiler) { ox = ex; oy = ey; }
            else { if (!nodes[idx].active) continue; ox = nodes[idx].x; oy = nodes[idx].y; }

            int32_t rx = ox - px, ry = oy - py;
            int32_t ty = (-pln_y * rx + pln_x * ry) / det;
            if (ty < 36) continue;
            int32_t tx = (dir_y * rx - dir_x * ry) / det;
            int scr_x = (FB_W / 2) + (int)((tx * (FB_W / 2)) / ty);
            int sh = (int)((FB_H * 235) / ty);
            if (sh < 6) continue;
            if (sh > 220) sh = 220;
            int x0 = scr_x - sh / 2, x1 = x0 + sh;
            int y0 = (FB_H / 2) - sh / 2, y1 = y0 + sh;
            int cx0 = (x0 < 0) ? 0 : x0, cx1 = (x1 > FB_W) ? FB_W : x1;
            int cy0 = (y0 < 0) ? 0 : y0, cy1 = (y1 > FB_H) ? FB_H : y1;

            for (int x = cx0; x < cx1; x++) {
                if ((uint16_t)ty >= zbuf[x]) continue;
                int u = ((x - x0) * 16) / sh;
                for (int y = cy0; y < cy1; y++) {
                    int v = ((y - y0) * 16) / sh;
                    uint16_t c = is_smiler ? smiler_spr[v][u] : node_spr[v][u];
                    if (c != 0) fb[y][x] = (is_smiler && stun_timer && (frame & 2u)) ? COL_CYAN : c;
                }
            }
        }

        /* VHS Camcorder Glitch & Static Snow as Stalker Nears! */
        if (horror_proximity > 70) {
            int intensity = (horror_proximity - 60) >> 3;
            for (int g = 0; g < intensity; g++) {
                int gy = (int)(rng_next() % FB_H);
                int shift = ((int)(rng_next() % 11)) - 5;
                uint16_t *r = fb[gy];
                if (shift > 0) {
                    for (int x = FB_W - 1; x >= shift; x--) r[x] = r[x - shift];
                } else if (shift < 0) {
                    int s = -shift;
                    for (int x = 0; x < FB_W - s; x++) r[x] = r[x + s];
                }
            }
            for (int n = 0; n < intensity * 6; n++) {
                fb[rng_next() % FB_H][rng_next() % FB_W] = (n & 1) ? COL_WHITE : COL_RED;
            }
        }

        /* Creepy Found-Footage VHS Camcorder HUD Overlay */
        if ((frame & 16u) == 0) {
            fb_rect(4, 4, 4, 4, COL_RED);
            fb_text(10, 4, "REC", COL_RED);
        }
        fb_text(74, 4, (horror_proximity > 130) ? "RUN!!" : "CAM09",
                (horror_proximity > 130) ? COL_RED : COL_WHITE);

        flush_fb_2x1(20);
        audio_wait_ms(28);
    }
}

/* ============================================================
 * MODE 4: REAL 3D POLYGON ENGINE (Flat-Shaded Triangles + Tunnel)
 * ============================================================ */
typedef struct { int8_t x, y, z; } Vec3;
typedef struct { uint8_t a, b, c; uint16_t col; } Tri3D;

/* Model 0: 3D Octahedron / Cyber Diamond (6 verts, 8 triangles) */
static const Vec3 M0_V[6] = {
    { 0, -56, 0 }, { 48, 0, 0 }, { 0, 0, 48 }, { -48, 0, 0 }, { 0, 0, -48 }, { 0, 56, 0 }
};
static const Tri3D M0_T[8] = {
    {0,1,2, COL_CYAN},    {0,2,3, COL_MAGENTA}, {0,3,4, COL_BLUE},    {0,4,1, COL_NEON_GRN},
    {5,2,1, COL_BLUE},    {5,3,2, COL_CYAN},    {5,4,3, COL_MAGENTA}, {5,1,4, COL_GOLD}
};

/* Model 1: 3D Starfighter Spacecraft (9 verts, 12 triangles) */
static const Vec3 M1_V[9] = {
    {  0,  0,  64 }, /* 0: Nose */
    {  0, -16, -24 }, /* 1: Cockpit top */
    { -16, 4, -36 }, /* 2: Left fuselage */
    {  16, 4, -36 }, /* 3: Right fuselage */
    {  0,  14, -20 }, /* 4: Belly */
    { -62, 10, -44 }, /* 5: Left wingtip */
    {  62, 10, -44 }, /* 6: Right wingtip */
    {  0, -34, -46 }, /* 7: Tail fin top */
    {  0,  2, -46 }   /* 8: Engine center */
};
static const Tri3D M1_T[12] = {
    {0,1,2, COL_CYAN},    {0,3,1, COL_CYAN},
    {0,2,4, COL_BLUE},    {0,4,3, COL_BLUE},
    {0,2,5, COL_WHITE},   {0,6,3, COL_WHITE},
    {2,8,5, COL_MAGENTA}, {3,6,8, COL_MAGENTA},
    {1,7,2, COL_RED},     {1,3,7, COL_RED},
    {2,3,8, COL_GOLD},    {2,4,3, COL_ORANGE}
};

/* Model 2: 3D Cube / Tesseract Monolith (8 verts, 12 triangles) */
static const Vec3 M2_V[8] = {
    {-38,-38,-38}, { 38,-38,-38}, { 38, 38,-38}, {-38, 38,-38},
    {-38,-38, 38}, { 38,-38, 38}, { 38, 38, 38}, {-38, 38, 38}
};
static const Tri3D M2_T[12] = {
    {0,1,2, COL_CYAN},    {0,2,3, COL_CYAN},
    {5,4,7, COL_MAGENTA}, {5,7,6, COL_MAGENTA},
    {4,0,3, COL_NEON_GRN},{4,3,7, COL_NEON_GRN},
    {1,5,6, COL_GOLD},    {1,6,2, COL_GOLD},
    {4,5,1, COL_RED},     {4,1,0, COL_RED},
    {3,2,6, COL_BLUE},    {3,6,7, COL_BLUE}
};

static __attribute__((noinline)) void fb_fill_tri(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t col) {
    /* Sort vertices by Y ascending */
    int t;
    if (y0 > y1) { t = y0; y0 = y1; y1 = t; t = x0; x0 = x1; x1 = t; }
    if (y1 > y2) { t = y1; y1 = y2; y2 = t; t = x1; x1 = x2; x2 = t; }
    if (y0 > y1) { t = y0; y0 = y1; y1 = t; t = x0; x0 = x1; x1 = t; }
    if (y0 == y2) return;

    int total_h = y2 - y0;
    for (int y = y0; y <= y2; y++) {
        if (y < 0 || y >= FB_H) continue;
        uint8_t sec = (y > y1 || y1 == y0);
        int seg_h = sec ? (y2 - y1) : (y1 - y0);
        if (seg_h == 0) seg_h = 1;
        int ax = x0 + ((x2 - x0) * (y - y0)) / total_h;
        int bx = sec ? (x1 + ((x2 - x1) * (y - y1)) / seg_h)
                     : (x0 + ((x1 - x0) * (y - y0)) / seg_h);
        if (ax > bx) { t = ax; ax = bx; bx = t; }
        if (ax < 0) ax = 0;
        if (bx >= FB_W) bx = FB_W - 1;
        uint16_t *row = fb[y];
        for (int x = ax; x <= bx; x++) row[x] = col;
    }
}

static uint8_t run_3d_engine(void) {
    backlight_set(13);
    amb_mode = 4; /* Sleek Synthwave Arpeggio! */

    uint8_t model_id = 1;   /* Start with awesome 3D Starfighter! (0=Diamond,1=Fighter,2=Cube,3=Tunnel) */
    uint8_t wire_mode = 0;  /* 0=Solid Shaded, 1=Neon Wireframe */
    uint8_t auto_spin = 1;
    int32_t ang_x = 24 << 8;
    int32_t ang_y = 0;
    int32_t vel_x = 0;
    int32_t vel_y = 650;
    uint8_t prev_drag = 0;
    int16_t prev_tx = 120, prev_ty = 120;
    uint8_t prev_btn = 0;
    uint32_t frame = 0;

    /* Draw Cyberpunk 3D Studio Chrome */
    fill_rect(0, 0, LCD_W, LCD_H, rgb565(6, 10, 18));
    fill_rect(0, 0, LCD_W, 24, rgb565(10, 18, 34));
    fill_rect(0, 24, LCD_W, 2, COL_CYAN);
    draw_text(6, 7, "MIPS32 3D GPU", 2, COL_CYAN, rgb565(10, 18, 34));
    fill_rect(188, 3, 48, 18, rgb565(90, 18, 28));
    draw_frame(188, 3, 48, 18, COL_RED);
    draw_text(196, 8, "[OS]", 1, COL_WHITE, rgb565(90, 18, 28));

    /* Bottom control deck (y = 192..319) */
    fill_rect(0, 186, LCD_W, 2, COL_CYAN);
    draw_text(16, 194, "DRAG TO ROTATE 3D 360!", 1, COL_GOLD, rgb565(6, 10, 18));

    fill_rect(8,   212, 108, 44, rgb565(16, 42, 76)); draw_frame(8,   212, 108, 44, COL_CYAN);
    draw_text(22,  228, "MODEL", 2, COL_WHITE, rgb565(16, 42, 76));

    fill_rect(124, 212, 108, 44, rgb565(56, 18, 72)); draw_frame(124, 212, 108, 44, COL_MAGENTA);
    draw_text(136, 228, "SHADER", 2, COL_WHITE, rgb565(56, 18, 72));

    fill_rect(8,   264, 108, 44, rgb565(18, 62, 42)); draw_frame(8,   264, 108, 44, COL_NEON_GRN);
    draw_text(22,  280, "SPIN", 2, COL_WHITE, rgb565(18, 62, 42));

    fill_rect(124, 264, 108, 44, rgb565(75, 22, 24)); draw_frame(124, 264, 108, 44, COL_RED);
    draw_text(136, 280, "HORROR", 2, COL_WHITE, rgb565(75, 22, 24));

    wait_touch_release();

    for (;;) {
        wd_clear();
        rng_next();
        frame++;
        touch_poll();

        if (side_mid() || (tp_down && tp_y < 28 && tp_x > 180)) {
            sfx_tone(700, 45);
            wait_touch_release();
            return MODE_LAUNCHER;
        }

        uint8_t btn = 0;
        if (tp_down) {
            if (tp_y >= 26 && tp_y < 190) {
                /* Direct 360-degree touch rotation with velocity inertia! */
                if (prev_drag) {
                    int dx = (int)tp_x - prev_tx;
                    int dy = (int)tp_y - prev_ty;
                    vel_y = dx * 220;
                    vel_x = -dy * 220;
                    ang_y += vel_y;
                    ang_x += vel_x;
                    auto_spin = 0;
                }
                prev_tx = (int16_t)tp_x;
                prev_ty = (int16_t)tp_y;
                prev_drag = 1;
            } else if (tp_y >= 210) {
                prev_drag = 0;
                if (tp_y < 260) btn = (tp_x < 120) ? 1 : 2;
                else            btn = (tp_x < 120) ? 3 : 4;
            }
        } else {
            prev_drag = 0;
        }
        if (side_plus())  btn = 1;
        if (side_minus()) btn = 2;

        if (btn && !prev_btn) {
            sfx_tone(880, 40);
            if (btn == 1) model_id = (uint8_t)((model_id + 1u) & 3u);
            else if (btn == 2) wire_mode = !wire_mode;
            else if (btn == 3) { auto_spin = !auto_spin; if (auto_spin) vel_y = 650; }
            else if (btn == 4) { wait_touch_release(); return MODE_BACKROOMS; }
        }
        prev_btn = btn;

        if (!prev_drag) {
            if (auto_spin) {
                ang_y += 620;
                ang_x += 260;
            } else {
                ang_y += vel_y;
                ang_x += vel_x;
                vel_y = (vel_y * 14) >> 4; /* Smooth rotational inertia decay */
                vel_x = (vel_x * 14) >> 4;
            }
        }

        /* ---- Render 3D Scene into 120x160 FB ---- */
        fb_clear(rgb565(6, 8, 16));

        /* Background subtle perspective grid floor */
        for (int gx = -60; gx <= 60; gx += 20) {
            fb_line(60 + (gx >> 2), 95, 60 + gx * 2, 159, rgb565(18, 28, 52));
        }
        for (int gy = 105; gy < 160; gy += 12) {
            fb_rect(0, gy, FB_W, 1, rgb565(18, 28, 52));
        }

        if (model_id == 3) {
            /* 3D Neon Hyper-Tunnel (Flying through warp rings!) */
            int ox = (sin256((uint8_t)(frame * 3u)) * 18) >> 8;
            int oy = (cos256((uint8_t)(frame * 2u)) * 14) >> 8;
            for (int r = 0; r < 10; r++) {
                int z = 250 - (((int)(frame * 9u) + r * 25) % 250);
                if (z < 14) z = 14;
                int rad = 2200 / z;
                int cx = 60 + (ox * (250 - z)) / 250;
                int cy = 80 + (oy * (250 - z)) / 250;
                uint16_t rc = (r & 1) ? COL_CYAN : COL_MAGENTA;
                if (z > 160) rc = scale565(rc, 3);
                uint8_t rot = (uint8_t)((frame * 2u) + (uint32_t)r * 14u);
                int px0 = 0, py0 = 0;
                for (int s = 0; s <= 8; s++) {
                    uint8_t a = (uint8_t)(rot + s * 32);
                    int px = cx + ((cos256(a) * rad) >> 8);
                    int py = cy + ((sin256(a) * rad) >> 8);
                    if (s > 0) fb_line(px0, py0, px, py, rc);
                    px0 = px; py0 = py;
                }
            }
            fb_text(4, 4, "HYPER TUNNEL", COL_MAGENTA);
        } else {
            /* Real 3D Mesh Projection (Rotate X & Y -> Perspective -> Backface Cull -> Flat Shade) */
            const Vec3 *verts  = (model_id == 0) ? M0_V : (model_id == 1 ? M1_V : M2_V);
            const Tri3D *tris  = (model_id == 0) ? M0_T : (model_id == 1 ? M1_T : M2_T);
            int nv = (model_id == 0) ? 6 : (model_id == 1 ? 9 : 8);
            int nt = (model_id == 0) ? 8 : 12;

            int32_t sy = sin256((uint8_t)(ang_y >> 8)), cy = cos256((uint8_t)(ang_y >> 8));
            int32_t sx = sin256((uint8_t)(ang_x >> 8)), cx = cos256((uint8_t)(ang_x >> 8));

            int16_t px[10], py[10], pz[10];
            for (int i = 0; i < nv; i++) {
                int32_t x = verts[i].x, y = verts[i].y, z = verts[i].z;
                /* Rotate Y */
                int32_t x1 = (x * cy + z * sy) >> 8;
                int32_t z1 = (-x * sy + z * cy) >> 8;
                /* Rotate X */
                int32_t y2 = (y * cx - z1 * sx) >> 8;
                int32_t z2 = (y * sx + z1 * cx) >> 8;
                int32_t dz = z2 + 160;
                if (dz < 20) dz = 20;
                px[i] = (int16_t)(60 + (x1 * 125) / dz);
                py[i] = (int16_t)(78 + (y2 * 145) / dz);
                pz[i] = (int16_t)z2;
            }

            /* Painter's sort triangles by average depth */
            uint8_t order[12];
            int16_t tdepth[12];
            for (int i = 0; i < nt; i++) {
                order[i] = (uint8_t)i;
                tdepth[i] = (int16_t)(pz[tris[i].a] + pz[tris[i].b] + pz[tris[i].c]);
            }
            for (int i = 1; i < nt; i++) {
                uint8_t ko = order[i]; int16_t kd = tdepth[i];
                int j = i - 1;
                while (j >= 0 && tdepth[j] < kd) {
                    order[j + 1] = order[j]; tdepth[j + 1] = tdepth[j]; j--;
                }
                order[j + 1] = ko; tdepth[j + 1] = kd;
            }

            for (int k = 0; k < nt; k++) {
                const Tri3D *tr = &tris[order[k]];
                int x0 = px[tr->a], y0 = py[tr->a];
                int x1 = px[tr->b], y1 = py[tr->b];
                int x2 = px[tr->c], y2 = py[tr->c];
                /* 2D Cross-product for lighting & wireframe depth cue */
                int32_t cross = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
                int32_t across = (cross < 0) ? -cross : cross;
                if (wire_mode) {
                    uint16_t wc = (cross < 0) ? scale565(tr->col, 4) : tr->col;
                    fb_line(x0, y0, x1, y1, wc);
                    fb_line(x1, y1, x2, y2, wc);
                    fb_line(x2, y2, x0, y0, wc);
                } else {
                    if (model_id != 1 && cross <= 0) continue; /* Backface cull closed solids; keep fighter wings double-sided */
                    /* Directional flat shading from projected area & depth */
                    uint8_t br = (uint8_t)(3 + (across >> 8));
                    if (br > 8) br = 8;
                    fb_fill_tri(x0, y0, x1, y1, x2, y2, scale565(tr->col, br));
                    fb_line(x0, y0, x1, y1, COL_WHITE);
                    fb_line(x1, y1, x2, y2, COL_WHITE);
                    fb_line(x2, y2, x0, y0, COL_WHITE);
                }
            }
            fb_text(4, 4, (model_id == 0) ? "3D CRYSTAL" : (model_id == 1 ? "STARFIGHTER" : "HYPERCUBE"), COL_CYAN);
            fb_text(4, 13, wire_mode ? "WIREFRAME" : "FLAT SHADED", COL_NEON_GRN);
        }

        /* Real-time oscillating audio waveform bar at bottom of 3D viewport */
        for (int x = 0; x < FB_W; x += 2) {
            int h = 2 + ((sin256((uint8_t)(x * 4 + frame * 11)) + 256) >> 6);
            fb_rect(x, FB_H - 1 - h, 1, h, COL_NEON_GRN);
        }

        flush_fb_2x1(26);
        audio_wait_ms(24);
    }
}

/* ============================================================
 * Entry Point & OS Mode Dispatcher
 * ============================================================ */
extern uint8_t __bss_start[];
extern uint8_t __bss_end[];

void entry_main(void) {
    __asm__ __volatile__("di");

    for (uint8_t *p = __bss_start; p < __bss_end; p++) *p = 0;

    uint32_t cnt = 0;
    __asm__ __volatile__("mfc0 %0, $9, 0" : "=r"(cnt));
    rng_state ^= (cnt | 1u);

    lcd_init();
    input_init();
    audio_init();

    /* Start in DECOY MP4 TRAP mode for maximum shock when handed to classmates!
     * (Owner can press side middle key at any time to jump directly to DARK OS Launcher!)
     */
    uint8_t mode = MODE_DECOY;
    for (;;) {
        if (mode == MODE_DECOY)          mode = run_decoy_trap();
        else if (mode == MODE_LAUNCHER)  mode = run_launcher();
        else if (mode == MODE_THE_EYE)   mode = run_the_eye();
        else if (mode == MODE_BACKROOMS) mode = run_backrooms_3d();
        else if (mode == MODE_3D_ENGINE) mode = run_3d_engine();
        else                             mode = MODE_LAUNCHER;
    }
}
