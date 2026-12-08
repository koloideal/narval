#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include <narval/domain/input_types.h>

namespace narval {

// Models the firmware input service press timer for injected button events.
// On real hardware a periodic 150ms timer per key produces InputTypeLong at
// the second tick and InputTypeRepeat afterwards, while a release before the
// second tick produces InputTypeShort ahead of InputTypeRelease. Applications
// listen for these types exclusively, so injection that only ever emits
// Press/Release pairs is observably wrong.
struct SynthesizedInput {
    InputKey key;
    InputType type;
};

class InputPressModel {
public:
    static constexpr std::uint32_t kPressTimerMs = 150;
    static constexpr int kLongPressCounts = 2;

    void press(InputKey key, std::uint32_t now_ms);

    // Clears the held state; returns true when the press never reached the
    // long threshold, meaning InputTypeShort must precede the Release event.
    bool release(InputKey key);

    // Long/Repeat events that became due while virtual time advanced to now_ms.
    std::vector<SynthesizedInput> advance(std::uint32_t now_ms);

private:
    struct KeyState {
        bool held = false;
        int counter = 0;
        std::uint32_t next_fire_ms = 0;
    };

    static std::size_t index_of(InputKey key);

    std::array<KeyState, 6> keys_{};
};

} // namespace narval
