#include "keymap.h"

#include <assert.h>
#include <linux/input-event-codes.h>
#include <stdio.h>

static void assert_evdev(uint32_t keysym, uint32_t expected_code, int expected_shift) {
    KeysymEvdevMap m;
    int ok = keysym_to_evdev(keysym, &m);
    if (!ok || m.evdev_code != expected_code || m.need_shift != expected_shift) {
        fprintf(stderr,
                "FAIL: keysym=0x%x expected=(code=%u, shift=%d) got=(ok=%d, code=%u, shift=%d)\n",
                keysym, expected_code, expected_shift, ok, m.evdev_code, m.need_shift);
        assert(0);
    }
}

static void assert_unicode(uint32_t keysym, uint32_t expected_cp) {
    KeysymEvdevMap m;
    if (keysym_to_evdev(keysym, &m)) {
        fprintf(stderr, "FAIL: unicode keysym=0x%x unexpectedly mapped to evdev=%u\n",
                keysym, m.evdev_code);
        assert(0);
    }
    uint32_t cp = keysym_to_unicode(keysym);
    if (cp != expected_cp) {
        fprintf(stderr, "FAIL: keysym=0x%x expected U+%04X got U+%04X\n",
                keysym, expected_cp, cp);
        assert(0);
    }
}

int main(void) {
    /* Verify all 95 printable ASCII characters map to valid evdev codes */
    for (uint32_t ch = 0x20u; ch <= 0x7eu; ch++) {
        KeysymEvdevMap m;
        assert(keysym_to_evdev(ch, &m) == 1);
        assert(m.evdev_code > 0);
        /* Verify Unicode-encoded ASCII (0x01000020..0x0100007e) maps identically */
        KeysymEvdevMap m_uni;
        assert(keysym_to_evdev(0x01000000u + ch, &m_uni) == 1);
        assert(m_uni.evdev_code == m.evdev_code);
        assert(m_uni.need_shift == m.need_shift);
    }

    /* Spot-check letters & case */
    assert_evdev('a', KEY_A, 0);
    assert_evdev('z', KEY_Z, 0);
    assert_evdev('A', KEY_A, 1);
    assert_evdev('Z', KEY_Z, 1);
    assert_evdev(0x01000041u, KEY_A, 1); /* Unicode-encoded 'A' */

    /* Spot-check digits & shifted symbols (!@#$%^&*()) */
    assert_evdev('0', KEY_0, 0);
    assert_evdev('1', KEY_1, 0);
    assert_evdev('!', KEY_1, 1);
    assert_evdev('@', KEY_2, 1);
    assert_evdev('#', KEY_3, 1);
    assert_evdev('$', KEY_4, 1);
    assert_evdev('%', KEY_5, 1);
    assert_evdev('^', KEY_6, 1);
    assert_evdev('&', KEY_7, 1);
    assert_evdev('*', KEY_8, 1);
    assert_evdev('(', KEY_9, 1);
    assert_evdev(')', KEY_0, 1);

    /* Spot-check punctuation pairs */
    assert_evdev('-', KEY_MINUS, 0);
    assert_evdev('_', KEY_MINUS, 1);
    assert_evdev('=', KEY_EQUAL, 0);
    assert_evdev('+', KEY_EQUAL, 1);
    assert_evdev('[', KEY_LEFTBRACE, 0);
    assert_evdev('{', KEY_LEFTBRACE, 1);
    assert_evdev(']', KEY_RIGHTBRACE, 0);
    assert_evdev('}', KEY_RIGHTBRACE, 1);
    assert_evdev('\\', KEY_BACKSLASH, 0);
    assert_evdev('|', KEY_BACKSLASH, 1);
    assert_evdev(';', KEY_SEMICOLON, 0);
    assert_evdev(':', KEY_SEMICOLON, 1);
    assert_evdev('\'', KEY_APOSTROPHE, 0);
    assert_evdev('"', KEY_APOSTROPHE, 1);
    assert_evdev(',', KEY_COMMA, 0);
    assert_evdev('<', KEY_COMMA, 1);
    assert_evdev('.', KEY_DOT, 0);
    assert_evdev('>', KEY_DOT, 1);
    assert_evdev('/', KEY_SLASH, 0);
    assert_evdev('?', KEY_SLASH, 1);
    assert_evdev('`', KEY_GRAVE, 0);
    assert_evdev('~', KEY_GRAVE, 1);

    /* Special, navigation, function, modifier keysyms */
    assert_evdev(0xff08u, KEY_BACKSPACE, 0);
    assert_evdev(0xff09u, KEY_TAB, 0);
    assert_evdev(0xfe20u, KEY_TAB, 1); /* ISO_Left_Tab */
    assert_evdev(0xff0du, KEY_ENTER, 0);
    assert_evdev(0xff1bu, KEY_ESC, 0);
    assert_evdev(0xffffu, KEY_DELETE, 0);
    assert_evdev(0xff51u, KEY_LEFT, 0);
    assert_evdev(0xff52u, KEY_UP, 0);
    assert_evdev(0xff53u, KEY_RIGHT, 0);
    assert_evdev(0xff54u, KEY_DOWN, 0);
    assert_evdev(0xffbeu, KEY_F1, 0);
    assert_evdev(0xffc8u, KEY_F11, 0);
    assert_evdev(0xffc9u, KEY_F12, 0);
    assert_evdev(0xffe1u, KEY_LEFTSHIFT, 0);
    assert_evdev(0xffe3u, KEY_LEFTCTRL, 0);
    assert_evdev(0xffe9u, KEY_LEFTALT, 0);
    assert_evdev(0xffebu, KEY_LEFTMETA, 0);
    assert_evdev(0x0100000du, KEY_ENTER, 0); /* Unicode-encoded CR */
    assert_evdev(0x000au, KEY_ENTER, 0);     /* Raw LF */

    /* Ensure X11 misc keysyms (0xff00..0xffff) are NOT misclassified as Unicode */
    assert(keysym_to_unicode(0xff08u) == 0);
    assert(keysym_to_unicode(0xff0du) == 0);
    assert(keysym_to_unicode(0xffe1u) == 0);

    /* Unicode / Chinese / fullwidth punctuation / emoji */
    assert_unicode(0x01004f60u, 0x4f60u);   /* 你 */
    assert_unicode(0x0100597du, 0x597du);   /* 好 */
    assert_unicode(0x0100ff0cu, 0xff0cu);   /* ， */
    assert_unicode(0x01003002u, 0x3002u);   /* 。 */
    assert_unicode(0x0100ff01u, 0xff01u);   /* ！ */
    assert_unicode(0x0101f600u, 0x1f600u);  /* 😀 */
    assert_unicode(0x00a5u, 0x00a5u);       /* ¥ (Latin-1) */
    assert_unicode(0x20acu, 0x20acu);       /* € (EuroSign) */
    assert_unicode(0x0ad2u, 0x201cu);       /* “ (leftdoublequotemark) */
    assert_unicode(0x4e2du, 0x4e2du);       /* 中 (raw CJK fallback without 0x01000000) */
    assert_unicode(0x3002u, 0x3002u);       /* 。 (raw CJK punct fallback) */

    /* Invalid surrogates & control chars rejected */
    assert(keysym_to_unicode(0x0100d800u) == 0);
    assert(keysym_to_unicode(0x0100dfffu) == 0);
    assert(keysym_to_unicode(0x01000001u) == 0);

    /* Modifier classifier */
    assert(evdev_is_modifier(KEY_LEFTSHIFT) == 1);
    assert(evdev_is_modifier(KEY_RIGHTSHIFT) == 1);
    assert(evdev_is_modifier(KEY_LEFTCTRL) == 1);
    assert(evdev_is_modifier(KEY_LEFTMETA) == 1);
    assert(evdev_is_modifier(KEY_A) == 0);
    assert(evdev_is_modifier(KEY_ENTER) == 0);

    /* Hex evdev classifier for Ctrl+Shift+U <hex> Enter decoding */
    assert(evdev_to_hex_char(KEY_0) == '0');
    assert(evdev_to_hex_char(KEY_1) == '1');
    assert(evdev_to_hex_char(KEY_3) == '3');
    assert(evdev_to_hex_char(KEY_9) == '9');
    assert(evdev_to_hex_char(KEY_A) == 'a');
    assert(evdev_to_hex_char(KEY_F) == 'f');
    assert(evdev_to_hex_char(KEY_G) == 0);
    assert(evdev_to_hex_char(KEY_U) == 0);
    assert(evdev_to_hex_char(KEY_ENTER) == 0);

    printf("All keymap tests passed!\n");
    return 0;
}
