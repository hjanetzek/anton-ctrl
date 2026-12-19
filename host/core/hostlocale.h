/*
 * hostlocale.h - numbers in the C locale, whatever the host process's is.
 *
 * libanton runs in the host's process. A host that sets its locale from the
 * environment (Qt does: setlocale(LC_ALL, "") under LC_NUMERIC=de_DE.UTF-8)
 * would make printf write "0,5" and strtod read "0.5" as 0. anton-ctrl's own
 * code formats and parses its floats without the locale (hostnumber.h), the
 * Lua is patched to (firmware-mk1/lib/lua/luaconf.h); this is the safety net
 * for the rest of the firmware's code (its printf and strtod sites):
 * setlocale() is the process's and the host's, so nothing here calls it.
 * Every thread of ours is made by hostThread, which switches it to a C
 * locale object first, and the API's entry points hold a HostCLocaleScope,
 * which puts the caller's locale back on return. uselocale() is per thread,
 * takes no lock and allocates nothing (glibc and musl; musl's printf and
 * strtod are C-numeric anyway).
 */
#pragma once

#include <functional>
#include <locale.h>
#include <thread>
#include <utility>

/* the C locale object: one for the process, never freed */
inline locale_t hostCLocale()
{
    static const locale_t c = newlocale(LC_ALL_MASK, "C", (locale_t)0);
    return c;
}

/* at the start of a thread of the library's own: C for the rest of it */
inline void hostUseCLocale()
{
    if (hostCLocale()) {
        uselocale(hostCLocale());
    }
}

/* the C locale on this thread until the end of the scope */
struct HostCLocaleScope {
    locale_t saved = (locale_t)0;
    HostCLocaleScope()
    {
        if (hostCLocale()) {
            saved = uselocale(hostCLocale());
        }
    }
    ~HostCLocaleScope()
    {
        if (saved) {
            uselocale(saved);
        }
    }
    HostCLocaleScope(const HostCLocaleScope &) = delete;
    HostCLocaleScope &operator=(const HostCLocaleScope &) = delete;
};

/* a thread of ours: std::thread(f, args...), in the C locale from its start.
 * Every thread that runs firmware or library code is made by this. */
template <class F, class... Args> std::thread hostThread(F &&f, Args &&...args)
{
    return std::thread(
        [run = std::bind(std::forward<F>(f), std::forward<Args>(args)...)]() mutable {
            hostUseCLocale();
            run();
        });
}
