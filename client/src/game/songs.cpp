#include "songs.h"
#include "launch.h"
#include "memory.h"
#include "../core/log.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <windows.h>
#include <tlhelp32.h>


namespace md::songs {

namespace addr {
// pv_db: PvDb() returns the database, PvEntry(db, pv) a pointer to the song's entry pointer (null when the
// song isn't installed; virtualized, but song select's start builder relies on the null check too).
// PvChart(entry, difficulty, edition) returns the chart or null (edition 2 = either).
constexpr uintptr_t PvDb = 0x140580490;
constexpr uintptr_t PvEntry = 0x140581F50;
constexpr uintptr_t PvChart = 0x1404BCA70;
const uint8_t PvDbBytes[] = { 0x48, 0x8D, 0x05 };                    // lea rax, [rip+...]; ret
const uint8_t PvEntryBytes[] = { 0xE9 };                             // jmp into the protector
const uint8_t PvChartBytes[] = { 0x48, 0x63, 0xC2, 0x48, 0x8D, 0x14, 0x40 }; // movsxd rax, edx; lea rdx, [rax+rax*2]
// Song select's per-frame "load the highlighted song's outfit choices" thunk: rcx = song list,
// highlighted pv = int16 at +0xA88, then jumps to the loader (0x1401EAD50).
constexpr uintptr_t HighlightThunk = 0x1406DF6F0;
constexpr size_t HighlightPv = 0xA88;
const uint8_t HighlightThunkBytes[] = { 0x48, 0x83, 0xEC, 0x28, 0x0F, 0xBF, 0x91, 0x88, 0x0A, 0x00, 0x00 };
} // namespace addr

using PvDbFn = void*(__fastcall*)();
using PvEntryFn = void**(__fastcall*)(void* db, int32_t pv);
using PvChartFn = void*(__fastcall*)(void* entry, int32_t difficulty, int32_t edition);

static std::atomic<int32_t> s_highlighted{-1};

template <size_t N> static bool CodeIs(uintptr_t address, const uint8_t (&bytes)[N])
{
    uint8_t check[N];
    return SafeRead(address, check) && memcmp(check, bytes, N) == 0;
}

bool Has(int32_t pv, int32_t difficulty, int32_t edition)
{
    static const bool codeOk = CodeIs(addr::PvDb, addr::PvDbBytes) && CodeIs(addr::PvEntry, addr::PvEntryBytes)
        && CodeIs(addr::PvChart, addr::PvChartBytes);
    if (!codeOk)
        return true; // unknown game version: never claim a song is missing
    if (pv < 0)
        return false;
    void* db = ((PvDbFn)addr::PvDb)();
    void** found = ((PvEntryFn)addr::PvEntry)(db, pv);
    void* entry = nullptr;
    if (!found || !SafeRead((uintptr_t)found, entry) || !entry)
        return false;
    if (difficulty < 0)
        return true;
    return ((PvChartFn)addr::PvChart)(entry, difficulty, edition) != nullptr;
}

// Patching the thunk crashes the game as soon as song select opens (the copy protection checks that code),
// so it is watched with a hardware execute breakpoint (debug register DR1) instead: no game byte changes.
// The handler reads the highlighted pv from rcx and resumes; the watch tool (watch.cpp) uses DR0.
static LONG CALLBACK OnBreakpoint(EXCEPTION_POINTERS* info)
{
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP
        || (uintptr_t)info->ExceptionRecord->ExceptionAddress != addr::HighlightThunk)
        return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* ctx = info->ContextRecord;
    int16_t pv = -1;
    if (SafeRead(ctx->Rcx + addr::HighlightPv, pv))
        s_highlighted = pv;
    ctx->Dr6 &= ~2ull;
    ctx->EFlags |= 0x10000; // RF: run the instruction without breaking on it again
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Sets DR1 = execute breakpoint on the thunk on every thread but the calling one.
static DWORD WINAPI ArmThreads(LPVOID)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    THREADENTRY32 te = { sizeof(te) };
    DWORD set = 0;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId())
            continue;
        HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (!t)
            continue;
        if (SuspendThread(t) != (DWORD)-1) {
            CONTEXT ctx = {};
            ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(t, &ctx)) {
                ctx.Dr1 = addr::HighlightThunk;
                // L1 enable (bit 2); RW1 = 00 (execute) and LEN1 = 00 (bits 20-23 cleared).
                ctx.Dr7 = (ctx.Dr7 & ~0xF0000Cull) | 4;
                if (SetThreadContext(t, &ctx))
                    set++;
            }
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    CloseHandle(snap);
    return set;
}

bool SelectedChart(int32_t& difficulty, int32_t& edition)
{
    int32_t v[2] = {};
    if (!launch::InSongSelect() || !SafeCopy(v, (const void*)md::addr::StageData, sizeof(v)) || v[0] < 0 || v[0] > 3
        || v[1] < 0 || v[1] > 1)
        return false;
    difficulty = v[0];
    edition = v[1];
    return true;
}

int32_t Hovered() { return launch::InSongSelect() ? s_highlighted.load() : -1; }

static void* Entry(int32_t pv)
{
    void* db = ((PvDbFn)addr::PvDb)();
    void** found = ((PvEntryFn)addr::PvEntry)(db, pv);
    void* entry = nullptr;
    return found && SafeRead((uintptr_t)found, entry) ? entry : nullptr;
}

// Reads an MSVC std::string (16-byte buffer or pointer, then size and capacity) at `at`, if it looks like one.
static bool ReadStdString(uintptr_t at, std::string& out)
{
    struct { union { char buf[16]; const char* ptr; }; uint64_t size, cap; } s;
    if (!SafeRead(at, s) || s.size == 0 || s.size > 256 || s.cap < s.size || s.cap > 4096)
        return false;
    char text[257] = {};
    if (s.cap < 16)
        memcpy(text, s.buf, (size_t)s.size);
    else if (!SafeCopy(text, s.ptr, (size_t)s.size))
        return false;
    for (size_t i = 0; i < s.size; i++)
        if ((unsigned char)text[i] < 0x20)
            return false;
    out.assign(text, (size_t)s.size);
    return true;
}

static bool CodeOk()
{
    static const bool ok = CodeIs(addr::PvDb, addr::PvDbBytes) && CodeIs(addr::PvEntry, addr::PvEntryBytes)
        && CodeIs(addr::PvChart, addr::PvChartBytes);
    return ok;
}

namespace {
// v1.03 reads this same saved PV at 0x1406ED58F when entering Rhythm Game.
// The stage entry is still empty if the player just started the game.
constexpr uintptr_t Selection = 0x1401D6520;
constexpr uintptr_t CustomSong = 0x1404BC500, DefaultSong = 0x140581F00;
constexpr uintptr_t CustomMusicTick = 0x140681F90, StopStream = 0x1405AB1C0;
constexpr uintptr_t SelectorBgm = 0x1401AC090, PlayBgm = 0x1405AB150, GetVolume = 0x1405AB140;

// The Customization music update reads only these three fields. It waits
// for stream 0 to stop, starts the full PV and reapplies the game volume.
struct MenuMusic {
    unsigned char reserved[0x18];
    void* song;
    float volume;
    unsigned char padding[0x10];
    bool enabled;
} music{};
static_assert(offsetof(MenuMusic, volume) == 0x20 && offsetof(MenuMusic, enabled) == 0x34);

bool MusicSupported()
{
    static const bool ok = CodeOk()
        && CodeIs(Selection, {0x48,0x8D,0x05,0x25,0xFE,0x0D,0x01,0xC3})
        && CodeIs(CustomSong, {0x48,0x83,0xEC,0x28,0x8B,0xD1,0xE8,0x15,0xF5,0xFF,0xFF})
        && CodeIs(DefaultSong, {0x8B,0x05,0x9E,0xB1,0x6A,0x0C,0xC3})
        && CodeIs(CustomMusicTick, {0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,0xD9,0xE8,0x62,0x92,0xF2,0xFF})
        && CodeIs(StopStream, {0x48,0x83,0xEC,0x28,0x83,0xF9,0x03,0x73,0x26})
        && CodeIs(SelectorBgm, {0x48,0x83,0xEC,0x28,0xE8,0xC7,0xA4,0x02,0x00})
        && CodeIs(PlayBgm, {0x48,0x83,0xEC,0x28,0x48,0x63,0xC1,0x48,0x83,0xF8,0x03})
        && CodeIs(GetVolume, {0xE9,0x8B,0x3C,0x00,0x00});
    return ok;
}
} // namespace

void BeginMenuMusic()
{
    if (music.enabled || !MusicSupported()) return;
    auto selection = ((uintptr_t(*)())Selection)();
    int pv = -1;
    if (!selection || !SafeRead(selection + 4, pv)) return;
    // Match Customization's missing/Random fallback without writing to the save.
    auto resolve = (void*(*)(int))CustomSong;
    void* song = pv > 0 && Entry(pv) ? resolve(pv) : nullptr;
    if (!song) {
        pv = ((int(*)())DefaultSong)();
        if (pv <= 0 || !Entry(pv)) return;
        song = resolve(pv);
    }
    int id = -1;
    std::string file;
    float volume = ((float(*)())GetVolume)();
    if (!song || !SafeRead((uintptr_t)song, id) || id != pv ||
        !ReadStdString((uintptr_t)song + 0x50, file) || !std::isfinite(volume) || volume < 0) return;
    if (!((bool(*)(int))StopStream)(0)) return;
    music.song = song;
    music.volume = volume;
    music.enabled = true;
    Log("menu: Customization music for PV %d", pv);
}

void TickMenuMusic()
{
    if (music.enabled) ((void(*)(MenuMusic*))CustomMusicTick)(&music);
}

void EndMenuMusic(bool restoreMenu)
{
    if (!music.enabled) return;
    music = {};
    ((bool(*)(int))StopStream)(0);
    if (restoreMenu) {
        const char* bgm = ((const char*(*)())SelectorBgm)();
        if (bgm) ((bool(*)(int, const char*, bool))PlayBgm)(0, bgm, false);
    }
}

// pv_db_pv, in ReDIVA's order: id (int32) +0x00, date +0x04, song_name (std::string, 32 bytes) +0x08, song_name_reading
// +0x28, remix_parent +0x48, bpm +0x4C, song_file_name +0x50 (the strings match docs/re-notes.md).
constexpr size_t EntryBpm = 0x4C;
// pv_db_pv_difficulty: difficulty +0x00, edition +0x04, attribute (type + bitset<128>, 24 bytes) +0x08,
// script_file_name (std::string) +0x20, level (pv_level, half stars: 0x0F = 7.5) +0x40. NOT confirmed on Mega Mix+:
// the debug panel's chart dump is how to check it.
constexpr size_t ChartLevel = 0x40;

static void* Chart(void* entry, int32_t difficulty, int32_t edition)
{
    return entry ? ((PvChartFn)addr::PvChart)(entry, difficulty, edition) : nullptr;
}

float Level(int32_t pv, int32_t difficulty, int32_t edition)
{
    static std::map<uint64_t, float> cache;
    uint64_t key = (uint64_t)(uint32_t)pv << 8 | (uint32_t)(difficulty & 15) << 4 | (uint32_t)(edition & 15);
    auto it = cache.find(key);
    if (it != cache.end())
        return it->second;
    float stars = -1;
    int32_t half = -1;
    bool read = false;
    if (CodeOk() && pv >= 0 && difficulty >= 0 && Has(pv, difficulty, edition)) {
        void* chart = Chart(Entry(pv), difficulty, edition);
        read = chart && SafeRead((uintptr_t)chart + ChartLevel, half);
        if (read && half >= 1 && half <= 20)
            stars = half / 2.0f;
        else if (read && half == 0)
            stars = 0; // the song has an empty chart in this slot: the game greys it out and it can't be played
    }
    // The layout is from the Arcade game's decompilation: the first lookups go to the normal log so a player's log
    // shows whether it holds on this version.
    static int logged = 0, loggedRejected = 0;
    if (Has(pv, difficulty, edition) && (logged < 12 || (stars <= 0 && loggedRejected < 12))) {
        logged++;
        if (stars <= 0)
            loggedRejected++;
        Log("songs: level of pv %d diff %d edition %d: %s (raw %d at chart+0x%zX) -> %s", pv, difficulty, edition,
            read ? "read" : "unreadable", half, ChartLevel,
            stars > 0 ? "accepted" : stars == 0 ? "no chart in this slot" : "rejected, not shown");
    }
    cache[key] = stars;
    return stars;
}

int32_t Bpm(int32_t pv)
{
    static std::map<int32_t, int32_t> cache;
    auto it = cache.find(pv);
    if (it != cache.end())
        return it->second;
    int32_t bpm = -1;
    int32_t v = -1;
    bool read = false;
    if (CodeOk() && pv >= 0 && Has(pv)) {
        if (void* entry = Entry(pv)) {
            read = SafeRead((uintptr_t)entry + EntryBpm, v);
            if (read && v >= 30 && v <= 400)
                bpm = v;
        }
    }
    static int logged = 0;
    if (logged < 6 && pv >= 0 && Has(pv)) {
        logged++;
        Log("songs: bpm of pv %d: %s (raw %d at entry+0x%zX) -> %s", pv, read ? "read" : "unreadable", v, EntryBpm,
            bpm > 0 ? "accepted" : "rejected, not shown");
    }
    cache[pv] = bpm;
    return bpm;
}

std::string Title(int32_t pv)
{
    // pv_db entries are 0x3E0 bytes; +0x08 is the song name as song select shows it (the game's language),
    // +0x28 a second copy. Cached: the database doesn't change while the game runs.
    static std::map<int32_t, std::string> cache;
    auto it = cache.find(pv);
    if (it != cache.end())
        return it->second;
    std::string title;
    if (Has(pv))
        if (void* entry = Entry(pv))
            ReadStdString((uintptr_t)entry + 0x08, title);
    if (!title.empty())
        cache[pv] = title;
    return title;
}

void DumpEntryStrings(int32_t pv)
{
    void* entry = Entry(pv);
    Log("songs: pv %d entry %p", pv, entry);
    if (!entry)
        return;
    for (size_t off = 0; off < 0x1000; off += 8) {
        std::string text;
        if (ReadStdString((uintptr_t)entry + off, text))
            Log("songs:   +0x%03zX \"%s\"", off, text.c_str());
    }
}

static bool s_installed = false;

// From a helper thread, so the calling (game) thread gets the breakpoint too.
static DWORD Arm()
{
    HANDLE t = CreateThread(nullptr, 0, ArmThreads, nullptr, 0, nullptr);
    DWORD set = 0;
    if (t) {
        WaitForSingleObject(t, 5000);
        GetExitCodeThread(t, &set);
        CloseHandle(t);
    }
    return set;
}

void Install()
{
    if (!CodeIs(addr::HighlightThunk, addr::HighlightThunkBytes)) {
        Log("songs: song select code differs from v1.03, no highlight tracking");
        return;
    }
    AddVectoredExceptionHandler(1, OnBreakpoint);
    s_installed = true;
    Log("songs: highlight breakpoint set on %lu thread(s)", Arm());
}

void Tick()
{
    // Threads created after Install have no breakpoint: on song select without a highlight seen yet,
    // arm again every 2 s.
    static DWORD lastArm = 0;
    if (s_installed && s_highlighted < 0 && launch::InSongSelect() && GetTickCount() - lastArm > 2000) {
        lastArm = GetTickCount();
        Log("songs: no highlight seen on song select, breakpoint re-set on %lu thread(s)", Arm());
    }
}

} // namespace md::songs
