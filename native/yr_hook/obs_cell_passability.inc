// Publish the complete terrain masks under the main observation seqlock.
// A zero match_id means the scan is incomplete or the map is unavailable.
struct ObsCellPassability
{
    long match_id, frame, origin_x, origin_y, width, height;
    unsigned char ground[kObsCellLegalityBytes];
    unsigned char water[kObsCellLegalityBytes];
};
static_assert(sizeof(ObsCellPassability) == 65560);
static_assert(sizeof(GroundType) == 36);

static void UpdateObsCellPassability(ObsCellPassability& out, MapClass const& map,
                                     long frame, long matchId, bool inMatch)
{
    static long scanMatch = 0, scanFrame = -1, scanned = 0;
    auto const& bounds = map.MapCoordBounds;
    if (!inMatch || !matchId || bounds.Left < 0 || bounds.Top < 0
        || bounds.Right < bounds.Left || bounds.Bottom < bounds.Top
        || bounds.Right >= kObsCellLegalitySide || bounds.Bottom >= kObsCellLegalitySide) {
        out.match_id = scanMatch = 0;
        return;
    }

    long const width = bounds.Right - bounds.Left + 1;
    long const height = bounds.Bottom - bounds.Top + 1;
    if (scanMatch != matchId || out.origin_x != bounds.Left || out.origin_y != bounds.Top
        || out.width != width || out.height != height) {
        out = {};
        out.origin_x = bounds.Left;
        out.origin_y = bounds.Top;
        out.width = width;
        out.height = height;
        scanMatch = matchId;
        scanFrame = -1;
        scanned = 0;
    }
    if (out.match_id == matchId || scanFrame == frame)
        return;

    // CellClass::IsClearToMove uses the same native land/speed table at
    // 0x4835DE, after checking occupants. Use only its terrain portion.
    long const total = width * height;
    long const stop = (std::min)(total, scanned + kObsCellLegalityPerFrame);
    for (; scanned < stop; ++scanned) {
        CellStruct const point{static_cast<short>(out.origin_x + scanned % width),
                               static_cast<short>(out.origin_y + scanned / width)};
        if (!map.CoordinatesLegal(point))
            continue;
        auto const* const cell = map.TryGetCellAt(point);
        if (!cell)
            continue;
        auto const land = static_cast<unsigned int>(cell->LandType);
        if (land >= 12)
            continue;
        auto const& costs = GroundType::Array[land].Cost;
        auto const bit = static_cast<unsigned char>(1u << (scanned & 7));
        // A bridge deck admits ground units while the terrain below it can
        // still admit ships. Float is ordinary naval movement.
        if (cell->ContainsBridge() || costs[static_cast<int>(SpeedType::Track)] > 0.0f)
            out.ground[scanned >> 3] |= bit;
        if (costs[static_cast<int>(SpeedType::Float)] > 0.0f)
            out.water[scanned >> 3] |= bit;
    }
    scanFrame = frame;
    if (scanned == total) {
        out.frame = frame;
        out.match_id = matchId;
    }
}
