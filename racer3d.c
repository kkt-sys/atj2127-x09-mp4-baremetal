/*
 * Bare-metal MIPS32 Pseudo-3D Third-Person Arcade Racer: OUTRUN X09
 * Target: Actions ATJ2127 (X09 / XLX-27530)
 * - Display: 240x320 RGB565 (GalaxyCore 8080 parallel LCD @ 0xc00d0000)
 *            Strip-buffered (240x16) flicker-free pseudo-3D chase-cam renderer
 * - Input:   CST816 Capacitive Touch (SW I2C GPIOA31 + GPIOB11, fixed from KEY.DRV 0x102c!)
 *            Auto SCL/SDA polarity probe + DisAutoSleep (0xFE=0xFF)
 *            Large < / NOS / > touch buttons + direct on-road touch steering + side keys
 * - Audio:   Zero-blocking interleaved 48kHz DAC synthesizer
 *            (Dynamic engine roar + turbo whine + synthwave driving bassline + SFX)
 */

#include <stdint.h>
#include <stddef.h>

#define MEM4(addr) (*(volatile uint32_t *)(addr))
#define MEM1(addr) (*(volatile uint8_t *)(addr))

#define LCD_W       240
#define LCD_H       320

#define HUD_H       28
#define VIEW_TOP    28
#define VIEW_BOT    264
#define VIEW_H      (VIEW_BOT - VIEW_TOP)   /* 236 px 3D viewport */
#define CTRL_TOP    264
#define CTRL_H      (LCD_H - CTRL_TOP)      /* 56 px touch deck */

#define STRIP_H     16

/* Road 3D projection constants */
#define BASE_HORIZON  98
#define MAX_ROAD_DY   176

/* ============================================================
 * Color Helpers & Synthwave / OutRun Palette
 * ============================================================ */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xf8u) << 8) | ((g & 0xfcu) << 3) | (b >> 3));
}

#define COL_BLACK       0x0000u
#define COL_WHITE       0xffffu
#define COL_HUD_BG      0x0843u
#define COL_HUD_LINE    0x1a53u
#define COL_YELLOW      0xffe0u
#define COL_GOLD        0xfe40u
#define COL_CYAN        0x07ffu
#define COL_RED         0xf8a4u
#define COL_GREEN       0x2f68u
#define COL_ORANGE      0xfbe2u

#define COL_GRASS_A     0x1344u  /* Bright daylight green */
#define COL_GRASS_B     0x0a83u  /* Darker green band */
#define COL_ROAD_A      0x39c8u  /* Warm asphalt light */
#define COL_ROAD_B      0x3187u  /* Warm asphalt dark */
#define COL_CURB_RED    0xe124u  /* Racing curb red */
#define COL_CURB_WHT    0xf7beu  /* Racing curb white */
#define COL_LANE_WHT    0xe71cu  /* Lane divider white */

/* ============================================================
 * Timing, Watchdog & RNG
 * ============================================================ */
static uint32_t rng_state = 0x21273D09u;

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
static uint32_t g_audio_samples = 0;
static uint8_t  dac_ch = 0;
static int32_t  dac_cur_s = 0;

/* Synth channels */
static uint32_t eng_phase = 0;
static uint32_t eng_inc = 0;
static uint8_t  eng_active = 0;
static uint8_t  eng_nitro = 0;
static uint8_t  eng_screech = 0;
static uint32_t turbo_phase = 0;

static uint8_t  bgm_active = 0;
static uint32_t bgm_phase = 0;
static uint32_t bgm_lead_phase = 0;
static uint32_t bgm_step_cnt = 0;
static uint8_t  bgm_step = 0;

static uint8_t  sfx_type = 0;
static uint32_t sfx_phase = 0;
static uint32_t sfx_inc = 0;
static int32_t  sfx_inc_delta = 0;
static uint32_t sfx_rem = 0;
static uint32_t sfx_total = 1;
static uint32_t sfx_next_inc = 0;
static uint32_t sfx_lfsr = 0xACE1u;

#define FREQ_TO_INC(hz) ((uint32_t)(hz) * 89478u)

/* 16-step OutRun-inspired Synthwave bass & arpeggio */
static const uint16_t BGM_BASS[16] = {
    110, 110, 220, 110,  147, 147, 294, 147,
    131, 131, 262, 131,  165, 165, 196, 147
};
static const uint16_t BGM_ARP[16] = {
    440, 0, 523, 659,  587, 0, 523, 440,
    523, 0, 659, 784,  659, 587, 523, 494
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

    /* 1. Car Engine + Turbo + Tire Drift Screech */
    if (eng_active && eng_inc > 0) {
        eng_phase += eng_inc;
        int32_t saw = (int32_t)(eng_phase >> 24) - 128;
        int32_t sq  = (eng_phase & 0x40000000u) ? 56 : -56;
        mix += (saw + sq) * (eng_nitro ? 14 : 10);

        if (eng_nitro) {
            turbo_phase += (eng_inc << 2) + eng_inc;
            mix += (turbo_phase & 0x80000000u) ? 1300 : -1300;
        } else if (eng_screech) {
            /* Subtle high tire drift chirp on sharp curves */
            turbo_phase += FREQ_TO_INC(1450);
            mix += (turbo_phase & 0x80000000u) ? 650 : -650;
        }
    }

    /* 2. Synthwave Bass + Arpeggio BGM */
    if (bgm_active) {
        if (++bgm_step_cnt >= 5600u) {
            bgm_step_cnt = 0;
            bgm_step = (uint8_t)((bgm_step + 1u) & 15u);
        }
        bgm_phase += FREQ_TO_INC(BGM_BASS[bgm_step]);
        if (bgm_step_cnt < 3600u) {
            int32_t env = (int32_t)(3600u - bgm_step_cnt) >> 1;
            mix += (bgm_phase & 0x80000000u) ? env : -env;
        }
        uint16_t arp_hz = BGM_ARP[bgm_step];
        if (arp_hz && bgm_step_cnt < 2600u) {
            bgm_lead_phase += FREQ_TO_INC(arp_hz);
            int32_t aenv = (int32_t)(2600u - bgm_step_cnt) >> 2;
            mix += (bgm_lead_phase & 0x80000000u) ? aenv : -aenv;
        }
    }

    /* 3. SFX Channel */
    if (sfx_rem > 0) {
        sfx_rem--;
        if (sfx_type == 1) {
            sfx_phase += sfx_inc;
            int32_t env = (int32_t)((sfx_rem * 6200u) / sfx_total);
            mix += (sfx_phase & 0x80000000u) ? env : -env;
        } else if (sfx_type == 2) {
            sfx_phase += sfx_inc;
            int32_t ninc = (int32_t)sfx_inc + sfx_inc_delta;
            if (ninc > 4000000) sfx_inc = (uint32_t)ninc;
            int32_t env = (int32_t)((sfx_rem * 6500u) / sfx_total);
            mix += (sfx_phase & 0x80000000u) ? env : -env;
        } else if (sfx_type == 3) {
            if ((sfx_rem & 3u) == 0) {
                uint32_t bit = ((sfx_lfsr >> 0) ^ (sfx_lfsr >> 2) ^ (sfx_lfsr >> 3) ^ (sfx_lfsr >> 5)) & 1u;
                sfx_lfsr = (sfx_lfsr >> 1) | (bit << 15);
            }
            sfx_phase += FREQ_TO_INC(70);
            int32_t env = (int32_t)((sfx_rem * 9200u) / sfx_total);
            int32_t nval = (sfx_lfsr & 1u) ? env : -env;
            int32_t thump = (sfx_phase & 0x80000000u) ? (env >> 1) : -(env >> 1);
            mix += nval + thump;
        } else if (sfx_type == 4) {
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

static void sfx_trigger_tone(uint32_t freq_hz, uint32_t ms) {
    sfx_type = 1;
    sfx_inc = FREQ_TO_INC(freq_hz);
    sfx_total = ms * 48u;
    if (sfx_total < 48u) sfx_total = 48u;
    sfx_rem = sfx_total;
}

static void sfx_trigger_coin(void) {
    sfx_type = 4;
    sfx_inc = FREQ_TO_INC(988);
    sfx_next_inc = FREQ_TO_INC(1319);
    sfx_total = 2200;
    sfx_rem = 2200;
}

static void sfx_trigger_powerup(void) {
    sfx_type = 2;
    sfx_inc = FREQ_TO_INC(500);
    sfx_inc_delta = 5600;
    sfx_total = 7200;
    sfx_rem = 7200;
}

static void sfx_trigger_nitro(void) {
    sfx_type = 2;
    sfx_inc = FREQ_TO_INC(260);
    sfx_inc_delta = 8800;
    sfx_total = 9600;
    sfx_rem = 9600;
}

static void sfx_trigger_crash(void) {
    sfx_type = 3;
    sfx_total = 16000;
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
static uint16_t strip_buf[STRIP_H][LCD_W]; /* 7,680 bytes */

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
 * Fixed CST816 Touch Driver (Exact pins from KEY.DRV 0x1010..0x102c!)
 *   Pin 0: GPIOA31 (0x80000000 @ 0xc0090004/00/08)
 *   Pin 1: GPIOB11 (0x00000800 @ 0xc0090018/14/1c)  <-- FIXED from 0x80000!
 *   Reset: GPIOA22 (0x00400000)
 * Auto-detects SCL/SDA assignment on first ACK and locks it!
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

static uint8_t  tp_pin_swap = 0;   /* 0: P0=SCL,P1=SDA | 1: P1=SCL,P0=SDA */
static uint8_t  tp_detected = 0;   /* 1 once CST816 ACKs */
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
    /* Exact factory KEY.DRV protocol: STOP after reg write, then fresh START for read */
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
        /* Keep CST816 awake permanently for zero-latency touch */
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
    /* If CST816 was asleep at boot, keep alternating pin order until first ACK */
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
    /* LRADC init */
    MEM4(0xc0020030) |= 0x20u;
    MEM1(0xc0020018) &= (uint8_t)~0x20u;
    MEM4(0xc0090030) |= 0x00030000u;

    /* Reset CST816 via GPIOA22 (exact timing from KEY.DRV 0x2400) */
    MEM4(0xc0090000) |= TP_RST_MASK;
    MEM4(0xc0090008) |= TP_RST_MASK;
    delay_ms_raw(5);
    MEM4(0xc0090008) &= ~TP_RST_MASK;
    delay_ms_raw(25);
    MEM4(0xc0090008) |= TP_RST_MASK;
    delay_ms_raw(45);

    /* Probe both (GPIOA31=SCL,GPIOB11=SDA) and swapped right after reset while CST816 is awake */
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

static uint8_t side_key_left(void)  { return (MEM1(0xc002003c) & 0x3fu) < 0x06u; }
static uint8_t side_key_right(void) { uint8_t v = MEM1(0xc002003c) & 0x3fu; return (v >= 0x06u && v < 0x10u); }
static uint8_t side_key_mid(void)   { return (MEM4(0xc0020054) & 0x80000000u) != idle_pwr_bit; }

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
        case ':': return 0x0020080u;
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
 * Strip-Buffer Primitives
 * ============================================================ */
static int cur_strip_y0 = 0;
static int cur_strip_h  = STRIP_H;

static __attribute__((noinline)) void sb_rect(int x, int y, int w, int h, uint16_t col) {
    if (w <= 0 || h <= 0) return;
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
 * Pseudo-3D Perspective Tables & World State
 * ============================================================ */
/* Precomputed per-dy depth (Z: 0..2560 where 2560=horizon, ~150=bottom) */
static uint16_t z_lut[MAX_ROAD_DY];
static uint16_t sky_grad[90];

static void init_3d_tables(void) {
    for (int dy = 0; dy < MAX_ROAD_DY; dy++) {
        int d = dy + 6;
        /* Z in road units: close ~150, horizon ~4000 */
        z_lut[dy] = (uint16_t)(26000u / (uint32_t)d);
    }
    /* Sunset Synthwave sky gradient: deep indigo -> magenta -> warm sunset gold */
    for (int i = 0; i < 90; i++) {
        uint8_t r, g, b;
        if (i < 42) {
            r = (uint8_t)(18 + i * 2);
            g = (uint8_t)(22 + i);
            b = (uint8_t)(88 + i * 2);
        } else {
            int k = i - 42; /* 0..47 */
            r = (uint8_t)(102 + (k * 150) / 48);
            g = (uint8_t)(64  + (k * 120) / 48);
            b = (uint8_t)(172 - (k * 110) / 48);
        }
        sky_grad[i] = rgb565(r, g, b);
    }
}

/* Track segments: { duration_z, curve (-120..+120), hill (-14..+14) } */
typedef struct {
    uint16_t len;
    int16_t  curve;
    int8_t   hill;
} TrackSeg;

static const TrackSeg TRACK[] = {
    { 3500,    0,   0 },   /* Warmup straight */
    { 4200,   75,  -8 },   /* Sweeping right uphill */
    { 2800,    0,  10 },   /* Crest downhill */
    { 4600,  -90,  -6 },   /* Sweeping left */
    { 3600,   95,   4 },   /* S-curve right */
    { 3400,  -85,  -9 },   /* S-curve left climb */
    { 3000,    0,  12 },   /* Fast downhill straight */
    { 4800,  115,   0 },   /* Hairpin right */
    { 4800, -115,  -5 },   /* Hairpin left */
};
#define NUM_SEGS (sizeof(TRACK) / sizeof(TRACK[0]))

/* Traffic cars & collectibles in 3D road space */
#define MAX_CARS      6
#define MAX_ITEMS     4
#define MAX_PARTICLES 20

/* Road lateral coordinates:
 * road_x = -1000 (left edge) .. 0 (center) .. +1000 (right edge)
 * 3 lanes: -620 (left), 0 (center), +620 (right)
 */
typedef struct {
    uint8_t active;
    uint8_t kind;      /* 0=taxi, 1=blue sedan, 2=green sport, 3=truck */
    uint8_t passed;
    int16_t road_x;    /* -750..+750 */
    int16_t target_x;
    int32_t z_rel;     /* distance ahead of player: 0 (player) .. 3600 (horizon) */
    int16_t speed;     /* forward Z speed per frame */
} Car3D;

typedef struct {
    uint8_t active;
    uint8_t kind;      /* 0=coin, 1=nitro, 2=repair */
    int16_t road_x;
    int32_t z_rel;
} Item3D;

typedef struct {
    uint8_t active;
    int16_t x_fp;
    int16_t y_fp;
    int16_t vx_fp;
    int16_t vy_fp;
    uint8_t life;
    uint16_t col;
} Particle;

static Car3D    cars[MAX_CARS];
static Item3D   items[MAX_ITEMS];
static Particle particles[MAX_PARTICLES];

/* Projected draw list (sorted far -> near) */
typedef struct {
    uint8_t  is_item;
    uint8_t  idx;
    int32_t  z;
    int16_t  sx;
    int16_t  sy;
    int16_t  w;
    int16_t  h;
} DrawObj;

static DrawObj draw_list[MAX_CARS + MAX_ITEMS];
static int     draw_count = 0;

/* Player & race state */
static int32_t  player_x;        /* -1150..+1150 (offroad if |x| > 960) */
static int16_t  steer_lean;      /* -100..+100 visual car tilt */
static int32_t  speed_val;       /* 0..180 (Z units/frame; ~180 => 360 km/h) */
static uint32_t world_z;
static int32_t  cur_curve_fp;    /* smoothed curve * 256 */
static int32_t  cur_hill_fp;     /* smoothed horizon offset * 256 */
static int32_t  bg_scroll;       /* parallax mountain/sun X offset */
static uint32_t seg_idx;
static uint32_t seg_rem;

static uint32_t score;
static uint32_t best_score = 0;
static uint8_t  hp;
static uint8_t  invuln_timer;
static uint8_t  shake_timer;
static uint16_t nitro_energy;    /* 0..1000 */
static uint8_t  nitro_timer;
static uint32_t frame_cnt;
static uint16_t spawn_cd;
static uint16_t item_cd;

/* UI caches */
static uint32_t ui_last_score;
static uint16_t ui_last_kmh;
static uint8_t  ui_last_hp;
static uint8_t  ui_last_sfx;
static uint8_t  ui_last_tp;
static uint8_t  ui_last_btn_l;
static uint8_t  ui_last_btn_r;
static uint16_t ui_last_nos_bar;
static uint8_t  ui_last_nos_st;

static uint8_t  prev_mute_tap = 0;
static uint8_t  prev_nos_tap  = 0;
static uint8_t  prev_mid_key  = 0;

/* ============================================================
 * Projection Helpers (3D Road Space -> 2D Screen Space)
 * ============================================================ */
static int cur_horizon_y = BASE_HORIZON;
static int cur_curve = 0; /* -120..+120 */

/* Compute screen center X and half road width for a scanline offset dy (0..MAX_ROAD_DY-1) */
static inline void road_geom_at_dy(int dy, int *out_cx, int *out_half_w) {
    int inv = 166 - dy;
    if (inv < 0) inv = 0;
    /* Curve bends strongly toward the horizon (quadratic in distance from bottom) */
    int curve_dx = (cur_curve * inv * inv) / 28000;
    int half_w   = 11 + (dy * 124) / 166;
    /* Player lateral shift pushes road horizontally proportional to road width */
    int cam_dx   = -(int)((player_x * (int32_t)half_w) / 1000);
    *out_cx     = 120 + cam_dx + curve_dx;
    *out_half_w = half_w;
}

/* Convert road depth z_rel (160..3600) to scanline dy, screen X, and road half_w */
static uint8_t project_z(int32_t z_rel, int16_t road_x, int *out_sx, int *out_sy, int *out_half_w) {
    if (z_rel < 155 || z_rel > 3600) return 0;
    int dy = (int)(26000 / z_rel) - 6;
    if (dy < 2 || dy >= (VIEW_BOT - cur_horizon_y)) return 0;
    int cx, hw;
    road_geom_at_dy(dy, &cx, &hw);
    *out_sx = cx + (int)((road_x * (int32_t)hw) / 1000);
    *out_sy = cur_horizon_y + dy;
    *out_half_w = hw;
    return 1;
}

/* ============================================================
 * 3D Sprite Renderers (Into Strip Buffer)
 * ============================================================ */

/* Roadside palm tree / neon billboard scaled by depth */
static void draw_roadside_prop(int sx, int sy, int hw, int side, uint8_t is_sign) {
    int h = (hw * 42) / 100;
    if (h < 6) return;
    int w = (h * 45) / 100;
    if (w < 4) w = 4;

    if (is_sign) {
        /* Racing chevron / neon light post */
        int pw = h / 12 + 1;
        sb_rect(sx - pw / 2, sy - h, pw, h, rgb565(150, 160, 180));
        int bw = w + 4;
        int bh = h / 3 + 2;
        uint16_t bg = (side < 0) ? rgb565(225, 45, 75) : rgb565(30, 160, 245);
        sb_rect(sx - bw / 2, sy - h, bw, bh, COL_WHITE);
        sb_rect(sx - bw / 2 + 1, sy - h + 1, bw - 2, bh - 2, bg);
    } else {
        /* California palm tree */
        int tw = h / 9 + 2;
        sb_rect(sx - tw / 2, sy - (h * 3) / 4, tw, (h * 3) / 4, rgb565(125, 78, 38));
        int top_y = sy - h;
        int cw = w + 6;
        int ch = h / 3 + 3;
        sb_rect(sx - cw / 2, top_y + 2, cw, ch, rgb565(20, 145, 52));
        sb_rect(sx - cw / 3, top_y, (cw * 2) / 3, ch - 1, rgb565(52, 210, 82));
    }
}

/* 3D Traffic Car (Rear-view perspective) */
static void draw_3d_enemy(const DrawObj *o) {
    const Car3D *e = &cars[o->idx];
    int w = o->w;
    int h = o->h;
    int x = o->sx - w / 2;
    int y = o->sy - h;

    /* Ground shadow */
    sb_rect(x - 2, o->sy - 2, w + 4, 4, rgb565(16, 18, 24));

    /* Rear tires */
    int tw = (w / 5) + 1;
    int th = (h / 4) + 1;
    sb_rect(x + 1, o->sy - th, tw, th, rgb565(18, 20, 24));
    sb_rect(x + w - tw - 1, o->sy - th, tw, th, rgb565(18, 20, 24));

    if (e->kind == 3) {
        /* Big Cargo Truck rear view */
        sb_rect(x, y, w, h - th / 2, rgb565(215, 222, 232));
        sb_rect(x + 2, y + 2, w - 4, h - th / 2 - 4, rgb565(240, 244, 248));
        /* Orange top header & red warning bar */
        sb_rect(x + 2, y + 2, w - 4, h / 5 + 1, rgb565(235, 95, 25));
        sb_rect(x + 2, o->sy - th - 3, w - 4, 3, rgb565(225, 45, 40));
        /* Tail lights */
        int lw = w / 5 + 1;
        sb_rect(x + 2, o->sy - th - 2, lw, 3, COL_RED);
        sb_rect(x + w - lw - 2, o->sy - th - 2, lw, 3, COL_RED);
        return;
    }

    uint16_t main_c, roof_c, dark_c;
    if (e->kind == 0) {
        main_c = rgb565(245, 195, 20);
        roof_c = rgb565(255, 228, 95);
        dark_c = rgb565(175, 128, 12);
    } else if (e->kind == 1) {
        main_c = rgb565(45, 135, 235);
        roof_c = rgb565(100, 185, 255);
        dark_c = rgb565(25, 80, 155);
    } else {
        main_c = rgb565(35, 215, 95);
        roof_c = rgb565(105, 245, 150);
        dark_c = rgb565(18, 135, 55);
    }

    /* Upper cabin (narrower trapezoid feel) */
    int cab_in = w / 6 + 1;
    int cab_h  = (h * 45) / 100;
    sb_rect(x + cab_in, y, w - cab_in * 2, cab_h, roof_c);
    /* Rear tinted windshield */
    if (w >= 14) {
        sb_rect(x + cab_in + 2, y + 2, w - cab_in * 2 - 4, cab_h - 3, rgb565(40, 85, 135));
    }

    /* Lower wide rear body & bumper */
    int body_y = y + cab_h;
    int body_h = h - cab_h - th / 2;
    if (body_h < 3) body_h = 3;
    sb_rect(x, body_y, w, body_h, main_c);
    sb_rect(x, body_y + body_h - 3, w, 3, dark_c);

    /* Bright red rear tail lights + license plate */
    int lw = w / 5 + 1;
    int lh = (body_h / 3) + 1;
    sb_rect(x + 1, body_y + 2, lw, lh, rgb565(255, 45, 45));
    sb_rect(x + w - lw - 1, body_y + 2, lw, lh, rgb565(255, 45, 45));
    if (w >= 16) {
        sb_rect(x + w / 2 - 3, body_y + 3, 6, 3, COL_WHITE);
    }
}

/* 3D Collectible Coin / Nitro / Repair */
static void draw_3d_item(const DrawObj *o) {
    const Item3D *it = &items[o->idx];
    int sz = o->w;
    if (sz < 4) sz = 4;
    int x = o->sx - sz / 2;
    int y = o->sy - sz - 2;

    /* Floating ground shadow */
    sb_rect(x + 1, o->sy - 1, sz - 2, 2, rgb565(16, 18, 24));

    if (it->kind == 0) {
        /* Spinning Gold Coin */
        int spin = (int)((frame_cnt >> 2) & 3u);
        int cw = (spin == 0) ? sz : (spin == 2) ? (sz / 2 + 1) : ((sz * 3) / 4);
        int ox = o->sx - cw / 2;
        sb_rect(ox, y, cw, sz, rgb565(215, 145, 10));
        if (cw > 2 && sz > 2) sb_rect(ox + 1, y + 1, cw - 2, sz - 2, COL_GOLD);
    } else if (it->kind == 1) {
        /* Cyan Nitro Bottle */
        uint16_t gc = (frame_cnt & 4u) ? COL_CYAN : COL_WHITE;
        sb_rect(x, y, sz, sz, rgb565(15, 100, 200));
        if (sz > 3) sb_rect(x + 2, y + 2, sz - 4, sz - 4, gc);
    } else {
        /* Green Repair Kit */
        sb_rect(x, y, sz, sz, COL_WHITE);
        if (sz > 2) sb_rect(x + 1, y + 1, sz - 2, sz - 2, rgb565(25, 190, 75));
        if (sz >= 8) {
            sb_rect(o->sx - 1, y + 2, 2, sz - 4, COL_WHITE);
            sb_rect(x + 2, y + sz / 2 - 1, sz - 4, 2, COL_WHITE);
        }
    }
}

/* ============================================================
 * Foreground Third-Person Chase-Cam Player Supercar (66 x 38 px!)
 * ============================================================ */
static void draw_chase_player_car(int shake_x) {
    /* Subtle engine bounce + steering lean */
    int bounce = (speed_val > 25) ? (int)((frame_cnt >> 1) & 1u) : 0;
    int lean_px = steer_lean / 14; /* -7..+7 px body tilt shift */
    int cx = 120 + shake_x + (lean_px >> 1);
    int by = 256 + bounce; /* Rear wheels touch y = 256 */

    /* Nitro blue shield halo */
    if (nitro_timer > 0) {
        uint16_t aura = (frame_cnt & 2u) ? COL_CYAN : COL_WHITE;
        sb_rect(cx - 36, by - 40, 72, 2, aura);
        sb_rect(cx - 36, by - 40, 2, 42, aura);
        sb_rect(cx + 34, by - 40, 2, 42, aura);
    }

    /* Wide ground shadow under chassis */
    sb_rect(cx - 34, by - 4, 68, 6, rgb565(12, 14, 20));

    /* Wide slick rear tires with animated tread */
    uint16_t tire_c  = rgb565(14, 16, 20);
    uint16_t tread_c = rgb565(56, 60, 70);
    sb_rect(cx - 32, by - 14, 12, 15, tire_c);
    sb_rect(cx + 20, by - 14, 12, 15, tire_c);
    int tr = (int)((frame_cnt * 2u) & 3u);
    sb_rect(cx - 31, by - 12 + tr, 10, 2, tread_c);
    sb_rect(cx - 31, by - 6  + tr, 10, 2, tread_c);
    sb_rect(cx + 21, by - 12 + tr, 10, 2, tread_c);
    sb_rect(cx + 21, by - 6  + tr, 10, 2, tread_c);

    /* Supercar body palette (Ferrari Crimson / Turbo Neon Red) */
    uint16_t body_hi   = nitro_timer ? rgb565(255, 130, 150) : rgb565(255, 95, 85);
    uint16_t body_main = nitro_timer ? rgb565(255, 45, 85)   : rgb565(230, 28, 38);
    uint16_t body_dark = rgb565(145, 14, 22);

    /* Roof & sleek tapered rear cockpit (shifts with lean for genuine 3D cornering feel!) */
    int rx = cx + (lean_px >> 1);
    sb_rect(rx - 17, by - 37, 34, 4, body_hi);                      /* Roof top */
    sb_rect(rx - 20, by - 33, 40, 10, rgb565(24, 34, 52));          /* Rear glass frame */
    sb_rect(rx - 18, by - 32, 36, 8,  rgb565(58, 175, 235));        /* Tinted rear window */
    sb_rect(rx - 15, by - 31, 10, 2,  COL_WHITE);                   /* Sky reflection on glass */

    /* Twin white racing stripes across roof & rear deck */
    sb_rect(rx - 5, by - 37, 3, 5, COL_WHITE);
    sb_rect(rx + 2, by - 37, 3, 5, COL_WHITE);

    /* Wide sculpted rear haunches / engine deck */
    sb_rect(cx - 28, by - 23, 56, 6, body_hi);
    sb_rect(cx - 32, by - 18, 64, 12, body_main);
    sb_rect(cx - 30, by - 8,  60, 4,  body_dark);                   /* Lower rear diffuser */

    /* Center black engine louvers & racing stripes */
    sb_rect(cx - 10, by - 22, 20, 4, rgb565(28, 30, 38));
    sb_rect(cx - 5,  by - 18, 3, 10, COL_WHITE);
    sb_rect(cx + 2,  by - 18, 3, 10, COL_WHITE);

    /* Big carbon GT rear spoiler wing */
    sb_rect(cx - 26, by - 25, 3, 5, rgb565(24, 26, 32));            /* Left strut */
    sb_rect(cx + 23, by - 25, 3, 5, rgb565(24, 26, 32));            /* Right strut */
    sb_rect(cx - 31, by - 28, 62, 4, rgb565(28, 32, 42));           /* Main wing */
    sb_rect(cx - 30, by - 27, 60, 2, COL_GOLD);                     /* Gold aero trim */

    /* Iconic glowing LED rear tail lights */
    uint16_t tl_l = (steer_lean < -35 && (frame_cnt & 4u)) ? COL_YELLOW : rgb565(255, 35, 35);
    uint16_t tl_r = (steer_lean >  35 && (frame_cnt & 4u)) ? COL_YELLOW : rgb565(255, 35, 35);
    sb_rect(cx - 29, by - 16, 14, 5, rgb565(120, 12, 16));
    sb_rect(cx - 28, by - 15, 12, 3, tl_l);
    sb_rect(cx + 15, by - 16, 14, 5, rgb565(120, 12, 16));
    sb_rect(cx + 16, by - 15, 12, 3, tl_r);

    /* License plate "X09" center accent */
    sb_rect(cx - 8, by - 14, 16, 5, COL_WHITE);
    sb_rect(cx - 6, by - 13, 12, 3, rgb565(25, 55, 130));

    /* Quad exhaust pipes & dynamic afterburner flames */
    sb_rect(cx - 20, by - 7, 5, 4, rgb565(90, 95, 110));
    sb_rect(cx + 15, by - 7, 5, 4, rgb565(90, 95, 110));

    if (nitro_timer > 0) {
        int fl = 7 + (int)((frame_cnt * 3u) & 5u);
        sb_rect(cx - 21, by - 4, 7, fl, COL_CYAN);
        sb_rect(cx - 19, by - 4, 3, fl - 2, COL_WHITE);
        sb_rect(cx + 14, by - 4, 7, fl, COL_CYAN);
        sb_rect(cx + 16, by - 4, 3, fl - 2, COL_WHITE);
    } else if (speed_val > 80 && (frame_cnt & 2u)) {
        sb_rect(cx - 19, by - 4, 3, 4, COL_ORANGE);
        sb_rect(cx + 16, by - 4, 3, 4, COL_ORANGE);
    }

    /* Drift tire smoke when cornering hard */
    if (eng_screech) {
        int sm = (int)(frame_cnt & 3u);
        sb_rect(cx - 35 - sm, by - 5, 6, 4, rgb565(200, 205, 215));
        sb_rect(cx + 29 + sm, by - 5, 6, 4, rgb565(200, 205, 215));
    }
}

/* ============================================================
 * Build Sorted Draw List & Render Full 3D Viewport Strip-by-Strip
 * ============================================================ */
static void prepare_draw_list(void) {
    draw_count = 0;

    for (int i = 0; i < MAX_CARS; i++) {
        if (!cars[i].active) continue;
        int sx, sy, hw;
        if (!project_z(cars[i].z_rel, cars[i].road_x, &sx, &sy, &hw)) continue;
        int w = (hw * (cars[i].kind == 3 ? 46 : 38)) / 100;
        int h = (hw * (cars[i].kind == 3 ? 44 : 26)) / 100;
        if (w < 6) w = 6;
        if (h < 5) h = 5;
        DrawObj *o = &draw_list[draw_count++];
        o->is_item = 0;
        o->idx = (uint8_t)i;
        o->z = cars[i].z_rel;
        o->sx = (int16_t)sx;
        o->sy = (int16_t)sy;
        o->w = (int16_t)w;
        o->h = (int16_t)h;
    }

    for (int i = 0; i < MAX_ITEMS; i++) {
        if (!items[i].active) continue;
        int sx, sy, hw;
        if (!project_z(items[i].z_rel, items[i].road_x, &sx, &sy, &hw)) continue;
        int sz = (hw * 18) / 100;
        if (sz < 4) sz = 4;
        DrawObj *o = &draw_list[draw_count++];
        o->is_item = 1;
        o->idx = (uint8_t)i;
        o->z = items[i].z_rel;
        o->sx = (int16_t)sx;
        o->sy = (int16_t)sy;
        o->w = (int16_t)sz;
        o->h = (int16_t)sz;
    }

    /* Insertion sort far -> near (descending Z) */
    for (int i = 1; i < draw_count; i++) {
        DrawObj key = draw_list[i];
        int j = i - 1;
        while (j >= 0 && draw_list[j].z < key.z) {
            draw_list[j + 1] = draw_list[j];
            j--;
        }
        draw_list[j + 1] = key;
    }
}

/* Precomputed roadside props per frame (6 pairs of palms/signs) */
typedef struct {
    int16_t sx_l, sx_r, sy, hw;
    uint8_t is_sign;
} PropPair;
static PropPair prop_list[6];
static int prop_count = 0;

static void prepare_props(void) {
    prop_count = 0;
    const int32_t SPACING = 560;
    int32_t offset = (int32_t)(world_z % (uint32_t)SPACING);
    for (int k = 5; k >= 0; k--) {
        int32_t z = (k + 1) * SPACING - offset;
        int sx_c, sy, hw;
        if (!project_z(z, 0, &sx_c, &sy, &hw)) continue;
        int off_x = (hw * 135) / 100 + 4;
        PropPair *p = &prop_list[prop_count++];
        p->sx_l = (int16_t)(sx_c - off_x);
        p->sx_r = (int16_t)(sx_c + off_x);
        p->sy   = (int16_t)sy;
        p->hw   = (int16_t)hw;
        uint32_t seg_id = (world_z + (uint32_t)z) / (uint32_t)SPACING;
        p->is_sign = (uint8_t)((seg_id & 3u) == 0);
    }
}

static void render_3d_viewport(void) {
    cur_horizon_y = BASE_HORIZON + (cur_hill_fp >> 8);
    if (cur_horizon_y < 82)  cur_horizon_y = 82;
    if (cur_horizon_y > 116) cur_horizon_y = 116;
    cur_curve = cur_curve_fp >> 8;

    int shake_x = (shake_timer > 0) ? ((shake_timer & 1u) ? 4 : -4) : 0;
    uint8_t show_player = (invuln_timer == 0) || ((invuln_timer & 2u) != 0);

    prepare_props();
    prepare_draw_list();

    int sun_cx = 120 + ((bg_scroll >> 3) % 240);
    while (sun_cx < 20)  sun_cx += 240;
    while (sun_cx > 220) sun_cx -= 240;
    int sun_cy = cur_horizon_y - 16;

    for (int sy = VIEW_TOP; sy < VIEW_BOT; sy += STRIP_H) {
        int sh = VIEW_BOT - sy;
        if (sh > STRIP_H) sh = STRIP_H;
        cur_strip_y0 = sy;
        cur_strip_h  = sh;

        /* 1. Render Sky + Sunset Sun + Parallax Mountains OR 3D Road scanlines */
        for (int ly = 0; ly < sh; ly++) {
            int y = sy + ly;
            uint16_t *row = strip_buf[ly];

            if (y < cur_horizon_y) {
                /* Sunset gradient sky */
                int gi = ((y - VIEW_TOP) * 89) / (cur_horizon_y - VIEW_TOP + 1);
                if (gi < 0) gi = 0;
                if (gi > 89) gi = 89;
                uint16_t sc = sky_grad[gi];
                for (int x = 0; x < LCD_W; x++) row[x] = sc;

                /* Retro synthwave striped sun near horizon */
                int sdy = y - sun_cy;
                if (sdy >= -22 && sdy <= 22) {
                    /* Horizontal synthwave scan-slits on bottom half of sun */
                    if (sdy < 4 || ((sdy & 3) != 0)) {
                        int span = 22 - (sdy * sdy) / 23;
                        if (span > 0) {
                            uint16_t sun_c = (sdy < 0) ? rgb565(255, 235, 95) : rgb565(255, 130, 55);
                            int x0 = sun_cx - span;
                            int x1 = sun_cx + span;
                            if (x0 < 0) x0 = 0;
                            if (x1 > LCD_W) x1 = LCD_W;
                            for (int x = x0; x < x1; x++) row[x] = sun_c;
                        }
                    }
                }

                /* Parallax mountain silhouette band (22 px above horizon, shift-only fast) */
                int mdy = cur_horizon_y - y;
                if (mdy <= 22) {
                    uint16_t mcol = (mdy <= 8) ? rgb565(42, 22, 68) : rgb565(68, 34, 98);
                    int s1 = bg_scroll >> 1;
                    int s2 = bg_scroll >> 2;
                    for (int x = 0; x < LCD_W; x++) {
                        int wx = (x - s1) & 63;
                        int peak = (wx < 32) ? wx : (64 - wx);
                        int h1 = (peak * 18) >> 5;
                        int wx2 = (x + 25 - s2) & 127;
                        int peak2 = (wx2 < 64) ? wx2 : (128 - wx2);
                        int h2 = (peak2 * 22) >> 6;
                        int mh = (h1 > h2) ? h1 : h2;
                        if (mdy <= mh) row[x] = mcol;
                    }
                }
            } else {
                /* 3D Perspective Road Scanline */
                int dy = y - cur_horizon_y;
                if (dy >= MAX_ROAD_DY) dy = MAX_ROAD_DY - 1;

                uint32_t wz = world_z + z_lut[dy];
                uint8_t band = (uint8_t)((wz >> 7) & 1u);

                int cx, hw;
                road_geom_at_dy(dy, &cx, &hw);
                cx += shake_x;

                int curb_w = (hw >> 3) + 2;
                int x_road_l = cx - hw;
                int x_road_r = cx + hw;
                int x_curb_l = x_road_l - curb_w;
                int x_curb_r = x_road_r + curb_w;

                uint16_t grass_c = band ? COL_GRASS_A : COL_GRASS_B;
                uint16_t curb_c  = band ? COL_CURB_RED : COL_CURB_WHT;
                uint16_t road_c  = band ? COL_ROAD_A : COL_ROAD_B;

                /* Clamp segments safely to [0, LCD_W] */
                int p0 = x_curb_l; if (p0 < 0) p0 = 0; if (p0 > LCD_W) p0 = LCD_W;
                int p1 = x_road_l; if (p1 < 0) p1 = 0; if (p1 > LCD_W) p1 = LCD_W;
                int p2 = x_road_r; if (p2 < 0) p2 = 0; if (p2 > LCD_W) p2 = LCD_W;
                int p3 = x_curb_r; if (p3 < 0) p3 = 0; if (p3 > LCD_W) p3 = LCD_W;

                for (int x = 0;  x < p0;    x++) row[x] = grass_c;
                for (int x = p0; x < p1;    x++) row[x] = curb_c;
                for (int x = p1; x < p2;    x++) row[x] = road_c;
                for (int x = p2; x < p3;    x++) row[x] = curb_c;
                for (int x = p3; x < LCD_W; x++) row[x] = grass_c;

                /* 3-lane dashed perspective dividers (at -1/3 and +1/3 road width) */
                if (band && hw >= 18) {
                    int lw = (hw > 80) ? 3 : (hw > 42 ? 2 : 1);
                    int d3 = hw / 3;
                    int lx1 = cx - d3;
                    int lx2 = cx + d3;
                    for (int k = 0; k < lw; k++) {
                        if (lx1 + k >= 0 && lx1 + k < LCD_W) row[lx1 + k] = COL_LANE_WHT;
                        if (lx2 + k >= 0 && lx2 + k < LCD_W) row[lx2 + k] = COL_LANE_WHT;
                    }
                }
            }
        }

        audio_pump();

        /* 2. Draw roadside palms & signs (far -> near) */
        for (int i = 0; i < prop_count; i++) {
            const PropPair *p = &prop_list[i];
            draw_roadside_prop(p->sx_l + shake_x, p->sy, p->hw, -1, p->is_sign);
            draw_roadside_prop(p->sx_r + shake_x, p->sy, p->hw, +1, p->is_sign);
        }

        /* 3. Draw 3D cars & pickups sorted far -> near */
        for (int i = 0; i < draw_count; i++) {
            const DrawObj *o = &draw_list[i];
            if (o->is_item) draw_3d_item(o);
            else            draw_3d_enemy(o);
        }

        /* 4. Nitro radial speed streaks on screen edges */
        if (nitro_timer > 0) {
            uint16_t sc = rgb565(120, 240, 255);
            for (int k = 0; k < 4; k++) {
                int sx = (k & 1) ? (6 + k * 5) : (LCD_W - 10 - k * 5);
                int sty = (int)(((frame_cnt * 27u + (uint32_t)k * 61u) % (uint32_t)VIEW_H) + VIEW_TOP);
                sb_rect(sx, sty, 2, 18, sc);
            }
        }

        /* 5. Foreground 3rd-person chase-cam player supercar */
        if (show_player) {
            draw_chase_player_car(shake_x);
        }

        /* 6. Sparks & crash particles */
        for (int i = 0; i < MAX_PARTICLES; i++) {
            if (particles[i].active) {
                int ptx = (particles[i].x_fp >> 4) + shake_x;
                int pty = (particles[i].y_fp >> 4);
                int sz  = (particles[i].life > 8) ? 5 : 3;
                sb_rect(ptx, pty, sz, sz, particles[i].col);
            }
        }

        /* 7. Visual touch indicator dot when touching directly on 3D road */
        if (tp_down && tp_y >= VIEW_TOP && tp_y < VIEW_BOT) {
            sb_rect((int)tp_x - 5, (int)tp_y - 1, 11, 3, COL_CYAN);
            sb_rect((int)tp_x - 1, (int)tp_y - 5, 3, 11, COL_CYAN);
        }

        flush_strip((uint16_t)sy, (uint16_t)sh);
    }
}

/* ============================================================
 * HUD & Big Touch Control Deck (<  |  NOS  |  >)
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
    uint16_t bg = sound_enabled ? rgb565(18, 92, 62) : rgb565(92, 24, 30);
    uint16_t bd = sound_enabled ? rgb565(80, 245, 155) : rgb565(255, 95, 105);
    fill_rect(206, 3, 31, 21, bg);
    draw_frame(206, 3, 31, 21, bd);
    draw_text(211, 10, sound_enabled ? "SFX" : "OFF", 1, COL_WHITE, bg);
}

static void draw_tp_badge(void) {
    uint16_t bg = tp_detected ? rgb565(15, 78, 125) : rgb565(42, 42, 52);
    uint16_t fg = tp_detected ? COL_CYAN : rgb565(140, 140, 155);
    fill_rect(182, 3, 21, 21, bg);
    draw_frame(182, 3, 21, 21, fg);
    draw_text(186, 10, "TP", 1, fg, bg);
}

static void draw_steer_btn(uint8_t is_right, uint8_t pressed) {
    uint16_t x = is_right ? 158 : 4;
    uint16_t y = CTRL_TOP + 5;
    uint16_t w = 78, h = 46;
    uint16_t bg = pressed ? rgb565(35, 145, 240) : rgb565(20, 30, 56);
    uint16_t bd = pressed ? COL_WHITE : rgb565(75, 145, 225);
    fill_rect(x, y, w, h, bg);
    draw_frame(x, y, w, h, bd);
    draw_text((uint16_t)(x + 30), (uint16_t)(y + 13), is_right ? ">" : "<", 4, COL_WHITE, bg);
}

static void draw_static_chrome(void) {
    /* Compact top HUD bar */
    fill_rect(0, 0, LCD_W, HUD_H, COL_HUD_BG);
    fill_rect(0, HUD_H - 2, LCD_W, 2, COL_HUD_LINE);
    draw_text(4, 2, "SCORE", 1, rgb565(145, 190, 240), COL_HUD_BG);
    draw_text(86, 2, "KM/H", 1, rgb565(145, 190, 240), COL_HUD_BG);
    draw_tp_badge();
    draw_sfx_badge();

    /* Bottom Touch Deck */
    fill_rect(0, CTRL_TOP, LCD_W, CTRL_H, COL_HUD_BG);
    fill_rect(0, CTRL_TOP, LCD_W, 2, COL_HUD_LINE);

    ui_last_score   = 0xffffffffu;
    ui_last_kmh     = 0xffffu;
    ui_last_hp      = 0xffu;
    ui_last_sfx     = sound_enabled;
    ui_last_tp      = tp_detected;
    ui_last_btn_l   = 0xffu;
    ui_last_btn_r   = 0xffu;
    ui_last_nos_bar = 0xffffu;
    ui_last_nos_st  = 0xffu;
}

static void update_hud_and_controls(uint8_t btn_l, uint8_t btn_r) {
    if (score != ui_last_score) {
        ui_last_score = score;
        draw_number(4, 11, score, 6, 2, COL_GOLD, COL_HUD_BG);
    }

    uint16_t kmh = (uint16_t)(speed_val * 2);
    if (kmh != ui_last_kmh) {
        ui_last_kmh = kmh;
        uint16_t scol = (nitro_timer > 0) ? COL_CYAN : (kmh >= 250 ? COL_ORANGE : COL_GREEN);
        draw_number(84, 11, kmh, 3, 2, scol, COL_HUD_BG);
    }

    if (hp != ui_last_hp) {
        ui_last_hp = hp;
        fill_rect(128, 8, 50, 14, COL_HUD_BG);
        for (uint8_t i = 0; i < 3; i++) {
            draw_heart((uint16_t)(130 + i * 16), 10, i < hp);
        }
    }

    if (tp_detected != ui_last_tp) {
        ui_last_tp = tp_detected;
        draw_tp_badge();
    }

    if (sound_enabled != ui_last_sfx) {
        ui_last_sfx = sound_enabled;
        draw_sfx_badge();
    }

    if (btn_l != ui_last_btn_l) {
        ui_last_btn_l = btn_l;
        draw_steer_btn(0, btn_l);
    }
    if (btn_r != ui_last_btn_r) {
        ui_last_btn_r = btn_r;
        draw_steer_btn(1, btn_r);
    }

    /* Center NOS Button (x=86..154, w=68, h=46) */
    uint16_t bar_w = (uint16_t)((nitro_energy * 56u) / 1000u);
    uint8_t  nos_st = (nitro_timer > 0) ? 2 : (nitro_energy >= 250 ? 1 : 0);
    if (bar_w != ui_last_nos_bar || nos_st != ui_last_nos_st) {
        ui_last_nos_bar = bar_w;
        ui_last_nos_st  = nos_st;

        uint16_t bg = (nos_st == 2) ? rgb565(0, 165, 245)
                    : (nos_st == 1) ? rgb565(18, 76, 155)
                                    : rgb565(28, 32, 48);
        uint16_t bd = (nos_st == 2) ? COL_WHITE
                    : (nos_st == 1) ? COL_CYAN
                                    : rgb565(75, 85, 110);
        fill_rect(86, CTRL_TOP + 5, 68, 46, bg);
        draw_frame(86, CTRL_TOP + 5, 68, 46, bd);
        draw_text(102, CTRL_TOP + 12, "NOS", 2, (nos_st > 0) ? COL_WHITE : rgb565(135, 145, 165), bg);

        fill_rect(92, CTRL_TOP + 32, 56, 11, rgb565(10, 16, 30));
        if (bar_w > 0) {
            uint16_t bc = (nos_st == 2) ? COL_WHITE : (nos_st == 1 ? COL_CYAN : rgb565(190, 125, 35));
            fill_rect(92, CTRL_TOP + 32, bar_w, 11, bc);
        }
        draw_frame(92, CTRL_TOP + 32, 56, 11, rgb565(90, 150, 210));
    }
}

/* ============================================================
 * Particle, Traffic & Pickup Spawners
 * ============================================================ */
static void spawn_burst(int sx, int sy, int count, uint16_t c1, uint16_t c2) {
    int n = 0;
    for (int i = 0; i < MAX_PARTICLES && n < count; i++) {
        if (!particles[i].active) {
            particles[i].active = 1;
            particles[i].x_fp = (int16_t)(sx << 4);
            particles[i].y_fp = (int16_t)(sy << 4);
            particles[i].vx_fp = (int16_t)(((int32_t)(rng_next() % 13) - 6) * 14);
            particles[i].vy_fp = (int16_t)(((int32_t)(rng_next() % 11) - 7) * 14);
            particles[i].life = (uint8_t)(10 + (rng_next() % 10));
            particles[i].col = (n & 1) ? c1 : c2;
            n++;
        }
    }
}

static const int16_t LANE_X[3] = { -620, 0, 620 };

static void spawn_car(void) {
    int slot = -1;
    for (int i = 0; i < MAX_CARS; i++) {
        if (!cars[i].active) { slot = i; break; }
    }
    if (slot < 0) return;

    /* Ensure we NEVER block all 3 lanes simultaneously near the horizon */
    uint8_t mask = 0;
    for (int i = 0; i < MAX_CARS; i++) {
        if (cars[i].active && cars[i].z_rel > 2200) {
            int l = (cars[i].road_x < -300) ? 0 : (cars[i].road_x > 300 ? 2 : 1);
            mask |= (uint8_t)(1u << l);
        }
    }
    if (((mask & 1) != 0) + ((mask & 2) != 0) + ((mask & 4) != 0) >= 2) return;

    int lane = (int)(rng_next() % 3);
    for (int t = 0; t < 3; t++) {
        if (!(mask & (1u << lane))) break;
        lane = (lane + 1) % 3;
    }
    if (mask & (1u << lane)) return;

    uint8_t r = (uint8_t)(rng_next() % 100);
    uint8_t kind = (r < 32) ? 0 : (r < 64) ? 1 : (r < 84) ? 2 : 3;

    Car3D *c = &cars[slot];
    c->active = 1;
    c->kind = kind;
    c->passed = 0;
    c->road_x = LANE_X[lane];
    c->target_x = c->road_x;
    c->z_rel = 3500;
    if (kind == 3)      c->speed = 46;
    else if (kind == 2) c->speed = 76;
    else                c->speed = (int16_t)(56 + (rng_next() % 18));
}

static void spawn_item(void) {
    int slot = -1;
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (!items[i].active) { slot = i; break; }
    }
    if (slot < 0) return;

    int lane = (int)(rng_next() % 3);
    uint8_t r = (uint8_t)(rng_next() % 100);
    uint8_t kind = 0;
    if (hp < 3 && r < 15) kind = 2;
    else if (r < 45)      kind = 1;
    else                  kind = 0;

    items[slot].active = 1;
    items[slot].kind = kind;
    items[slot].road_x = LANE_X[lane];
    items[slot].z_rel = 3500;
}

/* ============================================================
 * Title, Countdown & Game Over Screens
 * ============================================================ */
static void show_title_screen(void) {
    eng_active = 0;
    bgm_active = 0;

    /* Sunset gradient backdrop */
    for (int y = 0; y < 170; y++) {
        int gi = (y * 89) / 170;
        fill_rect(0, (uint16_t)y, LCD_W, 1, sky_grad[gi]);
    }
    fill_rect(0, 170, LCD_W, LCD_H - 170, rgb565(12, 16, 32));
    /* Neon horizon glow line */
    fill_rect(0, 168, LCD_W, 3, rgb565(255, 80, 180));

    draw_text(15, 24, "OUTRUN", 6, rgb565(255, 225, 65), sky_grad[12]);
    draw_text(34, 68, "3D X09", 5, COL_CYAN, sky_grad[36]);

    fill_rect(14, 118, 212, 96, rgb565(14, 20, 42));
    draw_frame(14, 118, 212, 96, COL_CYAN);
    draw_text(30, 128, "TOUCH < > STEER", 2, COL_WHITE, rgb565(14, 20, 42));
    draw_text(30, 150, "OR DRAG ON ROAD", 2, COL_GOLD,  rgb565(14, 20, 42));
    draw_text(30, 172, "TAP NOS BOOST! ", 2, COL_CYAN,  rgb565(14, 20, 42));
    draw_text(30, 194, tp_detected ? "TOUCH: READY!  " : "TOUCH: TAP WAKE",
              2, tp_detected ? COL_GREEN : COL_ORANGE, rgb565(14, 20, 42));

    if (best_score > 0) {
        draw_text(44, 224, "BEST", 2, rgb565(175, 205, 245), rgb565(12, 16, 32));
        draw_number(106, 224, best_score, 6, 2, COL_GOLD, rgb565(12, 16, 32));
    }

    fill_rect(26, 254, 188, 48, rgb565(24, 148, 76));
    draw_frame(26, 254, 188, 48, COL_WHITE);
    draw_text(54, 272, "TAP TO RACE", 2, COL_WHITE, rgb565(24, 148, 76));

    audio_wait_ms(180);
    for (;;) {
        touch_poll();
        if (!tp_down && !side_key_left() && !side_key_right() && !side_key_mid()) break;
        audio_wait_ms(15);
    }

    uint32_t blink = 0;
    uint8_t prev_det = tp_detected;
    for (;;) {
        wd_clear();
        rng_next();
        touch_poll();
        if (tp_detected != prev_det) {
            prev_det = tp_detected;
            draw_text(30, 194, "TOUCH: READY!  ", 2, COL_GREEN, rgb565(14, 20, 42));
        }
        if (tp_down || side_key_left() || side_key_right() || side_key_mid()) {
            sfx_trigger_tone(880, 75);
            break;
        }
        if ((++blink & 15u) == 0) {
            uint8_t on = (blink & 16u) != 0;
            uint16_t bg = on ? rgb565(24, 148, 76) : rgb565(42, 190, 98);
            fill_rect(26, 254, 188, 48, bg);
            draw_frame(26, 254, 188, 48, COL_WHITE);
            draw_text(54, 272, "TAP TO RACE", 2, COL_WHITE, bg);
        }
        audio_wait_ms(20);
    }
}

static void reset_race(void) {
    for (int i = 0; i < MAX_CARS; i++) cars[i].active = 0;
    for (int i = 0; i < MAX_ITEMS; i++) items[i].active = 0;
    for (int i = 0; i < MAX_PARTICLES; i++) particles[i].active = 0;

    player_x = 0;
    steer_lean = 0;
    speed_val = 0;
    world_z = 0;
    cur_curve_fp = 0;
    cur_hill_fp = 0;
    bg_scroll = 0;
    seg_idx = 0;
    seg_rem = TRACK[0].len;

    score = 0;
    hp = 3;
    invuln_timer = 0;
    shake_timer = 0;
    nitro_energy = 500;
    nitro_timer = 0;
    frame_cnt = 0;
    spawn_cd = 20;
    item_cd = 35;

    draw_static_chrome();
    update_hud_and_controls(0, 0);
    render_3d_viewport();

    /* 3 - 2 - 1 - GO! Launch Countdown */
    eng_active = 1;
    eng_nitro = 0;
    eng_screech = 0;
    eng_inc = FREQ_TO_INC(55);
    bgm_active = 0;

    static const char *cd_str[4] = { "3", "2", "1", "GO!" };
    static const uint16_t cd_col[4] = { COL_RED, COL_ORANGE, COL_YELLOW, COL_GREEN };
    static const uint16_t cd_hz[4]  = { 440, 440, 440, 880 };

    for (int s = 0; s < 4; s++) {
        render_3d_viewport();
        fill_rect(76, 112, 88, 52, rgb565(14, 18, 36));
        draw_frame(76, 112, 88, 52, cd_col[s]);
        if (s < 3) draw_text(108, 124, cd_str[s], 5, cd_col[s], rgb565(14, 18, 36));
        else       draw_text(86,  126, cd_str[s], 4, cd_col[s], rgb565(14, 18, 36));
        sfx_trigger_tone(cd_hz[s], (s == 3) ? 160 : 90);
        audio_wait_ms((s == 3) ? 240 : 350);
    }

    speed_val = 65;
    bgm_step = 0;
    bgm_step_cnt = 0;
    bgm_active = 1;
}

static void show_game_over(void) {
    eng_active = 0;
    bgm_active = 0;
    if (score > best_score) best_score = score;

    uint16_t bx = 26, by = 78, bw = 188, bh = 140;
    fill_rect(bx, by, bw, bh, rgb565(24, 10, 22));
    draw_frame(bx, by, bw, bh, rgb565(255, 70, 85));
    draw_frame((uint16_t)(bx + 1), (uint16_t)(by + 1), (uint16_t)(bw - 2), (uint16_t)(bh - 2), COL_ORANGE);

    draw_text((uint16_t)(bx + 14), (uint16_t)(by + 14), "RACE OVER", 3, rgb565(255, 85, 100), rgb565(24, 10, 22));
    draw_text((uint16_t)(bx + 18), (uint16_t)(by + 50), "SCORE", 2, rgb565(180, 200, 235), rgb565(24, 10, 22));
    draw_number((uint16_t)(bx + 90), (uint16_t)(by + 50), score, 6, 2, COL_GOLD, rgb565(24, 10, 22));

    draw_text((uint16_t)(bx + 18), (uint16_t)(by + 74), "BEST ", 2, rgb565(180, 200, 235), rgb565(24, 10, 22));
    draw_number((uint16_t)(bx + 90), (uint16_t)(by + 74), best_score, 6, 2, COL_CYAN, rgb565(24, 10, 22));

    fill_rect((uint16_t)(bx + 22), (uint16_t)(by + 102), (uint16_t)(bw - 44), 28, rgb565(28, 145, 75));
    draw_frame((uint16_t)(bx + 22), (uint16_t)(by + 102), (uint16_t)(bw - 44), 28, COL_WHITE);
    draw_text((uint16_t)(bx + 40), (uint16_t)(by + 111), "TAP RETRY", 2, COL_WHITE, rgb565(28, 145, 75));

    sfx_trigger_gameover();
    audio_wait_ms(450);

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

static void try_activate_nitro(void) {
    if (nitro_timer == 0 && nitro_energy >= 250) {
        nitro_timer = 72; /* ~2.2 seconds */
        sfx_trigger_nitro();
    }
}

/* ============================================================
 * Entry Point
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

    init_3d_tables();
    lcd_init();
    input_init();
    audio_init();

    show_title_screen();

    for (;;) {
        reset_race();

        /* Pace at 30 ms / frame (~33 FPS) driven by 48 kHz DAC hardware clock */
        const uint32_t FRAME_SAMPLES = 30u * 48u;
        uint32_t next_frame_sample = g_audio_samples + FRAME_SAMPLES;

        for (;;) {
            wd_clear();
            rng_next();
            frame_cnt++;

            /* 1. Poll Touch & Physical Side Keys */
            touch_poll();

            uint8_t mute_tap = (tp_down && tp_y < HUD_H + 8 && tp_x >= 198);
            if (mute_tap && !prev_mute_tap) {
                sound_enabled = !sound_enabled;
                speaker_pa_set(sound_enabled);
            }
            prev_mute_tap = mute_tap;

            uint8_t nos_tap = (tp_down && tp_y >= CTRL_TOP && tp_x >= 84 && tp_x <= 156);
            if (nos_tap && !prev_nos_tap) {
                try_activate_nitro();
            }
            prev_nos_tap = nos_tap;

            uint8_t cur_mid = side_key_mid();
            if (cur_mid && !prev_mid_key) {
                try_activate_nitro();
            }
            prev_mid_key = cur_mid;

            /* Steering:
             * - Bottom left button (x < 84) -> steer left
             * - Bottom right button (x > 156) -> steer right
             * - Direct drag anywhere on 3D road -> car tracks finger smoothly!
             * - Side physical + / - keys also steer
             */
            uint8_t btn_l = 0, btn_r = 0;
            int32_t steer_cmd = 0; /* -100 .. +100 */

            if (tp_down && !mute_tap && !nos_tap) {
                if (tp_y >= CTRL_TOP) {
                    if (tp_x < 84)       { steer_cmd = -100; btn_l = 1; }
                    else if (tp_x > 156) { steer_cmd = +100; btn_r = 1; }
                } else if (tp_y >= VIEW_TOP) {
                    /* Direct finger steering on road viewport */
                    int32_t target_rx = (((int32_t)tp_x - 120) * 1000) / 96;
                    if (target_rx < -950) target_rx = -950;
                    if (target_rx >  950) target_rx =  950;
                    int32_t diff = target_rx - player_x;
                    steer_cmd = diff / 5;
                    if (steer_cmd >  100) steer_cmd =  100;
                    if (steer_cmd < -100) steer_cmd = -100;
                    if (steer_cmd < -20) btn_l = 1;
                    else if (steer_cmd > 20) btn_r = 1;
                }
            }
            if (steer_cmd == 0) {
                if (side_key_left())  { steer_cmd = -100; btn_l = 1; }
                if (side_key_right()) { steer_cmd = +100; btn_r = 1; }
            }

            /* Smooth visual body lean */
            steer_lean = (int16_t)(steer_lean + ((steer_cmd - steer_lean) >> 2));

            /* Apply steering + realistic cornering centrifugal drift */
            int32_t steer_delta = (steer_cmd * 72) / 100;
            int32_t centrifugal = -((cur_curve_fp >> 8) * speed_val) / 360;
            player_x += steer_delta + centrifugal;
            if (player_x < -1180) player_x = -1180;
            if (player_x >  1180) player_x =  1180;

            /* 2. Track Progression (Curves & Hills) */
            int32_t target_curve_fp = (int32_t)TRACK[seg_idx].curve << 8;
            int32_t target_hill_fp  = (int32_t)TRACK[seg_idx].hill << 8;
            cur_curve_fp += (target_curve_fp - cur_curve_fp) >> 4;
            cur_hill_fp  += (target_hill_fp  - cur_hill_fp) >> 4;

            /* Parallax sky/mountain scroll proportional to curve * speed */
            bg_scroll -= ((cur_curve_fp >> 8) * speed_val) / 280;

            /* 3. Speed, Off-road Penalty, Nitro & Audio Pitch */
            uint8_t offroad = (player_x < -980 || player_x > 980);
            int32_t max_spd = 115 + (int32_t)(world_z / 18000u) * 5;
            if (max_spd > 142) max_spd = 142;

            if (nitro_timer > 0) {
                nitro_timer--;
                if (nitro_energy >= 6) nitro_energy -= 6;
                else nitro_energy = 0;
                int32_t target_s = 180; /* 360 KM/H! */
                speed_val += (target_s - speed_val) >> 2;
            } else {
                if (nitro_energy < 1000 && (frame_cnt & 1u) == 0) nitro_energy += 2;
                int32_t target_s = offroad ? 72 : max_spd;
                if (speed_val < target_s) speed_val += 3;
                else if (speed_val > target_s) speed_val -= 4;
            }
            if (offroad && speed_val > 65 && (frame_cnt & 3u) == 0) {
                shake_timer = 1; /* Gravel rumble on grass */
            }

            world_z += (uint32_t)speed_val;
            if (seg_rem > (uint32_t)speed_val) {
                seg_rem -= (uint32_t)speed_val;
            } else {
                seg_idx = (seg_idx + 1u) % NUM_SEGS;
                seg_rem = TRACK[seg_idx].len;
            }

            score += (nitro_timer > 0) ? 2u : 1u;

            /* Engine sound pitch & drift tire screech */
            eng_nitro = (nitro_timer > 0) ? 1 : 0;
            int abs_curve = (cur_curve_fp < 0) ? -(cur_curve_fp >> 8) : (cur_curve_fp >> 8);
            int abs_lean  = (steer_lean < 0) ? -steer_lean : steer_lean;
            eng_screech = (speed_val > 105 && abs_curve > 60 && abs_lean > 55) ? 1 : 0;
            uint32_t eng_hz = 55u + (uint32_t)speed_val;
            if (eng_nitro) eng_hz += 45u;
            eng_inc = FREQ_TO_INC(eng_hz);

            if (invuln_timer > 0) invuln_timer--;
            if (shake_timer > 0) shake_timer--;

            /* 4. Spawn 3D Cars & Pickups */
            if (spawn_cd > 0) {
                spawn_cd--;
            } else {
                spawn_car();
                uint16_t base_cd = (world_z > 80000u) ? 16 : 26;
                spawn_cd = (uint16_t)(base_cd + (rng_next() % 16));
            }
            if (item_cd > 0) {
                item_cd--;
            } else {
                spawn_item();
                item_cd = (uint16_t)(34 + (rng_next() % 30));
            }

            /* 5. Update 3D Traffic & Collisions */
            uint8_t dead = 0;
            for (int i = 0; i < MAX_CARS; i++) {
                Car3D *c = &cars[i];
                if (!c->active) continue;

                int32_t rel_spd = speed_val - c->speed;
                if (rel_spd < 18) rel_spd = 18;
                c->z_rel -= rel_spd;

                /* Green sports car occasionally switches lanes in the mid-distance */
                if (c->kind == 2 && c->road_x == c->target_x && c->z_rel > 900 && c->z_rel < 2000 && ((rng_next() & 127u) == 0)) {
                    c->target_x = LANE_X[rng_next() % 3];
                }
                if (c->road_x < c->target_x) {
                    c->road_x += 18;
                    if (c->road_x > c->target_x) c->road_x = c->target_x;
                } else if (c->road_x > c->target_x) {
                    c->road_x -= 18;
                    if (c->road_x < c->target_x) c->road_x = c->target_x;
                }

                /* Collision check near player car Z band (140..270) */
                if (c->z_rel >= 140 && c->z_rel <= 270) {
                    int32_t dx = c->road_x - player_x;
                    if (dx < 0) dx = -dx;
                    int32_t hit_w = (c->kind == 3) ? 330 : 290;
                    if (dx < hit_w) {
                        if (nitro_timer > 0) {
                            /* Nitro smash! */
                            spawn_burst(120 + (int)((c->road_x - player_x) / 8), 220, 14, COL_CYAN, COL_YELLOW);
                            c->active = 0;
                            score += 100;
                            shake_timer = 5;
                            sfx_trigger_crash();
                            continue;
                        } else if (invuln_timer == 0) {
                            spawn_burst(120, 224, 16, COL_RED, COL_YELLOW);
                            c->active = 0;
                            shake_timer = 10;
                            invuln_timer = 55;
                            speed_val = 45;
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
                }

                /* Overtake bonus */
                if (!c->passed && c->z_rel < 140) {
                    c->passed = 1;
                    score += (nitro_timer > 0) ? 40u : 25u;
                    if (nitro_energy < 960) nitro_energy += 40;
                }

                if (c->z_rel < 80) c->active = 0;
            }

            /* 6. Update 3D Pickups */
            for (int i = 0; i < MAX_ITEMS; i++) {
                Item3D *it = &items[i];
                if (!it->active) continue;
                it->z_rel -= speed_val;

                if (it->z_rel >= 130 && it->z_rel <= 290) {
                    int32_t dx = it->road_x - player_x;
                    if (dx < 0) dx = -dx;
                    if (dx < 310) {
                        if (it->kind == 0) {
                            score += 50;
                            if (nitro_energy <= 935) nitro_energy += 65;
                            spawn_burst(120, 218, 8, COL_GOLD, COL_WHITE);
                            sfx_trigger_coin();
                        } else if (it->kind == 1) {
                            nitro_energy += 350;
                            if (nitro_energy > 1000) nitro_energy = 1000;
                            score += 30;
                            spawn_burst(120, 218, 10, COL_CYAN, COL_WHITE);
                            sfx_trigger_powerup();
                        } else {
                            if (hp < 3) hp++;
                            score += 50;
                            spawn_burst(120, 218, 10, COL_GREEN, COL_WHITE);
                            sfx_trigger_powerup();
                        }
                        it->active = 0;
                        continue;
                    }
                }
                if (it->z_rel < 80) it->active = 0;
            }

            /* 7. Update Particles */
            for (int i = 0; i < MAX_PARTICLES; i++) {
                if (!particles[i].active) continue;
                particles[i].x_fp = (int16_t)(particles[i].x_fp + particles[i].vx_fp);
                particles[i].y_fp = (int16_t)(particles[i].y_fp + particles[i].vy_fp);
                if (particles[i].life > 1) particles[i].life--;
                else particles[i].active = 0;
            }

            /* 8. Render 3D Viewport & Update Touch Deck */
            render_3d_viewport();
            touch_poll();
            update_hud_and_controls(btn_l, btn_r);

            if (dead) {
                show_game_over();
                break;
            }

            /* 9. Hardware Audio-Clock Frame Pacing */
            uint32_t guard = 60000;
            while ((int32_t)(g_audio_samples - next_frame_sample) < 0 && guard--) {
                wd_clear();
                audio_pump();
            }
            next_frame_sample = g_audio_samples + FRAME_SAMPLES;
        }
    }
}
