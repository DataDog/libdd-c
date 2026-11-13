/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef _WIN32
// clang-format off: psapi.h requires Windows types.
#include <windows.h>
#include <psapi.h>
// clang-format on
#else
#include <sys/resource.h>
#endif

#ifdef DDC_BENCH_BASELINE
#include "profile_aggregation.h"
#define CORE(name) pa_##name
#define CORE_OK PA_OK
#define CORE_OUTPUT PA_OUTPUT
#define CREATE pa_create_with_types
using Profile = pa_profile;
using ValueType = pa_value_type_view;
#else
#include "ddc/profiling.h"
#define CORE(name) ddc_profile_##name
#define CORE_OK DDC_PROFILE_OK
#define CORE_OUTPUT DDC_PROFILE_OUTPUT
#define CREATE ddc_profile_create
using Profile = ddc_profile;
using ValueType = ddc_profile_value_type;
#endif

#define OK(expr)                                                                \
  do {                                                                          \
    if ((expr) != CORE_OK) {                                                    \
      std::fprintf(stderr, "failed at %s:%d: %s\n", __FILE__, __LINE__, #expr); \
      std::exit(1);                                                             \
    }                                                                           \
  } while (0)
using Clock = std::chrono::steady_clock;
static double milliseconds(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
struct Stats {
  size_t calls = 0, live = 0, peak = 0;
};
static void *allocate(void *context, size_t size) {
  auto &stats = *static_cast<Stats *>(context);
  void *ptr = std::malloc(size);
  if (ptr) {
    ++stats.calls;
    stats.live += size;
    if (stats.live > stats.peak) stats.peak = stats.live;
  }
  return ptr;
}
static void release(void *context, void *ptr, size_t size) {
  auto &stats = *static_cast<Stats *>(context);
  if (stats.live < size) std::abort();
  stats.live -= size;
  std::free(ptr);
}
struct Output {
  std::vector<uint8_t> bytes;
};
static CORE(status) append(void *context, const uint8_t *bytes, size_t size) {
  try {
    auto &out = *static_cast<Output *>(context);
    out.bytes.insert(out.bytes.end(), bytes, bytes + size);
    return CORE_OK;
  } catch (...) {
    return CORE_OUTPUT;
  }
}
static size_t process_memory() {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS counters = {};
  GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters));
  return counters.PeakWorkingSetSize;
#else
  struct rusage usage = {};
  getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
  return static_cast<size_t>(usage.ru_maxrss);
#else
  return static_cast<size_t>(usage.ru_maxrss) * 1024;
#endif
#endif
}
static double cpu_ms() {
#ifdef _WIN32
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    std::abort();
  ULARGE_INTEGER k, u;
  k.LowPart = kernel.dwLowDateTime;
  k.HighPart = kernel.dwHighDateTime;
  u.LowPart = user.dwLowDateTime;
  u.HighPart = user.dwHighDateTime;
  return static_cast<double>(k.QuadPart + u.QuadPart) / 10000.0;
#else
  struct rusage usage = {};
  if (getrusage(RUSAGE_SELF, &usage) != 0) std::abort();
  return (usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * 1000.0 +
         (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1000.0;
#endif
}
struct Result {
  double ingest_ms = 0, serialize_ms = 0, lifecycle_ms = 0;
  double ingest_cpu_ms = 0, serialize_cpu_ms = 0, lifecycle_cpu_ms = 0;
  size_t compressed = 0, output_capacity = 0, before_flush = 0;
  std::vector<size_t> retained;
};
static void flush(Profile *profile, Stats &stats, Result &result) {
  result.before_flush = stats.live;
  double lifecycle_cpu = cpu_ms();
  auto lifecycle = Clock::now();
  {
    Output out;
    double encode_cpu = cpu_ms();
    auto encode = Clock::now();
    OK(CORE(serialize)(profile, 0, 1000000000, append, &out));
    result.serialize_ms += milliseconds(encode);
    result.serialize_cpu_ms += cpu_ms() - encode_cpu;
    result.compressed += out.bytes.size();
    if (out.bytes.capacity() > result.output_capacity)
      result.output_capacity = out.bytes.capacity();
    OK(CORE(reset)(profile));
  }
  result.lifecycle_ms += milliseconds(lifecycle);
  result.lifecycle_cpu_ms += cpu_ms() - lifecycle_cpu;
  result.retained.push_back(stats.live);
}
static void ingest(Profile *profile, size_t count, const char *mode) {
  CORE(id) locations[256] = {}, stack = 0, labels = 0, key = 0;
  CORE(location) location = {};
  for (size_t i = 0; i < 256; ++i) {
    location.address = i;
    OK(CORE(intern_location)(profile, &location, &locations[i]));
  }
  const size_t depth = std::strcmp(mode, "deep") == 0 ? 256 : 16;
  OK(CORE(intern_stack)(profile, locations, depth, &stack));
  OK(CORE(intern_labels)(profile, nullptr, 0, &labels));
  OK(CORE(intern_string)(profile, "thread_name", 11, &key));
  const bool unique = std::strcmp(mode, "unique") == 0;
  const bool labeled = std::strcmp(mode, "labels") == 0;
  for (size_t i = 0; i < count; ++i) {
    if (unique) {
      location.address = i + 256;
      OK(CORE(intern_location)(profile, &location, &locations[0]));
      OK(CORE(intern_stack)(profile, locations, depth, &stack));
    }
    if (labeled) {
      char name[64];
      int size = std::snprintf(name, sizeof(name), "worker-%zu", i);
      CORE(label) label = {};
      label.key = key;
      OK(CORE(intern_string)(profile, name, static_cast<size_t>(size), &label.str));
      OK(CORE(intern_labels)(profile, &label, 1, &labels));
    }
    const int64_t values[] = {7, 11};
    OK(CORE(record)(profile, stack, labels, values, 2, 1, static_cast<int64_t>(i)));
  }
}
int main(int argc, char **argv) {
  if (argc != 3) return 1;
  const char *mode = argv[1];
  size_t count = static_cast<size_t>(std::strtoull(argv[2], nullptr, 10));
  Stats stats;
  CORE(allocator) allocator = {&stats, allocate, release};
  const ValueType types[] = {
      {{"cpu-time", 8}, {"nanoseconds", 11}}, {{"wall-time", 9}, {"nanoseconds", 11}}
  };
  Profile *profile = nullptr;
  OK(CREATE(types, 2, 10000000, &allocator, &profile));
  const size_t initial = stats.live;
  Result warmup;
  ingest(profile, 1000, "repeated");
  flush(profile, stats, warmup);
  const size_t calls = stats.calls;
  Result result;
  double start_cpu = cpu_ms();
  auto start = Clock::now();
  ingest(profile, count, std::strcmp(mode, "recovery") == 0 ? "unique" : mode);
  result.ingest_ms = milliseconds(start);
  result.ingest_cpu_ms = cpu_ms() - start_cpu;
  flush(profile, stats, result);
  if (std::strcmp(mode, "recovery") == 0) {
    for (int cycle = 0; cycle < 5; ++cycle) {
      start_cpu = cpu_ms();
      start = Clock::now();
      ingest(profile, 100, "repeated");
      result.ingest_ms += milliseconds(start);
      result.ingest_cpu_ms += cpu_ms() - start_cpu;
      flush(profile, stats, result);
    }
  }
  std::printf(
      "mode,samples,ingest_ms,serialize_ms,lifecycle_ms,ingest_cpu_ms,serialize_cpu_ms,"
      "lifecycle_cpu_ms,core_allocations,"
      "core_initial,core_peak,core_before_flush,core_after_reset,output_capacity,"
      "compressed_bytes,process_peak_bytes,retention\n"
  );
  std::printf(
      "%s,%zu,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,",
      mode,
      count,
      result.ingest_ms,
      result.serialize_ms,
      result.lifecycle_ms,
      result.ingest_cpu_ms,
      result.serialize_cpu_ms,
      result.lifecycle_cpu_ms,
      stats.calls - calls,
      initial,
      stats.peak,
      result.before_flush,
      stats.live,
      result.output_capacity,
      result.compressed,
      process_memory()
  );
  for (size_t i = 0; i < result.retained.size(); ++i)
    std::printf("%s%zu", i ? ";" : "", result.retained[i]);
  std::puts("");
  CORE(destroy)(profile);
  return stats.live == 0 ? 0 : 1;
}
