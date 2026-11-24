#include <Extender/ScriptExtender.h>
#include <GameDefinitions/Input.h>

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
    MODULE_FUNCTION(GetInputManager)
    END_MODULE()
}

END_NS()
