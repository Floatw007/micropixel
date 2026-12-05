#include "apps/bear/bear_settings_ui.hpp"

#if !defined(MICROPIXEL_MODEL_TESTING)
#include "sdk/fixed_string.hpp"
#endif

namespace bear {

namespace mp = micropixel;

namespace {

constexpr int32_t kSidebarWidth = 235;
constexpr int32_t kNavTop = 92;
constexpr int32_t kNavHeight = 58;
constexpr int32_t kContentX = 255;
constexpr int32_t kRowTop = 132;
constexpr int32_t kRowHeight = 70;

#if !defined(MICROPIXEL_MODEL_TESTING)
constexpr mp::Color kBackground = mp::Color::Rgb(247U, 245U, 240U);
constexpr mp::Color kEye = mp::Color::Rgb(247U, 245U, 240U);
constexpr mp::Color kPanel = mp::Color::Rgb(255U, 253U, 249U);
constexpr mp::Color kSidebar = mp::Color::Rgb(30U, 30U, 32U);
constexpr mp::Color kSidebarMuted = mp::Color::Rgb(174U, 171U, 164U);
constexpr mp::Color kInk = mp::Color::Rgb(24U, 24U, 25U);
constexpr mp::Color kMuted = mp::Color::Rgb(105U, 101U, 94U);
constexpr mp::Color kLine = mp::Color::Rgb(221U, 216U, 207U);
constexpr mp::Color kGood = mp::Color::Rgb(44U, 145U, 91U);

using Line = mp::FixedString<240U>;

bool DrawSettingsRow(mp::RasterDrawList& list, int32_t width, uint32_t row, const char* title, const char* detail,
                     const char* value, mp::Color value_color = kMuted) {
    const mp::Rect box = ContentRowVisualRect(width, row);
    if (!list.FillRect(box, kPanel)) return false;
    if (!list.FillRect({box.x + 16, box.y + kRowHeight - 7, width - kContentX - 56, 1}, kLine)) return false;
    if (!list.Text({box.x + 22, box.y + 10}, title, kInk, mp::SystemFont::kMedium)) return false;
    if (!list.Text({box.x + 22, box.y + 38}, detail, kMuted, mp::SystemFont::kSmall)) return false;
    return value == nullptr || list.Text({width - 170, box.y + 19}, value, value_color, mp::SystemFont::kMedium);
}
#endif

}  // namespace

const char* SettingsTitle(SettingsPage page) {
    switch (page) {
        case SettingsPage::kOverview:
            return "状态总览";
        case SettingsPage::kBehavior:
            return "Bear 行为";
        case SettingsPage::kVoice:
            return "声音与语音";
        case SettingsPage::kCommands:
            return "本地指令";
        case SettingsPage::kPrivacy:
            return "隐私";
        case SettingsPage::kDiagnostics:
            return "测试与诊断";
        case SettingsPage::kAbout:
            return "关于";
        case SettingsPage::kCount:
            break;
    }
    return "Bear 设置";
}

mp::Rect CloseButtonHitRect(int32_t width) { return {width - 170, 0, 170, 76}; }

mp::Rect CloseButtonVisualRect(int32_t width) { return {width - 170, 20, 146, 48}; }

mp::Rect NavItemHitRect(uint32_t index) {
    return {0, kNavTop + static_cast<int32_t>(index) * kNavHeight, kSidebarWidth, kNavHeight};
}

mp::Rect ContentRowHitRect(int32_t width, uint32_t row) {
    return {kSidebarWidth, kRowTop + static_cast<int32_t>(row) * kRowHeight, width - kSidebarWidth, kRowHeight};
}

mp::Rect ContentRowVisualRect(int32_t width, uint32_t row) {
    return {kContentX, kRowTop + static_cast<int32_t>(row) * kRowHeight, width - kContentX - 24, kRowHeight - 6};
}

SettingsHit HitTestSettings(mp::Point point, int32_t width, int32_t height, SettingsPage page) {
    if (point.x < 0 || point.y < 0 || point.x >= width || point.y >= height) return {};
    if (CloseButtonHitRect(width).contains(point)) return {SettingsAction::kClose, page};

    for (uint32_t index = 0U; index < static_cast<uint32_t>(SettingsPage::kCount); ++index) {
        if (NavItemHitRect(index).contains(point)) {
            return {SettingsAction::kSelectPage, static_cast<SettingsPage>(index)};
        }
    }

    if (point.x < kSidebarWidth || point.y < kRowTop) return {};
    const uint32_t row = static_cast<uint32_t>((point.y - kRowTop) / kRowHeight);
    if (!ContentRowHitRect(width, row).contains(point)) return {};

    switch (page) {
        case SettingsPage::kBehavior:
            if (row == 0U) return {SettingsAction::kCycleIdleTimeout, page};
            if (row == 1U) return {SettingsAction::kCycleAnimation, page};
            if (row == 2U) return {SettingsAction::kToggleCuriousReaction, page};
            if (row == 3U) return {SettingsAction::kToggleTouchSounds, page};
            break;
        case SettingsPage::kVoice:
            if (row == 0U) return {SettingsAction::kCycleAnswerGain, page};
            if (row == 1U) return {SettingsAction::kToggleWakeCue, page};
            break;
        case SettingsPage::kCommands:
            if (row == 0U) return {SettingsAction::kToggleLocalCommands, page};
            break;
        case SettingsPage::kPrivacy:
            if (row == 1U) return {SettingsAction::kClearVoiceContext, page};
            break;
        case SettingsPage::kDiagnostics:
            if (row == 0U) return {SettingsAction::kRunMicDiagnostic, page};
            if (row == 1U) return {SettingsAction::kRunSpeakerDiagnostic, page};
            return {SettingsAction::kRefreshDiagnostics, page};
        case SettingsPage::kAbout:
            if (row == 2U) return {SettingsAction::kOpenSystemSettings, page};
            break;
        case SettingsPage::kOverview:
        case SettingsPage::kCount:
            break;
    }
    return {};
}

#if !defined(MICROPIXEL_MODEL_TESTING)

bool DrawSettings(mp::RasterDrawList& list, int32_t width, int32_t height, SettingsPage page,
                  const Preferences& preferences, const mp::VoiceInfo& voice_info,
                  const mp::VoiceDiagnostics& voice_diagnostics, bool voice_available, bool audio_enabled) {
    static constexpr const char* kNavigation[] = {"总览", "Bear 行为", "声音与语音", "本地指令",
                                                  "隐私", "诊断",      "关于"};
    if (!list.FillRect({0, 0, width, height}, kBackground) || !list.FillRect({0, 0, kSidebarWidth, height}, kSidebar)) {
        return false;
    }
    if (!list.Text({28, 24}, "Bear 设置", kEye, mp::SystemFont::kLarge) ||
        !list.Text({28, 58}, "设备上的个人伙伴", kSidebarMuted, mp::SystemFont::kSmall)) {
        return false;
    }
    for (uint32_t index = 0U; index < static_cast<uint32_t>(SettingsPage::kCount); ++index) {
        const mp::Rect nav_rect = NavItemHitRect(index);
        const bool selected = index == static_cast<uint32_t>(page);
        if (selected && !list.FillRect({12, nav_rect.y + 4, 211, 48}, kBackground)) return false;
        if (!list.Text({28, nav_rect.y + 16}, kNavigation[index], selected ? kInk : kSidebarMuted,
                       mp::SystemFont::kMedium)) {
            return false;
        }
    }
    const mp::Rect close_rect = CloseButtonVisualRect(width);
    if (!list.Text({262, 24}, SettingsTitle(page), kInk, mp::SystemFont::kTitle) ||
        !list.Text({262, 68}, "设置会自动保存到 Bear 的私有空间", kMuted, mp::SystemFont::kSmall) ||
        !list.FillRect(close_rect, kPanel) ||
        !list.Text({close_rect.x + 24, 34}, "返回 Bear", kInk, mp::SystemFont::kMedium)) {
        return false;
    }

    Line value;
    switch (page) {
        case SettingsPage::kOverview:
            if (!DrawSettingsRow(list, width, 0U, "云端语音", "Voice Profile 与网关线路",
                                 voice_info.configured ? (voice_info.route_online ? "已连接" : "已配置") : "未配置",
                                 voice_info.route_online ? kGood : kMuted) ||
                !DrawSettingsRow(list, width, 1U, "本地识别", "MultiNet 常用命令",
                                 voice_info.local_commands ? "可用" : "不可用",
                                 voice_info.local_commands ? kGood : kMuted) ||
                !DrawSettingsRow(list, width, 2U, "麦克风", "当前输入电平", voice_available ? "正常" : "不可用",
                                 voice_available ? kGood : kMuted) ||
                !DrawSettingsRow(list, width, 3U, "扬声器", "低音量试听位于诊断页", audio_enabled ? "正常" : "不可用",
                                 audio_enabled ? kGood : kMuted) ||
                !DrawSettingsRow(list, width, 4U, "安全", "地址、令牌、CA 与云端密钥", "已隐藏")) {
                return false;
            }
            break;
        case SettingsPage::kBehavior:
            value.AppendUint(preferences.idle_timeout_seconds);
            value.Append(" 秒");
            if (!DrawSettingsRow(list, width, 0U, "自动休息", "点击切换 30 / 40 / 50 秒", value.c_str())) {
                return false;
            }
            value.Clear();
            value.AppendUint(preferences.animation_percent);
            value.Append("%");
            if (!DrawSettingsRow(list, width, 1U, "动画强度", "控制呼吸、倾斜与形变", value.c_str()) ||
                !DrawSettingsRow(list, width, 2U, "好奇反应", "拖动时跟随手指观察",
                                 PreferenceEnabled(preferences, kCuriousReaction) ? "开启" : "关闭") ||
                !DrawSettingsRow(list, width, 3U, "触摸音效", "轻触与拖动时播放轻提示",
                                 PreferenceEnabled(preferences, kTouchSounds) ? "开启" : "关闭")) {
                return false;
            }
            break;
        case SettingsPage::kVoice:
            value.AppendUint(preferences.answer_gain_per_mille / 10U);
            value.Append("%");
            if (!DrawSettingsRow(list, width, 0U, "回答音量上限", "点击以 10% 为步长调整", value.c_str()) ||
                !DrawSettingsRow(list, width, 1U, "首次唤醒提示音", "仅从睡眠进入清醒时播放",
                                 PreferenceEnabled(preferences, kWakeCue) ? "开启" : "关闭") ||
                !DrawSettingsRow(list, width, 2U, "流式回答", "文本与音频由 Host 固定提供",
                                 voice_available ? "Host 固定" : "不可用") ||
                !DrawSettingsRow(list, width, 3U, "音色与语速", "由当前 Voice Profile 决定", "只读")) {
                return false;
            }
            break;
        case SettingsPage::kCommands:
            if (!DrawSettingsRow(list, width, 0U, "启用本地命令", "命中后立即执行并取消云会话",
                                 PreferenceEnabled(preferences, kLocalCommands) ? "开启" : "关闭") ||
                !DrawSettingsRow(list, width, 1U, "睡觉吧 / 醒醒", "固定 MultiNet 词表", "本地") ||
                !DrawSettingsRow(list, width, 2U, "大声一点 / 小声一点", "固定 MultiNet 词表", "本地") ||
                !DrawSettingsRow(list, width, 3U, "识别策略", "本地与云端并行，未命中不等待", "并行")) {
                return false;
            }
            break;
        case SettingsPage::kPrivacy:
            if (!DrawSettingsRow(list, width, 0U, "原始音频", "默认不保存；诊断最长开启 10 分钟", "不保存") ||
                !DrawSettingsRow(list, width, 1U, "清除对话上下文", "清除当前连接的八轮临时上下文", "清除") ||
                !DrawSettingsRow(list, width, 2U, "设备凭据", "Guest 无权读取敏感配置", "Host 保管") ||
                !DrawSettingsRow(list, width, 3U, "麦克风提示", "监听时由 Bear 动画明确反馈", "开启")) {
                return false;
            }
            break;
        case SettingsPage::kDiagnostics:
            value.AppendUint(voice_diagnostics.input_level_per_mille / 10U);
            value.Append("%");
            if (!DrawSettingsRow(list, width, 0U, "麦克风电平", "不启动第二路采音会话", value.c_str()) ||
                !DrawSettingsRow(list, width, 1U, "扬声器试听", "以安全的应用音效音量播放", "试听") ||
                !DrawSettingsRow(list, width, 2U, "Opus 发送队列", "固定容量与背压状态",
                                 voice_diagnostics.frames_dropped == 0U ? "正常" : "有丢帧") ||
                !DrawSettingsRow(list, width, 3U, "最近链路耗时", "ASR / LLM / TTS 阶段",
                                 voice_diagnostics.first_audio_ms == 0U ? "暂无" : "已有数据") ||
                !DrawSettingsRow(list, width, 4U, "下行音频保存", "仅诊断期间临时启用", "关闭")) {
                return false;
            }
            break;
        case SettingsPage::kAbout:
            if (!DrawSettingsRow(list, width, 0U, "Bear", "micropixel.bear", "0.1.0") ||
                !DrawSettingsRow(list, width, 1U, "Voice 协议", "自有 WebSocket 流式协议", "v2") ||
                !DrawSettingsRow(list, width, 2U, "系统设置", "Wi-Fi、亮度、系统音量与固件", "打开") ||
                !DrawSettingsRow(list, width, 3U, "许可证", "开源组件与第三方声明", "查看")) {
                return false;
            }
            break;
        case SettingsPage::kCount:
            return false;
    }
    return true;
}

#endif

}  // namespace bear
