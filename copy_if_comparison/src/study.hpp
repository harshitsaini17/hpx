//  Copyright (c) 2027 Harshit Saini
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The tests and the benchmark for one element type, see main.cpp.
#pragma once

#include <hpx/include/partitioned_vector.hpp>
#include <hpx/include/partitioned_vector_predef.hpp>
#include <hpx/include/runtime.hpp>

#include <hpx/parallel/segmented_algorithms/copy_if.hpp>    // PR 9219
#include "segmented_copy_if.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

struct big
{
    std::int64_t key = -1;
    std::array<double, 7> payload{};

    template <typename Archive>
    void serialize(Archive& ar, unsigned)
    {
        ar & key & payload;
    }
};
HPX_IS_BITWISE_SERIALIZABLE(big)
using text = std::string;

// every element is made from a key, so results can be checked by key
template <typename T>
T make(std::int64_t key)
{
    if constexpr (std::is_same_v<T, big>)
    {
        big b;
        b.key = key;
        b.payload.fill(static_cast<double>(key));
        return b;
    }
    else if constexpr (std::is_same_v<T, text>)
    {
        // lengths differ, some are too long for the small string buffer
        return std::to_string(key) + ":" +
            std::string(static_cast<std::size_t>(key < 0 ? 0 : key % 40), 'x');
    }
    else
        return static_cast<T>(key);
}

template <typename T>
std::int64_t key_of(T const& v)
{
    if constexpr (std::is_same_v<T, big>)
        return v.payload[6] == static_cast<double>(v.key) || v.key == -1 ?
            v.key :
            -2;
    else if constexpr (std::is_same_v<T, text>)
    {
        auto const k = std::stoll(v);
        return v == make<text>(k) ? k : -2;
    }
    else
        return static_cast<std::int64_t>(v);
}

inline std::uint64_t mix(std::uint64_t x)
{
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

enum class pattern : int
{
    random,
    clustered,
    front
};

inline std::atomic<std::int64_t> predicate_calls{0};

struct selects
{
    int permille = 0;
    pattern shape = pattern::random;
    std::int64_t size = 1;
    std::uint64_t seed = 0;
    std::int64_t throw_at = -1;
    bool counted = false;

    bool match(std::int64_t k) const
    {
        if (shape == pattern::front)
            return k * 1000 < size * permille;
        auto const x =
            static_cast<std::uint64_t>(shape == pattern::clustered ? k / 8 : k);
        return static_cast<int>(mix(x + 1 + seed) % 1000) < permille;
    }

    template <typename T>
    bool operator()(T const& v) const
    {
        std::int64_t k;
        if constexpr (std::is_same_v<T, big>)
            k = v.key;
        else if constexpr (std::is_same_v<T, text>)
            k = std::atoll(v.c_str());
        else
            k = static_cast<std::int64_t>(v);
        if (counted)
        {
            ++predicate_calls;
            if (k == throw_at)
                throw std::runtime_error("predicate");
        }
        return match(k);
    }

    template <typename Archive>
    void serialize(Archive& ar, unsigned)
    {
        ar & permille & shape & size & seed & throw_at & counted;
    }
};

///////////////////////////////////////////////////////////////////////////////
struct sample
{
    std::int64_t received = 0, sent = 0, peak_kb = 0, calls = 0, live = 0;

    template <typename Archive>
    void serialize(Archive& ar, unsigned)
    {
        ar & received & sent & peak_kb & calls & live;
    }
};

std::vector<sample> sample_all(bool reset);

// access to whole partitions, on their owners
template <typename T, typename Local>
struct bulk
{
    static void fill(Local first, Local last, std::int64_t key, int step)
    {
        auto it = study::raw(first);
        for (auto const end = study::raw(last); it != end; ++it, key += step)
            *it = make<T>(key);
    }
    static std::vector<std::int64_t> keys(Local first, Local last)
    {
        std::vector<std::int64_t> r;
        auto it = study::raw(first);
        for (auto const end = study::raw(last); it != end; ++it)
            r.push_back(key_of(*it));
        return r;
    }
    // {number of written elements, first key, last key, 1 if all are sorted
    // matches}
    static std::array<std::int64_t, 4> verify(
        Local first, Local last, selects pred)
    {
        std::array<std::int64_t, 4> r{{0, -1, -1, 1}};
        auto it = study::raw(first);
        for (auto const end = study::raw(last); it != end; ++it)
        {
            auto const k = key_of(*it);
            if (k == -1)
                continue;
            if (r[0]++ == 0)
                r[1] = k;
            if (k <= r[2] || !pred.match(k))
                r[3] = 0;
            r[2] = k;
        }
        return r;
    }

    struct fill_action
      : hpx::actions::make_action<void (*)(Local, Local, std::int64_t, int),
            &bulk::fill, fill_action>::type
    {
    };
    struct keys_action
      : hpx::actions::make_action<std::vector<std::int64_t> (*)(Local, Local),
            &bulk::keys, keys_action>::type
    {
    };
    struct verify_action
      : hpx::actions::make_action<std::array<std::int64_t, 4> (*)(
                                      Local, Local, selects),
            &bulk::verify, verify_action>::type
    {
    };
};

template <typename T>
using vec = hpx::partitioned_vector<T>;
template <typename T>
using traits =
    hpx::traits::segmented_iterator_traits<typename vec<T>::iterator>;
template <typename T>
using ops = bulk<T, typename traits<T>::local_iterator>;

template <typename T, typename F>
void each_segment(vec<T>& v, F f)
{
    auto s = traits<T>::segment(v.begin());
    std::int64_t seen = 0;
    auto const n = static_cast<std::int64_t>(v.size());
    while (seen < n)
    {
        auto b = traits<T>::begin(s);
        auto e = traits<T>::end(s);
        if (b != e)
            f(hpx::colocated(traits<T>::get_id(s)), b, e, seen);
        seen += e - b;
        ++s;
    }
}

// step 1: keys 0, 1, 2, ...; step 0: all -1
template <typename T>
void set(vec<T>& v, int step)
{
    std::vector<hpx::future<void>> f;
    each_segment<T>(v, [&](auto where, auto b, auto e, std::int64_t pos) {
        f.push_back(hpx::async(typename ops<T>::fill_action{}, where, b, e,
            step ? pos : -1, step));
    });
    hpx::wait_all(f);
}

template <typename T>
std::vector<std::int64_t> get(vec<T>& v)
{
    std::vector<hpx::future<std::vector<std::int64_t>>> f;
    each_segment<T>(v, [&](auto where, auto b, auto e, std::int64_t) {
        f.push_back(hpx::async(typename ops<T>::keys_action{}, where, b, e));
    });
    std::vector<std::int64_t> r;
    for (auto& p : f)
    {
        auto k = p.get();
        r.insert(r.end(), k.begin(), k.end());
    }
    return r;
}

///////////////////////////////////////////////////////////////////////////////
enum class version : int
{
    mask,
    relay,
    direct,
    limited,    // direct with at most eight chunks at the same time
    spread      // the same, with chunks from all localities in turn
};
constexpr version versions[] = {version::mask, version::relay, version::direct,
    version::limited, version::spread};

constexpr char const* name_of(version v)
{
    return v == version::mask ? "mask" :
        v == version::relay   ? "relay" :
        v == version::direct  ? "direct" :
        v == version::limited ? "limited" :
                                "spread";
}

template <typename It>
It run(version v, It first, It last, It dest, selects const& pred,
    std::int64_t chunk_size = 0)
{
    if (v == version::mask)
    {
        if (chunk_size != 0)
            return hpx::parallel::detail::run_copy_if(
                hpx::execution::par, first, last, dest, pred, chunk_size);
        return hpx::parallel::detail::run_copy_if(
            hpx::execution::par, first, last, dest, pred);
    }

    static bool const broken = std::getenv("BREAK") != nullptr;
    if (broken && v == version::direct && last != first)
        --last;
    study::options opt;
    opt.chunk_size = chunk_size;
    opt.window = v == version::limited || v == version::spread ? 8 : 0;
    opt.spread = v == version::spread;
    return study::copy_if(
        v == version::relay ? study::route::relay : study::route::direct, first,
        last, dest, pred, opt);
}

inline std::int64_t env(char const* name, std::int64_t def)
{
    char const* e = std::getenv(name);
    return e ? std::atoll(e) : def;
}
inline std::string env_text(char const* name, char const* def)
{
    char const* e = std::getenv(name);
    return e ? e : def;
}

///////////////////////////////////////////////////////////////////////////////
struct totals
{
    std::int64_t runs = 0, failed = 0, thrown = 0, matches = 0;
};

template <typename T>
void check(
    char const* type, std::int64_t cases, std::mt19937_64& gen, totals& t)
{
    auto const localities = hpx::find_all_localities();
    auto pick = [&](std::int64_t lo, std::int64_t hi) {
        return std::uniform_int_distribution<std::int64_t>(lo, hi)(gen);
    };
    auto layout = [&](std::int64_t size) {
        // uneven partitions on random localities
        auto const parts = static_cast<std::size_t>(
            pick(1, (std::min) (size, std::int64_t(9))));
        std::vector<std::size_t> sizes(parts, 1);
        for (std::int64_t i = size - static_cast<std::int64_t>(parts); i > 0;)
        {
            auto const n = pick(1, i);
            sizes[static_cast<std::size_t>(pick(0, std::int64_t(parts) - 1))] +=
                static_cast<std::size_t>(n);
            i -= n;
        }
        std::vector<hpx::id_type> where;
        for (std::size_t i = 0; i != parts; ++i)
            where.push_back(localities[static_cast<std::size_t>(
                pick(0, std::int64_t(localities.size()) - 1))]);
        return hpx::explicit_container_layout(sizes, where);
    };

    for (std::int64_t c = 0; c != cases; ++c)
    {
        std::int64_t const limits[] = {4, 30, 300, 3000};
        std::int64_t const n = pick(1, limits[pick(0, 3)]);
        std::int64_t const extra = pick(0, 1) ? 0 : pick(1, 20);
        std::int64_t const offset = pick(0, 1) ? 0 : pick(1, 20);
        vec<T> in(static_cast<std::size_t>(n), layout(n));
        std::int64_t const m = n + extra + offset;
        vec<T> out(static_cast<std::size_t>(m), layout(m));
        set(in, 1);

        for (int sub = 0; sub != 3; ++sub)
        {
            std::int64_t first = 0, last = n;
            if (sub != 0)
            {
                first = pick(0, n);
                last = pick(first, n);    // may be empty
            }
            int const rates[] = {
                0, 1000, 500, 10, 900, static_cast<int>(pick(0, 1000))};
            selects pred{
                rates[pick(0, 5)], pattern(pick(0, 2)), n, gen(), -1, true};
            bool const fails = last != first && pick(0, 9) == 0;
            if (fails)
                pred.throw_at = pick(first, last - 1);

            std::vector<std::int64_t> expected(static_cast<std::size_t>(m), -1);
            auto e = expected.begin() + offset;
            for (std::int64_t k = first; k != last; ++k)
                if (pred.match(k))
                    *e++ = k;

            // small chunks, so that there are more than fit into the window
            std::int64_t const chunks[] = {0, 1, 7, 50};
            std::int64_t const chunk_size = n > 300 ? 0 : chunks[c % 4];
            for (auto const& v : versions)
            {
                set(out, 0);
                sample_all(true);
                std::string why;
                bool caught = false;
                try
                {
                    auto const r = run(v, in.begin() + first, in.begin() + last,
                        out.begin() + offset, pred, chunk_size);
                    if (r - out.begin() != e - expected.begin())
                        why = "returned position";
                }
                catch (std::exception const&)
                {
                    caught = true;
                }
                std::int64_t calls = 0, live = 0;
                for (auto const& s : sample_all(true))
                {
                    calls += s.calls;
                    live += s.live;
                }
                auto const got = get(out);
                if (caught != fails)
                    why = "exception";
                else if (!fails && got != expected)
                    why = "values";
                else if (!fails && calls != last - first)
                    why = "number of predicate calls";
                else if (fails && v != version::mask &&
                    got != std::vector<std::int64_t>(got.size(), -1))
                    why = "output changed although the predicate threw";
                if (live != 0)
                    why = "selection not released";

                ++t.runs;
                t.thrown += caught;
                t.matches += fails ? 0 : e - (expected.begin() + offset);
                if (!why.empty() && ++t.failed <= 10)
                    std::printf("FAILED %s %s case %d.%d n=%d [%d,%d): %s\n",
                        name_of(v), type, int(c), sub, int(n), int(first),
                        int(last), why.c_str());
            }
        }
    }
}

///////////////////////////////////////////////////////////////////////////////
template <typename T>
int bench(std::string const& type)
{
    auto const localities = hpx::find_all_localities();
    std::size_t const p = localities.size();
    std::size_t const element =
        std::is_same_v<T, text> ? sizeof(T) + 28 : sizeof(T);
    std::int64_t const n = env("KB", 64000) * 1000 / std::int64_t(element);
    std::string const place = env_text("PLACE", "same");
    selects const pred{
        static_cast<int>(env("PERMILLE", 500)), pattern::random, n, 1};
    std::int64_t rounds = env("ROUNDS", 5);

    auto other = localities;
    if (place == "shifted")
        std::rotate(other.begin(), other.begin() + 1, other.end());
    std::size_t const parts = p * std::size_t(env("PARTS", 1));
    vec<T> in(std::size_t(n), hpx::container_layout(parts, localities));
    vec<T> out(std::size_t(n), hpx::container_layout(parts, other));
    set(in, 1);

    std::int64_t expected = 0;
    for (std::int64_t k = 0; k != n; ++k)
        expected += pred.match(k);

    int failed = 0;
    // the variants of direct with a limit only run if there is a chunk size
    std::int64_t const chunk_size =
        env("CHUNK_KB", 0) * 1000 / std::int64_t(element);
    std::vector<version> order(std::begin(versions),
        chunk_size != 0 ? std::end(versions) : std::begin(versions) + 3);
    std::mt19937_64 gen(static_cast<std::uint64_t>(env("SEED", 1)));
    std::string const only = env_text("ONLY", "");
    if (!only.empty())
        rounds = 0;
    for (std::int64_t round = -1; round != rounds; ++round)
    {
        // another order in each round; round -1 warms up
        std::shuffle(order.begin(), order.end(), gen);
        for (auto const v : order)
        {
            if (!only.empty() && only != name_of(v))
                continue;
            set(out, 0);
            auto const before = sample_all(true);
            auto const t0 = std::chrono::steady_clock::now();
            auto const end =
                run(v, in.begin(), in.end(), out.begin(), pred, chunk_size);
            double const ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0)
                                  .count();
            auto const after = sample_all(false);

            // written keys are increasing matches, and all of them
            std::vector<hpx::future<std::array<std::int64_t, 4>>> f;
            each_segment<T>(out, [&](auto where, auto b, auto e, std::int64_t) {
                f.push_back(hpx::async(
                    typename ops<T>::verify_action{}, where, b, e, pred));
            });
            std::int64_t written = 0, previous = -1;
            bool ok = true;
            for (auto& s : f)
            {
                auto const r = s.get();
                ok = ok && r[3] && (r[0] == 0 || r[1] > previous);
                previous = r[0] ? r[2] : previous;
                written += r[0];
            }
            ok = ok && written == end - out.begin();
            ok = ok && written == expected;
            failed += !ok;
            if (round == -1 && only.empty())
                continue;

            std::int64_t busiest = 0, all = 0, peak = 0;
            for (std::size_t l = 0; l != p; ++l)
            {
                auto const rx = after[l].received - before[l].received;
                auto const tx = after[l].sent - before[l].sent;
                busiest = (std::max) ({busiest, rx, tx});
                all += tx;
                if (l != 0)
                    peak =
                        (std::max) (peak, after[l].peak_kb - before[l].peak_kb);
            }
            // version, localities, type, KB, permille, place, seed, round,
            // ms, caller received, caller sent, busiest link, all sent,
            // caller extra peak kB, others extra peak kB, ok
            std::printf(
                "CSV,%s,%zu,%s,%lld,%d,%s,%lld,%lld,%.3f,%lld,%lld,%lld,"
                "%lld,%lld,%lld,%d\n",
                name_of(v), p, type.c_str(), (long long) env("KB", 64000),
                pred.permille, place.c_str(), (long long) env("SEED", 1),
                (long long) round, ms,
                (long long) (after[0].received - before[0].received),
                (long long) (after[0].sent - before[0].sent),
                (long long) busiest, (long long) all,
                (long long) (after[0].peak_kb - before[0].peak_kb),
                (long long) peak, int(ok));
        }
    }
    return failed;
}

#define STUDY_INSTANTIATE(type)                                                \
    template void check<type>(                                                 \
        char const*, std::int64_t, std::mt19937_64&, totals&);                 \
    template int bench<type>(std::string const&);
