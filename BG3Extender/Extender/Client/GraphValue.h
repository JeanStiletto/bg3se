#pragma once

#include <NsCore/Nullable.h>
#include <cstring>
#include <optional>
#include <type_traits>

namespace bg3se::graph {

// Noesis ValueStorageManagerImpl<T> stores values no larger than ValueStorage
// inside the slot itself. FinalStorage returns that slot's bits, not an address
// to dereference. This remains true for complex values' base/animated/coerced slots.
inline std::optional<bool> ReadNullableBoolean(void* storage)
{
    static_assert(sizeof(Noesis::Nullable<bool>) <= sizeof(storage));
    static_assert(std::is_trivially_copyable_v<Noesis::Nullable<bool>>);
    Noesis::Nullable<bool> value;
    std::memcpy(&value, &storage, sizeof(value));
    if (!value.HasValue()) return std::nullopt;
    return value.GetValueOrDefault();
}

}
