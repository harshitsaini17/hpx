# Three data paths for a segmented `copy_if`

Measurements for [#1338][1338] and [#9219][9219]. The output positions of `copy_if` are
known only after the matches are counted, so the question is what goes through the calling
locality:

| | goes through the caller |
| :--- | :--- |
| `mask`: #9219 at `f5ebe5c4a1`, unchanged | masks (both ways) and values for other localities |
| `relay`: the mask stays on its owner, as suggested in the [review][review] | counts and values for other localities |
| `direct`: like `relay`, but the owners send the values to the owner of the output | counts only |

`relay` and `direct` are prototypes in [src/segmented_copy_if.hpp](src/segmented_copy_if.hpp).

## The three versions

Every locality owns a part of the input and a part of the output. The *caller* is the
locality that calls `copy_if`. A *mask* has one byte for each element: does it match or not.
In all versions the owners run the predicate, and matches whose output is on the same
locality are copied there directly. The diagrams show one owner of input whose matches
belong to another locality.

### `mask`

```mermaid
sequenceDiagram
    participant I as input owner
    participant C as caller
    participant O as output owner
    I->>I: run the predicate
    I->>C: mask, 1 byte for each element
    C->>C: count, compute the positions
    C->>I: mask and position
    I->>C: matching values
    C->>O: matching values
```

The caller needs only the number of matches, but gets the whole mask and sends it back.

### `relay`

```mermaid
sequenceDiagram
    participant I as input owner
    participant C as caller
    participant O as output owner
    I->>I: run the predicate, keep the mask
    I->>C: number of matches
    C->>C: compute the positions
    C->>I: position
    I->>C: matching values
    C->>O: matching values
```

The masks no longer travel. The values still take the way through the caller.

### `direct`

```mermaid
sequenceDiagram
    participant I as input owner
    participant C as caller
    participant O as output owner
    I->>I: run the predicate, keep the mask
    I->>C: number of matches
    C->>C: compute the positions
    C->>I: position
    I->>O: matching values
```

Each value travels at most once, and the caller only handles counts and positions.

## Results

- **Few matches:** keeping the mask on the owner gives almost the whole gain. 64 MB, 1%
  matches, 1 Gbit/s: 118 ms with `mask`, 16 ms with `relay`, 17 ms with `direct`.
- **Many values for other localities:** sending them directly matters. 64 MB, all match,
  output shifted by one locality: 781, 679, and 195 ms.
- **Traffic of the caller** grows with the whole input for `mask` and `relay`. For `direct`
  it is limited by the caller's own part of the input and output.
- **Small inputs:** for 10 kB `mask` is up to 0.4 ms faster than `direct`, which needs one
  more round trip if the output is on the caller.
- **Two localities:** `relay` and `direct` are equally fast.

Traffic in and out of the caller, 8 MB of `double` on each locality:

<!-- begin traffic -->
| output | matches | localities | mask, MB | relay, MB | direct, MB |
| :--- | ---: | ---: | ---: | ---: | ---: |
| same | 1% | 2 | 2.1 | 0.08 | 0.08 |
| same | 1% | 4 | 6.3 | 0.25 | 0.25 |
| same | 1% | 6 | 10.4 | 0.42 | 0.42 |
| same | 1% | 8 | 14.6 | 0.59 | 0.59 |
| same | 1% | 12 | 23.0 | 0.92 | 0.93 |
| same | 50% | 2 | 6.0 | 4.0 | 4.0 |
| same | 50% | 4 | 26.1 | 20.0 | 4.0 |
| same | 50% | 6 | 46.1 | 36.1 | 4.0 |
| same | 50% | 8 | 66.2 | 52.2 | 4.0 |
| same | 50% | 12 | 106.3 | 84.2 | 4.0 |
| shifted | 1% | 2 | 2.1 | 0.08 | 0.09 |
| shifted | 1% | 4 | 6.4 | 0.41 | 0.09 |
| shifted | 1% | 6 | 10.8 | 0.74 | 0.10 |
| shifted | 1% | 8 | 15.1 | 1.1 | 0.11 |
| shifted | 1% | 12 | 23.8 | 1.7 | 0.11 |
| shifted | 50% | 2 | 6.0 | 4.0 | 4.0 |
| shifted | 50% | 4 | 18.1 | 12.1 | 4.0 |
| shifted | 50% | 6 | 38.1 | 28.1 | 4.0 |
| shifted | 50% | 8 | 58.2 | 44.2 | 4.0 |
| shifted | 50% | 12 | 98.3 | 76.2 | 4.1 |
<!-- end traffic -->

How to read it:
- **1% matches:** nearly all traffic of `mask` is masks, so `relay` already removes it.
- **50% matches, same localities:** the matches fill only the first half of the output, so
  most localities have to send their values elsewhere. `mask` and `relay` send them through
  the caller, and each added locality adds to its traffic.
- **`direct` stays at 4 MB for 50%:** that is the caller's own share of the values.

Growth of the peak memory of a process during a call. 256 MB of `double` on 4 localities, 50%
matches, no network limit:

<!-- begin memory -->
| output | version | caller, MB | other localities (largest), MB |
| :--- | :--- | ---: | ---: |
| same | mask | 144 | 75 |
| same | relay | 104 | 72 |
| same | direct | 40 | 105 |
| shifted | mask | 123 | 75 |
| shifted | relay | 72 | 41 |
| shifted | direct | 40 | 41 |
<!-- end memory -->

With `mask` and `relay` the values are stored on the caller on their way. `direct` needs less
memory there, but can need more on the localities that receive the values.

Time of a call, 4 localities, 1 Gbit/s, output on the same localities as the input. Medians,
and ratios with 95% intervals:

<!-- begin main-1g-same -->
| input | matches | mask, ms | relay, ms | direct, ms | mask / direct | relay / direct |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 10 kB | 1% | 0.77 | 0.80 | 1.08 | 0.72 [0.68, 0.75] | 0.73 [0.67, 0.79] |
| 10 kB | 10% | 0.80 | 0.83 | 1.16 | 0.68 [0.65, 0.72] | 0.72 [0.67, 0.76] |
| 10 kB | 50% | 1.30 | 1.18 | 1.16 | 1.13 [0.97, 1.26] | 1.02 [0.90, 1.11] |
| 10 kB | 100% | 0.78 | 0.73 | 0.73 | 1.05 [1.03, 1.10] | 1.01 [0.96, 1.03] |
| 1 MB | 1% | 2.87 | 0.99 | 1.28 | 2.23 [2.15, 2.29] | 0.76 [0.73, 0.79] |
| 1 MB | 10% | 3.36 | 1.72 | 2.02 | 1.67 [1.63, 1.68] | 0.85 [0.85, 0.86] |
| 1 MB | 50% | 8.93 | 7.19 | 3.93 | 2.25 [2.17, 2.29] | 1.80 [1.73, 1.87] |
| 1 MB | 100% | 3.17 | 0.85 | 0.85 | 3.71 [3.56, 3.81] | 1.00 [0.97, 1.05] |
| 64 MB | 1% | 118 | 16.2 | 16.5 | 7.17 [6.88, 7.27] | 0.98 [0.97, 1.00] |
| 64 MB | 10% | 152 | 57.0 | 57.3 | 2.68 [2.59, 2.72] | 0.99 [0.99, 0.99] |
| 64 MB | 50% | 422 | 326 | 183 | 2.31 [2.11, 2.54] | 1.74 [1.65, 1.97] |
| 64 MB | 100% | 134 | 24.7 | 24.8 | 5.44 [5.38, 5.50] | 1.01 [0.99, 1.02] |
<!-- end main-1g-same -->

With 100% matches every value stays on its locality. `relay` and `direct` then send almost
nothing, and the 134 ms of `mask` come mostly from sending the masks. With 50% many values
move, and `direct` is also faster than `relay`.

Output shifted by one locality:

<!-- begin main-1g-shifted -->
| input | matches | mask, ms | relay, ms | direct, ms | mask / direct | relay / direct |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 10 kB | 1% | 1.15 | 1.13 | 1.10 | 1.05 [0.98, 1.08] | 1.03 [0.90, 1.23] |
| 10 kB | 10% | 1.14 | 1.10 | 1.15 | 0.99 [0.82, 1.07] | 1.00 [0.75, 1.06] |
| 10 kB | 50% | 1.25 | 1.16 | 1.11 | 1.14 [1.07, 1.19] | 1.03 [0.99, 1.14] |
| 10 kB | 100% | 1.16 | 1.13 | 1.11 | 1.04 [0.99, 1.08] | 1.00 [0.98, 1.04] |
| 1 MB | 1% | 3.24 | 1.36 | 1.25 | 2.53 [2.37, 2.66] | 1.08 [1.03, 1.26] |
| 1 MB | 10% | 4.09 | 2.27 | 1.94 | 2.08 [1.94, 2.15] | 1.17 [1.14, 1.19] |
| 1 MB | 50% | 6.55 | 4.68 | 2.85 | 2.25 [2.15, 2.34] | 1.56 [1.53, 1.68] |
| 1 MB | 100% | 14.0 | 12.1 | 5.10 | 2.70 [2.57, 2.89] | 2.35 [2.25, 2.51] |
| 64 MB | 1% | 122 | 19.0 | 16.7 | 7.29 [7.01, 7.41] | 1.12 [1.08, 1.14] |
| 64 MB | 10% | 183 | 71.1 | 57.2 | 3.24 [3.07, 3.31] | 1.24 [1.22, 1.29] |
| 64 MB | 50% | 320 | 157 | 83.7 | 3.54 [3.47, 3.60] | 1.80 [1.77, 1.91] |
| 64 MB | 100% | 781 | 679 | 195 | 3.95 [3.74, 4.52] | 3.49 [3.30, 3.81] |
<!-- end main-1g-shifted -->

Here the values move even if all elements match. `mask` and `relay` send them through the
one link of the caller, `direct` uses the links of all localities at the same time.

All networks. "Faster" means that the whole interval is on one side of 1:

<!-- begin summary -->
| network | input | direct faster | no difference | mask faster | lowest mask / direct | highest mask / direct |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| unlimited | 10 kB | 5 | 1 | 2 | 0.66 (1%, same) | 1.41 (50%, shifted) |
| unlimited | 1 MB | 6 | 2 | 0 | 1.03 (1%, same) | 2.19 (100%, same) |
| unlimited | 64 MB | 8 | 0 | 0 | 1.53 (10%, same) | 2.06 (100%, shifted) |
| 10 Gbit/s | 10 kB | 2 | 4 | 2 | 0.69 (10%, same) | 1.19 (50%, shifted) |
| 10 Gbit/s | 1 MB | 6 | 2 | 0 | 1.02 (10%, same) | 1.95 (100%, same) |
| 10 Gbit/s | 64 MB | 8 | 0 | 0 | 1.62 (10%, same) | 2.54 (100%, shifted) |
| 1 Gbit/s | 10 kB | 2 | 4 | 2 | 0.68 (10%, same) | 1.14 (50%, shifted) |
| 1 Gbit/s | 1 MB | 8 | 0 | 0 | 1.67 (10%, same) | 3.71 (100%, same) |
| 1 Gbit/s | 64 MB | 8 | 0 | 0 | 2.31 (50%, same) | 7.29 (1%, shifted) |
<!-- end summary -->

`direct` is faster than `mask` for 64 MB in all 24 settings. The slower the network, the
larger the difference. For 10 kB there is often no clear winner.

### Several chunks in a partition

#9219 works on at most eight chunks at the same time, in the order of the input. Here each
partition has 16 chunks, so that these eight are often all on one locality. `direct` has the
same limit in two variants: in input order, and with chunks from all localities in turn. The
second is possible because all positions are known before the first copy. 128 MB of `double`
in chunks of 2 MB, 4 localities, 1 Gbit/s:

<!-- begin chunks -->
| ms | 1%, same | 50%, same | 50%, shifted | 100%, shifted |
| :--- | ---: | ---: | ---: | ---: |
| `mask`, 8 chunks | 284 | 831 | 626 | 1491 |
| `relay`, 8 chunks | 70.2 | 604 | 443 | 1312 |
| `direct`, no limit | 51.3 | 314 | 182 | 443 |
| `direct`, 8 chunks, input order | 81.4 | 450 | 361 | 1102 |
| `direct`, 8 chunks, in turn | 54.9 | 320 | 186 | 389 |
<!-- end chunks -->

Growth of the peak memory for 256 MB in chunks of 4 MB:

<!-- begin chunks-memory -->
| MB | 50%, same: caller | others (largest) | 100%, shifted: caller | others (largest) |
| :--- | ---: | ---: | ---: | ---: |
| `mask`, 8 chunks | 22 | 18 | 46 | 41 |
| `relay`, 8 chunks | 15 | 25 | 41 | 41 |
| `direct`, no limit | 13 | 55 | 89 | 89 |
| `direct`, 8 chunks, input order | 11 | 29 | 41 | 45 |
| `direct`, 8 chunks, in turn | 13 | 23 | 25 | 25 |
<!-- end chunks-memory -->

With the limit in input order `direct` loses much of its speed, as most localities wait. With
chunks from all localities in turn it is about as fast as without a limit, and needs much less
memory if all values move.

## Environment

| | |
| :--- | :--- |
| CPU | AMD Ryzen 5 5600H, 6 cores, 12 hardware threads, governor `powersave` |
| Memory | 15 GiB, all localities together limited to 4 GB without swap |
| System | Linux 7.3.11 (Arch), a laptop with a running desktop |
| Compiler | GCC 16.2.1, CMake build type `Release` |
| HPX | `7bb1bdfea4` (master `6232939f77` with [#9242][9242]), tcmalloc, Boost 1.90.0, Hwloc 2.12.0 |
| Communication | TCP parcelport of HPX |
| Localities | one process each, in its own network namespace, pinned to its own core, one worker thread |
| Date | 2027-01-01 |

The newer commit of #9242 in this branch only changes a test.

The namespaces are joined by a bridge. `netem` delays what a locality sends, and limits the
rate in both directions ([scripts/netsim.sh](scripts/netsim.sh)). Measured without HPX, this
network has:

<!-- begin network -->
| network | one-way delay (set) | rate (set) | round trip (measured) | throughput (measured) |
| :--- | ---: | ---: | ---: | ---: |
| unlimited | none | none | 16 µs | 30.78 Gbit/s |
| 10 Gbit/s | 50 µs | 10 Gbit/s | 126 µs | 9.48 Gbit/s |
| 1 Gbit/s | 100 µs | 1 Gbit/s | 234 µs | 0.95 Gbit/s |
<!-- end network -->

## Assumptions

About the data:
- The elements are `double`. 10 kB, 1 MB, and 64 MB are the sizes of the whole input, with
  1 MB = 1,000,000 bytes.
- The input and the output have the same size, and one partition of equal size on each
  locality. "Same" means that partition *i* of both is on locality *i*. "Shifted" means that
  partition *i* of the output is on locality *i* + 1.
- The matches are spread randomly and evenly over the input, and are the same in all runs.
- The predicate is cheap: a hash of the value and a comparison.
- Each partition fits into one chunk of 128 MiB, except in "Several chunks in a partition". The
  chunks there are much smaller than the default of #9219, to fit into the memory of a laptop.

About the calls:
- The caller is locality 0, which also owns a part of the input and the output.
- There is one call at a time, with `hpx::execution::par`, and nothing else uses the network.
- The time is the wall time of the call on the caller. Filling and comparing the vectors isn't
  included.
- The network loses no packets, and all links have the same delay and rate.

About the memory:
- It is the growth of the peak memory of a process during its first call, with a new process
  for each version, 5 times each. It includes the buffers of HPX and the allocator.

About the traffic:
- It is counted by the kernel for the network interface of each locality, so it includes the
  TCP/IP headers and the messages of HPX itself.
- It was measured without delay and rate limit. With 8 and 12 localities several of them share
  a core, which is why no times are given for these runs.

## How it was measured

Each setting ran in 5 passes of new processes (2 for the traffic). A process makes one call of
each version that isn't counted, then 6 rounds (2 for the traffic) with one call of each
version. The settings and the versions of a round run in random order. The ratios compare
calls of the same round, and their intervals are from a bootstrap over passes and rounds. No
run failed or was left out.

Every result is compared with the expected one, also in the benchmark. The correctness
tests also use uneven partitions, sub-ranges, other element types, and throwing predicates:

<!-- begin check -->
| localities | seeds | calls | with a throwing predicate | failed |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 10 | 18,000 | 1,345 | 0 |
| 2 | 10 | 18,000 | 1,345 | 0 |
| 3 | 10 | 18,000 | 1,345 | 0 |
| 4 | 10 | 18,000 | 1,345 | 0 |

72,000 calls, 0 failed. With a deliberate bug in one version (`BREAK=1`), 50 of 300 calls are reported as wrong.
<!-- end check -->

The time measurements were repeated from scratch. Change of the ratios:

<!-- begin repeat -->
| ratio | input | median change | largest change | same conclusion | opposite conclusion |
| :--- | ---: | ---: | ---: | ---: | ---: |
| mask / direct | 10 kB | 2% | 5% | 21 of 24 | 0 |
| mask / direct | 1 MB | 2% | 11% | 24 of 24 | 0 |
| mask / direct | 64 MB | 2% | 40% | 24 of 24 | 0 |
| relay / direct | 10 kB | 2% | 7% | 21 of 24 | 0 |
| relay / direct | 1 MB | 2% | 7% | 21 of 24 | 0 |
| relay / direct | 64 MB | 1% | 6% | 21 of 24 | 0 |
<!-- end repeat -->

The 40% are from 64 MB, all match, same localities. There a call of `relay` or `direct`
takes either about 15 or about 25 ms, and the reason was not examined. `mask` was slower
than both in every round.

## Limits

- One machine and a simulated network. The localities share memory bandwidth and cache. The
  traffic carries over to a cluster, the times don't.
- Times are for 4 localities, traffic for up to 12.
- Not measured here: more worker threads, other element types, clustered matches, several
  partitions on a locality, other parcelports (MPI, LCI).
- `relay` and `direct` only support `par`. The owners keep the masks of the whole input until
  the copy (one byte for each element). They are released if a predicate throws, but there is
  no solution for a locality that fails in between.
- `mask` handles at most eight chunks of 128 MiB at once. `relay` has the same limit for the
  values. `direct` has no limit if not stated otherwise.

## Run it again

This branch contains [#9242][9242], without which the loops of all three versions are much
slower. Needs Linux with user namespaces, `iproute2`, and Python 3 with numpy. With HPX
from this branch installed to `$HPX`, in this folder:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DHPX_DIR="$HPX/lib/cmake/HPX"
cmake --build build    # with little memory: -DSTUDY_LOW_MEMORY=ON above

python3 scripts/analyze.py --check    # do the tables match the raw data? needs no HPX

export STUDY_RESULTS=mine             # a new run, compared with the results here
python3 scripts/run.py build/copy_if_study
python3 scripts/analyze.py --compare mine
```

The code in `third_party/pr9219` is by Divyanshi Talreja, from [#9219][9219].

[1338]: https://github.com/TheHPXProject/hpx/issues/1338
[9219]: https://github.com/TheHPXProject/hpx/pull/9219
[9242]: https://github.com/TheHPXProject/hpx/pull/9242
[review]: https://github.com/TheHPXProject/hpx/pull/9219#pullrequestreview-6580226347
