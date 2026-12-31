#ifndef UUYC_WAYLAND_BRIDGE_KEYMAP_H
#define UUYC_WAYLAND_BRIDGE_KEYMAP_H

#include <stdint.h>

typedef struct {
    uint32_t evdev_code; /* Linux KEY_* from <linux/input-event-codes.h>, 0 if unmapped */
    int need_shift;      /* 1 if Shift is required on US QWERTY layout, 0 otherwise */
} KeysymEvdevMap;

/*
 * Map an X11/XKB keysym to a Linux evdev keycode and shift requirement.
 * Handles printable ASCII (including uppercase and shifted punctuation),
 * ASCII control characters, Unicode-encoded ASCII (0x01000020..0x0100007e),
 * and standard X11 navigation/function/modifier/numpad/media keysyms.
 *
 * Returns 1 if mapped (out->evdev_code > 0), 0 otherwise.
 */
int keysym_to_evdev(uint32_t keysym, KeysymEvdevMap *out);

/*
 * Convert a non-ASCII X11/XKB keysym to a Unicode scalar value (UTF-32).
 * Handles:
 *  - XKB Unicode keysyms (0x01000000..0x0110ffff)
 *  - Latin-1 Supplement keysyms (0x00a0..0x00ff)
 *  - Common X11 typography/currency/CJK punctuation keysyms
 *  - Raw CJK/Hangul codepoints in collision-free XKB ranges (0x3000..0xd7ff, 0xf900..0xfaff)
 *
 * Returns 0 if the keysym does not represent a printable Unicode character.
 */
uint32_t keysym_to_unicode(uint32_t keysym);

/*
 * Returns 1 if the Linux evdev keycode is a modifier key (Shift/Ctrl/Alt/Meta).
 */
int evdev_is_modifier(uint32_t evdev_code);

/*
 * Convert a Linux evdev keycode (KEY_0..KEY_9, KEY_A..KEY_F) to its lowercase
 * hex ASCII character ('0'..'9', 'a'..'f'), or 0 if not a hex digit key.
 */
char evdev_to_hex_char(uint32_t evdev_code);

#endif /* UUYC_WAYLAND_BRIDGE_KEYMAP_H */
