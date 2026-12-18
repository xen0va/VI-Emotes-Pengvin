// Runs the pose plugin against the title's real image, mapped but never started.
// build (in pengvin/): g++ -std=c++20 -O1 -g -maccumulate-outgoing-args -Inative tests/plugin_test.cpp -o plugin_test
// run:   plugin_test <game_scarlett_master.exe> <the package's scripts folder>
#include "../../poseplug/src/plugin.cpp"

#include <csetjmp>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <sys/mman.h>

static sigjmp_buf* t_jump = nullptr;
static int g_faults = 0, g_hooks = 0, g_fail = 0;
static std::string g_status, g_tune;

static void on_fault(int)
{
    if (!t_jump)
        _exit(99);
    ++g_faults;
    siglongjmp(*t_jump, 1);
}
static bool guard(void (*run)(uintptr_t), uintptr_t arg)
{
    sigjmp_buf here, *outer = t_jump;
    t_jump = &here;
    const bool ok = sigsetjmp(here, 1) == 0;
    if (ok)
        run(arg);
    t_jump = outer;
    return ok;
}
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++g_fail; } } while (0)

static uintptr_t TITLE_ABI real_eval(void* s, float* f, uint8_t* r, uintptr_t d) { return uintptr_t(s) ^ uintptr_t(f) ^ uintptr_t(r) ^ d; }
static uint8_t TITLE_ABI real_job(void* j) { return uint8_t(uintptr_t(j) >> 12); }
static bool detour(uintptr_t at, uintptr_t, uintptr_t* original)
{
    ++g_hooks;
    *original = at == g.base + kEvalPoseRva ? uintptr_t(&real_eval) : uintptr_t(&real_job);
    return true;
}

int main(int argc, char** argv)
{
    if (argc != 3)
        return 2;
    FILE* f = std::fopen(argv[1], "rb");
    uint8_t head[4096];
    if (!f || std::fread(head, 1, sizeof head, f) != sizeof head)
        return 2;
    const uint8_t* pe = head + *reinterpret_cast<uint32_t*>(head + 0x3C);
    const size_t size = *reinterpret_cast<const uint32_t*>(pe + 24 + 56);
    auto* image = static_cast<uint8_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    const uint8_t* sec = pe + 24 + *reinterpret_cast<const uint16_t*>(pe + 20);
    for (int i = 0; i < *reinterpret_cast<const uint16_t*>(pe + 6); ++i, sec += 40) {
        const auto* w = reinterpret_cast<const uint32_t*>(sec + 8); // vsize, rva, raw size, raw offset
        std::fseek(f, long(w[3]), SEEK_SET);
        CHECK(std::fread(image + w[1], 1, std::min(w[0], w[2]), f) == std::min(w[0], w[2]));
    }
    for (int s : {SIGSEGV, SIGBUS, SIGILL}) {
        struct sigaction a{};
        a.sa_handler = on_fault;
        a.sa_flags = SA_NODEFER;
        sigaction(s, &a, nullptr);
    }

    const VieHost host{
        uint64_t(image), argv[2],
        [](int, const char* t, size_t n) { std::printf("log: %.*s\n", int(n), t); },
        [](const char* t, size_t n) { g_status.assign(t, n); },
        guard, detour,
        [](const char* a, const char* b, bool, float, bool) { g_tune = std::string(a) + "|" + b; return true; },
        [] {}, [](float) {}, [](bool) {}};
    CHECK(vie_init(&host));
    CHECK(g_hooks == 4);
    CHECK(g.ped_grid_ready && g.ped_pool_ready && g.pause_flags_ready && g.audio_pause_ready);
    const auto event = [](std::string_view j) { g_status.clear(); vie_event(j.data(), j.size()); };
    event(R"({"cmd":"hello"})");
    CHECK(g_status.find("\"ready\"") != std::string::npos);

    // every clip the script can ask for loads
    int clips = 0;
    for (const auto& e : std::filesystem::directory_iterator(std::string(argv[2]) + "/vi_emotes/poses")) {
        vip::Clip c;
        if (e.path().extension() == ".vian") {
            std::string err;
            const bool ok = c.load(e.path().wstring().c_str(), err);
            CHECK(ok);
            clips += ok;
        }
    }
    std::printf("clips loaded: %d\n", clips);

    event(R"({"cmd":"music_play","intro":"vi_emotes/rdr/floss/intro.wav","loop":"vi_emotes/rdr/floss/loop.wav","loop_flag":"1","vol":"0.5"})");
    std::printf("music: %s\n", g_tune.c_str());

    // the hooks: straight through when idle, and with a slot that matches garbage
    auto* eval = reinterpret_cast<EvalPoseFn*>(&on_eval_pose);
    CHECK(eval(reinterpret_cast<void*>(0x1000), reinterpret_cast<float*>(0x20), reinterpret_cast<uint8_t*>(0x3), 0x40) == (0x1000 ^ 0x20 ^ 3 ^ 0x40));
    // a player the engine does not know: refused, with no crash
    event(R"({"cmd":"play","clip":"floss","ped":"8877665544332211aa99000000000000"})");
    for (int i = 0; i < 5; ++i)
        vie_tick(1 / 60.0);
    std::printf("unknown player: %s (faults caught so far %d)\n", g_status.c_str(), g_faults);
    g.slot_hi.store(1);
    auto* dead = static_cast<uint8_t*>(mmap(nullptr, 1 << 20, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    const int before = g_faults;
    for (auto* hook : {&on_fast_pose_job, &on_cloth_job, &on_expr_job})
        CHECK(hook(dead) == uint8_t(uintptr_t(dead) >> 12));
    std::printf("faults caught in hooks: %d\n", g_faults - before);
    CHECK(g_faults > before);
    g.slot_hi.store(0);
    vie_shutdown();
    std::puts(g_fail ? "FAILED" : "ALL PASS");
    return g_fail != 0;
}
