// Native control-group storage is shared with the number keys. The game's
// CreateTeam handler at 0x731060 stores group - 1 in TechnoClass::Group.
static_assert(offsetof(TechnoClass, Group) == 0x214);

static bool UsableControlUnit(TechnoClass const* unit, HouseClass const* owner)
{
    return unit && unit->Owner == owner && unit->IsAlive && unit->Health > 0
        && !unit->InLimbo && IsNativeMobileType(unit->WhatAmI());
}

static bool SelectableControlUnit(TechnoClass const* unit, HouseClass const* owner)
{
    return UsableControlUnit(unit, owner) && unit->CanBeSelected() && unit->CanBeSelectedNow();
}

static TechnoClass* ControlTechno(ObjectClass* object)
{
    return object && (object->AbstractFlags & AbstractFlags::Techno) != AbstractFlags::None
        ? static_cast<TechnoClass*>(object) : nullptr;
}

static bool CanIssueControlOrder(TechnoClass* unit, HouseClass const* owner)
{
    if (!UsableControlUnit(unit, owner))
        return false;
    if (unit->WhatAmI() != AbstractType::Unit)
        return true;
    auto& vehicle = *static_cast<UnitClass*>(unit);
    return !IsBuildingConversionPending(vehicle)
        && !HasBuildingDeployRelocation(vehicle, EntityIdFor(unit));
}

// Compact local waypoint extension of opcode 31, independent of planning tokens.
// Each cell is 18 bits (9 bits per axis). The legacy two-cell format never
// sets bit 30; bit 29 marks an optional third cell in the plugin format.
static constexpr unsigned long kPluginRouteFlag = 1ul << 30;
static constexpr unsigned long kPluginRouteThird = 1ul << 29;
static constexpr unsigned long kPluginRouteCell = (1ul << 18) - 1;

struct PluginWaypointRoute
{
    long matchId;
    unsigned int uniqueId;
    CellStruct points[3];
    int count;
    int leg;
    int closest;
    long lastProgress;
};
static std::unordered_map<long, PluginWaypointRoute> g_pluginWaypointRoutes;

static bool ReadPluginRoute(long id, unsigned int uniqueId, long points[3][2],
                            long& count, long& next)
{
    auto const it = g_pluginWaypointRoutes.find(id);
    if (it == g_pluginWaypointRoutes.end())
        return false;
    auto const& route = it->second;
    if (!g_ctrl || route.matchId != g_ctrl->matchId || route.uniqueId != uniqueId
        || route.count < 1 || route.count > 3 || route.leg < 0 || route.leg >= route.count)
        return false;
    count = route.count;
    next = route.leg;
    for (int i = 0; i < 3; ++i) {
        points[i][0] = i < count ? route.points[i].X : -1;
        points[i][1] = i < count ? route.points[i].Y : -1;
    }
    return true;
}

static CellStruct UnpackPluginWaypoint(unsigned long point)
{
    return {static_cast<short>(point & 0x1ff), static_cast<short>((point >> 9) & 0x1ff)};
}

static bool SameWaypoint(CellStruct const& a, CellStruct const& b)
{
    return a.X == b.X && a.Y == b.Y;
}

static int WaypointDistance(FootClass const& unit, CellStruct const& point)
{
    // Read horizontal world position rather than the last occupied ground
    // cell, which need not update the same way for aircraft.
    CellStruct const here = CellClass::Coord2Cell(unit.GetCoords());
    return std::max(std::abs(static_cast<int>(here.X) - point.X),
                    std::abs(static_cast<int>(here.Y) - point.Y));
}

static bool StartPluginWaypointLeg(FootClass& unit, PluginWaypointRoute& route)
{
    auto* const cell = MapClass::Instance.TryGetCellAt(route.points[route.leg]);
    if (!cell)
        return false;
    unit.SetDestination(cell, true);
    if (unit.Destination != cell)
        return false;
    unit.SetTarget(nullptr);
    unit.QueueMission(Mission::Move, true);
    route.closest = WaypointDistance(unit, route.points[route.leg]);
    route.lastProgress = g_ctrl->currentFrame;
    return true;
}

static void AdvancePluginWaypoints()
{
    if (g_pluginWaypointRoutes.empty())
        return;
    auto* const owner = HouseClass::CurrentPlayer;
    if (!g_ctrl->inMatch || !NativeControlGroupsAvailable() || !owner) {
        g_pluginWaypointRoutes.clear();
        return;
    }
    if (PauseRefCount() > 0)
        return;
    long const frame = g_ctrl->currentFrame;
    for (auto it = g_pluginWaypointRoutes.begin(); it != g_pluginWaypointRoutes.end();) {
        auto& route = it->second;
        auto* const techno = static_cast<TechnoClass*>(EntityPtrFor(it->first));
        if (route.matchId != g_ctrl->matchId || !techno || !StillInGame(techno)
            || techno->UniqueID != route.uniqueId || !CanIssueControlOrder(techno, owner)) {
            it = g_pluginWaypointRoutes.erase(it);
            continue;
        }
        auto& unit = *static_cast<FootClass*>(techno);
        auto const& point = route.points[route.leg];
        auto* const destination = MapClass::Instance.TryGetCellAt(point);
        int const gap = WaypointDistance(unit, point);
        bool const aircraft = unit.WhatAmI() == AbstractType::Aircraft;
        // A fly-by at horizontal distance <= 1 cell triggers the next leg
        // before the stock aircraft move mission starts returning to base.
        bool const reached = gap <= (aircraft && route.leg + 1 < route.count ? 1 : 0);
        bool const changed = unit.GetCurrentMission() == Mission::Attack
            || unit.QueuedMission == Mission::Attack || (unit.Destination && unit.Destination != destination);
        if (!destination || changed || frame < route.lastProgress) {
            it = g_pluginWaypointRoutes.erase(it);
            continue;
        }
        if (reached) {
            LogFmt("plugin-route: ent=%ld arrived=%d/%d cell=%d,%d frame=%ld",
                   it->first, route.leg + 1, route.count, static_cast<int>(point.X),
                   static_cast<int>(point.Y), frame);
            if (++route.leg == route.count || !StartPluginWaypointLeg(unit, route)) {
                it = g_pluginWaypointRoutes.erase(it);
                continue;
            }
        } else if (gap < route.closest) {
            route.closest = gap;
            route.lastProgress = frame;
        } else if (frame - route.lastProgress >= 360) {
            LogFmt("plugin-route: ent=%ld stalled=%d/%d frame=%ld", it->first, route.leg + 1, route.count, frame);
            it = g_pluginWaypointRoutes.erase(it);
            continue;
        }
        ++it;
    }
}

static long ApplyPluginWaypointCommand(HouseClass& owner, long id, unsigned long p1,
                                       unsigned long p2, long& postState, long& resultCount)
{
    if (id <= 0 || p1 >> 27 || p2 >> 31 || (!(p2 & kPluginRouteThird) && (p2 & (kPluginRouteCell << 9))))
        return -4;
    auto* const unit = static_cast<FootClass*>(EntityPtrFor(id));
    if (!unit || !StillInGame(unit) || !CanIssueControlOrder(unit, &owner))
        return -3;
    PluginWaypointRoute route{g_ctrl->matchId, unit->UniqueID,
        {UnpackPluginWaypoint(p1), UnpackPluginWaypoint((p1 >> 18) | ((p2 & 0x1ff) << 9)),
         UnpackPluginWaypoint(p2 >> 9)}, (p2 & kPluginRouteThird) ? 3 : 2, 0, 0, 0};
    for (int i = 0; i < route.count; ++i)
        if ((i && SameWaypoint(route.points[i - 1], route.points[i]))
            || !MapClass::Instance.CoordinatesLegal(route.points[i]))
            return -4;
    auto const previous = g_pluginWaypointRoutes.find(id);
    auto const sameRoute = [&](PluginWaypointRoute const& other) {
        if (route.matchId != other.matchId || route.uniqueId != other.uniqueId || route.count != other.count)
            return false;
        for (int i = 0; i < route.count; ++i)
            if (!SameWaypoint(route.points[i], other.points[i]))
                return false;
        return true;
    };
    if (previous == g_pluginWaypointRoutes.end() || !sameRoute(previous->second)) {
        if (!WaypointDistance(*unit, route.points[0]))
            ++route.leg;
        if (!StartPluginWaypointLeg(*unit, route))
            return -7;
        g_pluginWaypointRoutes.insert_or_assign(id, route);
        LogFmt("plugin-route: ent=%ld accepted=%d waypoints frame=%ld", id, route.count, g_ctrl->currentFrame);
    }
    resultCount = 1;
    postState = kPost_WaypointQueued;
    return 1;
}

static bool SameNativeTarget(TargetClass const& a, TargetClass const& b)
{
    return a.m_ID == b.m_ID && a.m_RTTI == b.m_RTTI;
}

static bool HasNativeOrder(int firstEvent, HouseClass const& owner, TechnoClass& unit,
                           Mission mission, TargetClass const& destination, bool planning,
                           CellStruct* adjusted = nullptr)
{
    auto& events = EventClass::OutList;
    TargetClass const actor(&unit);
    if (firstEvent < 0 || firstEvent >= events.Count || events.Count > EventClass::MAX_EVENTS)
        return false;
    auto matchesDestination = [&](auto const& order) {
        if (mission == Mission::Attack)
            return SameNativeTarget(order.Target, destination);
        if (mission == Mission::Repair && SameNativeTarget(order.Target, destination))
            return true;
        if (SameNativeTarget(order.Destination, destination))
            return true;
        // A planning click on a blocked cell can be snapped to a neighbour.
        // Only consider a new planning Move from this actor. The installed
        // planning node must independently confirm this exact replacement.
        if (!planning || !adjusted || mission != Mission::Move
            || order.Destination.m_RTTI != static_cast<unsigned char>(AbstractType::Cell)
            || destination.m_RTTI != static_cast<unsigned char>(AbstractType::Cell))
            return false;
        auto const actual = ReadPlanningDestination(order.Destination, 0);
        if (!actual.valid || std::abs(actual.x - destination.m_ID % 1000) > 1
            || std::abs(actual.y - destination.m_ID / 1000) > 1)
            return false;
        *adjusted = {static_cast<short>(actual.x), static_cast<short>(actual.y)};
        return true;
    };
    for (int i = firstEvent; i < events.Count; ++i) {
        auto const& event = events[i];
        if (event.HouseIndex != owner.ArrayIndex)
            continue;
        if (event.Type == EventType::MegaMission) {
            auto const& order = event.MegaMission;
            if (order.IsPlanningEvent == planning && order.Mission == static_cast<unsigned char>(mission)
                && SameNativeTarget(order.Whom, actor)
                && matchesDestination(order))
                return true;
        } else if (!planning && event.Type == EventType::MegaMissionF) {
            auto const& order = event.MegaMissionF;
            if (order.Mission == static_cast<unsigned char>(mission) && SameNativeTarget(order.Whom, actor)
                && matchesDestination(order))
                return true;
        }
    }
    return false;
}

static constexpr long kNativeRoutePending = 2; // Internal only, never published as a receipt.

struct NativeWaypointMember
{
    long entityId;
    unsigned int uniqueId;
    int previousNodes;
    bool secondQueued = false;
    bool routeInstalled = false;
    CellStruct firstAdjustment{-1, -1};
    CellStruct secondAdjustment{-1, -1};
};

static bool ConfirmWaypointAdjustment(PlanningTokenClass const& token, TechnoClass const& unit,
                                      int index, CellStruct const& adjusted)
{
    if (adjusted.X < 0)
        return true;
    auto const& nodes = token.PlanningNodes;
    if (index < 0 || index >= nodes.Count || nodes.Count > nodes.Capacity || !nodes.Items)
        return false;
    auto const target = ReadPlanningNode(nodes.Items[index], static_cast<FootClass const&>(unit), 0);
    return target.kind == 1 && target.valid && target.x == adjusted.X && target.y == adjusted.Y;
}

enum class NativeWaypointPhase { FirstPoint, SecondPoint, Commit };

struct NativeWaypointCommand
{
    long matchId = 0;
    long frame = 0;
    CellStruct secondPoint{};
    NativeWaypointPhase phase = NativeWaypointPhase::FirstPoint;
    std::vector<NativeWaypointMember> members;
};
static NativeWaypointCommand g_nativeWaypointCommand;

static TechnoClass* ResolveWaypointMember(NativeWaypointMember const& member, HouseClass const& owner)
{
    auto* const unit = static_cast<TechnoClass*>(EntityPtrFor(member.entityId));
    return unit && StillInGame(unit) && unit->UniqueID == member.uniqueId
        && CanIssueControlOrder(unit, &owner) ? unit : nullptr;
}

static long CompleteNativeWaypoints(HouseClass& owner, long& postState, long& resultCount)
{
    auto& route = g_nativeWaypointCommand;
    long const frame = g_ctrl->currentFrame;
    if (frame <= route.frame)
        return kNativeRoutePending;

    if (route.phase == NativeWaypointPhase::FirstPoint) {
        auto& events = EventClass::OutList;
        TargetClass const destination(route.secondPoint);
        for (auto& member : route.members) {
            auto* const unit = ResolveWaypointMember(member, owner);
            auto const* const token = unit ? unit->PlanningToken : nullptr;
            if (!token || token->OwnerUnit != unit || token->PlanningNodes.Count <= member.previousNodes)
                continue;
            int const before = events.Count;
            if (before < 0 || before >= EventClass::MAX_EVENTS - 1)
                break;
            unit->CellClickedAction(Action::Move, &route.secondPoint, &route.secondPoint, false);
            member.secondQueued = HasNativeOrder(before, owner, *unit, Mission::Move, destination, true,
                                                 &member.secondAdjustment);
        }
        route.frame = frame;
        route.phase = NativeWaypointPhase::SecondPoint;
        return kNativeRoutePending;
    }

    if (route.phase == NativeWaypointPhase::SecondPoint) {
        for (auto& member : route.members) {
            auto const* const unit = ResolveWaypointMember(member, owner);
            auto const* const token = unit ? unit->PlanningToken : nullptr;
            member.routeInstalled = member.secondQueued && token && token->OwnerUnit == unit
                && token->PlanningNodes.Count >= member.previousNodes + 2
                && ConfirmWaypointAdjustment(*token, *unit, member.previousNodes, member.firstAdjustment)
                && ConfirmWaypointAdjustment(*token, *unit, member.previousNodes + 1, member.secondAdjustment);
            if (member.routeInstalled && (member.firstAdjustment.X >= 0 || member.secondAdjustment.X >= 0))
                LogFmt("waypoint: id=%ld verified adjusted cells first=%d,%d second=%d,%d",
                       member.entityId, member.firstAdjustment.X, member.firstAdjustment.Y,
                       member.secondAdjustment.X, member.secondAdjustment.Y);
            LogFmt("waypoint: id=%ld before-commit nodes=%d previous=%d second-queued=%d",
                   member.entityId, token ? token->PlanningNodes.Count : -1,
                   member.previousNodes, static_cast<int>(member.secondQueued));
        }
        auto& events = EventClass::OutList;
        int const beforeCommit = events.Count;
        using PlanningModeCommand = void(__fastcall*)(bool);
        reinterpret_cast<PlanningModeCommand>(0x731A70u)(false);
        bool committed = false;
        if (beforeCommit >= 0 && events.Count <= EventClass::MAX_EVENTS)
            for (int i = beforeCommit; i < events.Count; ++i)
                if (events[i].Type == EventType::PlanCommit && events[i].HouseIndex == owner.ArrayIndex) {
                    committed = true;
                    break;
                }
        if (!committed || PlanningNodeClass::PlanningModeActive) {
            route = {};
            return -7;
        }
        route.frame = frame;
        route.phase = NativeWaypointPhase::Commit;
        return kNativeRoutePending;
    }

    for (auto& member : route.members) {
        auto* const unit = ResolveWaypointMember(member, owner);
        auto* const token = unit ? unit->PlanningToken : nullptr;
        if (!token || token->OwnerUnit != unit)
            continue;
        if (!member.routeInstalled)
            continue;
        Mission const mission = unit->GetCurrentMission();
        if (mission == Mission::Move || mission == Mission::Wait || mission == Mission::QMove)
            ++resultCount;
        else if (frame == route.frame + 2 && token->field_8C == -1 && !token->field_1C)
            unit->TryNextPlanningTokenNode();
    }

    if (!resultCount && frame - route.frame < 8)
        return kNativeRoutePending;
    for (auto const& member : route.members) {
        auto* const unit = ResolveWaypointMember(member, owner);
        auto const* const token = unit ? unit->PlanningToken : nullptr;
        LogFmt("waypoint: id=%ld nodes=%d previous=%d state=%d started=%d mission=%d",
               member.entityId, token ? token->PlanningNodes.Count : -1, member.previousNodes,
               token ? token->field_8C : -2, token ? static_cast<int>(token->field_1C) : 0,
               unit ? static_cast<int>(unit->GetCurrentMission()) : -1);
    }
    route = {};
    if (!resultCount)
        return -7;
    postState = kPost_WaypointQueued;
    return 1;
}

static long ApplyNativeSelectionCommand(long opcode, long entity, long p1, long p2,
                                        long& postState, long& resultCount)
{
    auto* const local = HouseClass::CurrentPlayer;
    if (!NativeControlGroupsAvailable() || !local || !local->IsHumanPlayer || g_humanDemo)
        return -2;
    if (g_nativeWaypointCommand.matchId != g_ctrl->matchId)
        g_nativeWaypointCommand = {};
    if (opcode == 31 && g_nativeWaypointCommand.matchId)
        return CompleteNativeWaypoints(*local, postState, resultCount);
    if (PlanningNodeClass::PlanningModeActive)
        return -7;
    if (opcode == 31 && (static_cast<unsigned long>(p2) & kPluginRouteFlag))
        return ApplyPluginWaypointCommand(*local, entity, static_cast<unsigned long>(p1),
                                          static_cast<unsigned long>(p2), postState, resultCount);

    switch (opcode) {
    case 28: { // Assign a selected group, or the explicitly identified single unit.
        if (p1 < 0 || p1 > 9 || (p2 != 0 && p2 != 1) || entity < 0)
            return -5;
        auto* const seed = static_cast<TechnoClass*>(EntityPtrFor(entity));
        if (entity && (!seed || !StillInGame(seed) || !SelectableControlUnit(seed, local)))
            return -3;
        auto const isMember = [&](TechnoClass* unit) {
            return seed ? seed == unit : unit->IsSelected && SelectableControlUnit(unit, local);
        };
        for (auto* const unit : TechnoClass::Array)
            if (unit && isMember(unit))
                ++resultCount;
        if (!resultCount)
            return -7;
        for (auto* const unit : TechnoClass::Array) {
            if (!unit || unit->Owner != local || !IsNativeMobileType(unit->WhatAmI()))
                continue;
            if (isMember(unit))
                unit->Group = p1;
            else if (p2 && unit->Group == p1)
                unit->Group = -1;
        }
        postState = kPost_GroupAssigned;
        return 1;
    }
    case 29: { // Recall a numbered group without the native double-press camera jump.
        if (p1 < 0 || p1 > 9)
            return -5;
        bool any = false;
        for (auto* const unit : TechnoClass::Array)
            if (SelectableControlUnit(unit, local) && unit->Group == p1) {
                any = true;
                break;
            }
        if (!any)
            return -7;
        MapClass::UnselectAll();
        for (auto* const unit : TechnoClass::Array)
            if (SelectableControlUnit(unit, local) && unit->Group == p1 && unit->Select())
                ++resultCount;
        break;
    }
    case 30: { // Select units matching the seed on this screen or across the map.
        if (p1 != 0 && p1 != 1)
            return -5;
        if (p1 == 0 && !NativeScreenSelectionAvailable())
            return -7;
        auto* const seed = static_cast<TechnoClass*>(EntityPtrFor(entity));
        if (!seed || !StillInGame(seed) || !SelectableControlUnit(seed, local))
            return -3;
        auto const* const seedType = seed->GetTechnoType();
        if (!seedType)
            return -3;

        // The bridge identifies the precise rules type of the seed. The
        // keyboard type selector accepts a separate GroupAs key in Phobos.
        // Select matching units directly through the game's selection API.
        MapClass::UnselectAll();
        auto const selectMatching = [&](TechnoClass* unit) {
            if (!SelectableControlUnit(unit, local) || unit->GetTechnoType() != seedType || unit->IsSelected)
                return;
            unit->Select();
            if (unit->IsSelected)
                ++resultCount;
        };
        if (p1 == 1) {
            for (auto* const unit : TechnoClass::Array)
                selectMatching(unit);
        } else {
            int const count = std::clamp(TacticalClass::Instance->SelectableCount, 0, 500);
            for (int i = 0; i < count; ++i)
                selectMatching(ControlTechno(Unsorted::TacticalSelectables[i].Object));
        }
        break;
    }
    case 31: { // Enter native planning mode, add two Move points, and commit.
        if (entity < 0 || p1 < 0 || p2 < 0 || p1 == p2)
            return -4;
        CellStruct points[2] = {
            {static_cast<short>(p1 & 0xFFFF), static_cast<short>(p1 >> 16)},
            {static_cast<short>(p2 & 0xFFFF), static_cast<short>(p2 >> 16)},
        };
        for (auto const& point : points)
            if (point.X < 0 || point.X >= 512 || point.Y < 0 || point.Y >= 512
                || !MapClass::Instance.CoordinatesLegal(point))
                return -4;
        auto* const seed = static_cast<TechnoClass*>(EntityPtrFor(entity));
        if (entity && (!seed || !StillInGame(seed) || !CanIssueControlOrder(seed, local)))
            return -3;
        std::vector<TechnoClass*> participants;
        auto const consider = [&](TechnoClass* unit) {
            if (!CanIssueControlOrder(unit, local) || !unit->CanUseWaypoint())
                return;
            if (unit->MouseOverCell(&points[0]) == Action::Move
                && unit->MouseOverCell(&points[1]) == Action::Move)
                participants.push_back(unit);
        };
        if (seed)
            consider(seed);
        else
            for (auto* const object : ObjectClass::CurrentObjects)
                consider(ControlTechno(object));
        if (participants.empty())
            return -7;
        auto& events = EventClass::OutList;
        if (events.Count < 0 || events.Count >= EventClass::MAX_EVENTS
            || participants.size() > static_cast<size_t>((EventClass::MAX_EVENTS - events.Count - 1) / 2))
            return -7;
        // Press/release are the same game functions called by PlanningModeCommandClass.
        using PlanningModeCommand = void(__fastcall*)(bool);
        reinterpret_cast<PlanningModeCommand>(0x731A50u)(false);
        if (!PlanningNodeClass::PlanningModeActive)
            return -7;
        g_nativeWaypointCommand.matchId = g_ctrl->matchId;
        g_nativeWaypointCommand.frame = g_ctrl->currentFrame;
        g_nativeWaypointCommand.secondPoint = points[1];
        TargetClass const destination(points[0]);
        for (auto* const unit : participants) {
            int const previousNodes = unit->PlanningToken ? unit->PlanningToken->PlanningNodes.Count : 0;
            int const beforeFirst = events.Count;
            unit->CellClickedAction(Action::Move, &points[0], &points[0], false);
            NativeWaypointMember member{EntityIdFor(unit), unit->UniqueID, previousNodes};
            if (HasNativeOrder(beforeFirst, *local, *unit, Mission::Move, destination, true,
                               &member.firstAdjustment)) {
                g_pluginWaypointRoutes.erase(EntityIdFor(unit));
                g_nativeWaypointCommand.members.push_back(member);
            }
        }
        // Engine planning events need their own frame before the next point or commit.
        return kNativeRoutePending;
    }
    case 32: // Native map-cell action for each member of the actual selection.
    case 33: {
        TechnoClass* target = nullptr;
        CellStruct cell{};
        if (opcode == 32) {
            if (p1 < 0 || p1 >= 512 || p2 < 0 || p2 >= 512)
                return -4;
            cell = {static_cast<short>(p1), static_cast<short>(p2)};
            if (!MapClass::Instance.CoordinatesLegal(cell))
                return -4;
        } else {
            target = static_cast<TechnoClass*>(EntityPtrFor(p1));
            if (!target || !StillInGame(target) || !target->IsAlive || target->InLimbo
                || target->Health <= 0 || !target->Owner || local == target->Owner
                || local->IsAlliedWith(target->Owner) || !target->DiscoveredByCurrentPlayer
                || !ObservationCellExplored(MapClass::Instance.TryGetCellAt(CellClass::Coord2Cell(target->GetCoords()))))
                return -6;
        }
        auto& events = EventClass::OutList;
        auto& selected = ObjectClass::CurrentObjects;
        Mission const mission = target ? Mission::Attack : Mission::Move;
        TargetClass const destination = target ? TargetClass(target) : TargetClass(cell);
        for (int i = 0; i < selected.Count; ++i) {
            auto* const unit = ControlTechno(selected.GetItem(i));
            if (events.Count < 0 || events.Count >= EventClass::MAX_EVENTS)
                break;
            if (!CanIssueControlOrder(unit, local)
                || (target && (!unit->IsArmed() || IsRepairDrone(*unit, unit->GetTechnoType()))))
                continue;
            int const before = events.Count;
            if (target)
                unit->ObjectClickedAction(Action::Attack, target, false);
            else
                unit->CellClickedAction(Action::Move, &cell, &cell, false);
            if (HasNativeOrder(before, *local, *unit, mission, destination, false)) {
                g_pluginWaypointRoutes.erase(EntityIdFor(unit));
                ++resultCount;
            }
        }
        if (!resultCount)
            return -7;
        postState = kPost_SelectedOrderIssued;
        return 1;
    }
    default:
        return -5;
    }

    if (!resultCount)
        return -7;
    postState = kPost_NativeSelected;
    return 1;
}
