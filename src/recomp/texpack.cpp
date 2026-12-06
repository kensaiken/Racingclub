// Texture packs (see texpack.h). Everything slow (reading and decoding PNG files, building the smaller levels,
// writing dumps) runs on one background thread; the RSX thread only hashes the textures it uploads.
#include "recomp/texpack.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>

#include "recomp/rsx_core.h"
#include "recomp/rsx_gl.h"
#include "recomp/settings.h"
#ifdef _WIN32
extern "C" __declspec(dllimport) unsigned long __stdcall GetModuleFileNameW(void*, wchar_t*, unsigned long);
#endif

namespace gti::recomp {
bool host_png_load(const wchar_t* path, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);
bool host_png_save(const wchar_t* path, uint32_t w, uint32_t h, const uint8_t* rgba);
}

namespace gti::recomp::texpack {
namespace fs = std::filesystem;
using rsx::g_logMx;
namespace {

fs::path exe_dir() {
#ifdef _WIN32
    wchar_t exe[1024];
    const unsigned long n = GetModuleFileNameW(nullptr, exe, 1024);
    if (n > 0 && n < 1024) return fs::path(std::wstring(exe, n)).parent_path();
#endif
    return fs::current_path();
}

// The hash names the files of every pack ever made: never change it.
uint64_t hash_bytes(const uint8_t* p, size_t n, uint64_t seed) {
    uint64_t h = seed ^ (uint64_t(n) * 0x9E3779B97F4A7C15ull);
    auto mix = [&](uint64_t v) { v *= 0xff51afd7ed558ccdull; v ^= v >> 33; h ^= v; h = ((h << 31) | (h >> 33)) * 0xc4ceb9fe1a85ec53ull; };
    size_t k = 0;
    for (; k + 8 <= n; k += 8) { uint64_t v; std::memcpy(&v, p + k, 8); mix(v); }
    if (k < n) { uint64_t v = 0; std::memcpy(&v, p + k, n - k); mix(v); }
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 33;
    return h;
}

bool supported(uint32_t f) { return f == 0x85 || f == 0x86 || f == 0x87 || f == 0x88 || f == 0x9e; }
uint32_t block_bytes(uint32_t f) { return f == 0x86 ? 8 : 16; }
bool is_dxt(uint32_t f) { return f >= 0x86 && f <= 0x88; }

// ------------------------------------------------------------------ decoding (for the dumps)
void rgb565(uint16_t c, int o[3]) { o[0] = ((c >> 11) & 31) * 255 / 31; o[1] = ((c >> 5) & 63) * 255 / 63; o[2] = (c & 31) * 255 / 31; }
void colour_block(const uint8_t* b, uint8_t out[16][4], bool dxt1) {
    const uint16_t c0 = uint16_t(b[0] | b[1] << 8), c1 = uint16_t(b[2] | b[3] << 8);
    int pal[4][4];
    rgb565(c0, pal[0]); rgb565(c1, pal[1]);
    pal[0][3] = pal[1][3] = pal[2][3] = pal[3][3] = 255;
    if (!dxt1 || c0 > c1)
        for (int k = 0; k < 3; ++k) { pal[2][k] = (2 * pal[0][k] + pal[1][k]) / 3; pal[3][k] = (pal[0][k] + 2 * pal[1][k]) / 3; }
    else {
        for (int k = 0; k < 3; ++k) { pal[2][k] = (pal[0][k] + pal[1][k]) / 2; pal[3][k] = 0; }
        pal[3][3] = 0;
    }
    const uint32_t idx = uint32_t(b[4]) | uint32_t(b[5]) << 8 | uint32_t(b[6]) << 16 | uint32_t(b[7]) << 24;
    for (int t = 0; t < 16; ++t) { const int* c = pal[(idx >> (2 * t)) & 3]; for (int k = 0; k < 4; ++k) out[t][k] = uint8_t(c[k]); }
}
std::vector<uint8_t> decode(uint32_t f, uint32_t w, uint32_t h, bool linear, uint32_t pitch, const uint8_t* src) {
    std::vector<uint8_t> o(size_t(w) * h * 4);
    if (is_dxt(f)) {
        const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bb = block_bytes(f);
        for (uint32_t by = 0; by < bh; ++by)
            for (uint32_t bx = 0; bx < bw; ++bx) {
                const uint8_t* b = src + (size_t(by) * bw + bx) * bb;
                uint8_t px[16][4];
                colour_block(f == 0x86 ? b : b + 8, px, f == 0x86);
                if (f == 0x87) for (int t = 0; t < 16; ++t) px[t][3] = uint8_t(((b[t / 2] >> (4 * (t & 1))) & 15) * 17);
                if (f == 0x88) {
                    int a[8] = {b[0], b[1]};
                    if (a[0] > a[1]) for (int k = 1; k < 7; ++k) a[k + 1] = ((7 - k) * a[0] + k * a[1]) / 7;
                    else { for (int k = 1; k < 5; ++k) a[k + 1] = ((5 - k) * a[0] + k * a[1]) / 5; a[6] = 0; a[7] = 255; }
                    uint64_t bits = 0;
                    for (int k = 0; k < 6; ++k) bits |= uint64_t(b[2 + k]) << (8 * k);
                    for (int t = 0; t < 16; ++t) px[t][3] = uint8_t(a[(bits >> (3 * t)) & 7]);
                }
                for (int t = 0; t < 16; ++t) {
                    const uint32_t x = bx * 4 + (t & 3), y = by * 4 + t / 4;
                    if (x < w && y < h) std::memcpy(&o[(size_t(y) * w + x) * 4], px[t], 4);
                }
            }
        return o;
    }
    // A8R8G8B8 / D8R8G8B8: bytes A R G B, swizzled (Morton order) unless linear or not a power of two
    const bool swz = !linear && (w & (w - 1)) == 0 && (h & (h - 1)) == 0;
    uint32_t lw = 0, lh = 0;
    while ((1u << lw) < w) ++lw;
    while ((1u << lh) < h) ++lh;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t* s = src + (swz ? size_t(rsx::swizzle_index(x, y, lw, lh)) * 4 : (linear && pitch ? size_t(y) * pitch + x * 4 : (size_t(y) * w + x) * 4));
            uint8_t* d = &o[(size_t(y) * w + x) * 4];
            d[0] = s[1]; d[1] = s[2]; d[2] = s[3]; d[3] = f == 0x9e ? 255 : s[0];
        }
    return o;
}

// ------------------------------------------------------------------ smaller levels (2x2 box filter)
void build_levels(Image& im) {
    uint32_t w = im.w, h = im.h;
    while (w > 1 || h > 1) {
        const uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
        const std::vector<uint8_t>& s = im.levels.back();
        std::vector<uint8_t> d(size_t(nw) * nh * 4);
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x) {
                const uint32_t x0 = std::min(w - 1, 2 * x), x1 = std::min(w - 1, 2 * x + 1), y0 = std::min(h - 1, 2 * y), y1 = std::min(h - 1, 2 * y + 1);
                const uint8_t* p[4] = {&s[(size_t(y0) * w + x0) * 4], &s[(size_t(y0) * w + x1) * 4], &s[(size_t(y1) * w + x0) * 4], &s[(size_t(y1) * w + x1) * 4]};
                for (int k = 0; k < 4; ++k) d[(size_t(y) * nw + x) * 4 + k] = uint8_t((p[0][k] + p[1][k] + p[2][k] + p[3][k] + 2) / 4);
            }
        im.levels.push_back(std::move(d));
        w = nw; h = nh;
    }
}

// ------------------------------------------------------------------ state
struct Entry { fs::path path; int state = 0; Image im; };   // state 0 not loaded, 1 loading, 2 ready, 3 failed
std::mutex mx;
std::unordered_map<uint64_t, Entry> pack;
std::set<uint64_t> dumped;
std::deque<std::function<void()>> jobs;
std::condition_variable cv;
std::atomic<int> pendingLoads{0};
bool started = false, scanned = false;

void worker() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lk(mx);
            cv.wait(lk, [] { return !jobs.empty(); });
            job = std::move(jobs.front());
            jobs.pop_front();
        }
        job();
    }
}
void push(std::function<void()> job) {   // mx held
    jobs.push_back(std::move(job));
    cv.notify_one();
}

void start() {   // mx held
    if (!started) { started = true; std::thread(worker).detach(); }
    if (scanned || !settings().texHd) return;   // the packs are looked for the first time they are switched on
    scanned = true;
    const fs::path dir = exe_dir() / "texturas";
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) { RLOG("[texpack] no texture packs (%s)\n", dir.string().c_str()); return; }
    size_t n = 0, dup = 0;
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        std::wstring ext = it->path().extension().wstring();
        for (auto& c : ext) c = wchar_t(towlower(c));
        if (ext != L".png") continue;
        const std::string stem = it->path().stem().string();
        if (stem.size() < 16) continue;
        const std::string hex = stem.substr(stem.size() - 16);
        if (hex.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) continue;
        const uint64_t key = std::stoull(hex, nullptr, 16);
        if (pack.count(key)) { ++dup; continue; }   // the first pack found wins
        pack[key].path = it->path();
        ++n;
    }
    RLOG("[texpack] %zu replacement textures in %s%s\n", n, dir.string().c_str(), dup ? " (some repeated: the first one is used)" : "");
}

void load(uint64_t key) {
    fs::path path;
    { std::lock_guard<std::mutex> lk(mx); path = pack[key].path; }
    Image im;
    std::vector<uint8_t> rgba;
    const bool ok = host_png_load(path.wstring().c_str(), im.w, im.h, rgba);
    if (ok) { im.levels.push_back(std::move(rgba)); build_levels(im); }
    else RLOG("[texpack] cannot read %s\n", path.string().c_str());
    {
        std::lock_guard<std::mutex> lk(mx);
        Entry& e = pack[key];
        e.im = std::move(im);
        e.state = ok ? 2 : 3;
    }
    // once the queue of loads is empty, have every texture read again (those that now have a replacement change)
    if (--pendingLoads == 0 && ok) rsx::textures_rewritten();
}

void dump(uint64_t key, uint32_t f, uint32_t w, uint32_t h, bool linear, uint32_t pitch, std::vector<uint8_t> data) {
    const fs::path dir = exe_dir() / "texturas_volcadas";
    std::error_code ec;
    fs::create_directories(dir, ec);
    char name[64];
    std::snprintf(name, sizeof name, "%02x_%ux%u_%016llx.png", f, w, h, (unsigned long long)key);
    const fs::path path = dir / name;
    if (fs::exists(path, ec)) return;
    const std::vector<uint8_t> rgba = decode(f, w, h, linear, pitch, data.data());
    if (!host_png_save(path.wstring().c_str(), w, h, rgba.data())) RLOG("[texpack] cannot write %s\n", path.string().c_str());
}
} // namespace

bool enabled() { return settings().texHd || settings().texDump; }

const Image* lookup(uint32_t f, uint32_t w, uint32_t h, bool linear, uint32_t pitch, const uint8_t* data, int& lodShift) {
    lodShift = 0;
    if (!enabled() || !supported(f) || w < 4 || h < 4) return nullptr;
    {   // nothing to hash for: no pack installed and no dumping
        std::lock_guard<std::mutex> lk(mx);
        start();
        if (!settings().texDump && (pack.empty() || !settings().texHd)) return nullptr;
    }
    size_t bytes;
    if (is_dxt(f)) bytes = size_t((w + 3) / 4) * ((h + 3) / 4) * block_bytes(f);
    else bytes = linear && pitch ? size_t(pitch) * h : size_t(w) * h * 4;
    const uint64_t key = hash_bytes(data, bytes, (uint64_t(f) << 40) ^ (uint64_t(w) << 20) ^ h);
    std::lock_guard<std::mutex> lk(mx);
    start();
    if (settings().texDump && dumped.insert(key).second) {
        std::vector<uint8_t> copy(data, data + bytes);   // guest memory may change before the worker gets to it
        push([=, copy = std::move(copy)]() mutable { dump(key, f, w, h, linear, pitch, std::move(copy)); });
    }
    auto it = pack.find(key);
    if (it == pack.end()) return nullptr;
    Entry& e = it->second;
    if (e.state == 0) { e.state = 1; ++pendingLoads; push([key] { load(key); }); return nullptr; }
    if (e.state != 2) return nullptr;
    if (uint64_t(e.im.w) * h != uint64_t(e.im.h) * w) {   // another aspect ratio: the game's texture coordinates would not fit
        static std::set<uint64_t> warned;
        if (warned.insert(key).second) RLOG("[texpack] %s is %ux%u but the game's texture is %ux%u (another aspect ratio): ignored\n", e.path.filename().string().c_str(), e.im.w, e.im.h, w, h);
        return nullptr;
    }
    lodShift = int(std::lround(std::log2(double(e.im.w) / w)));
    static std::set<uint64_t> used;
    if (used.insert(key).second) RLOG("[texpack] using %s (%ux%u for %ux%u)\n", e.path.filename().string().c_str(), e.im.w, e.im.h, w, h);
    return &e.im;
}
} // namespace gti::recomp::texpack
