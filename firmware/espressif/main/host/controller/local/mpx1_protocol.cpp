#include "host/controller/local/mpx1_protocol.hpp"

#include <algorithm>
#include <cstring>
#include <type_traits>

#include "device/text.hpp"
#include "mbedtls/base64.h"

namespace micropixel::firmware::local_control {

void ResetHostCommand(control::HostCommand& command) {
    static_assert(std::is_trivially_copyable_v<control::HostCommand>);
    std::memset(static_cast<void*>(&command), 0, sizeof(command));
    command.source = control::ControlSource::kRemote;
    command.type = control::HostCommandType::kCaptureScreen;
    command.launch_arguments.size = sizeof(command.launch_arguments);
}

void ResetLaunchArguments(micropixel_system_launch_arguments_response_t& launch_arguments) {
    std::memset(&launch_arguments, 0, sizeof(launch_arguments));
    launch_arguments.size = sizeof(launch_arguments);
}

std::string_view TrimLeft(std::string_view value) {
    while (!value.empty() && value.front() == ' ') value.remove_prefix(1U);
    return value;
}

std::string_view TakeToken(std::string_view& value) {
    value = TrimLeft(value);
    const size_t end = value.find(' ');
    if (end == std::string_view::npos) {
        const std::string_view token = value;
        value = {};
        return token;
    }
    const std::string_view token = value.substr(0U, end);
    value.remove_prefix(end + 1U);
    return token;
}

bool ParseFrameHeader(std::string_view line, uint32_t& request_id_out, std::string_view& operation_out,
                      std::string_view& arguments_out) {
    if (!line.starts_with(kMpx1Prefix)) return false;
    std::string_view remaining = line.substr(kMpx1Prefix.size());
    uint32_t request_id = 0U;
    const std::string_view request_id_text = TakeToken(remaining);
    const std::string_view operation = TakeToken(remaining);
    if (!ParseUnsigned(request_id_text, request_id) || request_id == 0U || operation.empty()) return false;
    request_id_out = request_id;
    operation_out = operation;
    arguments_out = remaining;
    return true;
}

bool ValidAppId(std::string_view app_id) {
    if (app_id.empty() || app_id.size() >= control::kAppIdCapacity) return false;
    return std::all_of(app_id.begin(), app_id.end(), [](char byte) {
        return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
               byte == '_' || byte == '-' || byte == '.';
    });
}

bool ParseSha256(std::string_view text, std::array<uint8_t, 32U>& digest) {
    if (text.size() != digest.size() * 2U) return false;
    auto nibble = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };
    for (size_t index = 0U; index < digest.size(); ++index) {
        const int high = nibble(text[index * 2U]);
        const int low = nibble(text[index * 2U + 1U]);
        if (high < 0 || low < 0) return false;
        digest[index] = static_cast<uint8_t>((high << 4U) | low);
    }
    return true;
}

bool DecodeLaunchArguments(std::string_view encoded, micropixel_system_launch_arguments_response_t& launch_arguments) {
    ResetLaunchArguments(launch_arguments);
    if (encoded.empty()) return true;
    size_t decoded_size = 0U;
    if (mbedtls_base64_decode(reinterpret_cast<uint8_t*>(launch_arguments.bytes), sizeof(launch_arguments.bytes),
                              &decoded_size, reinterpret_cast<const uint8_t*>(encoded.data()), encoded.size()) != 0 ||
        decoded_size == 0U || decoded_size > UINT16_MAX || launch_arguments.bytes[decoded_size - 1U] != '\0') {
        return false;
    }
    launch_arguments.bytes_length = static_cast<uint16_t>(decoded_size);
    size_t offset = 0U;
    while (offset < decoded_size) {
        if (launch_arguments.count >= MICROPIXEL_LAUNCH_ARGUMENT_MAX_COUNT) return false;
        launch_arguments.offsets[launch_arguments.count++] = static_cast<uint16_t>(offset);
        while (offset < decoded_size && launch_arguments.bytes[offset] != '\0') ++offset;
        if (offset == decoded_size) return false;
        const uint32_t argument_offset = launch_arguments.offsets[launch_arguments.count - 1U];
        const uint32_t argument_length = static_cast<uint32_t>(offset - argument_offset);
        if (argument_length != 0U &&
            !device::IsValidUtf8(reinterpret_cast<const uint8_t*>(launch_arguments.bytes + argument_offset),
                                 argument_length)) {
            return false;
        }
        ++offset;
    }
    return true;
}

bool ParseTouchPhase(const char* text, device::TouchPhase& phase) {
    if (text == nullptr) return false;
    if (std::strcmp(text, "down") == 0)
        phase = device::TouchPhase::kDown;
    else if (std::strcmp(text, "move") == 0)
        phase = device::TouchPhase::kMove;
    else if (std::strcmp(text, "up") == 0)
        phase = device::TouchPhase::kUp;
    else if (std::strcmp(text, "cancel") == 0)
        phase = device::TouchPhase::kCancel;
    else
        return false;
    return true;
}

bool ParseKeyPhase(const char* text, device::KeyPhase& phase) {
    if (text == nullptr) return false;
    if (std::strcmp(text, "down") == 0)
        phase = device::KeyPhase::kDown;
    else if (std::strcmp(text, "up") == 0)
        phase = device::KeyPhase::kUp;
    else if (std::strcmp(text, "repeat") == 0)
        phase = device::KeyPhase::kRepeat;
    else if (std::strcmp(text, "cancel") == 0)
        phase = device::KeyPhase::kCancel;
    else
        return false;
    return true;
}

bool ParseKeyCode(const char* text, device::KeyCode& code) {
    if (text == nullptr) return false;
    struct Mapping final {
        const char* text;
        device::KeyCode code;
    };
    constexpr std::array mappings{
        Mapping{"up", device::KeyCode::kUp},           Mapping{"down", device::KeyCode::kDown},
        Mapping{"left", device::KeyCode::kLeft},       Mapping{"right", device::KeyCode::kRight},
        Mapping{"confirm", device::KeyCode::kConfirm}, Mapping{"back", device::KeyCode::kBack},
        Mapping{"menu", device::KeyCode::kMenu},       Mapping{"south", device::KeyCode::kSouth},
        Mapping{"east", device::KeyCode::kEast},       Mapping{"west", device::KeyCode::kWest},
        Mapping{"north", device::KeyCode::kNorth},
    };
    for (const auto& mapping : mappings) {
        if (std::strcmp(text, mapping.text) == 0) {
            code = mapping.code;
            return true;
        }
    }
    return false;
}

}  // namespace micropixel::firmware::local_control
