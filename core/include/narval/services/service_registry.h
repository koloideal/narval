#pragma once

#include <memory>
#include <narval/domain/error.h>
#include <narval/services/firmware_service.h>
#include <string>
#include <unordered_map>

namespace narval {

class ServiceRegistry {
public:
    Result<void> register_service(std::shared_ptr<FirmwareService> service);
    std::shared_ptr<FirmwareService> find(std::string_view name) const;
    std::size_t size() const;

private:
    std::unordered_map<std::string, std::shared_ptr<FirmwareService>> services_;
};

} // namespace narval
