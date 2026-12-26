#include "common.h"
#include "fa_test_api.h"

typedef struct {
    void    *next;
    void    *prev;
    void    *child0;
    void    *child1;
    uint8_t  pad[96];
} ScoutEnt;

static const char kEol2128[] =
    "_ZN18EntityOrderHelpers15EntityOrderListIJ13LogisticRobot17ConstructionRobot8Inserter"
    "8Roboport6Loader17AssemblingMachine17AgriculturalTower20OldAgriculturalTower7Furnace"
    "11MiningDrill10FluidWagon14ArtilleryWagon18InfinityCargoWagon10CargoWagon10Locomotive"
    "9Character6Boiler9Generator15BurnerGenerator7Reactor3Lab8LandMine14ArtilleryFlare"
    "19ArtilleryProjectile15ArtilleryTurret4Beam3Car13SpiderVehicle18TemporaryContainer"
    "15CharacterCorpse11CombatRobot12CaptureRobot6Corpse23ElectricEnergyInterface"
    "12EnemySpawner9Explosion21FlameThrowerExplosion11FluidStream11FluidTurret"
    "16FlyingTextEntity15FusionGenerator13FusionReactor4Gate13HeatInterface"
    "18HighlightBoxEntity17InfinityContainer12InfinityPipe16ItemRequestProxy12OffshorePump"
    "14ParticleSource11PowerSwitch10Projectile4Pump5Valve5Radar19ProgrammableSpeaker"
    "10RocketSilo16RocketSiloRocket8CargoPod16SmokeWithTrigger12SpeechBubble7Sticker"
    "6Turret17AsteroidCollector8Asteroid8Thruster10SpiderUnit4UnitEE6updateERSt5array"
    "INS_19ActiveEntitiesEntryELm68EEbRN27IntrusiveListImplementationI15UpdatableEntity"
    "vLb0ELb0EE8IteratorE";

int main(void) {
    int mode = getenv("FA_SCOUT") ? atoi(getenv("FA_SCOUT")) : 1;

    uint32_t cnt = 0;
    int flag = 0;
    uint64_t hlo = 0, hhi = 0;
    if (!fa_test_parse_eol_symbol(kEol2128, &cnt, &flag, &hlo, &hhi) ||
        cnt != 68U || flag != 1) {
        fprintf(stderr, "FAIL parse_eol_symbol cnt=%u flag=%d\n", cnt, flag);
        return 1;
    }
    // Inserter(2), AssemblingMachine(5), Furnace(8), Lab(20), Radar(54), Turret(62), AsteroidCollector(63), Asteroid(64)
    if (!((hlo >> 2) & 1ULL) || !((hlo >> 5) & 1ULL) || !((hlo >> 8) & 1ULL) ||
        !((hlo >> 20) & 1ULL) || !((hlo >> 54) & 1ULL) || !((hlo >> 62) & 1ULL) ||
        !((hlo >> 63) & 1ULL) || !((hhi >> 0) & 1ULL)) {
        fprintf(stderr, "FAIL hot_list_mask lo=0x%lx hi=0x%lx\n",
                (unsigned long)hlo, (unsigned long)hhi);
        return 1;
    }

    fa_test_setup_fake_eol(4, 0x58, 0x50);

    uint8_t arr[4 * 0x58];
    memset(arr, 0, sizeof(arr));
    void **sent = (void **)arr;
    sent[0] = sent;
    sent[1] = sent;

    const int N = 256;
    ScoutEnt *ents[256];
    for (int i = 0; i < N; i++) {
        ents[i] = (ScoutEnt *)calloc(1, sizeof(ScoutEnt));
        ents[i]->child0 = calloc(1, 64);
        ents[i]->child1 = calloc(1, 128);
    }
    for (int i = 0; i < N; i++) {
        ents[i]->next = (i + 1 < N) ? (void *)ents[i + 1] : (void *)sent;
        ents[i]->prev = (i > 0) ? (void *)ents[i - 1] : (void *)sent;
    }
    sent[0] = ents[0];
    sent[1] = ents[N - 1];
    *(uint32_t *)(arr + 0x50) = (uint32_t)N;

    void *iter = ents[0];
    for (int t = 0; t < 4; t++) {
        iter = ents[0];
        fa_test_scout_begin_eol(arr, &iter);
        for (int i = 0; i < N; i++) {
            iter = ents[i];
            if ((i & 31) == 31) __builtin_ia32_pause();
        }
        fa_test_scout_end_eol();
    }

    for (int i = 0; i < N; i++) {
        free(ents[i]->child0);
        free(ents[i]->child1);
        free(ents[i]);
    }
    if (fa_test_check_heap() != 0) {
        fprintf(stderr, "FAIL heap check\n");
        return 1;
    }
    printf("PASS scout_eol mode=%d (cnt=%u hlo=0x%lx hhi=0x%lx)\n",
           mode, cnt, (unsigned long)hlo, (unsigned long)hhi);
    return 0;
}
