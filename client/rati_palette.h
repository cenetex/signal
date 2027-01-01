/*
 * rati_palette.h -- Shared RATi UI tokens (Signal, CosyWorld, Moth).
 *
 * These are the C spellings of the --rati-* tokens in the RATi palette and
 * style guide. palette.h aliases its PAL_* names onto these, so existing
 * call sites keep working while the values live in one place.
 *
 * Naming follows palette.h:
 *   RATI_<TOKEN>:   bytes (0-255 range)
 *   RATI_F_<TOKEN>: floats (0.0-1.0 range)
 *
 * Scope: UI chrome, text and state colors only. Station, commodity, module
 * and world colors stay Signal's own and are not mapped here.
 *
 * Documented exception: Signal's in-game HUD text stays cool blue-white
 * (PAL_TEXT_PRIMARY, #e8f1ff) instead of RATI_INK, because the HUD is an
 * instrument console. RATI_INK is here for parity with the web pages.
 *
 * Rarity ramp: shared/mining.h:mining_grade_rgb is the source of the RATi
 * tier ramp (steps 0-4). It is not duplicated here.
 */
#ifndef RATI_PALETTE_H
#define RATI_PALETTE_H

/* Grounds and surfaces */
#define RATI_VOID          7, 9, 17          /* #070911 canvas clear, deepest ground */
#define RATI_F_VOID        0.027f, 0.035f, 0.067f
#define RATI_NIGHT         16, 17, 25        /* #101119 page and table ground */
#define RATI_F_NIGHT       0.063f, 0.067f, 0.098f
#define RATI_SURFACE       24, 27, 34        /* #181b22 cards, panels, HUD plates */
#define RATI_F_SURFACE     0.094f, 0.106f, 0.133f
#define RATI_RAISED        37, 38, 50        /* #252632 buttons, rows, hover */
#define RATI_F_RAISED      0.15f, 0.15f, 0.20f
#define RATI_EDGE          85, 80, 92        /* #55505c control borders, dividers */
#define RATI_F_EDGE        0.33f, 0.31f, 0.36f

/* Text */
#define RATI_INK           241, 232, 213     /* #f1e8d5 primary text */
#define RATI_F_INK         0.95f, 0.91f, 0.84f
#define RATI_MUTED         185, 182, 188     /* #b9b6bc secondary text, hints */
#define RATI_F_MUTED       0.73f, 0.71f, 0.74f
#define RATI_FAINT         142, 132, 111     /* #8e846f inactive rows, metadata */
#define RATI_F_FAINT       0.56f, 0.52f, 0.44f

/* Accents */
#define RATI_GOLD          223, 195, 141     /* #dfc38d calm UI accent, selection */
#define RATI_F_GOLD        0.87f, 0.76f, 0.55f
#define RATI_FOCUS         232, 207, 151     /* #e8cf97 focus ring */
#define RATI_F_FOCUS       0.91f, 0.81f, 0.59f
#define RATI_FLARE         255, 213, 109     /* #ffd56d you, your score, boosts */
#define RATI_F_FLARE       1.00f, 0.84f, 0.43f

/* States */
#define RATI_MINT          128, 255, 213     /* #80ffd5 live, connected, can afford: only that */
#define RATI_F_MINT        0.50f, 1.00f, 0.84f
#define RATI_READY         130, 255, 180     /* #82ffb4 done, delivered, gain */
#define RATI_F_READY       0.51f, 1.00f, 0.71f
#define RATI_INFO          130, 200, 255     /* #82c8ff neutral navigation, place names */
#define RATI_F_INFO        0.51f, 0.78f, 1.00f
#define RATI_WARNING       255, 180, 60      /* #ffb43c pending, building */
#define RATI_F_WARNING     1.00f, 0.71f, 0.24f
#define RATI_DANGER        255, 143, 132     /* #ff8f84 danger text, cost, locked */
#define RATI_F_DANGER      1.00f, 0.56f, 0.52f
#define RATI_CRITICAL      255, 60, 50       /* #ff3c32 hull critical, death, last chance */
#define RATI_F_CRITICAL    1.00f, 0.24f, 0.20f
#define RATI_HEARTH        246, 185, 106     /* #f6b96a warm light pools, rest */
#define RATI_F_HEARTH      0.96f, 0.73f, 0.42f

#endif /* RATI_PALETTE_H */
