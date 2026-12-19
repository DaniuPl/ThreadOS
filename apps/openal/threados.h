/* OpenAL Soft's backend for ThreadOS's sound stream (apps/openal).
   The Makefile puts it in alc/backends/ next to the others, and
   apps/openal/patches names it in OpenAL Soft's build and its list. */

#ifndef BACKENDS_THREADOS_H
#define BACKENDS_THREADOS_H

#include "base.h"

struct ThreadOSBackendFactory final : BackendFactory {
    auto init() -> bool final;

    auto querySupport(BackendType type) -> bool final;

    auto enumerate(BackendType type) -> std::vector<std::string> final;

    auto createBackend(gsl::not_null<DeviceBase*> device, BackendType type) -> BackendPtr final;

    static auto getFactory() -> BackendFactory&;
};

#endif /* BACKENDS_THREADOS_H */
