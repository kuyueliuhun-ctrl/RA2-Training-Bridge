// Native AREDDAWN result receipt; the engine's separate quit branches never call this.
static long g_resultReadyMatch = 0;
static long g_resultWrittenMatch = 0;
static constexpr char kCampaignResultFile[] = "yr_campaign_result.jsonl";
static constexpr char kCampaignResultSource[] = "mental-omega-native-campaign-result-v1";

static bool WriteCampaignResultLine(char const* body, int size, bool first)
{
    if (size <= 0)
        return false;
    HANDLE const file = CreateFileA(kCampaignResultFile,
        first ? GENERIC_WRITE : FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, first ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    bool const ok = WriteFile(file, body, (DWORD)size, &written, nullptr)
        && written == (DWORD)size;
    CloseHandle(file);
    return ok;
}

static void EnsureCampaignResultStream()
{
    if (!IsAredDawnRewardMatch() || g_resultReadyMatch == g_ctrl->matchId)
        return;
    long const frame = *reinterpret_cast<volatile long const*>(0xA8ED84u);
    if (frame <= 0)
        return;
    char line[256];
    int const n = _snprintf_s(line, sizeof(line), _TRUNCATE,
        "{\"source\":\"%s\",\"event\":\"begin\",\"scenario\":\"AREDDAWN.MAP\","
        "\"game_pid\":%lu,\"bridge_match_id\":%ld,\"frame\":%ld}\n",
        kCampaignResultSource, GetCurrentProcessId(), g_ctrl->matchId, frame);
    if (WriteCampaignResultLine(line, n, true))
        g_resultReadyMatch = g_ctrl->matchId;
}

static void PublishCampaignResult(bool win, unsigned branch)
{
    if (!IsAredDawnRewardMatch() || g_resultReadyMatch != g_ctrl->matchId
        || g_resultWrittenMatch == g_ctrl->matchId)
        return;
    // At these two branches the native main loop has selected the outcome and has
    // yet to clear its flags or invoke either scenario completion handler.
    bool const won = *reinterpret_cast<volatile unsigned char const*>(0xA83D49u) == 1;
    bool const lost = *reinterpret_cast<volatile unsigned char const*>(0xA8ECD0u) == 1;
    if (won == lost || won != win)
        return;
    HouseClass const* const player = HouseClass::CurrentPlayer;
    if (!player)
        return;
    long const frame = *reinterpret_cast<volatile long const*>(0xA8ED84u);
    if (frame <= 0)
        return;
    int own = 0;
    unsigned long parts[4] = {};
    for (auto* const b : BuildingClass::Array) {
        if (!b || !b->Type || !b->IsAlive || b->InLimbo || b->Health <= 0)
            continue;
        if (IsCampaignPentagon(b->Type->ID)) {
            unsigned const slot = (unsigned)(b->Type->ID[5] - 'A');
            // The mission has one each of CAWA2A..D. A conflicting duplicate
            // invalidates the settlement asset evidence, not the native result.
            if (parts[slot] && parts[slot] != b->UniqueID)
                own = -1;
            parts[slot] = b->UniqueID;
        } else if (own >= 0 && b->Owner == player) {
            ++own;
        }
    }
    char list[64] = {};
    unsigned used = 0;
    for (unsigned long const id : parts) {
        if (!id)
            continue;
        int const n = _snprintf_s(list + used, sizeof(list) - used, _TRUNCATE, "%s%lu", used ? "," : "", id);
        if (n <= 0)
            return;
        used += (unsigned)n;
    }
    char line[512];
    int const n = _snprintf_s(line, sizeof(line), _TRUNCATE,
        "{\"source\":\"%s\",\"event\":\"terminal\",\"scenario\":\"AREDDAWN.MAP\","
        "\"game_pid\":%lu,\"bridge_match_id\":%ld,\"frame\":%ld,\"outcome\":\"%s\","
        "\"branch\":%u,\"native_win_flag\":%d,\"native_loss_flag\":%d,"
        "\"assets\":{\"frame\":%ld,\"own_buildings_remaining\":%d,\"pentagon_parts_alive\":[%s]}}\n",
        kCampaignResultSource, GetCurrentProcessId(), g_ctrl->matchId, frame, win ? "win" : "loss",
        branch, (int)won, (int)lost, frame, own, list);
    if (WriteCampaignResultLine(line, n, false)) {
        g_resultWrittenMatch = g_ctrl->matchId;
        LogFmt("campaign-result: %s frame=%ld match=%ld branch=0x%06X", win ? "win" : "loss",
               frame, g_ctrl->matchId, branch);
        FlushLog();
    }
}

// gamemd.exe 1.001, Main_Loop: begin of the win/loss branch before flag clears
// (88 1D D0 EC A8 00 / 88 1D 49 3D A8 00). Native scenario handlers:
// 0x685670 win / 0x685DC0 loss. Distinct abort/quit branches start at 0x55D20C.
DEFINE_HOOK(0x55D123, YRHook_CampaignResult_Win, 0x6)
{
    PublishCampaignResult(true, 0x55D123u);
    return 0;
}

DEFINE_HOOK(0x55D1B1, YRHook_CampaignResult_Loss, 0x6)
{
    PublishCampaignResult(false, 0x55D1B1u);
    return 0;
}
