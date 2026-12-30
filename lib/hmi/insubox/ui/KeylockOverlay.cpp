#include "KeylockOverlay.h"
#include "UiTheme.h"

namespace hmi_ui
{
    namespace
    {
        constexpr int32_t MAIN_BAR_X = 158;
        constexpr int32_t MAIN_BAR_Y = 52;
        constexpr int32_t MAIN_BAR_W = 124;
        constexpr int32_t MAIN_BAR_H = 23;

        constexpr int32_t COL_BOX_X = ACTION_COL_X - 4;
        constexpr int32_t COL_BOX_Y = 6;
        constexpr int32_t COL_BOX_W = DISPLAY_WIDTH - COL_BOX_X - 6;
        constexpr int32_t COL_BOX_H = DISPLAY_HEIGHT - 12;

        const char *const kStepSymbols[3] = {LV_SYMBOL_UP, LV_SYMBOL_DOWN, LV_SYMBOL_OK};
    } // namespace

    void KeylockOverlay::drawPadlock(lv_event_t *event)
    {
        auto *obj = static_cast<lv_obj_t *>(lv_event_get_target(event));
        auto *layer = lv_event_get_layer(event);
        if (obj == nullptr || layer == nullptr)
        {
            return;
        }

        lv_area_t box{};
        lv_obj_get_coords(obj, &box);

        lv_draw_line_dsc_t shackle{};
        lv_draw_line_dsc_init(&shackle);
        shackle.width = 2;
        shackle.color = colorViolet();
        shackle.p1.x = box.x1 + 3;
        shackle.p1.y = box.y1 + 6;
        shackle.p2.x = box.x1 + 3;
        shackle.p2.y = box.y1 + 2;
        lv_draw_line(layer, &shackle);

        shackle.p1.x = box.x1 + 3;
        shackle.p1.y = box.y1 + 2;
        shackle.p2.x = box.x1 + 9;
        shackle.p2.y = box.y1 + 2;
        lv_draw_line(layer, &shackle);

        shackle.p1.x = box.x1 + 9;
        shackle.p1.y = box.y1 + 2;
        shackle.p2.x = box.x1 + 9;
        shackle.p2.y = box.y1 + 6;
        lv_draw_line(layer, &shackle);

        lv_draw_rect_dsc_t body{};
        lv_draw_rect_dsc_init(&body);
        body.bg_color = colorViolet();
        body.bg_opa = LV_OPA_COVER;
        body.radius = 2;
        lv_area_t bodyArea{box.x1 + 1, box.y1 + 6, box.x1 + 11, box.y1 + 13};
        lv_draw_rect(layer, &body, &bodyArea);
    }

    void KeylockOverlay::createWidgets(lv_obj_t *parent, Placement placement)
    {
        mPlacement = placement;
        const bool isBar = (placement == Placement::MAIN_BOTTOM);

        mRoot = lv_obj_create(parent);
        lv_obj_remove_style_all(mRoot);
        lv_obj_set_size(mRoot, isBar ? MAIN_BAR_W : COL_BOX_W, isBar ? MAIN_BAR_H : COL_BOX_H);
        lv_obj_set_pos(mRoot, isBar ? MAIN_BAR_X : COL_BOX_X, isBar ? MAIN_BAR_Y : COL_BOX_Y);
        lv_obj_set_style_bg_color(mRoot, colorSurface(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(mRoot, 2, LV_PART_MAIN);
        lv_obj_set_style_border_color(mRoot, colorViolet(), LV_PART_MAIN);
        lv_obj_set_style_radius(mRoot, 4, LV_PART_MAIN);
        lv_obj_set_scrollable(mRoot, false);

        lv_obj_add_event_cb(
            mRoot,
            [](lv_event_t *e) {
                auto *self = static_cast<KeylockOverlay *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mRoot = nullptr;
                    self->mStepPills.fill(nullptr);
                    self->mStepLabels.fill(nullptr);
                }
            },
            LV_EVENT_DELETE, this);

        lv_obj_t *icon = lv_obj_create(mRoot);
        lv_obj_remove_style_all(icon);
        lv_obj_set_size(icon, 12, 14);
        lv_obj_set_pos(icon, isBar ? 4 : 7, isBar ? 2 : 6);
        lv_obj_add_event_cb(icon, drawPadlock, LV_EVENT_DRAW_MAIN, nullptr);

        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, "LOCK");
        lv_obj_set_style_text_font(title, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_pos(title, isBar ? 19 : 23, isBar ? 3 : 7);

        const int32_t pillW = isBar ? 19 : 20;
        const int32_t pillH = isBar ? 17 : 24;
        const int32_t pillGap = 2;
        const int32_t pillStartX = isBar ? 58 : 1;
        const int32_t pillY = isBar ? 1 : 29;

        for (uint8_t i = 0U; i < STEP_COUNT; ++i)
        {
            lv_obj_t *pill = lv_obj_create(mRoot);
            lv_obj_remove_style_all(pill);
            lv_obj_set_size(pill, pillW, pillH);
            lv_obj_set_pos(pill, pillStartX + static_cast<int32_t>(i) * (pillW + pillGap), pillY);
            lv_obj_set_style_radius(pill, 3, LV_PART_MAIN);
            lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_scrollable(pill, false);

            lv_obj_t *lbl = lv_label_create(pill);
            lv_label_set_text(lbl, kStepSymbols[i]);
            lv_obj_set_style_text_font(lbl, fontXs(), LV_PART_MAIN);
            lv_obj_center(lbl);

            mStepPills[i] = pill;
            mStepLabels[i] = lbl;
        }
    }

    void KeylockOverlay::show(lv_obj_t *parent, uint8_t step, Placement placement)
    {
        if (parent == nullptr)
        {
            return;
        }
        if (mRoot != nullptr && mPlacement != placement)
        {
            close();
        }
        if (mRoot == nullptr)
        {
            createWidgets(parent, placement);
        }
        setStep(step);
        if (mRoot != nullptr)
        {
            lv_obj_move_foreground(mRoot);
        }
    }

    void KeylockOverlay::setStep(uint8_t step)
    {
        if (mRoot == nullptr)
        {
            return;
        }
        for (uint8_t i = 0U; i < STEP_COUNT; ++i)
        {
            lv_obj_t *pill = mStepPills[i];
            lv_obj_t *lbl = mStepLabels[i];
            if (pill == nullptr || lbl == nullptr)
            {
                continue;
            }
            if (i < step)
            {
                lv_obj_set_style_bg_color(pill, colorGreen(), LV_PART_MAIN);
                lv_obj_set_style_border_width(pill, 0, LV_PART_MAIN);
                lv_obj_set_style_text_color(lbl, colorBg(), LV_PART_MAIN);
            }
            else if (i == step)
            {
                lv_obj_set_style_bg_color(pill, colorBg(), LV_PART_MAIN);
                lv_obj_set_style_border_width(pill, 2, LV_PART_MAIN);
                lv_obj_set_style_border_color(pill, colorViolet(), LV_PART_MAIN);
                lv_obj_set_style_text_color(lbl, colorTextPrimary(), LV_PART_MAIN);
            }
            else
            {
                lv_obj_set_style_bg_color(pill, colorBg(), LV_PART_MAIN);
                lv_obj_set_style_border_width(pill, 1, LV_PART_MAIN);
                lv_obj_set_style_border_color(pill, colorDivider(), LV_PART_MAIN);
                lv_obj_set_style_text_color(lbl, colorTextMuted(), LV_PART_MAIN);
            }
        }
    }

    void KeylockOverlay::close()
    {
        if (mRoot != nullptr)
        {
            lv_obj_t *root = mRoot;
            mRoot = nullptr;
            mStepPills.fill(nullptr);
            mStepLabels.fill(nullptr);
            lv_obj_del(root);
        }
    }
} // namespace hmi_ui
