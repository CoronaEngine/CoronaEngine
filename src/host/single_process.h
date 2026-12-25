#pragma once

#include <cstdio>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <cstddef>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <sandbox.h>
#endif

namespace Corona::Host {

// Install before loading plugins, running scripts or initializing the browser.
// A standalone HTML host and the full application may both call this entry.
inline bool enforce_single_process() {
    static const bool installed = [] {
#if defined(_WIN32)
        PROCESS_MITIGATION_CHILD_PROCESS_POLICY policy{};
        policy.NoChildProcessCreation = 1;
        if (!SetProcessMitigationPolicy(ProcessChildProcessPolicy, &policy, sizeof(policy))) {
            std::fprintf(stderr, "Cannot prohibit child processes (Win32 %lu)\n", GetLastError());
            return false;
        }
        policy = {};
        return GetProcessMitigationPolicy(GetCurrentProcess(), ProcessChildProcessPolicy,
                                          &policy, sizeof(policy)) && policy.NoChildProcessCreation;
#elif defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
        // clone3 passes flags by pointer. Return ENOSYS so libc uses clone,
        // whose flags can be checked directly. Synchronize existing threads too.
#if defined(__x86_64__)
        constexpr auto arch = AUDIT_ARCH_X86_64;
#else
        constexpr auto arch = AUDIT_ARCH_AARCH64;
#endif
        constexpr auto denied = SECCOMP_RET_ERRNO | EPERM;
        sock_filter rules[] = {
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, arch, 1, 0),
            BPF_STMT(BPF_RET | BPF_K, denied),
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
#if defined(__x86_64__)
            BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, 0x40000000U, 0, 1), // x32
            BPF_STMT(BPF_RET | BPF_K, denied),
#endif
#ifdef SYS_fork
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_fork, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, denied),
#endif
#ifdef SYS_vfork
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_vfork, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, denied),
#endif
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone3, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone, 0, 3),
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0])),
            BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, CLONE_THREAD, 1, 0),
            BPF_STMT(BPF_RET | BPF_K, denied),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        };
        sock_fprog program{static_cast<unsigned short>(sizeof(rules) / sizeof(rules[0])), rules};
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||
            syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &program) != 0) {
            std::perror("Cannot prohibit child processes");
            return false;
        }
        return true;
#elif defined(__APPLE__)
        char* error = nullptr;
        const int result = sandbox_init("(version 1)(allow default)(deny process-fork)", 0, &error);
        if (error) {
            std::fprintf(stderr, "%s\n", error);
            sandbox_free_error(error);
        }
        return result == 0;
#else
        return false;
#endif
    }();
    if (!installed) std::fprintf(stderr, "Single-process policy unavailable. Aborting startup.\n");
    return installed;
}

}  // namespace Corona::Host
