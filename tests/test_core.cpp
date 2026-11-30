// Headless checks of the terrain, ballistics, AI and match flow.
//
// Usage: mud_tests [matches]   (number of full CPU matches to play, default 6)

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "core/match.h"
#include "core/terrain.h"

using namespace mud;

namespace {

int g_failures = 0;

#define CHECK(cond, ...)                                       \
    do {                                                       \
        if (!(cond)) {                                         \
            ++g_failures;                                      \
            std::printf("  FAIL %s:%d: %s  ", __FILE__, __LINE__, #cond); \
            std::printf(__VA_ARGS__);                          \
            std::printf("\n");                                 \
        }                                                      \
    } while (0)

MatchSetup cpuSetup(int players, uint64_t seed, int wind, int rounds) {
    MatchSetup s;
    const Control skills[4] = {Control::CpuHard, Control::CpuNormal, Control::CpuEasy, Control::CpuHard};
    for (int i = 0; i < players; ++i) s.players.push_back(PlayerSetup{"P" + std::to_string(i), skills[i]});
    s.seed = seed;
    s.wind = wind;
    s.rounds = rounds;
    return s;
}

// No grain hangs in the air, and loose material is at rest on its slope.
int countUnstable(const Terrain& t, bool report = false) {
    int bad = 0;
    auto note = [&](int x, int y, uint8_t c, const char* why) {
        if (report && bad < 5) std::printf("    grain %d at (%d,%d) can %s\n", c, x, y, why);
        ++bad;
    };
    for (int y = 0; y < kWorldH - 1; ++y)
        for (int x = 0; x < kWorldW; ++x) {
            const uint8_t c = t.at(x, y);
            if (!c) continue;
            if (!t.solid(x, y + 1)) {
                note(x, y, c, "fall");
                continue;
            }
            if (!isMud(c) && !isLoose(c)) continue;
            for (int d : {-1, 1}) {
                const int nx = x + d;
                if (nx < 0 || nx >= kWorldW || t.solid(nx, y)) continue;
                if (!t.solid(nx, y + 1)) {
                    note(x, y, c, "slide");
                } else if (isMud(c)) {
                    const int nx2 = x + 2 * d;
                    if (nx2 >= 0 && nx2 < kWorldW && !t.solid(nx2, y) && !t.solid(nx2, y + 1)) note(x, y, c, "slide 2");
                }
            }
        }
    return bad;
}

void testTerrain() {
    std::printf("terrain generation and settling\n");
    for (int theme = 0; theme < 4; ++theme) {
        Terrain a, b;
        a.generate(1234 + uint64_t(theme), theme);
        b.generate(1234 + uint64_t(theme), theme);
        bool same = true;
        for (size_t i = 0; i < size_t(kWorldW) * kWorldH; ++i) same = same && a.cells()[i] == b.cells()[i];
        CHECK(same, "theme %d not deterministic", theme);
        CHECK(a.generation() != b.generation(), "generation ids must be unique");
        for (int x = 0; x < kWorldW; x += 7) {
            const int s = a.surface(x);
            CHECK(s >= kWorldH / 5 && s < kWorldH, "theme %d column %d surface %d", theme, x, s);
        }
        CHECK(countUnstable(a) == 0, "fresh terrain should be at rest");

        // Blow holes, drop mud and loose dirt, and settle: no grain may be
        // lost or created, and everything must come to rest.
        std::vector<Grain> removed;
        const int carved = a.carve(400.f, float(a.surface(400)), 40.f, &removed);
        CHECK(carved == int(removed.size()) && carved > 0, "carve reported %d, listed %d", carved, int(removed.size()));
        a.carve(640.f, float(a.surface(640) + 30), 30.f);  // undercut: the roof must fall in
        const int mud = a.addMud(900.f, float(a.surface(900) - 60), 35.f);
        CHECK(mud > 3000, "mud ball too small: %d", mud);
        int dropped = 0;
        for (int i = 0; i < 40; ++i) dropped += a.deposit(200.f + float(i) * 3.f, 100.f, kLooseFirst + 3, 6);
        CHECK(dropped == 240, "deposit placed %d of 240", dropped);
        const long before = a.countSolid();
        const int steps = a.settleAll();
        CHECK(!a.settling(), "did not settle in %d steps", steps);
        CHECK(a.countSolid() == before, "settling changed grain count %ld -> %ld", before, a.countSolid());
        CHECK(countUnstable(a) == 0, "theme %d: %d grains not at rest", theme, countUnstable(a, true));
    }
}

void testBallistics() {
    std::printf("ballistics\n");
    Match m(cpuSetup(2, 7, 0, 1));
    CHECK(m.wind() == 0.f, "wind should be off");
    for (int i = 0; i < 2; ++i) {
        const Tank& t = m.tanks()[size_t(i)];
        // Straight up comes straight back down on the shooter.
        std::vector<float> path;
        const ShotTrace up = m.traceShot(i, 90.f, 50.f, &path);
        CHECK(up.impact && up.tankHit == i, "tank %d vertical shot: impact=%d tank=%d", i, up.impact, up.tankHit);
        float top = 1e9f;
        for (size_t k = 1; k < path.size(); k += 2) top = std::min(top, path[k]);
        const float v = 0.5f * kMaxSpeed;
        const float expected = t.y - kPivotH - kBarrelLen - v * v / (2.f * kGravity);
        CHECK(std::fabs(top - expected) < 3.f, "apex %.1f, expected %.1f", top, expected);
        // A 45 degree lob toward the other tank lands inside the world, and
        // in still air a mirrored shot from the same spot flies the same way.
        const Tank& other = m.tanks()[size_t(1 - i)];
        const float lobAngle = other.x > t.x ? 45.f : 135.f;
        std::vector<float> a, b;
        const ShotTrace lob = m.traceShot(i, lobAngle, 60.f, &a);
        m.traceShot(i, 180.f - lobAngle, 60.f, &b);
        CHECK(lob.impact, "45 degree shot from tank %d should land", i);
        bool mirrored = true;
        for (size_t k = 0; k + 1 < std::min(a.size(), b.size()) && k < 60; k += 2)
            mirrored = mirrored && std::fabs((a[k] - t.x) + (b[k] - t.x)) < 0.01f && std::fabs(a[k + 1] - b[k + 1]) < 0.01f;
        CHECK(mirrored, "mirrored shots should be symmetric");
    }
}

void testAi() {
    std::printf("ai accuracy\n");
    int good = 0, total = 0;
    for (uint64_t seed = 1; seed <= 40; ++seed) {
        MatchSetup s = cpuSetup(2, seed, int(seed % 4), 1);
        s.players[0].control = Control::CpuHard;
        Match m(s);
        m.setAiNoise(false);
        // Run until the first CPU has fired; check where the shell lands.
        bool fired = false;
        int shooter = -1;
        ShotTrace predicted;
        for (int i = 0; i < 20000 && !fired; ++i) {
            if (m.phase() == Phase::Aiming) {
                shooter = m.active();
                const Tank& t = m.tanks()[size_t(shooter)];
                predicted = m.traceShot(shooter, t.angle, t.power);
            }
            m.update(kTick);
            for (const Event& e : m.takeEvents())
                if (e.type == EventType::Fire) fired = true;
        }
        CHECK(fired, "seed %llu: CPU never fired", (unsigned long long)seed);
        if (!fired) continue;
        const Tank& enemy = m.tanks()[size_t(1 - shooter)];
        const float d = std::hypot(predicted.x - enemy.x, predicted.y - (enemy.y - 6.f));
        ++total;
        if (predicted.impact && (predicted.tankHit == 1 - shooter || d < 22.f)) ++good;
    }
    std::printf("  %d of %d first shots on target with no aiming error\n", good, total);
    CHECK(good * 100 >= total * 85, "only %d of %d on target", good, total);
}

// A human turn through the input calls: aim a mud ball onto the enemy and
// check it lands, uses ammo and buries the target.
void testHumanMud() {
    std::printf("human turn: mud ball buries the enemy\n");
    MatchSetup s;
    s.players = {PlayerSetup{"A", Control::Human}, PlayerSetup{"B", Control::Human}};
    s.wind = 0;
    s.rounds = 1;
    s.seed = 21;
    Match m(s);
    for (int i = 0; i < 2000 && !m.humanAiming(); ++i) m.update(kTick);
    CHECK(m.humanAiming(), "no human turn");
    const int me = m.active(), other = 1 - me;
    const Tank& target = m.tanks()[size_t(other)];
    float bestA = 90.f, bestP = 50.f, bestD = 1e9f;
    for (float a = 1.f; a < 180.f; a += 1.f)
        for (float p = 10.f; p <= 100.f; p += 0.5f) {
            const ShotTrace tr = m.traceShot(me, a, p);
            if (!tr.impact) continue;
            const float d = tr.tankHit == other ? 0.f : std::hypot(tr.x - target.x, tr.y - target.y);
            if (d < bestD) {
                bestD = d;
                bestA = a;
                bestP = p;
            }
        }
    CHECK(bestD < 10.f, "no shot reaches the enemy (best miss %.1f)", bestD);
    const Tank& t = m.tanks()[size_t(me)];
    m.adjustAim(bestA - t.angle, bestP - t.power);
    m.selectWeapon(int(Weapon::Mud));
    CHECK(t.weapon == int(Weapon::Mud), "mud ball not selected");
    const int ammo = t.ammo[size_t(Weapon::Mud)];
    m.fire();
    bool splat = false;
    int clodsSeen = 0;
    for (int i = 0; i < 6000 && !(m.phase() == Phase::Aiming && m.active() == other); ++i) {
        m.update(kTick);
        clodsSeen = std::max(clodsSeen, int(m.clods().size()));
        for (const Event& e : m.takeEvents()) splat = splat || e.type == EventType::MudSplat;
    }
    CHECK(splat, "mud ball never landed");
    CHECK(clodsSeen > 0, "mud ball should splash clods around");
    CHECK(m.tanks()[size_t(me)].ammo[size_t(Weapon::Mud)] == ammo - 1, "mud ammo not used");
    CHECK(m.phase() == Phase::Aiming && m.active() == other, "turn did not pass to the other player");
    const bool covered = m.buried(other) || m.terrain().solid(int(target.x), int(target.y - 7.f));
    CHECK(covered, "target should be buried in mud");
    CHECK(countUnstable(m.terrain()) == 0, "terrain should be at rest after the turn");
}

// Plays the match until `who` is aiming, collecting the events on the way.
std::vector<Event> runUntilAiming(Match& m, int who) {
    std::vector<Event> events;
    for (int i = 0; i < 8000 && !(m.phase() == Phase::Aiming && m.active() == who); ++i) {
        m.update(kTick);
        for (const Event& e : m.takeEvents()) events.push_back(e);
    }
    return events;
}

const Event* findEvent(const std::vector<Event>& events, EventType type) {
    for (const Event& e : events)
        if (e.type == type) return &e;
    return nullptr;
}

// Heaps mud on a tank until, once it has settled, the tank is covered (wet
// mud slumps off open ground, so it can take a few heaps).
void bury(Match& m, int tank) {
    const Tank& t = m.tanks()[size_t(tank)];
    for (int k = 0; k < 8 && !m.covered(tank); ++k) {
        m.terrain().addMud(t.x, t.y - 8.f, 30.f + 4.f * float(k));
        m.terrain().settleAll();
    }
}

int mudAround(const Match& m, const Tank& t) {
    int n = 0;
    for (int y = int(t.y) - 30; y < int(t.y); ++y)
        for (int x = int(t.x) - 20; x <= int(t.x) + 20; ++x) n += isMud(m.terrain().at(x, y)) ? 1 : 0;
    return n;
}

// Burial has a price: a covered tank suffocates every turn (credited to
// whoever buried it), a shell fired from inside dirt backfires, and the mud
// scoop digs a tank out by throwing the mud away.
void testBurial() {
    std::printf("burial: suffocation, backfire and the mud scoop\n");
    MatchSetup s;
    s.players = {PlayerSetup{"A", Control::Human}, PlayerSetup{"B", Control::Human}};
    s.wind = 0;
    s.rounds = 1;
    s.seed = 21;
    Match m(s);
    for (int i = 0; i < 2000 && !m.humanAiming(); ++i) m.update(kTick);
    const int me = m.active(), other = 1 - me;
    const Tank& mine = m.tanks()[size_t(me)];
    const Tank& theirs = m.tanks()[size_t(other)];

    // Bury the other tank during my turn, then fire a harmless shot.
    bury(m, other);
    m.terrain().settleAll();
    CHECK(m.covered(other), "a tank under a mud heap should count as covered");
    CHECK(!m.covered(me), "my tank is in the open");
    CHECK(!m.available(me, int(Weapon::Scoop)), "nothing to scoop in the open");
    float bestA = 90.f, bestP = 50.f, bestD = -1.f;
    for (float a = 1.f; a < 180.f; a += 2.f)
        for (float p = 20.f; p <= 80.f; p += 2.f) {
            const ShotTrace tr = m.traceShot(me, a, p);
            if (!tr.impact || tr.tankHit >= 0) continue;
            const float d = std::min(std::fabs(tr.x - mine.x), std::fabs(tr.x - theirs.x));
            if (d > bestD) {
                bestD = d;
                bestA = a;
                bestP = p;
            }
        }
    m.adjustAim(bestA - mine.angle, bestP - mine.power);
    m.fire();
    std::vector<Event> ev = runUntilAiming(m, other);
    const Event* suffocate = findEvent(ev, EventType::Suffocate);
    CHECK(suffocate && suffocate->tank == other, "the covered tank should suffocate at the start of its turn");
    CHECK(std::fabs(theirs.health - (kMaxHealth - kSuffocation)) < 0.01f, "suffocation should cost %.0f HP (health %.1f)",
          double(kSuffocation), double(theirs.health));
    CHECK(theirs.buriedBy == me && theirs.lastHitBy == me, "suffocation should be credited to whoever buried it");

    // The buried tank scoops itself out; the mud lands somewhere else.
    CHECK(m.available(other, int(Weapon::Scoop)), "a buried tank should be able to scoop");
    m.selectWeapon(int(Weapon::Scoop));
    CHECK(theirs.weapon == int(Weapon::Scoop), "mud scoop not selected");
    const int mudBefore = mudAround(m, theirs);
    const float hpBefore = theirs.health;
    m.adjustAim((theirs.x < mine.x ? 45.f : 135.f) - theirs.angle, 70.f - theirs.power);
    m.fire();
    ev = runUntilAiming(m, me);
    const Event* scoop = findEvent(ev, EventType::Scoop);
    CHECK(scoop && scoop->amount >= float(kMinScoop), "the scoop should pick up mud");
    CHECK(findEvent(ev, EventType::MudSplat), "the scooped mud should land as a mud ball");
    CHECK(!findEvent(ev, EventType::Backfire), "a scoop never backfires");
    const int mudAfter = mudAround(m, theirs);
    std::printf("  scooped %.0f cells; mud around the tank %d -> %d\n", scoop ? double(scoop->amount) : 0.0, mudBefore,
                mudAfter);
    CHECK(mudAfter * 2 < mudBefore, "the scoop should clear most of the mud around the tank");
    CHECK(theirs.health >= hpBefore, "scooping should not hurt the scooper");

    // Now bury me and fire a shell: it blows up in the barrel.
    bury(m, me);
    m.terrain().settleAll();
    CHECK(m.buried(me), "my muzzle should be in the mud");
    m.selectWeapon(int(Weapon::Shell));
    m.fire();
    ev = runUntilAiming(m, other);
    CHECK(findEvent(ev, EventType::Backfire), "a shell fired from inside mud should backfire");
    std::printf("  backfire left the shooter at %.0f HP\n", double(mine.health));
    CHECK(mine.health <= kMaxHealth - 20.f, "a backfire should hurt the shooter (health %.1f)", double(mine.health));
}

// A tank left with less than half its base on the ground slides off the
// overhang, and one on its starting pad stays put.
void testSlide() {
    std::printf("tanks slide off overhangs\n");
    MatchSetup s;
    s.players = {PlayerSetup{"A", Control::Human}, PlayerSetup{"B", Control::Human}};
    s.wind = 0;
    s.rounds = 1;
    s.seed = 21;
    Match m(s);
    for (int i = 0; i < 2000 && !m.humanAiming(); ++i) m.update(kTick);
    const int me = m.active();
    const Tank& t = m.tanks()[size_t(me)];
    const float x0 = t.x, y0 = t.y;
    for (int i = 0; i < 240; ++i) m.update(kTick);
    CHECK(t.x == x0 && t.y == y0 && !t.sliding, "a tank on its pad should not move");
    CHECK(m.footing(me) >= 0.99f, "a tank on its pad should stand on its whole base (%.2f)", double(m.footing(me)));

    // Blow away the ground under the right part of the treads.
    const float side = t.x < float(kWorldW) / 2.f ? 1.f : -1.f;
    m.terrain().carve(t.x + side * 12.f, t.y + 8.f, 16.f);
    CHECK(m.footing(me) < 0.5f, "the carve should leave less than half the base (%.2f)", double(m.footing(me)));
    bool slid = false;
    for (int i = 0; i < 1200; ++i) {
        m.update(kTick);
        slid = slid || t.sliding;
    }
    std::printf("  slid from x %.0f to %.0f, y %.0f to %.0f; footing %.2f; health %.0f\n", double(x0), double(t.x),
                double(y0), double(t.y), double(m.footing(me)), double(t.health));
    CHECK(slid, "the tank should have slid");
    // At least a point of health per pixel slid sideways (drops add more, and so does a fall).
    CHECK(t.health <= kMaxHealth - std::fabs(t.x - x0), "sliding should cost health (%.0f HP after %.0f px)",
          double(t.health), double(std::fabs(t.x - x0)));
    CHECK((t.x - x0) * side > 2.f && t.y > y0, "the tank should slide toward the overhang and down");
    CHECK(!t.sliding && !t.falling && m.footing(me) >= 0.5f, "the tank should come to rest with a proper footing");
}

// A CPU that starts its turn buried digs itself out with the scoop.
void testCpuScoops() {
    std::printf("buried CPU uses the mud scoop\n");
    Match m(cpuSetup(2, 7, 0, 1));
    const int who = m.active();
    bury(m, who);
    m.terrain().settleAll();
    CHECK(m.covered(who), "the CPU tank should be covered");
    int weapon = -1;
    for (int i = 0; i < 8000 && weapon < 0; ++i) {
        m.update(kTick);
        for (const Event& e : m.takeEvents())
            if (e.type == EventType::Fire && e.tank == who) weapon = e.weapon;
    }
    CHECK(weapon == int(Weapon::Scoop), "a buried CPU should scoop (it fired weapon %d)", weapon);
}

// A heavy shell into open ground: most of the crater must come back down as
// loose soil around it rather than vanish.
void testDirtThrown() {
    std::printf("blast dirt is thrown out and lands\n");
    MatchSetup s;
    s.players = {PlayerSetup{"A", Control::Human}, PlayerSetup{"B", Control::Human}};
    s.wind = 0;
    s.rounds = 1;
    s.seed = 33;
    Match m(s);
    for (int i = 0; i < 2000 && !m.humanAiming(); ++i) m.update(kTick);
    const int me = m.active();
    const Tank& a = m.tanks()[0];
    const Tank& b = m.tanks()[1];
    const float goal = (a.x + b.x) * 0.5f;  // open ground between the tanks
    float bestA = 90.f, bestP = 50.f, bestD = 1e9f;
    for (float ang = 1.f; ang < 180.f; ang += 1.f)
        for (float p = 10.f; p <= 100.f; p += 1.f) {
            const ShotTrace tr = m.traceShot(me, ang, p);
            if (!tr.impact || tr.tankHit >= 0) continue;
            if (std::fabs(tr.x - goal) < bestD) {
                bestD = std::fabs(tr.x - goal);
                bestA = ang;
                bestP = p;
            }
        }
    const Tank& t = m.tanks()[size_t(me)];
    m.adjustAim(bestA - t.angle, bestP - t.power);
    m.selectWeapon(int(Weapon::Heavy));
    auto looseCount = [&] {
        long n = 0;
        for (size_t k = 0; k < size_t(kWorldW) * kWorldH; ++k) n += isLoose(m.terrain().cells()[k]) ? 1 : 0;
        return n;
    };
    const long before = m.terrain().countSolid(), looseBefore = looseCount();
    m.fire();
    float carved = 0.f;
    for (int i = 0; i < 6000 && !(m.phase() == Phase::Aiming && m.active() != me); ++i) {
        m.update(kTick);
        for (const Event& e : m.takeEvents())
            if (e.type == EventType::Explode) carved += e.amount;
    }
    CHECK(carved > 1000.f, "heavy shell carved only %.0f cells", carved);
    const long after = m.terrain().countSolid();
    const float kept = float(after - (before - long(carved))) / std::max(1.f, carved);
    const float loose = float(looseCount() - looseBefore) / std::max(1.f, carved);
    std::printf("  carved %.0f cells; %.0f%% came back down as loose soil\n", carved, loose * 100.f);
    CHECK(kept >= 0.75f && loose >= 0.75f, "only %.0f%% of the crater landed again", kept * 100.f);
}

void testMatches(int count) {
    std::printf("full CPU matches\n");
    for (int i = 0; i < count; ++i) {
        const uint64_t seed = 100 + uint64_t(i);
        const int players = 2 + i % 3;
        Match m(cpuSetup(players, seed, 1 + i % 3, 3));
        const auto start = std::chrono::steady_clock::now();
        float simTime = 0.f;
        int shots = 0, explosions = 0, splats = 0, suffocations = 0, scoops = 0, backfires = 0;
        long maxLoose = 0;
        while (m.phase() != Phase::MatchOver && simTime < 4000.f) {
            m.update(1.f / 30.f);
            simTime += 1.f / 30.f;
            for (const Event& e : m.takeEvents()) {
                shots += e.type == EventType::Fire;
                explosions += e.type == EventType::Explode;
                splats += e.type == EventType::MudSplat;
                suffocations += e.type == EventType::Suffocate;
                scoops += e.type == EventType::Scoop;
                backfires += e.type == EventType::Backfire;
            }
            if (m.phase() == Phase::RoundOver) {
                long loose = 0;
                const uint8_t* c = m.terrain().cells();
                for (size_t k = 0; k < size_t(kWorldW) * kWorldH; ++k) loose += isLoose(c[k]) ? 1 : 0;
                maxLoose = std::max(maxLoose, loose);
                m.nextRound();
            }
            for (const Tank& t : m.tanks())
                CHECK(std::isfinite(t.x) && t.y >= 0.f && t.y <= float(kWorldH), "tank out of the world");
        }
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        int wins = 0;
        for (const PlayerScore& sc : m.scores()) wins += sc.roundWins;
        std::printf("  seed %llu, %d players: %d shots, %d blasts, %d mud, %d suffocations, %d scoops, %d backfires, "
                    "%.0f s of play in %.2f s, winner %d, loose dirt %ld\n",
                    (unsigned long long)seed, players, shots, explosions, splats, suffocations, scoops, backfires, simTime,
                    secs, m.matchWinner(), maxLoose);
        CHECK(m.phase() == Phase::MatchOver, "seed %llu did not finish", (unsigned long long)seed);
        CHECK(wins <= m.rounds(), "%d round wins in %d rounds", wins, m.rounds());
        CHECK(explosions > 0 && maxLoose > 0, "blasts should leave loose dirt around");
    }
}

}  // namespace

int main(int argc, char** argv) {
    const int matches = argc > 1 ? std::atoi(argv[1]) : 6;
    testTerrain();
    testBallistics();
    testAi();
    testHumanMud();
    testBurial();
    testSlide();
    testCpuScoops();
    testDirtThrown();
    testMatches(matches);
    if (g_failures) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all checks passed\n");
    return 0;
}
