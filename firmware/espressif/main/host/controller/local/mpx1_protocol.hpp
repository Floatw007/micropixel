#ifndef MICROPIXEL_HOST_CONTROLLER_LOCAL_MPX1_PROTOCOL_HPP
#define MICROPIXEL_HOST_CONTROLLER_LOCAL_MPX1_PROTOCOL_HPP

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "abi/micropixel_abi.h"
#include "device/contracts/input.hpp"
#include "host/controller/control_types.hpp"

namespace micropixel::firmware::local_control {

inline constexpr std::string_view kMpx1Prefix = "MPX1 ";
inline constexpr size_t kResponseCapacity = 2048U;
inline constexpr size_t kMaximumPackageBytes = 8U * 1024U * 1024U;
inline constexpr size_t kMaximumChunkBytes = 3072U;
inline constexpr size_t kMaximumTerminalProfileBytes = 6144U;
inline constexpr size_t kMaximumVoiceProfileBytes = 5400U;
inline constexpr uint32_t kAppsPerPage = 4U;

struct Mpx1ResponseSink final {
    bool (*queue_response)(void* context, uint32_t request_id, const char* status, const char* detail){};
    void* context{};

    bool Send(uint32_t request_id, const char* status, const char* detail) const {
        return queue_response != nullptr && queue_response(context, request_id, status, detail);
    }
};

struct LocalResponseBuffer final {
    std::array<char, kResponseCapacity> text{};
};

struct LocalCommandWorkspace final {
    LocalResponseBuffer response{};
    LocalResponseBuffer poll_response{};
    std::array<char, kResponseCapacity> detail{};
    std::array<unsigned char, 1400U> encoded{};
    control::HostCommand host_command{};
    micropixel_system_launch_arguments_response_t launch_arguments{};
};

void ResetHostCommand(control::HostCommand& command);
void ResetLaunchArguments(micropixel_system_launch_arguments_response_t& launch_arguments);

[[nodiscard]] std::string_view TrimLeft(std::string_view value);
[[nodiscard]] std::string_view TakeToken(std::string_view& value);

template <typename Integer>
[[nodiscard]] bool ParseUnsigned(std::string_view token, Integer& value) {
    if (token.empty()) return false;
    const char* begin = token.data();
    const char* end = token.data() + token.size();
    auto [parsed_end, error] = std::from_chars(begin, end, value);
    return error == std::errc{} && parsed_end == end;
}

[[nodiscard]] bool ParseFrameHeader(std::string_view line, uint32_t& request_id_out,
                                    std::string_view& operation_out, std::string_view& arguments_out);
[[nodiscard]] bool ValidAppId(std::string_view app_id);
[[nodiscard]] bool ParseSha256(std::string_view text, std::array<uint8_t, 32U>& digest);
[[nodiscard]] bool DecodeLaunchArguments(std::string_view encoded,
                                         micropixel_system_launch_arguments_response_t& launch_arguments);
[[nodiscard]] bool ParseTouchPhase(const char* text, device::TouchPhase& phase);
[[nodiscard]] bool ParseKeyPhase(const char* text, device::KeyPhase& phase);
[[nodiscard]] bool ParseKeyCode(const char* text, device::KeyCode& code);

}  // namespace micropixel::firmware::local_control

#endif
