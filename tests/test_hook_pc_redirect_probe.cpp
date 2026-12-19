// Probe (not a regression test): does uc_reg_write(pc) inside UC_HOOK_CODE
// redirect execution cleanly, or do remaining TB instructions execute past
// the redirect? The answer gates the in-hook api dispatch design: if pc
// writes win, non-blocking api calls can complete inside the hook with no
// emu_stop/start cycle at all.
#include <gtest/gtest.h>
#include <unicorn/unicorn.h>
#include <cstdint>

namespace {

struct ProbeState {
    int hits = 0;
    bool redirected = false;
};

void probe_hook(uc_engine* uc, uint64_t address, uint32_t, void* user) {
    auto* state = static_cast<ProbeState*>(user);
    ++state->hits;
    if(state->hits <= 12) fprintf(stderr, "[probe-hit] pc=0x%llx\n", static_cast<unsigned long long>(address));
    if(address == 0x1010 && !state->redirected) {
        std::uint32_t lr = 0;
        uc_reg_read(uc, UC_ARM_REG_LR, &lr);
        std::uint32_t target = lr | 1u;
        uc_reg_write(uc, UC_ARM_REG_PC, &target);
        std::uint32_t r0 = 42;
        uc_reg_write(uc, UC_ARM_REG_R0, &r0);
        state->redirected = true;
    }
}

TEST(HookPcRedirectProbe, PcWriteInsideHookWinsOverRemainingTbInstructions) {
    uc_engine* uc = nullptr;
    ASSERT_EQ(uc_open(UC_ARCH_ARM, static_cast<uc_mode>(UC_MODE_THUMB | UC_MODE_MCLASS), &uc), UC_ERR_OK);
    ASSERT_EQ(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_M4), UC_ERR_OK);
    ASSERT_EQ(uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL), UC_ERR_OK);
    ASSERT_EQ(uc_mem_map(uc, 0x2000, 0x1000, UC_PROT_ALL), UC_ERR_OK);

    // 0x1000 movs r0,#0 ; bl 0x1010 ; nop-loop at 0x1006.
    // thunk at 0x1010: movs r0,#99 ; bx lr — the clobber test: if execution
    // continues inside the thunk TB past the redirect, r0 ends up 99.
    unsigned char code[] = {
        0x00, 0x20,             // 1000 movs r0, #0
        0x00, 0xf0, 0x05, 0xf8, // 1002 bl 0x1010
        0x00, 0xbf,             // 1006 nop
        0xfd, 0xe7,             // 1008 b 0x1006
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x63, 0x20,             // 1010 movs r0, #99
        0x70, 0x47,             // 1012 bx lr
    };
    ASSERT_EQ(uc_mem_write(uc, 0x1000, code, sizeof(code)), UC_ERR_OK);

    std::uint32_t sp = 0x2800;
    uc_reg_write(uc, UC_ARM_REG_SP, &sp);
    std::uint32_t pc = 0x1000;
    uc_reg_write(uc, UC_ARM_REG_PC, &pc);

    ProbeState state;
    uc_hook hook = 0;
    ASSERT_EQ(uc_hook_add(uc, &hook, UC_HOOK_CODE, reinterpret_cast<void*>(&probe_hook), &state, 1, 0), UC_ERR_OK);

    uc_err err = uc_emu_start(uc, 0x1000 | 1u, 0, 0, 300);
    std::uint32_t r0 = 0, finalpc = 0;
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    uc_reg_read(uc, UC_ARM_REG_PC, &finalpc);
    fprintf(stderr, "[probe] err=%d r0=%u finalpc=0x%x hits=%d redirected=%d\n",
        static_cast<int>(err), r0, finalpc, state.hits, static_cast<int>(state.redirected));

    if(!state.redirected) {
        fprintf(stderr, "[probe] bl never reached the thunk — encoding wrong, fix probe\n");
        GTEST_SKIP() << "probe encoding did not reach thunk";
    }
    EXPECT_EQ(r0, 42u) << "r0=99 means thunk instructions executed past the redirect — pc writes lose";
    uc_close(uc);
}

} // namespace
