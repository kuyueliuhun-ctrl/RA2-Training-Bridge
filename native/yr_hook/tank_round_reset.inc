// Controller-only edge into the reset triggers of the dedicated 4v4 map.
// Opcode 34: entity = current bridge match, p1 = clear/spawn/commit, p2 = next seed (spawn only).
static constexpr long kTankRoundResetOpcode = 34;
enum class TankRoundPhase { Idle, Clearing, Spawning, Commit };
static TankRoundPhase g_tankRoundPhase = TankRoundPhase::Idle;
static long g_tankResetFromMatch = -1;

static long TankRoundResetCommand(long match, long phase, long seed)
{
    auto* const sc = ScenarioClass::Instance;
    if (!sc)
        return -1;
    // The original local-variable setter indexes 41-byte records from 0x248A.
    // The YRpp header's ScenarioClass layout can vary between local versions.
    auto const* vars = reinterpret_cast<Variable const*>(reinterpret_cast<char const*>(sc) + 0x248Au);
    static_assert(sizeof(Variable) == 41 && offsetof(Variable, Value) == 40);
    if (!g_tankRoundReset || !SessionClass::IsCampaign() || _stricmp(sc->FileName, "TANKDRILL.MAP") != 0)
        return -1;
    if (phase == 0) {
        // Variable editor labels can be discarded at runtime. Verify that the
        // dedicated map's two trigger objects and their expected actions loaded.
        auto const* clear = TriggerTypeClass::Find("01001200");
        auto const* spawn = TriggerTypeClass::Find("01001201");
        if (!clear || !spawn || !clear->HasLocalSetOrClearedEvent(90) || !spawn->HasLocalSetOrClearedEvent(91)
            || !clear->FirstAction || clear->FirstAction->ActionKind != TriggerAction::DestroyAllLandUnits
            || !spawn->FirstAction || spawn->FirstAction->ActionKind != TriggerAction::ReinforcementByChrono) {
            LogFmt("tank-round-reset: dedicated map triggers did not load (clear=%p spawn=%p)", clear, spawn);
            FlushLog();
            return -1;
        }
    }
    if (match != g_ctrl->matchId || phase < 0 || phase > 2 || seed < 0)
        return -5;
    if (g_tankResetFromMatch != match) {
        g_tankResetFromMatch = match;
        g_tankRoundPhase = TankRoundPhase::Idle;
    }
    // The engine helper used by native map actions 56/57 also notifies the trigger system.
    using SetLocal = char (__thiscall*)(ScenarioClass*, int, char);
    auto const setLocal = reinterpret_cast<SetLocal>(0x689910u);
    if (phase == 0 && g_tankRoundPhase == TankRoundPhase::Idle && !vars[90].Value) {
        g_tankRoundPhase = TankRoundPhase::Clearing;
        setLocal(sc, 90, 1);
    } else if (phase == 1 && g_tankRoundPhase == TankRoundPhase::Clearing
               && !vars[90].Value && !vars[91].Value) {
        if (UnitClass::Array.Count != 0 || BulletClass::Array.Count != 0)
            return -7; // Wait for destruction and all old shots to finish before spawning.
        Game::Seed = seed;
        new (&sc->Random) Randomizer(static_cast<DWORD>(seed));
        g_tankRoundPhase = TankRoundPhase::Spawning;
        setLocal(sc, 91, 1);
    } else if (phase == 2 && g_tankRoundPhase == TankRoundPhase::Spawning
               && !vars[91].Value) {
        if (UnitClass::Array.Count != 9 || BulletClass::Array.Count != 0)
            return -7;
        g_tankRoundPhase = TankRoundPhase::Commit;
    } else {
        return -7;
    }
    LogFmt("tank-round-reset: match=%ld phase=%ld units=%d projectiles=%d",
           match, phase, UnitClass::Array.Count, BulletClass::Array.Count);
    FlushLog();
    return 1;
}

static void TankRoundResetFrameEnd()
{
    if (g_tankRoundPhase != TankRoundPhase::Commit || !g_ctrl)
        return;
    g_tankRoundPhase = TankRoundPhase::Idle;
    if (g_ctrl->matchId != g_tankResetFromMatch)
        return;
    BeginMatch("tank-round-reset");
    if (g_ctrl->matchId == g_tankResetFromMatch) {
        g_ctrl->matchId ^= 1;
        ResetCommandPlans(g_ctrl->matchId);
    }
    // The same frame publishes the new snapshot. The next frame cannot run
    // until the next collector's startup hold releases it.
    g_ctrl->paused = 1;
    g_ctrl->steps = 0;
}
