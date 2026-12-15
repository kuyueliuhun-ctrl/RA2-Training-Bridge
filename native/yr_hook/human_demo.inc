// Read local orders before the skirmish engine transfers OutList to DoList.
// The YR 1.001 instruction at 0x6474DC reads OutList.Count. Campaign shares
// this branch, but the recorder deliberately runs only for offline skirmish.
static HANDLE g_humanDemoFile = INVALID_HANDLE_VALUE;
static unsigned long g_humanDemoSequence = 0;
static bool g_humanDemoFileFailed = false;

template<typename T>
static T* HumanDemoTypeAt(int index)
{
    return index >= 0 && index < T::Array.Count ? T::Array.GetItem(index) : nullptr;
}

static TechnoTypeClass const* HumanDemoType(AbstractType type, int index)
{
    switch (type) {
    case AbstractType::Building: case AbstractType::BuildingType:
        return HumanDemoTypeAt<BuildingTypeClass>(index);
    case AbstractType::Infantry: case AbstractType::InfantryType:
        return HumanDemoTypeAt<InfantryTypeClass>(index);
    case AbstractType::Unit: case AbstractType::UnitType:
        return HumanDemoTypeAt<UnitTypeClass>(index);
    case AbstractType::Aircraft: case AbstractType::AircraftType:
        return HumanDemoTypeAt<AircraftTypeClass>(index);
    default:
        return nullptr;
    }
}

static bool HumanDemoTypeName(TechnoTypeClass const* type)
{
    if (!type || !type->ID[0])
        return false;
    // INI IDs in the supported rulesets are tokens. A name that cannot be
    // copied literally into JSON must not generate a malformed event stream.
    for (char c : type->ID) {
        if (!c)
            return true;
        if (c < 32 || c > 126 || c == '"' || c == '\\')
            return false;
    }
    return false;
}

static void RecordHumanDemoEvent(EventClass const& event, HouseClass const* local)
{
    if (event.HouseIndex != local->ArrayIndex)
        return;
    char operands[160]{};
    char const* action = nullptr;
    switch (event.Type) {
    case EventType::Deploy: {
        auto target = event.Deploy.Whom;
        TechnoClass* const actor = target.As_Techno();
        if (!actor || actor->Owner != local || !StillInGame(actor))
            return;
        long const id = EntityIdFor(actor);
        if (!id)
            return;
        action = "deploy";
        _snprintf_s(operands, sizeof(operands), _TRUNCATE, "\"actor_id\":%ld", id);
        break;
    }
    case EventType::Produce: {
        auto const* type = HumanDemoType(event.Produce.RTTIType, event.Produce.HeapID);
        if (!HumanDemoTypeName(type))
            return;
        action = "produce";
        _snprintf_s(operands, sizeof(operands), _TRUNCATE, "\"type_id\":\"%s\"", type->ID);
        break;
    }
    case EventType::Place: {
        auto const* type = HumanDemoType(event.Place.RTTIType, event.Place.HeapID);
        if (!HumanDemoTypeName(type) || type->WhatAmI() != AbstractType::BuildingType)
            return;
        action = "place_building";
        _snprintf_s(operands, sizeof(operands), _TRUNCATE,
                    "\"type_id\":\"%s\",\"cell\":{\"x\":%d,\"y\":%d}", type->ID,
                    (int)event.Place.Location.X, (int)event.Place.Location.Y);
        break;
    }
    default:
        return;
    }
    char line[384]{};
    int const length = _snprintf_s(line, sizeof(line), _TRUNCATE,
        "{\"schema\":\"volknet-human-command-v1\",\"source\":\"native_local_game_event\","
        "\"match_id\":%ld,\"frame\":%u,\"seq\":%lu,\"action\":\"%s\",%s}\n",
        g_ctrl->matchId, event.Frame, ++g_humanDemoSequence, action, operands);
    DWORD written = 0;
    if (length <= 0 || !WriteFile(g_humanDemoFile, line, (DWORD)length, &written, nullptr)
        || written != (DWORD)length) {
        LogFmt("human-demo: failed to write event (error=%lu)", GetLastError());
        FlushLog();
        g_humanDemoFileFailed = true;
    }
}

DEFINE_HOOK(0x6474DC, YRHook_RecordLocalHumanOrders, 0x5)
{
    if (!g_humanDemo || g_humanDemoFileFailed || !g_ctrl || !g_ctrl->inMatch
        || SessionClass::Instance.GameMode != GameMode::Skirmish)
        return 0;
    auto* const local = HouseClass::CurrentPlayer;
    if (!local || !local->IsHumanPlayer)
        return 0;
    if (g_humanDemoFile == INVALID_HANDLE_VALUE) {
        // An exclusive new stream prevents mixing different matches on restart.
        g_humanDemoFile = CreateFileA("yr_human_demo.jsonl", FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (g_humanDemoFile == INVALID_HANDLE_VALUE) {
            LogFmt("human-demo: could not open fresh event stream (error=%lu)", GetLastError());
            FlushLog();
            g_humanDemoFileFailed = true;
            return 0;
        }
        if (HWND window = FindOwnWindow()) {
            wchar_t windowClass[64]{};
            if (GetClassNameW(window, windowClass, 64) && wcscmp(windowClass, L"#32770") != 0
                && SetWindowTextW(window, L"VOLKNET - Human Demo"))
                LogFmt("human-demo: window titled VOLKNET - Human Demo");
        }
        LogFmt("human-demo: recording local skirmish orders");
        FlushLog();
    }
    auto& events = EventClass::OutList;
    int const count = events.Count;
    if (count < 0 || count > EventClass::MAX_EVENTS)
        return 0;
    for (int i = 0; i < count && !g_humanDemoFileFailed; ++i)
        RecordHumanDemoEvent(events[i], local);
    return 0;
}
