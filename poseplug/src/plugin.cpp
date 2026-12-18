// vi-emotes-pose.asi - VI Emotes pose engine for VISE (GTA VI 1.0.2.1, experimental)
//
// Plays VI Emotes pose clips (.vian: RDR2 emotes, or Unity humanoid animations) on the player
// and on up to 511 other peds at once (NPC sync). The Luau mod sends
//   vise.events.emit("vi_emotes:pose", { cmd = "play", clip = "floss", ped = <hex handle>,
//                                        loop = "1" (start at the loop, no intro), sync = "1" (same timing
//                                        as another ped already doing this clip) })
//   vise.events.emit("vi_emotes:pose", { cmd = "stop", ped = <hex handle> })   (no ped: stop everyone)
//
// How: hooks on the ped cloth job (0x048B0590) and pose pass (eval_pose, RVA 0x04DA5740,
// see VISE's docs/re-deep/skeleton-pose-1.0.2.1.md) write the clip's bone rotations and
// grounded body offset into the animation frame channels just before cloth simulation and
// forward kinematics run. Every bone the clip does not move, collision and the ped's world
// position stay the game's. Also forwards mouse wheel ticks while the emote wheel is open.
//
// Clips: <game>/scripts/vi_emotes/poses/<clip>.vian, then <game>/scripts/vi_emotes/fortnite/poses/

#include "port.hpp"

#include "pose_core.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

using namespace vip;

// ---- game build 1.0.2.1 ------------------------------------------------------------------------
constexpr uint64_t kEvalPoseRva = 0x04DA5740u;
constexpr uint8_t kEvalPoseStart[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53};
// Fast/LOD pose job (runs instead of eval_pose for crowd/distant peds with skel_comp[0x71] != 0)
constexpr uint64_t kFastPoseJobRva = 0x048AB040u;
constexpr uint8_t kFastPoseJobStart[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53};
// Cloth simulation job that runs before eval_pose and reads the ped's animation frame
constexpr uint64_t kClothJobRva = 0x048B0590u;
constexpr uint8_t kClothJobStart[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53};
// crExpressions job (computes MH_* muscle helpers & RB_* roll bones from SKEL_* channels in frame)
constexpr uint64_t kExprJobRva = 0x0435EC20u;
constexpr uint8_t kExprJobStart[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC};
// ECS component type index for skeleton component (verified via enqueue_pose at 0x048AA630)
constexpr uint64_t kSkelCompIdxRva = 0x0AB7F600u;
// Official GTA VI spatial ped grid (verified via PED::GET_CLOSEST_PED at 0x04BEB910 -> 0x04F8D270)
constexpr uint64_t kPedSpatialGridPtrRva = 0x0AB72E08u;
// Global entity pool table g_EntityPools[32] (verified via PED::GET_PED_NEARBY_PEDS at 0x04BEAE36)
constexpr uint64_t kEntityPoolsRva = 0x0ABBE7C0u;

struct GameFn {
    uint64_t rva;
    uint8_t start[10];
};
// handle -> entity pointer (what every native that takes a ped handle calls)
constexpr GameFn kHandleToEntity{0x0526E340u, {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x86, 0x8F, 0x1C, 0xFB}};
// entity pointer -> 16-byte script handle (called by PED::GET_PED_NEARBY_PEDS at 0x04BEAF12)
constexpr GameFn kEntityToHandle{0x01FBBAC0u, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0xC5, 0xF8, 0x57}};
// CPed* -> pose state (the rcx of eval_pose)
constexpr GameFn kPedSkeleton{0x04E258A0u, {0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE, 0xE8, 0x43}};
// CPed*, bone tag (joaat of "SKEL_...") -> bone index (PED::GET_PED_BONE_INDEX's body)
constexpr GameFn kBoneIndex{0x04BEA240u, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9, 0x74}};
// pose state, bone -> parent bone or -1
constexpr GameFn kParentOf{0x04DA5A50u, {0x4C, 0x8B, 0x41, 0x18, 0x8B, 0x81, 0xD0, 0x01, 0x00, 0x00}};
// enqueue_pose signature check (confirms kSkelCompIdxRva and job/owner offsets on 1.0.2.1)
constexpr GameFn kEnqueuePose{0x048AA630u, {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x20}};
// Spatial ped grid query & entity pool signature checks (confirm offsets on 1.0.2.1)
constexpr GameFn kGetClosestPedBody{0x04BEB910u, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57}};
constexpr GameFn kQueryPedGrid{0x04F8D270u, {0x48, 0x83, 0xEC, 0x58, 0xC4, 0xE2, 0x79, 0x18, 0xC2, 0x4C}};
constexpr GameFn kGetNearbyPedsBody{0x04BEAD50u, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57}};

// Engine pause flags (GTA VI 1.0.2.1):
//   0x07446278: fwTimer::sm_uPauseFlags (set by Pause Menu UIApp 0x02356950 -> AddPauseReason(1))
//   0x0ABBE2E0: fwTimer::sm_bUserPause  (set by MISC::SET_GAME_PAUSED)
//   0x0ABBE2E1: fwTimer::sm_bSystemPause (set by system pause 0x008788B0)
//   0x074F8AB8: Audio engine singleton pointer; *(uint32_t*)(aud + 0x0C) & 0x0C is Pause/System audio mute mask
constexpr uint64_t kPauseTimerFlagRva = 0x07446278u;
constexpr uint64_t kPauseUserFlagRva = 0x0ABBE2E0u;
constexpr uint64_t kPauseSysFlagRva = 0x0ABBE2E1u;
constexpr uint64_t kAudioEnginePtrRva = 0x074F8AB8u;
constexpr GameFn kPauseTimerFn{0x04F7B6A0u, {0x80, 0x3D, 0xD1, 0xAB, 0x4C, 0x02, 0x00, 0x0F, 0x95, 0xC0}};
constexpr GameFn kPauseUserFn{0x0523C900u, {0x8A, 0x05, 0xDA, 0x19, 0x98, 0x05, 0xC3, 0xCC, 0xCC, 0xCC}};
constexpr GameFn kPauseSysFn{0x0523C910u, {0x0F, 0xB6, 0x05, 0xCA, 0x19, 0x98, 0x05, 0xC3, 0xCC, 0xCC}};
constexpr GameFn kAudioEngineFn{0x052459F0u, {0x48, 0x8B, 0x05, 0xC1, 0x30, 0x2B, 0x02, 0xC3, 0xCC, 0xCC}};

using EvalPoseFn = uintptr_t TITLE_ABI(void* state, float* frame, uint8_t* records, uintptr_t defaults);
using JobFn = uint8_t TITLE_ABI(void* job);
using HandleToEntityFn = void* TITLE_ABI(const void* handle16);
using EntityToHandleFn = void TITLE_ABI(void* entity, void* out_handle16, int type);
using PedSkeletonFn = void* TITLE_ABI(void* ped);
using BoneIndexFn = int TITLE_ABI(void* ped, uint32_t tag);
using ParentOfFn = int TITLE_ABI(void* state, int bone);
using QueryPedGridFn = int TITLE_ABI(void* grid, const float* center_vec4, float radius, void* out_entries, int max_results, uint8_t flag);

enum PassKind : int { kPassPose = 0, kPassCloth = 1, kPassExpr = 2, kPassFastPose = 3 };

constexpr float kBlendIn = 0.30f;
constexpr float kBlendSwitch = 0.30f; // smooth switch so cloth sleeves don't snag on fast arm whips
constexpr float kBlendOut = 0.35f;
constexpr int kMaxBones = 4096;
constexpr int kSlots = 768;
constexpr double kFreeAfter = 5.0;    // seconds a retired Active waits before it is freed

// ---- shared between the script tick (writer) and the pose threads (readers) ---------------------

struct Active {
    std::shared_ptr<const Clip> clip_ref; // keeps the clip alive; pose threads use `clip`
    const Clip* clip = nullptr;
    std::string clip_name;
    std::vector<int> entry_bone;
    int skel_root_bone = -1;
    int rb_arm[2]{-1, -1};            // RB_L_ArmRoll, RB_R_ArmRoll (for LOD NPCs without crExpressions)
    int rb_fore[2]{-1, -1};           // RB_L_ForeArmRoll, RB_R_ForeArmRoll (for LOD NPCs without crExpressions)
    // Unwritten shoulder/arm helper bones (subtrees under clavicles, upperarms, forearms, hands)
    std::vector<int> arm_helpers;
    std::vector<Q> bind_scale;        // per bone: default scale float4 from def+0x20 (verified 0x04DA5AC9)
    const uint8_t* hlp_cached_records = nullptr;
    int hlp_cached_rec_n = 0;
    std::vector<int> hlp_rot_idx;
    std::vector<int> hlp_pos_idx;
    std::vector<int> hlp_scl_idx;
    std::atomic<float> mt_hlp_deg{0.0f};
    std::atomic<float> mt_hlp_mm{0.0f};
    std::atomic<float> mt_hlp_scl{0.0f};
    // Loop-1 vs Loop-N full 817-bone diff + loop-wrap & post-blend cloth/expression solver reset
    bool blend_reset_done = false;
    int last_loop_idx = 0;
    bool snap_taken = false;
    double snap_phase = -1.0;
    int snap_loop_idx = 0;
    std::vector<Q> snap_rot;
    std::vector<V3> snap_pos;
    std::vector<uint8_t> snap_has_r;
    std::vector<uint8_t> snap_has_p;
    std::atomic<bool> diff_ready{false};
    std::string diff_report;
    void* ped = nullptr;
    void* state = nullptr;
    uint8_t handle[16]{};
    double t_start = 0;               // clip playback clock origin (synced/phase-matched)
    double t_created = 0;             // wall-clock creation time (drives blend-in and timeout)
    float blend_in = kBlendIn;
    std::atomic<float> rate{1.0f};    // playback speed multiplier (walking stride sync)
    bool rate_driven = false;
    double anim_t = 0.0;
    double last_eval_now = 0.0;
    std::atomic<double> t_stop{0};    // 0 while playing (anim clock)
    std::atomic<double> t_stop_wall{0}; // wall-clock stop time for guaranteed retirement
    std::atomic<bool> finished{false};
    std::atomic<int> in_use{0};       // pose threads inside apply()
    double retired_at = 0;

    std::mutex mtx;                   // pose threads: prepare / evaluate one at a time
    std::atomic<int> prep{0};         // 0 not yet, 1 ready, -1 failed
    Skeleton skel;
    Retarget rt;
    std::vector<Q> live_lrot;         // cached standing idle rotations for seamless clip switches
    std::vector<V3> live_lpos;        // cached standing idle positions for seamless clip switches
    std::vector<int> chosen_pos;      // cached body offset bone indices
    bool live_legs_complete = false;
    std::vector<Q> rot;
    std::vector<V3> pos;
    std::vector<int> rot_index;       // per written bone: frame float index, -1 = cannot write
    std::vector<int> shared_check;
    std::vector<int> masked;
    std::vector<uint8_t> writable;    // per written bone: 1 if actually writable into frame
    std::vector<Q> fallback_lrot;     // per written bone: actual local rot when writable == 0
    std::vector<uint8_t> posed_mask;  // per bone: 1 if slot_table[b] != -1

    // filled by the pose thread, logged by the tick
    std::atomic<int> calls{0};
    std::atomic<int> cloth_calls{0};
    std::atomic<int> expr_calls{0};
    std::atomic<int> job_skips{0};
    std::atomic<int> written{0};
    std::atomic<int> pos_written{0};
    std::atomic<int> no_track{0};
    std::atomic<int> shared{0};
    std::atomic<bool> reported{false};
    std::string note;
};

struct Slot {
    std::atomic<Active*> cur{nullptr};
    std::atomic<Active*> prev{nullptr}; // the clip it is blending away from
    std::mutex frame_mtx;               // serializes per-ped frame writes across worker threads
    const float* last_frame = nullptr;  // per-frame dedup: avoids compounding slerps across cloth/expr/pose passes
    double last_write_time = 0.0;
    int last_ch_idx = -1;
    uint32_t last_ch_bits[4]{};
    // Cloth/expression solver reset wave (sets [solver+0x207] |= 0x10 on each distinct solver once per wave)
    std::atomic<uint32_t> reset_gen{0};
    uint32_t reset_done_gen = 0;
    void* reset_done_solvers[8]{};
    int reset_done_cnt = 0;
};

struct Plugin {
    const VieHost* host = nullptr;
    uint64_t base = 0;
    EvalPoseFn* original = nullptr;
    JobFn* fast_pose_original = nullptr;
    JobFn* cloth_original = nullptr;
    JobFn* expr_original = nullptr;
    HandleToEntityFn* handle_to_entity = nullptr;
    EntityToHandleFn* entity_to_handle = nullptr;
    PedSkeletonFn* ped_skeleton = nullptr;
    BoneIndexFn* bone_index = nullptr;
    ParentOfFn* parent_of = nullptr;
    QueryPedGridFn* query_ped_grid = nullptr;
    bool ped_grid_ready = false;
    bool ped_pool_ready = false;
    int last_scan_total = -1;
    std::atomic<int> cloth_d2_4{0};
    std::atomic<int> cloth_sig_miss{0};
    std::atomic<int> cloth_resets{0};
    std::atomic<int> npc_cloth_hits{0};
    Slot slots[kSlots];
    std::atomic<int> slot_hi{0};      // highest active slot index + 1 (fast scan on pose/cloth/expr hooks)
    std::vector<Active*> retired;     // freed by the tick once no pose thread can hold them
    std::map<std::string, std::shared_ptr<const Clip>> clips; // loaded clips (script tick only)
    std::map<std::string, double> clip_used;
    std::vector<std::wstring> poses_dirs;
    std::wstring scripts_dir;
    double log_t = 0;

    // Shared pausable clock (freezes both animation playback and music on game pause)
    std::mutex pause_mtx;
    bool pause_flags_ready = false;
    bool audio_pause_ready = false;
    std::atomic<bool> paused{false};
    std::atomic<bool> luau_paused{false};
    std::atomic<bool> engine_paused{false};
    std::atomic<double> pause_start{0.0};
    std::atomic<double> pause_accum{0.0};
    std::atomic<uint32_t> last_pause_flags{0};
    std::atomic<double> last_resume_dt{-1.0};
    std::atomic<bool> pause_stop{false};
    std::thread pause_thread;
    bool last_reported_paused = false;

};

// ---- music: played by the host side (src/music.rs) ----

Plugin g;

struct Music {
    bool play(const std::wstring& intro, const std::wstring& loop, bool repeat, float vol, bool paused)
    {
        return g.host->music_play(narrow(intro).c_str(), narrow(loop).c_str(), repeat, vol, paused);
    }
    void stop() { g.host->music_stop(); }
    void set_volume(float vol) { g.host->music_volume(vol); }
    void set_paused(bool p) { g.host->music_paused(p); }
};
Music g_music;

// Runs body() under the host's fault guard, or fail() if it touched memory that is not there.
// A fault leaves body() without unwinding, so it must own nothing that needs a destructor.
template <class R, class Body, class Fail>
__attribute__((noinline)) R guarded(Body body, Fail fail)
{
    if constexpr (std::is_void_v<R>) {
        if (!g.host->guard([](uintptr_t arg) { (*reinterpret_cast<Body*>(arg))(); }, reinterpret_cast<uintptr_t>(&body)))
            fail();
    } else {
        struct Call {
            Body* body;
            R result;
        } call{&body, {}};
        const auto run = [](uintptr_t arg) {
            auto* c = reinterpret_cast<Call*>(arg);
            c->result = (*c->body)();
        };
        return g.host->guard(run, reinterpret_cast<uintptr_t>(&call)) ? call.result : fail();
    }
}

double now_s()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double anim_now_s()
{
    if (g.paused.load(std::memory_order_acquire))
        return g.pause_start.load(std::memory_order_relaxed) - g.pause_accum.load(std::memory_order_relaxed);
    return now_s() - g.pause_accum.load(std::memory_order_acquire);
}

void plog(vise_log_level_t lvl, const char* fmt, ...);

void set_game_paused(bool want, uint32_t reason_bits = 0)
{
    std::unique_lock lock(g.pause_mtx);
    const bool cur = g.paused.load(std::memory_order_relaxed);
    if (cur == want)
        return;
    const double t = now_s();
    if (want) {
        g.pause_start.store(t, std::memory_order_relaxed);
        g.last_pause_flags.store(reason_bits, std::memory_order_relaxed);
        g.paused.store(true, std::memory_order_release);
        g_music.set_paused(true);
    } else {
        const double dt = std::fmax(0.0, t - g.pause_start.load(std::memory_order_relaxed));
        g.pause_accum.store(g.pause_accum.load(std::memory_order_relaxed) + dt, std::memory_order_release);
        g.paused.store(false, std::memory_order_release);
        g_music.set_paused(false);
        g.last_resume_dt.store(dt, std::memory_order_release);
    }
}

void update_effective_pause(uint32_t reason_bits = 0)
{
    const bool want = g.luau_paused.load(std::memory_order_acquire) || g.engine_paused.load(std::memory_order_acquire);
    set_game_paused(want, reason_bits);
}

uint32_t seh_read_engine_pause(uint64_t base, bool timer_ok, bool aud_ok)
{
    return guarded<uint32_t>([&]() -> uint32_t {
        uint32_t bits = 0;
        if (timer_ok) {
            if (*reinterpret_cast<const volatile uint8_t*>(base + kPauseTimerFlagRva) != 0)
                bits |= 0x1u;
            if (*reinterpret_cast<const volatile uint8_t*>(base + kPauseUserFlagRva) != 0)
                bits |= 0x2u;
            if (*reinterpret_cast<const volatile uint8_t*>(base + kPauseSysFlagRva) != 0)
                bits |= 0x4u;
        }
        if (aud_ok) {
            const uintptr_t aud = *reinterpret_cast<const volatile uintptr_t*>(base + kAudioEnginePtrRva);
            if (aud >= 0x10000u && aud < 0x00007FFFFFFFFFFFull) {
                const uint8_t active = *reinterpret_cast<const volatile uint8_t*>(aud + 0x08u);
                if (active == 1) {
                    const uint32_t mask = *reinterpret_cast<const volatile uint32_t*>(aud + 0x0Cu);
                    if ((mask & 0x0Cu) != 0)
                        bits |= ((mask & 0xFFu) << 8);
                }
            }
        }
        return bits;
    }, [&]() -> uint32_t {
        return 0;
    });
}

void poll_engine_pause()
{
    if (!g.base || (!g.pause_flags_ready && !g.audio_pause_ready))
        return;
    const uint32_t bits = seh_read_engine_pause(g.base, g.pause_flags_ready, g.audio_pause_ready);
    const bool p = (bits != 0);
    if (p != g.engine_paused.load(std::memory_order_relaxed)) {
        g.engine_paused.store(p, std::memory_order_release);
        update_effective_pause(bits);
    }
}

void pause_thread_proc()
{
    while (!g.pause_stop.load(std::memory_order_acquire)) {
        poll_engine_pause();
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
}

bool resolve_script_wav(const std::string& rel, std::wstring& out)
{
    out.clear();
    if (rel.empty() || rel.find("..") != std::string::npos || rel[0] == '/' || rel[0] == '\\' ||
        rel.find(':') != std::string::npos)
        return false;
    out = g.scripts_dir + std::wstring(rel.begin(), rel.end());
    return true;
}

void plog(vise_log_level_t lvl, const char* fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (g.host)
        g.host->log(lvl, line, std::strlen(line));
}

// ---- guarded game memory access (no C++ objects in these functions: SEH) -------------------------

bool is_valid_ptr(const void* p)
{
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return a >= 0x10000u && a < 0x00007FFFFFFFFFFFull;
}

bool is_valid_frame_ptr(const void* p)
{
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return a >= 0x10000u && a < 0x00007FFFFFFFFFFFull && (a & 0xFu) == 0;
}

// Exact hash used by game function 0x144E2AC50 (inside 0x144E2ABB0) to verify that a cached
// rec_holder at owner+0x88 matches (frame_desc->0x28, skel_state->0x1B8).
uint64_t rec_holder_sig(uint64_t frame_desc_sig, uint64_t skel_data_sig)
{
    constexpr uint64_t kMul = 0x9DDFEA08EB382D69ull;
    uint64_t a = (frame_desc_sig + 0x651E95C4D06FBFB1ull) ^ skel_data_sig;
    a *= kMul;
    const uint64_t b = skel_data_sig ^ a;
    a = ((a >> 47) ^ b) * kMul;
    return ((a >> 47) ^ a) * kMul;
}

void* seh_handle_to_entity(HandleToEntityFn* fn, const uint8_t handle[16])
{
    return guarded<void*>([&]() -> void* {
        return fn ? fn(handle) : nullptr;
    }, [&]() -> void* {
        return nullptr;
    });
}

void* seh_ped_skeleton(PedSkeletonFn* fn, void* ped)
{
    return guarded<void*>([&]() -> void* {
        return (fn && is_valid_ptr(ped)) ? fn(ped) : nullptr;
    }, [&]() -> void* {
        return nullptr;
    });
}

int seh_bone_index(BoneIndexFn* fn, void* ped, uint32_t tag)
{
    return guarded<int>([&]() -> int {
        return (fn && is_valid_ptr(ped)) ? fn(ped, tag) : -1;
    }, [&]() -> int {
        return -1;
    });
}

bool seh_entity_to_handle(EntityToHandleFn* fn, void* ped, uint8_t out_handle[16])
{
    return guarded<bool>([&]() -> bool {
        std::memset(out_handle, 0, 16);
        if (!fn || !is_valid_ptr(ped))
            return false;
        fn(ped, out_handle, 2);
        uint64_t lo = 0, hi = 0;
        std::memcpy(&lo, out_handle, 8);
        std::memcpy(&hi, out_handle + 8, 8);
        return lo != 0 || hi != 0;
    }, [&]() -> bool {
        return false;
    });
}

struct alignas(16) GridHit {
    const uint8_t* node;
    float dist_sq;
    uint32_t pad;
};
static_assert(sizeof(GridHit) == 16, "GridHit must be 16 bytes");

int seh_query_ped_grid(uint64_t base, QueryPedGridFn* query_fn, float cx, float cy, float cz, float radius,
                       void** out_peds, float* out_d2, int max_peds)
{
    return guarded<int>([&]() -> int {
        if (!query_fn || max_peds <= 0)
            return 0;
        void* grid = *reinterpret_cast<void* const*>(base + kPedSpatialGridPtrRva);
        if (!is_valid_ptr(grid))
            return 0;
        alignas(16) float center[4] = {cx, cy, cz, 0.0f};
        alignas(16) GridHit hits[1024]{};
        int n = query_fn(grid, center, radius, hits, 1024, 0);
        if (n <= 0)
            return 0;
        if (n > 1024)
            n = 1024;
        int count = 0;
        for (int i = 0; i < n && count < max_peds; ++i) {
            const uint8_t* node = hits[i].node;
            if (!is_valid_ptr(node))
                continue;
            const uint64_t raw = *reinterpret_cast<const uint64_t*>(node - 0x20);
            void* ped = reinterpret_cast<void*>(raw & ~0xFull);
            if (!is_valid_ptr(ped))
                continue;
            out_peds[count] = ped;
            out_d2[count] = hits[i].dist_sq;
            ++count;
        }
        return count;
    }, [&]() -> int {
        return 0;
    });
}

int seh_scan_entity_ped_pool(uint64_t base, void* player_ped, void** out_peds, int max_peds)
{
    return guarded<int>([&]() -> int {
        if (!is_valid_ptr(player_ped) || max_peds <= 0)
            return 0;
        const uint32_t player_id = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(player_ped) + 0x9C);
        const uint32_t player_slot = player_id & 0x1FFFFu;
        const uint32_t pool_idx = (player_id >> 17) & 0x1Fu;
        const uint8_t* const* pools = reinterpret_cast<const uint8_t* const*>(base + kEntityPoolsRva);
        const uint8_t* pool = pools[pool_idx];
        if (!is_valid_ptr(pool))
            return 0;
        const uint8_t* storage = *reinterpret_cast<const uint8_t* const*>(pool + 0x00);
        const uint32_t elem_size = *reinterpret_cast<const uint32_t*>(pool + 0x08);
        const uint32_t cap = *reinterpret_cast<const uint32_t*>(pool + 0x0C);
        const uint32_t* flags = *reinterpret_cast<const uint32_t* const*>(pool + 0x28);
        const uint32_t alive_mask = *reinterpret_cast<const uint32_t*>(pool + 0x30);
        if (!is_valid_ptr(storage) || !is_valid_ptr(flags) || elem_size < 0x100u || elem_size > 65536u || cap == 0 ||
            cap > 4096u || player_slot >= cap)
            return 0;
        // Exact self-verification: player_ped must match storage[player_slot]
        if (storage + static_cast<size_t>(player_slot) * elem_size != static_cast<const uint8_t*>(player_ped))
            return 0;
        int count = 0;
        for (uint32_t i = 0; i < cap && count < max_peds; ++i) {
            const uint32_t fl = flags[i];
            if ((fl & alive_mask) != alive_mask)
                continue;
            const uint8_t* ped = storage + static_cast<size_t>(i) * elem_size;
            const uint32_t eid = *reinterpret_cast<const uint32_t*>(ped + 0x9C);
            if ((eid & 0x1FFFFu) != i || ((eid >> 17) & 0x1Fu) != pool_idx)
                continue;
            if ((eid >> 22) != ((fl >> 17) & 0x3FFu))
                continue;
            out_peds[count++] = const_cast<uint8_t*>(ped);
        }
        return count;
    }, [&]() -> int {
        return 0;
    });
}

bool seh_fast_pose_extract(const void* job, void** out_state, float** out_frame, uint8_t** out_records, int* out_fast_n)
{
    return guarded<bool>([&]() -> bool {
        const auto* j = static_cast<const uint8_t*>(job);
        if (!is_valid_ptr(j))
            return false;
        float* frame = *reinterpret_cast<float* const*>(j + 0x28);
        void* state = *reinterpret_cast<void* const*>(j + 0x30);
        uint8_t* records = *reinterpret_cast<uint8_t* const*>(j + 0x38);
        if (!is_valid_frame_ptr(frame) || !is_valid_ptr(state) || !is_valid_ptr(records))
            return false;
        const int fast_n = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(state) + 0x1D4);
        if (fast_n <= 0 || fast_n > kMaxBones)
            return false;
        *out_state = state;
        *out_frame = frame;
        *out_records = records;
        *out_fast_n = fast_n;
        return true;
    }, [&]() -> bool {
        return false;
    });
}

int seh_bone_count(const uint8_t* state)
{
    return guarded<int>([&]() -> int {
        if (!is_valid_ptr(state))
            return -1;
        const uint32_t groups = *reinterpret_cast<const uint32_t*>(state + 0x14);
        if (groups == 0 || groups > 64)
            return -1;
        int n = 0;
        for (uint32_t gi = 0; gi < groups; ++gi) {
            const uint8_t* grp = *reinterpret_cast<uint8_t* const*>(state + 0x18 + 8 * gi);
            if (!is_valid_ptr(grp))
                return -1;
            n += *reinterpret_cast<const uint16_t*>(grp + 0x6C);
        }
        return n;
    }, [&]() -> int {
        return -2;
    });
}

// Reads eval_pose's slot table (*state + posed*0x60 + 0x30) so we never touch unposed LOD bones.
bool seh_bone_posed_mask(const uint8_t* state, int n, uint8_t* out_mask)
{
    return guarded<bool>([&]() -> bool {
        if (!is_valid_ptr(state) || n <= 0)
            return false;
        const uint8_t* base = *reinterpret_cast<uint8_t* const*>(state);
        if (!is_valid_ptr(base))
            return false;
        const uint32_t posed = *reinterpret_cast<const uint32_t*>(state + 0x1D8);
        if (posed == 0 || posed > static_cast<uint32_t>(kMaxBones))
            return false;
        const auto* slots = reinterpret_cast<const int16_t*>(base + static_cast<size_t>(posed) * 0x60u + 0x30u);
        for (int b = 0; b < n; ++b)
            out_mask[b] = (slots[b] != -1) ? 1u : 0u;
        return true;
    }, [&]() -> bool {
        return false;
    });
}

// bind pose: per bone, rotation (float4) at +0x00 and position at +0x10 of a 0x50-byte record
bool seh_read_bind(const uint8_t* state, int n, float* rot4, float* pos3, float* scl4, int* parent, ParentOfFn* parent_of)
{
    return guarded<bool>([&]() -> bool {
        const uint32_t groups = *reinterpret_cast<const uint32_t*>(state + 0x14);
        int b = 0;
        for (uint32_t gi = 0; gi < groups; ++gi) {
            const uint8_t* grp = *reinterpret_cast<uint8_t* const*>(state + 0x18 + 8 * gi);
            if (!is_valid_ptr(grp))
                return false;
            const int cnt = *reinterpret_cast<const uint16_t*>(grp + 0x6C);
            const uint8_t* def = *reinterpret_cast<uint8_t* const*>(grp + 0x28);
            if (cnt > 0 && !is_valid_ptr(def))
                return false;
            for (int i = 0; i < cnt && b < n; ++i, ++b) {
                const float* r = reinterpret_cast<const float*>(def + 0x50 * i);
                std::memcpy(rot4 + 4 * b, r, 16);
                std::memcpy(pos3 + 3 * b, r + 4, 12);
                if (scl4)
                    std::memcpy(scl4 + 4 * b, r + 8, 16);
            }
        }
        for (int i = 0; i < n; ++i)
            parent[i] = parent_of(const_cast<uint8_t*>(state), i);
        return b == n;
    }, [&]() -> bool {
        return false;
    });
}

// u16 rotation / position channel indices of the bones; returns false on a fault
bool seh_read_records(const uint8_t* records, int n, const int* bones, int count, int which, int* out)
{
    return guarded<bool>([&]() -> bool {
        for (int i = 0; i < count; ++i) {
            const int b = bones[i];
            out[i] = (b >= 0 && b < n) ? *reinterpret_cast<const uint16_t*>(records + 12 * b + which) : 0xFFFF;
        }
        return true;
    }, [&]() -> bool {
        return false;
    });
}

// how many bones of the skeleton read each of `idx` (channel offset `which`: 0 = pos, 2 = rot)
bool seh_count_channel_readers(const uint8_t* records, int n, int which, const int* idx, int count, int* readers)
{
    return guarded<bool>([&]() -> bool {
        for (int i = 0; i < count; ++i)
            readers[i] = 0;
        for (int b = 0; b < n; ++b) {
            const int r = *reinterpret_cast<const uint16_t*>(records + 12 * b + which) & 0x7FFF;
            for (int i = 0; i < count; ++i)
                if (idx[i] == r)
                    ++readers[i];
        }
        return true;
    }, [&]() -> bool {
        return false;
    });
}

bool seh_read_channel(const float* frame, int idx, size_t frame_bytes, const float* bind, float* out, int n)
{
    return guarded<bool>([&]() -> bool {
        if (!is_valid_frame_ptr(frame) || idx < 0 || (idx & 3) != 0 || idx >= 0x7FFC)
            return false;
        if (frame_bytes > 0 && (static_cast<size_t>(idx) + 4u) * 4u > frame_bytes)
            return false;
        const float* ch = frame + idx;
        uint32_t bits[4];
        std::memcpy(bits, ch, 16);
        const bool use_default = (bits[0] & bits[1] & bits[2] & bits[3]) == 0xFFFFFFFFu;
        const float* src = use_default ? bind : ch;
        for (int k = 0; k < n; ++k)
            out[k] = src[k];
        return true;
    }, [&]() -> bool {
        return false;
    });
}

bool seh_job_extract(const void* job, uint64_t base, PassKind pass, void** out_state, float** out_frame,
                     uint8_t** out_records, int* out_rec_count, size_t* out_frame_bytes,
                     bool* out_d2_4, bool* out_sig_miss, void** out_solver = nullptr)
{
    return guarded<bool>([&]() -> bool {
        if (out_d2_4)
            *out_d2_4 = false;
        if (out_sig_miss)
            *out_sig_miss = false;
        if (out_solver)
            *out_solver = nullptr;
        const auto* j = static_cast<const uint8_t*>(job);
        if (!is_valid_ptr(j))
            return false;
        if (pass == kPassCloth && out_solver) {
            void* sv = *reinterpret_cast<void* const*>(j + 0x40);
            if (is_valid_ptr(sv))
                *out_solver = sv;
        }
        float* frame = *reinterpret_cast<float* const*>(j + 0x28);
        if (!is_valid_frame_ptr(frame))
            return false;
        const size_t owner_off = (pass == kPassCloth) ? 0x38u : 0x30u;
        const uint8_t* owner = *reinterpret_cast<const uint8_t* const*>(j + owner_off);
        if (!is_valid_ptr(owner))
            return false;
        const uint8_t* frame_desc = nullptr;
        size_t frame_bytes = 0;
        if (pass == kPassCloth) {
            if (out_d2_4 && owner[0xD2] == 4u)
                *out_d2_4 = true;
            frame_desc = *reinterpret_cast<const uint8_t* const*>(j + 0x30);
            if (!is_valid_ptr(frame_desc))
                return false;
            frame_bytes = *reinterpret_cast<const uint32_t*>(frame_desc + 0x34);
        } else {
            frame_desc = owner + 8;
            frame_bytes = *reinterpret_cast<const uint16_t*>(frame_desc + 0x34);
        }
        if (frame_bytes < 16u || frame_bytes > 0x100000u)
            return false;
        const uint8_t* comp_container = *reinterpret_cast<const uint8_t* const*>(owner + 0x98);
        if (!is_valid_ptr(comp_container))
            return false;
        const uint8_t skel_comp_id = *reinterpret_cast<const uint8_t*>(base + kSkelCompIdxRva);
        const uint8_t slot_idx = comp_container[0xC0 + skel_comp_id];
        if (slot_idx == 0xFFu)
            return false;
        const uint8_t* skel_comp =
            *reinterpret_cast<const uint8_t* const*>(comp_container + 0x10 + static_cast<size_t>(slot_idx) * 8);
        if (!is_valid_ptr(skel_comp))
            return false;
        void* state = *reinterpret_cast<void* const*>(skel_comp + 0x60);
        if (!is_valid_ptr(state))
            return false;
        *out_state = state;
        const uint8_t* rec_holder = *reinterpret_cast<const uint8_t* const*>(owner + 0x88);
        if (!is_valid_ptr(rec_holder))
            return false;
        // Verify cached rec_holder matches THIS exact frame_desc and skeleton state (as in 0x144E2ABB0).
        // If stale (e.g. LOD/frame_desc changed before the job updated owner+0x88), skip safely.
        const uint64_t f_sig = *reinterpret_cast<const uint64_t*>(frame_desc + 0x28);
        const uint64_t s_sig = *reinterpret_cast<const uint64_t*>(static_cast<const uint8_t*>(state) + 0x1B8);
        const uint64_t expected = rec_holder_sig(f_sig, s_sig);
        if (*reinterpret_cast<const uint64_t*>(rec_holder) != expected) {
            if (out_sig_miss)
                *out_sig_miss = true;
            return false;
        }
        const uint32_t rec_bytes = *reinterpret_cast<const uint32_t*>(rec_holder + 0x18);
        const int rec_count = static_cast<int>(rec_bytes / 12u);
        if (rec_count <= 0 || rec_count > kMaxBones)
            return false;
        *out_frame = frame;
        *out_records = const_cast<uint8_t*>(rec_holder + 0x20);
        *out_rec_count = rec_count;
        *out_frame_bytes = frame_bytes;
        return true;
    }, [&]() -> bool {
        return false;
    });
}

bool seh_solver_reset_begin(void* solver, bool* out_had_bit)
{
    return guarded<bool>([&]() -> bool {
        if (out_had_bit)
            *out_had_bit = false;
        auto* s = static_cast<uint8_t*>(solver);
        if (!is_valid_ptr(s))
            return false;
        // Verified at 0x048B0631 / 0x0429CDBA / 0x042A59DF / 0x02B9FBC0:
        // [s+0x60] is the expression/cloth stream; [s+0x207] bit 0x10 triggers GTA VI's built-in
        // reset of all cloth/jiggle/spring solvers (0x90/0xC0/0xD0/0x128) to the current pose.
        if (!is_valid_ptr(*reinterpret_cast<void* const*>(s + 0x60)))
            return false;
        const uint8_t cur = s[0x207];
        if (out_had_bit)
            *out_had_bit = (cur & 0x10u) != 0;
        s[0x207] = static_cast<uint8_t>(cur | 0x10u);
        return true;
    }, [&]() -> bool {
        return false;
    });
}

void seh_solver_reset_end(void* solver, bool had_bit)
{
    if (had_bit)
        return;
    return guarded<void>([&]() -> void {
        auto* s = static_cast<uint8_t*>(solver);
        if (is_valid_ptr(s))
            s[0x207] = static_cast<uint8_t>(s[0x207] & ~0x10u);
    }, [&]() -> void {
    });
}

bool seh_read_raw16(const float* frame, int idx, size_t frame_bytes, uint32_t out[4])
{
    return guarded<bool>([&]() -> bool {
        if (!is_valid_frame_ptr(frame) || idx < 0 || (idx & 3) != 0 || idx >= 0x7FFC)
            return false;
        if (frame_bytes > 0 && (static_cast<size_t>(idx) + 4u) * 4u > frame_bytes)
            return false;
        std::memcpy(out, frame + idx, 16);
        return true;
    }, [&]() -> bool {
        return false;
    });
}

bool seh_blend_channel(float* frame, int idx, size_t frame_bytes, const float* bind, const float* ours, float w, int n,
                       uint32_t* out_written_bits = nullptr)
{
    return guarded<bool>([&]() -> bool {
        if (!is_valid_frame_ptr(frame) || idx < 0 || (idx & 3) != 0 || idx >= 0x7FFC)
            return false;
        if (frame_bytes > 0 && (static_cast<size_t>(idx) + 4u) * 4u > frame_bytes)
            return false;
        float* ch = frame + idx;
        uint32_t bits[4];
        std::memcpy(bits, ch, 16);
        const bool use_default = (bits[0] & bits[1] & bits[2] & bits[3]) == 0xFFFFFFFFu;
        float orig[4];
        std::memcpy(orig, use_default ? bind : ch, 16);
        if (n == 4) {
            const Q bq{bind[0], bind[1], bind[2], bind[3]};
            Q target{ours[0], ours[1], ours[2], ours[3]};
            if (qdot(target, bq) < 0.0f)
                target = {-target.x, -target.y, -target.z, -target.w};
            Q q;
            if (w >= 0.999f) {
                q = target;
            } else {
                q = slerp(Q{orig[0], orig[1], orig[2], orig[3]}, target, w);
                if (qdot(q, bq) < 0.0f)
                    q = {-q.x, -q.y, -q.z, -q.w};
            }
            ch[0] = q.x;
            ch[1] = q.y;
            ch[2] = q.z;
            ch[3] = q.w;
        } else {
            for (int k = 0; k < 3; ++k)
                ch[k] = orig[k] + (ours[k] - orig[k]) * w;
            if (use_default)
                ch[3] = bind[3];
        }
        if (out_written_bits)
            std::memcpy(out_written_bits, ch, 16);
        return true;
    }, [&]() -> bool {
        return false;
    });
}

// ---- pose thread ---------------------------------------------------------------------------------

bool prepare(Active& a, const float* frame, const uint8_t* records, int fast_n)
{
    const auto* st = static_cast<const uint8_t*>(a.state);
    const int n = seh_bone_count(st);
    if (n <= 0 || n > kMaxBones) {
        a.note = "could not read the skeleton (bone count " + std::to_string(n) + ")";
        return false;
    }
    std::vector<float> rot(4 * n), pos(3 * n), scl(4 * n);
    std::vector<int> parent(n);
    if (!seh_read_bind(st, n, rot.data(), pos.data(), scl.data(), parent.data(), g.parent_of)) {
        a.note = "could not read the bind pose";
        return false;
    }
    a.skel.parent = parent;
    a.skel.bind_rot.resize(n);
    a.skel.bind_pos.resize(n);
    a.bind_scale.resize(n);
    for (int b = 0; b < n; ++b) {
        a.skel.bind_rot[b] = {rot[4 * b], rot[4 * b + 1], rot[4 * b + 2], rot[4 * b + 3]};
        a.skel.bind_pos[b] = {pos[3 * b], pos[3 * b + 1], pos[3 * b + 2]};
        a.bind_scale[b] = {scl[4 * b], scl[4 * b + 1], scl[4 * b + 2], scl[4 * b + 3]};
        if (parent[b] >= b) {
            a.note = "bone " + std::to_string(b) + " comes before its parent " + std::to_string(parent[b]);
            return false;
        }
    }
    a.skel.entry_bone = a.entry_bone;
    for (int& b : a.skel.entry_bone)
        if (b >= n)
            b = -1;
    if (!a.rt.prepare(*a.clip, a.skel)) {
        a.note = a.rt.note;
        return false;
    }

    // Choose the best body-position bone(s) with a dedicated non-shared position track:
    // prefer SKEL_ROOT (common ancestor of Pelvis & Spine_Root, matching RAGE animations),
    // falling back to offset_bones (Pelvis / Spine_Root).
    auto has_dedicated_pos = [&](int b) -> bool {
        if (b < 0 || b >= n || !records)
            return false;
        int pidx = 0;
        if (!seh_read_records(records, n, &b, 1, 0, &pidx) || (pidx & 0x8000))
            return false;
        const int masked = pidx & 0x7FFF;
        int readers = 0;
        return seh_count_channel_readers(records, n, 0, &masked, 1, &readers) && readers == 1;
    };
    auto is_common_ancestor = [&](int cand) -> bool {
        if (cand < 0 || cand >= n)
            return false;
        for (int ob : a.rt.offset_bones)
            if (ob != cand && !a.rt.is_ancestor(a.skel, cand, ob))
                return false;
        return true;
    };

    std::vector<int> chosen_pos;
    if (a.skel_root_bone >= 0 && is_common_ancestor(a.skel_root_bone) && has_dedicated_pos(a.skel_root_bone)) {
        chosen_pos.push_back(a.skel_root_bone);
    } else {
        for (int anc = a.rt.root_bone; anc >= 0; anc = a.skel.parent[anc]) {
            if (is_common_ancestor(anc) && has_dedicated_pos(anc)) {
                chosen_pos.push_back(anc);
                break;
            }
        }
    }
    if (chosen_pos.empty()) {
        for (int ob : a.rt.offset_bones)
            if (has_dedicated_pos(ob))
                chosen_pos.push_back(ob);
    }

    // Read the ped's unmodified standing idle pose on body_chain + chosen_pos so facing direction
    // (live_basis) and foot grounding align with GTA VI's live standing idle.
    std::vector<Q> live_lrot = a.skel.bind_rot;
    std::vector<V3> live_lpos = a.skel.bind_pos;
    std::vector<uint8_t> got_rot(n, 0);
    if (is_valid_frame_ptr(frame) && is_valid_ptr(records)) {
        std::vector<uint8_t> pm(n, 1);
        if (fast_n > 0) {
            for (int b = 0; b < n; ++b)
                pm[b] = (b < fast_n) ? 1u : 0u;
        } else {
            seh_bone_posed_mask(st, n, pm.data());
        }
        const int rec_lim = (fast_n > 0 && fast_n < n) ? fast_n : n;
        std::vector<int> to_read = a.rt.body_chain;
        for (int b : chosen_pos)
            to_read.push_back(b);
        for (int b : to_read) {
            if (b < 0 || b >= rec_lim || !pm[b])
                continue;
            int ridx = 0, pidx = 0;
            if (seh_read_records(records, rec_lim, &b, 1, 2, &ridx) && !(ridx & 0x8000)) {
                const Q& bq = a.skel.bind_rot[b];
                const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
                float out[4]{};
                if (seh_read_channel(frame, ridx & 0x7FFF, 0, bind, out, 4)) {
                    live_lrot[b] = qnorm(Q{out[0], out[1], out[2], out[3]});
                    got_rot[b] = 1u;
                }
            }
            if (seh_read_records(records, rec_lim, &b, 1, 0, &pidx) && !(pidx & 0x8000)) {
                const V3& bp = a.skel.bind_pos[b];
                const float bind[4] = {bp.x, bp.y, bp.z, 0.0f};
                float out[3]{};
                if (seh_read_channel(frame, pidx & 0x7FFF, 0, bind, out, 3))
                    live_lpos[b] = {out[0], out[1], out[2]};
            }
        }
    }
    bool legs_complete = true;
    for (int idx_leg : {0, 1, 2, 4, 5, 6}) {
        const int lb = a.rt.leg_bones[idx_leg];
        if (lb >= 0 && lb < n && !got_rot[lb])
            legs_complete = false;
    }
    a.live_lrot = std::move(live_lrot);
    a.live_lpos = std::move(live_lpos);
    a.chosen_pos = std::move(chosen_pos);
    a.live_legs_complete = legs_complete;
    a.rt.configure_grounding(*a.clip, a.skel, a.chosen_pos, a.live_lrot, a.live_lpos, a.live_legs_complete);

    // Collect unwritten shoulder/arm helper subtrees strictly under the 8 arm bones
    // (Clavicles, UpperArms, Forearms, Hands). Skipping `in_write[b]` keeps all 67 posed SKEL_*
    // bones untouched, and excluding chest keeps torso/hem cloth simulation 100% live.
    a.arm_helpers.clear();
    {
        auto is_arm_anchor = [&](int p) -> bool {
            if (p < 0)
                return false;
            for (int s = 0; s < 2; ++s) {
                if (p == a.rt.arm_clav[s] || p == a.rt.arm_bones[s][0] || p == a.rt.arm_bones[s][1] || p == a.rt.arm_bones[s][2])
                    return true;
            }
            return false;
        };
        std::vector<uint8_t> in_arm_hlp(n, 0);
        for (int b = 0; b < n; ++b) {
            if (a.rt.in_write[b])
                continue;
            const int p = a.skel.parent[b];
            if (is_arm_anchor(p) || (p >= 0 && in_arm_hlp[p])) {
                in_arm_hlp[b] = 1u;
                a.arm_helpers.push_back(b);
            }
        }
    }

    char buf[512];
    int len = std::snprintf(buf, sizeof(buf),
                  "%s: skel %d, %d clip bones, %zu write, pos %d (live=%d, lbasis=%d, leg=%.2fm, scale=%.2f, bias=%+.3fm), basis (%.2f %.2f %.2f %.2f) [bind %.2f %.2f %.2f %.2f]",
                  a.clip_name.c_str(), n, a.rt.mapped, a.rt.write.size(),
                  a.chosen_pos.empty() ? -1 : a.chosen_pos[0], a.rt.used_live_idle ? 1 : 0, a.rt.used_live_basis ? 1 : 0,
                  a.rt.leg_length, a.rt.scale, a.rt.ground_bias,
                  a.rt.basis.x, a.rt.basis.y, a.rt.basis.z, a.rt.basis.w,
                  a.rt.bind_basis.x, a.rt.bind_basis.y, a.rt.bind_basis.z, a.rt.bind_basis.w);
    if (a.clip->version >= 3 && len > 0 && len < static_cast<int>(sizeof(buf)))
        len += std::snprintf(buf + len, sizeof(buf) - len, ", axes: %d same, %d flip, %d turn%s%s",
                             a.rt.axes_same, a.rt.axes_flipped, a.rt.axes_turned,
                             a.rt.turned_detail.empty() ? "" : " >20d:", a.rt.turned_detail.c_str());
    if (a.clip->version >= 3 && len > 0 && len < static_cast<int>(sizeof(buf))) {
        std::snprintf(buf + len, sizeof(buf) - len, ", fa_tw=(%+.1fd,%+.1fd)",
                      a.rt.arm_fa_rest_twist[0] * 57.29578f, a.rt.arm_fa_rest_twist[1] * 57.29578f);
    }
    a.note = buf;
    return true;
}

// Instant zero-latency preparation when switching clips on an already-calibrated skeleton.
// Preserves the ped's standing idle grounding/facing so stand<->walk transitions have zero
// height jump and zero 1-frame cloth/expression pop.
bool prepare_from_cached(Active& a, const Active& old)
{
    const int n = static_cast<int>(old.skel.parent.size());
    if (n <= 0 || n > kMaxBones || old.live_lrot.size() != static_cast<size_t>(n) ||
        old.live_lpos.size() != static_cast<size_t>(n))
        return false;
    a.skel.parent = old.skel.parent;
    a.skel.bind_rot = old.skel.bind_rot;
    a.skel.bind_pos = old.skel.bind_pos;
    a.skel.entry_bone = a.entry_bone;
    for (int& b : a.skel.entry_bone)
        if (b >= n)
            b = -1;
    if (!a.rt.prepare(*a.clip, a.skel)) {
        a.note = a.rt.note;
        return false;
    }
    a.live_lrot = old.live_lrot;
    a.live_lpos = old.live_lpos;
    a.chosen_pos = old.chosen_pos;
    a.live_legs_complete = old.live_legs_complete;
    a.rt.configure_grounding(*a.clip, a.skel, a.chosen_pos, a.live_lrot, a.live_lpos, a.live_legs_complete);
    a.arm_helpers = old.arm_helpers;
    a.bind_scale = old.bind_scale;
    a.hlp_cached_records = old.hlp_cached_records;
    a.hlp_cached_rec_n = old.hlp_cached_rec_n;
    a.hlp_rot_idx = old.hlp_rot_idx;
    a.hlp_pos_idx = old.hlp_pos_idx;
    a.hlp_scl_idx = old.hlp_scl_idx;

    char buf[512];
    int len = std::snprintf(buf, sizeof(buf),
                  "%s: skel %d, %d clip bones, %zu write, pos %d (cached, live=%d, lbasis=%d, leg=%.2fm, scale=%.2f, bias=%+.3fm), basis (%.2f %.2f %.2f %.2f)",
                  a.clip_name.c_str(), n, a.rt.mapped, a.rt.write.size(),
                  a.chosen_pos.empty() ? -1 : a.chosen_pos[0], a.rt.used_live_idle ? 1 : 0, a.rt.used_live_basis ? 1 : 0,
                  a.rt.leg_length, a.rt.scale, a.rt.ground_bias,
                  a.rt.basis.x, a.rt.basis.y, a.rt.basis.z, a.rt.basis.w);
    if (a.clip->version >= 3 && len > 0 && len < static_cast<int>(sizeof(buf)))
        len += std::snprintf(buf + len, sizeof(buf) - len, ", axes: %d same, %d flip, %d turn%s%s",
                             a.rt.axes_same, a.rt.axes_flipped, a.rt.axes_turned,
                             a.rt.turned_detail.empty() ? "" : " >20d:", a.rt.turned_detail.c_str());
    if (a.clip->version >= 3 && len > 0 && len < static_cast<int>(sizeof(buf)))
        std::snprintf(buf + len, sizeof(buf) - len, ", fa_tw=(%+.1fd,%+.1fd)",
                      a.rt.arm_fa_rest_twist[0] * 57.29578f, a.rt.arm_fa_rest_twist[1] * 57.29578f);
    a.note = buf;
    return true;
}

void prepare_guarded(Active* a, void* state, const float* frame, const uint8_t* records, int fast_n)
{
    if (!a || a->state != state || a->prep.load(std::memory_order_acquire) != 0)
        return;
    a->in_use.fetch_add(1, std::memory_order_acq_rel);
    {
        std::unique_lock lock(a->mtx);
        if (a->prep.load(std::memory_order_relaxed) == 0)
            a->prep.store(prepare(*a, frame, records, fast_n) ? 1 : -1, std::memory_order_release);
    }
    a->in_use.fetch_sub(1, std::memory_order_acq_rel);
}

float compute_weight(const Active& a, double now)
{
    const float elapsed = static_cast<float>(now - a.t_created);
    float w = std::fmin(1.0f, std::fmax(0.0f, elapsed) / a.blend_in);
    const double ts = a.t_stop.load(std::memory_order_acquire);
    if (ts > 0)
        w *= std::fmin(1.0f, std::fmax(0.0f, 1.0f - static_cast<float>(now - ts) / kBlendOut));
    return w;
}

void bump_pass_counter(Active& a, PassKind pass)
{
    if (pass == kPassCloth)
        a.cloth_calls.fetch_add(1, std::memory_order_relaxed);
    else if (pass == kPassExpr)
        a.expr_calls.fetch_add(1, std::memory_order_relaxed);
    else
        a.calls.fetch_add(1, std::memory_order_relaxed);
}

void reset_arm_helpers(Active& a, float* frame, const uint8_t* records, int rec_n, size_t frame_bytes, float w, bool record_stats)
{
    if (a.arm_helpers.empty() || !is_valid_frame_ptr(frame) || !is_valid_ptr(records) || w <= 1e-4f)
        return;
    const size_t nh = a.arm_helpers.size();
    if (a.hlp_cached_records != records || a.hlp_cached_rec_n != rec_n || a.hlp_rot_idx.size() != nh) {
        a.hlp_cached_records = records;
        a.hlp_cached_rec_n = rec_n;
        a.hlp_rot_idx.assign(nh, -1);
        a.hlp_pos_idx.assign(nh, -1);
        a.hlp_scl_idx.assign(nh, -1);
        std::vector<int> raw_r(nh, 0xFFFF), raw_p(nh, 0xFFFF), raw_s(nh, 0xFFFF);
        std::vector<int> m_r(nh, 0), m_p(nh, 0), m_s(nh, 0), cnt_r(nh, 0), cnt_p(nh, 0), cnt_s(nh, 0);
        if (seh_read_records(records, rec_n, a.arm_helpers.data(), static_cast<int>(nh), 2, raw_r.data()) &&
            seh_read_records(records, rec_n, a.arm_helpers.data(), static_cast<int>(nh), 0, raw_p.data()) &&
            seh_read_records(records, rec_n, a.arm_helpers.data(), static_cast<int>(nh), 4, raw_s.data())) {
            for (size_t k = 0; k < nh; ++k) {
                m_r[k] = raw_r[k] & 0x7FFF;
                m_p[k] = raw_p[k] & 0x7FFF;
                m_s[k] = raw_s[k] & 0x7FFF;
            }
            if (seh_count_channel_readers(records, rec_n, 2, m_r.data(), static_cast<int>(nh), cnt_r.data()) &&
                seh_count_channel_readers(records, rec_n, 0, m_p.data(), static_cast<int>(nh), cnt_p.data()) &&
                seh_count_channel_readers(records, rec_n, 4, m_s.data(), static_cast<int>(nh), cnt_s.data())) {
                for (size_t k = 0; k < nh; ++k) {
                    if (!(raw_r[k] & 0x8000) && cnt_r[k] == 1)
                        a.hlp_rot_idx[k] = m_r[k];
                    if (!(raw_p[k] & 0x8000) && cnt_p[k] == 1)
                        a.hlp_pos_idx[k] = m_p[k];
                    if (!(raw_s[k] & 0x8000) && cnt_s[k] == 1)
                        a.hlp_scl_idx[k] = m_s[k];
                }
            }
        }
    }
    float mt_deg = 0.0f;
    float mt_mm = 0.0f;
    float mt_scl = 0.0f;
    const bool have_scl = a.bind_scale.size() == a.skel.bind_rot.size();
    for (size_t k = 0; k < nh; ++k) {
        const int hb = a.arm_helpers[k];
        if (hb < 0 || hb >= rec_n || (hb < static_cast<int>(a.posed_mask.size()) && !a.posed_mask[hb]))
            continue;
        const int rch = a.hlp_rot_idx[k];
        if (rch >= 0) {
            const Q bq = qnorm(a.skel.bind_rot[hb]);
            const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
            if (record_stats) {
                float out[4]{};
                if (seh_read_channel(frame, rch, frame_bytes, bind, out, 4)) {
                    const Q lq = qnorm(Q{out[0], out[1], out[2], out[3]});
                    const float deg = 2.0f * std::acos(std::fmin(1.0f, std::fabs(qdot(lq, bq)))) * 57.29578f;
                    if (deg > mt_deg)
                        mt_deg = deg;
                }
            }
            seh_blend_channel(frame, rch, frame_bytes, bind, bind, w, 4);
        }
        const int pch = a.hlp_pos_idx[k];
        if (pch >= 0) {
            const V3& bp = a.skel.bind_pos[hb];
            const float bind[4] = {bp.x, bp.y, bp.z, 0.0f};
            if (record_stats) {
                float out[3]{};
                if (seh_read_channel(frame, pch, frame_bytes, bind, out, 3)) {
                    const float pmm = len(V3{out[0] - bp.x, out[1] - bp.y, out[2] - bp.z}) * 1000.0f;
                    if (pmm > mt_mm)
                        mt_mm = pmm;
                }
            }
            seh_blend_channel(frame, pch, frame_bytes, bind, bind, w, 3);
        }
        const int sch = a.hlp_scl_idx[k];
        if (sch >= 0 && have_scl && record_stats) {
            const Q& bs = a.bind_scale[hb];
            const float bind[4] = {bs.x, bs.y, bs.z, bs.w};
            float out[3]{};
            if (seh_read_channel(frame, sch, frame_bytes, bind, out, 3)) {
                const float ds = std::fmax(std::fabs(out[0] - bs.x), std::fmax(std::fabs(out[1] - bs.y), std::fabs(out[2] - bs.z)));
                if (ds > mt_scl)
                    mt_scl = ds;
            }
        }
    }
    if (record_stats) {
        a.mt_hlp_deg.store(mt_deg, std::memory_order_relaxed);
        a.mt_hlp_mm.store(mt_mm, std::memory_order_relaxed);
        a.mt_hlp_scl.store(mt_scl, std::memory_order_relaxed);
    }
}

void apply(Active& a, float* frame, uint8_t* records, int rec_count, size_t frame_bytes, PassKind pass, double now,
           int* out_marker_idx, uint32_t out_marker_bits[4], float weight_override = -1.0f, float hlp_w_override = -1.0f)
{
    std::unique_lock lock(a.mtx);
    if ((pass == kPassPose || pass == kPassFastPose) && a.prep.load(std::memory_order_relaxed) == 0)
        a.prep.store(prepare(a, frame, records, pass == kPassFastPose ? rec_count : 0) ? 1 : -1, std::memory_order_release);
    if (a.prep.load(std::memory_order_relaxed) != 1)
        return;
    if (!is_valid_frame_ptr(frame) || !is_valid_ptr(records))
        return;

    const auto* st = static_cast<const uint8_t*>(a.state);
    const int n = static_cast<int>(a.skel.parent.size());
    if (seh_bone_count(st) != n)
        return;
    const int rec_n = (rec_count > 0 && rec_count < n) ? rec_count : n;
    a.posed_mask.assign(n, 0);
    if (pass == kPassFastPose) {
        for (int b = 0; b < rec_n; ++b)
            a.posed_mask[b] = 1u;
    } else if (!seh_bone_posed_mask(st, n, a.posed_mask.data())) {
        return;
    }

    const float raw_w = compute_weight(a, now);
    const double ts = a.t_stop.load(std::memory_order_acquire);
    if (ts > 0 && raw_w <= 0.0f && weight_override < 0.0f) {
        a.finished.store(true, std::memory_order_release);
        return;
    }
    const float w = (weight_override >= 0.0f) ? weight_override : raw_w;
    const float cur_rate = a.rate.load(std::memory_order_relaxed);
    if (!a.rate_driven && std::fabs(cur_rate - 1.0f) < 1e-4f) {
        a.anim_t = std::fmax(0.0, now - a.t_start);
        a.last_eval_now = now;
    } else {
        if (!a.rate_driven) {
            a.rate_driven = true;
            a.anim_t = std::fmax(0.0, now - a.t_start);
            a.last_eval_now = now;
        }
        double dt = now - a.last_eval_now;
        if (dt > 0.0) {
            if (dt > 0.1)
                dt = 0.1;
            a.anim_t += dt * static_cast<double>(cur_rate);
            a.last_eval_now = now;
        }
    }
    const int count = static_cast<int>(a.rt.write.size());
    std::vector<int>& idx = a.rot_index;
    idx.resize(count);
    if (!seh_read_records(records, rec_n, a.rt.write.data(), count, 2, idx.data()))
        return;
    std::vector<int>& readers = a.shared_check;
    readers.resize(count);
    a.masked.resize(count);
    for (int i = 0; i < count; ++i)
        a.masked[i] = idx[i] & 0x7FFF;
    if (!seh_count_channel_readers(records, rec_n, 2, a.masked.data(), count, readers.data()))
        return;

    // Read current frame's live SKEL_ROOT rotation (parent < 0) so any tilt/roll/turn on
    // SKEL_ROOT is cancelled in real time instead of tilting the dancing body.
    Q live_root_rot = a.skel.bind_rot[0];
    if (rec_n > 0 && a.posed_mask[0]) {
        int r0 = 0;
        const int b0 = 0;
        if (seh_read_records(records, rec_n, &b0, 1, 2, &r0) && !(r0 & 0x8000)) {
            const Q& bq = a.skel.bind_rot[0];
            const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
            float out[4]{};
            if (seh_read_channel(frame, r0 & 0x7FFF, frame_bytes, bind, out, 4))
                live_root_rot = qnorm(Q{out[0], out[1], out[2], out[3]});
        }
    }

    // Build writability mask BEFORE evaluate() so children of missing-track LOD parents
    // compute exact local rotations relative to the parent's actual rotation in `frame`.
    a.writable.resize(count);
    a.fallback_lrot.resize(count);
    int no_track = 0, shared = 0;
    for (int i = 0; i < count; ++i) {
        const int b = a.rt.write[i];
        const bool has_track = !(idx[i] & 0x8000);
        const bool is_shared = has_track && readers[i] > 1;
        const bool ok_w = has_track && !is_shared && b >= 0 && b < rec_n && a.posed_mask[b];
        a.writable[i] = ok_w ? 1u : 0u;
        if (!has_track)
            ++no_track;
        else if (is_shared)
            ++shared;
        if (!ok_w) {
            Q actual = (b >= 0 && b < n) ? a.skel.bind_rot[b] : Q{};
            if (has_track && b >= 0 && b < rec_n && a.posed_mask[b]) {
                const float bind[4] = {actual.x, actual.y, actual.z, actual.w};
                float out[4]{};
                if (seh_read_channel(frame, a.masked[i], frame_bytes, bind, out, 4))
                    actual = qnorm(Q{out[0], out[1], out[2], out[3]});
            }
            a.fallback_lrot[i] = actual;
        }
    }

    a.rt.evaluate(*a.clip, a.skel, static_cast<float>(std::fmax(0.0, a.anim_t)), a.rot, a.pos,
                  &live_root_rot, a.writable.data(), a.fallback_lrot.data());

    int written = 0;
    for (int i = 0; i < count; ++i) {
        if (!a.writable[i])
            continue;
        const int b = a.rt.write[i];
        const Q& bq = a.skel.bind_rot[b];
        const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
        const float ours[4] = {a.rot[i].x, a.rot[i].y, a.rot[i].z, a.rot[i].w};
        uint32_t wbits[4]{};
        if (seh_blend_channel(frame, a.masked[i], frame_bytes, bind, ours, w, 4, wbits)) {
            if (written == 0 && out_marker_idx && out_marker_bits) {
                *out_marker_idx = a.masked[i];
                std::memcpy(out_marker_bits, wbits, 16);
            }
            ++written;
        }
    }
    // For LOD/crowd peds whose crExpressions job never runs (expr_calls == 0), drive RB_*
    // shoulder/forearm roll bones directly from the posed UpperArm / Hand axial twist so
    // shoulders and forearms deform smoothly instead of staying frozen at idle roll.
    if (a.clip->version >= 3 && a.expr_calls.load(std::memory_order_relaxed) == 0) {
        auto twist_x_of = [](Q q) -> float {
            q = qnorm(q);
            if (q.w < 0.0f)
                q = {-q.x, -q.y, -q.z, -q.w};
            const float l = std::hypot(q.x, q.w);
            if (l < 1e-6f)
                return 0.0f;
            return 2.0f * std::atan2(q.x / l, q.w / l);
        };
        auto write_rb = [&](int rb, Q target_q) {
            if (rb < 0 || rb >= rec_n || !a.posed_mask[rb])
                return;
            int ridx = 0;
            if (!seh_read_records(records, rec_n, &rb, 1, 2, &ridx) || (ridx & 0x8000))
                return;
            const int rmasked = ridx & 0x7FFF;
            int rcnt = 0;
            if (!seh_count_channel_readers(records, rec_n, 2, &rmasked, 1, &rcnt) || rcnt != 1)
                return;
            const Q& bq = a.skel.bind_rot[rb];
            const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
            const float ours[4] = {target_q.x, target_q.y, target_q.z, target_q.w};
            seh_blend_channel(frame, rmasked, frame_bytes, bind, ours, w, 4);
        };
        for (int side = 0; side < 2; ++side) {
            const int wi_u = a.rt.arm_write_idx[side][0];
            const int wi_h = a.rt.arm_write_idx[side][2];
            const int bu = a.rt.arm_bones[side][0];
            const int bf = a.rt.arm_bones[side][1];
            const int bh = a.rt.arm_bones[side][2];
            if (a.rb_arm[side] >= 0 && wi_u >= 0 && bu >= 0 && a.writable[wi_u]) {
                const Q dq = mul(conj(a.skel.bind_rot[bu]), a.rot[wi_u]);
                const float tw = twist_x_of(dq);
                const float half = -0.5f * tw;
                const Q rx{std::sin(0.5f * half), 0.0f, 0.0f, std::cos(0.5f * half)};
                if (a.skel.parent[a.rb_arm[side]] == bu) {
                    write_rb(a.rb_arm[side], qnorm(mul(a.skel.bind_rot[a.rb_arm[side]], rx)));
                }
            }
            if (a.rb_fore[side] >= 0 && wi_h >= 0 && bh >= 0 && bf >= 0 && a.writable[wi_h]) {
                const Q dq = mul(conj(a.skel.bind_rot[bh]), a.rot[wi_h]);
                const float tw = twist_x_of(dq);
                const float half = 0.5f * tw;
                const Q rx{std::sin(0.5f * half), 0.0f, 0.0f, std::cos(0.5f * half)};
                if (a.skel.parent[a.rb_fore[side]] == bf) {
                    write_rb(a.rb_fore[side], qnorm(mul(a.skel.bind_rot[a.rb_fore[side]], rx)));
                }
            }
        }
    }
    // body height / sway: SKEL_ROOT (preferred) or pelvis/spine_root, skipping shared channels
    int pos_written = 0;
    for (size_t k = 0; k < a.rt.pos_bones.size() && k < a.pos.size(); ++k) {
        int pidx = 0;
        const int pb = a.rt.pos_bones[k];
        if (pb < 0 || pb >= rec_n || !a.posed_mask[pb])
            continue;
        if (seh_read_records(records, rec_n, &pb, 1, 0, &pidx) && !(pidx & 0x8000)) {
            const int pmasked = pidx & 0x7FFF;
            int preaders = 0;
            if (seh_count_channel_readers(records, rec_n, 0, &pmasked, 1, &preaders) && preaders <= 1) {
                const V3& bp = a.skel.bind_pos[pb];
                const float bind[4] = {bp.x, bp.y, bp.z, 0};
                const float ours[4] = {a.pos[k].x, a.pos[k].y, a.pos[k].z, 0};
                if (seh_blend_channel(frame, pmasked, frame_bytes, bind, ours, w, 3))
                    ++pos_written;
            }
        }
    }
    // On kPassPose (AFTER GTA VI's 0x048B0590 expression/cloth pass and right BEFORE eval_pose
    // skins the mesh), reset dedicated arm/shoulder helper bones (rot & pos) to bind pose
    // (blended by hlp_w, kept at 1.0 during active emote-to-emote switches so idle never flashes).
    if (pass == kPassPose) {
        const float hw = (hlp_w_override >= 0.0f) ? hlp_w_override : w;
        reset_arm_helpers(a, frame, records, rec_n, frame_bytes, hw, true);
    }

    // Trigger GTA VI's cloth solver reset once after blend-in/emote switch finishes (never on
    // short 0.5s loops like Best Mates/Take The L/Floss where periodic resets could twitch hem cloth).
    if (pass == kPassPose && a.clip && w >= 0.999f && !a.blend_reset_done &&
        a.t_stop.load(std::memory_order_relaxed) == 0.0) {
        a.blend_reset_done = true;
        const int hi_s = g.slot_hi.load(std::memory_order_relaxed);
        for (int si = 0; si < hi_s; ++si) {
            if (g.slots[si].cur.load(std::memory_order_relaxed) == &a) {
                g.slots[si].reset_gen.fetch_add(1u, std::memory_order_release);
                break;
            }
        }
    }

    // Full 817-bone Loop-1 vs Loop-N diff on slot 0 (kPassPose, right before eval_pose skins the frame).
    // Pinpoints the exact bone(s) in `frame` that drift between Loop 1 and Loop 2+, or proves
    // `frame` is identical (meaning the bug is strictly post-eval_pose).
    if (pass == kPassPose && a.clip && a.clip->loop && w >= 0.999f && a.t_stop.load(std::memory_order_relaxed) == 0.0 &&
        g.slots[0].cur.load(std::memory_order_relaxed) == &a) {
        const double intro_d = static_cast<double>(a.clip->intro_duration());
        const double loop_d = (a.clip->frames > a.clip->loop_start && a.clip->fps > 0.0f)
                                  ? static_cast<double>(a.clip->frames - a.clip->loop_start) / a.clip->fps
                                  : 0.0;
        if (loop_d >= 1.5 && a.anim_t >= intro_d + 1.0) {
            const double rel = a.anim_t - intro_d;
            const int lidx = static_cast<int>(rel / loop_d);
            const double phase = std::fmod(rel, loop_d);
            if (!a.snap_taken && lidx == 0) {
                a.snap_rot.assign(n, Q{});
                a.snap_pos.assign(n, V3{});
                a.snap_has_r.assign(n, 0);
                a.snap_has_p.assign(n, 0);
                for (int b = 0; b < rec_n; ++b) {
                    if (!a.posed_mask[b])
                        continue;
                    int ridx = 0, pidx = 0;
                    if (seh_read_records(records, rec_n, &b, 1, 2, &ridx) && !(ridx & 0x8000)) {
                        const Q& bq = a.skel.bind_rot[b];
                        const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
                        float out[4]{};
                        if (seh_read_channel(frame, ridx & 0x7FFF, frame_bytes, bind, out, 4)) {
                            a.snap_rot[b] = qnorm(Q{out[0], out[1], out[2], out[3]});
                            a.snap_has_r[b] = 1u;
                        }
                    }
                    if (seh_read_records(records, rec_n, &b, 1, 0, &pidx) && !(pidx & 0x8000)) {
                        const V3& bp = a.skel.bind_pos[b];
                        const float bind[4] = {bp.x, bp.y, bp.z, 0.0f};
                        float out[3]{};
                        if (seh_read_channel(frame, pidx & 0x7FFF, frame_bytes, bind, out, 3)) {
                            a.snap_pos[b] = {out[0], out[1], out[2]};
                            a.snap_has_p[b] = 1u;
                        }
                    }
                }
                a.snap_phase = phase;
                a.snap_loop_idx = 0;
                a.snap_taken = true;
            } else if (a.snap_taken && lidx > a.snap_loop_idx && std::fabs(phase - a.snap_phase) < 0.045) {
                a.snap_loop_idx = lidx;
                struct DiffItem {
                    int b, p;
                    float deg, mm;
                    bool wr;
                };
                std::vector<DiffItem> items;
                float wr_max_deg = 0.0f;
                for (int b = 0; b < rec_n; ++b) {
                    if (!a.posed_mask[b])
                        continue;
                    float deg = 0.0f, mm = 0.0f;
                    if (a.snap_has_r[b]) {
                        int ridx = 0;
                        if (seh_read_records(records, rec_n, &b, 1, 2, &ridx) && !(ridx & 0x8000)) {
                            const Q& bq = a.skel.bind_rot[b];
                            const float bind[4] = {bq.x, bq.y, bq.z, bq.w};
                            float out[4]{};
                            if (seh_read_channel(frame, ridx & 0x7FFF, frame_bytes, bind, out, 4)) {
                                const Q lq = qnorm(Q{out[0], out[1], out[2], out[3]});
                                deg = 2.0f * std::acos(std::fmin(1.0f, std::fabs(qdot(lq, a.snap_rot[b])))) * 57.29578f;
                            }
                        }
                    }
                    if (a.snap_has_p[b]) {
                        int pidx = 0;
                        if (seh_read_records(records, rec_n, &b, 1, 0, &pidx) && !(pidx & 0x8000)) {
                            const V3& bp = a.skel.bind_pos[b];
                            const float bind[4] = {bp.x, bp.y, bp.z, 0.0f};
                            float out[3]{};
                            if (seh_read_channel(frame, pidx & 0x7FFF, frame_bytes, bind, out, 3)) {
                                mm = len(V3{out[0] - a.snap_pos[b].x, out[1] - a.snap_pos[b].y, out[2] - a.snap_pos[b].z}) * 1000.0f;
                            }
                        }
                    }
                    const bool is_wr = a.rt.in_write[b] != 0;
                    if (is_wr && deg > wr_max_deg)
                        wr_max_deg = deg;
                    if (deg > 2.0f || mm > 2.0f)
                        items.push_back({b, a.skel.parent[b], deg, mm, is_wr});
                }
                std::sort(items.begin(), items.end(), [](const DiffItem& x, const DiffItem& y) {
                    return (x.deg + x.mm * 0.5f) > (y.deg + y.mm * 0.5f);
                });
                char dbuf[512];
                int dlen = std::snprintf(dbuf, sizeof(dbuf), "L1->L%d (ph=%.2fs, wr_max=%.1fd, changed=%zu):",
                                         lidx + 1, phase, wr_max_deg, items.size());
                for (size_t k = 0; k < items.size() && k < 6 && dlen > 0 && dlen < static_cast<int>(sizeof(dbuf)) - 48; ++k) {
                    dlen += std::snprintf(dbuf + dlen, sizeof(dbuf) - dlen, " %sb%d/p%d:%.1fd/%.1fmm",
                                          items[k].wr ? "*" : "", items[k].b, items[k].p, items[k].deg, items[k].mm);
                }
                a.diff_report = dbuf;
                a.diff_ready.store(true, std::memory_order_release);
            }
        }
    }
    bump_pass_counter(a, pass);
    if (written > 0 || pass == kPassPose || pass == kPassFastPose) {
        a.written.store(written, std::memory_order_relaxed);
        a.pos_written.store(pos_written, std::memory_order_relaxed);
        a.no_track.store(no_track, std::memory_order_relaxed);
        a.shared.store(shared, std::memory_order_relaxed);
    }
}

void apply_guarded(Active* a, void* state, float* frame, uint8_t* records, int rec_count, size_t frame_bytes,
                   PassKind pass, double now, int* out_marker_idx, uint32_t out_marker_bits[4],
                   float weight_override = -1.0f, float hlp_w_override = -1.0f)
{
    if (!a || a->state != state || a->finished.load(std::memory_order_acquire))
        return;
    if (pass != kPassPose && pass != kPassFastPose && a->prep.load(std::memory_order_acquire) != 1)
        return;
    a->in_use.fetch_add(1, std::memory_order_acq_rel);
    apply(*a, frame, records, rec_count, frame_bytes, pass, now, out_marker_idx, out_marker_bits,
          weight_override, hlp_w_override);
    a->in_use.fetch_sub(1, std::memory_order_acq_rel);
}

void apply_slot(Slot& sl, int slot_idx, void* state, float* frame, uint8_t* records, int rec_count, size_t frame_bytes,
                PassKind pass)
{
    Active* cur = sl.cur.load(std::memory_order_acquire);
    if (!cur || cur->state != state)
        return;
    if (pass == kPassCloth && slot_idx > 0)
        g.npc_cloth_hits.fetch_add(1, std::memory_order_relaxed);
    if ((pass == kPassPose || pass == kPassFastPose) && cur->prep.load(std::memory_order_acquire) == 0)
        prepare_guarded(cur, state, frame, records, pass == kPassFastPose ? rec_count : 0);

    std::unique_lock slot_lock(sl.frame_mtx);
    cur = sl.cur.load(std::memory_order_acquire);
    if (!cur || cur->state != state)
        return;

    const double now = anim_now_s();
    const bool cur_ready = cur->prep.load(std::memory_order_acquire) == 1;
    const float w_cur = cur_ready ? compute_weight(*cur, now) : 0.0f;
    Active* prev = sl.prev.load(std::memory_order_acquire);
    const bool prev_alive = prev && prev->state == state && !prev->finished.load(std::memory_order_acquire) &&
                            prev->prep.load(std::memory_order_acquire) == 1;
    const bool switching = cur_ready && prev_alive && w_cur < 0.999f &&
                           cur->t_stop.load(std::memory_order_acquire) == 0.0;
    const float hlp_w = switching ? 1.0f : w_cur;

    // Per-frame dedup:
    // - Always dedup repeated cloth_job passes on the same frame so concurrent cloth threads
    //   never write while another cloth solver is reading `frame`.
    // - During partial blends (w < 1.0), also dedup across expr/pose passes so slerps never
    //   compound — EXCEPT always run reset_arm_helpers on kPassPose so idle helpers never flash
    //   during the 0.30s emote-to-emote switch transition!
    const bool allow_dedup = (pass == kPassCloth) || !cur_ready || (w_cur < 0.999f);
    if (allow_dedup && sl.last_frame == frame && sl.last_ch_idx >= 0 && (now - sl.last_write_time) < 0.015) {
        uint32_t cur_bits[4]{};
        if (seh_read_raw16(frame, sl.last_ch_idx, frame_bytes, cur_bits) &&
            std::memcmp(cur_bits, sl.last_ch_bits, 16) == 0) {
            if (pass == kPassPose && cur_ready && hlp_w > 1e-4f) {
                cur->in_use.fetch_add(1, std::memory_order_acq_rel);
                {
                    std::unique_lock lk(cur->mtx);
                    const int n = static_cast<int>(cur->skel.parent.size());
                    const int rec_n = (rec_count > 0 && rec_count < n) ? rec_count : n;
                    reset_arm_helpers(*cur, frame, records, rec_n, frame_bytes, hlp_w, false);
                }
                cur->in_use.fetch_sub(1, std::memory_order_acq_rel);
            }
            bump_pass_counter(*cur, pass);
            if (pass == kPassPose || pass == kPassFastPose)
                sl.last_frame = nullptr;
            return;
        }
    }

    int marker_idx = -1;
    uint32_t marker_bits[4]{};
    if (cur_ready) {
        if (switching) {
            // Keep outgoing emote at full weight (1.0) during the switch blend so GTA VI's
            // underlying idle stance (e.g. crossed arms) can never bleed through between emotes!
            const double pts = prev->t_stop.load(std::memory_order_acquire);
            const float prev_w = (pts <= 0.0 || pts >= now - 0.05) ? 1.0f : -1.0f;
            apply_guarded(prev, state, frame, records, rec_count, frame_bytes, pass, now, &marker_idx, marker_bits, prev_w, 0.0f);
        }
        apply_guarded(cur, state, frame, records, rec_count, frame_bytes, pass, now, &marker_idx, marker_bits, -1.0f, hlp_w);
    } else if (prev_alive) {
        // Never drop clothes/expressions back to idle for a frame while cur is preparing
        apply_guarded(prev, state, frame, records, rec_count, frame_bytes, pass, now, &marker_idx, marker_bits, 1.0f, 1.0f);
    } else {
        cur->job_skips.fetch_add(1, std::memory_order_relaxed);
    }

    if (pass == kPassPose || pass == kPassFastPose) {
        sl.last_frame = nullptr;
    } else if (marker_idx >= 0) {
        sl.last_frame = frame;
        sl.last_write_time = now;
        sl.last_ch_idx = marker_idx;
        std::memcpy(sl.last_ch_bits, marker_bits, 16);
    }
}

void apply_job_frame(void* job, PassKind pass, void** out_reset_solver = nullptr)
{
    if (out_reset_solver)
        *out_reset_solver = nullptr;
    const int hi = g.slot_hi.load(std::memory_order_acquire);
    if (hi <= 0)
        return;
    void* state = nullptr;
    float* frame = nullptr;
    uint8_t* records = nullptr;
    int rec_count = 0;
    size_t frame_bytes = 0;
    bool d2_4 = false;
    bool sig_miss = false;
    void* solver = nullptr;
    const bool ok = seh_job_extract(job, g.base, pass, &state, &frame, &records, &rec_count, &frame_bytes,
                                    &d2_4, &sig_miss, &solver);
    if (!state)
        return;
    for (int i = 0; i < hi; ++i) {
        Slot& sl = g.slots[i];
        Active* cur = sl.cur.load(std::memory_order_acquire);
        if (!cur || cur->state != state)
            continue;
        if (pass == kPassCloth) {
            if (d2_4)
                g.cloth_d2_4.fetch_add(1, std::memory_order_relaxed);
            if (sig_miss)
                g.cloth_sig_miss.fetch_add(1, std::memory_order_relaxed);
        }
        if (ok)
            apply_slot(sl, i, state, frame, records, rec_count, frame_bytes, pass);
        if (pass == kPassCloth && solver && out_reset_solver) {
            const uint32_t gen = sl.reset_gen.load(std::memory_order_acquire);
            if (gen > 0) {
                void* key = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(solver) | (d2_4 ? 1u : 0u));
                std::unique_lock lk(sl.frame_mtx);
                if (sl.reset_done_gen != gen) {
                    sl.reset_done_gen = gen;
                    sl.reset_done_cnt = 0;
                }
                bool already = false;
                for (int k = 0; k < sl.reset_done_cnt; ++k) {
                    if (sl.reset_done_solvers[k] == key) {
                        already = true;
                        break;
                    }
                }
                if (!already && sl.reset_done_cnt < 8) {
                    sl.reset_done_solvers[sl.reset_done_cnt++] = key;
                    *out_reset_solver = solver;
                }
            }
        }
        break;
    }
}

uintptr_t TITLE_ABI on_eval_pose(void* state, float* frame, uint8_t* records, uintptr_t defaults)
{
    poll_engine_pause();
    const int hi = g.slot_hi.load(std::memory_order_acquire);
    if (hi > 0 && is_valid_frame_ptr(frame) && is_valid_ptr(records)) {
        for (int i = 0; i < hi; ++i) {
            Slot& sl = g.slots[i];
            Active* cur = sl.cur.load(std::memory_order_acquire);
            if (!cur || cur->state != state)
                continue;
            apply_slot(sl, i, state, frame, records, 0, 0, kPassPose);
            break;
        }
    }
    return g.original(state, frame, records, defaults);
}

uint8_t TITLE_ABI on_fast_pose_job(void* job)
{
    poll_engine_pause();
    const int hi = g.slot_hi.load(std::memory_order_acquire);
    if (hi > 0) {
        void* state = nullptr;
        float* frame = nullptr;
        uint8_t* records = nullptr;
        int fast_n = 0;
        if (seh_fast_pose_extract(job, &state, &frame, &records, &fast_n)) {
            for (int i = 0; i < hi; ++i) {
                Slot& sl = g.slots[i];
                Active* cur = sl.cur.load(std::memory_order_acquire);
                if (!cur || cur->state != state)
                    continue;
                apply_slot(sl, i, state, frame, records, fast_n, 0, kPassFastPose);
                break;
            }
        }
    }
    return g.fast_pose_original(job);
}

void clean_arm_helpers_after_cloth(void* job)
{
    const int hi = g.slot_hi.load(std::memory_order_acquire);
    if (hi <= 0)
        return;
    void* state = nullptr;
    float* frame = nullptr;
    uint8_t* records = nullptr;
    int rec_count = 0;
    size_t frame_bytes = 0;
    if (!seh_job_extract(job, g.base, kPassCloth, &state, &frame, &records, &rec_count, &frame_bytes, nullptr, nullptr) || !state)
        return;
    for (int i = 0; i < hi; ++i) {
        Slot& sl = g.slots[i];
        Active* cur = sl.cur.load(std::memory_order_acquire);
        if (!cur || cur->state != state)
            continue;
        std::unique_lock slot_lock(sl.frame_mtx);
        cur = sl.cur.load(std::memory_order_acquire);
        if (!cur || cur->state != state || cur->finished.load(std::memory_order_acquire) ||
            cur->prep.load(std::memory_order_acquire) != 1)
            break;
        cur->in_use.fetch_add(1, std::memory_order_acq_rel);
        {
            std::unique_lock lk(cur->mtx);
            const int n = static_cast<int>(cur->skel.parent.size());
            const int rec_n = (rec_count > 0 && rec_count < n) ? rec_count : n;
            const double now = anim_now_s();
            Active* prev = sl.prev.load(std::memory_order_acquire);
            const bool prev_alive = prev && prev->state == state && !prev->finished.load(std::memory_order_acquire) &&
                                    prev->prep.load(std::memory_order_acquire) == 1;
            const float w_cur = compute_weight(*cur, now);
            const bool switching = cur->t_stop.load(std::memory_order_acquire) == 0.0 && prev_alive && w_cur < 0.999f;
            const float w = switching ? 1.0f : w_cur;
            reset_arm_helpers(*cur, frame, records, rec_n, frame_bytes, w, false);
        }
        cur->in_use.fetch_sub(1, std::memory_order_acq_rel);
        break;
    }
}

uint8_t TITLE_ABI on_cloth_job(void* job)
{
    void* reset_solver = nullptr;
    apply_job_frame(job, kPassCloth, &reset_solver);
    bool had_bit = false;
    bool did_reset = false;
    if (reset_solver) {
        did_reset = seh_solver_reset_begin(reset_solver, &had_bit);
        if (did_reset)
            g.cloth_resets.fetch_add(1, std::memory_order_relaxed);
    }
    const uint8_t ret = g.cloth_original(job);
    if (did_reset)
        seh_solver_reset_end(reset_solver, had_bit);
    // Clean arm helpers immediately after each 0x048B0590 pass so subsequent cloth/collision passes
    // collide the T-shirt sleeves against the exact same clean arm geometry that eval_pose skins.
    clean_arm_helpers_after_cloth(job);
    return ret;
}

uint8_t TITLE_ABI on_expr_job(void* job)
{
    // 0x0435EC20 is crmtMotionTree::Evaluate: it builds `frame` from scratch (overwriting anything
    // written beforehand). Run our pose + arm-helper reset IMMEDIATELY AFTER it finishes so cloth,
    // expressions (0x048B0590), and eval_pose all see our clean posed frame with zero idle bleed.
    const uint8_t ret = g.expr_original(job);
    apply_job_frame(job, kPassExpr);
    return ret;
}

// ---- script tick ---------------------------------------------------------------------------------

std::string json_str(std::string_view json, std::string_view key)
{
    const std::string pat = "\"" + std::string(key) + "\"";
    size_t p = json.find(pat);
    if (p == std::string_view::npos)
        return {};
    p = json.find(':', p + pat.size());
    if (p == std::string_view::npos)
        return {};
    p = json.find('"', p);
    if (p == std::string_view::npos)
        return {};
    const size_t e = json.find('"', p + 1);
    if (e == std::string_view::npos)
        return {};
    return std::string(json.substr(p + 1, e - p - 1));
}

std::string hex_of(const uint8_t handle[16])
{
    static const char* digits = "0123456789abcdef";
    std::string h(32, '0');
    for (int i = 0; i < 16; ++i) {
        h[2 * i] = digits[handle[i] >> 4];
        h[2 * i + 1] = digits[handle[i] & 15];
    }
    return h;
}

// tells the Luau mod what happened (script tick thread: delivered at once)
void status(const std::string& json)
{
    g.host->status(json.data(), json.size());
}

void retire(Active* a)
{
    if (!a)
        return;
    a->retired_at = now_s();
    g.retired.push_back(a);
}

void retire_slot(Slot& sl)
{
    {
        std::unique_lock lock(sl.frame_mtx);
        sl.last_frame = nullptr;
        sl.last_ch_idx = -1;
    }
    retire(sl.prev.exchange(nullptr, std::memory_order_acq_rel));
    retire(sl.cur.exchange(nullptr, std::memory_order_acq_rel));
}

void free_retired()
{
    const double now = anim_now_s();
    for (size_t i = 0; i < g.retired.size();) {
        Active* a = g.retired[i];
        if (now - a->retired_at > kFreeAfter && a->in_use.load(std::memory_order_acquire) == 0) {
            delete a;
            g.retired[i] = g.retired.back();
            g.retired.pop_back();
        } else {
            ++i;
        }
    }
    // Keep up to 64 clips cached in RAM (~25 MB) so revisiting emotes never stutters on disk I/O
    for (auto it = g.clips.begin(); it != g.clips.end();) {
        if (g.clips.size() > 64 && now - g.clip_used[it->first] > 300.0) {
            g.clip_used.erase(it->first);
            it = g.clips.erase(it);
        } else {
            ++it;
        }
    }
}

std::shared_ptr<const Clip> get_clip(const std::string& name, std::string& err)
{
    g.clip_used[name] = now_s();
    if (auto it = g.clips.find(name); it != g.clips.end())
        return it->second;
    auto c = std::make_shared<Clip>();
    for (const std::wstring& dir : g.poses_dirs) {
        const std::wstring path = dir + std::wstring(name.begin(), name.end()) + L".vian";
        err.clear();
        if (c->load(path.c_str(), err)) {
            g.clips[name] = c;
            return c;
        }
        if (err != "file not found")
            return nullptr;
        *c = Clip{};
    }
    return nullptr;
}

bool parse_handle(const std::string& hex, uint8_t out[16])
{
    if (hex.size() != 32)
        return false;
    auto nib = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1));
    };
    for (int i = 0; i < 16; ++i) {
        const int hi = nib(hex[2 * i]), lo = nib(hex[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<uint8_t>(hi * 16 + lo);
    }
    return true;
}

Slot* slot_of(const uint8_t handle[16])
{
    for (Slot& sl : g.slots) {
        Active* a = sl.cur.load(std::memory_order_acquire);
        if (a && std::memcmp(a->handle, handle, 16) == 0)
            return &sl;
    }
    return nullptr;
}

void play(const std::string& clip_name, const std::string& hex, bool from_loop, bool sync, bool keep_phase, bool is_player)
{
    for (char c : clip_name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            plog(VISE_LOG_WARN, "vi-emotes-pose: bad clip name");
            return;
        }
    uint8_t handle[16];
    if (clip_name.empty() || !parse_handle(hex, handle)) {
        plog(VISE_LOG_WARN, "vi-emotes-pose: bad clip name or ped handle");
        return;
    }
    std::string err;
    std::shared_ptr<const Clip> clip = get_clip(clip_name, err);
    if (!clip) {
        plog(VISE_LOG_WARN, "vi-emotes-pose: %s: %s", clip_name.c_str(), err.c_str());
        status(std::string(R"({"cmd":"prepared","ok":"0","ped":")") + hex + R"(","clip":")" + clip_name + R"("})");
        return;
    }
    void* ped = seh_handle_to_entity(g.handle_to_entity, handle);
    void* state = ped ? seh_ped_skeleton(g.ped_skeleton, ped) : nullptr;
    if (!is_valid_ptr(state)) {
        status(std::string(R"({"cmd":"prepared","ok":"0","reason":"no_skel","ped":")") + hex + R"(","clip":")" + clip_name + R"("})");
        return;
    }
    Slot* sl = slot_of(handle);
    if (is_player && sl && sl != &g.slots[0]) {
        retire_slot(*sl);
        sl = nullptr;
    }
    if (!sl) {
        if (is_player) {
            sl = &g.slots[0];
        } else {
            // Reserve slot 0 strictly for the player; synced NPCs use slots 1..kSlots-1.
            const int start_i = sync ? 1 : 0;
            for (int i = start_i; i < kSlots; ++i) {
                Active* cur = g.slots[i].cur.load(std::memory_order_acquire);
                if (!cur) {
                    sl = &g.slots[i];
                    break;
                }
            }
        }
    }
    if (!sl) {
        plog(VISE_LOG_WARN, "vi-emotes-pose: %d peds are already posed", kSlots);
        status(std::string(R"({"cmd":"prepared","ok":"0","reason":"full","ped":")") + hex + R"(","clip":")" + clip_name + R"("})");
        return;
    }

    auto* a = new Active();
    a->clip_ref = clip;
    a->clip = clip.get();
    a->clip_name = clip_name;
    std::memcpy(a->handle, handle, 16);
    a->ped = ped;
    a->state = state;
    a->skel_root_bone = seh_bone_index(g.bone_index, ped, joaat("SKEL_ROOT"));
    a->rb_arm[0] = seh_bone_index(g.bone_index, ped, joaat("RB_L_ArmRoll"));
    a->rb_arm[1] = seh_bone_index(g.bone_index, ped, joaat("RB_R_ArmRoll"));
    a->rb_fore[0] = seh_bone_index(g.bone_index, ped, joaat("RB_L_ForeArmRoll"));
    a->rb_fore[1] = seh_bone_index(g.bone_index, ped, joaat("RB_R_ForeArmRoll"));
    a->entry_bone.resize(clip->entries.size());
    int found = 0;
    for (size_t e = 0; e < clip->entries.size(); ++e) {
        int b = seh_bone_index(g.bone_index, ped, clip->entries[e].tag);
        if (b < 0 && clip->entries[e].alt_tag)
            b = seh_bone_index(g.bone_index, ped, clip->entries[e].alt_tag);
        a->entry_bone[e] = b;
        if (b >= 0)
            ++found;
    }
    const double now = anim_now_s();
    a->t_created = now;
    a->t_start = now - (from_loop ? clip->intro_duration() : 0.0);
    Active* old = sl->cur.load(std::memory_order_acquire);
    if (keep_phase && old && old->clip) {
        const double old_elapsed = std::fmax(0.0, now - old->t_start);
        const double old_intro = old->clip->intro_duration();
        const double old_loop = (old->clip->frames > old->clip->loop_start && old->clip->fps > 0.0f)
                                    ? static_cast<double>(old->clip->frames - old->clip->loop_start) / old->clip->fps
                                    : 0.0;
        double phase = 0.0;
        if (old_loop > 1e-4)
            phase = (old_elapsed >= old_intro) ? std::fmod(old_elapsed - old_intro, old_loop) : std::fmod(old_elapsed, old_loop);
        const double new_intro = clip->intro_duration();
        const double new_loop = (clip->frames > clip->loop_start && clip->fps > 0.0f)
                                    ? static_cast<double>(clip->frames - clip->loop_start) / clip->fps
                                    : 0.0;
        if (new_loop > 1e-4)
            phase = std::fmod(phase, new_loop);
        a->t_start = now - (new_intro + phase);
    } else if (sync) {
        // Same timing as another ped already doing this clip (or its _move variant if the player is walking)
        const std::string move_name = clip_name + "_move";
        Active* move_match = nullptr;
        for (Slot& s2 : g.slots) {
            Active* o = s2.cur.load(std::memory_order_acquire);
            if (!o || o == a || o->t_stop.load() != 0)
                continue;
            if (o->clip_name == clip_name) {
                a->t_start = o->t_start;
                move_match = nullptr;
                break;
            }
            if (!move_match && o->clip_name == move_name && o->clip)
                move_match = o;
        }
        if (move_match && move_match->clip) {
            const double m_elapsed = std::fmax(0.0, now - move_match->t_start);
            const double m_loop = (move_match->clip->frames > move_match->clip->loop_start && move_match->clip->fps > 0.0f)
                                      ? static_cast<double>(move_match->clip->frames - move_match->clip->loop_start) / move_match->clip->fps
                                      : 0.0;
            const double phase = (m_loop > 1e-4) ? std::fmod(m_elapsed, m_loop) : 0.0;
            a->t_start = now - (clip->intro_duration() + phase);
        }
    }
    if (old) {
        // Inherit standing idle calibration from old so switch is prepared before frame 0
        // (zero height jump, zero 1-frame cloth/expression pop).
        if (old->state == state && old->prep.load(std::memory_order_acquire) == 1) {
            std::unique_lock lock(old->mtx);
            if (prepare_from_cached(*a, *old))
                a->prep.store(1, std::memory_order_release);
        }
        // blend from the clip the ped is doing now
        a->blend_in = kBlendSwitch;
        // the old clip stays at full weight while the new one blends in over it, then fades
        if (old->t_stop.load() == 0)
            old->t_stop.store(now + kBlendSwitch, std::memory_order_release);
    }
    const int index = static_cast<int>(sl - g.slots);
    Active* replaced_prev = nullptr;
    {
        std::unique_lock lock(sl->frame_mtx);
        if (old)
            replaced_prev = sl->prev.exchange(old, std::memory_order_acq_rel);
        sl->last_frame = nullptr;
        sl->last_ch_idx = -1;
        sl->cur.store(a, std::memory_order_release);
    }
    if (replaced_prev)
        retire(replaced_prev);
    if (index + 1 > g.slot_hi.load(std::memory_order_relaxed))
        g.slot_hi.store(index + 1, std::memory_order_release);
    if (index == 0)
        plog(VISE_LOG_INFO, "vi-emotes-pose: play %s on slot %d (%u frames, intro %u), %d of %zu bones found", clip_name.c_str(),
             index, clip->frames, clip->loop_start, found, clip->entries.size());
}

void stop_slot(Slot& sl)
{
    Active* a = sl.cur.load(std::memory_order_acquire);
    if (a && a->t_stop.load() == 0) {
        a->t_stop.store(anim_now_s(), std::memory_order_release);
        a->t_stop_wall.store(now_s(), std::memory_order_release);
    }
}

void on_event(std::string_view json)
{
    const std::string cmd = json_str(json, "cmd");
    if (cmd == "hello") {
        status(R"({"cmd":"ready","version":"1.0.15","music":"1"})");
        return;
    }
    if (cmd == "pause") {
        g.luau_paused.store(json_str(json, "paused") == "1", std::memory_order_release);
        update_effective_pause();
        return;
    }
    if (cmd == "music_play") {
        std::wstring intro_w, loop_w;
        resolve_script_wav(json_str(json, "intro"), intro_w);
        resolve_script_wav(json_str(json, "loop"), loop_w);
        const bool should_loop = json_str(json, "loop_flag") != "0";
        const std::string vs = json_str(json, "vol");
        const float vol = vs.empty() ? 0.55f : std::strtof(vs.c_str(), nullptr);
        if (!g_music.play(intro_w, loop_w, should_loop, vol, g.paused.load(std::memory_order_acquire)))
            status(R"({"cmd":"music_fail"})");
        return;
    }
    if (cmd == "music_vol") {
        const std::string vs = json_str(json, "vol");
        if (!vs.empty())
            g_music.set_volume(std::strtof(vs.c_str(), nullptr));
        return;
    }
    if (cmd == "music_stop") {
        g_music.stop();
        return;
    }
    if (cmd == "scan_peds") {
        if ((!g.ped_grid_ready && !g.ped_pool_ready) || !g.entity_to_handle)
            return;
        void* player_ped = nullptr;
        const std::string phex = json_str(json, "ped");
        uint8_t phandle[16];
        if (!phex.empty() && parse_handle(phex, phandle))
            player_ped = seh_handle_to_entity(g.handle_to_entity, phandle);
        const std::string xs = json_str(json, "x");
        const std::string ys = json_str(json, "y");
        const std::string zs = json_str(json, "z");
        const std::string rs = json_str(json, "r");
        const bool has_pos = !xs.empty() && !ys.empty() && !zs.empty();
        const float cx = has_pos ? std::strtof(xs.c_str(), nullptr) : 0.0f;
        const float cy = has_pos ? std::strtof(ys.c_str(), nullptr) : 0.0f;
        const float cz = has_pos ? std::strtof(zs.c_str(), nullptr) : 0.0f;
        float radius = rs.empty() ? 500.0f : std::strtof(rs.c_str(), nullptr);
        if (!(radius > 1.0f))
            radius = 500.0f;

        std::vector<void*> ordered;
        ordered.reserve(1024);
        int n_grid = 0;
        if (g.ped_grid_ready && has_pos) {
            std::vector<void*> gpeds(1024);
            std::vector<float> gd2(1024);
            n_grid = seh_query_ped_grid(g.base, g.query_ped_grid, cx, cy, cz, radius, gpeds.data(), gd2.data(), 1024);
            std::vector<int> idx(static_cast<size_t>(n_grid));
            for (int i = 0; i < n_grid; ++i)
                idx[static_cast<size_t>(i)] = i;
            std::sort(idx.begin(), idx.end(), [&](int a, int b) { return gd2[static_cast<size_t>(a)] < gd2[static_cast<size_t>(b)]; });
            for (int i : idx)
                ordered.push_back(gpeds[static_cast<size_t>(i)]);
        }
        int n_pool = 0;
        if (g.ped_pool_ready && player_ped) {
            std::vector<void*> ppeds(1024);
            n_pool = seh_scan_entity_ped_pool(g.base, player_ped, ppeds.data(), 1024);
            for (int i = 0; i < n_pool; ++i)
                ordered.push_back(ppeds[static_cast<size_t>(i)]);
        }

        // Deduplicate pointers (closest grid hits first) and convert live peds to script handles.
        // Return up to 768 handles so driving peds in g_EntityPools never crowd out on-foot NPCs.
        constexpr int kMaxScanHandles = 768;
        std::vector<void*> seen;
        seen.reserve(ordered.size());
        std::vector<uint8_t> handles;
        handles.reserve(static_cast<size_t>(kMaxScanHandles) * 16u);
        int total = 0;
        for (void* p : ordered) {
            if (!p || p == player_ped)
                continue;
            if (std::find(seen.begin(), seen.end(), p) != seen.end())
                continue;
            seen.push_back(p);
            uint8_t h[16];
            if (seh_entity_to_handle(g.entity_to_handle, p, h) && seh_handle_to_entity(g.handle_to_entity, h) == p) {
                handles.insert(handles.end(), h, h + 16);
                ++total;
                if (total >= kMaxScanHandles)
                    break;
            }
        }
        if (total != g.last_scan_total) {
            g.last_scan_total = total;
            plog(VISE_LOG_INFO, "vi-emotes-pose: scan_peds: grid=%d pool=%d total=%d", n_grid, n_pool, total);
        }
        if (total == 0) {
            status(R"({"cmd":"peds","first":"1","list":""})");
            return;
        }
        constexpr int kChunk = 48;
        for (int off = 0; off < total; off += kChunk) {
            const int end = (off + kChunk < total) ? (off + kChunk) : total;
            std::string json_out = (off == 0) ? R"({"cmd":"peds","first":"1","list":")"
                                              : R"({"cmd":"peds","first":"0","list":")";
            json_out.reserve(48 + static_cast<size_t>(end - off) * 33u);
            for (int i = off; i < end; ++i) {
                if (i > off)
                    json_out.push_back(',');
                json_out += hex_of(handles.data() + static_cast<size_t>(i) * 16u);
            }
            json_out += R"("})";
            status(json_out);
        }
        return;
    }
    if (cmd == "wheel")
        return; // the host side reads the mouse wheel
    if (cmd == "rate") {
        const std::string hex = json_str(json, "ped");
        const std::string rs = json_str(json, "rate");
        uint8_t handle[16];
        if (!hex.empty() && !rs.empty() && parse_handle(hex, handle)) {
            if (Slot* sl = slot_of(handle)) {
                if (Active* cur = sl->cur.load(std::memory_order_acquire)) {
                    const float r = std::strtof(rs.c_str(), nullptr);
                    if (r > 0.0f && r == r)
                        cur->rate.store(std::fmax(0.25f, std::fmin(2.20f, r)), std::memory_order_relaxed);
                }
            }
        }
        return;
    }
    if (cmd == "play") {
        const std::string hex = json_str(json, "ped");
        const bool is_sync = json_str(json, "sync") == "1";
        const bool is_player = (json_str(json, "player") == "1") || !is_sync;
        uint8_t handle[16];
        if (is_player && parse_handle(hex, handle)) {
            g.luau_paused.store(false, std::memory_order_release);
            poll_engine_pause();
            update_effective_pause();
        }
        play(json_str(json, "clip"), hex, json_str(json, "loop") == "1", is_sync,
             json_str(json, "keep_phase") == "1", is_player);
    } else if (cmd == "stop") {
        const std::string hex = json_str(json, "ped");
        uint8_t handle[16];
        if (!hex.empty() && parse_handle(hex, handle)) {
            if (Slot* sl = slot_of(handle))
                stop_slot(*sl);
        } else {
            g.luau_paused.store(false, std::memory_order_release);
            poll_engine_pause();
            update_effective_pause();
            for (Slot& sl : g.slots)
                stop_slot(sl);
        }
    }
}

void tick_slot(Slot& sl, int index, bool& logged)
{
    const double anow = anim_now_s();
    const double wnow = now_s();
    Active* prev = sl.prev.load(std::memory_order_acquire);
    if (prev && (prev->finished.load() || (prev->t_stop.load() > 0 && anow - prev->t_stop.load() > 2.0) ||
                 (prev->t_stop_wall.load() > 0 && wnow - prev->t_stop_wall.load() > 1.5)))
        retire(sl.prev.exchange(nullptr, std::memory_order_acq_rel));
    Active* a = sl.cur.load(std::memory_order_acquire);
    if (!a)
        return;
    if (a->finished.load(std::memory_order_acquire) || (a->t_stop.load() > 0 && anow - a->t_stop.load() > 2.0) ||
        (a->t_stop_wall.load() > 0 && wnow - a->t_stop_wall.load() > 1.5)) {
        retire_slot(sl); // done, or the ped is no longer posed (gone, in a car...)
        if (index == 0)
            plog(VISE_LOG_INFO, "vi-emotes-pose: stopped");
        return;
    }
    // The ped can change its skeleton on LOD upgrade/downgrade or lose it when streamed out.
    // If a new valid skeleton exists while still playing, rebind seamlessly in-sync instead of
    // dropping the NPC into a frozen stand-still state.
    void* ped = seh_handle_to_entity(g.handle_to_entity, a->handle);
    void* st = ped ? seh_ped_skeleton(g.ped_skeleton, ped) : nullptr;
    if (st != a->state) {
        const bool stopping = a->t_stop.load(std::memory_order_acquire) > 0;
        if (!stopping && is_valid_ptr(ped) && is_valid_ptr(st) && a->clip_ref) {
            auto* nb = new Active();
            nb->clip_ref = a->clip_ref;
            nb->clip = a->clip;
            nb->clip_name = a->clip_name;
            std::memcpy(nb->handle, a->handle, 16);
            nb->ped = ped;
            nb->state = st;
            nb->skel_root_bone = seh_bone_index(g.bone_index, ped, joaat("SKEL_ROOT"));
            nb->rb_arm[0] = seh_bone_index(g.bone_index, ped, joaat("RB_L_ArmRoll"));
            nb->rb_arm[1] = seh_bone_index(g.bone_index, ped, joaat("RB_R_ArmRoll"));
            nb->rb_fore[0] = seh_bone_index(g.bone_index, ped, joaat("RB_L_ForeArmRoll"));
            nb->rb_fore[1] = seh_bone_index(g.bone_index, ped, joaat("RB_R_ForeArmRoll"));
            nb->entry_bone.resize(nb->clip->entries.size());
            for (size_t e = 0; e < nb->clip->entries.size(); ++e) {
                int b = seh_bone_index(g.bone_index, ped, nb->clip->entries[e].tag);
                if (b < 0 && nb->clip->entries[e].alt_tag)
                    b = seh_bone_index(g.bone_index, ped, nb->clip->entries[e].alt_tag);
                nb->entry_bone[e] = b;
            }
            nb->t_start = a->t_start;
            nb->t_created = anow;
            nb->blend_in = 0.08f;
            {
                std::unique_lock lock(sl.frame_mtx);
                sl.last_frame = nullptr;
                sl.last_ch_idx = -1;
            }
            retire(sl.prev.exchange(nullptr, std::memory_order_acq_rel));
            retire(sl.cur.exchange(nb, std::memory_order_acq_rel));
            return;
        }
        const std::string lost_hex = hex_of(a->handle);
        const std::string lost_clip = a->clip_name;
        if (index == 0)
            plog(VISE_LOG_INFO, "vi-emotes-pose: the ped's skeleton changed, stopping");
        retire_slot(sl);
        if (!stopping && index > 0) {
            status(std::string(R"({"cmd":"lost","ped":")") + lost_hex + R"(","clip":")" + lost_clip + R"("})");
        }
        return;
    }
    const int prep_val = a->prep.load(std::memory_order_acquire);
    const double age = anow - a->t_created;
    if (!a->reported.load() && (a->calls.load() > 0 || a->cloth_calls.load() > 0 || a->expr_calls.load() > 0 || (index == 0 && age > 1.5))) {
        std::unique_lock lock(a->mtx, std::try_to_lock);
        if (lock.owns_lock() && a->prep.load(std::memory_order_relaxed) != 0) {
            const int pv = a->prep.load(std::memory_order_relaxed);
            a->reported = true;
            if (index == 0 || pv != 1)
                plog(pv == 1 ? VISE_LOG_INFO : VISE_LOG_WARN, "vi-emotes-pose: slot %d: %s", index, a->note.c_str());
            status(std::string(R"({"cmd":"prepared","ok":")") + (pv == 1 ? "1" : "0") + R"(","ped":")" +
                   hex_of(a->handle) + R"(","clip":")" + a->clip_name + R"("})");
        } else if (index == 0 && age > 1.5 && a->calls.load() == 0 && prep_val == 0) {
            // Only timeout slot 0 (the player, always rendered). Off-screen NPCs are frustum-culled
            // by GTA VI until the camera turns toward them; keeping their slot armed ensures they
            // start dancing on the very first frame they enter view instead of standing frozen.
            a->reported = true;
            plog(VISE_LOG_WARN, "vi-emotes-pose: slot %d: the pose pass never ran for this skeleton", index);
            status(std::string(R"({"cmd":"prepared","ok":"0","reason":"no_pass","ped":")") + hex_of(a->handle) +
                   R"(","clip":")" + a->clip_name + R"("})");
        }
    }
    if (index == 0 && a->diff_ready.load(std::memory_order_acquire)) {
        std::unique_lock lock(a->mtx, std::try_to_lock);
        if (lock.owns_lock() && a->diff_ready.exchange(false, std::memory_order_acq_rel)) {
            plog(VISE_LOG_INFO, "vi-emotes-pose: %s: loop_diff %s", a->clip_name.c_str(), a->diff_report.c_str());
        }
    }
    if (!logged && g.log_t >= 5.0 && prep_val == 1) {
        logged = true;
        int busy = 0;
        for (Slot& s2 : g.slots)
            if (s2.cur.load())
                ++busy;
        const int npc_c = g.npc_cloth_hits.exchange(0, std::memory_order_relaxed);
        const int d24 = g.cloth_d2_4.exchange(0, std::memory_order_relaxed);
        const int smiss = g.cloth_sig_miss.exchange(0, std::memory_order_relaxed);
        const int crst = g.cloth_resets.exchange(0, std::memory_order_relaxed);
        plog(VISE_LOG_INFO, "vi-emotes-pose: %s: %d poses, %d expr, %d cloth, %d rot + %d pos written, %d without track, %d shared; %d peds posed (npc_cloth=%d d2_4=%d sig_miss=%d crst=%d mt_hlp=%.1fd/%.1fmm/s%.2f)",
             a->clip_name.c_str(), a->calls.load(), a->expr_calls.load(), a->cloth_calls.load(), a->written.load(), a->pos_written.load(),
             a->no_track.load(), a->shared.load(), busy, npc_c, d24, smiss, crst,
             a->mt_hlp_deg.load(std::memory_order_relaxed), a->mt_hlp_mm.load(std::memory_order_relaxed),
             a->mt_hlp_scl.load(std::memory_order_relaxed));
    }
}

void on_tick(double dt)
{
    poll_engine_pause();
    const double rdt = g.last_resume_dt.exchange(-1.0, std::memory_order_acq_rel);
    if (rdt >= 0.0) {
        plog(VISE_LOG_INFO, "vi-emotes-pose: resumed (paused %.2fs, flags=0x%X)", rdt,
             g.last_pause_flags.load(std::memory_order_relaxed));
    }
    const bool eff_p = g.paused.load(std::memory_order_acquire);
    if (eff_p != g.last_reported_paused) {
        g.last_reported_paused = eff_p;
        if (eff_p)
            plog(VISE_LOG_INFO, "vi-emotes-pose: paused (flags=0x%X)",
                 g.last_pause_flags.load(std::memory_order_relaxed));
        status(eff_p ? R"({"cmd":"paused","value":"1"})" : R"({"cmd":"paused","value":"0"})");
    }
    g.log_t += dt;
    bool logged = false;
    int new_hi = 0;
    for (int i = 0; i < kSlots; ++i) {
        tick_slot(g.slots[i], i, logged);
        if (g.slots[i].cur.load(std::memory_order_relaxed))
            new_hi = i + 1;
    }
    g.slot_hi.store(new_hi, std::memory_order_release);
    if (logged)
        g.log_t = 0;
    free_retired();
}

bool check_fn(const GameFn& f, const char* name)
{
    if (std::memcmp(reinterpret_cast<const void*>(g.base + f.rva), f.start, sizeof(f.start)) != 0) {
        plog(VISE_LOG_WARN, "vi-emotes-pose: %s does not match game build 1.0.2.1", name);
        return false;
    }
    return true;
}

} // namespace

extern "C" bool vie_init(const VieHost* host)
{
    if (g.host || !host || !host->base)
        return false;
    g.host = host;
    g.base = host->base;
    if (!check_fn(kHandleToEntity, "handle_to_entity") || !check_fn(kPedSkeleton, "ped_skeleton_of") ||
        !check_fn(kBoneIndex, "bone_index") || !check_fn(kParentOf, "parent_of"))
        return false;
    g.handle_to_entity = reinterpret_cast<HandleToEntityFn*>(g.base + kHandleToEntity.rva);
    g.ped_skeleton = reinterpret_cast<PedSkeletonFn*>(g.base + kPedSkeleton.rva);
    g.bone_index = reinterpret_cast<BoneIndexFn*>(g.base + kBoneIndex.rva);
    g.parent_of = reinterpret_cast<ParentOfFn*>(g.base + kParentOf.rva);
    if (check_fn(kEntityToHandle, "entity_to_handle")) {
        g.entity_to_handle = reinterpret_cast<EntityToHandleFn*>(g.base + kEntityToHandle.rva);
        if (check_fn(kGetClosestPedBody, "get_closest_ped") && check_fn(kQueryPedGrid, "query_ped_grid")) {
            g.query_ped_grid = reinterpret_cast<QueryPedGridFn*>(g.base + kQueryPedGrid.rva);
            g.ped_grid_ready = true;
        }
        g.ped_pool_ready = check_fn(kGetNearbyPedsBody, "entity_pools");
    }
    g.pause_flags_ready = check_fn(kPauseTimerFn, "pause_timer") && check_fn(kPauseUserFn, "pause_user") &&
                          check_fn(kPauseSysFn, "pause_sys");
    g.audio_pause_ready = check_fn(kAudioEngineFn, "audio_engine");

    g.scripts_dir = widen(host->scripts_dir) + L"/";
    g.poses_dirs = {g.scripts_dir + L"vi_emotes/poses/"};

    const auto hook = [&](uint64_t rva, const uint8_t* start, size_t len, auto* detour, auto** original, const char* name) {
        uintptr_t tramp = 0;
        const bool ok = std::memcmp(reinterpret_cast<const void*>(g.base + rva), start, len) == 0 &&
                        host->detour(g.base + rva, reinterpret_cast<uintptr_t>(detour), reinterpret_cast<uintptr_t*>(original)) &&
                        (tramp = reinterpret_cast<uintptr_t>(*original)) != 0;
        if (!ok)
            plog(VISE_LOG_WARN, "vi-emotes-pose: could not hook the %s pass (is another mod using it?)", name);
        return ok;
    };
    if (!check_fn(kEnqueuePose, "enqueue_pose"))
        return false;
    if (!hook(kEvalPoseRva, kEvalPoseStart, sizeof(kEvalPoseStart), &on_eval_pose, &g.original, "pose"))
        return false;
    const bool fast_ok = hook(kFastPoseJobRva, kFastPoseJobStart, sizeof(kFastPoseJobStart), &on_fast_pose_job, &g.fast_pose_original, "fast pose");
    const bool cloth_ok = hook(kClothJobRva, kClothJobStart, sizeof(kClothJobStart), &on_cloth_job, &g.cloth_original, "cloth");
    const bool expr_ok = hook(kExprJobRva, kExprJobStart, sizeof(kExprJobStart), &on_expr_job, &g.expr_original, "expressions");
    if (g.pause_flags_ready || g.audio_pause_ready)
        g.pause_thread = std::thread(&pause_thread_proc);
    plog(VISE_LOG_INFO, "vi-emotes-pose: ready (pose pass hooked%s%s%s%s)", fast_ok ? ", fast pose hooked" : "",
         expr_ok ? ", expr pass hooked" : "", cloth_ok ? ", cloth pass hooked" : "",
         g.pause_thread.joinable() ? ", pause watcher ready" : "");
    return true;
}

extern "C" void vie_event(const char* json, size_t len)
{
    if (g.host)
        on_event(std::string_view(json, len));
}

extern "C" void vie_tick(double dt)
{
    if (g.host)
        on_tick(dt);
}

// The hooks stay in place (a pose thread may be inside one), so nothing they read is freed.
extern "C" void vie_shutdown()
{
    if (!g.host)
        return;
    g.pause_stop.store(true, std::memory_order_release);
    if (g.pause_thread.joinable())
        g.pause_thread.join();
    g.slot_hi.store(0, std::memory_order_release);
    g_music.stop();
}
