#ifndef MICROPIXEL_HOST_VOICE_VOICE_SESSION_STATE_HPP
#define MICROPIXEL_HOST_VOICE_VOICE_SESSION_STATE_HPP

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>

#include "device/contracts/voice.hpp"

namespace micropixel::host::voice {

struct VoiceSessionIdentity final {
    uint32_t session_id{};
    uint32_t generation{};
};

class VoiceSessionState final {
   public:
    static constexpr uint32_t kTranscriptCapacity = 512U;
    static constexpr uint32_t kResponseCapacity = 4096U;

    VoiceSessionState() = default;
    VoiceSessionState(const VoiceSessionState&) = delete;
    VoiceSessionState& operator=(const VoiceSessionState&) = delete;

    [[nodiscard]] bool TryReserveConfigure();
    void ReleaseConfigure();
    [[nodiscard]] bool TryReserveIdleCleanup();

    [[nodiscard]] bool TryReserveSession();
    void CancelReservedOffline();
    [[nodiscard]] VoiceSessionIdentity ActivateReservedSession(bool host_owned = false);
    void AbortSessionStart();
    void EndSessionReservation();
    [[nodiscard]] bool FinishToFollowUpOrEndReservation(bool arm_follow_up, bool host_owned = false);

    [[nodiscard]] bool IsSessionActive() const { return session_active_atomic_.load(std::memory_order_acquire); }
    [[nodiscard]] bool IsHostOwnedSession() const;
    [[nodiscard]] bool HasTurnError() const;
    [[nodiscard]] bool IsCancelled() const { return cancel_.load(std::memory_order_acquire); }
    [[nodiscard]] const std::atomic<bool>& CancelFlag() const { return cancel_; }

    [[nodiscard]] VoiceSessionIdentity SnapshotIdentity() const;
    [[nodiscard]] VoiceSessionIdentity AdvanceGenerationForLocalCommand();
    [[nodiscard]] VoiceSessionIdentity MarkCancelledAndEmitIdle();

    void SetState(uint8_t state, int32_t status = MICROPIXEL_STATUS_OK);
    void SetFollowUpListening(bool host_owned = false);
    void ClearFollowUpListeningIfInactive();
    void FinishSession(int32_t status);

    void SetInputLevel(uint16_t level, bool emit_event);
    void RecordFirstTranscript();
    void RecordFirstResponseText();
    void RecordFirstAudio();

    void AppendText(uint8_t kind, const char* text, size_t length, bool final);
    void ReplaceTranscript(const char* text, size_t length, bool final);
    [[nodiscard]] int32_t ReadText(uint8_t kind, uint32_t revision, uint32_t offset, std::span<uint8_t> destination,
                                   device::VoiceTextResult& result) const;
    [[nodiscard]] int32_t GetState(micropixel_voice_state_response_t& state) const;
    void FillDiagnostics(micropixel_voice_diagnostics_t& diagnostics) const;

    void BindUpdateSink(device::VoiceUpdateSink sink, void* context);
    void UnbindUpdateSink(void* context);
    void Emit(uint16_t event_id, int32_t status, const micropixel_voice_event_payload_t& payload) const;
    void EmitLocalCommand(uint8_t command_id, int32_t status) const;

   private:
    void ResetTextLocked();
    void RecordLatencyIfFirst(std::atomic<uint32_t>& metric) const;

    mutable std::mutex mutex_;
    mutable std::condition_variable emit_cv_;
    std::array<char, kTranscriptCapacity + 1U> transcript_{};
    std::array<char, kResponseCapacity + 1U> response_{};
    uint32_t transcript_length_{};
    uint32_t response_length_{};
    uint32_t transcript_revision_{};
    uint32_t response_revision_{};
    uint8_t transcript_flags_{};
    uint8_t response_flags_{};
    uint8_t state_{MICROPIXEL_VOICE_STATE_IDLE};
    uint16_t input_level_{};
    uint32_t session_id_{};
    uint32_t generation_{};
    struct SinkSlot final {
        device::VoiceUpdateSink sink{};
        void* context{};
    };

    bool session_active_{};
    bool configuring_{};
    bool cancel_state_emitted_{};
    bool follow_up_listening_{};
    bool host_owned_session_{};
    bool turn_error_{};
    mutable uint32_t emit_inflight_{};
    std::array<SinkSlot, 2U> sinks_{};

    std::atomic<bool> session_active_atomic_{};
    std::atomic<bool> cancel_{};
    std::atomic<uint64_t> session_started_us_{};
    std::atomic<uint32_t> first_transcript_ms_{};
    std::atomic<uint32_t> first_response_text_ms_{};
    std::atomic<uint32_t> first_audio_ms_{};
    std::atomic<int32_t> last_status_{MICROPIXEL_STATUS_OK};
};

}  // namespace micropixel::host::voice

#endif
