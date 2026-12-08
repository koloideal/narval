#include <narval/application/input_press_model.h>

namespace narval {

std::size_t InputPressModel::index_of(InputKey key) {
    const auto raw = static_cast<std::size_t>(key);
    return raw < 6 ? raw : 0;
}

void InputPressModel::press(InputKey key, std::uint32_t now_ms) {
    auto& state = keys_[index_of(key)];
    state.held = true;
    state.counter = 0;
    state.next_fire_ms = now_ms + kPressTimerMs;
}

bool InputPressModel::release(InputKey key) {
    auto& state = keys_[index_of(key)];
    if(!state.held) return false;
    const bool was_short = state.counter < kLongPressCounts;
    state.held = false;
    state.counter = 0;
    return was_short;
}

std::vector<SynthesizedInput> InputPressModel::advance(std::uint32_t now_ms) {
    std::vector<SynthesizedInput> due;
    for(std::size_t raw = 0; raw < keys_.size(); ++raw) {
        auto& state = keys_[raw];
        if(!state.held) continue;
        const auto key = static_cast<InputKey>(raw);
        while(state.next_fire_ms <= now_ms) {
            ++state.counter;
            if(state.counter == kLongPressCounts) {
                due.push_back({key, InputType::Long});
            } else if(state.counter > kLongPressCounts) {
                due.push_back({key, InputType::Repeat});
            }
            state.next_fire_ms += kPressTimerMs;
        }
    }
    return due;
}

} // namespace narval
