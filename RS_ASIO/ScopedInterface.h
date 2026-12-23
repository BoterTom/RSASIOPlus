#pragma once
#include <memory>

// Adopt exactly one existing reference. Never AddRef on adoption.
struct ReleaseInterface {
    template<class T> void operator()(T* p) const noexcept { p->Release(); }
};
template<class T> using ScopedInterface = std::unique_ptr<T,ReleaseInterface>;
