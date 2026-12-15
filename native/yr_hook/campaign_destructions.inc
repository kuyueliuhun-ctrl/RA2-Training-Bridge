// Settlement-only destruction receipts for the opt-in AREDDAWN reward.
static HANDLE g_campaignDestructionFile = INVALID_HANDLE_VALUE;
static long g_campaignDestructionMatch = 0;

static bool IsAredDawnRewardMatch()
{
    auto* const scenario = ScenarioClass::Instance;
    return g_campaignRewardTelemetry && g_ctrl && g_ctrl->inMatch && g_ctrl->matchId
        && SessionClass::IsCampaign() && scenario && !_stricmp(scenario->FileName, "AREDDAWN.MAP");
}

static void EnsureCampaignDestructionStream()
{
    if (!IsAredDawnRewardMatch() || g_campaignDestructionMatch == g_ctrl->matchId)
        return;
    g_campaignDestructionMatch = g_ctrl->matchId;
    if (g_campaignDestructionFile != INVALID_HANDLE_VALUE)
        CloseHandle(g_campaignDestructionFile);
    g_campaignDestructionFile = CreateFileA("yr_campaign_destructions.jsonl", GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_campaignDestructionFile == INVALID_HANDLE_VALUE) {
        LogFmt("campaign-destructions: failed to open stream (error=%lu)", GetLastError());
        FlushLog();
        return;
    }
    char header[256]{};
    int const count = _snprintf_s(header, sizeof(header), _TRUNCATE,
        "{\"source\":\"mental-omega-native-campaign-destruction-v1\",\"event\":\"begin\","
        "\"match_id\":%lu,\"game_pid\":%lu,\"scenario\":\"AREDDAWN.MAP\"}\n",
        (unsigned long)g_ctrl->matchId, GetCurrentProcessId());
    DWORD written = 0;
    if (count <= 0 || !WriteFile(g_campaignDestructionFile, header, (DWORD)count, &written, nullptr)
        || written != (DWORD)count) {
        LogFmt("campaign-destructions: stream header failed (error=%lu)", GetLastError());
        FlushLog();
        CloseHandle(g_campaignDestructionFile);
        g_campaignDestructionFile = INVALID_HANDLE_VALUE;
    }
}

static char const* CampaignRewardRelation(HouseClass const* player, HouseClass const* owner)
{
    if (!owner)
        return "unknown";
    if (owner == player)
        return "self";
    if (owner->Type && owner->Type->MultiplayPassive)
        return "neutral";
    return player->IsAlliedWith(owner) ? "ally" : "enemy";
}

static bool IsCampaignPentagon(char const* id)
{
    return strlen(id) == 6 && !_strnicmp(id, "CAWA2", 5) && id[5] >= 'A' && id[5] <= 'D';
}

static void ObserveCampaignDestruction(TechnoClass const* victim, HouseClass const* attacker)
{
    if (!IsAredDawnRewardMatch() || !victim || !victim->UniqueID || !victim->Owner)
        return;
    HouseClass const* player = HouseClass::CurrentPlayer;
    if (!player)
        return;
    auto const kind = victim->WhatAmI();
    char const* kindName = nullptr;
    switch (kind) {
    case AbstractType::Building: kindName = "building"; break;
    case AbstractType::Unit: kindName = "vehicle"; break;
    case AbstractType::Infantry: kindName = "infantry"; break;
    case AbstractType::Aircraft: kindName = "aircraft"; break;
    default: return;
    }
    auto* const type = victim->GetType();
    if (!type || !type->ID[0] || !memchr(type->ID, '\0', sizeof(type->ID)))
        return;
    for (char const* ch = type->ID; *ch; ++ch) {
        if (!(('A' <= *ch && *ch <= 'Z') || ('a' <= *ch && *ch <= 'z')
                || ('0' <= *ch && *ch <= '9') || *ch == '_' || *ch == '-'))
            return;
    }
    bool const isBuilding = kind == AbstractType::Building;
    if (isBuilding && victim->GetCurrentMission() == Mission::Selling)
        return;
    char const* const relation = CampaignRewardRelation(player, victim->Owner);
    char const* const attackerRelation = CampaignRewardRelation(player, attacker);
    bool const pentagon = isBuilding && IsCampaignPentagon(type->ID);
    bool const friendlyBuilding = isBuilding && (*relation == 's' || *relation == 'a');
    // The engine gives this call an actual attacker object (or superweapon house).
    // No attacker => no positive kill credit for scripted removals/environmental deaths.
    bool const alliedKill = *relation == 'e' && (*attackerRelation == 's' || *attackerRelation == 'a');
    if (!alliedKill && !(pentagon || friendlyBuilding))
        return;
    if (!attacker && victim->Health > 0 && victim->IsAlive)
        return;
    EnsureCampaignDestructionStream();
    if (g_campaignDestructionFile == INVALID_HANDLE_VALUE)
        return;
    char line[384]{};
    long const frame = *reinterpret_cast<volatile long*>(0xA8ED84u);
    int const count = _snprintf_s(line, sizeof(line), _TRUNCATE,
        "{\"source\":\"mental-omega-native-campaign-destruction-v1\",\"event\":\"destruction\",\"match_id\":%lu,"
        "\"game_pid\":%lu,\"frame\":%ld,\"unique_id\":%lu,\"type_id\":\"%s\","
        "\"kind\":\"%s\",\"relation\":\"%s\",\"attacker_relation\":\"%s\"}\n",
        (unsigned long)g_ctrl->matchId, GetCurrentProcessId(), frame, victim->UniqueID,
        type->ID, kindName, relation, attackerRelation);
    DWORD written = 0;
    if (count <= 0 || !WriteFile(g_campaignDestructionFile, line, (DWORD)count, &written, nullptr)
        || written != (DWORD)count) {
        LogFmt("campaign-destructions: stream write failed (error=%lu)", GetLastError());
        FlushLog();
        CloseHandle(g_campaignDestructionFile);
        g_campaignDestructionFile = INVALID_HANDLE_VALUE;
    }
}
