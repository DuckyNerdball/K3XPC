// CUSTOM CONTROLS: one button with several actions (pad_map.h), as in K2XPC, with Killzone 3's 84 actions. The engine asks for every action by itself, so one press would do all of them. Here each press is given to what the player means by it:
//   - something to use is in reach (its prompt is on the screen): the press uses it and does nothing else, until the button is let go. Which action uses it, the thing itself says (Use, as a rule);
//   - a weapon to pick up is in reach: holding picks it up, as ever, and a short press does the button's other actions when it is let go;
//   - at a mounted gun or in a vehicle, with the button that gets one out also on something else that means something there: a press does the other thing at once, holding it for HOLD_MS gets one out;
//     a gun that has to be reloaded counts reloading as such a thing, others do not. Crouching never counts, unlike in Killzone 2: a gun here takes the wish (control word +264, bit 0x20) and does nothing with it, only soldiers on foot read it;
//   - if that other thing is one that is held (a trigger, the grips of a valve or a charge), another button gets one out: circle, or the first after it that does nothing there.
// Actions that the game itself has on one button (Use and DoItNow, reloading and picking up ..) stay together. Everything else is as with separate buttons. No engine and no game in here: tests/pad/test_share.cpp.
#pragma once
#include <cstdint>
#include <cstring>
#include <initializer_list>
struct PadShare {
    static constexpr int FNS = 84, BUTTONS = 16; static constexpr uint64_t HOLD_MS = 450, PICK_MS = 300; // the engine picks a weapon up after 0.3 s (6979B4)
    struct Set { // a set of actions
        uint64_t lo = 0, hi = 0; constexpr bool has(int f) const { return f >= 0 && (f < 64 ? lo >> f : hi >> (f - 64)) & 1; } constexpr explicit operator bool() const { return lo | hi; }
        constexpr void add(int f) { if (f >= 0 && f < FNS) (f < 64 ? lo : hi) |= 1ull << (f & 63); }
        constexpr Set operator&(Set o) const { return { lo & o.lo, hi & o.hi }; } constexpr Set operator|(Set o) const { return { lo | o.lo, hi | o.hi }; } constexpr Set operator~() const { return { ~lo, ~hi }; }
    };
    static constexpr Set of(std::initializer_list<int> l) { Set s; for (int f : l) s.add(f); return s; }
    enum : int { USE_FN = 6, PICK = 7, CROUCH = 12, NOWHERE = -1 };
    enum : signed char { NOBODY, USE, WAIT, HOLD, GONE };                                         // who has the press
    struct In {
        const uint32_t* raw; const signed char* button, * game;                                    // the engine's word for each button, 3 pressed, 1 held, 2 let go, 4 ignored; the button of each action, the player's and the game's own
        Set asked; int leave;                                                                      // the actions it asked for since the last tick; the one of them that gets the player out of what he holds or drives, -1 none
        bool foot; Set near_use; bool near_weapon, picked, reloads, crouch_toggles, sprint_toggles; uint64_t now; // near_use: the actions of the things in reach
    };
    bool own[FNS]{}; uint32_t val[FNS]{};                                                         // what to answer in place of the button
    bool ride = false;                                                                            // at a gun, a valve or in a vehicle
    signed char claim[BUTTONS]{}; bool took[BUTTONS]{}; uint64_t since[BUTTONS]{}; Set after;     // took: held long enough to pick a weapon up, letting go does nothing more
    Set given[BUTTONS]{};                                                                         // the actions a press on something to use was for: they keep it until it is let go, although the player is no longer on foot then (an engineer who repairs, K3XPC's issue 50)

    void clear() { *this = {}; }

    void tick(const In& in) {
        constexpr Set LEAVES = of({ 6, 18, 42 }), GRIPS = of({ 30, 31 }), DRIVING = of({ 37, 38, 39, 45, 46, 49, 52, 53, 54, 55 }), RELOAD = of({ 10, 11 }), CROUCHES = of({ 12, 13, 14 }), GUN = of({ 62, 63, 64, 65, 66, 67 }),
            RIDES = GRIPS | GUN | DRIVING | of({ 33, 34, 35, 36, 42, 56, 57 }),
            HELD = GRIPS | DRIVING | of({ 0, 1, 33, 34, 35, 36, 50, 51, 56, 57, 62, 64, 65, 66, 67 }),
            HERE = HELD | of({ 2, 43, 44, 47, 48, 58, 59, 60, 61, 63, 68 });            // what means something at a gun, a valve or in a vehicle; some more is asked for there and does nothing
        const Set USES = of({ 6, 18 }) | in.near_use, THERE = in.reloads ? HERE | RELOAD : HERE;
        const Set TAPS = of({ 3, 5, 6, 15, 17, 18, 19, 20, 21, 24, 75, 77, 78, 79, 80 }) | in.near_use | (in.crouch_toggles ? CROUCHES : Set{}) | (in.sprint_toggles ? of({ 4 }) : Set{});
        memset(own, 0, sizeof own);
        auto on = [&](int b) { Set s; for (int f = 0; f < FNS; f++) if (in.button[f] == b) s.add(f); return s; };
        auto say = [&](Set s, uint32_t v) { for (int f = 0; f < FNS; f++) if (s.has(f)) { own[f] = true; val[f] = v; } };
        auto along = [&](Set s) { Set r = s; for (int f = 0; f < FNS; f++) if (s.has(f) && in.game[f] >= 0) for (int g = 0; g < FNS; g++) if (in.game[g] == in.game[f]) r.add(g); return r; }; // with all that the game has on the same buttons
        const bool rides = !in.foot && (in.asked & RIDES); if (in.foot || rides) ride = rides;
        const int leave = in.leave, out = leave >= 0 && leave < FNS ? in.button[leave] : -1; const Set way = leave >= 0 ? of({ leave }) : Set{};
        const Set others = rides && out >= 0 ? on(out) & in.asked & THERE & ~along(way) : Set{};
        int alt = -1; if (others & HELD) for (int b : { 1, 2, 0, 3, 12, 14, 15, 13, 10, 11 }) if (alt < 0 && !(on(b) & in.asked & THERE)) alt = b;
        for (int b = 0; b < BUTTONS; b++) if (in.raw[b] == 3) {
            const Set mine = on(b); claim[b] = NOBODY; since[b] = in.now; took[b] = false; given[b] = {};
            if (in.foot) claim[b] = in.near_weapon && mine.has(PICK) && (mine & TAPS & ~along(of({ PICK }))) ? WAIT : mine & in.near_use ? USE : NOBODY, given[b] = claim[b] == USE ? along(mine & USES) : Set{};
            else if (rides) claim[b] = b == alt ? GONE : b != out || alt >= 0 ? NOBODY : others ? HOLD : USE;
        }
        if (alt >= 0) say(way, in.raw[alt]);
        for (int b = 0; b < BUTTONS; b++) { const Set mine = on(b); const bool down = in.raw[b] & 1;
            if (claim[b] == USE) say(mine & ~(LEAVES | way | GRIPS | DRIVING | given[b] | along(mine & (in.foot ? USES : way))), 0);
            else if (claim[b] == GONE) say(mine & ~(b == alt ? way : Set{}), 0);
            else if (claim[b] == HOLD) { say(way, 0); if (down && in.now - since[b] >= HOLD_MS) { say(way, 3); claim[b] = GONE; } }
            else if (claim[b] == WAIT) {
                took[b] |= in.picked || in.now - since[b] >= PICK_MS; say(took[b] ? mine & ~of({ PICK }) : mine & TAPS, 0); if (mine & in.near_use) say(mine & RELOAD, 0); // using is no reloading
                if (in.raw[b] == 2 && !took[b]) { const Set now = mine & in.near_use ? mine & USES : mine & TAPS & ~USES; say(now, 3); after = now; if (!down) claim[b] = NOBODY; continue; }
            }
            if (!down) claim[b] = NOBODY; }
        if (after) { bool fresh = false; for (int f = 0; f < FNS; f++) fresh |= after.has(f) && own[f] && val[f] == 3; if (!fresh) { say(after, 2); after = {}; } }
    }
};
