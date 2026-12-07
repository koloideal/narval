#pragma once

#include <string_view>

namespace narval {

class FirmwareService {
public:
    virtual ~FirmwareService() = default;
    virtual std::string_view service_name() const = 0;
};

} // namespace narval
