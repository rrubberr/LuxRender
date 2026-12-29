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

// Phase 3b verification: the coordinator spawns one lux2worker per NUMA node
// via posix_spawn with pre-remapped descriptors; each worker binds its node
// and reports its CPU affinity back over the socket. The coordinator checks
// that (a) every worker reported, (b) workers bound to different nodes report
// disjoint CPU sets, and (c) all children reap cleanly. No rendering yet.

#include "core/numa/bind.h"
#include "core/numa/spawn.h"

#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <set>
#include <string>
#include <vector>

using namespace lux2;

namespace
{

int g_failures = 0;

void
Check(bool cond, const char *what)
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

// Read a length-prefixed buffer from a socket. Returns false on EOF/error.
bool
RecvAll(int fd, std::vector<uint32_t> &out)
{
    uint32_t len = 0;
    ssize_t r = ::recv(fd, &len, sizeof(len), 0);
    if (r != static_cast<ssize_t>(sizeof(len)))
        return false;
    out.resize(len / sizeof(uint32_t));
    char *p = reinterpret_cast<char *>(out.data());
    size_t need = len;
    while (need > 0)
        {
            r = ::recv(fd, p, need, 0);
            if (r <= 0)
                return false;
            p += r;
            need -= size_t(r);
        }
    return true;
}

} // namespace

int
main()
{
    std::cout << "lux2numaspawncheck:" << std::endl;

    if (!NumaAvailable())
        {
            std::cout << "  skip: NUMA not available" << std::endl;
            return EXIT_SUCCESS;
        }
    const int nodes = NumaNodeCount();
    if (nodes < 2)
        {
            std::cout << "  skip: single-node machine" << std::endl;
            return EXIT_SUCCESS;
        }

    const std::string exe = FindWorkerBinary();
    Check(!exe.empty(), "FindWorkerBinary located lux2worker");
    if (access(exe.c_str(), X_OK) != 0)
        {
            std::cerr << "  FAIL: worker binary not executable: " << exe
                      << std::endl;
            return EXIT_FAILURE;
        }

    const int nSpawn = nodes < 4 ? nodes : 4;
    std::vector<int> svcs(nSpawn, -1); // coordinator ends
    std::vector<pid_t> pids(nSpawn, -1);
    std::vector<std::vector<uint32_t>> aff(nSpawn);

    for (int i = 0; i < nSpawn; ++i)
        {
            int sp[2];
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp) != 0)
                {
                    std::cerr << "  FAIL: socketpair" << std::endl;
                    return EXIT_FAILURE;
                }
            svcs[i] = sp[0];
            // ctl/film unused in 3b; reuse the socket pair's peer as
            // placeholders.
            const std::vector<std::string> args
                = { "--node", std::to_string(i) };
            try
                {
                    pids[i] = SpawnWorker(exe, args, sp[1], sp[1], sp[1]);
                }
            catch (const std::exception &e)
                {
                    std::cerr << "  FAIL: SpawnWorker: " << e.what()
                              << std::endl;
                    return EXIT_FAILURE;
                }
            ::close(sp[1]); // coordinator keeps only sp[0]
        }

    bool allReported = true;
    for (int i = 0; i < nSpawn; ++i)
        if (!RecvAll(svcs[i], aff[i]) || aff[i].empty())
            allReported = false;
    Check(allReported, "every worker reported its CPU affinity");

    // Workers bound to different nodes must have disjoint CPU sets.
    bool disjoint = true;
    for (int i = 0; i < nSpawn && allReported; ++i)
        for (int j = i + 1; j < nSpawn; ++j)
            {
                std::set<uint32_t> a(aff[i].begin(), aff[i].end());
                for (const uint32_t c : aff[j])
                    if (a.count(c))
                        disjoint = false;
            }
    Check(disjoint, "workers on different nodes have disjoint CPU sets");

    // Reap all children.
    bool allReaped = true;
    for (int i = 0; i < nSpawn; ++i)
        {
            if (svcs[i] >= 0)
                ::close(svcs[i]);
            int status = 0;
            pid_t got = ::waitpid(pids[i], &status, 0);
            if (got != pids[i] || !WIFEXITED(status)
                || WEXITSTATUS(status) != 0)
                allReaped = false;
        }
    Check(allReaped, "all workers exited cleanly");

    if (g_failures == 0)
        {
            std::cout << "lux2numaspawncheck: all checks passed" << std::endl;
            return EXIT_SUCCESS;
        }
    std::cerr << "lux2numaspawncheck: " << g_failures << " failure(s)"
              << std::endl;
    return EXIT_FAILURE;
}
