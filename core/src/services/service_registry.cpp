#include <narval/services/service_registry.h>

namespace narval {

Result<void> ServiceRegistry::register_service(std::shared_ptr<FirmwareService> service) {
    if(!service) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "service is null"));
    }
    const std::string name{service->service_name()};
    if(name.empty()) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "service name is empty"));
    }
    if(services_.contains(name)) {
        return Result<void>::failure(Error::make(ErrorCode::AlreadyExists, "service already registered: " + name));
    }
    services_.emplace(std::move(name), std::move(service));
    return Result<void>::success();
}

std::shared_ptr<FirmwareService> ServiceRegistry::find(std::string_view name) const {
    const auto it = services_.find(std::string{name});
    return it == services_.end() ? nullptr : it->second;
}

std::size_t ServiceRegistry::size() const {
    return services_.size();
}

} // namespace narval
