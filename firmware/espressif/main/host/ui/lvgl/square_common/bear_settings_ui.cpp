#include "host/ui/lvgl/square_common/bear_settings_ui.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

#include "esp_timer.h"
#include "host/ui/bear/bear_renderer.hpp"
#include "host/ui/lvgl/square_common/square_ui_state.hpp"
#include "host/ui/ui_text.hpp"
#include "platform/lvgl/lvgl_wakeup.hpp"

namespace micropixel::host_ui::lvgl::square_common {
namespace {

constexpr int32_t kCompactBreakpointWidth = 600;
constexpr int32_t kSidebarMaxWidth = 236;
constexpr int32_t kCompactTopBarHeight = 92;
constexpr uint32_t kWarmIvoryBg = 0xF7F7EFU;
constexpr uint32_t kSidebarBg = 0x1E1E20U;
constexpr uint32_t kSidebarMuted = 0xAEABA4U;
constexpr uint32_t kPanelBg = 0xFFFDF9U;
constexpr uint32_t kInk = 0x181819U;
constexpr uint32_t kMuted = 0x69655EU;
constexpr uint32_t kLine = 0xDDD8CFU;
constexpr size_t kPageCount = static_cast<size_t>(bear::BearSettingsPage::kAbout) + 1U;

struct NavTag final {
    BearSettingsUi* ui;
    bear::BearSettingsPage page;
};

struct RowActionTag final {
    BearSettingsUi* ui;
    host_ui::SystemUiActionType action;
    uint32_t value;
};

const char* PageTitle(bear::BearSettingsPage page) {
    using Id = host_strings::Id;
    switch (page) {
        case bear::BearSettingsPage::kOverview:
            return UiText(Id::kBearPageOverview);
        case bear::BearSettingsPage::kBehavior:
            return UiText(Id::kBearPageBehavior);
        case bear::BearSettingsPage::kVoice:
            return UiText(Id::kBearPageVoice);
        case bear::BearSettingsPage::kCommands:
            return UiText(Id::kBearPageCommands);
        case bear::BearSettingsPage::kPrivacy:
            return UiText(Id::kBearPagePrivacy);
        case bear::BearSettingsPage::kAbout:
        default:
            return UiText(Id::kBearPageAbout);
    }
}

const char* MoodLabel(bear::BearMood mood) {
    using Id = host_strings::Id;
    switch (mood) {
        case bear::BearMood::kIdle:
            return UiText(Id::kBearMoodIdle);
        case bear::BearMood::kListening:
            return UiText(Id::kBearMoodListening);
        case bear::BearMood::kCurious:
            return UiText(Id::kBearMoodCurious);
        case bear::BearMood::kExcited:
            return UiText(Id::kBearMoodExcited);
        case bear::BearMood::kDrowsy:
            return UiText(Id::kBearMoodDrowsy);
        case bear::BearMood::kSleeping:
            return UiText(Id::kBearMoodSleeping);
        case bear::BearMood::kWaking:
            return UiText(Id::kBearMoodWaking);
    }
    return UiText(Id::kBearMoodIdle);
}

void StyleClearBox(lv_obj_t* obj) {
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
}

void AddCardRow(lv_obj_t* parent, const char* title, const char* detail, const char* value_text, uint32_t value_color,
                BearSettingsUi* ui, host_ui::SystemUiActionType action_type, uint32_t action_value, bool interactive,
                bool compact) {
    lv_obj_t* card = lv_obj_create(parent);
    lv_obj_set_size(card, LV_PCT(100), compact ? 64 : 72);
    lv_obj_set_style_radius(card, compact ? 12 : 14, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(kPanelBg), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(kLine), 0);
    lv_obj_set_style_pad_hor(card, compact ? 12 : 20, 0);
    lv_obj_set_style_pad_ver(card, compact ? 8 : 10, 0);
    lv_obj_set_scrollable(card, false);
    lv_obj_set_clickable(card, interactive);

    const bool has_value = (value_text != nullptr && value_text[0] != '\0');
    const int32_t text_pct = has_value ? (compact ? 68 : 74) : 100;

    lv_obj_t* title_label = lv_label_create(card);
    lv_label_set_text(title_label, title);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(title_label, LV_PCT(text_pct));
    lv_obj_set_style_text_color(title_label, lv_color_hex(kInk), 0);
    lv_obj_align(title_label, LV_ALIGN_TOP_LEFT, 0, 2);

    lv_obj_t* detail_label = lv_label_create(card);
    lv_label_set_text(detail_label, detail);
    lv_label_set_long_mode(detail_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(detail_label, LV_PCT(text_pct));
    lv_obj_set_style_text_color(detail_label, lv_color_hex(kMuted), 0);
    lv_obj_align(detail_label, LV_ALIGN_BOTTOM_LEFT, 0, -2);

    if (has_value) {
        lv_obj_t* value_label = lv_label_create(card);
        lv_label_set_text(value_label, value_text);
        lv_obj_set_style_text_color(value_label, lv_color_hex(value_color), 0);
        lv_obj_align(value_label, LV_ALIGN_RIGHT_MID, 0, 0);
    }

    if (interactive) {
        auto* tag = static_cast<RowActionTag*>(lv_malloc(sizeof(RowActionTag)));
        if (tag != nullptr) {
            *tag = RowActionTag{.ui = ui, .action = action_type, .value = action_value};
            lv_obj_add_event_cb(card, &BearSettingsUi::ActionRowEvent, LV_EVENT_CLICKED, tag);
            lv_obj_add_event_cb(
                card, [](lv_event_t* event) { lv_free(lv_event_get_user_data(event)); }, LV_EVENT_DELETE, tag);
        }
    }
}

}  // namespace

BearSettingsUi::BearSettingsUi(SquareSystemUiState& state) : state_(state) {}

BearSettingsUi::~BearSettingsUi() { Leave(); }

void BearSettingsUi::ClearWidgetsLocked() {
    active_ = false;
    sidebar_ = nullptr;
    for (auto*& btn : nav_buttons_) {
        btn = nullptr;
    }
    content_panel_ = nullptr;
    page_title_label_ = nullptr;
    rows_container_ = nullptr;
}

void BearSettingsUi::EmitAction(host_ui::SystemUiActionType type, uint32_t value) {
    if (action_sink_ == nullptr) {
        return;
    }
    host_ui::SystemUiAction action{};
    action.type = type;
    action.value = value;
    action.timestamp_us = static_cast<uint64_t>(esp_timer_get_time());
    action_sink_(action_context_, action);
}

std::expected<void, host_ui::SystemUiError> BearSettingsUi::Show(const host_ui::BearSettingsModel& model,
                                                                 host_ui::SystemUiActionSink action_sink,
                                                                 void* action_context) {
    if (state_.display == nullptr) {
        return std::unexpected(host_ui::SystemUiError::kRenderFailed);
    }
    if (esp_lv_adapter_lock(-1) != ESP_OK) {
        return std::unexpected(host_ui::SystemUiError::kRenderFailed);
    }

    state_.ResetHallPresentationLocked();
    state_.DeleteRootLocked();
    ClearWidgetsLocked();

    lv_obj_t* root = state_.EnsureRootLocked(kWarmIvoryBg);
    if (root == nullptr) {
        esp_lv_adapter_unlock();
        return std::unexpected(host_ui::SystemUiError::kRenderFailed);
    }

    model_ = model;
    action_sink_ = action_sink;
    action_context_ = action_context;

    const int32_t width = lv_display_get_horizontal_resolution(state_.display);
    const int32_t height = lv_display_get_vertical_resolution(state_.display);
    const bool compact = width < kCompactBreakpointWidth;
    const int32_t sidebar_w = compact ? width : std::clamp<int32_t>(width / 4, 200, kSidebarMaxWidth);

    // Charcoal navigation shell: left sidebar on wide displays, top bar on compact displays.
    sidebar_ = lv_obj_create(root);
    lv_obj_set_pos(sidebar_, 0, 0);
    lv_obj_set_size(sidebar_, sidebar_w, compact ? kCompactTopBarHeight : height);
    lv_obj_set_style_radius(sidebar_, 0, 0);
    lv_obj_set_style_border_width(sidebar_, 0, 0);
    lv_obj_set_style_bg_color(sidebar_, lv_color_hex(kSidebarBg), 0);
    lv_obj_set_style_bg_opa(sidebar_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(sidebar_, compact ? 10 : 18, 0);
    lv_obj_set_scrollable(sidebar_, false);

    lv_obj_t* brand_label = lv_label_create(sidebar_);
    lv_label_set_text(brand_label, UiText(host_strings::Id::kBearSettingsTitle));
    lv_obj_set_style_text_color(brand_label, lv_color_hex(bear::kBearWarmWhiteRgb888), 0);
    lv_obj_set_pos(brand_label, compact ? 4 : 10, compact ? 4 : 14);

    lv_obj_t* nav_col = lv_obj_create(sidebar_);
    StyleClearBox(nav_col);
    if (compact) {
        lv_obj_set_pos(nav_col, 0, 38);
        lv_obj_set_size(nav_col, width - 20, 42);
        lv_obj_set_flex_flow(nav_col, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(nav_col, 6, 0);
        lv_obj_set_scrollable(nav_col, true);
        lv_obj_set_scroll_dir(nav_col, LV_DIR_HOR);
    } else {
        lv_obj_set_pos(nav_col, 0, 66);
        lv_obj_set_size(nav_col, sidebar_w - 36, height - 150);
        lv_obj_set_flex_flow(nav_col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(nav_col, 8, 0);
    }

    for (size_t i = 0; i < kPageCount; ++i) {
        const auto page = static_cast<bear::BearSettingsPage>(i);
        lv_obj_t* btn = lv_button_create(nav_col);
        if (compact) {
            lv_obj_set_size(btn, LV_SIZE_CONTENT, 36);
            lv_obj_set_style_pad_hor(btn, 12, 0);
            lv_obj_set_style_radius(btn, 10, 0);
        } else {
            lv_obj_set_size(btn, LV_PCT(100), 50);
            lv_obj_set_style_radius(btn, 12, 0);
        }
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_border_width(btn, 0, 0);

        lv_obj_t* lbl = lv_label_create(btn);
        lv_label_set_text(lbl, PageTitle(page));
        if (compact) {
            lv_obj_center(lbl);
        } else {
            lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 14, 0);
        }

        auto* tag = static_cast<NavTag*>(lv_malloc(sizeof(NavTag)));
        if (tag != nullptr) {
            *tag = NavTag{.ui = this, .page = page};
            lv_obj_add_event_cb(btn, NavButtonEvent, LV_EVENT_CLICKED, tag);
            lv_obj_add_event_cb(btn, [](lv_event_t* ev) { lv_free(lv_event_get_user_data(ev)); }, LV_EVENT_DELETE, tag);
        }
        nav_buttons_[i] = btn;
    }

    lv_obj_t* back_btn = lv_button_create(sidebar_);
    if (compact) {
        lv_obj_set_size(back_btn, LV_SIZE_CONTENT, 30);
        lv_obj_set_style_pad_hor(back_btn, 10, 0);
        lv_obj_align(back_btn, LV_ALIGN_TOP_RIGHT, 0, 0);
        lv_obj_set_style_radius(back_btn, 10, 0);
    } else {
        lv_obj_set_size(back_btn, sidebar_w - 36, 48);
        lv_obj_align(back_btn, LV_ALIGN_BOTTOM_MID, 0, -4);
        lv_obj_set_style_radius(back_btn, 12, 0);
    }
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(0x2D2D30U), 0);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_add_event_cb(back_btn, BackButtonEvent, LV_EVENT_CLICKED, this);

    lv_obj_t* back_lbl = lv_label_create(back_btn);
    lv_label_set_text(back_lbl, UiText(host_strings::Id::kBearSettingsBack));
    lv_obj_set_style_text_color(back_lbl, lv_color_hex(bear::kBearWarmWhiteRgb888), 0);
    lv_obj_center(back_lbl);

    // Warm-white content area
    content_panel_ = lv_obj_create(root);
    StyleClearBox(content_panel_);
    const int32_t content_x = compact ? 0 : sidebar_w;
    const int32_t content_y = compact ? kCompactTopBarHeight : 0;
    const int32_t content_w = compact ? width : (width - sidebar_w);
    const int32_t content_h = compact ? (height - kCompactTopBarHeight) : height;
    const int32_t pad_h = compact ? 12 : 28;
    const int32_t pad_v = compact ? 10 : 24;
    lv_obj_set_pos(content_panel_, content_x, content_y);
    lv_obj_set_size(content_panel_, content_w, content_h);
    lv_obj_set_style_pad_hor(content_panel_, pad_h, 0);
    lv_obj_set_style_pad_ver(content_panel_, pad_v, 0);
    lv_obj_add_event_cb(content_panel_, ContentDeleteEvent, LV_EVENT_DELETE, this);

    page_title_label_ = lv_label_create(content_panel_);
    lv_obj_set_style_text_color(page_title_label_, lv_color_hex(kInk), 0);
    lv_obj_set_pos(page_title_label_, 0, compact ? 0 : 6);

    rows_container_ = lv_obj_create(content_panel_);
    StyleClearBox(rows_container_);
    const int32_t rows_y = compact ? 34 : 56;
    lv_obj_set_pos(rows_container_, 0, rows_y);
    lv_obj_set_size(rows_container_, content_w - pad_h * 2, content_h - rows_y - pad_v - 4);
    lv_obj_set_flex_flow(rows_container_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(rows_container_, compact ? 8 : 12, 0);
    lv_obj_set_scrollable(rows_container_, true);

    UpdateSidebarHighlightLocked(model_.active_page);
    RebuildContentLocked(model_);
    active_ = true;

    state_.SetHostPointerEnabledLocked(true);
    if (lv_obj_t* guest = state_.GuestFrameLocked(); guest != nullptr) {
        lv_obj_set_hidden(guest, true);
    }
    lv_obj_move_foreground(root);
    lv_obj_invalidate(root);
    lv_refr_now(state_.display);
    esp_lv_adapter_unlock();

    state_.BindHostPointerTouchSink();
    state_.input_router.BindSystemActionSink(action_sink, action_context);
    return {};
}

void BearSettingsUi::Update(const host_ui::BearSettingsModel& model) {
    if (state_.display == nullptr || esp_lv_adapter_lock(-1) != ESP_OK) {
        return;
    }
    if (!active_) {
        esp_lv_adapter_unlock();
        return;
    }
    model_ = model;
    UpdateSidebarHighlightLocked(model_.active_page);
    RebuildContentLocked(model_);
    platform::lvgl::RequestDisplayRefresh(state_.display);
    esp_lv_adapter_unlock();
}

void BearSettingsUi::Leave() {
    state_.UnbindHostPointerTouchSink();
    state_.input_router.ClearSystemActionSink(action_context_);
    if (state_.display != nullptr && esp_lv_adapter_lock(-1) == ESP_OK) {
        ClearWidgetsLocked();
        state_.SetHostPointerEnabledLocked(false);
        state_.DeleteRootLocked();
        esp_lv_adapter_unlock();
    } else {
        ClearWidgetsLocked();
    }
    action_sink_ = nullptr;
    action_context_ = nullptr;
}

void BearSettingsUi::UpdateSidebarHighlightLocked(bear::BearSettingsPage active_page) {
    for (size_t i = 0; i < kPageCount; ++i) {
        lv_obj_t* btn = nav_buttons_[i];
        if (btn == nullptr || !lv_obj_is_valid(btn)) {
            continue;
        }
        const bool selected = (i == static_cast<size_t>(active_page));
        lv_obj_set_style_bg_color(btn, lv_color_hex(selected ? bear::kBearGreenRgb888 : kSidebarBg), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        if (lv_obj_t* lbl = lv_obj_get_child(btn, 0); lbl != nullptr) {
            lv_obj_set_style_text_color(lbl, lv_color_hex(selected ? bear::kBearWarmWhiteRgb888 : kSidebarMuted), 0);
        }
    }
}

void BearSettingsUi::RebuildContentLocked(const host_ui::BearSettingsModel& model) {
    if (page_title_label_ == nullptr || rows_container_ == nullptr || !lv_obj_is_valid(rows_container_)) {
        return;
    }
    lv_label_set_text(page_title_label_, PageTitle(model.active_page));
    lv_obj_clean(rows_container_);

    const auto& p = model.preferences;
    const bool compact = state_.display != nullptr && lv_display_get_horizontal_resolution(state_.display) < kCompactBreakpointWidth;
    using Id = host_strings::Id;
    std::array<char, 32> buf{};

    switch (model.active_page) {
        case bear::BearSettingsPage::kOverview:
            AddCardRow(rows_container_, UiText(Id::kBearOverviewStateTitle), UiText(Id::kBearOverviewStateDetail),
                       MoodLabel(model.mood), bear::kBearGreenRgb888, this, host_ui::SystemUiActionType::kOpenBearSettings,
                       0U, false, compact);
            AddCardRow(rows_container_, UiText(Id::kBearOverviewNetworkTitle), UiText(Id::kBearOverviewNetworkDetail),
                       model.wifi_connected ? UiText(Id::kCommonConnected) : UiText(Id::kCommonNotConnected),
                       model.wifi_connected ? bear::kBearGreenRgb888 : kMuted, this,
                       host_ui::SystemUiActionType::kOpenBearSettings, 0U, false, compact);
            AddCardRow(rows_container_, UiText(Id::kBearOverviewVoiceTitle), UiText(Id::kBearOverviewVoiceDetail),
                       model.voice_ready ? UiText(Id::kBearStatusReady) : UiText(Id::kBearStatusStandby),
                       model.voice_ready ? bear::kBearGreenRgb888 : kMuted, this,
                       host_ui::SystemUiActionType::kOpenBearSettings, 0U, false, compact);
            std::snprintf(buf.data(), buf.size(), UiText(Id::kBearUnitSeconds),
                          static_cast<unsigned>(p.idle_timeout_seconds));
            AddCardRow(rows_container_, UiText(Id::kBearOverviewDrowsyTitle), UiText(Id::kBearOverviewDrowsyDetail),
                       buf.data(), kInk, this, host_ui::SystemUiActionType::kSelectBearSettingsPage,
                       static_cast<uint32_t>(bear::BearSettingsPage::kBehavior), true, compact);
            break;

        case bear::BearSettingsPage::kBehavior:
            std::snprintf(buf.data(), buf.size(), UiText(Id::kBearUnitSeconds),
                          static_cast<unsigned>(p.idle_timeout_seconds));
            AddCardRow(rows_container_, UiText(Id::kBearBehaviorIdleTitle), UiText(Id::kBearBehaviorIdleDetail),
                       buf.data(), bear::kBearGreenRgb888, this, host_ui::SystemUiActionType::kCycleBearIdleTimeout, 0U,
                       true, compact);
            std::snprintf(buf.data(), buf.size(), "%u%%", static_cast<unsigned>(p.animation_percent));
            AddCardRow(rows_container_, UiText(Id::kBearBehaviorAnimTitle), UiText(Id::kBearBehaviorAnimDetail),
                       buf.data(), bear::kBearGreenRgb888, this, host_ui::SystemUiActionType::kCycleBearAnimPercent, 0U,
                       true, compact);
            AddCardRow(rows_container_, UiText(Id::kBearBehaviorCuriousTitle), UiText(Id::kBearBehaviorCuriousDetail),
                       bear::BearPreferenceEnabled(p, bear::kCuriousReaction) ? UiText(Id::kBearStatusEnabled)
                                                                              : UiText(Id::kBearStatusDisabled),
                       bear::BearPreferenceEnabled(p, bear::kCuriousReaction) ? bear::kBearGreenRgb888 : kMuted, this,
                       host_ui::SystemUiActionType::kToggleBearPrefFlag, bear::kCuriousReaction, true, compact);
            break;

        case bear::BearSettingsPage::kVoice:
            AddCardRow(rows_container_, UiText(Id::kBearVoiceTouchSfxTitle), UiText(Id::kBearVoiceTouchSfxDetail),
                       bear::BearPreferenceEnabled(p, bear::kTouchSounds) ? UiText(Id::kBearStatusEnabled)
                                                                          : UiText(Id::kBearStatusDisabled),
                       bear::BearPreferenceEnabled(p, bear::kTouchSounds) ? bear::kBearGreenRgb888 : kMuted, this,
                       host_ui::SystemUiActionType::kToggleBearPrefFlag, bear::kTouchSounds, true, compact);
            AddCardRow(rows_container_, UiText(Id::kBearVoiceWakeSfxTitle), UiText(Id::kBearVoiceWakeSfxDetail),
                       bear::BearPreferenceEnabled(p, bear::kWakeCue) ? UiText(Id::kBearStatusEnabled)
                                                                      : UiText(Id::kBearStatusDisabled),
                       bear::BearPreferenceEnabled(p, bear::kWakeCue) ? bear::kBearGreenRgb888 : kMuted, this,
                       host_ui::SystemUiActionType::kToggleBearPrefFlag, bear::kWakeCue, true, compact);
            AddCardRow(rows_container_, UiText(Id::kBearVoiceContinuousTitle), UiText(Id::kBearVoiceContinuousDetail),
                       bear::BearPreferenceEnabled(p, bear::kContinuousListening) ? UiText(Id::kBearStatusEnabled)
                                                                                  : UiText(Id::kBearStatusDisabled),
                       bear::BearPreferenceEnabled(p, bear::kContinuousListening) ? bear::kBearGreenRgb888 : kMuted,
                       this, host_ui::SystemUiActionType::kToggleBearPrefFlag, bear::kContinuousListening, true,
                       compact);
            std::snprintf(buf.data(), buf.size(), "%u%%", static_cast<unsigned>(p.answer_gain_per_mille / 10U));
            AddCardRow(rows_container_, UiText(Id::kBearVoiceGainTitle), UiText(Id::kBearVoiceGainDetail), buf.data(),
                       bear::kBearGreenRgb888, this, host_ui::SystemUiActionType::kCycleBearAnswerGain, 0U, true,
                       compact);
            break;

        case bear::BearSettingsPage::kCommands:
            AddCardRow(rows_container_, UiText(Id::kBearCommandsOfflineTitle), UiText(Id::kBearCommandsOfflineDetail),
                       bear::BearPreferenceEnabled(p, bear::kLocalCommands) ? UiText(Id::kBearStatusEnabled)
                                                                            : UiText(Id::kBearStatusDisabled),
                       bear::BearPreferenceEnabled(p, bear::kLocalCommands) ? bear::kBearGreenRgb888 : kMuted, this,
                       host_ui::SystemUiActionType::kToggleBearPrefFlag, bear::kLocalCommands, true, compact);
            AddCardRow(rows_container_, UiText(Id::kBearCommandsWakeTitle), UiText(Id::kBearCommandsWakeDetail),
                       UiText(Id::kBearStatusBuiltin), bear::kBearGreenRgb888, this,
                       host_ui::SystemUiActionType::kOpenBearSettings, 0U, false, compact);
            AddCardRow(rows_container_, UiText(Id::kBearCommandsMediaTitle), UiText(Id::kBearCommandsMediaDetail),
                       UiText(Id::kBearStatusBuiltin), bear::kBearGreenRgb888, this,
                       host_ui::SystemUiActionType::kOpenBearSettings, 0U, false, compact);
            AddCardRow(rows_container_, UiText(Id::kBearCommandsNavTitle), UiText(Id::kBearCommandsNavDetail),
                       UiText(Id::kBearStatusBuiltin), bear::kBearGreenRgb888, this,
                       host_ui::SystemUiActionType::kOpenBearSettings, 0U, false, compact);
            break;

        case bear::BearSettingsPage::kPrivacy:
            AddCardRow(rows_container_, UiText(Id::kBearPrivacyClearTitle), UiText(Id::kBearPrivacyClearDetail),
                       UiText(Id::kBearActionClearNow), bear::kBearGreenRgb888, this,
                       host_ui::SystemUiActionType::kClearBearContext, 0U, true, compact);
            AddCardRow(rows_container_, UiText(Id::kBearPrivacyBoundaryTitle), UiText(Id::kBearPrivacyBoundaryDetail),
                       UiText(Id::kBearStatusSafe), kMuted, this, host_ui::SystemUiActionType::kOpenBearSettings, 0U,
                       false, compact);
            break;

        case bear::BearSettingsPage::kAbout:
        default:
            AddCardRow(rows_container_, UiText(Id::kBearAboutCompanionTitle), UiText(Id::kBearAboutCompanionDetail),
                       model.firmware_version[0] != '\0' ? model.firmware_version.data() : "0.9.6", kInk, this,
                       host_ui::SystemUiActionType::kOpenBearSettings, 0U, false, compact);
            AddCardRow(rows_container_, UiText(Id::kBearAboutPlatformTitle), UiText(Id::kBearAboutPlatformDetail), "M3",
                       bear::kBearGreenRgb888, this, host_ui::SystemUiActionType::kOpenBearSettings, 0U, false, compact);
            break;
    }
}

void BearSettingsUi::NavButtonEvent(lv_event_t* event) {
    auto* tag = static_cast<NavTag*>(lv_event_get_user_data(event));
    if (tag != nullptr && tag->ui != nullptr) {
        tag->ui->EmitAction(host_ui::SystemUiActionType::kSelectBearSettingsPage, static_cast<uint32_t>(tag->page));
    }
}

void BearSettingsUi::BackButtonEvent(lv_event_t* event) {
    auto* self = static_cast<BearSettingsUi*>(lv_event_get_user_data(event));
    if (self != nullptr) {
        self->EmitAction(host_ui::SystemUiActionType::kCloseBearSettings);
    }
}

void BearSettingsUi::ActionRowEvent(lv_event_t* event) {
    auto* data = static_cast<RowActionTag*>(lv_event_get_user_data(event));
    if (data != nullptr && data->ui != nullptr) {
        data->ui->EmitAction(data->action, data->value);
    }
}

void BearSettingsUi::ContentDeleteEvent(lv_event_t* event) {
    auto* self = static_cast<BearSettingsUi*>(lv_event_get_user_data(event));
    if (self != nullptr) {
        self->ClearWidgetsLocked();
    }
}

}  // namespace micropixel::host_ui::lvgl::square_common
