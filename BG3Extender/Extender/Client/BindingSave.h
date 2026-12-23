#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace bg3se::input {
// Writes a player's binding file without the bindings the mod gave: they are taken out of their
// slots, the file is written, and they are put back. Holds no game objects, so that
// BG3Access's tests/native/binding-save-tests.cpp runs this very code against a list of its own.
//
// What counts is what the list holds, not what a call answered. The game's clearer (Patch 8,
// 0x14411eed0) refuses only an event or slot that is not there, and its setter (0x14411e850)
// has no refusal at all, so neither failure below is known to happen. The file is the player's,
// though, and a binding of ours in it would outlast the mod:
// - One is still in its slot after the clear: the file is not written, and what was taken out
//   goes back. The player's changes stay live and marked, for the next save to write.
// - One is not in its slot after it was put back: it gets another free slot, once. If that fails
//   too it is given up, and is no longer taken for the mod's should the player bind it later.
// A slot that holds something else is never written over.
//
// Slots answers for one player's lists: Mine(live), Count(live), Holds(live, slot) and
// IsFree(live, slot), for slots under Count; Clear(live, slot) and Set(live, slot), where slot
// may be Count to add one.
template <class Live>
struct BindingSaveResult
{
    bool Written{ false };
    bool Saved{ false };
    std::vector<Live> Stuck; // still in the list, so nothing was written
    std::vector<Live> Lost;  // could not be put back; no longer in live
};

template <class Live, class Slots, class Write>
BindingSaveResult<Live> SaveWithoutLiveBindings(std::vector<Live>& live, Slots& slots, int32_t maxSlots, Write&& write)
{
    struct TakenOut { std::size_t Index; int32_t Slot; };
    BindingSaveResult<Live> result;
    std::vector<TakenOut> takenOut;
    auto holds = [&](Live const& l, int32_t slot) { return slot < slots.Count(l) && slots.Holds(l, slot); };

    for (std::size_t i = 0; i < live.size();) {
        if (!slots.Mine(live[i])) { ++i; continue; }
        int32_t slot = 0;
        auto count = slots.Count(live[i]);
        while (slot < count && !slots.Holds(live[i], slot)) ++slot;
        if (slot == count) {
            // The player put another binding there in the Controls menu: theirs from now on.
            live.erase(live.begin() + i);
            continue;
        }
        slots.Clear(live[i], slot);
        takenOut.push_back({ i, slot });
        ++i;
    }

    for (auto const& taken : takenOut) {
        if (holds(live[taken.Index], taken.Slot)) result.Stuck.push_back(live[taken.Index]);
    }
    if (result.Stuck.empty()) {
        result.Written = true;
        result.Saved = write();
    }

    // Last out, first in: clearing an event's last slot shortens its list, and this way each
    // list grows back as it shrank. It also leaves the indices of live good while erasing.
    auto put = [&](Live const& l, int32_t slot) {
        if (slot < slots.Count(l) && !slots.IsFree(l, slot)) return false;
        slots.Set(l, slot);
        return holds(l, slot);
    };
    for (auto taken = takenOut.rbegin(); taken != takenOut.rend(); ++taken) {
        auto const& binding = live[taken->Index];
        if (holds(binding, taken->Slot) || put(binding, taken->Slot)) continue;
        int32_t slot = 0;
        auto count = slots.Count(binding);
        while (slot < count && (slot == taken->Slot || !slots.IsFree(binding, slot))) ++slot;
        if (slot < maxSlots && put(binding, slot)) continue;
        result.Lost.push_back(binding);
        live.erase(live.begin() + taken->Index);
    }
    return result;
}
}
