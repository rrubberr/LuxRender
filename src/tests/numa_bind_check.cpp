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

// Phase 3a verification: BindToNode restricts CPU affinity to a single NUMA
// node and leaves the process runnable. Skips cleanly when NUMA is not built
// in or the machine has a single node.

#include "core/numa/bind.h"

#include <sched.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <iostream>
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

} // namespace

int main()
{
    std::cout << "lux2numabindcheck:" << std::endl;

    if (!NumaAvailable())
    {
        std::cout << "  skip: NUMA not available (built without libnuma)"
                  << std::endl;
        return EXIT_SUCCESS;
    }

    const int nodes = NumaNodeCount();
    Check(nodes >= 1, "NumaNodeCount reports at least one node");
    if (nodes < 2)
    {
        std::cout << "  skip: single-node machine, nothing to bind"
                  << std::endl;
        return EXIT_SUCCESS;
    }

    const size_t before = CurrentAffinity().size();

    // Bind to node 1 and confirm the affinity mask shrank (node 1 is a strict
    // subset of the full set on a multi-node box).
    try
    {
        BindToNode(1);
    }
    catch (const std::exception &e)
    {
        std::cerr << "  FAIL: BindToNode(1) threw: " << e.what() << std::endl;
        return EXIT_FAILURE;
    }

    const std::vector<uint32_t> after = CurrentAffinity();
    Check(!after.empty(), "affinity mask is non-empty after bind");
    Check(after.size() < before,
          "binding to node 1 restricted the CPU set");

    // The process must still be runnable and able to allocate.
    volatile double s = 0.0;
    for (int i = 0; i < 1000000; ++i)
        s += i * 0.5;
    std::vector<char> buf(1 << 20, 7);
    Check(buf[1024] == 7 && s > 0.0, "process runs and allocates after bind");

    if (g_failures == 0)
    {
        std::cout << "lux2numabindcheck: all checks passed" << std::endl;
        return EXIT_SUCCESS;
    }
    std::cerr << "lux2numabindcheck: " << g_failures << " failure(s)"
              << std::endl;
    return EXIT_FAILURE;
}
