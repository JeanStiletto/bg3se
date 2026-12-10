#include <Extender/ScriptExtender.h>
#include <GameDefinitions/Input.h>
#include <Extender/Client/GraphInput.h>

/// <lua_module>Input</lua_module>
BEGIN_NS(ecl::lua::input)

void InjectKeyEvent(Uint32 type, Uint8 state, SDLScanCode key, std::optional<SDLKeyModifier> modifiers)
{
    SDL_Event evt;
    memset(&evt, 0, sizeof(evt));

    evt.type = type;
    evt.key.timestamp = SDL_GetTicks();
    evt.key.windowID = 0;
    evt.key.state = state;
    evt.key.repeat = 0;
    evt.key.keysym.scancode = (SDL_Scancode)key;
    evt.key.keysym.sym = SDL_SCANCODE_TO_KEYCODE((SDL_Scancode)key);
    evt.key.keysym.mod = modifiers ? (Uint16)*modifiers : 0;

    gExtender->GetClient().GetSDL().InjectEvent(evt);
}

void InjectKeyPress(SDLScanCode key, std::optional<SDLKeyModifier> modifiers)
{
    InjectKeyEvent(SDL_KEYDOWN, SDL_PRESSED, key, modifiers);
    InjectKeyEvent(SDL_KEYUP, SDL_RELEASED, key, modifiers);
}

void InjectKeyDown(SDLScanCode key, std::optional<SDLKeyModifier> modifiers)
{
    InjectKeyEvent(SDL_KEYDOWN, SDL_PRESSED, key, modifiers);
}

void InjectKeyUp(SDLScanCode key, std::optional<SDLKeyModifier> modifiers)
{
    InjectKeyEvent(SDL_KEYUP, SDL_RELEASED, key, modifiers);
}

// A raw input change through the game's own injection queue (InputManager.InputInjects): the
// game processes it as the device input itself, binding it to events such as Action1 for the
// left mouse button (raw "left2"). Device: 0 keyboard, 1 mouse (EInputDeviceId).
bool InjectRawInput(InputRawType input, bool pressed, std::optional<int> device)
{
    auto manager = *GetStaticSymbols().ls__gInputManager;
    if (!manager) return false;
    bg3se::input::InjectInputData inject{};
    inject.Input.InputId = input;
    inject.Input.DeviceId = (bg3se::input::InputDeviceId)device.value_or((int)bg3se::input::EInputDeviceId::Mouse);
    inject.Value.Value = pressed ? 1.0f : 0.0f;
    inject.Value.Value2 = 0.0f;
    inject.Value.State = pressed ? InputState::Pressed : InputState::Released;
    inject.InjectRawInput = true;
    inject.Debug = false;
    manager->InputInjects.push_back(inject);
    return true;
}

// The game's dispatch of fired input events (ls::InputManager): its raw input handler calls it
// once a key's binding has matched, with a range of FireEventDescs, and gets back which listener
// took the event.
struct InputDispatchRange
{
    bg3se::input::FireEventDesc* Begin;
    bg3se::input::FireEventDesc* End;
};

struct InputDispatchResult
{
    bg3se::input::FireEventDesc Fired;
    bool Handled;
    void* Listener;
};

static_assert(sizeof(bg3se::input::FireEventDesc) == 0x38);
static_assert(offsetof(InputDispatchResult, Handled) == 0x38 && offsetof(InputDispatchResult, Listener) == 0x40);

using InputDispatchProc = InputDispatchResult* (bg3se::input::InputManager* self, InputDispatchResult* result,
    InputDispatchRange* range, bool debug);

// The raw input a local player's binding of an event has on a device (InputScheme.InputBindings):
// the same device first, then the other of keyboard and mouse, which share one player; a binding
// without modifiers before one with them. None when the event has no binding there.
std::optional<InputRawType> BoundInput(bg3se::input::InputManager* manager, int eventId, uint8_t playerIndex,
    bg3se::input::InputDeviceId deviceId)
{
    // Walked rather than looked up: a lookup divides by the bucket count, an empty table has none.
    auto& byEvent = manager->InputScheme.InputBindings[playerIndex];
    bg3se::LegacyArray<bg3se::input::InputBinding>* bindings{ nullptr };
    for (auto it = byEvent.begin(); it != byEvent.end(); ++it) {
        if (it.Key() == (bg3se::input::InputEventId)eventId) { bindings = &it.Value(); break; }
    }
    if (!bindings) return {};
    auto keyboardOrMouse = [](bg3se::input::InputDeviceId id) {
        return id == (bg3se::input::InputDeviceId)bg3se::input::EInputDeviceId::Key
            || id == (bg3se::input::InputDeviceId)bg3se::input::EInputDeviceId::Mouse;
    };
    std::optional<InputRawType> best;
    int bestRank = 0;
    for (auto const& binding : *bindings) {
        // A slot the table keeps free is -1 on -1.
        if (binding.InputId == (InputRawType)0xffff) continue;
        int rank = 0;
        if (binding.DeviceId == deviceId) rank = 4;
        else if (keyboardOrMouse(binding.DeviceId) && keyboardOrMouse(deviceId)) rank = 2;
        if (rank == 0) continue;
        if ((uint32_t)binding.Modifiers == 0) rank += 1;
        if (rank > bestRank) { bestRank = rank; best = binding.InputId; }
    }
    return best;
}

// A listener named by where its class's vtable lies in the game's executable ("exe+0x4a1b2c8"),
// the same in every run of one game build, so the listener that took a click can be compared
// across sessions; "nobody" when there is none.
STDString ListenerName(void const* listener)
{
    if (!listener) return "nobody";
    auto vtable = *static_cast<uintptr_t const*>(listener);
    auto exe = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    char name[32];
    snprintf(name, sizeof(name), "exe+0x%llx", (unsigned long long)(vtable - exe));
    return name;
}

// Fires an input event by its InputDefinitions name ("ContextMenu") for a local player, as the
// game does once a key bound to it is pressed or released. No raw input is made: an injected key
// or click is dropped while its device belongs to no player (after the pad, the keyboard and
// mouse do not), before any binding is looked at. device says where the event came from, which
// decides the mode that accepts it: the mouse (1, the default) on the keyboard.
// Returns whether it was dispatched, and what was found on the way: "no dispatch" (the mapping
// failed), "no event" (no such name, with the menu events there are), or the event's id, Type and
// Flags and whether a listener held it. Whether a listener acted shows only in what the game does:
// the dispatch result's flag read false while ContextMenu opened its menu (2026-12-04). So the
// detail also says what the dispatch answered and which listener it names (ListenerName), and the
// player's device as the input manager keeps it (PlayerDevices, PlayerDeviceIDs) with
// ControllerAllowKeyboardMouseInput: a keyboard or mouse event in controller mode is dropped
// unless that is set. Every left click of one session went unanswered while the game's preview
// said yes, and the detail had no way to tell where they went (2026-12-10).
UserReturn FireInputEvent(lua_State* L, FixedString name, bool pressed, std::optional<int> player, std::optional<int> device)
{
    if (!bg3se::graph::InClientUpdate) {
        luaL_error(L, "Ext.Input.FireInputEvent requires the client update callback");
    }

    auto manager = *GetStaticSymbols().ls__gInputManager;
    auto dispatch = (InputDispatchProc*)GetStaticSymbols().ls__InputManager__DispatchEvent;
    if (!manager || !dispatch) {
        lua::push(L, false);
        lua::push(L, "no dispatch");
        return 2;
    }

    bg3se::input::InputEventDesc* desc{ nullptr };
    for (auto it = manager->InputDefinitions.begin(); it != manager->InputDefinitions.end(); ++it) {
        auto const& eventName = it.Value().EventName;
        if (std::string_view(eventName.data(), eventName.size()) == name.GetStringView()) {
            desc = &it.Value();
            break;
        }
    }
    if (!desc) {
        // The names the game has that a menu action could go by, so a wrong name says the right one.
        STDString menuEvents{ "no event; menu events:" };
        for (auto it = manager->InputDefinitions.begin(); it != manager->InputDefinitions.end(); ++it) {
            std::string_view eventName(it.Value().EventName.data(), it.Value().EventName.size());
            if (eventName.find("Menu") != std::string_view::npos) {
                menuEvents += " ";
                menuEvents += STDString(eventName);
            }
        }
        lua::push(L, false);
        lua::push(L, menuEvents);
        return 2;
    }

    if (player.value_or(0) < 0 || player.value_or(0) >= (int)bg3se::input::NumPlayers) {
        luaL_error(L, "Ext.Input.FireInputEvent: no local player %d", player.value_or(0));
    }
    auto playerIndex = (uint8_t)player.value_or(0);
    auto deviceId = (bg3se::input::InputDeviceId)device.value_or((int)bg3se::input::EInputDeviceId::Mouse);
    bg3se::input::InputValue on{ 1.0f, 0.0f, InputState::Pressed };
    bg3se::input::InputValue off{ 0.0f, 0.0f, InputState::Released };

    bg3se::input::FireEventDesc fire{};
    fire.EventDesc = desc;
    fire.PlayerIndex = playerIndex;
    fire.Event.EventId = desc->EventID;
    fire.Event.DeviceId = deviceId;
    fire.Event.InputPlayerIndex = playerIndex;
    fire.Event.Type = pressed ? InputType::Press : InputType::Release;
    fire.Event.OldValue = pressed ? off : on;
    fire.Event.NewValue = pressed ? on : off;
    fire.Event.WasPreferred = false;
    fire.DeviceId = deviceId;
    // The raw input is the one the player's own binding of this event has on that device (Action1:
    // the left mouse button, ContextMenu: the right one), as the raw handler passes the input it
    // matched. A binding without modifiers is preferred; with none found the old default stays.
    auto boundInput = BoundInput(manager, desc->EventID, playerIndex, deviceId);
    fire.InputId = boundInput ? *boundInput
        : (deviceId == (bg3se::input::InputDeviceId)bg3se::input::EInputDeviceId::Mouse
            ? InputRawType::right2 : InputRawType::enter);

    auto holder = desc->EventListeners[playerIndex];
    bool held = holder != nullptr;
    auto holderName = ListenerName(holder);
    InputDispatchRange range{ &fire, &fire + 1 };
    InputDispatchResult result{};
    dispatch(manager, &result, &range, false);

    // As the raw input handler does after it: the listener that took a press holds the event
    // (the event's slot for the player), so the release reaches it.
    if (result.Handled && result.Listener && result.Fired.EventDesc
        && (result.Fired.Event.NewValue.State == InputState::Pressed
            || (result.Fired.Event.Type == InputType::ValueChange && result.Fired.Event.NewValue.Value2 > 0.0f))) {
        result.Fired.EventDesc->EventListeners[result.Fired.PlayerIndex] = result.Listener;
    }
    char detail[384];
    snprintf(detail, sizeof(detail),
        "id=%d type=0x%x flags=0x%x held=%s%s input=%d%s handled=%s by=%s device=%d/%d kbm-in-pad=%s",
        desc->EventID, (unsigned)desc->Type, desc->Flags, held ? "yes by " : "no", held ? holderName.c_str() : "",
        (int)fire.InputId, boundInput ? "" : " (default)", result.Handled ? "yes" : "no",
        ListenerName(result.Listener).c_str(), manager->PlayerDevices[playerIndex],
        (int)manager->PlayerDeviceIDs[playerIndex], manager->ControllerAllowKeyboardMouseInput ? "yes" : "no");
    lua::push(L, true);
    lua::push(L, detail);
    return 2;
}

bg3se::input::InputManager* GetInputManager()
{
    return *GetStaticSymbols().ls__gInputManager;
}


void RegisterInputLib()
{
    DECLARE_MODULE(Input, Client)
    BEGIN_MODULE()
    MODULE_FUNCTION(InjectKeyPress)
    MODULE_FUNCTION(InjectKeyDown)
    MODULE_FUNCTION(InjectKeyUp)
    MODULE_FUNCTION(InjectRawInput)
    MODULE_FUNCTION(FireInputEvent)
    MODULE_FUNCTION(GetInputManager)
    END_MODULE()
}

END_NS()
