#pragma once
// OS CSPRNG helper for mod-twow-proximity-voice (C++14-clean).
//
// Windows: BCryptGenRandom (CNG, bcrypt.lib) -- fails closed on CNG error.
// POSIX:   /dev/urandom -- fails closed if open/read fails.
//
// Never falls back to non-CSPRNG PRNG or clock-derived entropy.

#include <cstddef>
#include <cstdint>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <bcrypt.h>
#  ifdef _MSC_VER
#    pragma comment(lib, "bcrypt.lib")
#  endif
#else
#  include <errno.h>
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace twow_voice {
namespace os_random {

inline bool FillBytes(std::uint8_t* out, std::size_t len) {
    if (len == 0) {
        return true;
    }
    if (out == nullptr) {
        return false;
    }
#ifdef _WIN32
    std::size_t offset = 0;
    while (offset < len) {
        const std::size_t remaining = len - offset;
        const ULONG chunk = (remaining > 0x7FFFFFFFu)
            ? static_cast<ULONG>(0x7FFFFFFFu)
            : static_cast<ULONG>(remaining);
        const NTSTATUS st = BCryptGenRandom(
            nullptr,
            reinterpret_cast<PUCHAR>(out + offset),
            chunk,
            BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (!BCRYPT_SUCCESS(st)) {
            for (std::size_t i = 0; i < len; ++i) {
                out[i] = 0;
            }
            return false;
        }
        offset += static_cast<std::size_t>(chunk);
    }
    return true;
#else
    int fd = -1;
    for (;;) {
        fd = open("/dev/urandom", O_RDONLY
#ifdef O_CLOEXEC
                  | O_CLOEXEC
#endif
        );
        if (fd >= 0) {
            break;
        }
        if (errno != EINTR) {
            for (std::size_t i = 0; i < len; ++i) {
                out[i] = 0;
            }
            return false;
        }
    }
    std::size_t offset = 0;
    bool ok = true;
    while (offset < len) {
        const ssize_t n = read(fd, out + offset, len - offset);
        if (n > 0) {
            offset += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        ok = false;
        break;
    }
    close(fd);
    if (!ok) {
        for (std::size_t i = 0; i < len; ++i) {
            out[i] = 0;
        }
    }
    return ok;
#endif
}

inline void SecureZero(void* ptr, std::size_t len) {
    if (ptr == nullptr || len == 0) {
        return;
    }
    volatile std::uint8_t* p = reinterpret_cast<volatile std::uint8_t*>(ptr);
    while (len > 0) {
        *p++ = 0;
        --len;
    }
}

} // namespace os_random
} // namespace twow_voice
