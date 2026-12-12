#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "fake_nvs.hpp"
#include "host/voice/host_voice_commands.hpp"
#include "host/voice/voice_audio_pipeline.hpp"
#include "host/voice/voice_profile_store.hpp"
#include "host/voice/voice_session_state.hpp"

namespace {

using micropixel::device::Audio;
using micropixel::device::PcmCompletionSink;
using micropixel::device::PcmReadResult;
using micropixel::device::PcmSource;
using micropixel::device::PcmStreamHandle;
using micropixel::device::VoiceTextResult;
using micropixel::device::VoiceUpdate;
using micropixel::host::voice::kVoiceProfileAllowInsecure;
using micropixel::host::voice::kVoiceProfileMagic;
using micropixel::host::voice::kVoiceProfileVersion;
using micropixel::host::voice::VoiceAudioPipeline;
using micropixel::host::voice::VoiceProfileStatus;
using micropixel::host::voice::VoiceProfileStore;
using micropixel::host::voice::VoiceProfileWireHeader;
using micropixel::host::voice::VoiceSessionIdentity;
using micropixel::host::voice::VoiceSessionState;

void Require(bool condition) {
    if (!condition) std::abort();
}

std::vector<uint8_t> BuildProfileWire(uint32_t revision, uint16_t flags, const std::string& url, const std::string& ca,
                                      const std::string& token) {
    VoiceProfileWireHeader header{};
    header.magic = kVoiceProfileMagic;
    header.version = kVoiceProfileVersion;
    header.size = sizeof(header);
    header.revision = revision;
    header.url_length = static_cast<uint16_t>(url.size());
    header.ca_length = static_cast<uint16_t>(ca.size());
    header.token_length = static_cast<uint16_t>(token.size());
    header.flags = flags;
    std::vector<uint8_t> out(sizeof(header) + url.size() + ca.size() + token.size());
    std::memcpy(out.data(), &header, sizeof(header));
    size_t offset = sizeof(header);
    std::memcpy(out.data() + offset, url.data(), url.size());
    offset += url.size();
    std::memcpy(out.data() + offset, ca.data(), ca.size());
    offset += ca.size();
    std::memcpy(out.data() + offset, token.data(), token.size());
    return out;
}

class FakeAudio final : public Audio {
   public:
    [[nodiscard]] int32_t GetInfo(micropixel_audio_info_t& info) override {
        info = {};
        info.size = sizeof(info);
        info.sample_rate = 16000U;
        info.capabilities = MICROPIXEL_AUDIO_CAPABILITY_PCM_STREAM;
        return MICROPIXEL_STATUS_OK;
    }
    [[nodiscard]] int32_t PlayTone(const micropixel_audio_tone_t&) override { return MICROPIXEL_STATUS_OK; }
    [[nodiscard]] int32_t StartPcm(const PcmSource& source, uint32_t token, uint16_t volume_per_mille,
                                   PcmStreamHandle& handle_out) override {
        ++start_calls;
        this->source = source;
        this->token = token;
        this->volume = volume_per_mille;
        handle_out = ++next_handle;
        active = true;
        if (cancel_during_start != nullptr) cancel_during_start->store(true, std::memory_order_release);
        if (drain_during_start) {
            std::array<int16_t, 16000U> sink_buf{};
            const PcmReadResult drained = source.read(source.context, sink_buf.data(), sink_buf.size());
            if (drained.finished) active = false;
        }
        return MICROPIXEL_STATUS_OK;
    }
    [[nodiscard]] int32_t PausePcm(PcmStreamHandle) override { return MICROPIXEL_STATUS_OK; }
    [[nodiscard]] int32_t ResumePcm(PcmStreamHandle) override { return MICROPIXEL_STATUS_OK; }
    [[nodiscard]] int32_t SetPcmVolume(PcmStreamHandle handle, uint16_t volume_per_mille) override {
        if (!active || handle != next_handle) return MICROPIXEL_STATUS_NOT_FOUND;
        volume = volume_per_mille;
        ++volume_calls;
        return MICROPIXEL_STATUS_OK;
    }
    [[nodiscard]] int32_t StopPcm(PcmStreamHandle handle) override {
        ++stop_calls;
        if (active && handle == next_handle) active = false;
        return MICROPIXEL_STATUS_OK;
    }
    void BindPcmCompletionSink(PcmCompletionSink, void*) override {}
    void UnbindPcmCompletionSink(void*) override {}
    [[nodiscard]] int32_t StopAll() override { return MICROPIXEL_STATUS_OK; }
    [[nodiscard]] int32_t SuspendAll() override { return MICROPIXEL_STATUS_OK; }
    [[nodiscard]] int32_t ResumeAll() override { return MICROPIXEL_STATUS_OK; }

    PcmSource source{};
    uint32_t token{};
    uint16_t volume{};
    PcmStreamHandle next_handle{};
    bool active{};
    uint32_t start_calls{};
    uint32_t stop_calls{};
    uint32_t volume_calls{};
    std::atomic<bool>* cancel_during_start{};
    bool drain_during_start{};
};

void ResetNvsState() {
    fake_nvs::data.clear();
    fake_nvs::fail_write = false;
    fake_nvs::fail_erase = false;
    fake_nvs::fail_commit_partition.clear();
}

void TestVoiceProfileStore() {
    ResetNvsState();
    {
        VoiceProfileStore store;
        Require(!store.IsConfigured());

        const auto missing_ca = BuildProfileWire(1U, 0U, "wss://voice.example/ws", "", "secret-token-12345678");
        Require(store.Configure(missing_ca) == MICROPIXEL_STATUS_INVALID_ARGUMENT);

        const auto ws_disallowed = BuildProfileWire(1U, 0U, "ws://voice.example/ws", "", "secret-token-12345678");
        Require(store.Configure(ws_disallowed) == MICROPIXEL_STATUS_INVALID_ARGUMENT);

        const auto ws_allowed =
            BuildProfileWire(0U, kVoiceProfileAllowInsecure, "ws://127.0.0.1:8080/ws", "", "tok-abcdefgh");
        Require(store.Configure(ws_allowed) == MICROPIXEL_STATUS_OK);
        VoiceProfileStatus status = store.ProfileStatus();
        Require(status.configured);
        Require(status.allow_insecure);
        Require(status.revision == 1U);
        Require(std::string(status.token_suffix.data()) == "abcdefgh");

        const auto valid_wss =
            BuildProfileWire(7U, 0U, "wss://voice.example/ws", "-----BEGIN CERTIFICATE-----\n", "my-secret-99887766");
        Require(store.Configure(valid_wss) == MICROPIXEL_STATUS_OK);
        status = store.ProfileStatus();
        Require(status.configured && !status.allow_insecure && status.revision == 7U);
        Require(std::string(status.token_suffix.data()) == "99887766");
        Require(std::strlen(status.certificate_fingerprint.data()) == 64U);
    }

    // Reload from NVS in a fresh instance.
    {
        VoiceProfileStore reloaded;
        Require(reloaded.LoadProfile());
        Require(reloaded.IsConfigured());
        Require(reloaded.ProfileRevision() == 7U);
        Require(reloaded.ClearProfile() == MICROPIXEL_STATUS_OK);
        Require(!reloaded.IsConfigured());
    }

    // Preferences validation and NVS failure rollback.
    {
        VoiceProfileStore store;
        store.LoadPreferences();
        Require(store.GetPreferences().response_gain_per_mille == 300U);
        Require(store.LocalCommandsEnabled());

        micropixel_voice_set_preferences_request_t invalid{};
        invalid.size = sizeof(invalid);
        invalid.mask = 0U;
        micropixel_voice_preferences_t updated{};
        bool changed = false;
        Require(store.UpdatePreferences(invalid, updated, changed) == MICROPIXEL_STATUS_INVALID_ARGUMENT);

        invalid.mask = MICROPIXEL_VOICE_PREFERENCE_RESPONSE_GAIN;
        invalid.response_gain_per_mille = 1001U;
        Require(store.UpdatePreferences(invalid, updated, changed) == MICROPIXEL_STATUS_INVALID_ARGUMENT);

        micropixel_voice_set_preferences_request_t noop{};
        noop.size = sizeof(noop);
        noop.mask = MICROPIXEL_VOICE_PREFERENCE_RESPONSE_GAIN;
        noop.response_gain_per_mille = 300U;
        Require(store.UpdatePreferences(noop, updated, changed) == MICROPIXEL_STATUS_OK);
        Require(!changed);

        micropixel_voice_set_preferences_request_t update{};
        update.size = sizeof(update);
        update.mask = MICROPIXEL_VOICE_PREFERENCE_RESPONSE_GAIN | MICROPIXEL_VOICE_PREFERENCE_LOCAL_COMMANDS;
        update.response_gain_per_mille = 650U;
        update.local_commands_enabled = 0U;

        fake_nvs::fail_write = true;
        Require(store.UpdatePreferences(update, updated, changed) == MICROPIXEL_STATUS_INTERNAL);
        Require(store.GetPreferences().response_gain_per_mille == 300U);
        Require(store.LocalCommandsEnabled());
        fake_nvs::fail_write = false;

        Require(store.UpdatePreferences(update, updated, changed) == MICROPIXEL_STATUS_OK);
        Require(changed);
        Require(updated.response_gain_per_mille == 650U);
        Require(!store.LocalCommandsEnabled());

        VoiceProfileStore reloaded;
        reloaded.LoadPreferences();
        Require(reloaded.GetPreferences().response_gain_per_mille == 650U);
        Require(!reloaded.LocalCommandsEnabled());
    }
}

void TestVoiceSessionState() {
    struct EventLog {
        std::vector<VoiceUpdate> updates;
    } log;
    auto sink = [](void* context, const VoiceUpdate& update) {
        static_cast<EventLog*>(context)->updates.push_back(update);
    };

    VoiceSessionState state;
    state.BindUpdateSink(sink, &log);

    // Idle cancel followed by offline start must still emit OFFLINE.
    (void)state.MarkCancelledAndEmitIdle();
    log.updates.clear();
    Require(state.TryReserveSession());
    state.CancelReservedOffline();
    Require(log.updates.size() == 1U && log.updates[0].payload.value == MICROPIXEL_VOICE_STATE_OFFLINE);

    Require(state.TryReserveConfigure());
    Require(!state.TryReserveSession());
    state.ReleaseConfigure();

    log.updates.clear();
    Require(state.TryReserveSession());
    Require(!state.TryReserveConfigure());
    const VoiceSessionIdentity id = state.ActivateReservedSession();
    Require(id.session_id == 1U && id.generation == 1U);
    Require(log.updates.size() == 1U && log.updates[0].payload.value == MICROPIXEL_VOICE_STATE_WOKEN);

    // Late SPEAKING after cancel must be suppressed, and IDLE emitted only once.
    const VoiceSessionIdentity cancelled_id = state.MarkCancelledAndEmitIdle();
    Require(cancelled_id.session_id == 1U && cancelled_id.generation == 1U);
    state.SetState(MICROPIXEL_VOICE_STATE_SPEAKING);
    state.FinishSession(MICROPIXEL_STATUS_CANCELLED);
    state.EndSessionReservation();
    Require(!state.IsSessionActive());

    size_t idle_count = 0U;
    size_t ended_count = 0U;
    for (const auto& update : log.updates) {
        if (update.event_id == MICROPIXEL_VOICE_EVENT_STATE_CHANGED) {
            Require(update.payload.value != MICROPIXEL_VOICE_STATE_SPEAKING);
            if (update.payload.value == MICROPIXEL_VOICE_STATE_IDLE) ++idle_count;
        }
        if (update.event_id == MICROPIXEL_VOICE_EVENT_SESSION_ENDED) ++ended_count;
    }
    Require(idle_count == 1U && ended_count == 1U);

    // Generation bump for local command and text pagination/stale/truncation.
    Require(state.TryReserveSession());
    const VoiceSessionIdentity id2 = state.ActivateReservedSession();
    const VoiceSessionIdentity abandoned = state.AdvanceGenerationForLocalCommand();
    Require(abandoned.generation == id2.generation);
    Require(state.SnapshotIdentity().generation == id2.generation + 1U);

    state.ReplaceTranscript("hello", 5U, true);
    micropixel_voice_state_response_t resp{};
    Require(state.GetState(resp) == MICROPIXEL_STATUS_OK);
    std::array<uint8_t, 8U> text_buf{};
    VoiceTextResult text_res{};
    Require(state.ReadText(MICROPIXEL_VOICE_TEXT_TRANSCRIPT, resp.transcript_revision + 1U, 0U, text_buf, text_res) ==
            MICROPIXEL_STATUS_STALE_STATE);
    Require(state.ReadText(MICROPIXEL_VOICE_TEXT_TRANSCRIPT, resp.transcript_revision, 6U, text_buf, text_res) ==
            MICROPIXEL_STATUS_INVALID_ARGUMENT);
    Require(state.ReadText(MICROPIXEL_VOICE_TEXT_TRANSCRIPT, resp.transcript_revision, 0U, text_buf, text_res) ==
            MICROPIXEL_STATUS_OK);
    Require(text_res.chunk_length == 5U && (text_res.flags & MICROPIXEL_VOICE_TEXT_FINAL) != 0U);
    state.EndSessionReservation();

    // 2-slot observer: Host slot 0 survives Guest slot 1 bind/unbind.
    EventLog guest_log;
    state.BindUpdateSink(sink, &guest_log);
    log.updates.clear();
    guest_log.updates.clear();
    state.SetFollowUpListening();
    Require(log.updates.size() == 1U && log.updates[0].payload.value == MICROPIXEL_VOICE_STATE_LISTENING);
    Require(guest_log.updates.size() == 1U && guest_log.updates[0].payload.value == MICROPIXEL_VOICE_STATE_LISTENING);
    Require(state.GetState(resp) == MICROPIXEL_STATUS_OK && resp.state == MICROPIXEL_VOICE_STATE_LISTENING &&
            resp.session_id == 0U);

    state.UnbindUpdateSink(&guest_log);
    log.updates.clear();
    guest_log.updates.clear();
    state.ClearFollowUpListeningIfInactive();
    Require(log.updates.size() == 1U && log.updates[0].payload.value == MICROPIXEL_VOICE_STATE_IDLE);
    Require(guest_log.updates.empty());

    // Reservation succeeds directly from follow-up listening and ClearFollowUpListeningIfInactive is a no-op while
    // active.
    state.SetFollowUpListening();
    Require(state.TryReserveSession());
    (void)state.ActivateReservedSession();
    state.ClearFollowUpListeningIfInactive();
    Require(state.IsSessionActive());
    state.EndSessionReservation();

    // Host-owned session isolation & atomic cancellation guard against stale re-arming.
    state.BindUpdateSink(sink, &guest_log);
    log.updates.clear();
    guest_log.updates.clear();
    Require(state.TryReserveSession());
    (void)state.ActivateReservedSession(true);
    state.AppendText(MICROPIXEL_VOICE_TEXT_TRANSCRIPT, "secret", 6U, true);
    Require(state.GetState(resp) == MICROPIXEL_STATUS_OK);
    Require(state.ReadText(MICROPIXEL_VOICE_TEXT_TRANSCRIPT, resp.transcript_revision, 0U, text_buf, text_res) ==
            MICROPIXEL_STATUS_STALE_STATE);
    Require(!log.updates.empty() && guest_log.updates.empty());
    (void)state.MarkCancelledAndEmitIdle();
    Require(!state.FinishToFollowUpOrEndReservation(true, true));
    Require(!state.IsSessionActive());
    Require(!state.IsHostOwnedSession());

    // ScopedHostVoiceCall nesting + error turn gating + idle follow-up cleanup.
    Require(!micropixel::host::voice::IsHostVoiceCallActive());
    {
        const micropixel::host::voice::ScopedHostVoiceCall outer;
        Require(micropixel::host::voice::IsHostVoiceCallActive());
        {
            const micropixel::host::voice::ScopedHostVoiceCall inner;
            Require(micropixel::host::voice::IsHostVoiceCallActive());
        }
        Require(micropixel::host::voice::IsHostVoiceCallActive());
    }
    Require(!micropixel::host::voice::IsHostVoiceCallActive());

    Require(state.TryReserveSession());
    (void)state.ActivateReservedSession(true);
    Require(state.IsHostOwnedSession() && !state.HasTurnError());
    state.SetState(MICROPIXEL_VOICE_STATE_ERROR, MICROPIXEL_STATUS_INTERNAL);
    Require(state.HasTurnError());
    state.EndSessionReservation();
    Require(!state.IsHostOwnedSession());

    Require(state.TryReserveSession());
    (void)state.ActivateReservedSession(true);
    Require(!state.HasTurnError());
    Require(state.FinishToFollowUpOrEndReservation(true, true));
    Require(state.IsHostOwnedSession());
    log.updates.clear();
    Require(state.TryReserveIdleCleanup());
    Require(!state.TryReserveSession());
    Require(!state.IsHostOwnedSession());
    Require(log.updates.size() == 1U && log.updates[0].payload.value == MICROPIXEL_VOICE_STATE_IDLE);
    state.ReleaseConfigure();
}

void TestVoiceAudioPipeline() {
    FakeAudio audio;
    VoiceAudioPipeline pipeline(audio);
    Require(pipeline.valid());
    pipeline.ResetForNewSession();
    Require(pipeline.OpenCodecs() == MICROPIXEL_STATUS_OK);

    // 1) Normal decode + sequence jump PLC + buffered playback + volume update + cancel.
    std::atomic<bool> cancel{false};
    bool start_err = false;
    std::array<uint8_t, 4U> opus_pkt{0x10U, 0x00U, 0xAAU, 0x55U};
    const uint32_t packets_to_start = VoiceAudioPipeline::kPlaybackStartFrames / VoiceAudioPipeline::kFrameSamples;
    for (uint32_t seq = 0U; seq < packets_to_start - 1U; ++seq) {
        pipeline.DecodeAndBufferDownlink(opus_pkt.data(), opus_pkt.size(), seq, 1U, 500U, cancel, start_err);
        Require(!start_err && !audio.active);
    }
    // Skip one sequence number to exercise PLC path.
    const int plc_before = micropixel_test_opus_state()->decode_plc_calls;
    pipeline.DecodeAndBufferDownlink(opus_pkt.data(), opus_pkt.size(), packets_to_start, 1U, 500U, cancel, start_err);
    Require(micropixel_test_opus_state()->decode_plc_calls == plc_before + 1);
    Require(!start_err && audio.active && audio.volume == 500U);

    pipeline.UpdatePlaybackVolume(800U);
    Require(audio.volume == 800U && audio.volume_calls == 1U);

    std::array<int16_t, 320U> pcm_out{};
    const PcmReadResult first = audio.source.read(audio.source.context, pcm_out.data(), 320U);
    Require(first.frames == 320U && !first.finished);
    pipeline.CancelPlayback();
    Require(!audio.active && pipeline.IsPlaybackFinished());

    // 2) Race: cancel becomes true inside audio_.StartPcm -> handle must be stopped immediately.
    pipeline.ResetForNewSession();
    cancel.store(false, std::memory_order_release);
    audio.cancel_during_start = &cancel;
    const uint32_t stops_before = audio.stop_calls;
    for (uint32_t seq = 0U; seq < packets_to_start; ++seq) {
        pipeline.DecodeAndBufferDownlink(opus_pkt.data(), opus_pkt.size(), seq, 2U, 400U, cancel, start_err);
    }
    Require(!audio.active && audio.stop_calls == stops_before + 1U);
    audio.cancel_during_start = nullptr;

    // 2b) Race: AudioTask drains to finished inside StartPcm before StartBufferedPlayback re-locks.
    // Next session must still be able to start playback cleanly.
    pipeline.ResetForNewSession();
    cancel.store(false, std::memory_order_release);
    pipeline.DecodeAndBufferDownlink(opus_pkt.data(), opus_pkt.size(), 0U, 3U, 400U, cancel, start_err);
    audio.drain_during_start = true;
    pipeline.MarkServerAudioFinished(3U, 400U, cancel, start_err);
    Require(!start_err && pipeline.IsPlaybackFinished() && !audio.active);
    audio.drain_during_start = false;

    pipeline.ResetForNewSession();
    for (uint32_t seq = 0U; seq < packets_to_start; ++seq) {
        pipeline.DecodeAndBufferDownlink(opus_pkt.data(), opus_pkt.size(), seq, 4U, 400U, cancel, start_err);
    }
    Require(!start_err && audio.active && audio.token == 4U);
    pipeline.CancelPlayback();
    Require(!audio.active);

    // 3) Upload sender task roundtrip.
    struct SentLog {
        std::atomic<uint32_t> count{};
    } sent;
    auto send_cb = [](void* ctx, const uint8_t*, size_t len, uint32_t, uint64_t) -> bool {
        Require(len == 4U);
        static_cast<SentLog*>(ctx)->count.fetch_add(1U, std::memory_order_relaxed);
        return true;
    };
    pipeline.ResetForNewSession();
    Require(pipeline.StartSender(send_cb, &sent));
    std::array<int16_t, VoiceAudioPipeline::kFrameSamples> mic_frame{};
    mic_frame.fill(123);
    Require(pipeline.QueueFrame(mic_frame.data(), 0U, 1000U));
    Require(pipeline.QueueFrame(mic_frame.data(), 1U, 21000U));
    Require(pipeline.FlushSender());
    Require(sent.count.load() == 2U && pipeline.FramesSent() == 2U);
    pipeline.StopSender();
    pipeline.CloseCodecs();
}

}  // namespace

int main() {
    TestVoiceProfileStore();
    TestVoiceSessionState();
    TestVoiceAudioPipeline();
    return 0;
}
