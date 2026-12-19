#pragma once

#include <cstdint>

namespace unity_host {

struct MappedKey {
    int32_t android_key{0};
    int32_t unicode_char{0};
    int32_t meta_bit{0};  /* META_SHIFT_ON=1, META_ALT_ON=2, META_CTRL_ON=0x1000 */
};

inline MappedKey map_ohos_keycode(int32_t oh_code) {
    /* Digits 0..9: OHOS 2000..2009 -> Android 7..16 */
    if (oh_code >= 2000 && oh_code <= 2009) {
        int32_t d = oh_code - 2000;
        return {7 + d, '0' + d, 0};
    }
    /* DPAD Up/Down/Left/Right/Center: OHOS 2012..2016 -> Android 19..23 */
    if (oh_code >= 2012 && oh_code <= 2016) {
        return {19 + (oh_code - 2012), 0, 0};
    }
    /* Letters A..Z: OHOS 2017..2042 -> Android 29..54 */
    if (oh_code >= 2017 && oh_code <= 2042) {
        int32_t idx = oh_code - 2017;
        return {29 + idx, 'a' + idx, 0};
    }
    /* F1..F12: OHOS 2090..2101 -> Android 131..142 */
    if (oh_code >= 2090 && oh_code <= 2101) {
        return {131 + (oh_code - 2090), 0, 0};
    }
    /* Numpad 0..9: OHOS 2103..2112 -> Android 144..153 */
    if (oh_code >= 2103 && oh_code <= 2112) {
        int32_t d = oh_code - 2103;
        return {144 + d, '0' + d, 0};
    }

    switch (oh_code) {
        case 2:    return {4, 0, 0};          /* KEYCODE_BACK */
        case 2043: return {55, ',', 0};       /* COMMA */
        case 2044: return {56, '.', 0};       /* PERIOD */
        case 2045: return {57, 0, 0x12};      /* ALT_LEFT (META_ALT_ON|META_ALT_LEFT_ON) */
        case 2046: return {58, 0, 0x22};      /* ALT_RIGHT */
        case 2047: return {59, 0, 0x41};      /* SHIFT_LEFT */
        case 2048: return {60, 0, 0x81};      /* SHIFT_RIGHT */
        case 2049: return {61, '\t', 0};      /* TAB */
        case 2050: return {62, ' ', 0};       /* SPACE */
        case 2054: return {66, '\n', 0};      /* ENTER */
        case 2055: return {67, 0, 0};         /* DEL (Backspace) */
        case 2056: return {68, '`', 0};       /* GRAVE */
        case 2057: return {69, '-', 0};       /* MINUS */
        case 2058: return {70, '=', 0};       /* EQUALS */
        case 2059: return {71, '[', 0};       /* LEFT_BRACKET */
        case 2060: return {72, ']', 0};       /* RIGHT_BRACKET */
        case 2061: return {73, '\\', 0};      /* BACKSLASH */
        case 2062: return {74, ';', 0};       /* SEMICOLON */
        case 2063: return {75, '\'', 0};      /* APOSTROPHE */
        case 2064: return {76, '/', 0};       /* SLASH */
        case 2068: return {92, 0, 0};         /* PAGE_UP */
        case 2069: return {93, 0, 0};         /* PAGE_DOWN */
        case 2070: return {111, 0, 0};        /* ESCAPE */
        case 2071: return {112, 0, 0};        /* FORWARD_DEL */
        case 2072: return {113, 0, 0x3000};   /* CTRL_LEFT */
        case 2073: return {114, 0, 0x5000};   /* CTRL_RIGHT */
        case 2074: return {115, 0, 0};        /* CAPS_LOCK */
        case 2081: return {122, 0, 0};        /* MOVE_HOME */
        case 2082: return {123, 0, 0};        /* MOVE_END */
        case 2083: return {124, 0, 0};        /* INSERT */
        case 2084: return {121, 0, 0};        /* BREAK */
        case 2113: return {154, '/', 0};      /* NUMPAD_DIVIDE */
        case 2114: return {155, '*', 0};      /* NUMPAD_MULTIPLY */
        case 2115: return {156, '-', 0};      /* NUMPAD_SUBTRACT */
        case 2116: return {157, '+', 0};      /* NUMPAD_ADD */
        case 2117: return {158, '.', 0};      /* NUMPAD_DOT */
        case 2118: return {159, ',', 0};      /* NUMPAD_COMMA */
        case 2119: return {160, '\n', 0};     /* NUMPAD_ENTER */
        case 2120: return {161, '=', 0};      /* NUMPAD_EQUALS */
        default:   return {0, 0, 0};
    }
}

}  // namespace unity_host
