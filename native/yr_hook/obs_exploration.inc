// The count and mask share the same playable area, frame and match. Use
// rectangle-relative indices to keep the mask aligned with coordinate legality.
static void UpdateObsExploration(ObsBlock& out, MapClass const& map, HouseClass const* player)
{
    static int pending[kObsCellLegalitySide * kObsCellLegalitySide];
    static long remaining = 0;
    static int lastHouse = -1;
    auto const& legal = out.current_cell_legality;
    if (!g_obsRespectShroud || !out.in_match || !player || legal.state != 1
        || legal.match_id != out.match_id || out.match_id == 0) {
        out.exploration_state = 0;
        return;
    }

    long const frame = out.frame;
    bool const fresh = out.exploration_state != 1 || out.exploration_match_id != out.match_id
        || frame < out.exploration_frame || legal.frame > out.exploration_frame
        || lastHouse != player->ArrayIndex;
    if (!fresh && (remaining == 0 || frame - out.exploration_frame < 15))
        return;
    if (fresh) {
        lastHouse = player->ArrayIndex;
        remaining = 0;
        memset(out.unexplored_mask, 0, sizeof(out.unexplored_mask));
        auto const length = legal.width * legal.height;
        for (long i = 0; i < length; ++i) {
            if (!(legal.mask[i >> 3] & (1u << (i & 7))))
                continue;
            CellStruct const cell{static_cast<short>(legal.origin_x + i % legal.width),
                                  static_cast<short>(legal.origin_y + i / legal.width)};
            auto* const entry = map.TryGetCellAt(cell);
            if (entry && map.IsWithinUsableArea(entry, false)) {
                pending[remaining++] = i;
                out.unexplored_mask[i >> 3] |= static_cast<unsigned char>(1u << (i & 7));
            }
        }
        // Copy before the reveal scan removes already explored cells. Both
        // planes describe exactly the area used to compute exploration_total.
        memcpy(out.exploration_playable_mask, out.unexplored_mask, sizeof(out.exploration_playable_mask));
        out.exploration_match_id = out.match_id;
        out.exploration_cells = 0;
        out.exploration_total = remaining;
    }

    // Drop newly explored cells from the scan. Revisits, repair of shroud and
    // later re-reveals can never make a tile pay twice.
    long i = 0;
    while (i < remaining) {
        int const index = pending[i];
        CellStruct const cell{static_cast<short>(legal.origin_x + index % legal.width),
                              static_cast<short>(legal.origin_y + index / legal.width)};
        if (ObservationCellExplored(map.TryGetCellAt(cell))) {
            ++out.exploration_cells;
            out.unexplored_mask[index >> 3] &= static_cast<unsigned char>(~(1u << (index & 7)));
            pending[i] = pending[--remaining];
        } else {
            ++i;
        }
    }
    out.exploration_frame = frame;
    out.exploration_state = out.exploration_total > 0 ? 1 : 0;
}
