// Called once from FrameStep_Begin. A producer can fill the other bank while
// this thread runs. A new ticket is never picked up halfway through this loop.
static void FinishPlan(CommandPlanBank& bank)
{
    InterlockedExchange(&bank.completed, bank.ticket);
    InterlockedExchange(&g_plans->consumed, bank.ticket);
}

static bool ResumePlanWaypoint()
{
    if (!g_waitingPlan)
        return true;
    auto& bank = *g_waitingPlan;
    auto& s = bank.slots[g_waitingSlot];
    if (!ExecuteCommand(s, s.opcode, s.entity_id, s.p1, s.p2))
        return false;
    g_waitingPlan = nullptr;
    g_waitingSlot = -1;
    FinishPlan(bank);
    return true;
}

static void ProcessCommandPlan()
{
    if (!g_plans || g_waitingPlan || g_plans->matchId != g_ctrl->matchId)
        return;
    long const published = InterlockedCompareExchange(&g_plans->published, 0, 0);
    long const consumed = g_plans->consumed;
    if (published <= consumed || published - consumed > kPlanBanks)
        return;

    long const ticket = consumed + 1;
    auto& bank = g_plans->bank[consumed % kPlanBanks];
    // Validate the entire envelope and sequence before the first side effect.
    // A round reset changes the bridge identity and only belongs on ctrl v5.
    if (bank.ticket != ticket || bank.matchId != g_ctrl->matchId
        || bank.count < 1 || bank.count > kPlanCapacity || bank.firstSeq < 1
        || bank.firstSeq > LONG_MAX - (bank.count - 1) || bank.completed != 0)
        bank.error = -1;
    for (long i = 0; !bank.error && i < bank.count; ++i) {
        auto const& s = bank.slots[i];
        if (s.seq != bank.firstSeq + i || s.status != 0 || s.opcode == kTankRoundResetOpcode)
            bank.error = -2;
    }
    if (bank.error) {
        LogFmt("plan: invalid ticket=%ld count=%ld match=%ld err=%ld",
               ticket, bank.count, bank.matchId, bank.error);
        InterlockedExchange(&bank.completed, ticket);
        InterlockedExchange(&g_plans->consumed, ticket);
        return;
    }
    bank.issuedFrame = g_ctrl->currentFrame;
    // Flushing the entire log file after each slot would stall the game thread.
    InterlockedExchange(&g_deferLogThread, static_cast<LONG>(GetCurrentThreadId()));
    for (long i = 0; i < bank.count; ++i) {
        auto& s = bank.slots[i];
        if (s.opcode == 31 && g_waitingPlan) {
            // The engine has a single planning mode. Do not advance another
            // unit's in-flight native waypoint while handling a new command.
            SlotSetResult(s, -7, g_ctrl->currentFrame);
        } else if (!ExecuteCommand(s, s.opcode, s.entity_id, s.p1, s.p2)) {
            g_waitingPlan = &bank;
            g_waitingSlot = i;
        }
    }
    InterlockedExchange(&g_deferLogThread, 0);
    LogFmt("plan: match=%ld ticket=%ld count=%ld source=%ld issued=%ld pending=%ld",
           bank.matchId, ticket, bank.count, bank.sourceFrame, bank.issuedFrame, g_waitingSlot);
    if (!g_waitingPlan)
        FinishPlan(bank);
    FlushLog();
}
