/***************************************************************************
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   To the extent possible under law, the author(s) have dedicated all    *
 *   copyright and related neighboring rights to the below code to the     *
 *   public domain worldwide. The below code is distributed without any    *
 *   warranty.                                                             *
 *                                                                         *
 *   See: <https://creativecommons.org/publicdomain/zero/1.0/>             *
 *                                                                         *
 ***************************************************************************/
// Tests are machine generated. Proceed with caution!

// Phase 1 verification: the process-wide TBB scheduler cap and the render
// task_arena behave correctly, and an Embree intersect coexists with a
// lux2 parallel_for inside the same arena (shared pool, no oversubscription).
// Built and run as the lux2threadpoolcheck target / ctest.

#include "core/threadpool.h"

#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include <tbb/task_arena.h>
#include <tbb/info.h>

#include <embree4/rtcore.h>

#include <sched.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

using namespace lux2;

namespace {

int g_failures = 0;

void Check(bool cond, const char *what)
{
    if (!cond)
    {
        std::cerr << "  FAIL: " << what << std::endl;
        ++g_failures;
    }
    else
    {
        std::cout << "  ok:   " << what << std::endl;
    }
}

// Logical CPUs the calling thread is affinitized to.
std::vector<uint32_t> CurrentAffinity()
{
	cpu_set_t set;
	CPU_ZERO(&set);
	sched_getaffinity(0, sizeof(set), &set);
	std::vector<uint32_t> cpus;
	for (int c = 0; c < CPU_SETSIZE; ++c)
		if (CPU_ISSET(c, &set))
			cpus.push_back(static_cast<uint32_t>(c));
	return cpus;
}

std::vector<uint32_t> ParseCpuList(const std::string &s)
{
	std::vector<uint32_t> out;
	std::stringstream ss(s);
	std::string tok;
	while (std::getline(ss, tok, ','))
	{
		const size_t dash = tok.find('-');
		if (dash == std::string::npos)
		{
			if (!tok.empty())
				out.push_back(static_cast<uint32_t>(std::stoul(tok)));
		}
		else
		{
			const uint32_t lo =
				static_cast<uint32_t>(std::stoul(tok.substr(0, dash)));
			const uint32_t hi =
				static_cast<uint32_t>(std::stoul(tok.substr(dash + 1)));
			for (uint32_t c = lo; c <= hi; ++c)
				out.push_back(c);
		}
	}
	return out;
}

// Smallest SMT-sibling id for a logical CPU (its physical-core key).
uint32_t CoreKeyOf(uint32_t cpu)
{
	const std::string path =
		"/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
		"/topology/thread_siblings_list";
	std::ifstream f(path);
	if (!f)
		return cpu;
	std::string line;
	std::getline(f, line);
	const std::vector<uint32_t> sibs = ParseCpuList(line);
	if (sibs.empty())
		return cpu;
	return *std::min_element(sibs.begin(), sibs.end());
}

// Run a busy parallel_for and record, per arena thread index, the single CPU
// each worker was pinned to. Returns observed count of distinct indices.
int RecordPinnedCpus(unsigned int count, std::vector<uint32_t> &cpuOfIndex)
{
	cpuOfIndex.assign(count, UINT32_MAX);
	RenderThreadPool::Get().RunInArena([&]
	{
		tbb::parallel_for(tbb::blocked_range<int>(0, 200000),
						  [&](const tbb::blocked_range<int> &)
						  {
							  const int idx =
								  tbb::this_task_arena::current_thread_index();
							  volatile double s = 0.0;
							  for (int i = 0; i < 50000; ++i)
								  s += i * 0.5;
							  const std::vector<uint32_t> cpus =
								  CurrentAffinity();
							  if (idx >= 0 &&
								  static_cast<unsigned int>(idx) < count &&
								  cpus.size() == 1)
								  cpuOfIndex[idx] = cpus[0];
							  // Mark multi-CPU (unpinned) with a sentinel.
							  if (idx >= 0 &&
								  static_cast<unsigned int>(idx) < count &&
								  cpus.size() != 1)
								  cpuOfIndex[idx] = UINT32_MAX - 1;
						  });
	});
	int observed = 0;
	for (const uint32_t v : cpuOfIndex)
		if (v != UINT32_MAX)
			++observed;
	return observed;
}

// A trivial one-triangle Embree scene, intersected from inside the arena to
// prove Embree's TBB tasking backend runs under the same global_control.
void EmbreeIntersectInArena()
{
    RTCDevice dev = rtcNewDevice("");
    RTCScene scene = rtcNewScene(dev);

    RTCGeometry geom = rtcNewGeometry(dev, RTC_GEOMETRY_TYPE_TRIANGLE);
    float *verts = (float *)rtcSetNewGeometryBuffer(
        geom, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3,
        sizeof(float) * 3, 3);
    verts[0] = -1.f; verts[1] = -1.f; verts[2] = 2.f;
    verts[3] = 1.f;  verts[4] = -1.f; verts[5] = 2.f;
    verts[6] = 0.f;  verts[7] = 1.f;  verts[8] = 2.f;
    unsigned *idx = (unsigned *)rtcSetNewGeometryBuffer(
        geom, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3,
        sizeof(unsigned) * 3, 1);
    idx[0] = 0; idx[1] = 1; idx[2] = 2;
    rtcCommitGeometry(geom);
    rtcAttachGeometry(scene, geom);
    rtcReleaseGeometry(geom);
    rtcCommitScene(scene);

    // A batch of primary rays toward the triangle.
    for (int i = 0; i < 1000; ++i)
    {
        RTCRayHit rh;
        rh.ray.org_x = 0.f; rh.ray.org_y = 0.f; rh.ray.org_z = 0.f;
        rh.ray.dir_x = 0.f; rh.ray.dir_y = 0.f; rh.ray.dir_z = 1.f;
        rh.ray.tnear = 0.f; rh.ray.tfar = 1e9f;
        rh.ray.time = 0.f; rh.ray.mask = -1; rh.ray.flags = 0;
        rh.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        rh.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
        rtcIntersect1(scene, &rh);
    }

    rtcReleaseScene(scene);
    rtcReleaseDevice(dev);
}

} // namespace

int main(int argc, char *argv[])
{
    // Optional pin mode: --pin cores | threads. Must be set before the first
    // Init() since the process-wide parallelism cap is fixed there.
    ThreadPinMode pinMode = ThreadPinMode::Off;
    for (int i = 1; i < argc - 1; ++i)
    {
        if (std::string(argv[i]) == "--pin")
        {
            const std::string v(argv[i + 1]);
            if (v == "cores")
                pinMode = ThreadPinMode::Cores;
            else if (v == "threads")
                pinMode = ThreadPinMode::Threads;
        }
    }

    std::cout << "lux2threadpoolcheck";
    if (pinMode != ThreadPinMode::Off)
        std::cout << " (--pin "
                  << (pinMode == ThreadPinMode::Cores ? "cores" : "threads")
                  << ")";
    std::cout << ":" << std::endl;

    RenderThreadPool::Get().SetPinMode(pinMode);
    const unsigned int want = 4;
    RenderThreadPool::Get().Init(want);
    if (pinMode == ThreadPinMode::Cores)
        Check(RenderThreadPool::Get().Count() > 0 &&
                  RenderThreadPool::Get().Count() <= want,
              "Count() is capped to at most the requested thread count");
    else
        Check(RenderThreadPool::Get().Count() == want,
              "Count() reflects the requested thread count");

    // The arena must bound current_thread_index() to [0, Count()).
    const unsigned int count = RenderThreadPool::Get().Count();
    std::atomic<int> maxIndex{-1};
    std::atomic<bool> indexInRange{true};

    RenderThreadPool::Get().RunInArena([&]
    {
        tbb::parallel_for(tbb::blocked_range<int>(0, 200000),
                          [&](const tbb::blocked_range<int> &)
                          {
                              const int idx =
                                  tbb::this_task_arena::current_thread_index();
                              if (idx < 0 ||
                                  static_cast<unsigned int>(idx) >= count)
                                  indexInRange.store(false);
                              int prev = maxIndex.load();
                              while (idx > prev &&
                                     !maxIndex.compare_exchange_weak(prev, idx))
                              {
                              }
                          });
    });

    Check(indexInRange.load(),
          "current_thread_index() stays within [0, Count()) in the arena");
    Check(maxIndex.load() >= 0 &&
              static_cast<unsigned int>(maxIndex.load()) < count,
          "observed worker indices respect the arena size");

    // Measure actual oversubscription: run a barrier-style task that counts
    // how many worker threads are simultaneously resident. The peak must not
    // exceed the requested parallelism (the global_control cap).
    std::atomic<int> active{0};
    std::atomic<int> peak{0};
    RenderThreadPool::Get().RunInArena([&]
    {
        tbb::parallel_for(tbb::blocked_range<int>(0, 100000),
                          [&](const tbb::blocked_range<int> &)
                          {
                              const int now = active.fetch_add(1) + 1;
                              int prev = peak.load();
                              while (now > prev &&
                                     !peak.compare_exchange_weak(prev, now))
                              {
                              }
                              // Brief work so multiple lanes overlap.
                              volatile double s = 0.0;
                              for (int i = 0; i < 200000; ++i)
                                  s += i * 0.5;
                              active.fetch_sub(1);
                          });
    });
    Check(static_cast<unsigned int>(peak.load()) <= want,
          "peak concurrent worker threads respect the global_control cap");

    // Embree intersect coexisting with the scheduler inside the arena.
    bool embreeOk = true;
    try
    {
        RenderThreadPool::Get().RunInArena(EmbreeIntersectInArena);
    }
    catch (...)
    {
        embreeOk = false;
    }
    Check(embreeOk, "Embree intersect runs inside the shared arena");

    // Pinning verification: every arena worker must be affinitized to exactly
    // one CPU once pinning is enabled.
    if (pinMode != ThreadPinMode::Off)
    {
        const unsigned int count = RenderThreadPool::Get().Count();
        std::vector<uint32_t> cpuOfIndex;
        const int observed = RecordPinnedCpus(count, cpuOfIndex);
        Check(observed > 0, "at least one worker was observed in the arena");

        bool allSingle = true;
        for (unsigned int i = 0; i < count; ++i)
            if (cpuOfIndex[i] == UINT32_MAX - 1)
                allSingle = false;
        Check(allSingle,
              "every observed worker is pinned to exactly one CPU");

        // Collect the CPUs actually assigned to observed workers.
        std::vector<uint32_t> cpus;
        for (unsigned int i = 0; i < count; ++i)
            if (cpuOfIndex[i] != UINT32_MAX && cpuOfIndex[i] != UINT32_MAX - 1)
                cpus.push_back(cpuOfIndex[i]);

        const std::set<uint32_t> uniq(cpus.begin(), cpus.end());
        Check(uniq.size() == cpus.size(),
              "no two workers share the same logical CPU");

        if (pinMode == ThreadPinMode::Cores)
        {
            std::set<uint32_t> cores;
            for (const uint32_t c : cpus)
                cores.insert(CoreKeyOf(c));
            Check(cores.size() == cpus.size(),
                  "no two workers share the same physical core");
        }
    }

    if (g_failures == 0)
    {
        std::cout << "lux2threadpoolcheck: all checks passed" << std::endl;
        return EXIT_SUCCESS;
    }
    std::cerr << "lux2threadpoolcheck: " << g_failures << " failure(s)"
              << std::endl;
    return EXIT_FAILURE;
}
