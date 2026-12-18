#include <algorithm>
#include <narval/application/runtime_host.h>
#include <narval/application/runtime_catalog.h>
#include <narval/loader/fap_assets.h>
#include <narval/application/input_press_model.h>

#include <narval/memory/guest_heap.h>
#include <narval/services/furi_service.h>
#include <narval/services/gui_service.h>
#include <narval/services/input_hardware_service.h>
#include <narval/services/libc_service.h>
#include <narval/services/infrared_service.h>
#include <narval/services/lfrfid_service.h>
#include <narval/services/bt_service.h>
#include <narval/services/subghz_service.h>
#include <narval/services/nfc_service.h>
#include <narval/services/notification_service.h>
#include <narval/services/storage_service.h>
#include <narval/services/peripheral_service.h>
#include <narval/services/plugin_service.h>
#include <narval/storage/virtual_filesystem.h>
#include <narval/runtime/guest_invoker.h>
#include <utility>

#ifdef NARVAL_WITH_UNICORN
#include <narval/cpu/unicorn_cpu_engine.h>
#endif

namespace narval {


namespace {

Error host_error(ErrorCode code, std::string message) {
    return Error::make(code, "runtime host: " + std::move(message));
}

} // namespace

struct RuntimeHost::Impl {
    RuntimeHostOptions options;

#ifdef NARVAL_WITH_UNICORN
    std::unique_ptr<UnicornCpuEngine> engine;
#endif
    ApiCatalog catalog{ApiProfile{"narval-bootstrap", 0, 0}};


    ApiDispatcher dispatcher;
    HandleTable handles;
    GuestWorkQueue work_queue;

    std::unique_ptr<RuntimeSession> session;
    std::unique_ptr<LibcService> libc;
    std::unique_ptr<FuriService> furi;
    std::unique_ptr<GuiService> gui;
    std::unique_ptr<NotificationService> notification;
    std::unique_ptr<InfraredService> infrared;
    std::unique_ptr<LfrRfidService> lfrfid;
    std::unique_ptr<NfcService> nfc;
    std::unique_ptr<BtService> bt;
    std::unique_ptr<SubGhzService> subghz;
    std::unique_ptr<PeripheralService> peripherals;
    std::unique_ptr<PluginService> plugins;
    std::unique_ptr<VirtualFilesystem> vfs;
    std::unique_ptr<StorageService> storage;
    std::unique_ptr<GuestInvoker> sync_invoker;
    std::filesystem::path temp_storage_root;
    InputHardwareService input_hardware;
    InputPressModel input_press_model;

    std::uint32_t time_ms = 0;
    std::optional<std::uint32_t> final_return_value;
    bool trace = false;
};
struct HostSyncInvoker : GuestInvoker {
    RuntimeSession* session = nullptr;

    Result<std::uint32_t> invoke_sync(
        std::uint32_t function,
        std::array<std::uint32_t, 4> args,
        std::uint8_t arg_count) override {
        if(session == nullptr) {
            return Result<std::uint32_t>::failure(Error::make(
                ErrorCode::InvalidArgument, "sync invoke without a session"));
        }
        if(depth >= 4) {
            return Result<std::uint32_t>::failure(Error::make(
                ErrorCode::Unsupported, "sync guest invocation recursion limit"));
        }
        if(stacks[depth] == 0) {
            auto allocation = session->heap().allocate(2048, 8);
            if(!allocation) return Result<std::uint32_t>::failure(allocation.error());
            stacks[depth] = allocation.value().value;
        }
        CpuContext context;
        context.pc = function;
        context.lr = session->magic_return_pc() | 1u;
        context.sp = (stacks[depth] + 2048u) & ~7u;
        for(std::uint8_t i = 0; i < arg_count && i < 4; ++i) context.r[i] = args[i];

        ++depth;
        // Nested contexts are resumable for pure budget exhaustion: the slice
        // loop continues the captured cpu state exactly like the scheduler
        // time-slices the main context. A hard total cap still protects
        // against guest infinite loops. A blocking wait inside the nested
        // invocation cannot suspend the outer caller — the host stack frame
        // of invoke_sync itself is in the way — so the captured guest context
        // is converted into a resumable work item and the invocation reports
        // success early. The detached continuation completes the callback when
        // the wait satisfies; void scene enter/exit handlers (the dominant
        // blocking case — modal file browser flows) are unaffected by the
        // early return because nothing consumes their completion.
        constexpr std::uint64_t slice_budget = 200000;
        constexpr std::uint64_t total_budget_cap = 2000000;
        std::uint64_t total_executed = 0;
        RuntimeSliceStatus status = RuntimeSliceStatus::Suspended;
        std::optional<WaitDescriptor> blocked_wait;
        std::uint32_t blocked_result = 0;
        while(status == RuntimeSliceStatus::Suspended && total_executed < total_budget_cap) {
            auto result = session->run_context_slice(context, slice_budget);
            if(!result) {
                --depth;
                return Result<std::uint32_t>::failure(result.error());
            }
            total_executed += result.value().instructions_executed;
            status = result.value().status;
            if(status == RuntimeSliceStatus::Blocked && result.value().wait) {
                blocked_wait = *result.value().wait;
                blocked_result = result.value().result_when_woken.value_or(0);
            }
        }
        if(status == RuntimeSliceStatus::Blocked && blocked_wait) {
            // The private stack frame this context is suspended inside must
            // outlive the slot: hand the slot a fresh buffer so later nested
            // invocations cannot clobber the frames the continuation needs.
            // depth was already incremented above, so the consumed slot is
            // depth - 1 — writing the replacement into stacks[depth] would
            // leave the suspended frames exposed as the active slot at this
            // depth and the next same-depth invocation would reuse them
            // (observed as pc=0/lr=0 crashes after modal file-browser picks).
            auto replacement = session->heap().allocate(2048, 8);
            if(replacement) {
                stacks[depth - 1] = replacement.value().value;
            }
            GuestWorkItem item;
            item.suspended_context = context;
            item.blocked_wait = *blocked_wait;
            item.blocked_result = blocked_result;
            item.debug_name = "nested-blocking-callback";
            session->enqueue_guest_work(std::move(item));
            --depth;
            return Result<std::uint32_t>::success(0);
        }
        --depth;
        if(status != RuntimeSliceStatus::Finished) {
            return Result<std::uint32_t>::failure(Error::make(
                ErrorCode::Unsupported,
                "sync guest callback did not finish within its budget"));
        }
        return Result<std::uint32_t>::success(context.r[0]);
    }

    std::array<std::uint32_t, 4> stacks{};
    std::uint32_t depth = 0;
};


Result<std::unique_ptr<RuntimeHost>> RuntimeHost::create(RuntimeHostOptions options) {
#ifdef NARVAL_WITH_UNICORN
    auto host = std::unique_ptr<RuntimeHost>(new RuntimeHost());
    host->impl_ = std::make_unique<Impl>();
    host->impl_->options = options;

    auto engine_result = UnicornCpuEngine::create();
    if(!engine_result) {
        return Result<std::unique_ptr<RuntimeHost>>::failure(host_error(
            engine_result.error().code,
            engine_result.error().message));
    }
    host->impl_->engine = std::move(engine_result.value());

    // The runtime catalog carries the full harvested function symbol set, not
    // just variables: the import planner's implemented/missing decisions feed
    // plugin loading, whose preload must reject unresolvable images instead of
    // leniently sliding into the dispatcher fallback like the main image can.
    auto runtime_catalog = build_runtime_catalog();
    if(!runtime_catalog) {
        return Result<std::unique_ptr<RuntimeHost>>::failure(host_error(
            runtime_catalog.error().code,
            runtime_catalog.error().message));
    }
    host->impl_->catalog = std::move(runtime_catalog.value());
    host->impl_->dispatcher.set_fallback_handler([](ApiInvocation& invocation) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    });
    return Result<std::unique_ptr<RuntimeHost>>::success(std::move(host));
#else
    (void)options;
    return Result<std::unique_ptr<RuntimeHost>>::failure(host_error(
        ErrorCode::Unsupported,
        "runtime host requires NARVAL_WITH_UNICORN=ON"));
#endif
}

RuntimeHost::~RuntimeHost() = default;

Result<void> RuntimeHost::load_fap(std::span<const std::byte> fap_bytes, FapLoadOptions load_options) {
#ifdef NARVAL_WITH_UNICORN
    auto session_result = RuntimeSession::create(
        fap_bytes,
        *impl_->engine,
        impl_->engine->memory(),
        impl_->catalog,
        impl_->dispatcher,
        load_options);
    if(!session_result) {
        return Result<void>::failure(session_result.error());
    }
    impl_->session = std::move(session_result.value());

    // Peripheral MMIO windows go up before any guest code runs: applications
    // may touch hardware registers during static init.
    impl_->peripherals = std::make_unique<PeripheralService>(
        impl_->handles, impl_->session->heap(), impl_->work_queue);
    auto peripherals_attached = impl_->peripherals->attach(*impl_->engine);
    if(!peripherals_attached) return peripherals_attached;
    auto peripherals_registered = impl_->peripherals->register_handlers(impl_->dispatcher);
    if(!peripherals_registered) return peripherals_registered;

    impl_->libc = std::make_unique<LibcService>(impl_->session->heap(), &impl_->handles);
    auto libc_registered = impl_->libc->register_handlers(impl_->dispatcher);
    if(!libc_registered) return libc_registered;

    impl_->furi = std::make_unique<FuriService>(impl_->handles, impl_->session->heap(), impl_->work_queue);
    impl_->furi->set_peripherals(impl_->peripherals.get());
    auto furi_registered = impl_->furi->register_handlers(impl_->dispatcher);
    if(!furi_registered) return furi_registered;

    impl_->gui = std::make_unique<GuiService>(impl_->handles, impl_->work_queue, impl_->session->heap());
    auto gui_registered = impl_->gui->register_handlers(impl_->dispatcher);
    if(!gui_registered) return gui_registered;

    if(impl_->options.storage_root.empty()) {
        impl_->temp_storage_root = std::filesystem::temp_directory_path() / "narval-storage";
    }
    const auto root = impl_->options.storage_root.empty()
        ? impl_->temp_storage_root
        : impl_->options.storage_root;
    impl_->vfs = std::make_unique<VirtualFilesystem>(root);

    // Firmware derives the appid from the fap filename; callers pass it via
    // load options, the lowercased manifest name is the fallback.
    std::string appid = load_options.appid;
    if(appid.empty()) {
        appid = impl_->session->image().package.manifest.name;
        for(auto& ch : appid) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if(ch == ' ') ch = '_';
        }
    }
    impl_->vfs->set_appid(appid);

    if(!load_options.appid.empty() || !appid.empty()) {
        auto extracted = extract_fap_assets(
            impl_->session->image().package.elf,
            fap_bytes,
            impl_->vfs->host_root(),
            appid);
        if(!extracted) {
            // Asset extraction failure is non-fatal: apps without assets are
            // unaffected, apps with them show their own error handling.
        }
    }

    impl_->storage = std::make_unique<StorageService>(impl_->handles, *impl_->vfs);
    if(impl_->gui) impl_->gui->set_vfs(&impl_->storage->vfs());
    auto storage_registered = impl_->storage->register_handlers(impl_->dispatcher);
    if(!storage_registered) return storage_registered;

    impl_->notification = std::make_unique<NotificationService>();
    impl_->notification->set_time_ms(impl_->time_ms);
    impl_->infrared = std::make_unique<InfraredService>(impl_->work_queue, impl_->session->heap(), impl_->handles);
    auto infrared_registered = impl_->infrared->register_handlers(impl_->dispatcher);
    if(!infrared_registered) return infrared_registered;

    impl_->nfc = std::make_unique<NfcService>(impl_->handles, impl_->session->heap(), *impl_->vfs, impl_->work_queue);
    auto nfc_registered = impl_->nfc->register_handlers(impl_->dispatcher);
    if(!nfc_registered) return nfc_registered;

    impl_->lfrfid = std::make_unique<LfrRfidService>(impl_->handles, impl_->session->heap());
    impl_->lfrfid->set_vfs(impl_->vfs.get());
    auto lfrfid_registered = impl_->lfrfid->register_handlers(impl_->dispatcher);
    if(!lfrfid_registered) return lfrfid_registered;

    impl_->bt = std::make_unique<BtService>(impl_->handles);
    auto bt_registered = impl_->bt->register_handlers(impl_->dispatcher);
    if(!bt_registered) return bt_registered;

    impl_->subghz = std::make_unique<SubGhzService>(impl_->handles, &impl_->session->heap());
    auto subghz_registered = impl_->subghz->register_handlers(impl_->dispatcher);
    if(!subghz_registered) return subghz_registered;

    impl_->plugins = std::make_unique<PluginService>(
        impl_->handles, impl_->engine->memory(), impl_->catalog, impl_->dispatcher);
    impl_->plugins->set_vfs(impl_->vfs.get());
    impl_->plugins->set_variable_populator([host = this](const LoadedFapImage& image) {
        auto& impl = host->impl_;
        if(impl->gui) (void)impl->gui->populate_variables(image, impl->engine->memory());
        if(impl->notification) {
            (void)impl->notification->populate_variables(
                image, impl->engine->memory(), impl->session->heap());
        }
    });
    auto plugins_registered = impl_->plugins->register_handlers(impl_->dispatcher);
    if(!plugins_registered) return plugins_registered;
    auto notification_registered = impl_->notification->register_handlers(impl_->dispatcher);
    if(!notification_registered) return notification_registered;

    if(!impl_->sync_invoker) {
        impl_->sync_invoker = std::make_unique<HostSyncInvoker>();
        static_cast<HostSyncInvoker*>(impl_->sync_invoker.get())->session = impl_->session.get();
    }
    impl_->gui->set_guest_invoker(impl_->sync_invoker.get());
    impl_->infrared->set_guest_invoker(impl_->sync_invoker.get());

    // Nested callbacks that block inside api calls resolve their waits through
    // the same satisfaction chain as the main context.
    if(impl_->session) {
        GuiService* gui = impl_->gui.get();
        FuriService* furi = impl_->furi.get();
        GuestMemory* memory = impl_->engine ? &impl_->engine->memory() : nullptr;
        impl_->session->wait_satisfier = [furi, gui, memory](const WaitDescriptor& wait, CpuContext& context)
            -> std::optional<std::uint32_t> {
            if(furi) {
                auto satisfied = furi->try_satisfy_wait(wait, context, *memory);
                if(satisfied) return satisfied;
            }
            if(gui) {
                auto satisfied = gui->try_satisfy_wait(wait);
                if(satisfied) return satisfied;
                return gui->try_satisfy_file_browser(wait);
            }
            return std::nullopt;
        };
    }
    if(impl_->storage) {
        auto* vfs_ptr = &impl_->storage->vfs();
        impl_->gui->set_directory_lister([vfs_ptr](const std::string& path) {
            std::vector<FileBrowserEntry> entries;
            entries.push_back(FileBrowserEntry{"..", true});
            auto resolved = vfs_ptr->resolve(path);
            if(!resolved) return entries;
            std::error_code error;
            if(!std::filesystem::is_directory(resolved.value(), error)) return entries;
            std::vector<FileBrowserEntry> directories;
            std::vector<FileBrowserEntry> files;
            for(const auto& item : std::filesystem::directory_iterator(resolved.value(), error)) {
                FileBrowserEntry entry;
                entry.name = item.path().filename().string();
                entry.is_directory = item.is_directory(error);
                if(entry.is_directory) directories.push_back(entry);
                else files.push_back(entry);
            }
            auto by_name = [](const FileBrowserEntry& lhs, const FileBrowserEntry& rhs) {
                return lhs.name < rhs.name;
            };
            std::sort(directories.begin(), directories.end(), by_name);
            std::sort(files.begin(), files.end(), by_name);
            entries.insert(entries.end(), directories.begin(), directories.end());
            entries.insert(entries.end(), files.begin(), files.end());
            return entries;
        });
    }
    if(impl_->furi) {
        auto* furi_ptr = impl_->furi.get();
        impl_->gui->set_string_writer(
            [furi_ptr](std::uint32_t handle, const std::string& text, GuestMemory& memory) {
                return furi_ptr->set_string_content(handle, text, memory).has_value();
            });
        impl_->storage->set_string_writer(
            [furi_ptr](std::uint32_t handle, const std::string& text, GuestMemory& memory) {
                return furi_ptr->set_string_content(handle, text, memory).has_value();
            });
        impl_->storage->set_string_reader(
            [furi_ptr](std::uint32_t handle, GuestMemory& memory) {
                auto content = furi_ptr->read_string_content(handle, memory);
                return content ? content.value() : std::string{};
            });
        impl_->gui->set_string_reader(
            [furi_ptr](std::uint32_t handle, GuestMemory& memory) {
                auto content = furi_ptr->read_string_content(handle, memory);
                return content ? content.value() : std::string{};
            });
    }
    impl_->session->set_guest_work_queue(impl_->work_queue);

    auto hardware_prepared = impl_->input_hardware.prepare(
        impl_->engine->memory(),
        impl_->session->image(),
        *impl_->peripherals);
    if(!hardware_prepared) return hardware_prepared;

    auto variables_populated = impl_->peripherals->populate_variables(
        impl_->session->image(),
        impl_->engine->memory());
    if(!variables_populated) return variables_populated;

    auto icons_populated = impl_->gui->populate_variables(
        impl_->session->image(),
        impl_->engine->memory());
    if(!icons_populated) return icons_populated;

    auto notifications_populated = impl_->notification->populate_variables(
        impl_->session->image(),
        impl_->engine->memory(),
        impl_->session->heap());
    if(!notifications_populated) return notifications_populated;

    auto lfrfid_populated = impl_->lfrfid->populate_variables(
        impl_->session->image(),
        impl_->engine->memory());
    if(!lfrfid_populated) return lfrfid_populated;

    return Result<void>::success();
#else
    (void)fap_bytes;
    (void)load_options;
    return Result<void>::failure(host_error(ErrorCode::Unsupported, "no CPU engine"));
#endif
}

Result<void> RuntimeHost::load_fap(std::span<const std::byte> fap_bytes, ApiResolutionMode mode) {
    FapLoadOptions options;
    options.resolution_mode = mode;
    return load_fap(fap_bytes, options);
}

Result<RuntimeSliceResult> RuntimeHost::pump_once(std::uint64_t max_instructions) {
    if(!impl_->session) {
        return Result<RuntimeSliceResult>::failure(host_error(ErrorCode::InvalidArgument, "no FAP is loaded"));
    }

    // Guest callbacks run first: they are the producers that can satisfy a
    // blocked main context (input events, timer expirations).
    for(std::size_t i = 0; i < impl_->options.work_items_per_pump; ++i) {
        auto pumped = impl_->session->pump_guest_work(impl_->options.callback_instruction_budget);
        if(!pumped) {
            return Result<RuntimeSliceResult>::failure(pumped.error());
        }
        if(!pumped.value()) break;
    }

    // Input/navigation callback results drive the view dispatcher state
    // machine before any wait satisfaction is evaluated.
    if(impl_->gui) {
        impl_->gui->process_callback_results(impl_->engine->memory());
    }

    // Cooperative thread scheduling: every started thread gets a bounded
    // slice per pump. Blocked threads are woken when their wait completes.
    if(impl_->furi && impl_->session) {
        for(auto& [thread_handle, thread] : impl_->furi->live_threads()) {
            if(thread->finished) continue;
            if(thread->blocked) {
                if(thread->wait) {
                    auto satisfied = impl_->furi->try_satisfy_wait(
                        *thread->wait,
                        thread->context,
                        impl_->engine->memory());
                    if(satisfied) {
                        impl_->furi->wake_thread(thread, *satisfied);
                    }
                }
                if(thread->blocked) continue;
            }
            if(!thread->context_initialized) {
                // Initialize the thread context on first execution. This must
                // not be keyed on context.pc: a faulted-to-null thread has
                // pc == 0 too, and re-initializing it silently restarted
                // crashed threads in an invisible loop.
                if(thread->stack_ptr == 0) {
                    auto allocation = impl_->session->heap().allocate(
                        std::max<std::uint32_t>(thread->stack_size, 1024), 8);
                    if(!allocation) continue;
                    thread->stack_ptr = allocation.value().value;
                }
                thread->context.pc = thread->entry;
                thread->context.lr = impl_->session->magic_return_pc() | 1u;
                thread->context.sp = (thread->stack_ptr +
                    static_cast<std::uint32_t>(std::max<std::uint32_t>(thread->stack_size, 1024))) & ~7u;
                thread->context.r[0] = thread->context_arg;
                thread->context_initialized = true;
            }
            auto sliced = impl_->session->run_context_slice(thread->context, 1500);
            if(!sliced) {
                // A guest thread fault is a real defect signal (null jumps,
                // corrupted frames, emulation gaps). Swallowing it hid the
                // crash class behind infinite silent re-execution; surface it
                // and retire the thread instead.
                fprintf(stderr, "[thread] fault in '%s': %s\n",
                    thread->name.c_str(), sliced.error().message.c_str());
                thread->finished = true;
                continue;
            }
            if(sliced.value().status == RuntimeSliceStatus::Finished) {
                thread->finished = true;
                thread->return_value = static_cast<std::int32_t>(sliced.value().return_value.value_or(0));
            } else if(sliced.value().status == RuntimeSliceStatus::Blocked && sliced.value().wait) {
                impl_->furi->mark_thread_blocked(thread, *sliced.value().wait);
            }
        }
    }

    // Continuation completion: if the main context is blocked, check whether
    // the wait is now satisfiable and resume it with the completion result.
    if(impl_->session->blocked() && impl_->furi) {
        const auto& wait = impl_->session->blocked_wait();
        if(wait) {
            if(std::getenv("NARVAL_TRACE_QUEUE") != nullptr) {
                fprintf(stderr, "[queue] main-wait-eval reason=%u handle=%u\n",
                    static_cast<unsigned>(wait->reason), wait->object_handle);
            }
            auto satisfied = impl_->furi->try_satisfy_wait(
                *wait,
                impl_->session->main_context(),
                impl_->engine->memory());
            if(!satisfied && impl_->gui) {
                satisfied = impl_->gui->try_satisfy_wait(*wait);
                if(!satisfied) {
                    satisfied = impl_->gui->try_satisfy_file_browser(*wait);
                }
            }
            if(satisfied) {
                auto woken = impl_->session->wake_blocked(*satisfied);
                if(!woken) {
                    return Result<RuntimeSliceResult>::failure(woken.error());
                }
            }
        }
    }

    RuntimeSliceResult result;

    // GUI orchestration is host-side work and must run on every pump
    // regardless of guest execution state: dispatcher-driven applications
    // spend their whole lifetime blocked inside view_dispatcher_run, and an
    // early return here would starve view draw callbacks forever.
    if(impl_->gui) {
        impl_->gui->process_callback_results(impl_->engine->memory());
        impl_->gui->pump_redraw(impl_->time_ms, impl_->engine->memory());
    }

    // Nfc card-driven orchestration shares the same constraint: poller
    // activation events must flow while the application sits blocked in its
    // dispatcher, so the service pump runs unconditionally on every slice.
    if(impl_->nfc && impl_->engine) {
        impl_->nfc->pump(impl_->engine->memory(), impl_->time_ms);
    }

    if(impl_->session->blocked()) {
        result.status = RuntimeSliceStatus::Blocked;
        result.wait = impl_->session->blocked_wait();
        return Result<RuntimeSliceResult>::success(result);
    }

    auto executed = impl_->session->run_slice(max_instructions);
    if(!executed) return executed;
    result = executed.value();

    if(result.status == RuntimeSliceStatus::Finished && !impl_->final_return_value) {
        impl_->final_return_value = result.return_value.value_or(0);
    }
    return Result<RuntimeSliceResult>::success(result);
}

void RuntimeHost::advance_time(std::uint32_t milliseconds) {
    if(!impl_->furi) return;
    impl_->time_ms += milliseconds;
    impl_->furi->advance_ticks(milliseconds);
    if(impl_->peripherals) impl_->peripherals->advance_time(impl_->time_ms);
    if(impl_->notification) impl_->notification->set_time_ms(impl_->time_ms);
    for(const auto& synthesized : impl_->input_press_model.advance(impl_->time_ms)) {
        impl_->furi->publish_input_event(synthesized.key, synthesized.type);
        if(impl_->gui && impl_->engine) {
            (void)impl_->gui->inject_input(synthesized.key, synthesized.type, impl_->engine->memory());
        }
    }
    for(const auto& expired : impl_->furi->collect_expired_timers()) {
        GuestWorkItem item;
        item.function = GuestPtr{expired.callback};
        item.args = {expired.context, 0, 0, 0};
        item.arg_count = 1;
        item.debug_name = "furi-timer";
        impl_->work_queue.push(std::move(item));
    }
}

std::uint32_t RuntimeHost::current_time_ms() const {
    return impl_->time_ms;
}

Result<bool> RuntimeHost::inject_input(InputKey key, InputType type) {
#ifdef NARVAL_WITH_UNICORN
    if(!impl_->gui || !impl_->engine) {
        return Result<bool>::failure(host_error(ErrorCode::InvalidArgument, "no FAP is loaded"));
    }
    const bool pressed = type == InputType::Press || type == InputType::Long || type == InputType::Repeat;
    auto hardware_updated = impl_->input_hardware.set_button(*impl_->peripherals, key, pressed);
    if(!hardware_updated) {
        return Result<bool>::failure(hardware_updated.error());
    }
    // The firmware input service never emits a bare Press/Release pair for a
    // quick tap: InputTypeShort is published ahead of the Release, and held
    // keys produce Long/Repeat from the press timer. Track physical edges here
    // and synthesize the logical events so applications observing only those
    // types respond to injected input exactly as on hardware.
    bool emit_short_first = false;
    if(type == InputType::Press) {
        impl_->input_press_model.press(key, impl_->time_ms);
    } else if(type == InputType::Release) {
        emit_short_first = impl_->input_press_model.release(key);
    }
    if(emit_short_first) {
        impl_->furi->publish_input_event(key, InputType::Short);
        (void)impl_->gui->inject_input(key, InputType::Short, impl_->engine->memory());
    }
    if(impl_->furi) {
        impl_->furi->publish_input_event(key, type);
    }
    return impl_->gui->inject_input(key, type, impl_->engine->memory());
#else
    (void)key;
    (void)type;
    return Result<bool>::failure(host_error(ErrorCode::Unsupported, "no CPU engine"));
#endif
}

const MonoFramebuffer& RuntimeHost::framebuffer() const {
    return impl_->gui->framebuffer();
}

bool RuntimeHost::loaded() const {
    return impl_->session != nullptr;
}

std::optional<NotificationEffect> RuntimeHost::poll_notification_effect() {
    if(!impl_->notification) return std::nullopt;
    return impl_->notification->poll_effect();
}

LedColor RuntimeHost::led_color() const {
    if(!impl_ || !impl_->notification) return {};
    return impl_->notification->led_color();
}

void RuntimeHost::notify_nfc_card(
    const std::vector<std::uint32_t>& protocols,
    const std::vector<std::uint8_t>& uid,
    std::uint16_t atqa,
    std::uint8_t sak,
    const std::vector<std::uint8_t>& memory,
    const std::vector<std::uint8_t>& version,
    const std::vector<std::uint8_t>& signature) {
    if(impl_ && impl_->nfc) impl_->nfc->notify_card_detected(protocols, uid, atqa, sak, memory, version, signature);
}

void RuntimeHost::set_nfc_transceive_bridge(NfcService::TransceiveBridge bridge) {
    if(impl_ && impl_->nfc) impl_->nfc->set_transceive_bridge(std::move(bridge));
}

void RuntimeHost::notify_nfc_card_removed() {
    if(impl_ && impl_->nfc) impl_->nfc->notify_card_removed();
}

std::optional<IrTransmission> RuntimeHost::poll_ir_transmission() {
    if(!impl_ || !impl_->infrared) return std::nullopt;
    return impl_->infrared->poll_transmission();
}

bool RuntimeHost::finished() const {
    return impl_->final_return_value.has_value() ||
        (impl_->session != nullptr && impl_->session->finished());
}

std::optional<std::uint32_t> RuntimeHost::return_value() const {
    return impl_->final_return_value;
}

void RuntimeHost::set_api_trace(bool enabled) {
    impl_->trace = enabled;
}

} // namespace narval
