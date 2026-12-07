#include <narval/runtime/runtime_session.h>

#include <algorithm>

namespace narval {
namespace {

std::size_t align_up_size(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

Error runtime_error(ErrorCode code, std::string message) {
    return Error::make(code, "runtime: " + std::move(message));
}

} // namespace

Result<std::unique_ptr<RuntimeSession>> RuntimeSession::create(
    std::span<const std::byte> fap_bytes,
    CpuEngine& cpu,
    GuestMemory& memory,
    const ApiCatalog& catalog,
    const ApiDispatcher& dispatcher,
    FapLoadOptions load_options,
    RuntimeMemoryOptions memory_options,
    GuestPtr entry_args) {
    load_options.section_start_alignment = std::max<std::size_t>(load_options.section_start_alignment, 4096);
    auto image_result = FapImageLoader::load(fap_bytes, memory, catalog, load_options);
    if(!image_result) {
        return Result<std::unique_ptr<RuntimeSession>>::failure(image_result.error());
    }
    auto image = std::move(image_result.value());

    if(image.package.manifest.is_plugin()) {
        FapImageLoader::unload(image, memory);
        return Result<std::unique_ptr<RuntimeSession>>::failure(runtime_error(
            ErrorCode::Unsupported,
            "plugin FAPs do not have a standalone entry point yet"));
    }

    auto heap_result = GuestHeap::create(memory, memory_options.heap_base, memory_options.heap_size);
    if(!heap_result) {
        FapImageLoader::unload(image, memory);
        return Result<std::unique_ptr<RuntimeSession>>::failure(heap_result.error());
    }
    auto heap = std::move(heap_result.value());

    const std::size_t requested_stack = std::max<std::size_t>(
        image.package.manifest.stack_size,
        memory_options.minimum_stack_size);
    const std::size_t stack_size = align_up_size(requested_stack, 4096);
    auto stack_mapped = memory.map(
        memory_options.stack_base,
        stack_size,
        MemoryPermission::Read | MemoryPermission::Write,
        "guest-main-stack");
    if(!stack_mapped) {
        (void)memory.unmap(memory_options.heap_base, memory_options.heap_size);
        FapImageLoader::unload(image, memory);
        return Result<std::unique_ptr<RuntimeSession>>::failure(stack_mapped.error());
    }

    auto thunk_region = cpu.set_api_thunk_region(
        image.api_import_plan.thunk_base,
        image.api_import_plan.thunk_span_size);
    if(!thunk_region) {
        (void)memory.unmap(memory_options.stack_base, stack_size);
        (void)memory.unmap(memory_options.heap_base, memory_options.heap_size);
        FapImageLoader::unload(image, memory);
        return Result<std::unique_ptr<RuntimeSession>>::failure(thunk_region.error());
    }

    return Result<std::unique_ptr<RuntimeSession>>::success(std::unique_ptr<RuntimeSession>(new RuntimeSession(
        std::move(image),
        std::move(heap),
        memory_options.stack_base,
        stack_size,
        cpu,
        memory,
        dispatcher,
        memory_options,
        entry_args)));
}

RuntimeSession::RuntimeSession(
    LoadedFapImage image,
    GuestHeap heap,
    GuestPtr stack_base,
    std::size_t stack_size,
    CpuEngine& cpu,
    GuestMemory& memory,
    const ApiDispatcher& dispatcher,
    RuntimeMemoryOptions memory_options,
    GuestPtr entry_args)
    : image_(std::move(image)),
      heap_(std::move(heap)),
      stack_base_(stack_base),
      stack_size_(stack_size),
      cpu_(&cpu),
      memory_(&memory),
      dispatcher_(&dispatcher),
      memory_options_(memory_options),
      entry_args_(entry_args) {}

RuntimeSession::~RuntimeSession() {
    if(memory_ == nullptr) return;
    (void)memory_->unmap(stack_base_, stack_size_);
    (void)memory_->unmap(heap_.base(), heap_.size());
    FapImageLoader::unload(image_, *memory_);
}

Result<RuntimeSliceResult> RuntimeSession::run_slice(std::uint64_t max_instructions) {
    if(failed_) {
        return Result<RuntimeSliceResult>::failure(runtime_error(ErrorCode::InvalidArgument, failure_diagnostic_));
    }
    if(max_instructions == 0) {
        return Result<RuntimeSliceResult>::failure(runtime_error(ErrorCode::InvalidArgument, "run slice requires non-zero instruction budget"));
    }

    RuntimeSliceResult result;
    if(finished_) {
        result.status = RuntimeSliceStatus::Finished;
        result.return_value = context_.r[0];
        return Result<RuntimeSliceResult>::success(result);
    }
    if(blocked_) {
        result.status = RuntimeSliceStatus::Blocked;
        result.wait = blocked_wait_;
        return Result<RuntimeSliceResult>::success(result);
    }

    if(!started_) {
        context_ = make_initial_context();
        started_ = true;
    }

    std::uint64_t remaining = max_instructions;
    std::uint64_t executed_total = 0;
    for(std::size_t dispatch_count = 0; dispatch_count < 1024 && remaining != 0; ++dispatch_count) {
        auto restored = cpu_->restore(context_);
        if(!restored) return Result<RuntimeSliceResult>::failure(restored.error());

        RunBudget budget;
        budget.max_instructions = remaining;
        budget.stop_pc = memory_options_.magic_return_pc;
        budget.has_stop_pc = true;
        auto run = cpu_->run_slice(budget);
        if(!run) return Result<RuntimeSliceResult>::failure(run.error());

        auto captured = cpu_->capture();
        if(!captured) return Result<RuntimeSliceResult>::failure(captured.error());
        context_ = captured.value();
        executed_total += run.value().instructions_executed;
        if(run.value().instructions_executed <= remaining) {
            remaining -= run.value().instructions_executed;
        } else {
            remaining = 0;
        }

        if(run.value().reason == RunStopReason::Finished) {
            finished_ = true;
            result.status = RuntimeSliceStatus::Finished;
            result.instructions_executed = executed_total;
            result.return_value = context_.r[0];
            return Result<RuntimeSliceResult>::success(result);
        }
        if(run.value().reason == RunStopReason::BudgetExhausted) {
            result.status = RuntimeSliceStatus::Suspended;
            result.instructions_executed = executed_total;
            return Result<RuntimeSliceResult>::success(result);
        }
        if(run.value().reason != RunStopReason::ApiThunkHit) {
            mark_failed(
                std::string("guest execution stopped: ") + to_string(run.value().reason) +
                " at pc 0x" + std::to_string(run.value().pc) +
                (run.value().diagnostic ? " (" + *run.value().diagnostic + ")" : ""));
            return Result<RuntimeSliceResult>::failure(runtime_error(ErrorCode::IoFailure, failure_diagnostic_));
        }

        auto dispatched = dispatcher_->dispatch(
            image_.api_import_plan,
            GuestPtr{run.value().pc},
            context_,
            *memory_);
        if(!dispatched) {
            mark_failed(dispatched.error().message);
            return Result<RuntimeSliceResult>::failure(dispatched.error());
        }

        if(dispatched.value().block_requested) {
            blocked_ = true;
            blocked_wait_ = *dispatched.value().wait;
            blocked_result_ = dispatched.value().result_when_woken;
            result.status = RuntimeSliceStatus::Blocked;
            result.instructions_executed = executed_total;
            result.wait = blocked_wait_;
            return Result<RuntimeSliceResult>::success(result);
        }

        if(remaining == 0) {
            result.status = RuntimeSliceStatus::Suspended;
            result.instructions_executed = executed_total;
            return Result<RuntimeSliceResult>::success(result);
        }
    }

    mark_failed("API dispatch limit exceeded in one runtime slice");
    return Result<RuntimeSliceResult>::failure(runtime_error(ErrorCode::IoFailure, failure_diagnostic_));
}

Result<void> RuntimeSession::wake_blocked() {
    if(!blocked_) {
        return Result<void>::failure(runtime_error(ErrorCode::InvalidArgument, "runtime context is not blocked"));
    }
    context_.r[0] = blocked_result_;
    context_.pc = context_.lr;
    blocked_ = false;
    return Result<void>::success();
}

const LoadedFapImage& RuntimeSession::image() const {
    return image_;
}

GuestHeap& RuntimeSession::heap() {
    return heap_;
}

bool RuntimeSession::finished() const {
    return finished_;
}

bool RuntimeSession::blocked() const {
    return blocked_;
}

CpuContext RuntimeSession::make_initial_context() const {
    CpuContext context;
    context.pc = image_.entry_point.value;
    context.lr = memory_options_.magic_return_pc | 1u;
    context.sp = (stack_base_.value + static_cast<std::uint32_t>(stack_size_)) & ~7u;
    context.r[0] = entry_args_.value;
    return context;
}

void RuntimeSession::mark_failed(std::string diagnostic) {
    failed_ = true;
    failure_diagnostic_ = std::move(diagnostic);
}

} // namespace narval
