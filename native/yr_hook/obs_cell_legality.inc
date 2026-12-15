// Static CoordinatesLegal results. Write and read under the main observation seqlock.
static constexpr long kObsCellLegalitySide = 512;
static constexpr long kObsCellLegalityBytes = kObsCellLegalitySide * kObsCellLegalitySide / 8;
static constexpr long kObsCellLegalityPerFrame = 16384;

struct ObsCellLegality
{
    long state, frame, match_id, origin_x, origin_y, width, height, reserved;
    unsigned char mask[kObsCellLegalityBytes]; // Row-major in the local rectangle, low bit first.
};
static_assert(sizeof(ObsCellLegality) == 32800);

static void UpdateObsCellLegality(ObsCellLegality& out, MapClass const& map,
                                  long frame, long matchId, bool inMatch)
{
    static long scanned = 0;
    LTRBStruct const& bounds = map.MapCoordBounds;
    if (!inMatch || !matchId || bounds.Left < 0 || bounds.Top < 0
        || bounds.Right < bounds.Left || bounds.Bottom < bounds.Top
        || bounds.Right >= kObsCellLegalitySide || bounds.Bottom >= kObsCellLegalitySide) {
        out.state = out.match_id = 0;
        return;
    }

    long const width = bounds.Right - bounds.Left + 1, height = bounds.Bottom - bounds.Top + 1;
    if (out.match_id != matchId || out.origin_x != bounds.Left || out.origin_y != bounds.Top
        || out.width != width || out.height != height) {
        out.state = 0;
        out.frame = -1;
        out.match_id = matchId;
        out.origin_x = bounds.Left;
        out.origin_y = bounds.Top;
        out.width = width;
        out.height = height;
        out.reserved = 0;
        memset(out.mask, 0, sizeof(out.mask));
        scanned = 0;
    }
    if (out.state == 1 || out.frame == frame)
        return;

    long const total = width * height;
    long const quotaEnd = scanned + kObsCellLegalityPerFrame;
    long const stop = quotaEnd < total ? quotaEnd : total;
    for (; scanned < stop; ++scanned) {
        CellStruct const cell{static_cast<short>(out.origin_x + scanned % width),
                              static_cast<short>(out.origin_y + scanned / width)};
        if (map.CoordinatesLegal(cell))
            out.mask[scanned >> 3] |= static_cast<unsigned char>(1u << (scanned & 7));
    }
    out.frame = frame;
    out.state = scanned == total ? 1 : 0;
}
