/* Cheat: seven accessories.
 *
 * The record of a character has room for the weapon and seven accessories, and the game adds up all of them. Only the
 * Equipment screen stops at four. While its second page is up, the rows of that screen stand for slots 5 to 7: the
 * functions it calls get another slot number, told apart by their return address.
 * Clean Steam ffxiiiimg.exe (SHA-256 0E48F3F3...06EB75). How the parts fit together was learned from XRC (refs/XRC,
 * Unlicense), "Accessorize". */
#include "ff13_cheats.h"
#include "rt.h"

#define VA_PARTY        0x0282B230u
#define OFF_RECORDS     0x8BE0u
#define RECORD_SIZE     0x0F30u
#define OFF_FLAGS       0x0C6Cu     /* bit 0: the character is there */
#define OFF_EQUIPMENT   0x0D88u     /* 8 item ids: weapon, accessories 1..7 */
#define VA_SET_EQUIP    0x00B6BE30u
#define VA_SHOW_MEMBER  0x009AABB0u
#define VA_SLOT_COUNT   0x00B6BDB0u
#define SCREEN_EQUIP    4u
#define EMPTY           0xFFFFFFFFu
#define GAME_SLOTS      4u
#define EXTRA_SLOTS     3u

#define OFF_PASSIVE_IDS     0x104u  /* the object of 0x00B4E410 */
#define OFF_PASSIVE_STATS   0x004u
#define PASSIVE_STATS_SIZE  0x100u
#define OFF_ABILITIES       0x128u
#define ABILITIES_SIZE      0x070u
#define OFF_ABILITY_COUNT   0x294u
#define OFF_SHOWN_COUNT     0x298u
#define PASSIVE_OBJECT_SIZE 0x2A0u
#define PASSIVE_LIST_MAX    7u

/* Lightning, Snow, Sazh, Fang, Vanille, Hope */
static const uint8_t k_party[6] = { 13, 16, 14, 9, 17, 11 };

/* Game thread only */
static int      g_second_page = 0;
static int      g_in_screen   = 0;
static uint32_t g_screen      = 0;  /* the Equipment screen's object */
static uint32_t g_seen_switch = 0;
static int      g_was_on      = 0;  /* the cheat was on since the start and its items are still equipped */

/* Shared with the overlay */
static uint32_t g_switch_count = 0;
static int      g_shown_page   = -1;
static uint64_t g_shown_frame  = 0;

int rt_accessories_page(void) {
    if (rt_d3d9_get_present_count() > __atomic_load_n(&g_shown_frame, __ATOMIC_ACQUIRE) + 10u) return -1;
    return __atomic_load_n(&g_shown_page, __ATOMIC_ACQUIRE);
}

void rt_accessories_switch_page(void) { __atomic_add_fetch(&g_switch_count, 1u, __ATOMIC_RELEASE); }

static int second_page(void) { return g_second_page && g_in_screen; }

/* Calls that mean "the row on the screen". The others read the whole equipment and stay as they are. */
static int from_screen(uint32_t ret) {
    switch (ret) {
    case 0x009AB0DCu: case 0x009AA2BFu: case 0x009AB60Du:                   /* getEquip: rows, chosen row */
    case 0x009A6F48u: case 0x009A6FECu: case 0x009A7021u: case 0x009A981Fu: /* setEquip: optimize, equip */
    case 0x009AB091u: case 0x00B2698Cu:                                     /* slot count */
        return 1;
    default:
        return 0;
    }
}

static int row_of_second_page(uint32_t ret, uint32_t slot) {
    return second_page() && slot >= 1u && slot <= GAME_SLOTS && from_screen(ret);
}

void rt_wrap_B6BF60(CPU *c, void (*orig)(CPU *)) {
    const uint32_t esp = c->r[4], slot = M32(esp + 12u);
    if (!row_of_second_page(M32(esp), slot)) { orig(c); return; }
    if (slot > EXTRA_SLOTS) {               /* the fourth row has no slot 8 */
        const uint32_t out = M32(esp + 4u);
        M32(out) = EMPTY;
        c->r[0] = out;
        c->r[4] = esp + 4u;
        return;
    }
    M32(esp + 12u) = slot + GAME_SLOTS;
    orig(c);
    M32(esp + 12u) = slot;                  /* the caller owns its arguments */
}

void rt_wrap_B6BE30(CPU *c, void (*orig)(CPU *)) {
    const uint32_t esp = c->r[4], slot = M32(esp + 8u);
    if (!row_of_second_page(M32(esp), slot)) { orig(c); return; }
    if (slot > EXTRA_SLOTS) { c->r[4] = esp + 4u; return; }
    M32(esp + 8u) = slot + GAME_SLOTS;
    orig(c);
    M32(esp + 8u) = slot;
}

void rt_wrap_B6BDB0(CPU *c, void (*orig)(CPU *)) {
    const uint32_t ret = M32(c->r[4]);
    orig(c);
    if (g_in_screen && from_screen(ret)) c->r[0] = g_second_page ? EXTRA_SLOTS : GAME_SLOTS;
}

void rt_wrap_9A9840(CPU *c, void (*orig)(CPU *)) {
    uint32_t chosen = 0, slot = 0;
    if (second_page() && rt_mem_is_valid_ptr(c->r[1] + 0xA0u, 4u)) {
        const uint32_t rows = M32(c->r[1] + 0xA0u);
        if (rt_mem_is_valid_ptr(rows + 0xE4u, 4u)) {
            slot = M32(rows + 0xE4u);
            if (slot >= 1u && slot <= EXTRA_SLOTS) chosen = rows + 0xE4u;
        }
    }
    if (chosen) M32(chosen) = slot + GAME_SLOTS;
    orig(c);
    if (chosen && M32(chosen) == slot + GAME_SLOTS) M32(chosen) = slot;
}

/* Runs 0x00B4E410 on a copy with these ids, on the stack below everything in use. The lists can run past the object
 * there without harm. */
static uint32_t passives_on_copy(CPU *c, void (*orig)(CPU *), uint32_t object, const uint32_t ids[8]) {
    const uint32_t ecx = c->r[1], esp = c->r[4];
    const uint32_t base = (esp - 0x1000u) & ~0xFu, copy = base + 0x100u;
    memcpy(MEM + copy, MEM + object, PASSIVE_OBJECT_SIZE);
    memcpy(MEM + copy + OFF_PASSIVE_IDS, ids, 8u * sizeof *ids);
    c->r[1] = copy;
    c->r[4] = base - 4u;
    M32(base - 4u) = 0u;
    orig(c);
    c->r[1] = ecx;
    c->r[4] = esp;
    return copy;
}

/* Each list of the object holds 7 entries: the weapon's, four accessories' and two synthesised ones. With more, leave
 * out the last accessories until the lists fit, and keep the stats (and the abilities, when they fit) of all. */
void rt_wrap_B4E410(CPU *c, void (*orig)(CPU *)) {
    const uint32_t object = c->r[1];
    uint32_t all[8], used[8], n = 0;
    if (!rt_mem_is_valid_ptr(object, PASSIVE_OBJECT_SIZE)) { orig(c); return; }
    memcpy(all, MEM + object + OFF_PASSIVE_IDS, sizeof all);
    for (int k = 0; k < 8; ++k) n += all[k] != EMPTY;
    if (n <= 1u + GAME_SLOTS) { orig(c); return; }

    uint8_t stats[PASSIVE_STATS_SIZE], abilities[ABILITIES_SIZE];
    uint32_t ability_count = 0;
    int dropped = 0, all_abilities = 0;
    memcpy(used, all, sizeof used);
    for (;;) {
        const uint32_t copy = passives_on_copy(c, orig, object, used);
        const uint32_t count = M32(copy + OFF_ABILITY_COUNT), shown = M32(copy + OFF_SHOWN_COUNT);
        if (!dropped) {
            memcpy(stats, MEM + copy + OFF_PASSIVE_STATS, sizeof stats);
            all_abilities = count <= PASSIVE_LIST_MAX;
            if (all_abilities) memcpy(abilities, MEM + copy + OFF_ABILITIES, sizeof abilities);
            ability_count = count;
        }
        if (count <= PASSIVE_LIST_MAX && shown <= PASSIVE_LIST_MAX) break;
        int last = 7;
        while (last > 0 && used[last] == EMPTY) --last;
        if (last == 0) break;
        used[last] = EMPTY;
        dropped = 1;
    }

    memcpy(MEM + object + OFF_PASSIVE_IDS, used, sizeof used);
    orig(c);
    memcpy(MEM + object + OFF_PASSIVE_IDS, all, sizeof all);
    if (!dropped) return;
    memcpy(MEM + object + OFF_PASSIVE_STATS, stats, sizeof stats);
    if (all_abilities) {
        memcpy(MEM + object + OFF_ABILITIES, abilities, sizeof abilities);
        M32(object + OFF_ABILITY_COUNT) = ability_count;
    }
}

void rt_wrap_9AABB0(CPU *c, void (*orig)(CPU *)) {
    g_screen = c->r[1];
    orig(c);
}

/* Calls a game function between two others without disturbing the caller. */
static uint32_t call_game(CPU *c, uint32_t fn, uint32_t self, int nargs, const uint32_t *args) {
    const uint32_t eax = c->r[0], ecx = c->r[1], edx = c->r[2];
    c->r[1] = self;
    (void)rt_invoke(c, fn, nargs, args);
    const uint32_t result = c->r[0];
    c->r[0] = eax;
    c->r[1] = ecx;
    c->r[2] = edx;
    return result;
}

/* With the cheat off, items in slots the character does not have go back to the inventory. Slots 5 to 7 never exist in
 * the game. Slots 2 to 4 depend on the Crystarium and are only checked right after the cheat was switched off. */
static void give_back_extra(CPU *c) {
    const uint32_t party = M32(VA_PARTY);
    if (!rt_mem_is_valid_ptr(party, 4u)) return;
    const int check_count = g_was_on;
    g_was_on = 0;
    for (size_t p = 0; p < sizeof k_party; ++p) {
        const uint32_t record = party + OFF_RECORDS + k_party[p] * RECORD_SIZE, equipment = record + OFF_EQUIPMENT;
        const uint32_t character = k_party[p];
        uint32_t slots = GAME_SLOTS;
        if (check_count && (M32(record + OFF_FLAGS) & 1u)) slots = call_game(c, VA_SLOT_COUNT, 0u, 1, &character) & 0xFFu;
        for (uint32_t slot = slots + 1u; slot <= GAME_SLOTS + EXTRA_SLOTS; ++slot) {
            if (M32(equipment + slot * 4u) == EMPTY) continue;
            const uint32_t args[3] = { character, slot, EMPTY };
            (void)call_game(c, VA_SET_EQUIP, 0u, 3, args);
            LOG("[cheat] seven accessories off: character %u, slot %u emptied", character, slot);
        }
    }
}

static void menu_frame(CPU *c, uint32_t menu) {
    const uint32_t switches = __atomic_load_n(&g_switch_count, __ATOMIC_ACQUIRE);
    const int in_sub_screen = M32(menu + 0x84u) == 0u;
    const int equipment = in_sub_screen && M32(menu + 0xA4u) == SCREEN_EQUIP;

    if (!rt_cheat_seven_accessories() || !equipment) {
        if (!rt_cheat_seven_accessories()) give_back_extra(c);
        g_second_page = g_in_screen = 0;
        if (in_sub_screen) g_screen = 0;
        g_seen_switch = switches;
        return;
    }

    g_was_on = 1;
    int fill_rows = 0;
    if (!g_in_screen) {              /* the game filled the rows before, with the slots the character has */
        g_in_screen = 1;
        g_second_page = 0;
        g_seen_switch = switches;
        fill_rows = 1;
    }
    if (switches != g_seen_switch) {
        g_seen_switch = switches;
        g_second_page ^= 1;
        fill_rows = 1;
    }
    if (fill_rows) {
        LOG("[cheat] accessory slots %s", g_second_page ? "5-7" : "1-4");
        if (rt_mem_is_valid_ptr(g_screen + 0x90u, 4u)) {
            const uint32_t member = M32(g_screen + 0x90u);
            if (member < 8u) (void)call_game(c, VA_SHOW_MEMBER, g_screen, 1, &member);
        }
    }
    __atomic_store_n(&g_shown_page, g_second_page, __ATOMIC_RELEASE);
    __atomic_store_n(&g_shown_frame, rt_d3d9_get_present_count(), __ATOMIC_RELEASE);
}

void rt_wrap_9B5720(CPU *c, void (*orig)(CPU *)) {
    if (rt_mem_is_valid_ptr(c->r[1], 0xA8u)) menu_frame(c, c->r[1]);
    orig(c);
}
