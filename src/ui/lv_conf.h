/**
 * @file lv_conf.h
 * LVGL v9.2.2 configuration for Sogou E1 (320x320 32bpp LCD + Host Headless)
 */
#ifndef LV_CONF_H
#define LV_CONF_H

/* Color depth: 32 (XRGB8888, matches E1 /dev/fb0 32bpp) */
#define LV_COLOR_DEPTH 32

/* Memory & stdlib */
#define LV_USE_STDLIB_MALLOC    LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_STRING    LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF   LV_STDLIB_CLIB

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_BUILTIN
    #define LV_MEM_SIZE (512 * 1024U)
    #define LV_MEM_POOL_EXPAND_SIZE 0
    #define LV_MEM_ADR 0
#endif

/* HAL */
#define LV_DEF_REFR_PERIOD  33
#define LV_DPI_DEF          254

/* OS */
#define LV_USE_OS           LV_OS_NONE

/* Rendering */
#define LV_DRAW_BUF_STRIDE_ALIGN    1
#define LV_DRAW_BUF_ALIGN           4

/* Fonts */
#define LV_FONT_MONTSERRAT_12 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_DEFAULT &lv_font_montserrat_14

/* Required for embedded 6763-char Chinese bitmap font (font_e1_zh_20) */
#define LV_FONT_FMT_TXT_LARGE   1
#define LV_USE_FONT_COMPRESSED  1

/* Themes & Widgets */
#define LV_USE_THEME_DEFAULT    1
#if LV_USE_THEME_DEFAULT
    #define LV_THEME_DEFAULT_DARK 1
#endif

#define LV_USE_ANIMIMG      0
#define LV_USE_ARC          1
#define LV_USE_BAR          1
#define LV_USE_BUTTON       1
#define LV_USE_BUTTONMATRIX 1
#define LV_USE_CANVAS       1
#define LV_USE_LABEL        1
#define LV_USE_LINE         1
#define LV_USE_MSGBOX       1
#define LV_USE_ROLLER       0
#define LV_USE_SLIDER       1
#define LV_USE_SWITCH       1
#define LV_USE_TEXTAREA     1
#define LV_USE_QRCODE       1

/* Logging */
#define LV_USE_LOG          0

#endif /* LV_CONF_H */
