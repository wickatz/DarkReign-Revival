#pragma once
// Calls through the reconstructed method tables. The original code calls some
// methods with a slightly different type than they have, such as ignoring the
// result or passing a plain 0 for a pointer. Native machines accept that, but
// WebAssembly stops the program, so there each call is converted.

#include <cstdint>

#ifdef __EMSCRIPTEN__
#include <type_traits>
#include <unordered_map>
#include <utility>
#endif

namespace dk::method_table {

#ifdef __EMSCRIPTEN__

using Adapter = std::uint64_t (*)(std::uintptr_t function, const std::uint64_t* arguments);
inline std::unordered_map<std::uintptr_t, Adapter> adapters; // The menus run on one thread.

template<class T> std::uint64_t Pack(T value) {
    static_assert(!std::is_floating_point_v<T>);
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<std::uint64_t>(value);
    else if constexpr (std::is_null_pointer_v<T>) return 0;
    else return static_cast<std::uint64_t>(value);
}

template<class T> T Unpack(std::uint64_t value) {
    static_assert(!std::is_floating_point_v<T>);
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(value);
    else return static_cast<T>(value);
}

template<class Result, class... Args>
std::uintptr_t Address(Result (*function)(Args...)) {
    const auto address = reinterpret_cast<std::uintptr_t>(function);
    adapters[address] = [](std::uintptr_t target, const std::uint64_t* arguments) {
        return [&]<std::size_t... I>(std::index_sequence<I...>) -> std::uint64_t {
            const auto call = reinterpret_cast<Result (*)(Args...)>(target);
            if constexpr (std::is_void_v<Result>) return call(Unpack<Args>(arguments[I])...), 0;
            else return Pack(call(Unpack<Args>(arguments[I])...));
        }(std::index_sequence_for<Args...>{});
    };
    return address;
}

inline std::uintptr_t Address(std::nullptr_t) { return 0; }

template<class Function> class Method;

template<class Result, class... Args>
class Method<Result (*)(Args...)> {
public:
    Method() = default;
    explicit Method(std::uintptr_t address) : address_(address) {}
    explicit operator bool() const { return address_ != 0; }
    Result operator()(Args... args) const {
        const auto adapter = adapters.find(address_);
        if (adapter == adapters.end()) return reinterpret_cast<Result (*)(Args...)>(address_)(args...);
        const std::uint64_t arguments[16]{Pack(args)...}; // Missing arguments read as zero.
        const auto result = adapter->second(address_, arguments);
        if constexpr (!std::is_void_v<Result>) return Unpack<Result>(result);
    }

private:
    std::uintptr_t address_{};
};

#else

template<class Function> std::uintptr_t Address(Function function) { return reinterpret_cast<std::uintptr_t>(function); }
template<class Function> using Method = Function;

#endif

// The method at a table entry.
template<class Function> Method<Function> Get(std::uintptr_t entry) {
#ifdef __EMSCRIPTEN__
    return Method<Function>(entry);
#else
    return reinterpret_cast<Function>(entry);
#endif
}

} // namespace dk::method_table
