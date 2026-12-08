#pragma once

#include <cstdint>

namespace narval {

// Values match the Flipper firmware input enum ordering.
enum class InputKey : std::uint32_t {
    Up = 0,
    Down = 1,
    Right = 2,
    Left = 3,
    Ok = 4,
    Back = 5,
};

enum class InputType : std::uint32_t {
    Press = 0,
    Release = 1,
    Short = 2,
    Long = 3,
    Repeat = 4,
};

} // namespace narval
