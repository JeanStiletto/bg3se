#include <Extender/Client/NavigationInput.h>
#include <Extender/Client/NavigationAudio.h>
#include <GameDefinitions/Controllers/Input.h>
#include <GameDefinitions/Input.h>
#include <GameDefinitions/Picking.h>

/// <lua_module>Navigation</lua_module>
BEGIN_NS(ecl::lua::navigation)
bool CanOwnInput() { return bg3se::navigation::GetInput().Available(); }
bool SetInputContext(lua_State* L,STDString context,Array<int> chords) {
    graph::RequireUpdate(L);
    bg3se::navigation::Input::Bindings bindings{};
    for(auto chord:chords) if(chord>=0&&chord<4096) bindings[chord]=true;
    return bg3se::navigation::GetInput().Publish(std::string(context.c_str()),bindings);
}
void ResetInput() { bg3se::navigation::GetInput().Reset(); }
UserReturn PollInput(lua_State* L) {
    graph::RequireUpdate(L); auto event=bg3se::navigation::GetInput().Poll();
    if(!event) { lua::push(L,nullptr); return 1; }
    lua::push(L,STDString(event->Context.c_str())); lua::push(L,event->Chord); lua::push(L,event->Repeat); return 3;
}
Array<int> GetHeldInput(lua_State* L) {
    graph::RequireUpdate(L); Array<int> result;
    for(auto chord:bg3se::navigation::GetInput().Held()) result.push_back(chord);
    return result;
}
void SetAudioActive(lua_State* L,bool active) {
    graph::RequireUpdate(L); bg3se::navigation::audio::Renew(active&&CanOwnInput());
}
bool PlayCue(lua_State* L,STDString bytes,float gain,float pan,float pitch) {
    graph::RequireUpdate(L); return bg3se::navigation::audio::Play(std::string_view(bytes.data(),bytes.size()),gain,pan,pitch);
}
bool SetTone(lua_State* L,int slot,float frequency,float gain,float pan) {
    graph::RequireUpdate(L); return bg3se::navigation::audio::Tone(slot,frequency,gain,pan);
}
bool SetLoopCue(lua_State* L,int slot,STDString bytes,float gain,float pan,float pitch) {
    graph::RequireUpdate(L); return bg3se::navigation::audio::Loop(slot,std::string_view(bytes.data(),bytes.size()),gain,pan,pitch);
}
void StopAudio() { bg3se::navigation::audio::Stop(); }
UserReturn GetAudioStatus(lua_State* L) {
    lua::push(L,bg3se::navigation::audio::Running()); lua::push(L,bg3se::navigation::audio::Error()); return 2;
}
// Return the game's walkable surface closest to a full 3D position. Height is
// retained by the caller; there is no highest-floor or horizontal-only fallback.
UserReturn SampleSurface(lua_State* L,glm::vec3 position) {
    graph::RequireUpdate(L); auto grid=lua::level::GetAiGrid(L);
    AiSubgrid* subgrid{}; AiTilePos tilePos{}; AiGridTile const* tile{};
    if(!grid || !grid->ToTilePos(AiGrid::ToWorldPos(position),subgrid,tilePos,tile)
        || !tile || tile->Flags.IsBlocker() || tile->Flags.IsObstacle()) { lua::push(L,nullptr); return 1; }
    position.y=subgrid->Translate.y+tile->GetLocalMaxHeight();
    lua::push(L,position);
    auto key=std::to_string(tilePos.SubgridId)+":"+std::to_string(tilePos.X)+":"+std::to_string(tilePos.Y);
    lua::push(L,STDString(key.c_str()));
    lua::push(L,tile->Flags.GetGroundSurface()); lua::push(L,tile->Flags.GetCloudSurface()); return 4;
}
Array<SurfaceTemplate*> GetSurfaceTemplates(lua_State* L) {
    graph::RequireUpdate(L); Array<SurfaceTemplate*> result;
    auto bank=GetStaticSymbols().GetGlobalTemplateBank();
    if(bank) for(auto const& entry:bank->Templates) {
        auto tmpl=entry.Value;
        if(tmpl && tmpl->GetTemplateType()==GFS.strsurface) result.push_back(static_cast<SurfaceTemplate*>(tmpl));
    }
    return result;
}
// Scope the picking target around the game's existing input controller callback.
// The controller selects its own task (movement, interaction, attack or aimed
// spell) and performs the normal validation/resource checks. No Osiris placement.
bool ActAt(lua_State* L,EntityHandle actor,glm::vec3 point,std::optional<EntityHandle> target,bool moveOnly,std::optional<bool> examine) {
    graph::RequireUpdate(L);
    auto helpers=State::FromLua(L)->GetEntitySystemHelpers();
    auto character=helpers->GetComponent<ecl::Character>(actor);
    if(!character || !helpers->GetComponent<ClientControlComponent>(actor)
        || !character->InputController || !character->InputController->IsActive()
        || !CanOwnInput() || !std::isfinite(point.x)||!std::isfinite(point.y)||!std::isfinite(point.z)) return false;
    auto controller=character->InputController;
    if(moveOnly && controller->PreviewTask && controller->PreviewTask->TaskType==CharacterTaskType::Spell) return false;
    auto manager=input::GetInputManager(); // ClientInput library's input manager
    auto picking=ui::GetPickingHelper(1);
    if(!manager || !picking || !picking->Activated || manager->CurrentRemap.InputRemapListener) return false;
    bg3se::input::InputEventDesc const* interact{};
    for(auto const& entry:manager->InputDefinitions) {
        if(std::string_view(entry.Value.EventName)==(examine.value_or(false)?"Examine":"Interact")) { interact=&entry.Value; break; }
    }
    if(!interact) return false;
    auto inner=picking->Inner; auto selection=picking->Selection; auto override=picking->TargetOverride;
    struct Restore {
        PlayerPickingHelper* Helper; PlayerPickingHelperInner Inner;
        std::optional<PlayerPickingInRangeEntity> Selection; std::optional<glm::vec3> Override;
        ~Restore() { Helper->Inner=Inner; Helper->Selection=Selection; Helper->TargetOverride=Override; }
    } restore{picking,inner,selection,override};
    picking->Inner={}; picking->Inner.Position=point; picking->Inner.WorldPosition=point;
    picking->Inner.PlaceablePosition=point; picking->Inner.Normal={0,1,0};
    picking->Inner.PlaceableNormal={0,1,0}; picking->Inner.SceneryPosition=point;
    picking->Inner.SceneryNormal=picking->Inner.WorldNormal={0,1,0};
    picking->Inner.PlaceableFraction=picking->Inner.Fraction=picking->Inner.SceneryFraction=1;
    auto grid=lua::level::GetAiGrid(L); AiSubgrid* subgrid{}; AiTilePos tilePos{}; AiGridTile const* tile{};
    if(grid && grid->ToTilePos(AiGrid::ToWorldPos(point),subgrid,tilePos,tile) && tile)
        picking->Inner.AiGridTile=tile->Flags.Flags;
    picking->TargetOverride=point; picking->Selection.reset();
    if(!moveOnly && target) {
        if(!helpers->GetRawComponent(*target,ExtComponentType::Transform)) return false;
        auto& hit=picking->Inner.Inner[0]; hit.GameObject=*target;
        hit.CharacterPosition=hit.ItemPosition=hit.DeadCharacterPosition=point;
        if(helpers->GetComponent<ecl::Character>(*target)) hit.Character=*target; else hit.Item=*target;
        picking->Inner.PlaceableObject=picking->Inner.PlaceableEntity=*target;
    }
    bg3se::input::InputEvent event{}; event.EventId=interact->EventID;
    event.DeviceId=1; event.InputPlayerIndex=0; event.WasPreferred=true;
    event.Type=bg3se::InputType::Press; event.NewValue.Value=1; event.NewValue.State=InputState::Pressed;
    uint16_t result{}; controller->OnInputEvent(result,event);
    event.Type=bg3se::InputType::Release; event.OldValue=event.NewValue;
    event.NewValue={}; event.NewValue.State=InputState::Released;
    uint16_t released{}; controller->OnInputEvent(released,event);
    return result!=0 || released!=0;
}
void RegisterNavigationLib() {
    DECLARE_MODULE(Navigation,Client)
    BEGIN_MODULE()
    MODULE_FUNCTION(CanOwnInput)
    MODULE_FUNCTION(SetInputContext)
    MODULE_FUNCTION(ResetInput)
    MODULE_FUNCTION(PollInput)
    MODULE_FUNCTION(GetHeldInput)
    MODULE_FUNCTION(SetAudioActive)
    MODULE_FUNCTION(PlayCue)
    MODULE_FUNCTION(SetTone)
    MODULE_FUNCTION(SetLoopCue)
    MODULE_FUNCTION(StopAudio)
    MODULE_FUNCTION(GetAudioStatus)
    MODULE_FUNCTION(SampleSurface)
    MODULE_FUNCTION(GetSurfaceTemplates)
    MODULE_FUNCTION(ActAt)
    END_MODULE()
}
END_NS()
