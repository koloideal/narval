#include <jni.h>
#include <android/log.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <narval/application/runtime_host.h>
#include <narval/services/gui/gui_service.h>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

struct RuntimeEntry {
    std::unique_ptr<narval::RuntimeHost> host;
    std::mutex mutex;
    std::thread thread;
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    // While paused the pump loop idles without advancing virtual time — the
    // guest is frozen exactly where it was, so a backgrounded game resumes
    // mid-frame instead of racing ahead or dying with the activity.
    std::atomic<bool> paused{false};
    std::string load_error;
    // Set when the pump loop dies on a guest cpu fault. `host->finished()`
    // only tracks clean exits, so without this a crashed app froze the
    // emulator screen forever — nothing ever reported it done.
    std::string pump_error;
    // Last frame bits seen by the consumer-facing copy path; the snapshot
    // compare is what turns "is there a new frame" into a 1kb memcmp
    // instead of re-expanding 8192 pixels every poll.
    std::array<std::uint8_t, 1024> fb_snapshot{};
    bool fb_has_snapshot = false;
};

constexpr std::uint32_t kLcdWidth = 128;
constexpr std::uint32_t kLcdHeight = 64;

std::mutex registry_mutex;
std::unordered_map<jlong, std::shared_ptr<RuntimeEntry>> registry;
jlong next_handle = 1;

// Kotlin-side live tag session, registered at startup: the runtime thread
// calls back into java synchronously for each frame. Blocking here is
// faithful — real air-interface frames cost the same milliseconds on
// hardware, and the guest poller timing model expects exactly that.
JavaVM* g_vm = nullptr;
std::mutex nfc_bridge_mutex;
jobject g_nfc_bridge = nullptr;
jmethodID g_nfc_transceive_method = nullptr;
jmethodID g_nfc_mfc_auth_method = nullptr;
jmethodID g_nfc_mfc_read_method = nullptr;
jmethodID g_nfc_mfc_write_method = nullptr;
jmethodID g_nfc_isodep_method = nullptr;

std::vector<std::uint8_t> kotlin_nfc_call(jmethodID method, const std::vector<std::uint8_t>& tx) {
    std::lock_guard bridge_lock(nfc_bridge_mutex);
    if(g_vm == nullptr || g_nfc_bridge == nullptr || method == nullptr) return {};
    JNIEnv* env = nullptr;
    const jint state = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    bool detach = false;
    if(state == JNI_EDETACHED) {
        if(g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return {};
        detach = true;
    } else if(state != JNI_OK) {
        return {};
    }
    std::vector<std::uint8_t> out;
    jbyteArray tx_array = env->NewByteArray(static_cast<jsize>(tx.size()));
    if(tx_array != nullptr) {
        std::vector<jbyte> raw(tx.size());
        for(std::size_t i = 0; i < tx.size(); ++i) raw[i] = static_cast<jbyte>(tx[i]);
        env->SetByteArrayRegion(tx_array, 0, static_cast<jsize>(raw.size()), raw.data());
        jobject result = env->CallObjectMethod(g_nfc_bridge, method, tx_array);
        if(env->ExceptionCheck()) {
            env->ExceptionClear();
        } else if(result != nullptr) {
            auto* result_array = static_cast<jbyteArray>(result);
            const jsize count = env->GetArrayLength(result_array);
            out.resize(static_cast<std::size_t>(count));
            env->GetByteArrayRegion(result_array, 0, count, reinterpret_cast<jbyte*>(out.data()));
        }
        env->DeleteLocalRef(result);
        env->DeleteLocalRef(tx_array);
    }
    if(detach) g_vm->DetachCurrentThread();
    return out;
}

std::vector<std::uint8_t> kotlin_nfc_transceive(const std::vector<std::uint8_t>& tx) {
    return kotlin_nfc_call(g_nfc_transceive_method, tx);
}

std::vector<std::uint8_t> kotlin_nfc_isodep_transceive(const std::vector<std::uint8_t>& tx) {
    return kotlin_nfc_call(g_nfc_isodep_method, tx);
}

// Mifare Classic operation-level calls: deliberately shaped like the android
// MifareClassic api because the crypto1 encrypted phase physically cannot
// cross a byte-oriented radio (encrypted parity bits). Same thread-attach
// discipline as the transceive path — the runtime thread blocks inside
// Kotlin for the round-trip, which is exactly how the firmware poller
// experiences a real card.
bool kotlin_nfc_mfc_auth(std::uint8_t sector, std::uint8_t key_type, const std::vector<std::uint8_t>& key) {
    std::lock_guard bridge_lock(nfc_bridge_mutex);
    if(g_vm == nullptr || g_nfc_bridge == nullptr || g_nfc_mfc_auth_method == nullptr) return false;
    JNIEnv* env = nullptr;
    const jint state = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    bool detach = false;
    if(state == JNI_EDETACHED) {
        if(g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        detach = true;
    } else if(state != JNI_OK) {
        return false;
    }
    jbyteArray key_array = env->NewByteArray(static_cast<jsize>(key.size()));
    jboolean result = JNI_FALSE;
    if(key_array != nullptr) {
        std::vector<jbyte> raw(key.size());
        for(std::size_t i = 0; i < key.size(); ++i) raw[i] = static_cast<jbyte>(key[i]);
        env->SetByteArrayRegion(key_array, 0, static_cast<jsize>(raw.size()), raw.data());
        result = env->CallBooleanMethod(
            g_nfc_bridge, g_nfc_mfc_auth_method,
            static_cast<jint>(sector), static_cast<jint>(key_type), key_array);
        if(env->ExceptionCheck()) {
            env->ExceptionClear();
            result = JNI_FALSE;
        }
        env->DeleteLocalRef(key_array);
    }
    if(detach) g_vm->DetachCurrentThread();
    return result == JNI_TRUE;
}

std::vector<std::uint8_t> kotlin_nfc_mfc_read(std::uint8_t block) {
    std::lock_guard bridge_lock(nfc_bridge_mutex);
    if(g_vm == nullptr || g_nfc_bridge == nullptr || g_nfc_mfc_read_method == nullptr) return {};
    JNIEnv* env = nullptr;
    const jint state = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    bool detach = false;
    if(state == JNI_EDETACHED) {
        if(g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return {};
        detach = true;
    } else if(state != JNI_OK) {
        return {};
    }
    std::vector<std::uint8_t> out;
    jobject result = env->CallObjectMethod(g_nfc_bridge, g_nfc_mfc_read_method, static_cast<jint>(block));
    if(env->ExceptionCheck()) {
        env->ExceptionClear();
    } else if(result != nullptr) {
        auto* result_array = static_cast<jbyteArray>(result);
        const jsize count = env->GetArrayLength(result_array);
        out.resize(static_cast<std::size_t>(count));
        env->GetByteArrayRegion(result_array, 0, count, reinterpret_cast<jbyte*>(out.data()));
    }
    if(result != nullptr) env->DeleteLocalRef(result);
    if(detach) g_vm->DetachCurrentThread();
    return out;
}

bool kotlin_nfc_mfc_write(std::uint8_t block, const std::vector<std::uint8_t>& data) {
    std::lock_guard bridge_lock(nfc_bridge_mutex);
    if(g_vm == nullptr || g_nfc_bridge == nullptr || g_nfc_mfc_write_method == nullptr) return false;
    JNIEnv* env = nullptr;
    const jint state = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    bool detach = false;
    if(state == JNI_EDETACHED) {
        if(g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        detach = true;
    } else if(state != JNI_OK) {
        return false;
    }
    jbyteArray data_array = env->NewByteArray(static_cast<jsize>(data.size()));
    jboolean result = JNI_FALSE;
    if(data_array != nullptr) {
        std::vector<jbyte> raw(data.size());
        for(std::size_t i = 0; i < data.size(); ++i) raw[i] = static_cast<jbyte>(data[i]);
        env->SetByteArrayRegion(data_array, 0, static_cast<jsize>(raw.size()), raw.data());
        result = env->CallBooleanMethod(
            g_nfc_bridge, g_nfc_mfc_write_method,
            static_cast<jint>(block), data_array);
        if(env->ExceptionCheck()) {
            env->ExceptionClear();
            result = JNI_FALSE;
        }
        env->DeleteLocalRef(data_array);
    }
    if(detach) g_vm->DetachCurrentThread();
    return result == JNI_TRUE;
}

// Kotlin-side ble peripheral, registered alongside the nfc bridge: the
// runtime thread calls in synchronously — send_indication in particular
// blocks inside Kotlin until the central confirms the indication, which is
// truthful in the same way live nfc frames are. The mutex is held for the
// whole call (an in-flight indication can take seconds), mirroring the
// card round-trip holding pattern of the nfc bridge.
std::mutex ble_bridge_mutex;
jobject g_ble_bridge = nullptr;
jmethodID g_ble_start_advertising_method = nullptr;
jmethodID g_ble_stop_advertising_method = nullptr;
jmethodID g_ble_send_indication_method = nullptr;
jmethodID g_ble_update_flow_credit_method = nullptr;
jmethodID g_ble_set_rpc_active_method = nullptr;
jmethodID g_ble_disconnect_method = nullptr;
jmethodID g_ble_gatt_reset_method = nullptr;
jmethodID g_ble_gatt_add_service_method = nullptr;
jmethodID g_ble_gatt_add_characteristic_method = nullptr;
jmethodID g_ble_gatt_update_characteristic_method = nullptr;

jbyteArray make_jbytes(JNIEnv* env, const std::vector<std::uint8_t>& bytes) {
    jbyteArray out = env->NewByteArray(static_cast<jsize>(bytes.size()));
    if(out == nullptr) return nullptr;
    std::vector<jbyte> raw(bytes.size());
    for(std::size_t i = 0; i < bytes.size(); ++i) raw[i] = static_cast<jbyte>(bytes[i]);
    env->SetByteArrayRegion(out, 0, static_cast<jsize>(raw.size()), raw.data());
    return out;
}

struct KotlinJniEnv {
    JNIEnv* env = nullptr;
    bool detach = false;
    bool ok = false;
};

KotlinJniEnv attach_env() {
    KotlinJniEnv out;
    if(g_vm == nullptr) return out;
    const jint state = g_vm->GetEnv(reinterpret_cast<void**>(&out.env), JNI_VERSION_1_6);
    if(state == JNI_EDETACHED) {
        if(g_vm->AttachCurrentThread(&out.env, nullptr) != JNI_OK) return out;
        out.detach = true;
    } else if(state != JNI_OK) {
        return out;
    }
    out.ok = out.env != nullptr;
    return out;
}

void clear_exception(JNIEnv* env) {
    // A pending exception would propagate into whatever java frame the
    // thread returns to — the bridge degrades to inert instead.
    if(env->ExceptionCheck()) env->ExceptionClear();
}

// Host bridge port implementation forwarding to the registered Kotlin
// BlePeripheral object. Stateless — every call re-resolves the global ref
// under the mutex, so unregistration mid-flight degrades cleanly.
class KotlinBleSerialBridge : public narval::BtService::BleSerialBridge {
public:
    void start_advertising() override {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_start_advertising_method == nullptr) return;
        jni.env->CallVoidMethod(g_ble_bridge, g_ble_start_advertising_method);
        clear_exception(jni.env);
        if(jni.detach) g_vm->DetachCurrentThread();
    }

    void stop_advertising() override {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_stop_advertising_method == nullptr) return;
        jni.env->CallVoidMethod(g_ble_bridge, g_ble_stop_advertising_method);
        clear_exception(jni.env);
        if(jni.detach) g_vm->DetachCurrentThread();
    }

    bool send_indication(const std::vector<std::uint8_t>& chunk) override {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_send_indication_method == nullptr) return false;
        jbyteArray bytes = jni.env->NewByteArray(static_cast<jsize>(chunk.size()));
        if(bytes == nullptr) {
            clear_exception(jni.env);
            if(jni.detach) g_vm->DetachCurrentThread();
            return false;
        }
        std::vector<jbyte> raw(chunk.size());
        for(std::size_t i = 0; i < chunk.size(); ++i) raw[i] = static_cast<jbyte>(chunk[i]);
        jni.env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(raw.size()), raw.data());
        const jboolean sent = jni.env->CallBooleanMethod(
            g_ble_bridge, g_ble_send_indication_method, bytes);
        clear_exception(jni.env);
        jni.env->DeleteLocalRef(bytes);
        if(jni.detach) g_vm->DetachCurrentThread();
        return sent == JNI_TRUE;
    }

    void update_flow_credit(std::uint32_t bytes) override {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_update_flow_credit_method == nullptr) return;
        jni.env->CallVoidMethod(
            g_ble_bridge, g_ble_update_flow_credit_method, static_cast<jint>(bytes));
        clear_exception(jni.env);
        if(jni.detach) g_vm->DetachCurrentThread();
    }

    void set_rpc_active(bool active) override {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_set_rpc_active_method == nullptr) return;
        jni.env->CallVoidMethod(
            g_ble_bridge, g_ble_set_rpc_active_method, active ? JNI_TRUE : JNI_FALSE);
        clear_exception(jni.env);
        if(jni.detach) g_vm->DetachCurrentThread();
    }

    void disconnect() override {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_disconnect_method == nullptr) return;
        jni.env->CallVoidMethod(g_ble_bridge, g_ble_disconnect_method);
        clear_exception(jni.env);
        if(jni.detach) g_vm->DetachCurrentThread();
    }

    void gatt_reset() override {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_gatt_reset_method == nullptr) return;
        jni.env->CallVoidMethod(g_ble_bridge, g_ble_gatt_reset_method);
        clear_exception(jni.env);
        if(jni.detach) g_vm->DetachCurrentThread();
    }

    void gatt_add_service(
        const std::vector<std::uint8_t>& uuid, std::uint16_t svc_handle) override {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_gatt_add_service_method == nullptr) return;
        jbyteArray uuid_bytes = make_jbytes(jni.env, uuid);
        if(uuid_bytes == nullptr) {
            clear_exception(jni.env);
            if(jni.detach) g_vm->DetachCurrentThread();
            return;
        }
        jni.env->CallVoidMethod(
            g_ble_bridge, g_ble_gatt_add_service_method, uuid_bytes,
            static_cast<jint>(svc_handle));
        clear_exception(jni.env);
        jni.env->DeleteLocalRef(uuid_bytes);
        if(jni.detach) g_vm->DetachCurrentThread();
    }

    void gatt_add_characteristic(
        std::uint16_t svc_handle,
        std::uint16_t char_handle,
        const std::vector<std::uint8_t>& uuid,
        std::uint8_t properties,
        bool notify_capable,
        const std::vector<std::uint8_t>& initial_value) override {
        (void)notify_capable;
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_gatt_add_characteristic_method == nullptr) return;
        jbyteArray uuid_bytes = make_jbytes(jni.env, uuid);
        jbyteArray value_bytes = make_jbytes(jni.env, initial_value);
        if(uuid_bytes == nullptr || value_bytes == nullptr) {
            clear_exception(jni.env);
            if(jni.detach) g_vm->DetachCurrentThread();
            return;
        }
        jni.env->CallVoidMethod(
            g_ble_bridge, g_ble_gatt_add_characteristic_method,
            static_cast<jint>(svc_handle), static_cast<jint>(char_handle),
            uuid_bytes, static_cast<jint>(properties), value_bytes);
        clear_exception(jni.env);
        jni.env->DeleteLocalRef(uuid_bytes);
        jni.env->DeleteLocalRef(value_bytes);
        if(jni.detach) g_vm->DetachCurrentThread();
    }

    void gatt_update_characteristic(
        std::uint16_t char_handle, const std::vector<std::uint8_t>& value) override {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        auto jni = attach_env();
        if(!jni.ok || g_ble_bridge == nullptr || g_ble_gatt_update_characteristic_method == nullptr) return;
        jbyteArray value_bytes = make_jbytes(jni.env, value);
        if(value_bytes == nullptr) {
            clear_exception(jni.env);
            if(jni.detach) g_vm->DetachCurrentThread();
            return;
        }
        jni.env->CallVoidMethod(
            g_ble_bridge, g_ble_gatt_update_characteristic_method,
            static_cast<jint>(char_handle), value_bytes);
        clear_exception(jni.env);
        jni.env->DeleteLocalRef(value_bytes);
        if(jni.detach) g_vm->DetachCurrentThread();
    }
};

void release_ble_bridge_ref(JNIEnv* env) {
    std::lock_guard bridge_lock(ble_bridge_mutex);
    if(g_ble_bridge != nullptr) {
        env->DeleteGlobalRef(g_ble_bridge);
        g_ble_bridge = nullptr;
        g_ble_start_advertising_method = nullptr;
        g_ble_stop_advertising_method = nullptr;
        g_ble_send_indication_method = nullptr;
        g_ble_update_flow_credit_method = nullptr;
        g_ble_set_rpc_active_method = nullptr;
        g_ble_disconnect_method = nullptr;
        g_ble_gatt_reset_method = nullptr;
        g_ble_gatt_add_service_method = nullptr;
        g_ble_gatt_add_characteristic_method = nullptr;
        g_ble_gatt_update_characteristic_method = nullptr;
    }
}

std::shared_ptr<RuntimeEntry> find(jlong handle) {
    std::lock_guard lock(registry_mutex);
    auto it = registry.find(handle);
    return it == registry.end() ? nullptr : it->second;
}

void runtime_loop(std::shared_ptr<RuntimeEntry> entry) {
    using clock = std::chrono::steady_clock;
    auto last = clock::now();
    // Sub-millisecond carry: advance_time ticks whole milliseconds only, and
    // truncating each iteration's fraction would slow virtual time just as
    // the previous flat +1ms raced it ahead (~1.5-2x at fast iterations).
    // Input press synthesis and guest timers key off this clock, so it must
    // track wall time, not loop cadence.
    std::int64_t carry_ns = 0;
    bool pump_had_work = false;
    while(!entry->stop_requested.load()) {
        if(entry->paused.load()) {
            // Frozen: virtual time must not advance, or input long-press
            // synthesis and guest timers would fire while the user is away.
            last = clock::now();
            carry_ns = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        {
            std::lock_guard lock(entry->mutex);
            if(entry->host->finished()) break;
            auto result = entry->host->pump_once(16000);
            if(!result) {
                entry->pump_error = result.error().message;
                __android_log_print(
                    ANDROID_LOG_ERROR, "narval", "pump died: %s", entry->pump_error.c_str());
                break;
            }
            pump_had_work = result.value().work_done;
            const auto now = clock::now();
            carry_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(now - last).count();
            last = now;
            const auto whole_ms = carry_ns / 1000000;
            carry_ns -= whole_ms * 1000000;
            if(whole_ms > 0) {
                entry->host->advance_time(static_cast<std::uint32_t>(whole_ms));
            }
        }
        // Adaptive idle sleep: an unconditional 1ms sleep caps the pump rate
        // below 1kHz, which for compute-heavy apps (software renderers doing
        // millions of guest instructions per frame) means single-digit fps no
        // matter how fast emulation itself is. When the runtime is genuinely
        // idle — blocked app, no callbacks, no thread work — sleeping keeps
        // the loop from busy-spinning the core.
        if(!pump_had_work) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } else {
            // Fairness under saturation: frame delivery uses try_lock and
            // degrades to a skipped beat on contention, so a back-to-back
            // pump that never yields the mutex starves the UI thread of
            // frames even while the guest races ahead. yield() hands the
            // scheduler a chance to run the ui side inside the
            // unlock/relock window — microseconds against a working pump
            // that itself takes hundreds of them.
            std::this_thread::yield();
        }
    }
    entry->running.store(false);
}

} // namespace

extern "C" {

JNIEXPORT jlong JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeCreate(
    JNIEnv* env,
    jobject,
    jstring storage_path) {
    narval::RuntimeHostOptions options;
    if(storage_path != nullptr) {
        const char* chars = env->GetStringUTFChars(storage_path, nullptr);
        // Without an app-private root the runtime falls back to the system
        // temp directory, which does not exist on Android — guest saves
        // would silently go nowhere.
        options.storage_root = chars;
        env->ReleaseStringUTFChars(storage_path, chars);
    }
    auto host_result = narval::RuntimeHost::create(std::move(options));
    if(!host_result) return 0;
    auto entry = std::make_shared<RuntimeEntry>();
    entry->host = std::move(host_result.value());
    std::lock_guard lock(registry_mutex);
    const jlong handle = next_handle++;
    registry[handle] = entry;
    return handle;
}

JNIEXPORT jstring JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeLoadFap(
    JNIEnv* env,
    jobject,
    jlong handle,
    jbyteArray fap_bytes,
    jstring appid) {
    auto entry = find(handle);
    if(!entry) return env->NewStringUTF("invalid runtime handle");
    if(fap_bytes == nullptr) return env->NewStringUTF("missing fap bytes");

    const jsize length = env->GetArrayLength(fap_bytes);
    std::vector<std::byte> bytes(static_cast<std::size_t>(length));
    env->GetByteArrayRegion(fap_bytes, 0, length, reinterpret_cast<jbyte*>(bytes.data()));

    narval::FapLoadOptions load_options;
    load_options.resolution_mode = narval::ApiResolutionMode::Lenient;
    if(appid != nullptr) {
        const char* chars = env->GetStringUTFChars(appid, nullptr);
        load_options.appid = chars;
        env->ReleaseStringUTFChars(appid, chars);
    }

    std::lock_guard lock(entry->mutex);
    auto loaded = entry->host->load_fap(bytes, load_options);
    if(!loaded) {
        return env->NewStringUTF(loaded.error().message.c_str());
    }
    return nullptr;
}

JNIEXPORT jboolean JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeStart(
    JNIEnv*,
    jobject,
    jlong handle) {
    auto entry = find(handle);
    if(!entry) return JNI_FALSE;
    std::lock_guard lock(entry->mutex);
    if(!entry->host->loaded() || entry->running.load()) return JNI_FALSE;
    // A self-exited pump thread (guest finished / pump error) stays joinable
    // until joined; assigning a fresh std::thread over a joinable one is
    // std::terminate. Reap the old thread before restarting.
    if(entry->thread.joinable()) entry->thread.join();
    // Restarting over a previous pump error must not instantly re-report
    // finished; the stale frame snapshot must not suppress fresh frames.
    entry->pump_error.clear();
    entry->fb_has_snapshot = false;
    entry->stop_requested.store(false);
    entry->running.store(true);
    entry->thread = std::thread(runtime_loop, entry);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeStop(JNIEnv*, jobject, jlong handle) {
    auto entry = find(handle);
    if(!entry) return;
    entry->stop_requested.store(true);
    if(entry->thread.joinable()) entry->thread.join();
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeSetPaused(
    JNIEnv*,
    jobject,
    jlong handle,
    jboolean paused) {
    auto entry = find(handle);
    if(!entry) return;
    const bool next = paused == JNI_TRUE;
    if(entry->paused.exchange(next) != next) {
        // Cheap lifecycle telemetry: a frozen-game report needs to know
        // whether the pump was asleep on purpose.
        __android_log_print(
            ANDROID_LOG_INFO, "narval", "runtime %lld %s",
            static_cast<long long>(handle), next ? "paused" : "resumed");
    }
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeDestroy(JNIEnv*, jobject, jlong handle) {
    std::shared_ptr<RuntimeEntry> entry;
    {
        std::lock_guard lock(registry_mutex);
        auto it = registry.find(handle);
        if(it == registry.end()) return;
        entry = it->second;
        registry.erase(it);
    }
    entry->stop_requested.store(true);
    if(entry->thread.joinable()) entry->thread.join();
    // Backstop for the bridge lifetime: a destroyed host can never serve a
    // transceive again, so retaining the global ref is pure leak.
    JNIEnv* env = nullptr;
    if(g_vm != nullptr &&
       g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK && env != nullptr) {
        std::lock_guard bridge_lock(nfc_bridge_mutex);
        if(g_nfc_bridge != nullptr) {
            env->DeleteGlobalRef(g_nfc_bridge);
            g_nfc_bridge = nullptr;
            g_nfc_transceive_method = nullptr;
            g_nfc_isodep_method = nullptr;
        }
    }
    // Same backstop for the ble peripheral bridge: its global ref is
    // exactly as dead as the nfc one once no host can call through it.
    if(g_vm != nullptr &&
       g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK && env != nullptr) {
        release_ble_bridge_ref(env);
    }
}

// Zero-copy frame path: expands the packed monochrome bits into a
// caller-owned direct byte buffer as argb8888, but only when the frame
// actually changed since the previous poll. Returns 1 when the buffer
// holds fresh pixels, 0 when nothing changed (caller keeps the previous
// bitmap), negative on misuse. The idle cost of a poll is one lock and a
// 1kb memcmp — orders below the legacy path's per-pixel expansion plus a
// fresh jintArray allocation every call.
JNIEXPORT jint JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeFrameIntoDirect(
    JNIEnv* env,
    jobject,
    jlong handle,
    jobject direct_buffer,
    jint pixel_argb) {
    auto entry = find(handle);
    if(!entry || direct_buffer == nullptr) return -1;
    auto* out = static_cast<std::uint32_t*>(env->GetDirectBufferAddress(direct_buffer));
    if(out == nullptr) return -2;
    const jlong capacity = env->GetDirectBufferCapacity(direct_buffer);
    if(capacity < static_cast<jlong>(kLcdWidth * kLcdHeight * 4)) return -3;

    // A guest NFC transceive can hold the runtime mutex for the whole card
    // round-trip. Frame delivery degrades gracefully instead: skip this beat
    // and let the next vsync pick up whatever state the pump has by then.
    std::unique_lock lock(entry->mutex, std::try_to_lock);
    if(!lock.owns_lock()) return 0;
    const auto& framebuffer = entry->host->framebuffer();
    const auto* raw = reinterpret_cast<const std::uint8_t*>(framebuffer.bytes().data());
    constexpr std::size_t packed_size = 1024;
    if(entry->fb_has_snapshot &&
       std::memcmp(raw, entry->fb_snapshot.data(), packed_size) == 0) {
        return 0;
    }
    std::memcpy(entry->fb_snapshot.data(), raw, packed_size);
    entry->fb_has_snapshot = true;
    const std::uint32_t color = static_cast<std::uint32_t>(pixel_argb);
    // Bits are packed column-wise per 8-row strip: byte index
    // x + (y/8)*width, bit y%8 (MonoFramebuffer layout).
    for(std::uint32_t strip = 0; strip < kLcdHeight / 8; ++strip) {
        const std::uint8_t* strip_bytes = raw + strip * kLcdWidth;
        for(std::uint32_t x = 0; x < kLcdWidth; ++x) {
            const std::uint8_t column = strip_bytes[x];
            std::uint32_t* out_column = out + x;
            for(std::uint32_t bit = 0; bit < 8; ++bit) {
                const std::uint32_t y = strip * 8 + bit;
                out_column[y * kLcdWidth] = ((column >> bit) & 1u) != 0u ? color : 0u;
            }
        }
    }
    return 1;
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeInjectInput(
    JNIEnv*,
    jobject,
    jlong handle,
    jint key,
    jint type) {
    auto entry = find(handle);
    if(!entry) return;
    // The enum casts below are only meaningful inside the firmware ranges —
    // reject out-of-range values at the boundary instead of casting blindly.
    if(key < 0 || key > 5 || type < 0 || type > 4) return;
    {
        // Input diagnostics: one line per physical edge — the tap-vs-hold
        // synthesis bugs reported against menu navigation need the exact
        // event stream the shell produces, timestamped against the pump's
        // virtual clock.
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        __android_log_print(
            ANDROID_LOG_INFO, "narval-input", "inject key=%d type=%d at=%lld",
            static_cast<int>(key), static_cast<int>(type), static_cast<long long>(ms % 100000));
    }
    // The pump mutex can be held for a whole NFC card round-trip; a blocking
    // lock here ANRs the main thread. Retry briefly — input is latency
    // sensitive but a few pump beats of delay beat a dropped edge, and a
    // dropped edge beats a frozen UI.
    bool injected = false;
    for(int attempt = 0; attempt < 50; ++attempt) {
        {
            std::unique_lock lock(entry->mutex, std::try_to_lock);
            if(lock.owns_lock()) {
                (void)entry->host->inject_input(
                    static_cast<narval::InputKey>(key),
                    static_cast<narval::InputType>(type));
                injected = true;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if(!injected) {
        __android_log_print(
            ANDROID_LOG_WARN, "narval-input", "dropped key=%d type=%d: pump busy",
            static_cast<int>(key), static_cast<int>(type));
    }
}

JNIEXPORT jboolean JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeIsFinished(
    JNIEnv*,
    jobject,
    jlong handle) {
    auto entry = find(handle);
    if(!entry) return JNI_TRUE;
    std::unique_lock lock(entry->mutex, std::try_to_lock);
    if(!lock.owns_lock()) return JNI_FALSE;
    // A dead pump thread counts as finished even when the guest never exited
    // cleanly — otherwise a crashed app freezes the shell on its last frame.
    return (entry->host->finished() || !entry->pump_error.empty()) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeRuntimeError(
    JNIEnv* env,
    jobject,
    jlong handle) {
    auto entry = find(handle);
    if(!entry) return nullptr;
    std::lock_guard lock(entry->mutex);
    if(entry->pump_error.empty()) return nullptr;
    return env->NewStringUTF(entry->pump_error.c_str());
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    g_vm = vm;
    return JNI_VERSION_1_6;
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeRegisterNfcBridge(
    JNIEnv* env,
    jobject,
    jlong handle,
    jobject bridge) {
    // The global ref bookkeeping runs before the entry lookup on purpose:
    // teardown order is destroy-then-dispose, so the null registration that
    // releases the ref usually arrives after the entry is already gone —
    // gating on the entry leaked a global ref per launched app.
    {
        std::lock_guard bridge_lock(nfc_bridge_mutex);
        if(g_nfc_bridge != nullptr) env->DeleteGlobalRef(g_nfc_bridge);
        g_nfc_bridge = bridge != nullptr ? env->NewGlobalRef(bridge) : nullptr;
        g_nfc_transceive_method = nullptr;
        g_nfc_isodep_method = nullptr;
        g_nfc_mfc_auth_method = nullptr;
        g_nfc_mfc_read_method = nullptr;
        g_nfc_mfc_write_method = nullptr;
        if(g_nfc_bridge != nullptr) {
            jclass cls = env->GetObjectClass(g_nfc_bridge);
            g_nfc_transceive_method = env->GetMethodID(cls, "transceive", "([B)[B");
            g_nfc_isodep_method = env->GetMethodID(cls, "transceiveIsoDep", "([B)[B");
            g_nfc_mfc_auth_method = env->GetMethodID(cls, "mfClassicAuth", "(II[B)Z");
            g_nfc_mfc_read_method = env->GetMethodID(cls, "mfClassicReadBlock", "(I)[B");
            g_nfc_mfc_write_method = env->GetMethodID(cls, "mfClassicWriteBlock", "(I[B)Z");
            // A pending NoSuchMethodError would propagate into the caller's
            // Java frame on return — the bridge simply stays disabled instead.
            if(env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
    }
    auto entry = find(handle);
    if(!entry) return;
    std::lock_guard lock(entry->mutex);
    if(bridge != nullptr && g_nfc_transceive_method != nullptr) {
        entry->host->set_nfc_transceive_bridge([](const std::vector<std::uint8_t>& tx) {
            return kotlin_nfc_transceive(tx);
        });
    } else {
        entry->host->set_nfc_transceive_bridge(nullptr);
    }
    if(bridge != nullptr && g_nfc_isodep_method != nullptr) {
        entry->host->set_nfc_iso_dep_bridge([](const std::vector<std::uint8_t>& tx) {
            return kotlin_nfc_isodep_transceive(tx);
        });
    } else {
        entry->host->set_nfc_iso_dep_bridge(nullptr);
    }
    if(bridge != nullptr && g_nfc_mfc_auth_method != nullptr &&
       g_nfc_mfc_read_method != nullptr && g_nfc_mfc_write_method != nullptr) {
        narval::NfcService::MfClassicBridge mfc;
        mfc.auth = [](std::uint8_t sector, std::uint8_t key_type, const std::vector<std::uint8_t>& key) {
            return kotlin_nfc_mfc_auth(sector, key_type, key);
        };
        mfc.read = [](std::uint8_t block) {
            return kotlin_nfc_mfc_read(block);
        };
        mfc.write = [](std::uint8_t block, const std::vector<std::uint8_t>& data) {
            return kotlin_nfc_mfc_write(block, data);
        };
        entry->host->set_nfc_mf_classic_bridge(std::move(mfc));
    } else {
        entry->host->set_nfc_mf_classic_bridge({});
    }
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeInjectNfcTag(
    JNIEnv* env,
    jobject,
    jlong handle,
    jintArray protocols,
    jbyteArray uid,
    jint atqa,
    jint sak,
    jbyteArray memory,
    jbyteArray version,
    jbyteArray signature,
    jbyteArray historical) {
    auto entry = find(handle);
    if(!entry || protocols == nullptr) return;
    const jsize count = env->GetArrayLength(protocols);
    std::vector<jint> values(static_cast<std::size_t>(count));
    env->GetIntArrayRegion(protocols, 0, count, values.data());
    std::vector<std::uint32_t> proto_list;
    proto_list.reserve(values.size());
    for(jint v : values) proto_list.push_back(static_cast<std::uint32_t>(v));

    std::vector<std::uint8_t> uid_bytes;
    if(uid != nullptr) {
        const jsize uid_count = env->GetArrayLength(uid);
        std::vector<jbyte> raw(static_cast<std::size_t>(uid_count));
        env->GetByteArrayRegion(uid, 0, uid_count, raw.data());
        for(jbyte b : raw) uid_bytes.push_back(static_cast<std::uint8_t>(b));
    }
    auto to_bytes = [env](jbyteArray array) {
        std::vector<std::uint8_t> out;
        if(array != nullptr) {
            const jsize count = env->GetArrayLength(array);
            std::vector<jbyte> raw(static_cast<std::size_t>(count));
            env->GetByteArrayRegion(array, 0, count, raw.data());
            for(jbyte b : raw) out.push_back(static_cast<std::uint8_t>(b));
        }
        return out;
    };
    std::vector<std::uint8_t> memory_bytes = to_bytes(memory);
    std::vector<std::uint8_t> version_bytes = to_bytes(version);
    std::vector<std::uint8_t> signature_bytes = to_bytes(signature);
    std::vector<std::uint8_t> historical_bytes = to_bytes(historical);
    std::lock_guard lock(entry->mutex);
    entry->host->notify_nfc_card(
        proto_list, uid_bytes,
        static_cast<std::uint16_t>(atqa), static_cast<std::uint8_t>(sak),
        memory_bytes, version_bytes, signature_bytes, historical_bytes);
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeRegisterBleBridge(
    JNIEnv* env,
    jobject,
    jlong handle,
    jobject bridge) {
    // Same registration shape as the nfc bridge: the global ref bookkeeping
    // runs before the entry lookup because the null registration releasing
    // the ref usually arrives after the entry is already destroyed.
    bool methods_resolved = false;
    {
        std::lock_guard bridge_lock(ble_bridge_mutex);
        if(g_ble_bridge != nullptr) env->DeleteGlobalRef(g_ble_bridge);
        g_ble_bridge = bridge != nullptr ? env->NewGlobalRef(bridge) : nullptr;
        g_ble_start_advertising_method = nullptr;
        g_ble_stop_advertising_method = nullptr;
        g_ble_send_indication_method = nullptr;
        g_ble_update_flow_credit_method = nullptr;
        g_ble_set_rpc_active_method = nullptr;
        g_ble_disconnect_method = nullptr;
        if(g_ble_bridge != nullptr) {
            jclass cls = env->GetObjectClass(g_ble_bridge);
            g_ble_start_advertising_method = env->GetMethodID(cls, "startAdvertising", "()V");
            g_ble_stop_advertising_method = env->GetMethodID(cls, "stopAdvertising", "()V");
            g_ble_send_indication_method = env->GetMethodID(cls, "sendIndication", "([B)Z");
            g_ble_update_flow_credit_method = env->GetMethodID(cls, "updateFlowCredit", "(I)V");
            g_ble_set_rpc_active_method = env->GetMethodID(cls, "setRpcActive", "(Z)V");
            g_ble_disconnect_method = env->GetMethodID(cls, "disconnect", "()V");
            g_ble_gatt_reset_method = env->GetMethodID(cls, "gattReset", "()V");
            g_ble_gatt_add_service_method = env->GetMethodID(cls, "gattAddService", "([BI)V");
            g_ble_gatt_add_characteristic_method =
                env->GetMethodID(cls, "gattAddCharacteristic", "(II[BI[B)V");
            g_ble_gatt_update_characteristic_method =
                env->GetMethodID(cls, "gattUpdateCharacteristic", "(I[B)V");
            // A pending NoSuchMethodError would propagate into the caller's
            // Java frame on return — the bridge simply stays disabled instead.
            if(env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
            methods_resolved = g_ble_start_advertising_method != nullptr &&
                g_ble_stop_advertising_method != nullptr &&
                g_ble_send_indication_method != nullptr &&
                g_ble_update_flow_credit_method != nullptr &&
                g_ble_set_rpc_active_method != nullptr &&
                g_ble_disconnect_method != nullptr;
        }
    }
    auto entry = find(handle);
    if(!entry) return;
    std::lock_guard lock(entry->mutex);
    if(bridge != nullptr && methods_resolved) {
        entry->host->set_ble_bridge(std::make_shared<KotlinBleSerialBridge>());
    } else {
        entry->host->set_ble_bridge(nullptr);
    }
}

// Ble injection entry points. Unlike every other native function here these
// deliberately do NOT take entry->mutex: they arrive on binder threads, and
// the pump thread can be blocked inside send_indication — holding the pump
// mutex — waiting for exactly the onNotificationSent callback that delivers
// nativeBleTxConfirmed. Taking the pump mutex here would deadlock the pair.
// The host-side notify_* entry points are internally synchronized and record
// field state only; materialization into guest memory happens in the pump
// on the runtime thread. The shared_ptr from find() keeps the host alive
// for the duration of the call even if destroy is racing us.

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeBleConnected(
    JNIEnv*,
    jobject,
    jlong handle,
    jint mtu) {
    auto entry = find(handle);
    if(!entry) return;
    entry->host->ble_central_connected(static_cast<std::uint16_t>(mtu));
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeBleDisconnected(
    JNIEnv*,
    jobject,
    jlong handle) {
    auto entry = find(handle);
    if(!entry) return;
    entry->host->ble_central_disconnected();
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeBleMtuChanged(
    JNIEnv*,
    jobject,
    jlong handle,
    jint mtu) {
    auto entry = find(handle);
    if(!entry) return;
    entry->host->ble_mtu_changed(static_cast<std::uint16_t>(mtu));
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeBleRx(
    JNIEnv* env,
    jobject,
    jlong handle,
    jbyteArray bytes) {
    auto entry = find(handle);
    if(!entry || bytes == nullptr) return;
    const jsize count = env->GetArrayLength(bytes);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(count));
    env->GetByteArrayRegion(bytes, 0, count, reinterpret_cast<jbyte*>(out.data()));
    entry->host->ble_serial_rx(out);
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeBleTxConfirmed(
    JNIEnv*,
    jobject,
    jlong handle) {
    auto entry = find(handle);
    if(!entry) return;
    entry->host->ble_tx_confirmed();
}

JNIEXPORT void JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeBleRpcReset(
    JNIEnv*,
    jobject,
    jlong handle) {
    auto entry = find(handle);
    if(!entry) return;
    entry->host->ble_rpc_reset();
}

JNIEXPORT jlongArray JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativePollIr(
    JNIEnv* env,
    jobject,
    jlong handle) {
    auto entry = find(handle);
    if(!entry) return nullptr;
    std::optional<narval::IrTransmission> transmission;
    {
        std::lock_guard lock(entry->mutex);
        transmission = entry->host->poll_ir_transmission();
    }
    if(!transmission || transmission->durations.empty()) return nullptr;

    // ConsumerIrManager patterns start with a mark and alternate; a stream
    // starting from space needs a zero-length leading mark dropped because
    // android forbids zeros — prepend nothing and let the odd edge merge
    // into the first real mark. Most ir apps emit mark-first anyway.
    const std::size_t count = transmission->durations.size();
    const std::size_t total = 2 + count;
    std::vector<jlong> packed(total);
    packed[0] = static_cast<jlong>(transmission->frequency);
    packed[1] = transmission->start_from_mark ? 1 : 0;
    for(std::size_t i = 0; i < count; ++i) {
        packed[2 + i] = static_cast<jlong>(transmission->durations[i]);
    }
    jlongArray out = env->NewLongArray(static_cast<jsize>(total));
    if(out == nullptr) return nullptr;
    env->SetLongArrayRegion(out, 0, static_cast<jsize>(total), packed.data());
    return out;
}

JNIEXPORT jfloatArray JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativePollEffect(
    JNIEnv* env,
    jobject,
    jlong handle) {
    auto entry = find(handle);
    if(!entry) return nullptr;
    std::optional<narval::NotificationEffect> effect;
    {
        std::lock_guard lock(entry->mutex);
        effect = entry->host->poll_notification_effect();
    }
    if(!effect || effect->empty()) return nullptr;

    const std::size_t vibro_count = effect->vibro_pulses.size();
    const std::size_t note_count = effect->notes.size();
    const std::size_t total = 2 + vibro_count * 2 + note_count * 4;
    std::vector<jfloat> packed(total);
    std::size_t at = 0;
    packed[at++] = static_cast<jfloat>(vibro_count);
    packed[at++] = static_cast<jfloat>(note_count);
    for(const auto& pulse : effect->vibro_pulses) {
        packed[at++] = static_cast<jfloat>(pulse.start_ms);
        packed[at++] = static_cast<jfloat>(pulse.duration_ms);
    }
    for(const auto& note : effect->notes) {
        packed[at++] = note.frequency;
        packed[at++] = note.volume;
        packed[at++] = static_cast<jfloat>(note.start_ms);
        packed[at++] = static_cast<jfloat>(note.duration_ms);
    }
    jfloatArray out = env->NewFloatArray(static_cast<jsize>(total));
    if(out == nullptr) return nullptr;
    env->SetFloatArrayRegion(out, 0, static_cast<jsize>(total), packed.data());
    return out;
}

JNIEXPORT jint JNICALL Java_dev_narval_runtime_NarvalRuntimeKt_nativeLedColor(
    JNIEnv*,
    jobject,
    jlong handle) {
    auto entry = find(handle);
    if(!entry) return 0;
    narval::LedColor color;
    {
        std::lock_guard lock(entry->mutex);
        color = entry->host->led_color();
    }
    return static_cast<jint>((color.red << 16) | (color.green << 8) | color.blue);
}

} // extern "C"
