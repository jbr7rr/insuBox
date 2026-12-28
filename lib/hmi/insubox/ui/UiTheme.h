#ifndef HMI_UI_THEME_H
#define HMI_UI_THEME_H

#include <cstdint>
#include <lvgl.h>

namespace hmi_ui
{
    constexpr int32_t DISPLAY_WIDTH = 284;
    constexpr int32_t DISPLAY_HEIGHT = 76;

    constexpr int32_t ACTION_BTN_WIDTH = 64;
    constexpr int32_t ACTION_BTN_HEIGHT = 24;
    constexpr int32_t ACTION_BTN_COMPACT_HEIGHT = 22;
    constexpr int32_t ACTION_BTN_INLINE_WIDTH = 44;
    constexpr int32_t ACTION_COL_X = 212;
    constexpr int32_t ACTION_TOP_Y = 10;
    constexpr int32_t ACTION_BOT_Y = 42;
    constexpr int32_t ACTION_MID_Y = 26;

    inline lv_color_t colorBg()
    {
        return lv_color_hex(0x000000);
    }

    inline lv_color_t colorSurface()
    {
        return lv_color_hex(0x14161D);
    }

    inline lv_color_t colorDivider()
    {
        return lv_color_hex(0x2E3342);
    }

    inline lv_color_t colorTextPrimary()
    {
        return lv_color_hex(0xFFFFFF);
    }

    inline lv_color_t colorTextMuted()
    {
        return lv_color_hex(0xA6B0C3);
    }

    inline lv_color_t colorAccent()
    {
        return lv_color_hex(0xB967FF);
    }

    /**
     * @brief High-contrast light violet for focus borders, TBR rate, and bolus progress.
     *
     * @return Light violet color on black background.
     */
    inline lv_color_t colorViolet()
    {
        return lv_color_hex(0xC1A0FF);
    }

    inline lv_color_t colorCyan()
    {
        return lv_color_hex(0x00D8FF);
    }

    inline lv_color_t colorGreen()
    {
        return lv_color_hex(0x2EE58D);
    }

    inline lv_color_t colorAmber()
    {
        return lv_color_hex(0xFFB020);
    }

    inline lv_color_t colorRed()
    {
        return lv_color_hex(0xFF3B4E);
    }

    inline const lv_font_t *fontXs()
    {
#if LV_FONT_MONTSERRAT_12
        return &lv_font_montserrat_12;
#else
        return LV_FONT_DEFAULT;
#endif
    }

    inline const lv_font_t *fontSm()
    {
#if LV_FONT_MONTSERRAT_14
        return &lv_font_montserrat_14;
#else
        return LV_FONT_DEFAULT;
#endif
    }

    inline const lv_font_t *fontMd()
    {
#if LV_FONT_MONTSERRAT_16
        return &lv_font_montserrat_16;
#else
        return LV_FONT_DEFAULT;
#endif
    }

    inline const lv_font_t *fontLg()
    {
#if LV_FONT_MONTSERRAT_20
        return &lv_font_montserrat_20;
#else
        return LV_FONT_DEFAULT;
#endif
    }

    inline const lv_font_t *fontXl()
    {
#if LV_FONT_MONTSERRAT_24
        return &lv_font_montserrat_24;
#else
        return fontLg();
#endif
    }

    /**
     * @brief Large glucose digits font.
     *
     * @return Montserrat 32 or the largest enabled fallback.
     */
    inline const lv_font_t *fontGlucose()
    {
#if LV_FONT_MONTSERRAT_32
        return &lv_font_montserrat_32;
#else
        return fontXl();
#endif
    }

    /**
     * @brief Style a compact header back button with Design K violet outline focus.
     *
     * @param btn Back button widget.
     */
    inline void styleFlatMenuButton(lv_obj_t *btn)
    {
        lv_obj_remove_style_all(btn);
        lv_obj_set_style_radius(btn, 3, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(btn, 2, LV_PART_MAIN);
        lv_obj_set_style_border_opa(btn, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_text_font(btn, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(btn, colorTextMuted(), LV_PART_MAIN);

        lv_obj_set_style_border_opa(btn, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btn, colorViolet(), LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_text_color(btn, colorTextPrimary(), LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btn, colorTextPrimary(), LV_PART_MAIN | LV_STATE_PRESSED | LV_STATE_FOCUSED);
    }

    /**
     * @brief Style a home-screen encoder action button with minimalist outline focus.
     *
     * @param btn Home action button widget.
     * @param stop True when this button stops an active delivery.
     */
    inline void styleActionButton(lv_obj_t *btn, bool stop)
    {
        lv_obj_remove_style_all(btn);
        lv_obj_set_style_radius(btn, 4, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_text_color(btn, stop ? colorRed() : colorTextMuted(), LV_PART_MAIN);
        lv_obj_set_style_text_font(btn, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_border_width(btn, 2, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btn, stop ? colorRed() : colorViolet(), LV_STATE_FOCUSED);
        lv_obj_set_style_text_color(btn, stop ? colorRed() : colorTextPrimary(), LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btn, colorTextPrimary(), LV_STATE_PRESSED | LV_STATE_FOCUSED);
    }
} // namespace hmi_ui

#endif // HMI_UI_THEME_H
