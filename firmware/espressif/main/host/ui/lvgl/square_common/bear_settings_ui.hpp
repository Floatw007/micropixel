#pragma once

#include <cstdint>
#include <expected>

#include "esp_lv_adapter.h"
#include "host/ui/system_ui.hpp"

namespace micropixel::host_ui::lvgl::square_common {

class SquareSystemUiState;

class BearSettingsUi final {
   public:
    explicit BearSettingsUi(SquareSystemUiState& state);
    BearSettingsUi(const BearSettingsUi&) = delete;
    BearSettingsUi& operator=(const BearSettingsUi&) = delete;
    ~BearSettingsUi();

    [[nodiscard]] std::expected<void, host_ui::SystemUiError> Show(const host_ui::BearSettingsModel& model,
                                                                   host_ui::SystemUiActionSink action_sink,
                                                                   void* action_context);
    void Update(const host_ui::BearSettingsModel& model);
    void Leave();
    [[nodiscard]] bool IsActiveLocked() const { return active_; }
    static void ActionRowEvent(lv_event_t* event);

   private:
    static void NavButtonEvent(lv_event_t* event);
    static void BackButtonEvent(lv_event_t* event);
    static void ContentDeleteEvent(lv_event_t* event);

    void RebuildContentLocked(const host_ui::BearSettingsModel& model);
    void UpdateSidebarHighlightLocked(bear::BearSettingsPage active_page);
    void ClearWidgetsLocked();
    void EmitAction(host_ui::SystemUiActionType type, uint32_t value = 0U);

    SquareSystemUiState& state_;
    host_ui::BearSettingsModel model_{};
    host_ui::SystemUiActionSink action_sink_{};
    void* action_context_{};
    lv_obj_t* sidebar_{};
    lv_obj_t* nav_buttons_[static_cast<size_t>(bear::BearSettingsPage::kAbout) + 1U]{};
    lv_obj_t* content_panel_{};
    lv_obj_t* page_title_label_{};
    lv_obj_t* rows_container_{};
    bool active_{};
};

}  // namespace micropixel::host_ui::lvgl::square_common
