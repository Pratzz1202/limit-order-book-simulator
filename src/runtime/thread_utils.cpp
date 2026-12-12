#include "runtime/thread_utils.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <thread>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

#if defined(__APPLE__) && defined(__clang__) && !defined(__arm64__)
#include <mach/mach.h>
#include <mach/thread_policy.h>
#endif

#if defined(HAVE_NUMA)
#include <numa.h>
#endif

bool pinThreadToCpu(int cpu, std::string* err) {
#if defined(__linux__)
    if (cpu < 0 || cpu >= CPU_SETSIZE) {
        if (err) *err = "CPU id outside affinity mask";
        return false;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    int rc = pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    if (rc != 0) {
        if (err) *err = "pthread_setaffinity_np failed";
        return false;
    }
    return true;
#elif defined(__APPLE__) && defined(__clang__) && !defined(__arm64__)
    // macOS affinity is a hint (affinity tag), not a strict CPU pin.
    thread_affinity_policy_data_t policy = {cpu + 1};
    thread_port_t thread = mach_thread_self();
    kern_return_t kr = thread_policy_set(thread, THREAD_AFFINITY_POLICY, (thread_policy_t)&policy,
                                         THREAD_AFFINITY_POLICY_COUNT);
    mach_port_deallocate(mach_task_self(), thread);
    if (kr != KERN_SUCCESS) {
        if (err) *err = "thread_policy_set failed";
        return false;
    }
    return true;
#else
    if (err) *err = "CPU affinity not supported on this platform";
    (void)cpu;
    return false;
#endif
}

bool setNumaNode(int node, std::string* err) {
#if defined(HAVE_NUMA)
    if (numa_available() < 0) {
        if (err) *err = "NUMA not available";
        return false;
    }
    if (numa_run_on_node(node) != 0) {
        if (err) *err = "numa_run_on_node failed";
        return false;
    }
    numa_set_preferred(node);
    numa_set_localalloc();
    return true;
#else
    if (err) *err = "NUMA not supported (libnuma not found)";
    (void)node;
    return false;
#endif
}

static bool parseInt(const std::string& s, int& out) {
    if (s.empty()) return false;
    size_t i = 0;
    if (s[0] == '+') i = 1;
    if (i >= s.size()) return false;
    int v = 0;
    for (; i < s.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
        const int digit = s[i] - '0';
        if (v > (std::numeric_limits<int>::max() - 1 - digit) / 10) return false;
        v = v * 10 + digit;
    }
    out = v;
    return true;
}

std::vector<int> parseCpuList(const std::string& s, std::string* err) {
    std::vector<int> out;
    std::string cur;
    for (size_t i = 0; i <= s.size(); ++i) {
        char c = (i < s.size()) ? s[i] : ',';
        if (c == ',') {
            if (cur.empty()) {
                cur.clear();
                continue;
            }
            auto dash = cur.find('-');
            if (dash == std::string::npos) {
                int v = 0;
                if (!parseInt(cur, v) || v < 0) {
                    if (err) *err = "Invalid cpu id: " + cur;
                    return {};
                }
                out.push_back(v);
            } else {
                std::string a = cur.substr(0, dash);
                std::string b = cur.substr(dash + 1);
                int va = 0, vb = 0;
                if (!parseInt(a, va) || !parseInt(b, vb) || va < 0 || vb < 0 || vb < va ||
                    vb - va > 65535) {
                    if (err) *err = "Invalid cpu range: " + cur;
                    return {};
                }
                for (int v = va; v <= vb; ++v)
                    out.push_back(v);
            }
            cur.clear();
        } else if (!std::isspace(static_cast<unsigned char>(c))) {
            cur.push_back(c);
        }
    }
    // Deduplicate while preserving order
    std::vector<int> unique;
    for (int v : out) {
        if (std::find(unique.begin(), unique.end(), v) == unique.end()) unique.push_back(v);
    }
    return unique;
}

std::vector<int> defaultCpuList(size_t threads, bool spread) {
    std::vector<int> out;
    unsigned hw = std::thread::hardware_concurrency();
    if (hw == 0) hw = static_cast<unsigned>(threads);
    if (hw == 0) return out;
    if (!spread) {
        for (size_t i = 0; i < threads; ++i)
            out.push_back(static_cast<int>(i % hw));
        return out;
    }
    // Spread across available CPUs
    for (size_t i = 0; i < threads; ++i) {
        int cpu = static_cast<int>((i * hw) / std::max<size_t>(1, threads));
        if (cpu >= static_cast<int>(hw)) cpu = static_cast<int>(hw - 1);
        // ensure unique when possible
        while (std::find(out.begin(), out.end(), cpu) != out.end() && cpu + 1 < static_cast<int>(hw)) {
            ++cpu;
        }
        out.push_back(cpu);
    }
    return out;
}
