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
        || !tile) { lua::push(L,nullptr); lua::push(L,STDString("no navigation tile")); return 2; }
    if(tile->Flags.IsBlocker() || tile->Flags.IsObstacle()) {
        lua::push(L,nullptr); lua::push(L,STDString("blocked navigation tile"));
        lua::push(L,(uint64_t)tile->Flags.Flags); return 3;
    }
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
// Prepare a world target through vanilla task priority functions, then use the
// controller's native task installation routine. Its next normal update calls
// Enter/Update on the selected task. No OS pointer, synthetic click or placement.
std::tuple<bool,STDString> ActAt(lua_State* L,EntityHandle actor,glm::vec3 point,std::optional<EntityHandle> target,bool moveOnly,std::optional<bool> examine) {
    graph::RequireUpdate(L);
    auto helpers=&State::FromLua(L)->GetEntitySystemHelpers();
    auto character=helpers->GetComponent<ecl::Character>(actor);
    auto refused=[](char const* reason)->std::tuple<bool,STDString> {
        WARN("[world-action] rejected: %s",reason); return {false,STDString(reason)};
    };
    if(!character) return refused("no client character");
    if(!helpers->GetComponent<ClientControlComponent>(actor)) return refused("character is not controlled");
    if(!character->InputController) return refused("no input controller");
    if(!character->InputController->IsActive()) return refused("input controller inactive");
    if(!CanOwnInput()) return refused("keyboard input unavailable");
    if(!std::isfinite(point.x)||!std::isfinite(point.y)||!std::isfinite(point.z)) return refused("invalid position");
    auto controller=character->InputController;
    if(moveOnly && controller->PreviewTask && controller->PreviewTask->TaskType==CharacterTaskType::Spell) return refused("spell preview owns movement");
    if(examine.value_or(false)) return refused("examination action unavailable");
    auto manager=input::GetInputManager(); // ClientInput library's input manager
    auto picking=ui::GetPickingHelper(L,1);
    if(!manager) return refused("no input manager");
    if(!picking) return refused("no picking helper for player 1");
    if(!picking->Activated) return refused("picking helper inactive");
    if(manager->CurrentRemap.InputRemapListener) return refused("input remapping active");
    WARN("[world-action] prepare native task player=%u owner=%u move=%d target=%d pos=%.3f,%.3f,%.3f controllerFlags=%u preview=%d running=%d",
        (unsigned)picking->PlayerId,(unsigned)character->OwnerUserID.Id,
        (int)moveOnly,(int)target.has_value(),point.x,point.y,point.z,(unsigned)controller->Flags,
        controller->PreviewTask?(int)controller->PreviewTask->TaskType:-1,
        controller->RunningTask?(int)controller->RunningTask->TaskType:-1);
    auto inner=picking->Inner; auto selection=picking->Selection; auto override=picking->TargetOverride;
    struct Restore {
        PlayerPickingHelper* Helper; PlayerPickingHelperInner Inner;
        std::optional<PlayerPickingInRangeEntity> Selection; std::optional<glm::vec3> Override;
        ~Restore() { Helper->Inner=Inner; Helper->Selection=Selection; Helper->TargetOverride=Override; }
    } restore{picking,inner,selection,override};
    // Preserve game-owned picking validity metadata. Clear the former hit
    // identities, then replace the positions and target for this callback.
    picking->Inner.Inner={}; picking->Inner.PlaceableObject={}; picking->Inner.PlaceableEntity={};
    picking->Inner.Position=point; picking->Inner.WorldPosition=point;
    picking->Inner.PlaceablePosition=point; picking->Inner.Normal={0,1,0};
    picking->Inner.PlaceableNormal={0,1,0}; picking->Inner.SceneryPosition=point;
    picking->Inner.SceneryNormal=picking->Inner.WorldNormal={0,1,0};
    picking->Inner.PlaceableFraction=picking->Inner.Fraction=picking->Inner.SceneryFraction=1;
    auto grid=lua::level::GetAiGrid(L); AiSubgrid* subgrid{}; AiTilePos tilePos{}; AiGridTile const* tile{};
    if(grid && grid->ToTilePos(AiGrid::ToWorldPos(point),subgrid,tilePos,tile) && tile) {
        picking->Inner.AiGridTile=tile->Flags.Flags;
        // MoveTo's target preparer checks the native valid-ground bit before
        // using Position. Derive it from this target's navigation tile, rather
        // than inheriting whether the physical pointer happened to hit ground.
        if(!tile->Flags.IsBlocker() && !tile->Flags.IsObstacle()) picking->Inner.field_154_Flags|=1;
        else picking->Inner.field_154_Flags&=~1;
    }
    picking->TargetOverride=point; picking->Selection.reset();
    if(!moveOnly && target) {
        if(!helpers->GetRawComponent(*target,ExtComponentType::Transform)) return refused("target has no transform");
        // Mirror a live pointer hover on the same target. Both hit slots carry
        // the same hit, and Flags names the hit kind. Observed on the Nautiloid:
        // item = 1 with Item, Tooltip and PlaceableEntity; corpse = 2 with only
        // DeadCharacter. In the executable, ItemUse's GetPriority requires
        // Inner[0].Item == Inner[0].Tooltip, and Dialog's GetPriority takes its
        // target from Inner[0].Tooltip alone, so living characters carry it too.
        // Their hit-kind value has not been observed and stays zero.
        PlayerPickingHelperInner2 hit{};
        hit.GameObject=*target;
        if(!helpers->GetComponent<ecl::Character>(*target)) {
            hit.Item=hit.Tooltip=*target; hit.ItemPosition=hit.TooltipPosition=point; hit.Flags=1;
            picking->Inner.PlaceableEntity=*target;
        } else if(helpers->GetRawComponent(*target,ExtComponentType::Death)) {
            hit.DeadCharacter=*target; hit.DeadCharacterPosition=point; hit.Flags=2;
        } else {
            hit.Character=hit.Tooltip=*target; hit.CharacterPosition=hit.TooltipPosition=point;
            picking->Inner.PlaceableObject=picking->Inner.PlaceableEntity=*target;
        }
        picking->Inner.Inner[0]=picking->Inner.Inner[1]=hit;
    }
    CharacterTask* chosen{};
    int priority=-1;
    for(auto task:controller->Tasks) {
        if(!task || (moveOnly && task->TaskType!=CharacterTaskType::MoveTo)
            || (task->Flags & CharacterTaskFlags::IsDummyTask)!=CharacterTaskFlags{}) continue;
        // These are the game's hover/target constructors, not a copied action
        // classifier. Item use, pickup, loot, dialog and spell retain their
        // normal priorities, target data and validation.
        auto previewPriority=task->GetPriority(-1);
        if(previewPriority<0) continue;
        auto candidate=task->GetExecutePriority(priority);
        auto executable=candidate>priority && task->CanExecute();
        WARN("[world-action] candidate type=%d previewPriority=%d executePriority=%d executable=%d",
            (int)task->TaskType,previewPriority,candidate,(int)executable);
        if(executable) { chosen=task; priority=candidate; }
    }
    if(!chosen) return refused("no executable action for target");
    auto type=chosen->TaskType;
    // Verified client vtable slot 15. SetRunningTask checks CanForceExecute and
    // the old task's exit gate, creates its replacement in Tasks, attaches the
    // chosen instance, and snapshots the start data. Do not call Enter ourselves
    // or assign RunningTask/Ready: the controller owns that lifecycle.
    auto accepted=controller->SetRunningTask(chosen,false);
    WARN("[world-action] native task type=%d priority=%d installed=%d running=%d ready=%d",
        (int)type,priority,(int)accepted,
        controller->RunningTask?(int)controller->RunningTask->TaskType:-1,
        (int)(accepted && controller->RunningTask && controller->RunningTask->IsReady()));
    return {accepted,STDString(accepted?"native task installed":"game rejected task activation")};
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
