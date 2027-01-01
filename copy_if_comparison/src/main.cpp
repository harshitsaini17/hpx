//  Copyright (c) 2027 Harshit Saini
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// Correctness tests and benchmark for three data paths of segmented copy_if:
//   mask    PR 9219 (third_party/pr9219), the masks go through the caller
//   relay   segmented_copy_if.hpp, only counts and values go through the caller
//   direct  segmented_copy_if.hpp, the owners send the values to each other
//
// All localities run the same binary, the settings are environment variables:
//   MODE=check  CASES=<vector pairs per type> SEED=<n>
//   MODE=bench  TYPE=int|double|big|string KB=<input size> PERMILLE=<matches>
//               PLACE=same|shifted ROUNDS=<n> SEED=<order of the versions>
//               CHUNK_KB=<chunk size, 128 MiB by default>
//               ONLY=<version>  first call only, for the peak memory
//   BREAK=1     direct drops one element, the tests have to notice it
#include <hpx/hpx_main.hpp>

#include "study.hpp"

extern template void check<int>(
    char const*, std::int64_t, std::mt19937_64&, totals&);
extern template int bench<int>(std::string const&);
extern template void check<double>(
    char const*, std::int64_t, std::mt19937_64&, totals&);
extern template int bench<double>(std::string const&);
extern template void check<big>(
    char const*, std::int64_t, std::mt19937_64&, totals&);
extern template int bench<big>(std::string const&);
extern template void check<text>(
    char const*, std::int64_t, std::mt19937_64&, totals&);
extern template int bench<text>(std::string const&);

// bytes of the network card of this locality, and its peak memory
sample take_sample(bool reset)
{
    sample s;
    std::string line;
    for (std::ifstream f("/proc/self/net/dev"); std::getline(f, line);)
    {
        auto const p = line.find("eth0:");
        if (p == std::string::npos)
            continue;
        std::istringstream in(line.substr(p + 5));
        std::int64_t skip;
        in >> s.received;
        for (int i = 0; i != 7; ++i)
            in >> skip;
        in >> s.sent;
    }
    for (std::ifstream f("/proc/self/status"); std::getline(f, line);)
    {
        if (line.rfind(reset ? "VmRSS:" : "VmHWM:", 0) == 0)
            s.peak_kb = std::atoll(line.c_str() + 6);
    }
    s.calls = predicate_calls.exchange(0);
    s.live = study::live_selections;
    if (reset)
        std::ofstream("/proc/self/clear_refs") << "5";
    return s;
}
HPX_PLAIN_ACTION(take_sample, take_sample_action)

std::vector<sample> sample_all(bool reset)
{
    std::vector<hpx::future<sample>> f;
    for (auto const& l : hpx::find_all_localities())
        f.push_back(hpx::async(take_sample_action{}, l, reset));
    std::vector<sample> r;
    for (auto& s : f)
        r.push_back(s.get());
    return r;
}

int main()
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (env_text("MODE", "check") == "bench")
    {
        std::string const type = env_text("TYPE", "double");
        if (type == "big")
            return bench<big>(type) != 0;
        if (type == "string")
            return bench<text>(type) != 0;
        if (type == "int")
            return bench<int>(type) != 0;
        return bench<double>(type) != 0;
    }

    auto const seed = env("SEED", 1);
    auto const cases = env("CASES", 25);
    std::mt19937_64 gen(static_cast<std::uint64_t>(seed));
    totals t;
    check<int>("int", cases, gen, t);
    check<double>("double", cases, gen, t);
    check<big>("big", cases, gen, t);
    check<text>("string", cases, gen, t);
    std::printf("seed %lld, %zu localities: %lld runs, %lld failed, %lld with "
                "a throwing predicate, %lld matches copied\n",
        (long long) seed, hpx::find_all_localities().size(), (long long) t.runs,
        (long long) t.failed, (long long) t.thrown, (long long) t.matches);
    return t.failed != 0;
}
