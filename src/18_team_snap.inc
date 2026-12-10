// ---------------------------------------------------------------------------
// Team snap
//
// The last unknown that actually costs rounds. There is no team field yet, and
// the aim paths had no friendly gate until the handle list landed - and the
// handle list only covers people whose account string the client holds, which
// turns out to be nobody but the local player.
//
// So: dump the raw record of every character, twice, eight seconds apart. A
// field that is a team id has to survive both rounds unchanged, hold two or
// three distinct values across the cast, and split the cast into groups of
// similar size. Whatever the local player himself carries is his team by
// definition, so the split does not need to be guessed - it is anchored on him.
// ---------------------------------------------------------------------------
void WriteTeamSnap(const EntityList& entities, uint32_t localId, int round)
{
    std::string path = DumpPath();
    const size_t slash = path.find_last_of("\\/");
    if (slash != std::string::npos)
        path.resize(slash + 1);
    path += "rosesp_teamsnap.txt";

    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), round == 0 ? "w" : "a") != 0 || !f)
        return;

    constexpr SIZE_T kWindow = 0x800;
    std::vector<uint8_t> buf(kWindow);

    std::fprintf(f, "round %d  local %u  ents %zu\n",
                 round, localId, entities.items.size());

    for (const auto& e : entities.items) {
        if (!IsCharacter(e, localId) || e.synthetic || !e.address)
            continue;
        SIZE_T got = 0;
        ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(e.address),
                          buf.data(), kWindow, &got);
        if (got < 64)
            continue;
        std::fprintf(f, "ent %u h %.1f d %.1f bytes %zu\n", e.id,
                     static_cast<double>(e.bodyHeight),
                     static_cast<double>(e.distance),
                     static_cast<size_t>(got));
        for (size_t i = 0; i < got; i += 32) {
            const size_t n = (std::min)(static_cast<size_t>(32), got - i);
            for (size_t k = 0; k < n; ++k)
                std::fprintf(f, "%02X", buf[i + k]);
            std::fprintf(f, "\n");
        }
    }
    std::fclose(f);
}
