// ---------------------------------------------------------------------------
// Landing watch ("No fall damage")
// ---------------------------------------------------------------------------
// Fall damage is applied by the game's own landing handler and the damage
// number lives server-side: the avatar's Python __dict__ mirror is what this
// overlay reads, and the client owns no field that suppresses the hit. There is
// no writable descent, gravity, fall-immunity or damage attribute on the entity
// (+0x1C is a display copy the server rewrites, +0x28 is a per-entity constant),
// and in-place PyLong writes are not on the table - values below 257 are
// interned by the interpreter, so poking one would rewrite that number
// process-wide.
//
// So the option measures instead of pretending. With it on, every landing is
// timed against the measured peak descent and the hp before and after: the
// answer to "how much damage does this build actually do at 52 m/s" ends up on
// screen and in the status log instead of being guessed at. Nothing in this
// path writes to the game.
char g_landStatus[192] = "no landing recorded this session";

struct LandingWatch {
    bool    prevAir = false;
    float   peakFall = 0.0f;
    int32_t hpBefore = -1;
};
LandingWatch g_landWatch;
int g_landCount = 0;

void UpdateLandingWatch(const EntityList& entities, const Settings& s)
{
    if (!s.noFallDamage) {
        g_landWatch.prevAir = false;
        g_landWatch.peakFall = 0.0f;
        g_landWatch.hpBefore = -1;
        return;
    }

    const Entity* self = nullptr;
    for (const auto& e : entities.items) {
        if (e.id == s.localPlayerId) {
            self = &e;
            break;
        }
    }
    if (!self) {
        g_landWatch.prevAir = false;
        g_landWatch.peakFall = 0.0f;
        g_landWatch.hpBefore = -1;
        return;
    }

    const bool airborne = (self->airPhase == 2 || self->airPhase == 3);
    if (airborne) {
        if (self->fallRate > g_landWatch.peakFall)
            g_landWatch.peakFall = self->fallRate;
        if (g_landWatch.hpBefore < 0 && self->hasHpField)
            g_landWatch.hpBefore = self->hp;
    } else if (g_landWatch.prevAir) {
        ++g_landCount;
        const double mps = static_cast<double>(g_landWatch.peakFall) * 0.1;
        if (g_landWatch.hpBefore >= 0 && self->hasHpField) {
            std::snprintf(g_landStatus, sizeof(g_landStatus),
                          "#%d  peak %.1f m/s  hp %d -> %d (%+d)",
                          g_landCount, mps, g_landWatch.hpBefore,
                          self->hp, self->hp - g_landWatch.hpBefore);
            std::printf("fall: landing #%d peak %.1f m/s  hp %d -> %d (%+d)\n",
                        g_landCount, mps, g_landWatch.hpBefore,
                        self->hp, self->hp - g_landWatch.hpBefore);
        } else {
            std::snprintf(g_landStatus, sizeof(g_landStatus),
                          "#%d  peak %.1f m/s  hp not published",
                          g_landCount, mps);
            std::printf("fall: landing #%d peak %.1f m/s  hp not published\n",
                        g_landCount, mps);
        }
    }

    g_landWatch.prevAir = airborne;
    if (!airborne) {
        g_landWatch.peakFall = 0.0f;
        g_landWatch.hpBefore = -1;
    }
}

// Synthesizes a stance- and gait-accurate 3D world-space skeleton for distant
// or LOD-culled characters whose live ModelSkeletal bone palette is no longer
// streamed by NeoX. Matches standing, crouched, prone/downed, and parachuting
// proportions cleanly against the entity's ground contact point & body height.
