/***************************************************************************
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   To the extent possible under law, the author(s) have dedicated all    *
 *   copyright and related neighboring rights to the below code to the     *
 *   public domain worldwide. The below code is distributed without any    *
 *   warranty.                                                             *
 *                                                                         *
 *   See: <https://creativecommons.org/publicdomain/zero/1.0/>             *
 ***************************************************************************/

// Diagnostic probe for core/memory/huge_alloc.cpp. Compares the shipped
// allocation scheme against alternatives to settle three claims:
//   A1  huge pages are silently absent without LUX_USE_HUGEPAGES
//   A2a a 64 B (not 128 B) aligned base makes 128 B records straddle two
//       128 B pairs, so the L2 adjacent-line prefetcher fetches wrong buddies
//   A2b unaligned base costs huge-page coverage at the region edges
// Fast mode (ctest default) is a correctness suite; --bench/--all are manual.

#include "core/memory/huge_alloc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <x86intrin.h>

#ifdef __linux__
#include <sys/mman.h>
#endif

namespace
{

constexpr std::size_t kAlign = 64;
constexpr std::size_t kHuge = 2u * 1024u * 1024u;
constexpr std::size_t kHpBytes = 128; // wf::Hp = HP_WORDS(32) * 4 B
constexpr std::size_t kHvBytes = 32;  // wf::Hv = HV_WORDS(8) * 4 B

std::size_t
RoundUp(std::size_t v, std::size_t a)
{
    return (v + (a - 1)) & ~(a - 1);
}

// Byte-for-byte copy of the header in huge_alloc.cpp.
struct Header
{
    void *base;
    std::size_t len;
    bool isMmap;
};

enum class Scheme
{
    Off64,     // shipped: user = RoundUp(base + sizeof(Header), 64)
    Off128,    // identical mapping, user forced 128 B aligned
    Aligned2M, // proposed: user 2 MiB aligned, header in slack
    NoMadvise, // mmap without MADV_HUGEPAGE -> 4 KiB pages on this box
    OperatorNew,
    RealLux
};

const char *
SchemeName(Scheme s)
{
    switch (s)
        {
        case Scheme::Off64:
            return "off64";
        case Scheme::Off128:
            return "off128";
        case Scheme::Aligned2M:
            return "aligned2m";
        case Scheme::NoMadvise:
            return "nomadvise";
        case Scheme::OperatorNew:
            return "operatornew";
        default:
            return "reallux";
        }
}

const Scheme kAll[]
    = { Scheme::Off64,     Scheme::Off128,      Scheme::Aligned2M,
        Scheme::NoMadvise, Scheme::OperatorNew, Scheme::RealLux };

struct Buf
{
    void *ptr = nullptr;
    std::size_t bytes = 0;
    std::size_t mapLen = 0; // VA actually reserved (waste accounting)
    Scheme scheme = Scheme::Off64;
};

Buf
MapAlloc(std::size_t bytes, Scheme s)
{
    Buf b;
    b.bytes = bytes;
    b.scheme = s;
    if (s == Scheme::RealLux)
        {
            b.ptr = lux2::HugeAlloc(bytes);
            b.mapLen = bytes; // not observable from outside
            return b;
        }
#ifdef __linux__
    if (s == Scheme::OperatorNew)
        {
            const std::size_t total
                = RoundUp(bytes + sizeof(Header) + kAlign, kAlign);
            void *p = ::operator new(total, std::align_val_t(kAlign));
            const std::uintptr_t aligned = RoundUp(
                reinterpret_cast<std::uintptr_t>(p) + sizeof(Header), kAlign);
            Header *h = reinterpret_cast<Header *>(aligned - sizeof(Header));
            h->base = p;
            h->len = total;
            h->isMmap = false;
            b.ptr = reinterpret_cast<void *>(aligned);
            b.mapLen = total;
            return b;
        }

    const bool twoM = (s == Scheme::Aligned2M);
    const std::size_t pad
        = twoM ? (sizeof(Header) + kHuge) : (sizeof(Header) + kAlign);
    const std::size_t mapLen = RoundUp(bytes + pad, kHuge);
    void *base = mmap(nullptr, mapLen, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED)
        {
            std::fprintf(stderr, "mmap(%zu MiB) failed\n", mapLen >> 20);
            std::exit(2);
        }
    if (s != Scheme::NoMadvise)
        madvise(base, mapLen, MADV_HUGEPAGE);

    const std::uintptr_t raw = reinterpret_cast<std::uintptr_t>(base);
    std::uintptr_t aligned;
    if (twoM)
        aligned = RoundUp(raw + sizeof(Header), kHuge);
    else if (s == Scheme::Off128)
        aligned = RoundUp(raw + sizeof(Header), 128);
    else
        aligned = RoundUp(raw + sizeof(Header), kAlign);

    Header *h = reinterpret_cast<Header *>(aligned - sizeof(Header));
    h->base = base;
    h->len = mapLen;
    h->isMmap = true;
    b.ptr = reinterpret_cast<void *>(aligned);
    b.mapLen = mapLen;
#else
    std::fprintf(stderr, "linux only\n");
    std::exit(2);
#endif
}

void
MapFree(Buf &b)
{
    if (!b.ptr)
        return;
    if (b.scheme == Scheme::RealLux)
        {
            lux2::HugeFree(b.ptr, b.bytes);
            b.ptr = nullptr;
            return;
        }
    Header *h = reinterpret_cast<Header *>(reinterpret_cast<char *>(b.ptr)
                                           - sizeof(Header));
#ifdef __linux__
    if (h->isMmap)
        {
            munmap(h->base, h->len);
            b.ptr = nullptr;
            return;
        }
#endif
    ::operator delete(h->base, h->len, std::align_val_t(kAlign));
    b.ptr = nullptr;
}

// ---------------------------------------------------------------- smaps ----

struct SmapsInfo
{
    bool found = false;
    std::uintptr_t start = 0, end = 0;
    std::size_t rssKB = 0, anonHugeKB = 0;
    int thpEligible = -1;
};

SmapsInfo
QueryRegion(const void *p)
{
    SmapsInfo out;
    const std::uintptr_t a = reinterpret_cast<std::uintptr_t>(p);
    std::ifstream f("/proc/self/smaps");
    std::string line;
    bool inRegion = false;
    while (std::getline(f, line))
        {
            std::uintptr_t s = 0, e = 0;
            if (std::sscanf(line.c_str(), "%lx-%lx", &s, &e) == 2)
                {
                    if (inRegion)
                        break; // walked past our VMA
                    inRegion = (a >= s && a < e);
                    if (inRegion)
                        {
                            out.found = true;
                            out.start = s;
                            out.end = e;
                        }
                    continue;
                }
            if (!inRegion)
                continue;
            unsigned long kb;
            if (std::sscanf(line.c_str(), "Rss: %lu kB", &kb) == 1)
                out.rssKB = kb;
            else if (std::sscanf(line.c_str(), "AnonHugePages: %lu kB", &kb)
                     == 1)
                out.anonHugeKB = kb;
            else if (std::sscanf(line.c_str(), "THPeligible: %d",
                                 &out.thpEligible)
                     != 1)
                out.thpEligible
                    = out.thpEligible; // field absent on old kernels
        }
    return out;
}

void
PrintEnv()
{
    std::printf("HugePagesEnabled() = %s\n",
                lux2::HugePagesEnabled() ? "yes" : "no");
    if (const char *e = getenv("LUX_PROBE_THP"))
        std::printf("  (override label: %s)\n", e);
    std::ifstream t("/sys/kernel/mm/transparent_hugepage/enabled");
    std::string s;
    std::getline(t, s);
    std::printf("THP sysfs          = %s\n", s.c_str());
    std::ifstream m("/proc/meminfo");
    while (std::getline(m, s))
        if (s.rfind("AnonHugePages:", 0) == 0
            || s.rfind("Hugepagesize:", 0) == 0)
            std::printf("  %s\n", s.c_str());
}

// ------------------------------------------------------------- workloads ----

using Clock = std::chrono::steady_clock;

double
Ns(const Clock::time_point &a, const Clock::time_point &b)
{
    return std::chrono::duration<double, std::nano>(b - a).count();
}

// One 8 B store per 64 B of a freshly mapped region: worst-case fault storm.
double
BenchFirstTouch(Buf &b)
{
    const auto t0 = Clock::now();
    volatile std::uint64_t *p = static_cast<volatile std::uint64_t *>(b.ptr);
    const std::size_t n = b.bytes / 64;
    for (std::size_t i = 0; i < n; ++i)
        p[i * 8] = i;
    const auto t1 = Clock::now();
    return Ns(t0, t1) / double(n ? n : 1);
}

// Sequential full-record read: what recx::LoadFields<HP_WORDS> does. This is
// the buddy-line test -- a 128 B record at base+64 straddles two 128 B pairs.
double
BenchScanFull(Buf &b)
{
    const float *base = static_cast<const float *>(b.ptr);
    const std::size_t nRec = b.bytes / kHpBytes;
    double acc = 0;
    const auto t0 = Clock::now();
    for (std::size_t r = 0; r < nRec; ++r)
        {
            const float *p = base + r * (kHpBytes / 4);
            for (int w = 0; w < 32; ++w)
                acc += p[w];
        }
    const auto t1 = Clock::now();
    if (acc == 1234.5)
        std::printf(" "); // keep the loads live
    return Ns(t0, t1) / double(nRec ? nRec : 1);
}

// Same walk over 32 B records (Hv). 32 divides 64 so alignment must not matter.
double
BenchScanHv(Buf &b)
{
    const float *base = static_cast<const float *>(b.ptr);
    const std::size_t nRec = b.bytes / kHvBytes;
    double acc = 0;
    const auto t0 = Clock::now();
    for (std::size_t r = 0; r < nRec; ++r)
        {
            const float *p = base + r * (kHvBytes / 4);
            for (int w = 0; w < 8; ++w)
                acc += p[w];
        }
    const auto t1 = Clock::now();
    if (acc == 1234.5)
        std::printf(" ");
    return Ns(t0, t1) / double(nRec ? nRec : 1);
}

std::uint64_t
Xorshift(std::uint64_t &s)
{
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return s;
}

// Random full-record gather: DTLB stress.
double
BenchGather(Buf &b, std::size_t probes)
{
    const float *base = static_cast<const float *>(b.ptr);
    const std::size_t nRec = b.bytes / kHpBytes;
    if (nRec < 2)
        return 0;
    std::uint64_t st = 0x9E3779B97F4A7C15ull;
    double acc = 0;
    const auto t0 = Clock::now();
    for (std::size_t k = 0; k < probes; ++k)
        {
            const std::size_t r = Xorshift(st) % nRec;
            const float *p = base + r * (kHpBytes / 4);
            acc += p[0] + p[31];
        }
    const auto t1 = Clock::now();
    if (acc == 1234.5)
        std::printf(" ");
    return Ns(t0, t1) / double(probes);
}

// One 16 B deposit accumulator, laid out exactly like DepRec.
struct Dep
{
    float x, y, z;
    std::uint32_t c;
};
static_assert(sizeof(Dep) == 16, "Dep must mirror DepRec");

// Mirror of sppm::AddDeposit: a single lock cmpxchg over the whole 16 B record.
// Using the shipped primitive matters because its cost is one round trip per
// cold line, which is what the profile shows.
inline void
AddDeposit(Dep &d, float v)
{
    __int128 *p = reinterpret_cast<__int128 *>(&d);
    __m128i old = _mm_load_si128(reinterpret_cast<const __m128i *>(p));
    const __m128 add = _mm_setr_ps(v, v, v, 0.f);
    const __m128i one = _mm_setr_epi32(0, 0, 0, 1);
    for (;;)
        {
            const __m128i sum
                = _mm_castps_si128(_mm_add_ps(_mm_castsi128_ps(old), add));
            const __m128i next
                = _mm_add_epi32(_mm_blend_epi32(sum, old, 0x8), one);
            const __int128 seen
                = __sync_val_compare_and_swap(p, (__int128)old, (__int128)next);
            if (seen == (__int128)old)
                return;
            old = (__m128i)seen;
        }
}

// SPPM-shaped replay: read a 128 B aux record, then atomically accumulate into
// a 16 B DepRec. Mirrors DepositVolume/ShadeVolume's memory traffic.
double
BenchDeposit(Buf &b, std::size_t probes)
{
    // Region = pixels of aux (128 B) followed by pixels of dep (16 B each).
    const std::size_t pixels = b.bytes / (kHpBytes + 16);
    if (pixels < 2)
        return 0;
    float *aux = static_cast<float *>(b.ptr);
    Dep *dep = reinterpret_cast<Dep *>(aux + pixels * (kHpBytes / 4));
    std::uint64_t st = 0xDEADBEEFCAFEBABEull;
    double acc = 0;
    const auto t0 = Clock::now();
    for (std::size_t k = 0; k < probes; ++k)
        {
            const std::size_t id = Xorshift(st) % pixels;
            const float *a = aux + id * (kHpBytes / 4);
            const float v = a[0] + a[31];
            AddDeposit(dep[id], v);
            acc += v;
        }
    const auto t1 = Clock::now();
    if (acc == 1234.5)
        std::printf(" ");
    return Ns(t0, t1) / double(probes);
}

void
TouchAll(Buf &b)
{
    volatile std::uint64_t *p = static_cast<volatile std::uint64_t *>(b.ptr);
    const std::size_t n = b.bytes / 64;
    for (std::size_t i = 0; i < n; ++i)
        p[i * 8] = 1;
}

// --------------------------------------------------------------- drivers ----

struct Opts
{
    std::size_t size = 128u << 20;
    int repeat = 5;
    std::string bench = "sanity";
    std::string only; // empty = all schemes
};

bool
WantScheme(Scheme s, const std::string &only)
{
    return only.empty() || only == SchemeName(s);
}

std::vector<Scheme>
Selected(const std::string &only)
{
    std::vector<Scheme> v;
    for (Scheme s : kAll)
        if (WantScheme(s, only))
            v.push_back(s);
    return v;
}

// Fresh-mapping alignment signature for a scheme, measured not assumed.
std::pair<std::uintptr_t, std::uintptr_t>
AlignmentOf(Scheme s, std::size_t bytes)
{
    Buf b = MapAlloc(bytes, s);
    const std::uintptr_t p = reinterpret_cast<std::uintptr_t>(b.ptr);
    MapFree(b);
    return { p % 128, p % kHuge };
}

// One line per scheme: timing plus the smaps facts that settle A1/A2b.
// fn is std::function so the probe-count benches can pass a capturing lambda.
void
RunBench(const char *name, const std::function<double(Buf &)> &fn,
         const Opts &o, bool touch)
{
    std::printf("\n== %s  size=%zu MiB repeat=%d ==\n", name, o.size >> 20,
                o.repeat);
    std::printf("%-12s %10s %10s %8s %8s %7s %9s %6s\n", "scheme", "min_ns",
                "med_ns", "mod128", "mod2M", "AHP%", "slack_KiB", "THP");
    for (Scheme s : Selected(o.only))
        {
            std::vector<double> samples;
            SmapsInfo si;
            std::size_t slack = 0;
            for (int r = 0; r < o.repeat; ++r)
                {
                    Buf b = MapAlloc(o.size, s);
                    // firsttouch must run on the fresh mapping; the others need
                    // the region resident first, and smaps is read after that
                    // touch-in.
                    if (!touch)
                        TouchAll(b);
                    if (r == 0)
                        {
                            si = QueryRegion(b.ptr);
                            slack = b.mapLen > b.bytes ? b.mapLen - b.bytes : 0;
                        }
                    samples.push_back(fn(b));
                    MapFree(b);
                }
            std::sort(samples.begin(), samples.end());
            const double mn = samples.front();
            const double med = samples[samples.size() / 2];
            const auto [m128, m2m] = AlignmentOf(s, o.size);
            std::printf("%-12s %10.2f %10.2f %8llu %8llu %7.1f %9zu %6d\n",
                        SchemeName(s), mn, med, (unsigned long long)m128,
                        (unsigned long long)m2m,
                        si.end > si.start ? 100.0 * double(si.anonHugeKB * 1024)
                                                / double(si.end - si.start)
                                          : -1.0,
                        slack >> 10, si.thpEligible);
        }
}

// ------------------------------------------------------------- sanity -------

int g_fail = 0;

void
Fail(const char *what)
{
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_fail;
}

void
CheckBasics()
{
    for (Scheme s : kAll)
        {
            for (std::size_t bytes : { 64u, 4096u, (1u << 20) + 7u, 33u << 20 })
                {
                    Buf b = MapAlloc(bytes, s);
                    if (!b.ptr)
                        Fail("null alloc");
                    if (reinterpret_cast<std::uintptr_t>(b.ptr) % kAlign)
                        Fail("alloc not 64B aligned");
                    char *p = static_cast<char *>(b.ptr);
                    p[0] = 0x11;
                    p[bytes - 1] = 0x22;
                    if (p[0] != 0x11 || p[bytes - 1] != 0x22)
                        Fail("read-back mismatch");
                    MapFree(b);
                }
        }
}

// The proposed scheme parks the Header in the slack before the user pointer.
// Nothing the renderer does may reach it: fill the whole user region, then
// re-read the header and free through it.
void
CheckHeaderIntegrity()
{
    for (Scheme s : { Scheme::Off64, Scheme::Off128, Scheme::Aligned2M })
        {
            const std::size_t bytes = 8u << 20;
            Buf b = MapAlloc(bytes, s);
            unsigned char *p = static_cast<unsigned char *>(b.ptr);
            for (std::size_t i = 0; i < bytes; ++i)
                p[i] = 0xA5;
            Header *h = reinterpret_cast<Header *>(p - sizeof(Header));
            if (h->len == 0 || h->base == nullptr)
                Fail("header clobbered by user-region writes");
            MapFree(b); // must not crash and must release the whole mapping
        }
}

// Interleaved churn: catches base/aliasing mistakes in the header-in-slack
// layout, which is where the proposed change is most fragile.
void
CheckChurn()
{
    std::vector<Buf> live;
    std::uint64_t st = 0x12345678ull;
    for (int i = 0; i < 10000; ++i)
        {
            const Scheme s = kAll[Xorshift(st) % 3];
            const std::size_t bytes = 4096 + (Xorshift(st) % (3u << 20));
            Buf b = MapAlloc(bytes, s);
            unsigned char *p = static_cast<unsigned char *>(b.ptr);
            p[0] = 0x5A;
            p[bytes - 1] = 0x3C;
            if (p[0] != 0x5A || p[bytes - 1] != 0x3C)
                Fail("churn canary");
            live.push_back(b);
            if (live.size() > 64)
                {
                    MapFree(live.front());
                    live.erase(live.begin());
                }
        }
    for (Buf &b : live)
        MapFree(b);
}

// The probe's off64 must reproduce the shipped allocator, or every number
// above is meaningless.
void
CheckMatchesReal()
{
    Buf a = MapAlloc(64u << 20, Scheme::Off64);
    Buf r = MapAlloc(64u << 20, Scheme::RealLux);
    const std::uintptr_t pa = reinterpret_cast<std::uintptr_t>(a.ptr);
    const std::uintptr_t pr = reinterpret_cast<std::uintptr_t>(r.ptr);
    if ((pa % 128) != (pr % 128))
        Fail("probe off64 alignment signature differs from lux2::HugeAlloc");
    MapFree(a);
    MapFree(r);
}

int
Sanity(const Opts &o)
{
    PrintEnv();
    CheckBasics();
    CheckHeaderIntegrity();
    CheckChurn();
    if (lux2::HugePagesEnabled())
        CheckMatchesReal();

    // Report, never assert: huge-page coverage is kernel policy, not our bug.
    std::printf("\ncoverage (64 MiB, touched):\n");
    std::printf("%-12s %8s %8s %7s %6s\n", "scheme", "mod128", "mod2M", "AHP%",
                "THP");
    for (Scheme s : Selected(o.only))
        {
            Buf b = MapAlloc(64u << 20, s);
            TouchAll(b);
            const SmapsInfo si = QueryRegion(b.ptr);
            std::printf(
                "%-12s %8llu %8llu %7.1f %6d\n", SchemeName(s),
                (unsigned long long)(reinterpret_cast<std::uintptr_t>(b.ptr)
                                     % 128),
                (unsigned long long)(reinterpret_cast<std::uintptr_t>(b.ptr)
                                     % kHuge),
                si.end > si.start ? 100.0 * double(si.anonHugeKB * 1024)
                                        / double(si.end - si.start)
                                  : -1.0,
                si.thpEligible);
            MapFree(b);
        }

    if (g_fail == 0)
        {
            std::printf("\nlux2hugeallocprobe: ALL CHECKS PASSED\n");
            return EXIT_SUCCESS;
        }
    std::fprintf(stderr, "%d check(s) failed\n", g_fail);
    return EXIT_FAILURE;
}

void
Usage()
{
    std::printf(
        "usage: lux2hugeallocprobe [mode] [opts]\n"
        "  (no mode)          correctness suite, ctest default\n"
        "  --bench <name>     firsttouch|scanfull|scanhv|gather|deposit\n"
        "  --all              every bench\n"
        "  --only <scheme>    off64|off128|aligned2m|nomadvise|operatornew|reallux\n"
        "  --size <bytes>     region size (default 128 MiB)\n"
        "  --repeat <n>       iterations per scheme (default 5)\n"
        "  --env              print THP/hugepage environment and exit\n");
}

} // namespace

int
main(int argc, char **argv)
{
    Opts o;
    bool all = false;
    for (int i = 1; i < argc; ++i)
        {
            const std::string a = argv[i];
            if (a == "--bench" && i + 1 < argc)
                o.bench = argv[++i];
            else if (a == "--only" && i + 1 < argc)
                o.only = argv[++i];
            else if (a == "--size" && i + 1 < argc)
                o.size = std::strtoull(argv[++i], nullptr, 10);
            else if (a == "--repeat" && i + 1 < argc)
                o.repeat = std::atoi(argv[++i]);
            else if (a == "--all")
                all = true;
            else if (a == "--env")
                {
                    PrintEnv();
                    return EXIT_SUCCESS;
                }
            else
                {
                    Usage();
                    return EXIT_FAILURE;
                }
        }

    if (!all && o.bench == "sanity")
        return Sanity(o);

    PrintEnv();
    const std::size_t probes = std::max<std::size_t>(1u << 20, o.size / 64);
    if (all || o.bench == "firsttouch")
        RunBench("firsttouch", BenchFirstTouch, o, true);
    if (all || o.bench == "scanfull")
        RunBench("scanfull", BenchScanFull, o, false);
    if (all || o.bench == "scanhv")
        RunBench("scanhv", BenchScanHv, o, false);
    if (all || o.bench == "gather")
        RunBench(
            "gather", [probes](Buf &b) { return BenchGather(b, probes); }, o,
            false);
    if (all || o.bench == "deposit")
        RunBench(
            "deposit", [probes](Buf &b) { return BenchDeposit(b, probes); }, o,
            false);
    return g_fail == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}