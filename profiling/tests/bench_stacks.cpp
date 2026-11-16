/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "ddc/profiling.h"
#define CHECK(x)                                                   \
  do {                                                             \
    if (!(x)) {                                                    \
      std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
      std::abort();                                                \
    }                                                              \
  } while (0)
#define OK(x) CHECK((x) == DDC_PROFILE_OK)
using Clock = std::chrono::steady_clock;
static double cpu_ms() {
  rusage u = {};
  CHECK(getrusage(RUSAGE_SELF, &u) == 0);
  return (u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1000.0 +
         (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1000.0;
}
struct Cost {
  double wall = 0, cpu = 0;
};
struct Timer {
  Clock::time_point start = Clock::now();
  double cpu = cpu_ms();
  void add(Cost &cost) const {
    cost.wall +=
        std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    cost.cpu += cpu_ms() - cpu;
  }
};
struct Stats {
  size_t calls = 0, live = 0, peak = 0;
};
static void *allocate(void *context, size_t n) {
  auto &a = *static_cast<Stats *>(context);
  void *p = std::malloc(n);
  if (p) {
    ++a.calls;
    a.live += n;
    a.peak = std::max(a.peak, a.live);
  }
  return p;
}
static void release(void *context, void *p, size_t n) {
  auto &a = *static_cast<Stats *>(context);
  CHECK(a.live >= n);
  a.live -= n;
  std::free(p);
}
struct Output {
  std::vector<uint8_t> bytes;
};
static ddc_profile_status append(void *context, const uint8_t *p, size_t n) {
  try {
    auto &v = static_cast<Output *>(context)->bytes;
    v.insert(v.end(), p, p + n);
    return DDC_PROFILE_OK;
  } catch (...) {
    return DDC_PROFILE_OUTPUT;
  }
}
struct Result {
  Cost setup, construct, record, serialize, reset, output_free, combined;
  size_t inputs = 0, emitted = 0, interns = 0, compressed = 0, output_capacity = 0;
  size_t construct_allocations = 0, record_allocations = 0, before_serialize = 0;
  std::vector<size_t> retained;
};
struct Options {
  const char *mode;
  size_t count, depth, stacks;
  bool timed, reintern;
  size_t exports;
  bool recovery;
  const char *prefix;
};
static void cycle(ddc_profile *p, Stats &a, Result &r, const Options &o, size_t index) {
  Timer combined;
  const bool unique = std::strcmp(o.mode, "repeat") != 0;
  const bool unused = std::strcmp(o.mode, "unused") == 0;
  const size_t cardinality = unique ? o.count : o.stacks;
  {
    Timer setup;
    std::vector<ddc_profile_id> locations(o.depth + cardinality), frames(o.depth),
        stacks(cardinality);
    for (size_t i = 0; i < locations.size(); ++i) {
      ddc_profile_location loc = {};
      loc.address = i;
      OK(ddc_profile_intern_location(p, &loc, &locations[i]));
    }
    for (size_t i = 0; i < o.depth; ++i) frames[i] = locations[i];
    ddc_profile_id labels;
    OK(ddc_profile_intern_labels(p, nullptr, 0, &labels));
    setup.add(r.setup);
    size_t calls = a.calls;
    Timer construct;
    for (size_t i = 0; i < cardinality; ++i) {
      if (o.depth) frames[0] = locations[o.depth + i];
      OK(ddc_profile_intern_stack(p, frames.data(), frames.size(), &stacks[i]));
      ++r.interns;
    }
    construct.add(r.construct);
    r.construct_allocations += a.calls - calls;
    calls = a.calls;
    Timer record;
    for (size_t i = 0; !unused && i < o.count; ++i) {
      const size_t k = i % cardinality;
      ddc_profile_id stack = stacks[k];
      if (o.reintern) {
        if (o.depth) frames[0] = locations[o.depth + k];
        ddc_profile_id again;
        OK(ddc_profile_intern_stack(p, frames.data(), frames.size(), &again));
        CHECK(again == stack);
        ++r.interns;
      }
      const int64_t values[] = {7, 11};
      OK(ddc_profile_record(
          p, stack, labels, values, 2, o.timed, static_cast<int64_t>(i)
      ));
    }
    record.add(r.record);
    r.record_allocations += a.calls - calls;
    r.inputs += unused ? 0 : o.count;
    r.emitted += unused
                     ? 0
                     : o.exports * (o.timed || unique ? o.count
                                                      : std::min(o.count, cardinality));
    r.before_serialize = std::max(r.before_serialize, a.live);
    std::vector<Output> outputs(o.exports);
    for (size_t i = 0; i < o.exports; ++i) {
      Timer serialize;
      OK(ddc_profile_serialize(p, 0, 1000000000, append, &outputs[i]));
      serialize.add(r.serialize);
      r.compressed += outputs[i].bytes.size();
      size_t capacity = 0;
      for (const auto &out : outputs) capacity += out.bytes.capacity();
      r.output_capacity = std::max(r.output_capacity, capacity);
      if (i) CHECK(outputs[i].bytes == outputs[0].bytes);
      if (o.prefix) {
        char path[2048];
        CHECK(
            std::snprintf(
                path, sizeof(path), "%s-%zu-%zu.pprof.zst", o.prefix, index, i
            ) < static_cast<int>(sizeof(path))
        );
        FILE *file = std::fopen(path, "wb");
        CHECK(file);
        CHECK(
            std::fwrite(outputs[i].bytes.data(), 1, outputs[i].bytes.size(), file) ==
            outputs[i].bytes.size()
        );
        CHECK(std::fclose(file) == 0);
      }
    }
    Timer reset;
    OK(ddc_profile_reset(p));
    reset.add(r.reset);
    r.retained.push_back(a.live);
    Timer output_free;
    std::vector<Output>().swap(outputs);
    output_free.add(r.output_free);
  }
  combined.add(r.combined);
}
int main(int argc, char **argv) {
  if (argc != 9 && argc != 10) return 1;
  Options o = {
      argv[1],
      std::strtoull(argv[2], nullptr, 10),
      std::strtoull(argv[3], nullptr, 10),
      std::strtoull(argv[4], nullptr, 10),
      std::atoi(argv[5]) != 0,
      std::atoi(argv[6]) != 0,
      std::strtoull(argv[7], nullptr, 10),
      std::atoi(argv[8]) != 0,
      argc == 10 ? argv[9] : nullptr
  };
  CHECK(o.count && o.stacks && o.exports);
  Stats a;
  ddc_profile_allocator allocator = {&a, allocate, release};
  const ddc_profile_value_type types[] = {
      {{"cpu-time", 8}, {"nanoseconds", 11}}, {{"wall-time", 9}, {"nanoseconds", 11}}
  };
  ddc_profile *p = nullptr;
  OK(ddc_profile_create(types, 2, 10000000, &allocator, &p));
  const size_t initial = a.live;
  Options warm = o;
  warm.count = std::min(o.count, size_t(1000));
  warm.prefix = nullptr;
  warm.recovery = false;
  Result ignored;
  cycle(p, a, ignored, warm, 0);
  const size_t warmed = a.live, calls = a.calls;
  a.peak = a.live;
  Result r;
  cycle(p, a, r, o, 0);
  if (o.recovery) {
    Options small = o;
    small.mode = "repeat";
    small.count = 100;
    small.stacks = 1;
    for (size_t i = 1; i <= 5; ++i) cycle(p, a, r, small, i);
  }
  std::printf(
      "input_samples,emitted_samples,stack_intern_calls,setup_ms,construction_ms,"
      "record_ms,ingest_ms,serialize_ms,reset_ms,output_free_ms,combined_ms,setup_cpu_"
      "ms,construction_cpu_ms,record_cpu_ms,ingest_cpu_ms,serialize_cpu_ms,reset_cpu_"
      "ms,output_free_cpu_ms,combined_cpu_ms,core_allocations,construction_allocations,"
      "record_allocations,core_initial,core_warmed,core_peak,core_before_serialize,"
      "core_after_reset,output_capacity,compressed_bytes,retention\n"
  );
  std::printf(
      "%zu,%zu,%zu,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%."
      "6f,%.6f,%.6f,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,",
      r.inputs,
      r.emitted,
      r.interns,
      r.setup.wall,
      r.construct.wall,
      r.record.wall,
      r.setup.wall + r.construct.wall + r.record.wall,
      r.serialize.wall,
      r.reset.wall,
      r.output_free.wall,
      r.combined.wall,
      r.setup.cpu,
      r.construct.cpu,
      r.record.cpu,
      r.setup.cpu + r.construct.cpu + r.record.cpu,
      r.serialize.cpu,
      r.reset.cpu,
      r.output_free.cpu,
      r.combined.cpu,
      a.calls - calls,
      r.construct_allocations,
      r.record_allocations,
      initial,
      warmed,
      a.peak,
      r.before_serialize,
      a.live,
      r.output_capacity,
      r.compressed
  );
  for (size_t i = 0; i < r.retained.size(); ++i)
    std::printf("%s%zu", i ? ";" : "", r.retained[i]);
  std::puts("");
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
  return 0;
}
