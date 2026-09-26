#include <Extender/Client/Speech.h>

/// <lua_module>Speech</lua_module>
BEGIN_NS(ecl::lua::speech)

bool Speak(StringView text, std::optional<bool> interrupt)
{
    return bg3se::speech::Speak(std::string_view(text.data(), text.length()), interrupt.value_or(true));
}

void Stop() { bg3se::speech::Stop(); }
void Refresh() { bg3se::speech::Refresh(); }

std::tuple<STDString, STDString, STDString, int64_t> GetStatus()
{
    auto status = bg3se::speech::GetStatus();
    return {STDString(status.State.c_str()), STDString(status.Backend.c_str()),
        STDString(status.Error.c_str()), static_cast<int64_t>(status.Pending)};
}

void RegisterSpeechLib()
{
    DECLARE_MODULE(Speech, Client)
    BEGIN_MODULE()
    MODULE_FUNCTION(Speak)
    MODULE_FUNCTION(Stop)
    MODULE_FUNCTION(Refresh)
    MODULE_FUNCTION(GetStatus)
    END_MODULE()
}

END_NS()
