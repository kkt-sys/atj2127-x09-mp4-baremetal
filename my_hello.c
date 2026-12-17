#include <stdint.h>
#include <stddef.h>

static char *append_str(char *dst, const char *src) {
    while (*src) {
        *dst++ = *src++;
    }
    return dst;
}

static char *append_dec(char *dst, uint32_t val) {
    char tmp[12];
    int n = 0;
    if (val == 0) {
        *dst++ = '0';
        return dst;
    }
    while (val > 0) {
        tmp[n++] = (char)('0' + (val % 10));
        val /= 10;
    }
    while (n > 0) {
        *dst++ = tmp[--n];
    }
    return dst;
}

static char *append_hex32(char *dst, uint32_t val) {
    static const char hex[] = "0123456789ABCDEF";
    *dst++ = '0';
    *dst++ = 'x';
    for (int shift = 28; shift >= 0; shift -= 4) {
        *dst++ = hex[(val >> shift) & 0xF];
    }
    return dst;
}

void *entry_main(void) {
    /* Use KSEG1 (uncached) RAM so DMA / BootROM reads the exact bytes immediately */
    volatile uint32_t *ret_desc = (volatile uint32_t *)0xbfc24000;
    char *out = (char *)0xbfc24010;
    char *p = out;

    /* 1. Compute sum(1..100) live on the ATJ2127 MIPS32 CPU */
    volatile uint32_t sum = 0;
    for (uint32_t i = 1; i <= 100; i++) {
        sum += i;
    }

    /* 2. Read MIPS CP0 PRId register ($15, sel 0) to prove hardware execution */
    uint32_t prid = 0;
    __asm__ __volatile__("mfc0 %0, $15, 0" : "=r"(prid));

    p = append_str(p, "Hello from ATJ2127 MIPS32! sum(1..100)=");
    p = append_dec(p, sum);
    p = append_str(p, ", CP0_PRId=");
    p = append_hex32(p, prid);
    *p++ = '\0';

    ret_desc[0] = (uint32_t)out;
    ret_desc[1] = (uint32_t)(p - out);
    return (void *)ret_desc;
}
