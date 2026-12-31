#include "keymap.h"

#include <linux/input-event-codes.h>

static uint32_t normalize_ascii_keysym(uint32_t keysym) {
    if (keysym >= 0x01000020u && keysym <= 0x0100007eu)
        return keysym - 0x01000000u;
    switch (keysym) {
        case 0x01000008u: return 0xff08u; /* BackSpace */
        case 0x01000009u: return 0xff09u; /* Tab */
        case 0x0100000au: return 0xff0du; /* Return */
        case 0x0100000du: return 0xff0du; /* Return */
        case 0x0100001bu: return 0xff1bu; /* Escape */
        case 0x0100007fu: return 0xffffu; /* Delete */
        default: return keysym;
    }
}

static const uint32_t LETTER_EVDEV[26] = {
    KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
    KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
    KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
};

static const uint32_t DIGIT_EVDEV[10] = {
    KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
};

int keysym_to_evdev(uint32_t keysym, KeysymEvdevMap *out) {
    if (!out) return 0;
    out->evdev_code = 0;
    out->need_shift = 0;

    keysym = normalize_ascii_keysym(keysym);

    if (keysym >= 'a' && keysym <= 'z') {
        out->evdev_code = LETTER_EVDEV[keysym - 'a'];
        out->need_shift = 0;
        return 1;
    }
    if (keysym >= 'A' && keysym <= 'Z') {
        out->evdev_code = LETTER_EVDEV[keysym - 'A'];
        out->need_shift = 1;
        return 1;
    }
    if (keysym >= '0' && keysym <= '9') {
        out->evdev_code = DIGIT_EVDEV[keysym - '0'];
        out->need_shift = 0;
        return 1;
    }

    switch (keysym) {
        /* ASCII control fallbacks */
        case 0x0008u: out->evdev_code = KEY_BACKSPACE; return 1;
        case 0x0009u: out->evdev_code = KEY_TAB; return 1;
        case 0x000au:
        case 0x000du: out->evdev_code = KEY_ENTER; return 1;
        case 0x001bu: out->evdev_code = KEY_ESC; return 1;
        case 0x007fu: out->evdev_code = KEY_DELETE; return 1;

        /* Unshifted ASCII punctuation */
        case ' ':  out->evdev_code = KEY_SPACE; return 1;
        case '`':  out->evdev_code = KEY_GRAVE; return 1;
        case '-':  out->evdev_code = KEY_MINUS; return 1;
        case '=':  out->evdev_code = KEY_EQUAL; return 1;
        case '[':  out->evdev_code = KEY_LEFTBRACE; return 1;
        case ']':  out->evdev_code = KEY_RIGHTBRACE; return 1;
        case '\\': out->evdev_code = KEY_BACKSLASH; return 1;
        case ';':  out->evdev_code = KEY_SEMICOLON; return 1;
        case '\'': out->evdev_code = KEY_APOSTROPHE; return 1;
        case ',':  out->evdev_code = KEY_COMMA; return 1;
        case '.':  out->evdev_code = KEY_DOT; return 1;
        case '/':  out->evdev_code = KEY_SLASH; return 1;

        /* Shifted ASCII punctuation (US QWERTY) */
        case '~': out->evdev_code = KEY_GRAVE; out->need_shift = 1; return 1;
        case '!': out->evdev_code = KEY_1; out->need_shift = 1; return 1;
        case '@': out->evdev_code = KEY_2; out->need_shift = 1; return 1;
        case '#': out->evdev_code = KEY_3; out->need_shift = 1; return 1;
        case '$': out->evdev_code = KEY_4; out->need_shift = 1; return 1;
        case '%': out->evdev_code = KEY_5; out->need_shift = 1; return 1;
        case '^': out->evdev_code = KEY_6; out->need_shift = 1; return 1;
        case '&': out->evdev_code = KEY_7; out->need_shift = 1; return 1;
        case '*': out->evdev_code = KEY_8; out->need_shift = 1; return 1;
        case '(': out->evdev_code = KEY_9; out->need_shift = 1; return 1;
        case ')': out->evdev_code = KEY_0; out->need_shift = 1; return 1;
        case '_': out->evdev_code = KEY_MINUS; out->need_shift = 1; return 1;
        case '+': out->evdev_code = KEY_EQUAL; out->need_shift = 1; return 1;
        case '{': out->evdev_code = KEY_LEFTBRACE; out->need_shift = 1; return 1;
        case '}': out->evdev_code = KEY_RIGHTBRACE; out->need_shift = 1; return 1;
        case '|': out->evdev_code = KEY_BACKSLASH; out->need_shift = 1; return 1;
        case ':': out->evdev_code = KEY_SEMICOLON; out->need_shift = 1; return 1;
        case '"': out->evdev_code = KEY_APOSTROPHE; out->need_shift = 1; return 1;
        case '<': out->evdev_code = KEY_COMMA; out->need_shift = 1; return 1;
        case '>': out->evdev_code = KEY_DOT; out->need_shift = 1; return 1;
        case '?': out->evdev_code = KEY_SLASH; out->need_shift = 1; return 1;

        /* X11 TTY / Editing / Navigation keysyms */
        case 0xff08u: out->evdev_code = KEY_BACKSPACE; return 1;
        case 0xff09u: out->evdev_code = KEY_TAB; return 1;
        case 0xfe20u: out->evdev_code = KEY_TAB; out->need_shift = 1; return 1; /* ISO_Left_Tab */
        case 0xff0au: /* Linefeed */
        case 0xff0du: out->evdev_code = KEY_ENTER; return 1;
        case 0xff0bu: out->evdev_code = KEY_DELETE; return 1; /* Clear */
        case 0xff13u: out->evdev_code = KEY_PAUSE; return 1;
        case 0xff14u: out->evdev_code = KEY_SCROLLLOCK; return 1;
        case 0xff15u: out->evdev_code = KEY_SYSRQ; return 1;
        case 0xff1bu: out->evdev_code = KEY_ESC; return 1;
        case 0xffffu: out->evdev_code = KEY_DELETE; return 1;

        case 0xff50u: out->evdev_code = KEY_HOME; return 1;
        case 0xff51u: out->evdev_code = KEY_LEFT; return 1;
        case 0xff52u: out->evdev_code = KEY_UP; return 1;
        case 0xff53u: out->evdev_code = KEY_RIGHT; return 1;
        case 0xff54u: out->evdev_code = KEY_DOWN; return 1;
        case 0xff55u: out->evdev_code = KEY_PAGEUP; return 1;
        case 0xff56u: out->evdev_code = KEY_PAGEDOWN; return 1;
        case 0xff57u: out->evdev_code = KEY_END; return 1;

        case 0xff61u: out->evdev_code = KEY_SYSRQ; return 1; /* Print */
        case 0xff63u: out->evdev_code = KEY_INSERT; return 1;
        case 0xff67u: out->evdev_code = KEY_COMPOSE; return 1; /* Menu */
        case 0xff6bu: out->evdev_code = KEY_PAUSE; return 1; /* Break */
        case 0xff7fu: out->evdev_code = KEY_NUMLOCK; return 1;

        /* Keypad keysyms */
        case 0xff80u: out->evdev_code = KEY_SPACE; return 1;
        case 0xff89u: out->evdev_code = KEY_TAB; return 1;
        case 0xff8du: out->evdev_code = KEY_KPENTER; return 1;
        case 0xff95u: out->evdev_code = KEY_KP7; return 1; /* KP_Home */
        case 0xff96u: out->evdev_code = KEY_KP4; return 1; /* KP_Left */
        case 0xff97u: out->evdev_code = KEY_KP8; return 1; /* KP_Up */
        case 0xff98u: out->evdev_code = KEY_KP6; return 1; /* KP_Right */
        case 0xff99u: out->evdev_code = KEY_KP2; return 1; /* KP_Down */
        case 0xff9au: out->evdev_code = KEY_KP9; return 1; /* KP_Page_Up */
        case 0xff9bu: out->evdev_code = KEY_KP3; return 1; /* KP_Page_Down */
        case 0xff9cu: out->evdev_code = KEY_KP1; return 1; /* KP_End */
        case 0xff9eu: out->evdev_code = KEY_KP0; return 1; /* KP_Insert */
        case 0xff9fu: out->evdev_code = KEY_KPDOT; return 1; /* KP_Delete */
        case 0xffaau: out->evdev_code = KEY_KPASTERISK; return 1;
        case 0xffabu: out->evdev_code = KEY_KPPLUS; return 1;
        case 0xffacu: out->evdev_code = KEY_KPCOMMA; return 1;
        case 0xffadu: out->evdev_code = KEY_KPMINUS; return 1;
        case 0xffaeu: out->evdev_code = KEY_KPDOT; return 1;
        case 0xffafu: out->evdev_code = KEY_KPSLASH; return 1;
        case 0xffb0u: out->evdev_code = KEY_KP0; return 1;
        case 0xffb1u: out->evdev_code = KEY_KP1; return 1;
        case 0xffb2u: out->evdev_code = KEY_KP2; return 1;
        case 0xffb3u: out->evdev_code = KEY_KP3; return 1;
        case 0xffb4u: out->evdev_code = KEY_KP4; return 1;
        case 0xffb5u: out->evdev_code = KEY_KP5; return 1;
        case 0xffb6u: out->evdev_code = KEY_KP6; return 1;
        case 0xffb7u: out->evdev_code = KEY_KP7; return 1;
        case 0xffb8u: out->evdev_code = KEY_KP8; return 1;
        case 0xffb9u: out->evdev_code = KEY_KP9; return 1;
        case 0xffbdu: out->evdev_code = KEY_KPEQUAL; return 1;

        /* Function keys F1..F24 */
        case 0xffbeu: out->evdev_code = KEY_F1; return 1;
        case 0xffbfu: out->evdev_code = KEY_F2; return 1;
        case 0xffc0u: out->evdev_code = KEY_F3; return 1;
        case 0xffc1u: out->evdev_code = KEY_F4; return 1;
        case 0xffc2u: out->evdev_code = KEY_F5; return 1;
        case 0xffc3u: out->evdev_code = KEY_F6; return 1;
        case 0xffc4u: out->evdev_code = KEY_F7; return 1;
        case 0xffc5u: out->evdev_code = KEY_F8; return 1;
        case 0xffc6u: out->evdev_code = KEY_F9; return 1;
        case 0xffc7u: out->evdev_code = KEY_F10; return 1;
        case 0xffc8u: out->evdev_code = KEY_F11; return 1;
        case 0xffc9u: out->evdev_code = KEY_F12; return 1;
        case 0xffcau: out->evdev_code = KEY_F13; return 1;
        case 0xffcbu: out->evdev_code = KEY_F14; return 1;
        case 0xffccu: out->evdev_code = KEY_F15; return 1;
        case 0xffcdu: out->evdev_code = KEY_F16; return 1;
        case 0xffceu: out->evdev_code = KEY_F17; return 1;
        case 0xffcfu: out->evdev_code = KEY_F18; return 1;
        case 0xffd0u: out->evdev_code = KEY_F19; return 1;
        case 0xffd1u: out->evdev_code = KEY_F20; return 1;
        case 0xffd2u: out->evdev_code = KEY_F21; return 1;
        case 0xffd3u: out->evdev_code = KEY_F22; return 1;
        case 0xffd4u: out->evdev_code = KEY_F23; return 1;
        case 0xffd5u: out->evdev_code = KEY_F24; return 1;

        /* Modifiers */
        case 0xffe1u: out->evdev_code = KEY_LEFTSHIFT; return 1;
        case 0xffe2u: out->evdev_code = KEY_RIGHTSHIFT; return 1;
        case 0xffe3u: out->evdev_code = KEY_LEFTCTRL; return 1;
        case 0xffe4u: out->evdev_code = KEY_RIGHTCTRL; return 1;
        case 0xffe5u: out->evdev_code = KEY_CAPSLOCK; return 1;
        case 0xffe7u: /* Meta_L */
        case 0xffebu: out->evdev_code = KEY_LEFTMETA; return 1; /* Super_L */
        case 0xffe8u: /* Meta_R */
        case 0xffecu: out->evdev_code = KEY_RIGHTMETA; return 1; /* Super_R */
        case 0xffe9u: out->evdev_code = KEY_LEFTALT; return 1;
        case 0xffeau: out->evdev_code = KEY_RIGHTALT; return 1;
        case 0xfe03u: out->evdev_code = KEY_RIGHTALT; return 1; /* ISO_Level3_Shift */

        /* Common XF86 media keys */
        case 0x1008ff11u: out->evdev_code = KEY_VOLUMEDOWN; return 1;
        case 0x1008ff12u: out->evdev_code = KEY_MUTE; return 1;
        case 0x1008ff13u: out->evdev_code = KEY_VOLUMEUP; return 1;
        case 0x1008ff14u: out->evdev_code = KEY_PLAYPAUSE; return 1;
        case 0x1008ff15u: out->evdev_code = KEY_STOPCD; return 1;
        case 0x1008ff16u: out->evdev_code = KEY_PREVIOUSSONG; return 1;
        case 0x1008ff17u: out->evdev_code = KEY_NEXTSONG; return 1;

        default:
            return 0;
    }
}

uint32_t keysym_to_unicode(uint32_t keysym) {
    /* Standard XKB Unicode keysym: 0x01000000 | codepoint */
    if (keysym >= 0x01000000u && keysym <= 0x0110ffffu) {
        uint32_t cp = keysym - 0x01000000u;
        if (cp < 0x20u || cp == 0x7fu)
            return 0;
        if (cp >= 0xd800u && cp <= 0xdfffu)
            return 0;
        return cp;
    }

    /* Latin-1 Supplement matches Unicode codepoints 1:1 */
    if (keysym >= 0x00a0u && keysym <= 0x00ffu)
        return keysym;

    /* Common legacy X11 typography/currency/CJK keysyms */
    switch (keysym) {
        case 0x20acu: return 0x20acu; /* EuroSign € */
        case 0x0aa9u: return 0x2014u; /* emdash — */
        case 0x0aaau: return 0x2013u; /* endash – */
        case 0x0aaeu: return 0x2026u; /* ellipsis … */
        case 0x0ad0u: return 0x2018u; /* leftsinglequotemark ‘ */
        case 0x0ad1u: return 0x2019u; /* rightsinglequotemark ’ */
        case 0x0ad2u: return 0x201cu; /* leftdoublequotemark “ */
        case 0x0ad3u: return 0x201du; /* rightdoublequotemark ” */
        case 0x04a1u: return 0x3002u; /* kana_fullstop 。 */
        case 0x04a2u: return 0x300cu; /* kana_openingbracket 「 */
        case 0x04a3u: return 0x300du; /* kana_closingbracket 」 */
        case 0x04a4u: return 0x3001u; /* kana_comma 、 */
        case 0x04a5u: return 0x30fbu; /* kana_conjunctive ・ */
        default: break;
    }

    /*
     * Fallback for clients that pass raw CJK/Hangul Unicode codepoints without
     * the 0x01000000 XKB prefix. XKB defines zero keysyms in 0x3000..0xfcff,
     * so these ranges cannot collide with any standard X11 keysym.
     */
    if ((keysym >= 0x3000u && keysym <= 0xd7ffu) ||
        (keysym >= 0xf900u && keysym <= 0xfaffu)) {
        return keysym;
    }

    return 0;
}

int evdev_is_modifier(uint32_t evdev_code) {
    switch (evdev_code) {
        case KEY_LEFTSHIFT:
        case KEY_RIGHTSHIFT:
        case KEY_LEFTCTRL:
        case KEY_RIGHTCTRL:
        case KEY_LEFTALT:
        case KEY_RIGHTALT:
        case KEY_LEFTMETA:
        case KEY_RIGHTMETA:
            return 1;
        default:
            return 0;
    }
}

char evdev_to_hex_char(uint32_t evdev_code) {
    switch (evdev_code) {
        case KEY_0: return '0';
        case KEY_1: return '1';
        case KEY_2: return '2';
        case KEY_3: return '3';
        case KEY_4: return '4';
        case KEY_5: return '5';
        case KEY_6: return '6';
        case KEY_7: return '7';
        case KEY_8: return '8';
        case KEY_9: return '9';
        case KEY_A: return 'a';
        case KEY_B: return 'b';
        case KEY_C: return 'c';
        case KEY_D: return 'd';
        case KEY_E: return 'e';
        case KEY_F: return 'f';
        default:    return 0;
    }
}
