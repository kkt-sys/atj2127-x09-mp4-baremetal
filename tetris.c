/*
 * Bare-metal MIPS32 Color Tetris with 8-bit Sound Effects
 * Target: Actions ATJ2127 (X09 / XLX-27530)
 * - Display: 240x320 RGB565 (GalaxyCore 8080 parallel LCD @ 0xc00d0000)
 * - Input:   CST816 Capacitive Touch (SW I2C GPIOA31/GPIOB19) + Side LRADC/Power Keys
 * - Audio:   ATJ2127 On-chip DAC + PA (0xc0050000) + External Speaker PA (GPIOB1)
 */

#include <stdint.h>
#include <stddef.h>

#define MEM4(addr) (*(volatile uint32_t *)(addr))
#define MEM1(addr) (*(volatile uint8_t *)(addr))

#define LCD_W 240
#define LCD_H 320

/* Board geometry: 10 cols x 18 rows, each cell 14x13 px */
#define COLS 10
#define ROWS 18
#define CELL_W 14
#define CELL_H 13
#define BOARD_X 8
#define BOARD_Y 28

/* ============================================================
 * Timing & Watchdog
 * ============================================================ */
static inline void wd_clear(void) {
    MEM4(0xc012001c) |= 1u;
}

static void delay_loops(uint32_t n) {
    while (n--) {
        __asm__ __volatile__("");
    }
}

static void delay_ms(uint32_t ms) {
    while (ms--) {
        wd_clear();
        delay_loops(8000);
    }
}

/* ============================================================
 * LCD Driver (extracted from X09 DRV_LCD.DRV)
 * ============================================================ */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xf8u) << 8) | ((g & 0xfcu) << 3) | (b >> 3));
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
    delay_loops(30);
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
        if ((i & 0xfffu) == 0) wd_clear();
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

static void backlight_on(uint8_t level) {
    MEM4(0xc0000008) |= 0x00010000u;
    MEM4(0xc0000000) |= 0x00001000u;
    MEM4(0xc0000028) |= 1u;
    MEM4(0xc0000028) = (MEM4(0xc0000028) & ~0x1feu) | 0x1eu;
    MEM4(0xc0090028) |= 0x10u;
    delay_ms(15);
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
    delay_ms(30);
    MEM4(0xc0090008) &= ~1u;
    delay_ms(30);
    MEM4(0xc0090008) |= 1u;
    delay_ms(50);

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
        else if (seq[i] == 0xde) { i++; delay_ms(seq[i++]); }
        else { lcd_data(seq[i++]); }
    }
    backlight_on(11);
}

/* ============================================================
 * Audio DAC + External Speaker PA Driver (from AUD_DEV.DRV & CONFIG.AP)
 * ============================================================ */
static uint8_t sound_enabled = 1;

static void speaker_pa_set(uint8_t on) {
    /* External speaker amp enable: GPIOA1 (from CONFIG.AP 0x20f34) + GPIOB1 */
    MEM4(0xc0090004) &= ~0x2u;  /* GPIOA1 INEN = 0 */
    MEM4(0xc0090000) |= 0x2u;   /* GPIOA1 OUTEN = 1 */
    MEM4(0xc0090018) &= ~0x2u;  /* GPIOB1 INEN = 0 */
    MEM4(0xc0090014) |= 0x2u;   /* GPIOB1 OUTEN = 1 */
    if (on) {
        MEM4(0xc0090008) |= 0x2u;
        MEM4(0xc009001c) |= 0x2u;
    } else {
        MEM4(0xc0090008) &= ~0x2u;
        MEM4(0xc009001c) &= ~0x2u;
    }
}

static void dac_write_sample(int32_t s) {
    uint32_t guard = 40000;
    while ((MEM4(0xc0050004) & 0x10u) && --guard) {
        wd_clear();
    }
    MEM4(0xc0050008) = (uint32_t)s;
}

static void audio_init(void) {
    /* 1. Enable DAC clock & release reset (from AUD_DEV.DRV) */
    MEM4(0xc0000008) |= 0x2000u;
    MEM4(0xc0000000) |= 0x0800u;

    /* 2. Configure Audio PLL: 48 kHz (0x0d00 = EN | CLKSRC_48K | DIV0) */
    MEM4(0xc000010c) = 0x0c00u;
    MEM4(0xc000010c) |= 0x0100u;
    delay_ms(5);

    /* 3. On-chip PA & analog DAC power-up (AUD_DEV.DRV 0x1b044dac..0x1b044ef4) */
    MEM4(0xc0050010) |= 0x00000800u; /* Non-direct-drive PA mode (PAMODE=0) */
    MEM4(0xc0050000) = 0x00000003u;
    MEM4(0xc0050004) = 0x1bc00001u;
    MEM4(0xc0050010) |= 0xc0000000u; /* DACL/DACR enable */
    MEM4(0xc0050010) |= 0x20000000u; /* PA bias enable */
    MEM4(0xc0050010) &= 0xffc0ffffu; /* Mute analog vol during ramp */
    MEM4(0xc0050014) |= 0x00004000u;
    MEM4(0xc0050014) = (MEM4(0xc0050014) & ~0x3000u) | 0x3000u;
    delay_ms(10);
    MEM4(0xc0050010) |= 0x00400000u; /* PA enable */
    delay_ms(10);
    MEM4(0xc0050014) |= 0x00008000u;
    delay_ms(10);
    MEM4(0xc0050014) |= 0x00000200u;
    MEM4(0xc0050014) &= ~0x0000c000u;

    /* 4. Unmute & configure DAC digital path (AUD_DEV.DRV enable_dac 0x1b064dcc..0x1b064f0a) */
    MEM4(0xc0050010) = (MEM4(0xc0050010) & 0xfcffffffu) | 0x01000000u;
    MEM4(0xc0050010) &= ~0x000007f8u; /* Clear mute/attenuation mask bits */
    MEM4(0xc0050010) |= 0x04000000u;  /* PA unmute */
    MEM4(0xc0050010) = (MEM4(0xc0050010) & 0xffc0ffffu) | (38u << 16); /* Analog vol 38/63 */

    /* Digital volume register (AUD_DEV.DRV 0x1b0a4c00): bits 5:0 = 0x3f (0dB max) */
    MEM4(0xc0050018) = (MEM4(0xc0050018) & ~0x3fu) | 0x3fu;

    /* Enable DAC digital core & FIFO CPU-write mode */
    MEM4(0xc0050000) = 0x00000003u;
    MEM4(0xc0050004) = (MEM4(0xc0050004) & 0xf00ffff0u) | 0x8bc00001u;

    /* 5. Turn on external speaker amp (GPIOA1 + GPIOB1) */
    speaker_pa_set(1);
    delay_ms(15);

    /* Flush silence to stabilize DAC */
    for (int i = 0; i < 64; i++) {
        dac_write_sample(0);
        dac_write_sample(0);
    }
}

/* Synthesize retro 8-bit square wave tone with smooth decay */
static void play_tone(uint32_t freq_hz, uint32_t dur_ms, uint32_t vol_shift) {
    if (!sound_enabled || freq_hz == 0) return;
    /* Effective sample rate ~44100 Hz stereo (2 writes per frame) */
    const uint32_t sr = 44100;
    uint32_t total_frames = (sr * dur_ms) / 1000;
    uint32_t half_period = sr / (freq_hz * 2);
    if (half_period < 2) half_period = 2;

    uint32_t cnt = 0;
    int32_t sign = 1;
    int32_t base_amp = (int32_t)(0x28000000u >> vol_shift);
    uint32_t half_frames = total_frames >> 1;
    if (half_frames == 0) half_frames = 1;

    for (uint32_t f = 0; f < total_frames; f++) {
        if ((f & 0xffu) == 0) wd_clear();
        /* Pure 32-bit linear decay envelope in second half */
        int32_t amp = base_amp;
        if (f > half_frames) {
            uint32_t rem = total_frames - f;
            uint32_t scale256 = (rem << 8) / half_frames;
            amp = (int32_t)(((uint32_t)base_amp >> 8) * scale256);
        }
        int32_t s = sign > 0 ? amp : -amp;
        dac_write_sample(s);
        dac_write_sample(s);
        if (++cnt >= half_period) {
            cnt = 0;
            sign = -sign;
        }
    }
    for (int i = 0; i < 16; i++) {
        dac_write_sample(0);
        dac_write_sample(0);
    }
}

static void sfx_move(void)   { play_tone(780, 14, 2); }
static void sfx_rotate(void) { play_tone(587, 16, 2); play_tone(880, 20, 2); }
static void sfx_drop(void)   { play_tone(220, 22, 1); play_tone(150, 26, 2); }
static void sfx_clear(uint32_t lines) {
    play_tone(523, 38, 1);
    play_tone(659, 38, 1);
    play_tone(784, 42, 1);
    if (lines >= 2) play_tone(1046, 70, 1);
    if (lines >= 4) { play_tone(1318, 60, 1); play_tone(1568, 95, 1); }
}
static void sfx_start(void) {
    play_tone(659, 65, 1);
    play_tone(494, 40, 1);
    play_tone(523, 40, 1);
    play_tone(587, 65, 1);
    play_tone(523, 40, 1);
    play_tone(494, 40, 1);
    play_tone(440, 90, 1);
}
static void sfx_gameover(void) {
    play_tone(440, 80, 1);
    play_tone(392, 80, 1);
    play_tone(349, 80, 1);
    play_tone(262, 170, 1);
}

/* ============================================================
 * Input Driver: Side LRADC/Power Keys + CST816 SW I2C Touch
 * ============================================================ */
#define TP_SCL_MASK 0x80000000u  /* GPIOA31 */
#define TP_SDA_MASK 0x00080000u  /* GPIOB19 */
#define TP_RST_MASK 0x00400000u  /* GPIOA22 */

static inline void i2c_delay(void) { delay_loops(35); }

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
    return b;
}

static void input_init(void) {
    /* LRADC init (from KEY.DRV 0x29025088) */
    MEM4(0xc0020030) |= 0x20u;
    MEM1(0xc0020018) &= (uint8_t)~0x20u;
    MEM4(0xc0090030) |= 0x00030000u;

    /* Reset CST816 touch controller via GPIOA22 */
    MEM4(0xc0090000) |= TP_RST_MASK;
    MEM4(0xc0090008) |= TP_RST_MASK;
    delay_ms(5);
    MEM4(0xc0090008) &= ~TP_RST_MASK;
    delay_ms(20);
    MEM4(0xc0090008) |= TP_RST_MASK;
    delay_ms(50);

    scl_high();
    sda_out_high();

    /* Sample idle state of middle power/lock key (0xc0020054 bit 31) */
    delay_ms(20);
    idle_pwr_bit = MEM4(0xc0020054) & 0x80000000u;
}

static uint8_t touch_read(uint16_t *tx, uint16_t *ty) {
    uint8_t buf[5];
    i2c_start();
    if (!i2c_write_byte(0x2a)) { i2c_stop(); return 0; }
    if (!i2c_write_byte(0x02)) { i2c_stop(); return 0; }
    i2c_start();
    if (!i2c_write_byte(0x2b)) { i2c_stop(); return 0; }
    for (int i = 0; i < 5; i++) {
        buf[i] = i2c_read_byte(i < 4);
    }
    i2c_stop();

    if (buf[0] == 0 || buf[0] == 0xff) return 0;
    *tx = (uint16_t)(((buf[1] & 0x0fu) << 8) | buf[2]);
    *ty = (uint16_t)(((buf[3] & 0x0fu) << 8) | buf[4]);
    return 1;
}

/* Logical actions */
enum {
    ACT_NONE = 0,
    ACT_LEFT = 1,
    ACT_RIGHT = 2,
    ACT_ROTATE = 3,
    ACT_DOWN = 4,
    ACT_MUTE = 5
};

static uint8_t read_input_raw(uint16_t *out_tx, uint16_t *out_ty) {
    /* 1. Capacitive touch buttons (highest priority for instant response) */
    uint16_t tx = 0, ty = 0;
    if (touch_read(&tx, &ty)) {
        if (out_tx) *out_tx = tx;
        if (out_ty) *out_ty = ty;
        if (ty >= 262) {
            if (tx < 60)       return ACT_LEFT;
            else if (tx < 120) return ACT_ROTATE;
            else if (tx < 180) return ACT_DOWN;
            else               return ACT_RIGHT;
        }
        /* Mute toggle box on right panel */
        if (tx >= 156 && ty >= 216 && ty <= 258) {
            return ACT_MUTE;
        }
        /* Direct tap on playfield: left/right/center=rotate */
        if (ty >= 30 && ty < 262 && tx < 156) {
            if (tx < 52)       return ACT_LEFT;
            else if (tx > 104) return ACT_RIGHT;
            else               return ACT_ROTATE;
        }
    }

    /* 2. Side physical keys (LRADC + middle lock/power key) */
    uint8_t adc = MEM1(0xc002003c) & 0x3fu;
    if (adc < 0x06u) return ACT_LEFT;
    if (adc < 0x10u) return ACT_RIGHT;
    if ((MEM4(0xc0020054) & 0x80000000u) != idle_pwr_bit) return ACT_ROTATE;

    return ACT_NONE;
}

/* ============================================================
 * Compact Original 5x5 Pixel Font & UI Drawing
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
        case '!': return 0x0421004u;
        case '<': return 0x0222082u;
        case '>': return 0x0820888u;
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
                fill_rect(cx + c * sc, y + r * sc, sc, sc, col);
            }
        }
        cx += 6 * sc;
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
 * Tetris Core Logic
 * ============================================================ */
/* 7 Tetrominoes x 4 rotations, 4x4 bitmasks (MSB = row 0 col 0) */
static const uint16_t SHAPES[7][4] = {
    { 0x0f00, 0x2222, 0x00f0, 0x4444 }, /* I */
    { 0x6600, 0x6600, 0x6600, 0x6600 }, /* O */
    { 0x4e00, 0x4640, 0x0e40, 0x4c40 }, /* T */
    { 0x6c00, 0x4620, 0x06c0, 0x8c40 }, /* S */
    { 0xc600, 0x2640, 0x0c60, 0x4c80 }, /* Z */
    { 0x8e00, 0x6440, 0x0e20, 0x44c0 }, /* J */
    { 0x2e00, 0x4460, 0x0e80, 0xc440 }  /* L */
};

static uint16_t piece_color(uint8_t id) {
    switch (id) {
        case 1: return rgb565(0, 230, 255);   /* I - Cyan */
        case 2: return rgb565(255, 220, 40);  /* O - Yellow */
        case 3: return rgb565(190, 70, 255);  /* T - Purple */
        case 4: return rgb565(60, 235, 95);   /* S - Green */
        case 5: return rgb565(255, 65, 75);   /* Z - Red */
        case 6: return rgb565(55, 130, 255);  /* J - Blue */
        case 7: return rgb565(255, 150, 35);  /* L - Orange */
        default: return rgb565(14, 18, 34);
    }
}

static uint16_t piece_hi(uint8_t id) {
    switch (id) {
        case 1: return rgb565(150, 255, 255);
        case 2: return rgb565(255, 250, 170);
        case 3: return rgb565(235, 170, 255);
        case 4: return rgb565(175, 255, 190);
        case 5: return rgb565(255, 175, 180);
        case 6: return rgb565(165, 205, 255);
        case 7: return rgb565(255, 215, 150);
        default: return rgb565(26, 32, 54);
    }
}

static uint8_t board[ROWS][COLS];
static uint8_t disp_prev[ROWS][COLS];

static int cur_type, cur_rot, cur_x, cur_y;
static int next_type;
static uint32_t score, lines_total, level;
static uint32_t rng_state = 0x2127CAFEu;

static uint32_t rng_next(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static int shape_cell(int t, int r, int cx, int cy) {
    return (SHAPES[t][r] & (0x8000u >> (cy * 4 + cx))) != 0;
}

static int collides(int t, int r, int px, int py) {
    for (int cy = 0; cy < 4; cy++) {
        for (int cx = 0; cx < 4; cx++) {
            if (!shape_cell(t, r, cx, cy)) continue;
            int bx = px + cx;
            int by = py + cy;
            if (bx < 0 || bx >= COLS || by >= ROWS) return 1;
            if (by >= 0 && board[by][bx]) return 1;
        }
    }
    return 0;
}

static void draw_cell(int bx, int by, uint8_t val) {
    uint16_t px = (uint16_t)(BOARD_X + bx * CELL_W);
    uint16_t py = (uint16_t)(BOARD_Y + by * CELL_H);

    if (val == 0) {
        /* Empty grid cell with subtle dot */
        fill_rect(px, py, CELL_W, CELL_H, rgb565(14, 18, 34));
        fill_rect(px + CELL_W - 1, py + CELL_H - 1, 1, 1, rgb565(32, 42, 72));
    } else if (val >= 16) {
        /* Ghost piece outline */
        uint16_t c = piece_color(val - 16);
        fill_rect(px, py, CELL_W, CELL_H, rgb565(18, 24, 44));
        draw_frame(px + 1, py + 1, CELL_W - 2, CELL_H - 2, c);
    } else {
        /* 3D beveled block */
        uint16_t main_c = piece_color(val);
        uint16_t hi_c = piece_hi(val);
        uint16_t dark_c = rgb565(10, 12, 22);
        fill_rect(px, py, CELL_W, CELL_H, dark_c);
        fill_rect(px + 1, py + 1, CELL_W - 2, CELL_H - 2, main_c);
        fill_rect(px + 1, py + 1, CELL_W - 2, 2, hi_c);
        fill_rect(px + 1, py + 1, 2, CELL_H - 2, hi_c);
    }
}

static void render_board(void) {
    uint8_t cur_grid[ROWS][COLS];
    for (int y = 0; y < ROWS; y++) {
        for (int x = 0; x < COLS; x++) {
            cur_grid[y][x] = board[y][x];
        }
    }

    /* Ghost drop preview */
    int gy = cur_y;
    while (!collides(cur_type, cur_rot, cur_x, gy + 1)) gy++;
    for (int cy = 0; cy < 4; cy++) {
        for (int cx = 0; cx < 4; cx++) {
            if (!shape_cell(cur_type, cur_rot, cx, cy)) continue;
            int bx = cur_x + cx, by = gy + cy;
            if (by >= 0 && by < ROWS && bx >= 0 && bx < COLS && cur_grid[by][bx] == 0) {
                cur_grid[by][bx] = (uint8_t)(16 + cur_type + 1);
            }
        }
    }

    /* Active piece */
    for (int cy = 0; cy < 4; cy++) {
        for (int cx = 0; cx < 4; cx++) {
            if (!shape_cell(cur_type, cur_rot, cx, cy)) continue;
            int bx = cur_x + cx, by = cur_y + cy;
            if (by >= 0 && by < ROWS && bx >= 0 && bx < COLS) {
                cur_grid[by][bx] = (uint8_t)(cur_type + 1);
            }
        }
    }

    /* Diff-only redraw (zero flicker!) */
    for (int y = 0; y < ROWS; y++) {
        for (int x = 0; x < COLS; x++) {
            if (cur_grid[y][x] != disp_prev[y][x]) {
                draw_cell(x, y, cur_grid[y][x]);
                disp_prev[y][x] = cur_grid[y][x];
            }
        }
    }
}

static void draw_next_box(void) {
    uint16_t bx = 160, by = 48;
    fill_rect(bx, by, 70, 56, rgb565(18, 24, 46));
    draw_frame(bx, by, 70, 56, rgb565(60, 120, 190));
    uint8_t id = (uint8_t)(next_type + 1);
    for (int cy = 0; cy < 4; cy++) {
        for (int cx = 0; cx < 4; cx++) {
            if (shape_cell(next_type, 0, cx, cy)) {
                uint16_t px = (uint16_t)(bx + 11 + cx * 12);
                uint16_t py = (uint16_t)(by + 6 + cy * 12);
                fill_rect(px, py, 11, 11, piece_color(id));
                fill_rect(px, py, 11, 2, piece_hi(id));
            }
        }
    }
}

static void draw_hud(void) {
    uint16_t panel_bg = rgb565(10, 14, 28);
    draw_number(160, 130, score, 6, 2, rgb565(255, 225, 80), panel_bg);
    draw_number(160, 168, lines_total, 4, 2, rgb565(110, 245, 160), panel_bg);
    draw_number(160, 202, level, 2, 2, rgb565(100, 215, 255), panel_bg);
}

static void draw_mute_btn(void) {
    uint16_t bg = sound_enabled ? rgb565(25, 95, 65) : rgb565(95, 30, 35);
    uint16_t bd = sound_enabled ? rgb565(90, 255, 160) : rgb565(255, 100, 110);
    fill_rect(160, 226, 70, 28, bg);
    draw_frame(160, 226, 70, 28, bd);
    draw_text(167, 235, sound_enabled ? "SFX ON" : "MUTE  ", 2, rgb565(255, 255, 255), bg);
}

static void draw_touch_btn(uint8_t idx, uint8_t pressed) {
    uint16_t x = (uint16_t)(4 + idx * 59);
    uint16_t y = 270;
    uint16_t w = 55, h = 44;
    uint16_t bg = pressed ? rgb565(65, 145, 240) : rgb565(24, 34, 62);
    uint16_t bd = pressed ? rgb565(255, 255, 255) : rgb565(70, 135, 210);
    uint16_t fg = rgb565(255, 255, 255);
    fill_rect(x, y, w, h, bg);
    draw_frame(x, y, w, h, bd);

    if (idx == 0)      draw_text(x + 20, y + 14, "<", 3, fg, bg);
    else if (idx == 1) draw_text(x + 20, y + 14, "R", 3, rgb565(255, 220, 70), bg);
    else if (idx == 2) draw_text(x + 20, y + 14, "v", 3, rgb565(100, 255, 140), bg);
    else               draw_text(x + 20, y + 14, ">", 3, fg, bg);
}

static void draw_static_ui(void) {
    uint16_t bg = rgb565(10, 14, 28);
    fill_rect(0, 0, LCD_W, LCD_H, bg);

    /* Top bar */
    fill_rect(0, 0, LCD_W, 24, rgb565(20, 30, 60));
    draw_text(10, 7, "TETRIS", 2, rgb565(0, 235, 255), rgb565(20, 30, 60));
    draw_text(98, 7, "ATJ2127", 2, rgb565(255, 210, 60), rgb565(20, 30, 60));

    /* Playfield border */
    draw_frame(BOARD_X - 2, BOARD_Y - 2, COLS * CELL_W + 4, ROWS * CELL_H + 4, rgb565(0, 220, 255));
    draw_frame(BOARD_X - 1, BOARD_Y - 1, COLS * CELL_W + 2, ROWS * CELL_H + 2, rgb565(40, 90, 150));

    /* Side labels */
    draw_text(160, 32, "NEXT", 2, rgb565(170, 200, 240), bg);
    draw_text(160, 114, "SCORE", 2, rgb565(170, 200, 240), bg);
    draw_text(160, 152, "LINES", 2, rgb565(170, 200, 240), bg);
    draw_text(160, 188, "LVL", 2, rgb565(170, 200, 240), bg);

    draw_mute_btn();
    for (uint8_t i = 0; i < 4; i++) draw_touch_btn(i, 0);
}

static void spawn_piece(void) {
    cur_type = next_type;
    next_type = (int)(rng_next() % 7);
    cur_rot = 0;
    cur_x = 3;
    cur_y = 0;
    draw_next_box();
}

static void lock_and_clear(void) {
    for (int cy = 0; cy < 4; cy++) {
        for (int cx = 0; cx < 4; cx++) {
            if (!shape_cell(cur_type, cur_rot, cx, cy)) continue;
            int bx = cur_x + cx, by = cur_y + cy;
            if (by >= 0 && by < ROWS && bx >= 0 && bx < COLS) {
                board[by][bx] = (uint8_t)(cur_type + 1);
            }
        }
    }

    uint32_t cleared = 0;
    for (int y = ROWS - 1; y >= 0; y--) {
        int full = 1;
        for (int x = 0; x < COLS; x++) {
            if (board[y][x] == 0) { full = 0; break; }
        }
        if (full) {
            cleared++;
            /* Flash cleared row */
            for (int x = 0; x < COLS; x++) {
                fill_rect(BOARD_X + x * CELL_W, BOARD_Y + y * CELL_H, CELL_W, CELL_H, rgb565(255, 255, 255));
            }
            for (int yy = y; yy > 0; yy--) {
                for (int x = 0; x < COLS; x++) board[yy][x] = board[yy - 1][x];
            }
            for (int x = 0; x < COLS; x++) board[0][x] = 0;
            y++; /* Re-check shifted row */
        }
    }

    if (cleared > 0) {
        static const uint32_t pts[5] = { 0, 100, 300, 500, 800 };
        score += pts[cleared] * level;
        lines_total += cleared;
        level = 1 + (lines_total / 10);
        if (level > 15) level = 15;
        for (int y = 0; y < ROWS; y++)
            for (int x = 0; x < COLS; x++) disp_prev[y][x] = 0xff;
        draw_hud();
        sfx_clear(cleared);
    } else {
        score += 5;
        draw_hud();
        sfx_drop();
    }
}

static void reset_game(void) {
    for (int y = 0; y < ROWS; y++) {
        for (int x = 0; x < COLS; x++) {
            board[y][x] = 0;
            disp_prev[y][x] = 0xff;
        }
    }
    score = 0;
    lines_total = 0;
    level = 1;
    next_type = (int)(rng_next() % 7);
    draw_static_ui();
    spawn_piece();
    draw_hud();
    render_board();
    sfx_start();
}

static void show_game_over(void) {
    uint16_t bx = 18, by = 104, bw = 120, bh = 78;
    fill_rect(bx, by, bw, bh, rgb565(35, 10, 22));
    draw_frame(bx, by, bw, bh, rgb565(255, 75, 95));
    draw_text(bx + 16, by + 16, "GAME", 3, rgb565(255, 90, 110), rgb565(35, 10, 22));
    draw_text(bx + 16, by + 44, "OVER", 3, rgb565(255, 220, 80), rgb565(35, 10, 22));
    sfx_gameover();

    /* Wait for key release then any press/touch to restart */
    delay_ms(300);
    while (read_input_raw(NULL, NULL) != ACT_NONE) {
        delay_ms(20);
    }
    while (read_input_raw(NULL, NULL) == ACT_NONE) {
        rng_next();
        delay_ms(20);
    }
    while (read_input_raw(NULL, NULL) != ACT_NONE) {
        delay_ms(20);
    }
}

extern uint8_t __bss_start[];
extern uint8_t __bss_end[];

void entry_main(void) {
    /* Disable USB IRQ so game runs smoothly with full CPU control */
    __asm__ __volatile__("di");

    /* Clear .bss */
    for (uint8_t *p = __bss_start; p < __bss_end; p++) {
        *p = 0;
    }

    /* Seed RNG from MIPS CP0 Count register */
    uint32_t cnt = 0;
    __asm__ __volatile__("mfc0 %0, $9, 0" : "=r"(cnt));
    rng_state ^= (cnt | 1u);

    lcd_init();
    input_init();
    audio_init();

    for (;;) {
        reset_game();

        uint32_t tick = 0;
        uint8_t prev_act = ACT_NONE;
        uint32_t hold_ticks = 0;
        int8_t last_hl_btn = -1;

        for (;;) {
            wd_clear();
            rng_next();

            uint8_t act = read_input_raw(NULL, NULL);

            /* Highlight touched virtual button */
            int8_t hl = -1;
            if (act == ACT_LEFT) hl = 0;
            else if (act == ACT_ROTATE) hl = 1;
            else if (act == ACT_DOWN) hl = 2;
            else if (act == ACT_RIGHT) hl = 3;
            if (hl != last_hl_btn) {
                if (last_hl_btn >= 0) draw_touch_btn((uint8_t)last_hl_btn, 0);
                if (hl >= 0) draw_touch_btn((uint8_t)hl, 1);
                last_hl_btn = hl;
            }

            /* Edge + auto-repeat handling */
            uint8_t fire = 0;
            if (act != ACT_NONE) {
                if (act != prev_act) {
                    fire = 1;
                    hold_ticks = 0;
                } else {
                    hold_ticks++;
                    if (act == ACT_DOWN && hold_ticks >= 2) {
                        fire = 1;
                    } else if ((act == ACT_LEFT || act == ACT_RIGHT) && hold_ticks >= 8 && (hold_ticks & 1u) == 0) {
                        fire = 1;
                    }
                }
            } else {
                hold_ticks = 0;
            }
            prev_act = act;

            if (fire) {
                if (act == ACT_LEFT) {
                    if (!collides(cur_type, cur_rot, cur_x - 1, cur_y)) {
                        cur_x--;
                        sfx_move();
                    }
                } else if (act == ACT_RIGHT) {
                    if (!collides(cur_type, cur_rot, cur_x + 1, cur_y)) {
                        cur_x++;
                        sfx_move();
                    }
                } else if (act == ACT_ROTATE) {
                    int nr = (cur_rot + 1) & 3;
                    /* Simple wall-kick: 0, -1, +1, -2, +2 */
                    static const int8_t kicks[5] = { 0, -1, 1, -2, 2 };
                    for (int k = 0; k < 5; k++) {
                        if (!collides(cur_type, nr, cur_x + kicks[k], cur_y)) {
                            cur_rot = nr;
                            cur_x += kicks[k];
                            sfx_rotate();
                            break;
                        }
                    }
                } else if (act == ACT_DOWN) {
                    if (!collides(cur_type, cur_rot, cur_x, cur_y + 1)) {
                        cur_y++;
                        score += 1;
                        draw_hud();
                    } else {
                        tick = 9999; /* Force immediate lock */
                    }
                } else if (act == ACT_MUTE) {
                    sound_enabled = !sound_enabled;
                    speaker_pa_set(sound_enabled);
                    draw_mute_btn();
                    if (sound_enabled) sfx_move();
                }
            }

            /* Gravity drop interval (speeds up with level) */
            uint32_t drop_interval = (level >= 12) ? 4 : (17 - level);
            if (++tick >= drop_interval) {
                tick = 0;
                if (!collides(cur_type, cur_rot, cur_x, cur_y + 1)) {
                    cur_y++;
                } else {
                    lock_and_clear();
                    spawn_piece();
                    if (collides(cur_type, cur_rot, cur_x, cur_y)) {
                        render_board();
                        show_game_over();
                        break;
                    }
                }
            }

            render_board();
            delay_ms(22);
        }
    }
}
