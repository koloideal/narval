#pragma once

#include <narval/memory/handle_table.h>
#include <cstdint>
#include <narval/api/api_dispatcher.h>
#include <narval/memory/guest_heap.h>

namespace narval {

class LibcService {
public:
    explicit LibcService(GuestHeap& heap, HandleTable* handles = nullptr);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

private:
    Result<void> malloc(ApiInvocation& invocation);
    Result<void> calloc(ApiInvocation& invocation);
    Result<void> realloc(ApiInvocation& invocation);
    Result<void> free(ApiInvocation& invocation);
    Result<void> memset(ApiInvocation& invocation);
    Result<void> memcpy(ApiInvocation& invocation);
    Result<void> memmove(ApiInvocation& invocation);
    Result<void> memcmp(ApiInvocation& invocation);
    Result<void> memchr(ApiInvocation& invocation);
    Result<void> strlen(ApiInvocation& invocation);
    Result<void> strlcpy(ApiInvocation& invocation);
    Result<void> errno_ptr(ApiInvocation& invocation);
    Result<void> strtol_impl(ApiInvocation& invocation);
    Result<void> strtoll_impl(ApiInvocation& invocation);
    Result<void> sscanf_impl(ApiInvocation& invocation);
    Result<void> abort_impl(ApiInvocation& invocation);
    Result<void> strlcat(ApiInvocation& invocation);
    Result<void> strcmp(ApiInvocation& invocation);
    Result<void> strcasecmp(ApiInvocation& invocation);
    Result<void> strncmp(ApiInvocation& invocation);
    Result<void> strcpy(ApiInvocation& invocation);
    Result<void> strncpy(ApiInvocation& invocation);
    Result<void> strcat(ApiInvocation& invocation);
    Result<void> strchr(ApiInvocation& invocation);
    Result<void> strcspn(ApiInvocation& invocation);
    Result<void> itoa(ApiInvocation& invocation);
    Result<void> strrchr(ApiInvocation& invocation);
    Result<void> strstr(ApiInvocation& invocation);
    Result<void> strdup(ApiInvocation& invocation);
    Result<void> atoi(ApiInvocation& invocation);
    Result<void> abs(ApiInvocation& invocation);
    Result<void> rand(ApiInvocation& invocation);
    Result<void> srand_impl(ApiInvocation& invocation);
    Result<void> snprintf(ApiInvocation& invocation);
    Result<void> vsnprintf(ApiInvocation& invocation);
    Result<void> snprintf_common(ApiInvocation& invocation, bool va_list_form);
    Result<void> printf_impl(ApiInvocation& invocation);
    Result<void> puts_impl(ApiInvocation& invocation);
    Result<void> putchar_impl(ApiInvocation& invocation);
    Result<void> getchar_impl(ApiInvocation& invocation);
    Result<void> fflush_impl(ApiInvocation& invocation);
    Result<void> strtof_impl(ApiInvocation& invocation);
    Result<void> strtod_impl(ApiInvocation& invocation);
    Result<void> aeabi_uldivmod(ApiInvocation& invocation);
    Result<void> aeabi_ldivmod(ApiInvocation& invocation);
    Result<void> aeabi_uidivmod(ApiInvocation& invocation);
    Result<void> aeabi_idivmod(ApiInvocation& invocation);
    Result<void> aeabi_i2d(ApiInvocation& invocation);
    Result<void> aeabi_ui2d(ApiInvocation& invocation);
    Result<void> aeabi_l2d(ApiInvocation& invocation);
    Result<void> aeabi_ul2d(ApiInvocation& invocation);
    Result<void> aeabi_f2d(ApiInvocation& invocation);
    Result<void> aeabi_d2iz(ApiInvocation& invocation);
    Result<void> aeabi_d2uiz(ApiInvocation& invocation);
    Result<void> aeabi_d2f(ApiInvocation& invocation);

    GuestHeap* heap_;
    HandleTable* handles_ = nullptr;
    std::uint32_t errno_cell_ = 0;
    std::uint32_t random_state_ = 0x6d2b79f5u;
};

} // namespace narval
