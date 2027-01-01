//  Copyright (c) 2027 Harshit Saini
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// Segmented copy_if as count + scan + copy:
//
//  1. count: each chunk runs the predicate once per element on its owner, keeps
//     the mask there, and returns only the number of matches
//  2. scan:  the caller turns the counts into output positions
//  3. copy:  the owner writes to output partitions on its own locality. For
//     other localities it returns the values to the caller, which writes them
//     (route::relay), or it sends them to the owner of the output
//     (route::direct)
//
// The predicate loop, the compaction loop, the chunk size, and the action that
// writes received values are the same as in PR 9219. Only the data path differs.
#pragma once

#include <hpx/config.hpp>
#include <hpx/modules/algorithms.hpp>
#include <hpx/modules/async_colocated.hpp>
#include <hpx/modules/async_distributed.hpp>
#include <hpx/modules/futures.hpp>
#include <hpx/modules/naming_base.hpp>
#include <hpx/modules/runtime_distributed.hpp>
#include <hpx/modules/serialization.hpp>
#include <hpx/parallel/segmented_algorithms/detail/capture_dispatch.hpp>
#include <hpx/parallel/segmented_algorithms/detail/dispatch.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace study {

    namespace pd = hpx::parallel::detail;

    enum class route : std::uint8_t
    {
        relay,
        direct
    };

    struct options
    {
        // elements in a chunk, 0: the same as in PR 9219
        std::ptrdiff_t chunk_size = 0;
        // route::direct: chunks that are copied at the same time, 0: all
        std::size_t window = 0;
        // route::direct: take the chunks from all localities in turn, instead
        // of in the order of the input
        bool spread = false;
    };

    // selections currently kept on this locality; has to be zero afterwards
    inline std::atomic<std::int64_t> live_selections{0};

    template <typename Local>
    auto raw(Local it)
    {
        return hpx::traits::segmented_local_iterator_traits<Local>::local(
            std::move(it));
    }

    // consecutive matches of one chunk that go to one output partition
    template <typename OutLocal>
    struct piece
    {
        std::size_t count = 0;
        std::uint32_t locality = 0;
        hpx::id_type id;
        OutLocal dest;

        template <typename Archive>
        void serialize(Archive& ar, unsigned)
        {
            // clang-format off
            ar & count & locality & id & dest;
            // clang-format on
        }
    };

    template <typename T, typename InLocal>
    struct selection
    {
        InLocal first;
        InLocal last;
        std::vector<unsigned char> flags;

        selection(InLocal f, InLocal l)
          : first(std::move(f))
          , last(std::move(l))
        {
            ++live_selections;
        }
        selection(selection const&) = delete;
        selection& operator=(selection const&) = delete;
        ~selection()
        {
            --live_selections;
        }

        static std::uint64_t store(std::unique_ptr<selection> s)
        {
            std::lock_guard<std::mutex> l(mtx);
            all.emplace(++next, std::move(s));
            return next;
        }
        static std::unique_ptr<selection> take(std::uint64_t token)
        {
            std::lock_guard<std::mutex> l(mtx);
            auto node = all.extract(token);
            return node.empty() ? nullptr : std::move(node.mapped());
        }

        static inline std::mutex mtx;
        static inline std::map<std::uint64_t, std::unique_ptr<selection>> all;
        static inline std::uint64_t next = 0;
    };

    using counted = std::pair<std::size_t, std::uint64_t>;

    template <typename T, typename InLocal, typename Pred>
    counted count_matches(InLocal first, InLocal last, Pred pred)
    {
        auto s = std::make_unique<selection<T, InLocal>>(first, last);
        auto const begin = raw(first);
        auto const end = raw(last);
        s->flags.resize(static_cast<std::size_t>(end - begin));

        // the loop of collect_copy_if::parallel in PR 9219
        hpx::transform(hpx::execution::par, begin, end, s->flags.begin(),
            [pred = std::move(pred)](auto&& value) mutable {
                return bool(HPX_INVOKE(pred, value));
            });
        auto const matches = static_cast<std::size_t>(
            std::count(s->flags.begin(), s->flags.end(), 1));
        return {matches, selection<T, InLocal>::store(std::move(s))};
    }

    // Returns the values that the caller has to write (route::relay).
    template <typename T, typename InLocal, typename OutLocal>
    std::vector<std::vector<T>> deliver(
        std::uint64_t token, std::vector<piece<OutLocal>> pieces, route r)
    {
        auto const s = selection<T, InLocal>::take(token);
        auto it = raw(s->first);
        auto flag = s->flags.cbegin();

        // write the next n matches of this chunk to out
        auto next_matches = [&](std::size_t n, auto out) {
            for (; n != 0; ++it, ++flag)
            {
                if (*flag)
                {
                    *out = *it;
                    ++out;
                    --n;
                }
            }
        };

        std::uint32_t const here = hpx::get_locality_id();
        std::vector<std::vector<T>> returned;
        std::vector<hpx::future<std::size_t>> sent;
        for (auto& p : pieces)
        {
            if (p.locality == here)
            {
                next_matches(p.count, raw(p.dest));
                continue;
            }

            std::vector<T> values;
            values.reserve(p.count);
            next_matches(p.count, std::back_inserter(values));
            if (r == route::relay)
            {
                returned.push_back(std::move(values));
            }
            else
            {
                sent.push_back(pd::dispatch_async(p.id,
                    pd::captured_copy<InLocal, OutLocal>{}, hpx::execution::par,
                    std::true_type{}, std::move(values), p.dest));
            }
        }
        hpx::wait_all_nothrow(sent);
        for (auto& f : sent)
            f.get();
        return returned;
    }

    template <typename T, typename InLocal>
    void drop(std::uint64_t token)
    {
        selection<T, InLocal>::take(token);
    }

    template <typename T, typename InLocal, typename Pred>
    struct count_action
      : hpx::actions::make_action<counted (*)(InLocal, InLocal, Pred),
            &count_matches<T, InLocal, Pred>,
            count_action<T, InLocal, Pred>>::type
    {
    };

    template <typename T, typename InLocal, typename OutLocal>
    struct deliver_action
      : hpx::actions::make_action<std::vector<std::vector<T>> (*)(std::uint64_t,
                                      std::vector<piece<OutLocal>>, route),
            &deliver<T, InLocal, OutLocal>,
            deliver_action<T, InLocal, OutLocal>>::type
    {
    };

    template <typename T, typename InLocal>
    struct drop_action
      : hpx::actions::make_action<void (*)(std::uint64_t), &drop<T, InLocal>,
            drop_action<T, InLocal>>::type
    {
    };

    inline std::uint32_t locality_id(hpx::id_type const& partition)
    {
        return hpx::naming::get_locality_id_from_id(
            pd::get_partition_locality(partition));
    }

    template <typename I, typename O, typename Pred>
    O copy_if(
        route r, I first, I last, O dest, Pred pred, options const& opt = {})
    {
        if (first == last)
            return dest;

        using source = hpx::traits::segmented_iterator_traits<I>;
        using target = hpx::traits::segmented_iterator_traits<O>;
        using in_local = typename source::local_iterator;
        using out_local = typename target::local_iterator;
        using T = typename std::iterator_traits<I>::value_type;

        // by default the same chunks as PR 9219, and always its window for relay
        auto const chunk_size = opt.chunk_size != 0 ?
            opt.chunk_size :
            static_cast<std::ptrdiff_t>(pd::max_capture_batch_elements<T, T>());
        std::size_t const window = r == route::relay ? 8 : opt.window;

        // 1. count
        std::vector<hpx::id_type> owners;
        std::vector<hpx::future<counted>> counting;
        auto segment = source::segment(first);
        auto const final_segment = source::segment(last);
        auto input = source::local(first);
        for (;;)
        {
            auto const end = segment == final_segment ? source::local(last) :
                                                        source::end(segment);
            while (input != end)
            {
                auto next = input +
                    (std::min) (chunk_size,
                        static_cast<std::ptrdiff_t>(end - input));
                owners.push_back(source::get_id(segment));
                counting.push_back(hpx::async(count_action<T, in_local, Pred>{},
                    hpx::colocated(owners.back()), input, next, pred));
                input = next;
            }
            if (segment == final_segment)
                break;
            input = source::begin(++segment);
        }

        hpx::wait_all_nothrow(counting);
        std::vector<counted> counts(counting.size());
        std::exception_ptr error;
        for (std::size_t i = 0; i != counting.size(); ++i)
        {
            if (counting[i].has_exception())
                error = counting[i].get_exception_ptr();
            else
                counts[i] = counting[i].get();
        }

        // nothing was written yet: drop what the other chunks have kept
        auto release = [&](std::size_t i) {
            return hpx::async(drop_action<T, in_local>{},
                hpx::colocated(owners[i]), counts[i].second);
        };
        if (error)
        {
            std::vector<hpx::future<void>> dropped;
            for (std::size_t i = 0; i != counts.size(); ++i)
            {
                if (counts[i].second != 0)
                    dropped.push_back(release(i));
            }
            hpx::wait_all_nothrow(dropped);
            std::rethrow_exception(error);
        }

        // 2. scan: assign the matches to the output partitions
        std::vector<std::vector<piece<out_local>>> pieces(counts.size());
        std::size_t total = 0;
        for (auto const& c : counts)
            total += c.first;
        O const result = dest + static_cast<std::ptrdiff_t>(total);
        if (total != 0)
        {
            auto out_segment = target::segment(dest);
            auto output = target::local(dest);
            auto output_end = target::end(out_segment);
            hpx::id_type id = target::get_id(out_segment);
            std::uint32_t locality = locality_id(id);
            for (std::size_t i = 0; i != counts.size(); ++i)
            {
                std::size_t remaining = counts[i].first;
                while (remaining != 0)
                {
                    while (output == output_end)
                    {
                        ++out_segment;
                        output = target::begin(out_segment);
                        output_end = target::end(out_segment);
                        id = target::get_id(out_segment);
                        locality = locality_id(id);
                    }
                    std::size_t const n = (std::min) (remaining,
                        static_cast<std::size_t>(output_end - output));
                    pieces[i].push_back({n, locality, id, output});
                    output += static_cast<std::ptrdiff_t>(n);
                    remaining -= n;
                }
            }
        }

        // All positions are known, so the chunks can be copied in any order.
        std::vector<std::size_t> order;
        if (r == route::direct && opt.spread)
        {
            std::map<std::uint32_t, std::vector<std::size_t>> by_owner;
            for (std::size_t i = 0; i != owners.size(); ++i)
                by_owner[locality_id(owners[i])].push_back(i);
            for (std::size_t k = 0; order.size() != owners.size(); ++k)
            {
                for (auto const& chunks : by_owner)
                {
                    if (k < chunks.second.size())
                        order.push_back(chunks.second[k]);
                }
            }
        }
        else
        {
            for (std::size_t i = 0; i != owners.size(); ++i)
                order.push_back(i);
        }

        // 3. copy
        std::vector<hpx::future<void>> work;
        auto finish = [&] {
            hpx::wait_all_nothrow(work);
            for (auto& f : work)
                f.get();
            work.clear();
        };
        for (std::size_t const i : order)
        {
            if (window != 0 && work.size() >= window)
                finish();

            if (pieces[i].empty())
            {
                work.push_back(release(i));
                continue;
            }

            auto delivered =
                hpx::async(deliver_action<T, in_local, out_local>{},
                    hpx::colocated(owners[i]), counts[i].second, pieces[i], r);
            if (r == route::direct)
            {
                work.push_back(hpx::future<void>(std::move(delivered)));
                continue;
            }

            work.push_back(delivered.then(
                [mine = std::move(pieces[i]), owner = locality_id(owners[i])](
                    auto f) mutable {
                    auto values = f.get();
                    std::vector<hpx::future<std::size_t>> writes;
                    std::size_t next = 0;
                    for (auto& p : mine)
                    {
                        if (p.locality == owner)
                            continue;
                        writes.push_back(pd::dispatch_async(p.id,
                            pd::captured_copy<in_local, out_local>{},
                            hpx::execution::par, std::true_type{},
                            std::move(values[next++]), p.dest));
                    }
                    hpx::wait_all_nothrow(writes);
                    for (auto& w : writes)
                        w.get();
                }));
        }
        finish();
        return result;
    }
}    // namespace study
