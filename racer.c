/*
 * Bare-metal MIPS32 Arcade Racing Game: TURBO X09
 * Target: Actions ATJ2127 (X09 / XLX-27530)
 * - Display: 240x320 RGB565 (GalaxyCore 8080 parallel LCD @ 0xc00d0000)
 *            Strip-buffered (240x16) flicker-free renderer (~35-45 FPS)
 * - Input:   CST816 Capacitive Touch (SW I2C GPIOA31/GPIOB19) with
 *            factory STOP+START protocol & DisAutoSleep (0xFE=0xFF)
 *            Direct finger drag steering + One-tap NITRO + Side keys
 * - Audio:   Zero-blocking interleaved 48kHz DAC synthesizer
 *            (Dynamic engine pitch + retro synth bassline + SFX + noise)
 */

#include <stdint.h>
#include <stddef.h>

#define MEM4(addr) (*(volatile uint32_t *)(addr))
#define MEM1(addr) (*(volatile uint8_t *)(addr))

#define LCD_W 240
#define LCD_H 320

/* Road & HUD layout */
#define HUD_H       36
#define ROAD_TOP    36
#define ROAD_BOT    268
#define ROAD_H      (ROAD_BOT - ROAD_TOP) /* 232 px */
#define CTRL_TOP    268
#define CTRL_H      (LCD_H - CTRL_TOP)    /* 52 px */

#define ROAD_X0     32
#define ROAD_X1     208
#define ROAD_W      (ROAD_X1 - ROAD_X0)   /* 176 px = 4 lanes x 44 px */
#define LANE_W      44

#define STRIP_H     16

/* Player car geometry */
#define CAR_W       26
#define CAR_H       42
#define PLAYER_Y    212

/* ============================================================
 * Color Helpers
 * ============================================================ */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xf8u) << 8) | ((g & 0xfcu) << 3) | (b >> 3));
}

/* Precomputed palette constants */
#define COL_BLACK       0x0000u
#define COL_WHITE       0xffffu
#define COL_HUD_BG      0x0863u  /* rgb(8, 12, 24) */
#define COL_HUD_LINE    0x1a53u  /* rgb(24, 74, 152) */
#define COL_GRASS_A     0x1324u  /* rgb(16, 100, 32) */
#define COL_GRASS_B     0x1385u  /* rgb(16, 112, 40) */
#define COL_ASPHALT_A   0x2966u  /* rgb(40, 44, 52) */
#define COL_ASPHALT_B   0x2125u  /* rgb(32, 36, 44) */
#define COL_CURB_RED    0xd924u  /* rgb(216, 36, 32) */
#define COL_CURB_WHT    0xef5du  /* rgb(232, 236, 232) */
#define COL_LANE_LINE   0xce79u  /* rgb(200, 204, 200) */
#define COL_YELLOW      0xffe0u
#define COL_GOLD        0xfe40u
#define COL_CYAN        0x07ffu
#define COL_RED         0xf8a4u
#define COL_GREEN       0x2f68u
#define COL_ORANGE      0xfbe2u
#define COL_DARK_GRAY   0x18c4u

/* ============================================================
 * Timing, Watchdog & RNG
 * ============================================================ */
static uint32_t rng_state = 0x2127F00Du;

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
 * Zero-Blocking Interleaved Audio Engine (48 kHz DAC FIFO)
 * ============================================================ */
static uint8_t  sound_enabled = 1;
static uint8_t  audio_ready = 0;
static uint32_t g_audio_samples = 0; /* Hardware clock: 48 samples = 1 ms */

/* Synth state */
static uint32_t eng_phase = 0;
static uint32_t eng_inc   = 0;
static uint8_t  eng_active = 0;
static uint8_t  eng_nitro = 0;
static uint32_t turbo_phase = 0;

/* Retro bassline BGM */
static uint8_t  bgm_active = 0;
static uint32_t bgm_phase = 0;
static uint32_t bgm_step_cnt = 0;
static uint8_t  bgm_step = 0;

/* One-shot SFX channel */
static uint8_t  sfx_type = 0; /* 0=none, 1=tone, 2=sweep, 3=noise(crash), 4=coin2 */
static uint32_t sfx_phase = 0;
static uint32_t sfx_inc = 0;
static int32_t  sfx_inc_delta = 0;
static uint32_t sfx_rem = 0;
static uint32_t sfx_total = 1;
static uint32_t sfx_next_inc = 0;
static uint32_t sfx_lfsr = 0xACE1u;

/* Phase increment for 48000 Hz: inc = freq * 89478 (since 2^32 / 48000 ~= 89478.485) */
#define FREQ_TO_INC(hz) ((uint32_t)(hz) * 89478u)

/* 16-step synthwave arcade driving bassline (Hz) */
static const uint16_t BGM_NOTES[16] = {
    110, 110, 220, 110,  131, 131, 262, 131,
    147, 147, 294, 147,  165, 147, 131, 123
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

    /* 1. Dynamic car engine sound (soft dual-harmonic hum) */
    if (eng_active && eng_inc > 0) {
        eng_phase += eng_inc;
        /* Sawtooth-ish rumble with gentle harmonics */
        int32_t saw = (int32_t)(eng_phase >> 24) - 128;
        int32_t sq  = ((eng_phase & 0x40000000u) ? 64 : -64);
        mix += (saw + sq) * (eng_nitro ? 16 : 11);

        if (eng_nitro) {
            /* High-pitched turbo whine */
            turbo_phase += (eng_inc << 2) + (eng_inc >> 1);
            mix += ((turbo_phase & 0x80000000u) ? 1400 : -1400);
        }
    }

    /* 2. Arcade driving bassline (140 BPM => ~5140 samples per 16th note) */
    if (bgm_active) {
        if (++bgm_step_cnt >= 5400u) {
            bgm_step_cnt = 0;
            bgm_step = (uint8_t)((bgm_step + 1u) & 15u);
        }
        uint32_t binc = FREQ_TO_INC(BGM_NOTES[bgm_step]);
        bgm_phase += binc;
        /* Short punchy gate (first 65% of step) */
        if (bgm_step_cnt < 3500u) {
            int32_t env = (int32_t)(3500u - bgm_step_cnt);
            int32_t bval = ((bgm_phase & 0x80000000u) ? 1 : -1) * (env >> 1);
            mix += bval;
        }
    }

    /* 3. Foreground SFX channel */
    if (sfx_rem > 0) {
        sfx_rem--;
        if (sfx_type == 1) {
            /* Square tone with decay */
            sfx_phase += sfx_inc;
            int32_t env = (int32_t)((sfx_rem * 6000u) / sfx_total);
            mix += (sfx_phase & 0x80000000u) ? env : -env;
        } else if (sfx_type == 2) {
            /* Frequency sweep (nitro / powerup / gameover) */
            sfx_phase += sfx_inc;
            int32_t ninc = (int32_t)sfx_inc + sfx_inc_delta;
            if (ninc > 4000000) sfx_inc = (uint32_t)ninc;
            int32_t env = (int32_t)((sfx_rem * 6500u) / sfx_total);
            mix += (sfx_phase & 0x80000000u) ? env : -env;
        } else if (sfx_type == 3) {
            /* Crash explosion white noise + low thump */
            if ((sfx_rem & 3u) == 0) {
                uint32_t bit = ((sfx_lfsr >> 0) ^ (sfx_lfsr >> 2) ^ (sfx_lfsr >> 3) ^ (sfx_lfsr >> 5)) & 1u;
                sfx_lfsr = (sfx_lfsr >> 1) | (bit << 15);
            }
            sfx_phase += FREQ_TO_INC(75);
            int32_t env = (int32_t)((sfx_rem * 9000u) / sfx_total);
            int32_t nval = (sfx_lfsr & 1u) ? env : -env;
            int32_t thump = (sfx_phase & 0x80000000u) ? (env >> 1) : -(env >> 1);
            mix += nval + thump;
        } else if (sfx_type == 4) {
            /* Two-tone coin chime */
            sfx_phase += sfx_inc;
            int32_t env = (int32_t)((sfx_rem * 6500u) / sfx_total);
            mix += (sfx_phase & 0x80000000u) ? env : -env;
            if (sfx_rem == 0 && sfx_next_inc != 0) {
                sfx_inc = sfx_next_inc;
                sfx_next_inc = 0;
                sfx_total = 3200;
                sfx_rem = 3200;
                sfx_type = 1;
            }
        }
    }

    /* Soft clip to safe 32-bit DAC headroom */
    if (mix > 16000) mix = 16000;
    if (mix < -16000) mix = -16000;
    return mix << 14;
}

static uint8_t  dac_ch = 0;
static int32_t  dac_cur_s = 0;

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

static void sfx_trigger_tone(uint32_t freq_hz, uint32_t ms) {
    sfx_type = 1;
    sfx_inc = FREQ_TO_INC(freq_hz);
    sfx_total = ms * 48u;
    if (sfx_total < 48u) sfx_total = 48u;
    sfx_rem = sfx_total;
}

static void sfx_trigger_coin(void) {
    sfx_type = 4;
    sfx_inc = FREQ_TO_INC(988);      /* B5 */
    sfx_next_inc = FREQ_TO_INC(1319); /* E6 */
    sfx_total = 2200;
    sfx_rem = 2200;
}

static void sfx_trigger_nitro_pickup(void) {
    sfx_type = 2;
    sfx_inc = FREQ_TO_INC(520);
    sfx_inc_delta = 5200;
    sfx_total = 7200;
    sfx_rem = 7200;
}

static void sfx_trigger_nitro_fire(void) {
    sfx_type = 2;
    sfx_inc = FREQ_TO_INC(280);
    sfx_inc_delta = 8500;
    sfx_total = 9600;
    sfx_rem = 9600;
}

static void sfx_trigger_overtake(void) {
    sfx_type = 2;
    sfx_inc = FREQ_TO_INC(700);
    sfx_inc_delta = 4200;
    sfx_total = 2600;
    sfx_rem = 2600;
}

static void sfx_trigger_crash(void) {
    sfx_type = 3;
    sfx_total = 16000; /* ~330 ms */
    sfx_rem = 16000;
}

static void sfx_trigger_gameover(void) {
    sfx_type = 2;
    sfx_inc = FREQ_TO_INC(520);
    sfx_inc_delta = -1400;
    sfx_total = 22000;
    sfx_rem = 22000;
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
    MEM4(0xc0050010) = (MEM4(0xc0050010) & 0xffc0ffffu) | (36u << 16);

    MEM4(0xc0050018) = (MEM4(0xc0050018) & ~0x3fu) | 0x3fu;
    MEM4(0xc0050000) = 0x00000003u;
    MEM4(0xc0050004) = (MEM4(0xc0050004) & 0xf00ffff0u) | 0x8bc00001u;

    speaker_pa_set(1);
    delay_ms_raw(15);

    audio_ready = 1;
    audio_pump();
}

/* ============================================================
 * LCD Driver (8080 Parallel + Strip Buffer Fast Blitter)
 * ============================================================ */
static uint16_t strip_buf[STRIP_H][LCD_W]; /* 7,680 bytes in BSS */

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
    lcd_set_window(x, y, x + w - 1, y + h - 1);
    uint32_t total = (uint32_t)w * (uint32_t)h;
    uint8_t hi = (color >> 8) & 0xff;
    uint8_t lo = color & 0xff;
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
    fill_rect(x, y + h - 1, w, 1, c);
    fill_rect(x, y, 1, h, c);
    fill_rect(x + w - 1, y, 1, h, c);
}

static void flush_strip(uint16_t y0, uint16_t h) {
    lcd_set_window(0, y0, LCD_W - 1, (uint16_t)(y0 + h - 1));
    const uint16_t *p = &strip_buf[0][0];
    uint32_t total = (uint32_t)h * LCD_W;
    for (uint32_t i = 0; i < total; i++) {
        if ((i & 0x1fu) == 0) audio_pump();
        uint16_t c = p[i];
        MEM4(0xc00d0010) = (uint8_t)(c >> 8);
        MEM4(0xc00d0010) = (uint8_t)(c & 0xffu);
    }
    wd_clear();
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
 * High-Responsiveness CST816 Touch + Side Keys Driver
 * ============================================================ */
#define TP_SCL_MASK 0x80000000u  /* GPIOA31 */
#define TP_SDA_MASK 0x00080000u  /* GPIOB19 */
#define TP_RST_MASK 0x00400000u  /* GPIOA22 */

static inline void i2c_delay(void) { delay_loops(22); }

static uint32_t idle_pwr_bit = 0;

static void scl_high(void) {
    MEM4(0xc0090004) &= ~TP_SCL_MASK;
    MEM4(0xc0090000) |= TP_SCL_MASK;
    MEM4(0xc0090008) |= TP_SCL_MASK;
}
static void scl_low(void) {
    MEM4(0xc0090004) &= ~TP_SCL_MASK;
    MEM4(0xc0090000) |= TP_SCL_MASK;
    MEM4(0xc0090008) &= ~TP_SCL_MASK;
}
static void sda_out_high(void) {
    MEM4(0xc0090018) &= ~TP_SDA_MASK;
    MEM4(0xc0090014) |= TP_SDA_MASK;
    MEM4(0xc009001c) |= TP_SDA_MASK;
}
static void sda_out_low(void) {
    MEM4(0xc0090018) &= ~TP_SDA_MASK;
    MEM4(0xc0090014) |= TP_SDA_MASK;
    MEM4(0xc009001c) &= ~TP_SDA_MASK;
}
static void sda_in_mode(void) {
    MEM4(0xc0090014) &= ~TP_SDA_MASK;
    MEM4(0xc0090018) |= TP_SDA_MASK;
}
static uint8_t sda_read(void) {
    return (MEM4(0xc009001c) & TP_SDA_MASK) ? 1 : 0;
}

static void i2c_start(void) {
    sda_out_high(); scl_high(); i2c_delay();
    sda_out_low();  i2c_delay();
    scl_low();      i2c_delay();
}

static void i2c_stop(void) {
    sda_out_low();  i2c_delay();
    scl_high();     i2c_delay();
    sda_out_high(); i2c_delay();
}

static uint8_t i2c_write_byte(uint8_t b) {
    for (int i = 0; i < 8; i++) {
        if (b & 0x80) sda_out_high();
        else          sda_out_low();
        i2c_delay();
        scl_high(); i2c_delay();
        scl_low();  i2c_delay();
        b <<= 1;
    }
    sda_in_mode(); i2c_delay();
    scl_high();    i2c_delay();
    uint8_t ack = (sda_read() == 0);
    scl_low();     i2c_delay();
    audio_pump();
    return ack;
}

static uint8_t i2c_read_byte(uint8_t send_ack) {
    uint8_t b = 0;
    sda_in_mode();
    for (int i = 0; i < 8; i++) {
        b <<= 1;
        scl_high(); i2c_delay();
        if (sda_read()) b |= 1;
        scl_low();  i2c_delay();
    }
    if (send_ack) sda_out_low();
    else          sda_out_high();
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

/* Matches factory KEY.DRV 0x0800: separate STOP after write, then START for read */
static uint8_t touch_read_once(uint16_t *tx, uint16_t *ty) {
    uint8_t buf[5];
    i2c_start();
    if (!i2c_write_byte(0x2a)) { i2c_stop(); return 0; }
    if (!i2c_write_byte(0x02)) { i2c_stop(); return 0; }
    i2c_stop();

    i2c_start();
    if (!i2c_write_byte(0x2b)) { i2c_stop(); return 0; }
    for (int i = 0; i < 5; i++) {
        buf[i] = i2c_read_byte(i < 4);
    }
    i2c_stop();

    if (buf[0] == 0 || buf[0] == 0xff) return 0;
    uint16_t x = (uint16_t)(((buf[1] & 0x0fu) << 8) | buf[2]);
    uint16_t y = (uint16_t)(((buf[3] & 0x0fu) << 8) | buf[4]);
    if (x >= LCD_W) x = LCD_W - 1;
    if (y >= LCD_H) y = LCD_H - 1;
    *tx = x;
    *ty = y;
    return 1;
}

/* Smoothed & glitch-resistant touch state */
static uint8_t  tp_down = 0;
static uint8_t  tp_miss_cnt = 0;
static uint16_t tp_x = 120;
static uint16_t tp_y = 200;

static void touch_poll(void) {
    uint16_t rx = 0, ry = 0;
    if (touch_read_once(&rx, &ry)) {
        tp_down = 1;
        tp_miss_cnt = 0;
        tp_x = rx;
        tp_y = ry;
    } else {
        /* 3-poll release filter prevents micro-drops during fast swipes */
        if (tp_down) {
            if (++tp_miss_cnt >= 3) {
                tp_down = 0;
                tp_miss_cnt = 0;
            }
        }
    }
}

static void input_init(void) {
    /* LRADC init */
    MEM4(0xc0020030) |= 0x20u;
    MEM1(0xc0020018) &= (uint8_t)~0x20u;
    MEM4(0xc0090030) |= 0x00030000u;

    /* Hardware reset CST816 via GPIOA22 */
    MEM4(0xc0090000) |= TP_RST_MASK;
    MEM4(0xc0090008) |= TP_RST_MASK;
    delay_ms_raw(5);
    MEM4(0xc0090008) &= ~TP_RST_MASK;
    delay_ms_raw(25);
    MEM4(0xc0090008) |= TP_RST_MASK;
    delay_ms_raw(60);

    scl_high();
    sda_out_high();

    /* Disable CST816 auto-sleep so touch responds instantaneously with zero wake lag */
    for (int retry = 0; retry < 3; retry++) {
        if (cst816_write_reg(0xFE, 0xFF)) break;
        delay_ms_raw(10);
    }
    cst816_write_reg(0xFA, 0x60); /* Continuous point report mode */

    delay_ms_raw(20);
    idle_pwr_bit = MEM4(0xc0020054) & 0x80000000u;
}

static uint8_t side_key_left(void) {
    return (MEM1(0xc002003c) & 0x3fu) < 0x06u;
}

static uint8_t side_key_right(void) {
    uint8_t v = MEM1(0xc002003c) & 0x3fu;
    return (v >= 0x06u && v < 0x10u);
}

static uint8_t side_key_mid(void) {
    return (MEM4(0xc0020054) & 0x80000000u) != idle_pwr_bit;
}

/* ============================================================
 * Compact Original 5x5 Pixel Font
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
        case '+': return 0x0023880u;
        case '-': return 0x0003800u;
        case '/': return 0x0111110u;
        case '<': return 0x0222082u;
        case '>': return 0x0820888u;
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
 * Strip-Buffer Primitives (Zero-Flicker In-RAM Drawing)
 * ============================================================ */
static int cur_strip_y0 = 0;
static int cur_strip_h  = STRIP_H;

static __attribute__((noinline)) void sb_rect(int x, int y, int w, int h, uint16_t col) {
    int y1 = y + h;
    int sy0 = cur_strip_y0;
    int sy1 = sy0 + cur_strip_h;
    if (y1 <= sy0 || y >= sy1) return;
    if (y < sy0) y = sy0;
    if (y1 > sy1) y1 = sy1;

    int x1 = x + w;
    if (x1 <= 0 || x >= LCD_W) return;
    if (x < 0) x = 0;
    if (x1 > LCD_W) x1 = LCD_W;

    for (int py = y; py < y1; py++) {
        uint16_t *row = strip_buf[py - sy0];
        for (int px = x; px < x1; px++) {
            row[px] = col;
        }
    }
}

/* ============================================================
 * Game Data Structures & State
 * ============================================================ */
#define MAX_ENEMIES   6
#define MAX_ITEMS     4
#define MAX_PARTICLES 22

typedef struct {
    uint8_t active;
    uint8_t kind;     /* 0=taxi, 1=sedan, 2=sport(lane-changer), 3=truck */
    uint8_t passed;   /* scored overtake bonus */
    int8_t  lane;
    int8_t  target_lane;
    int32_t x_fp;     /* 8.8 fixed point */
    int32_t y_fp;     /* 8.8 fixed point */
    int16_t spd_fp;   /* own forward speed (slower than player -> moves down) */
    uint8_t w;
    uint8_t h;
} EnemyCar;

typedef struct {
    uint8_t active;
    uint8_t kind;     /* 0=coin, 1=nitro, 2=heart */
    int32_t x;
    int32_t y_fp;
} PickupItem;

typedef struct {
    uint8_t active;
    int32_t x_fp;
    int32_t y_fp;
    int16_t vx_fp;
    int16_t vy_fp;
    uint8_t life;
    uint16_t col;
} Particle;

static EnemyCar   enemies[MAX_ENEMIES];
static PickupItem items[MAX_ITEMS];
static Particle   particles[MAX_PARTICLES];

/* Player & world state */
static int32_t  player_x_fp;      /* 8.8 fixed point (center-left X of car) */
static int32_t  player_vx_fp;     /* steering lean indicator */
static int32_t  road_speed_fp;    /* pixels/frame in 8.8 fp */
static int32_t  road_scroll;      /* integer scroll offset */
static uint32_t score;
static uint32_t best_score = 0;
static uint32_t distance_m;
static uint8_t  hp;               /* 1..3 */
static uint8_t  invuln_timer;     /* frames */
static uint8_t  shake_timer;      /* screen shake frames */
static uint16_t nitro_energy;     /* 0..1000 */
static uint8_t  nitro_timer;      /* active boost frames */
static uint32_t frame_cnt;
static uint16_t spawn_cd;
static uint16_t item_cd;
static uint8_t  banner_timer;     /* temporary "+30" / "NITRO!" flash in HUD */
static uint8_t  banner_kind;      /* 1=NITRO, 2=PASS, 3=COIN, 4=HIT */

/* Cached UI values to redraw HUD/Controls only when changed */
static uint32_t ui_last_score;
static uint16_t ui_last_kmh;
static uint8_t  ui_last_hp;
static uint16_t ui_last_nitro_bar;
static uint8_t  ui_last_nitro_on;
static int16_t  ui_last_slider_x;
static uint8_t  ui_last_sfx;

static uint8_t  prev_mute_touch = 0;
static uint8_t  prev_nos_touch  = 0;
static uint8_t  prev_mid_key    = 0;

/* ============================================================
 * Detailed Pixel Art Renderers (Into Strip Buffer)
 * ============================================================ */
static void draw_player_car(int cx, int cy, int lean, uint8_t nitro_on, uint32_t anim) {
    /* Optional cyan energy shield aura during nitro */
    if (nitro_on) {
        uint16_t aura = (anim & 2u) ? rgb565(60, 240, 255) : rgb565(180, 255, 255);
        sb_rect(cx - 2, cy - 2, CAR_W + 4, 2, aura);
        sb_rect(cx - 2, cy + CAR_H, CAR_W + 4, 2, aura);
        sb_rect(cx - 2, cy, 2, CAR_H, aura);
        sb_rect(cx + CAR_W, cy, 2, CAR_H, aura);
    }

    /* Soft drop shadow on asphalt */
    sb_rect(cx + 3, cy + 4, CAR_W, CAR_H - 2, rgb565(14, 16, 22));

    /* 4 tires with rolling tread highlight */
    uint16_t tire_c = rgb565(16, 18, 22);
    uint16_t tread_c = rgb565(58, 62, 72);
    sb_rect(cx - 2, cy + 6,  4, 9, tire_c);
    sb_rect(cx + CAR_W - 2, cy + 6,  4, 9, tire_c);
    sb_rect(cx - 2, cy + 27, 4, 10, tire_c);
    sb_rect(cx + CAR_W - 2, cy + 27, 4, 10, tire_c);
    int toff = (int)((anim >> 1) & 3u);
    sb_rect(cx - 2, cy + 7 + toff, 3, 2, tread_c);
    sb_rect(cx + CAR_W - 1, cy + 7 + toff, 3, 2, tread_c);
    sb_rect(cx - 2, cy + 28 + toff, 3, 2, tread_c);
    sb_rect(cx + CAR_W - 1, cy + 28 + toff, 3, 2, tread_c);

    /* Main aerodynamic GT body (crimson red + bright highlights) */
    uint16_t body_dark = nitro_on ? rgb565(180, 30, 60) : rgb565(170, 18, 26);
    uint16_t body_main = nitro_on ? rgb565(255, 55, 85) : rgb565(235, 32, 42);
    uint16_t body_hi   = rgb565(255, 130, 120);

    sb_rect(cx + 4, cy,      CAR_W - 8, 3, body_main);          /* Nose tip */
    sb_rect(cx + 2, cy + 3,  CAR_W - 4, CAR_H - 6, body_dark);  /* Outer shell */
    sb_rect(cx + 3, cy + 3,  CAR_W - 6, CAR_H - 7, body_main);  /* Core shell */
    sb_rect(cx + 4, cy + 4,  3, CAR_H - 12, body_hi);           /* Left specular */

    /* Twin white racing stripes (shift slightly with steering lean) */
    int sx = cx + (CAR_W / 2) + lean;
    sb_rect(sx - 3, cy + 2, 2, CAR_H - 5, COL_WHITE);
    sb_rect(sx + 1, cy + 2, 2, CAR_H - 5, COL_WHITE);

    /* Cockpit & tinted windshield */
    sb_rect(cx + 5, cy + 12, CAR_W - 10, 15, rgb565(20, 32, 52));
    sb_rect(cx + 6, cy + 13, CAR_W - 12, 6,  rgb565(70, 210, 255)); /* Front glass */
    sb_rect(cx + 7, cy + 14, 5, 2, COL_WHITE);                      /* Glass glint */
    sb_rect(cx + 6, cy + 20, CAR_W - 12, 6,  rgb565(175, 22, 32));  /* Roof */

    /* Rear carbon spoiler wing */
    sb_rect(cx + 1, cy + CAR_H - 6, CAR_W - 2, 4, rgb565(30, 34, 44));
    sb_rect(cx + 2, cy + CAR_H - 5, CAR_W - 4, 2, rgb565(255, 210, 40));

    /* Bright headlights + soft forward beam cones */
    sb_rect(cx + 3, cy + 1, 4, 3, COL_YELLOW);
    sb_rect(cx + CAR_W - 7, cy + 1, 4, 3, COL_YELLOW);
    sb_rect(cx + 3, cy - 5, 4, 5, rgb565(75, 80, 68));
    sb_rect(cx + CAR_W - 7, cy - 5, 4, 5, rgb565(75, 80, 68));

    /* Brake / tail lights */
    sb_rect(cx + 3, cy + CAR_H - 2, 5, 2, rgb565(255, 40, 40));
    sb_rect(cx + CAR_W - 8, cy + CAR_H - 2, 5, 2, rgb565(255, 40, 40));

    /* Exhaust flames */
    int fl = nitro_on ? (12 + (int)((anim * 5u) & 7u)) : (3 + (int)(anim & 3u));
    uint16_t flame_out = nitro_on ? rgb565(0, 215, 255) : rgb565(255, 140, 20);
    uint16_t flame_in  = nitro_on ? COL_WHITE : COL_YELLOW;
    sb_rect(cx + 7, cy + CAR_H, 4, fl, flame_out);
    sb_rect(cx + 8, cy + CAR_H, 2, fl - 2, flame_in);
    sb_rect(cx + CAR_W - 11, cy + CAR_H, 4, fl, flame_out);
    sb_rect(cx + CAR_W - 10, cy + CAR_H, 2, fl - 2, flame_in);
}

static void draw_enemy_car(const EnemyCar *e, uint32_t anim) {
    int x = e->x_fp >> 8;
    int y = e->y_fp >> 8;
    int w = e->w;
    int h = e->h;

    /* Shadow */
    sb_rect(x + 3, y + 3, w, h - 2, rgb565(18, 20, 26));

    /* Wheels */
    sb_rect(x - 2, y + 6, 3, 8, rgb565(14, 16, 20));
    sb_rect(x + w - 1, y + 6, 3, 8, rgb565(14, 16, 20));
    sb_rect(x - 2, y + h - 13, 3, 8, rgb565(14, 16, 20));
    sb_rect(x + w - 1, y + h - 13, 3, 8, rgb565(14, 16, 20));

    if (e->kind == 3) {
        /* Heavy cargo truck (longer body + cab + container stripes) */
        sb_rect(x, y, w, 14, rgb565(220, 90, 25));         /* Orange cab */
        sb_rect(x + 3, y + 3, w - 6, 5, rgb565(90, 205, 245)); /* Windshield */
        sb_rect(x - 1, y + 14, w + 2, h - 14, rgb565(215, 222, 232)); /* White trailer */
        sb_rect(x + 1, y + 16, w - 2, h - 18, rgb565(240, 244, 248));
        /* Side warning stripes */
        sb_rect(x + 3, y + 20, w - 6, 4, rgb565(235, 100, 30));
        sb_rect(x + 3, y + h - 10, w - 6, 4, rgb565(235, 100, 30));
        /* Tail lights */
        sb_rect(x + 2, y + h - 2, 5, 2, COL_RED);
        sb_rect(x + w - 7, y + h - 2, 5, 2, COL_RED);
        return;
    }

    uint16_t main_c, roof_c, dark_c;
    if (e->kind == 0) {
        /* Yellow Taxi */
        main_c = rgb565(245, 198, 25);
        roof_c = rgb565(255, 224, 90);
        dark_c = rgb565(175, 130, 12);
    } else if (e->kind == 1) {
        /* Sky-Blue Sedan */
        main_c = rgb565(45, 135, 235);
        roof_c = rgb565(95, 175, 255);
        dark_c = rgb565(25, 80, 160);
    } else {
        /* Neon-Green Sport Coupe (can change lanes!) */
        main_c = rgb565(35, 215, 95);
        roof_c = rgb565(95, 245, 145);
        dark_c = rgb565(18, 135, 55);
    }

    sb_rect(x + 2, y, w - 4, 2, main_c);
    sb_rect(x, y + 2, w, h - 4, dark_c);
    sb_rect(x + 2, y + 2, w - 4, h - 4, main_c);
    sb_rect(x + 4, y + 10, w - 8, 6, rgb565(55, 95, 135));  /* Front glass */
    sb_rect(x + 4, y + 16, w - 8, 11, roof_c);              /* Roof */
    sb_rect(x + 4, y + 27, w - 8, 4, rgb565(40, 65, 95));   /* Rear glass */

    if (e->kind == 0) {
        /* Taxi roof sign */
        sb_rect(x + w / 2 - 4, y + 18, 8, 3, COL_WHITE);
    }

    /* Blinker if changing lane */
    if (e->lane != e->target_lane && ((anim >> 2) & 1u)) {
        int bx = (e->target_lane > e->lane) ? (x + w - 4) : x;
        sb_rect(bx, y + h - 4, 4, 4, COL_YELLOW);
    }

    /* Rear red tail lights */
    sb_rect(x + 2, y + h - 2, 5, 2, rgb565(255, 50, 50));
    sb_rect(x + w - 7, y + h - 2, 5, 2, rgb565(255, 50, 50));
}

static void draw_pickup(const PickupItem *it, uint32_t anim) {
    int x = it->x;
    int y = it->y_fp >> 8;
    if (it->kind == 0) {
        /* Spinning gold coin */
        int spin = (int)((anim >> 2) & 3u);
        int cw = (spin == 0) ? 14 : (spin == 1 || spin == 3) ? 10 : 6;
        int ox = x + (14 - cw) / 2;
        sb_rect(ox, y + 1, cw, 12, rgb565(215, 145, 10));
        sb_rect(ox + 1, y + 2, cw - 2, 10, COL_GOLD);
        if (cw >= 10) sb_rect(ox + 3, y + 4, 2, 6, rgb565(255, 250, 180));
    } else if (it->kind == 1) {
        /* Cyan Nitro Canister */
        uint16_t glow = (anim & 4u) ? COL_CYAN : rgb565(90, 235, 255);
        sb_rect(x + 3, y,     8, 3, COL_WHITE);
        sb_rect(x + 1, y + 3, 12, 14, rgb565(15, 95, 190));
        sb_rect(x + 2, y + 4, 10, 12, glow);
        sb_rect(x + 5, y + 6, 4, 8, rgb565(10, 35, 90));
    } else {
        /* Green Repair Cross */
        sb_rect(x, y, 14, 14, COL_WHITE);
        sb_rect(x + 1, y + 1, 12, 12, rgb565(25, 185, 75));
        sb_rect(x + 5, y + 3, 4, 8, COL_WHITE);
        sb_rect(x + 3, y + 5, 8, 4, COL_WHITE);
    }
}

/* ============================================================
 * Render Entire Road Viewport Strip-by-Strip (232 px)
 * ============================================================ */
static void render_road_viewport(void) {
    int shake_x = 0;
    if (shake_timer > 0) {
        shake_x = ((shake_timer & 1u) ? 4 : -4);
    }

    int px = (player_x_fp >> 8) + shake_x;
    int lean = 0;
    if (player_vx_fp > 320) lean = 2;
    else if (player_vx_fp < -320) lean = -2;

    uint8_t show_player = (invuln_timer == 0) || ((invuln_timer & 2u) != 0);

    for (int sy = ROAD_TOP; sy < ROAD_BOT; sy += STRIP_H) {
        int sh = ROAD_BOT - sy;
        if (sh > STRIP_H) sh = STRIP_H;
        cur_strip_y0 = sy;
        cur_strip_h  = sh;

        /* 1. Draw scrolling grass, curbs, asphalt & lane dashes per scanline */
        for (int ly = 0; ly < sh; ly++) {
            int wy = (sy + ly) - road_scroll;
            uint16_t *row = strip_buf[ly];

            uint16_t grass_c = ((wy & 32) ? COL_GRASS_A : COL_GRASS_B);
            uint16_t curb_c  = ((wy & 16) ? COL_CURB_RED : COL_CURB_WHT);
            uint16_t road_c  = ((wy & 16) ? COL_ASPHALT_A : COL_ASPHALT_B);
            uint8_t  dash_on = ((wy & 31) < 16);

            int rx0 = ROAD_X0 + shake_x;
            int rx1 = ROAD_X1 + shake_x;

            /* Left grass */
            int c0 = rx0 - 6;
            if (c0 < 0) c0 = 0;
            for (int x = 0; x < c0; x++) row[x] = grass_c;
            /* Left curb */
            for (int x = c0; x < rx0; x++) {
                if (x >= 0 && x < LCD_W) row[x] = curb_c;
            }
            /* Asphalt surface */
            for (int x = rx0; x < rx1; x++) {
                if (x >= 0 && x < LCD_W) row[x] = road_c;
            }
            /* Right curb */
            int c1 = rx1 + 6;
            if (c1 > LCD_W) c1 = LCD_W;
            for (int x = rx1; x < c1; x++) {
                if (x >= 0 && x < LCD_W) row[x] = curb_c;
            }
            /* Right grass */
            for (int x = c1; x < LCD_W; x++) row[x] = grass_c;

            /* White road edge lines */
            if (rx0 >= 0 && rx0 < LCD_W) row[rx0] = COL_WHITE;
            if (rx1 - 1 >= 0 && rx1 - 1 < LCD_W) row[rx1 - 1] = COL_WHITE;

            /* 3 interior lane dividers (4 lanes) */
            if (dash_on) {
                for (int l = 1; l <= 3; l++) {
                    int lx = rx0 + l * LANE_W;
                    uint16_t lc = (l == 2) ? COL_GOLD : COL_LANE_LINE;
                    if (lx - 1 >= 0 && lx - 1 < LCD_W) row[lx - 1] = lc;
                    if (lx >= 0 && lx < LCD_W) row[lx] = lc;
                }
            }
        }

        /* 2. Scrolling roadside pixel trees / neon mileposts every 64 px */
        audio_pump();
        int first_tree = ((sy - road_scroll) & ~63) + road_scroll - 64;
        for (int ty = first_tree; ty < sy + sh + 32; ty += 64) {
            /* Left tree */
            int lx = 6 + shake_x;
            sb_rect(lx + 5, ty + 12, 4, 7, rgb565(110, 68, 30));
            sb_rect(lx,     ty + 4, 14, 10, rgb565(18, 145, 45));
            sb_rect(lx + 2, ty,     10, 8,  rgb565(45, 205, 75));

            /* Right tree (offset by 32 px for natural rhythm) */
            int ry = ty + 32;
            int rx = 219 + shake_x;
            sb_rect(rx + 5, ry + 12, 4, 7, rgb565(110, 68, 30));
            sb_rect(rx,     ry + 4, 14, 10, rgb565(18, 145, 45));
            sb_rect(rx + 2, ry,     10, 8,  rgb565(45, 205, 75));
        }

        /* 3. Nitro high-speed wind streaks */
        if (nitro_timer > 0) {
            uint16_t streak_c = rgb565(110, 235, 255);
            for (int k = 0; k < 4; k++) {
                int sx = (k & 1) ? (ROAD_X0 + 6 + (k * 3)) : (ROAD_X1 - 10 - (k * 3));
                int st_y = (int)(((frame_cnt * 29u + (uint32_t)k * 73u) % 232u) + ROAD_TOP);
                sb_rect(sx + shake_x, st_y, 2, 22, streak_c);
            }
        }

        /* 4. Collectible items */
        for (int i = 0; i < MAX_ITEMS; i++) {
            if (items[i].active) draw_pickup(&items[i], frame_cnt);
        }

        /* 5. Traffic cars */
        for (int i = 0; i < MAX_ENEMIES; i++) {
            if (enemies[i].active) draw_enemy_car(&enemies[i], frame_cnt);
        }

        /* 6. Player GT supercar */
        if (show_player) {
            draw_player_car(px, PLAYER_Y, lean, nitro_timer > 0, frame_cnt);
        }

        /* 7. Sparks & explosion particles */
        for (int i = 0; i < MAX_PARTICLES; i++) {
            if (particles[i].active) {
                int ptx = (particles[i].x_fp >> 8) + shake_x;
                int pty = particles[i].y_fp >> 8;
                int sz  = (particles[i].life > 8) ? 4 : 3;
                sb_rect(ptx, pty, sz, sz, particles[i].col);
            }
        }

        /* 8. Push completed 16px strip directly to LCD while pumping audio */
        flush_strip((uint16_t)sy, (uint16_t)sh);
    }
}

/* ============================================================
 * HUD & Bottom Touch Control Deck
 * ============================================================ */
static void draw_heart(uint16_t x, uint16_t y, uint8_t filled) {
    uint16_t c = filled ? rgb565(255, 55, 75) : rgb565(45, 50, 68);
    fill_rect(x + 1, y,     3, 2, c);
    fill_rect(x + 6, y,     3, 2, c);
    fill_rect(x,     y + 2, 10, 3, c);
    fill_rect(x + 1, y + 5, 8, 2, c);
    fill_rect(x + 3, y + 7, 4, 2, c);
    fill_rect(x + 4, y + 9, 2, 1, c);
}

static void draw_sfx_badge(void) {
    uint16_t bg = sound_enabled ? rgb565(20, 90, 62) : rgb565(90, 26, 32);
    uint16_t bd = sound_enabled ? rgb565(80, 245, 155) : rgb565(255, 95, 105);
    fill_rect(200, 4, 36, 26, bg);
    draw_frame(200, 4, 36, 26, bd);
    draw_text(204, 12, sound_enabled ? "SFX" : "OFF", 2, COL_WHITE, bg);
}

static void draw_static_chrome(void) {
    /* Top HUD bar */
    fill_rect(0, 0, LCD_W, HUD_H, COL_HUD_BG);
    fill_rect(0, HUD_H - 2, LCD_W, 2, COL_HUD_LINE);
    draw_text(6, 4, "SCORE", 1, rgb565(150, 195, 245), COL_HUD_BG);
    draw_text(96, 4, "KM/H", 1, rgb565(150, 195, 245), COL_HUD_BG);
    draw_sfx_badge();

    /* Bottom control deck */
    fill_rect(0, CTRL_TOP, LCD_W, CTRL_H, COL_HUD_BG);
    fill_rect(0, CTRL_TOP, LCD_W, 2, COL_HUD_LINE);

    /* Steering slide track (left 166 px) */
    fill_rect(6, CTRL_TOP + 6, 158, 40, rgb565(18, 26, 46));
    draw_frame(6, CTRL_TOP + 6, 158, 40, rgb565(55, 115, 195));
    /* Track groove */
    fill_rect(14, CTRL_TOP + 24, 142, 4, rgb565(45, 70, 110));
    draw_text(14, CTRL_TOP + 10, "<", 2, rgb565(90, 160, 235), rgb565(18, 26, 46));
    draw_text(144, CTRL_TOP + 10, ">", 2, rgb565(90, 160, 235), rgb565(18, 26, 46));
    draw_text(55, CTRL_TOP + 10, "DRAG STEER", 1, rgb565(130, 175, 230), rgb565(18, 26, 46));

    /* Invalidate caches so first update draws everything */
    ui_last_score     = 0xffffffffu;
    ui_last_kmh       = 0xffffu;
    ui_last_hp        = 0xffu;
    ui_last_nitro_bar = 0xffffu;
    ui_last_nitro_on  = 0xffu;
    ui_last_slider_x  = -999;
    ui_last_sfx       = sound_enabled;
}

static void update_hud_and_controls(void) {
    /* 1. Score */
    if (score != ui_last_score) {
        ui_last_score = score;
        draw_number(6, 14, score, 6, 2, COL_GOLD, COL_HUD_BG);
    }

    /* 2. Speedometer (KM/H) */
    uint16_t kmh = (uint16_t)(80 + ((uint32_t)road_speed_fp * 26u) / 256u);
    if (kmh != ui_last_kmh) {
        ui_last_kmh = kmh;
        uint16_t scol = (nitro_timer > 0) ? COL_CYAN : (kmh >= 240 ? COL_ORANGE : COL_GREEN);
        draw_number(92, 14, kmh, 3, 2, scol, COL_HUD_BG);
    }

    /* 3. Hearts */
    if (hp != ui_last_hp) {
        ui_last_hp = hp;
        fill_rect(144, 10, 50, 16, COL_HUD_BG);
        for (uint8_t i = 0; i < 3; i++) {
            draw_heart((uint16_t)(146 + i * 16), 13, i < hp);
        }
    }

    /* 4. SFX badge */
    if (sound_enabled != ui_last_sfx) {
        ui_last_sfx = sound_enabled;
        draw_sfx_badge();
    }

    /* 5. Steering slider knob position */
    int min_cx = ROAD_X0 + 4;
    int max_cx = ROAD_X1 - CAR_W - 4;
    int px = player_x_fp >> 8;
    int norm = ((px - min_cx) * 114) / (max_cx - min_cx);
    if (norm < 0) norm = 0;
    if (norm > 114) norm = 114;
    int16_t sx = (int16_t)(16 + norm);

    if (sx != ui_last_slider_x) {
        if (ui_last_slider_x >= 0) {
            fill_rect((uint16_t)ui_last_slider_x, CTRL_TOP + 22, 24, 18, rgb565(18, 26, 46));
            fill_rect((uint16_t)ui_last_slider_x, CTRL_TOP + 24, 24, 4, rgb565(45, 70, 110));
        }
        ui_last_slider_x = sx;
        uint16_t knob_c = tp_down ? COL_CYAN : rgb565(240, 75, 65);
        fill_rect((uint16_t)sx, CTRL_TOP + 22, 24, 18, knob_c);
        draw_frame((uint16_t)sx, CTRL_TOP + 22, 24, 18, COL_WHITE);
    }

    /* 6. NOS Nitro button + energy bar (x=170..234) */
    uint16_t bar_w = (uint16_t)((nitro_energy * 56u) / 1000u);
    uint8_t  nos_state = (nitro_timer > 0) ? 2 : (nitro_energy >= 250 ? 1 : 0);
    if (bar_w != ui_last_nitro_bar || nos_state != ui_last_nitro_on) {
        ui_last_nitro_bar = bar_w;
        ui_last_nitro_on  = nos_state;

        uint16_t bg = (nos_state == 2) ? rgb565(0, 155, 235)
                    : (nos_state == 1) ? rgb565(18, 72, 145)
                                       : rgb565(28, 32, 48);
        uint16_t bd = (nos_state == 2) ? COL_WHITE
                    : (nos_state == 1) ? COL_CYAN
                                       : rgb565(70, 80, 105);
        fill_rect(170, CTRL_TOP + 6, 64, 40, bg);
        draw_frame(170, CTRL_TOP + 6, 64, 40, bd);
        draw_text(184, CTRL_TOP + 12, "NOS", 2, (nos_state > 0) ? COL_WHITE : rgb565(130, 140, 160), bg);

        /* Bar frame inside NOS button */
        fill_rect(174, CTRL_TOP + 30, 56, 10, rgb565(10, 16, 30));
        if (bar_w > 0) {
            uint16_t bc = (nos_state == 2) ? COL_WHITE : (nos_state == 1 ? COL_CYAN : rgb565(180, 120, 40));
            fill_rect(174, CTRL_TOP + 30, bar_w, 10, bc);
        }
        draw_frame(174, CTRL_TOP + 30, 56, 10, rgb565(90, 150, 210));
    }
}

/* ============================================================
 * Particle Spawner
 * ============================================================ */
static void spawn_burst(int x, int y, int count, uint16_t c1, uint16_t c2) {
    int spawned = 0;
    for (int i = 0; i < MAX_PARTICLES && spawned < count; i++) {
        if (!particles[i].active) {
            particles[i].active = 1;
            particles[i].x_fp = x << 8;
            particles[i].y_fp = y << 8;
            particles[i].vx_fp = (int16_t)(((int32_t)(rng_next() % 11) - 5) * 140);
            particles[i].vy_fp = (int16_t)(((int32_t)(rng_next() % 11) - 5) * 140);
            particles[i].life = (uint8_t)(10 + (rng_next() % 10));
            particles[i].col = (spawned & 1) ? c1 : c2;
            spawned++;
        }
    }
}

/* ============================================================
 * Traffic & Pickup Spawners (Guaranteed Passable)
 * ============================================================ */
static int lane_center_x(int lane, int w) {
    return ROAD_X0 + lane * LANE_W + (LANE_W - w) / 2;
}

static void spawn_enemy(void) {
    int slot = -1;
    for (int i = 0; i < MAX_ENEMIES; i++) {
        if (!enemies[i].active) { slot = i; break; }
    }
    if (slot < 0) return;

    /* Count which lanes already have a car near the top so we NEVER block all 4 lanes */
    uint8_t blocked_mask = 0;
    for (int i = 0; i < MAX_ENEMIES; i++) {
        if (!enemies[i].active) continue;
        int ey = enemies[i].y_fp >> 8;
        if (ey < ROAD_TOP + 85) {
            blocked_mask |= (uint8_t)(1u << enemies[i].lane);
            blocked_mask |= (uint8_t)(1u << enemies[i].target_lane);
        }
    }
    int blocked_cnt = ((blocked_mask & 1) != 0) + ((blocked_mask & 2) != 0)
                    + ((blocked_mask & 4) != 0) + ((blocked_mask & 8) != 0);
    if (blocked_cnt >= 3) return; /* Always keep at least 1 open lane */

    int lane = (int)(rng_next() & 3u);
    for (int t = 0; t < 4; t++) {
        if (!(blocked_mask & (1u << lane))) break;
        lane = (lane + 1) & 3;
    }
    if (blocked_mask & (1u << lane)) return;

    uint8_t r = (uint8_t)(rng_next() % 100);
    uint8_t kind = (r < 34) ? 0 : (r < 66) ? 1 : (r < 85) ? 2 : 3;

    EnemyCar *e = &enemies[slot];
    e->active = 1;
    e->kind = kind;
    e->passed = 0;
    e->lane = (int8_t)lane;
    e->target_lane = (int8_t)lane;
    e->w = (kind == 3) ? 28 : 24;
    e->h = (kind == 3) ? 58 : 38;
    e->x_fp = lane_center_x(lane, e->w) << 8;
    e->y_fp = (ROAD_TOP - (int32_t)e->h - 4) << 8;

    /* Enemy own forward speed (relative downward speed = road_speed - spd_fp) */
    if (kind == 3)      e->spd_fp = 260;  /* Slow truck */
    else if (kind == 2) e->spd_fp = 560;  /* Fast green sport car */
    else                e->spd_fp = 380 + (int16_t)(rng_next() % 140);
}

static void spawn_item(void) {
    int slot = -1;
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (!items[i].active) { slot = i; break; }
    }
    if (slot < 0) return;

    int lane = (int)(rng_next() & 3u);
    /* Avoid spawning right on top of a freshly spawned car */
    for (int i = 0; i < MAX_ENEMIES; i++) {
        if (enemies[i].active && enemies[i].lane == lane && (enemies[i].y_fp >> 8) < ROAD_TOP + 55) {
            return;
        }
    }

    uint8_t r = (uint8_t)(rng_next() % 100);
    uint8_t kind = 0;
    if (hp < 3 && r < 14)      kind = 2; /* Repair kit */
    else if (r < 42)           kind = 1; /* Nitro canister */
    else                       kind = 0; /* Gold coin */

    items[slot].active = 1;
    items[slot].kind = kind;
    items[slot].x = lane_center_x(lane, 14);
    items[slot].y_fp = (ROAD_TOP - 16) << 8;
}

/* ============================================================
 * Game Screens: Title / Countdown / Game Over
 * ============================================================ */
static void show_title_screen(void) {
    eng_active = 0;
    bgm_active = 0;

    fill_rect(0, 0, LCD_W, LCD_H, rgb565(8, 12, 26));
    /* Checkered racing flag banner */
    for (int r = 0; r < 2; r++) {
        for (int c = 0; c < 15; c++) {
            uint16_t col = ((r + c) & 1) ? COL_WHITE : rgb565(24, 28, 42);
            fill_rect((uint16_t)(c * 16), (uint16_t)(10 + r * 12), 16, 12, col);
        }
    }

    draw_text(28, 56, "TURBO", 6, rgb565(255, 55, 65), rgb565(8, 12, 26));
    draw_text(62, 98, "X09", 6, COL_CYAN, rgb565(8, 12, 26));

    fill_rect(18, 144, 204, 88, rgb565(16, 24, 48));
    draw_frame(18, 144, 204, 88, rgb565(60, 145, 225));
    draw_text(42, 156, "DRAG TO STEER", 2, COL_WHITE, rgb565(16, 24, 48));
    draw_text(42, 180, "TAP NOS BOOST", 2, COL_CYAN, rgb565(16, 24, 48));
    draw_text(42, 204, "DODGE + COINS", 2, COL_GOLD, rgb565(16, 24, 48));

    if (best_score > 0) {
        draw_text(44, 242, "BEST", 2, rgb565(170, 200, 240), rgb565(8, 12, 26));
        draw_number(106, 242, best_score, 6, 2, COL_GOLD, rgb565(8, 12, 26));
    }

    /* Big PLAY touch button */
    fill_rect(36, 268, 168, 40, rgb565(25, 145, 75));
    draw_frame(36, 268, 168, 40, rgb565(120, 255, 165));
    draw_text(54, 281, "TAP TO RACE", 2, COL_WHITE, rgb565(25, 145, 75));

    /* Wait for release, then any tap or key */
    audio_wait_ms(180);
    for (;;) {
        touch_poll();
        if (!tp_down && !side_key_left() && !side_key_right() && !side_key_mid()) break;
        audio_wait_ms(15);
    }
    uint32_t blink = 0;
    for (;;) {
        wd_clear();
        rng_next();
        touch_poll();
        if (tp_down || side_key_left() || side_key_right() || side_key_mid()) {
            sfx_trigger_tone(880, 70);
            break;
        }
        if ((++blink & 15u) == 0) {
            uint8_t on = (blink & 16u) != 0;
            uint16_t bg = on ? rgb565(25, 145, 75) : rgb565(38, 185, 95);
            fill_rect(36, 268, 168, 40, bg);
            draw_frame(36, 268, 168, 40, COL_WHITE);
            draw_text(54, 281, "TAP TO RACE", 2, COL_WHITE, bg);
        }
        audio_wait_ms(20);
    }
}

static void reset_race(void) {
    for (int i = 0; i < MAX_ENEMIES; i++) enemies[i].active = 0;
    for (int i = 0; i < MAX_ITEMS; i++) items[i].active = 0;
    for (int i = 0; i < MAX_PARTICLES; i++) particles[i].active = 0;

    player_x_fp = ((ROAD_X0 + ROAD_W / 2 - CAR_W / 2) << 8);
    player_vx_fp = 0;
    road_speed_fp = 5 << 8; /* Starting speed */
    road_scroll = 0;
    score = 0;
    distance_m = 0;
    hp = 3;
    invuln_timer = 0;
    shake_timer = 0;
    nitro_energy = 500; /* Start with 50% ready to try NOS right away! */
    nitro_timer = 0;
    frame_cnt = 0;
    spawn_cd = 25;
    item_cd = 40;
    banner_timer = 0;
    banner_kind = 0;

    draw_static_chrome();
    update_hud_and_controls();
    render_road_viewport();

    /* Classic 3 - 2 - 1 - GO! Arcade Start Countdown */
    eng_active = 1;
    eng_nitro = 0;
    eng_inc = FREQ_TO_INC(55);
    bgm_active = 0;

    static const char *cd_str[4] = { "3", "2", "1", "GO!" };
    static const uint16_t cd_col[4] = { COL_RED, COL_ORANGE, COL_YELLOW, COL_GREEN };
    static const uint16_t cd_hz[4]  = { 440, 440, 440, 880 };

    for (int s = 0; s < 4; s++) {
        render_road_viewport();
        fill_rect(76, 118, 88, 52, rgb565(14, 18, 36));
        draw_frame(76, 118, 88, 52, cd_col[s]);
        if (s < 3) draw_text(108, 130, cd_str[s], 5, cd_col[s], rgb565(14, 18, 36));
        else       draw_text(86,  132, cd_str[s], 4, cd_col[s], rgb565(14, 18, 36));
        sfx_trigger_tone(cd_hz[s], (s == 3) ? 160 : 90);
        audio_wait_ms((s == 3) ? 260 : 380);
    }

    bgm_step = 0;
    bgm_step_cnt = 0;
    bgm_active = 1;
}

static void show_game_over(void) {
    eng_active = 0;
    bgm_active = 0;
    if (score > best_score) best_score = score;

    uint16_t bx = 26, by = 82, bw = 188, bh = 138;
    fill_rect(bx, by, bw, bh, rgb565(24, 10, 22));
    draw_frame(bx, by, bw, bh, rgb565(255, 70, 85));
    draw_frame(bx + 1, by + 1, bw - 2, bh - 2, rgb565(255, 160, 70));

    draw_text(bx + 14, by + 14, "RACE OVER", 3, rgb565(255, 85, 100), rgb565(24, 10, 22));
    draw_text(bx + 18, by + 50, "SCORE", 2, rgb565(180, 200, 235), rgb565(24, 10, 22));
    draw_number(bx + 90, by + 50, score, 6, 2, COL_GOLD, rgb565(24, 10, 22));

    draw_text(bx + 18, by + 74, "BEST ", 2, rgb565(180, 200, 235), rgb565(24, 10, 22));
    draw_number(bx + 90, by + 74, best_score, 6, 2, COL_CYAN, rgb565(24, 10, 22));

    fill_rect(bx + 22, by + 100, bw - 44, 28, rgb565(30, 145, 75));
    draw_frame(bx + 22, by + 100, bw - 44, 28, COL_WHITE);
    draw_text(bx + 40, by + 109, "TAP RETRY", 2, COL_WHITE, rgb565(30, 145, 75));

    sfx_trigger_gameover();
    audio_wait_ms(450);

    /* Wait for clean release, then any touch/key */
    for (;;) {
        touch_poll();
        if (!tp_down && !side_key_left() && !side_key_right() && !side_key_mid()) break;
        audio_wait_ms(15);
    }
    for (;;) {
        wd_clear();
        rng_next();
        touch_poll();
        if (tp_down || side_key_left() || side_key_right() || side_key_mid()) break;
        audio_wait_ms(15);
    }
    for (;;) {
        touch_poll();
        if (!tp_down && !side_key_left() && !side_key_right() && !side_key_mid()) break;
        audio_wait_ms(15);
    }
}

/* ============================================================
 * Trigger Nitro Helper
 * ============================================================ */
static void try_activate_nitro(void) {
    if (nitro_timer == 0 && nitro_energy >= 250) {
        nitro_timer = 75; /* ~2.1 seconds of super boost */
        sfx_trigger_nitro_fire();
        banner_kind = 1;
        banner_timer = 20;
    }
}

/* ============================================================
 * Main Game Entry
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

    lcd_init();
    input_init();
    audio_init();

    show_title_screen();

    for (;;) {
        reset_race();

        /* Target frame duration: 28 ms (~35.7 FPS) paced by 48 kHz DAC clock */
        const uint32_t FRAME_SAMPLES = 28u * 48u;
        uint32_t next_frame_sample = g_audio_samples + FRAME_SAMPLES;

        for (;;) {
            wd_clear();
            rng_next();
            frame_cnt++;

            /* 1. High-responsiveness input polling */
            touch_poll();

            uint8_t cur_mute_touch = (tp_down && tp_y < HUD_H && tp_x >= 194);
            if (cur_mute_touch && !prev_mute_touch) {
                sound_enabled = !sound_enabled;
                speaker_pa_set(sound_enabled);
            }
            prev_mute_touch = cur_mute_touch;

            uint8_t cur_nos_touch = (tp_down && tp_y >= CTRL_TOP && tp_x >= 166);
            if (cur_nos_touch && !prev_nos_touch) {
                try_activate_nitro();
            }
            prev_nos_touch = cur_nos_touch;

            uint8_t cur_mid = side_key_mid();
            if (cur_mid && !prev_mid_key) {
                try_activate_nitro();
            }
            prev_mid_key = cur_mid;

            /* 2. Smooth direct-drag steering + side keys */
            int32_t min_x_fp = (ROAD_X0 + 4) << 8;
            int32_t max_x_fp = (ROAD_X1 - CAR_W - 4) << 8;
            int32_t prev_x_fp = player_x_fp;

            if (tp_down && !cur_mute_touch && !cur_nos_touch) {
                /* Map finger X smoothly to car X:
                 * - On bottom slider (x=12..158): maps to full road width
                 * - Directly on road (x=28..212): car tracks finger directly with comfortable margin
                 */
                int32_t target_px;
                if (tp_y >= CTRL_TOP) {
                    int32_t rel = (int32_t)tp_x - 16;
                    if (rel < 0) rel = 0;
                    if (rel > 138) rel = 138;
                    target_px = (ROAD_X0 + 4) + (rel * (ROAD_W - CAR_W - 8)) / 138;
                } else {
                    int32_t rel = (int32_t)tp_x - 32;
                    if (rel < 0) rel = 0;
                    if (rel > 176) rel = 176;
                    target_px = (ROAD_X0 + 4) + (rel * (ROAD_W - CAR_W - 8)) / 176;
                }
                int32_t target_fp = target_px << 8;
                int32_t diff = target_fp - player_x_fp;
                /* Snappy proportional follow with max turn speed cap */
                int32_t step = (diff * 3) >> 3;
                if (step > (9 << 8))  step = (9 << 8);
                if (step < -(9 << 8)) step = -(9 << 8);
                player_x_fp += step;
            } else {
                if (side_key_left())  player_x_fp -= (6 << 8);
                if (side_key_right()) player_x_fp += (6 << 8);
            }

            if (player_x_fp < min_x_fp) player_x_fp = min_x_fp;
            if (player_x_fp > max_x_fp) player_x_fp = max_x_fp;
            player_vx_fp = player_x_fp - prev_x_fp;

            /* 3. Speed, Nitro & Engine Sound Pitch */
            int32_t base_speed_fp = (5 << 8) + (int32_t)((distance_m / 60u) * 48u);
            if (base_speed_fp > (10 << 8)) base_speed_fp = (10 << 8);

            if (nitro_timer > 0) {
                nitro_timer--;
                if (nitro_energy >= 6) nitro_energy -= 6;
                else nitro_energy = 0;
                int32_t target_spd = base_speed_fp + (5 << 8);
                road_speed_fp += (target_spd - road_speed_fp) >> 2;
            } else {
                if (nitro_energy < 1000 && (frame_cnt & 1u) == 0) nitro_energy += 2;
                road_speed_fp += (base_speed_fp - road_speed_fp) >> 3;
            }

            road_scroll += (road_speed_fp >> 8);
            distance_m  += (uint32_t)(road_speed_fp >> 8);
            score       += (nitro_timer > 0) ? 2u : 1u;

            /* Dynamic engine sound pitch tracks speed smoothly */
            eng_nitro = (nitro_timer > 0) ? 1 : 0;
            uint32_t eng_hz = 62u + ((uint32_t)road_speed_fp * 85u) / 256u;
            if (eng_nitro) eng_hz += 38u;
            eng_inc = FREQ_TO_INC(eng_hz);

            if (invuln_timer > 0) invuln_timer--;
            if (shake_timer > 0) shake_timer--;
            if (banner_timer > 0) banner_timer--;

            /* 4. Spawn enemies & pickups */
            if (spawn_cd > 0) {
                spawn_cd--;
            } else {
                spawn_enemy();
                uint16_t min_cd = (distance_m > 4000) ? 13 : (uint16_t)(24 - (distance_m / 400));
                if (min_cd < 12) min_cd = 12;
                spawn_cd = (uint16_t)(min_cd + (rng_next() % 14));
            }

            if (item_cd > 0) {
                item_cd--;
            } else {
                spawn_item();
                item_cd = (uint16_t)(38 + (rng_next() % 35));
            }

            /* 5. Update enemies & collision detection */
            int px = player_x_fp >> 8;
            uint8_t dead = 0;

            for (int i = 0; i < MAX_ENEMIES; i++) {
                EnemyCar *e = &enemies[i];
                if (!e->active) continue;

                int32_t rel_vy = road_speed_fp - e->spd_fp;
                if (rel_vy < 320) rel_vy = 320;
                e->y_fp += rel_vy;

                /* Sport cars occasionally signal & weave to an adjacent lane */
                int ey = e->y_fp >> 8;
                if (e->kind == 2 && e->lane == e->target_lane && ey > 70 && ey < 135 && ((rng_next() & 127u) == 0)) {
                    int nl = e->lane + ((rng_next() & 1u) ? 1 : -1);
                    if (nl >= 0 && nl <= 3) e->target_lane = (int8_t)nl;
                }
                if (e->lane != e->target_lane) {
                    int32_t tx_fp = lane_center_x(e->target_lane, e->w) << 8;
                    if (e->x_fp < tx_fp) {
                        e->x_fp += 320;
                        if (e->x_fp >= tx_fp) { e->x_fp = tx_fp; e->lane = e->target_lane; }
                    } else {
                        e->x_fp -= 320;
                        if (e->x_fp <= tx_fp) { e->x_fp = tx_fp; e->lane = e->target_lane; }
                    }
                }

                int ex = e->x_fp >> 8;

                /* Forgiving hitbox (inset by 3 px) for great arcade feel */
                if (px + CAR_W - 3 > ex + 2 && px + 3 < ex + e->w - 2 &&
                    PLAYER_Y + CAR_H - 3 > ey + 2 && PLAYER_Y + 3 < ey + e->h - 2) {
                    if (nitro_timer > 0) {
                        /* Nitro Ram! Blast traffic car aside for bonus points! */
                        spawn_burst(ex + e->w / 2, ey + e->h / 2, 14, COL_CYAN, COL_YELLOW);
                        e->active = 0;
                        score += 100;
                        shake_timer = 4;
                        sfx_trigger_crash();
                        continue;
                    } else if (invuln_timer == 0) {
                        spawn_burst(px + CAR_W / 2, PLAYER_Y + 8, 16, COL_RED, COL_YELLOW);
                        e->active = 0;
                        shake_timer = 10;
                        invuln_timer = 55; /* ~1.6s grace */
                        road_speed_fp = 4 << 8;
                        sfx_trigger_crash();
                        if (hp > 1) {
                            hp--;
                        } else {
                            hp = 0;
                            dead = 1;
                        }
                        continue;
                    }
                }

                /* Overtake bonus when car safely clears player */
                if (!e->passed && ey > PLAYER_Y + CAR_H) {
                    e->passed = 1;
                    score += (nitro_timer > 0) ? 40u : 20u;
                    if (nitro_energy < 960) nitro_energy += 40;
                    sfx_trigger_overtake();
                }

                if (ey > ROAD_BOT + 16) {
                    e->active = 0;
                }
            }

            /* 6. Update pickups */
            for (int i = 0; i < MAX_ITEMS; i++) {
                PickupItem *it = &items[i];
                if (!it->active) continue;
                it->y_fp += road_speed_fp;
                int iy = it->y_fp >> 8;

                if (px + CAR_W > it->x && px < it->x + 14 &&
                    PLAYER_Y + CAR_H > iy && PLAYER_Y < iy + 14) {
                    if (it->kind == 0) {
                        score += 50;
                        if (nitro_energy <= 940) nitro_energy += 60;
                        spawn_burst(it->x + 7, iy + 7, 8, COL_GOLD, COL_WHITE);
                        sfx_trigger_coin();
                    } else if (it->kind == 1) {
                        nitro_energy += 350;
                        if (nitro_energy > 1000) nitro_energy = 1000;
                        score += 30;
                        spawn_burst(it->x + 7, iy + 7, 10, COL_CYAN, COL_WHITE);
                        sfx_trigger_nitro_pickup();
                    } else {
                        if (hp < 3) hp++;
                        score += 50;
                        spawn_burst(it->x + 7, iy + 7, 10, COL_GREEN, COL_WHITE);
                        sfx_trigger_nitro_pickup();
                    }
                    it->active = 0;
                    continue;
                }

                if (iy > ROAD_BOT + 16) it->active = 0;
            }

            /* 7. Update particles */
            for (int i = 0; i < MAX_PARTICLES; i++) {
                if (!particles[i].active) continue;
                particles[i].x_fp += particles[i].vx_fp;
                particles[i].y_fp += particles[i].vy_fp + (road_speed_fp >> 1);
                if (particles[i].life > 1) particles[i].life--;
                else particles[i].active = 0;
            }

            /* 8. Mid-frame extra touch poll + Render road + Update HUD */
            render_road_viewport();
            touch_poll();
            update_hud_and_controls();

            if (dead) {
                show_game_over();
                break;
            }

            /* 9. Pace frame smoothly using hardware DAC clock while pumping audio */
            uint32_t wait_guard = 60000;
            while ((int32_t)(g_audio_samples - next_frame_sample) < 0 && wait_guard--) {
                wd_clear();
                audio_pump();
            }
            next_frame_sample = g_audio_samples + FRAME_SAMPLES;
        }
    }
}
