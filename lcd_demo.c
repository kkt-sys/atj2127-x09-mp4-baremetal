#include <stdint.h>
#include <stddef.h>

#define MEM4(addr) (*(volatile uint32_t *)(addr))

#define LCD_W 240
#define LCD_H 320

static void wd_clear(void) {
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

static void lcd_bus_acquire(void) {
    MEM4(0xc009002c) = (MEM4(0xc009002c) & 0xfc03ffffu) | 0x01140000u;
    MEM4(0xc0090030) = (MEM4(0xc0090030) & 0xc003ffffu) | 0x09240000u;
    MEM4(0xc0090034) = (MEM4(0xc0090034) & ~0x00000fffu) | 0x00000249u;

    MEM4(0xc0090000) |= 0x8000u;
    MEM4(0xc00d0008) = (MEM4(0xc00d0008) & 0x1fffffffu) | 0xa0000000u;
    MEM4(0xc0090008) &= ~0x8000u;
}

static void lcd_bus_release(void) {
    MEM4(0xc00d0008) = (MEM4(0xc00d0008) & 0x1fffffffu) | 0x80000000u;
    MEM4(0xc0090008) |= 0x8000u;
}

static void lcd_cmd(uint8_t c) {
    MEM4(0xc00d0008) &= ~1u;
    MEM4(0xc00d0010) = c;
    delay_loops(40);
}

static void lcd_data(uint8_t d) {
    MEM4(0xc00d0008) |= 1u;
    MEM4(0xc00d0010) = d;
}

static void lcd_data_mode(void) {
    MEM4(0xc00d0008) |= 1u;
}

static inline void lcd_push_pixel(uint16_t rgb565) {
    MEM4(0xc00d0010) = (rgb565 >> 8) & 0xff;
    MEM4(0xc00d0010) = rgb565 & 0xff;
}

static void lcd_controller_init(void) {
    MEM4(0xc0000008) |= 0x100u;
    MEM4(0xc0000000) |= 0x80u;
    MEM4(0xc0000020) &= ~7u;
    MEM4(0xc00d0004) = 0;
    MEM4(0xc00d000c) = 0;
    MEM4(0xc0000008) |= 1u;
}

static void lcd_hw_reset(void) {
    MEM4(0xc0090000) |= 1u;
    MEM4(0xc0090008) |= 1u;
    delay_ms(60);
    MEM4(0xc0090008) &= ~1u;
    delay_ms(60);
    MEM4(0xc0090008) |= 1u;
    delay_ms(80);
}

static void backlight_on(uint8_t level) {
    MEM4(0xc0000008) |= 0x00010000u;
    MEM4(0xc0000000) |= 0x00001000u;
    MEM4(0xc0000028) |= 1u;
    MEM4(0xc0000028) = (MEM4(0xc0000028) & ~0x1feu) | 0x1eu;
    MEM4(0xc0090028) |= 0x10u;
    delay_ms(20);
    MEM4(0xc0090000) &= ~0x00010000u;
    MEM4(0xc0090030) = (MEM4(0xc0090030) & ~7u) | 4u;
    MEM4(0xc0090028) = (MEM4(0xc0090028) & ~0x0fu) | (level & 0x0fu);
}

static void lcd_panel_init(void) {
    /* Exact panel init sequence extracted from this device's DRV_LCD.DRV */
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
        if (seq[i] == 0xdd) {
            i++;
            lcd_cmd(seq[i++]);
        } else if (seq[i] == 0xde) {
            i++;
            delay_ms(seq[i++]);
        } else {
            lcd_data(seq[i++]);
        }
    }
}

static void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    lcd_cmd(0x2a);
    lcd_data_mode();
    MEM4(0xc00d0010) = x0 >> 8;
    MEM4(0xc00d0010) = x0 & 0xff;
    MEM4(0xc00d0010) = x1 >> 8;
    MEM4(0xc00d0010) = x1 & 0xff;

    lcd_cmd(0x2b);
    lcd_data_mode();
    MEM4(0xc00d0010) = y0 >> 8;
    MEM4(0xc00d0010) = y0 & 0xff;
    MEM4(0xc00d0010) = y1 >> 8;
    MEM4(0xc00d0010) = y1 & 0xff;

    lcd_cmd(0x2c);
    lcd_data_mode();
}

static void fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color) {
    lcd_set_window(x, y, x + w - 1, y + h - 1);
    uint32_t total = (uint32_t)w * (uint32_t)h;
    uint8_t hi = (color >> 8) & 0xff;
    uint8_t lo = color & 0xff;
    for (uint32_t i = 0; i < total; i++) {
        if ((i & 0xfff) == 0) wd_clear();
        MEM4(0xc00d0010) = hi;
        MEM4(0xc00d0010) = lo;
    }
}

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}

/* Original compact 5x5 pixel glyphs for our demo banner */
static uint32_t glyph5x5(char ch) {
    /* 25 bits packed row-major: bit (24 - (row*5 + col)) */
    switch (ch) {
        case 'A': return 0x0e8fe31u; /* .###. #...# ##### #...# #...# */
        case 'T': return 0x1f21084u; /* ##### ..#.. ..#.. ..#.. ..#.. */
        case 'J': return 0x07108c6u; /* ..### ...#. ...#. #..#. .##.. */
        case 'M': return 0x11dd551u; /* #...# ##.## #.#.# #...# #...# */
        case 'I': return 0x0e2108eu; /* .###. ..#.. ..#.. ..#.. .###. */
        case 'P': return 0x1e8f840u; /* ####. #...# ####. #.... #.... */
        case 'S': return 0x0f8383eu; /* .#### #.... .###. ....# ####. */
        case 'H': return 0x118fe31u; /* #...# #...# ##### #...# #...# */
        case 'E': return 0x1f8785fu; /* ##### #.... ####. #.... ##### */
        case 'L': return 0x108421fu; /* #.... #.... #.... #.... ##### */
        case 'O': return 0x0e8c62eu; /* .###. #...# #...# #...# .###. */
        case 'X': return 0x1151151u; /* #...# .#.#. ..#.. .#.#. #...# */
        case '0': return 0x0e9ce2eu; /* .###. #..## #.#.# ##..# .###. */
        case '1': return 0x046108eu; /* ..#.. .##.. ..#.. ..#.. .###. */
        case '2': return 0x0e8991fu; /* .###. #...# ..##. .#... ##### */
        case '3': return 0x1e0b83eu; /* ####. ....# .###. ....# ####. */
        case '7': return 0x1f08884u; /* ##### ....# ...#. ..#.. ..#.. */
        case '9': return 0x0e8bc3eu; /* .###. #...# .#### ....# ####. */
        case '!': return 0x0421004u; /* ..#.. ..#.. ..#.. ..... ..#.. */
        default:  return 0u;
    }
}

static void draw_text_5x5(uint16_t x, uint16_t y, const char *s, uint16_t scale, uint16_t fg) {
    uint16_t cx = x;
    while (*s) {
        uint32_t bits = glyph5x5(*s++);
        for (uint16_t r = 0; r < 5; r++) {
            for (uint16_t c = 0; c < 5; c++) {
                if (bits & (1u << (24 - (r * 5 + c)))) {
                    fill_rect(cx + c * scale, y + r * scale, scale, scale, fg);
                }
            }
        }
        cx += 6 * scale;
    }
}

static void draw_smiley(uint16_t x, uint16_t y, uint16_t scale, uint16_t fg) {
    static const uint8_t rows[8] = {
        0x3c, /* ..####.. */
        0x42, /* .#....#. */
        0xa5, /* #.#..#.# */
        0x81, /* #......# */
        0xa5, /* #.#..#.# */
        0x99, /* #..##..# */
        0x42, /* .#....#. */
        0x3c  /* ..####.. */
    };
    for (uint16_t r = 0; r < 8; r++) {
        for (uint16_t c = 0; c < 8; c++) {
            if (rows[r] & (0x80u >> c)) {
                fill_rect(x + c * scale, y + r * scale, scale, scale, fg);
            }
        }
    }
}

void *entry_main(void) {
    volatile uint32_t *ret_desc = (volatile uint32_t *)0xbfc24000;
    char *msg = (char *)0xbfc24010;

    /* 1. Initialize ATJ2127 LCD controller, GPIO reset, and panel registers */
    lcd_controller_init();
    lcd_hw_reset();
    lcd_bus_acquire();
    lcd_panel_init();

    /* 2. Dark navy background */
    fill_rect(0, 0, LCD_W, LCD_H, rgb565(12, 18, 42));

    /* 3. Top rainbow gradient bar */
    lcd_set_window(0, 0, LCD_W - 1, 35);
    for (uint16_t y = 0; y < 36; y++) {
        wd_clear();
        for (uint16_t x = 0; x < LCD_W; x++) {
            uint8_t r = 0, g = 0, b = 0;
            uint16_t seg = x / 40;
            uint8_t frac = (uint8_t)((x % 40) * 6);
            if (seg == 0)      { r = 255; g = frac; b = 0; }
            else if (seg == 1) { r = 255 - frac; g = 255; b = 0; }
            else if (seg == 2) { r = 0; g = 255; b = frac; }
            else if (seg == 3) { r = 0; g = 255 - frac; b = 255; }
            else if (seg == 4) { r = frac; g = 0; b = 255; }
            else               { r = 255; g = 0; b = 255 - frac; }
            lcd_push_pixel(rgb565(r, g, b));
        }
    }

    /* 4. Glowing cyan frame */
    uint16_t cyan = rgb565(0, 235, 255);
    uint16_t gold = rgb565(255, 210, 40);
    uint16_t white = rgb565(255, 255, 255);
    fill_rect(10, 46, LCD_W - 20, 4, cyan);
    fill_rect(10, 254, LCD_W - 20, 4, cyan);
    fill_rect(10, 46, 4, 212, cyan);
    fill_rect(LCD_W - 14, 46, 4, 212, cyan);

    /* 5. Pixel text banners */
    draw_text_5x5(24, 68, "HELLO!", 5, white);
    draw_text_5x5(22, 114, "ATJ2127", 4, cyan);
    draw_text_5x5(34, 152, "MIPS32", 4, gold);

    /* 6. Pixel smiley icon */
    draw_smiley(96, 192, 6, rgb565(90, 255, 130));

    /* 7. Bottom RGBW color test blocks */
    fill_rect(12, 272, 50, 34, rgb565(255, 40, 40));
    fill_rect(68, 272, 50, 34, rgb565(40, 235, 60));
    fill_rect(124, 272, 50, 34, rgb565(40, 120, 255));
    fill_rect(180, 272, 48, 34, white);

    lcd_bus_release();

    /* 8. Turn on backlight PWM (brightness = 10 / 15) */
    backlight_on(10);

    static const char ok[] = "LCD DEMO DRAWN! (240x320 RGB565, Backlight ON)";
    uint32_t len = sizeof(ok);
    for (uint32_t i = 0; i < len; i++) {
        msg[i] = ok[i];
    }
    ret_desc[0] = (uint32_t)msg;
    ret_desc[1] = len;
    return (void *)ret_desc;
}
