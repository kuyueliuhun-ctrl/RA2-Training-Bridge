// SPSC command plans. The original v5 mapping remains available for frame
// control, predicates and old clients. All shared words are 32-bit on Windows.
constexpr long kPlanCapacity = 1024;
constexpr long kPlanBanks = 2;
constexpr unsigned int kPlanMagic = 0x50724152u; // "RArP"
constexpr unsigned int kPlanVersion = 1;

struct CommandPlanBank
{
    long ticket, matchId, count, sourceFrame, firstSeq;
    long issuedFrame, error;
    volatile long completed;
    CtrlSlot slots[kPlanCapacity];
};

struct CommandPlanBlock
{
    unsigned int magic, version, bytes, capacity, banks;
    volatile long matchId, published, consumed;
    CommandPlanBank bank[kPlanBanks];
};

static_assert(sizeof(CtrlSlot) == 216);
static_assert(offsetof(CommandPlanBank, slots) == 32);
static_assert(offsetof(CommandPlanBlock, bank) == 32);
static_assert(sizeof(CommandPlanBlock) == 442464);

static CommandPlanBlock* g_plans = nullptr;
static HANDLE g_planMapping = nullptr;
static CommandPlanBank* g_waitingPlan = nullptr;
static long g_waitingSlot = -1;
static volatile LONG g_deferLogThread = 0;

static void EnsureCommandPlans(unsigned int hash)
{
    char name[64]{};
    _snprintf_s(name, sizeof(name), _TRUNCATE, "Local\\RA_r_plan_%08X", hash);
    HANDLE mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                        0, sizeof(CommandPlanBlock), name);
    if (!mapping) {
        LogFmt("plan: CreateFileMapping failed err=%lu", GetLastError());
        return;
    }
    auto* block = static_cast<CommandPlanBlock*>(
        MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(CommandPlanBlock)));
    if (!block) {
        LogFmt("plan: MapViewOfFile failed err=%lu", GetLastError());
        CloseHandle(mapping);
        return;
    }
    memset(block, 0, sizeof(*block));
    block->version = kPlanVersion;
    block->bytes = sizeof(*block);
    block->capacity = kPlanCapacity;
    block->banks = kPlanBanks;
    block->magic = kPlanMagic;
    g_planMapping = mapping; // Keep the name available to late OpenFileMapping clients.
    g_plans = block;
    LogFmt("volknet-command-plan-v1: '%s' bytes=%u banks=%u capacity=%u",
           name, block->bytes, block->banks, block->capacity);
}

static void ResetCommandPlans(long matchId)
{
    if (!g_plans)
        return;
    // Never reset the producer cursor during play. A publication concurrent
    // with a match switch is either discarded here or fails the match check.
    InterlockedExchange(&g_plans->matchId, 0);
    g_waitingPlan = nullptr;
    g_waitingSlot = -1;
    long const published = InterlockedCompareExchange(&g_plans->published, 0, 0);
    InterlockedExchange(&g_plans->consumed, published);
    InterlockedExchange(&g_plans->matchId, matchId);
}
