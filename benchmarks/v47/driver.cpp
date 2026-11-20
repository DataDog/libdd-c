// Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0
// One workload driver, compiled unchanged against either supported public API.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/resource.h>
#include <time.h>
#ifdef PA_BENCH_V47
#include <datadog/profiling.h>
#else
#include <ddc/profiling.h>
#endif

static uint64_t tick() {
  timespec t{}; clock_gettime(CLOCK_MONOTONIC, &t);
  return uint64_t(t.tv_sec) * 1000000000ULL + uint64_t(t.tv_nsec);
}
static void require(bool b, const char* message) { if (!b) throw std::runtime_error(message); }
// Linux metrics are exact same-checkpoint process snapshots, not allocator totals.
struct Memory { uint64_t rss=0, pss=0, private_resident=0, peak_rss=0, launcher_inclusive_ru_maxrss=0; };
static Memory memory() {
  Memory m; std::ifstream f("/proc/self/smaps_rollup");
  require(bool(f), "smaps_rollup unavailable");
  std::string line;
  while(std::getline(f,line)) {
    char key[80]; unsigned long long kb;
    if(std::sscanf(line.c_str(),"%79s %llu kB",key,&kb)!=2) continue;
    if(std::strcmp(key,"Rss:")==0) m.rss=kb*1024;
    if(std::strcmp(key,"Pss:")==0) m.pss=kb*1024;
    if(std::strcmp(key,"Private_Clean:")==0 || std::strcmp(key,"Private_Dirty:")==0) m.private_resident+=kb*1024;
  }
  // VmHWM belongs to the new post-exec address space. ru_maxrss can also
  // include the fork/vfork launcher's pre-exec resident high-water mark.
  std::ifstream status("/proc/self/status"); require(bool(status),"proc status unavailable");
  while(std::getline(status,line)) {
    unsigned long long kb;
    if(std::sscanf(line.c_str(),"VmHWM: %llu kB",&kb)==1) m.peak_rss=kb*1024;
  }
  rusage r{}; require(getrusage(RUSAGE_SELF,&r)==0,"getrusage"); m.launcher_inclusive_ru_maxrss=uint64_t(r.ru_maxrss)*1024;
  require(m.rss>0 && m.pss>0 && m.peak_rss>0,"missing resident metrics"); return m;
}
#ifdef PA_BENCH_V47
// Only public result unions and API-owned opaque handles are used.
template<class R, class Tag> static auto unwrap(R r, Tag success) {
  if (r.tag != success) { ddog_Error_drop(&r.err); throw std::runtime_error("libdatadog public API error"); }
  return r.ok;
}
static void check(ddog_VoidResult r) { if (r.tag != DDOG_VOID_RESULT_OK) { ddog_Error_drop(&r.err); throw std::runtime_error("libdatadog sample error"); } }
using String = ddog_prof_StringId; using Function = ddog_prof_FunctionId; using Location = ddog_prof_LocationId;
using Stack = ddog_prof_StackTraceId; using Labels = ddog_prof_LabelSetId;
struct Backend {
  ddog_prof_Profile p{}; ddog_prof_EncodedProfile encoded{}; bool has_output = false;
  String empty = ddog_prof_Profile_interned_empty_string();
  Backend() {
    const ddog_prof_SampleType types[] = {DDOG_PROF_SAMPLE_TYPE_CPU_TIME, DDOG_PROF_SAMPLE_TYPE_WALL_TIME};
    ddog_prof_Period period{types[0],10000000};
    p = unwrap(ddog_prof_Profile_new({types,2}, &period), DDOG_PROF_PROFILE_NEW_RESULT_OK);
  }
  String string(const char* s) { return unwrap(ddog_prof_Profile_intern_string(&p, {s,std::strlen(s)}), DDOG_PROF_STRING_ID_RESULT_OK_GENERATIONAL_ID_STRING_ID); }
  Function function() { return unwrap(ddog_prof_Profile_intern_function(&p,empty,empty,empty), DDOG_PROF_FUNCTION_ID_RESULT_OK_GENERATIONAL_ID_FUNCTION_ID); }
  Location location(Function f, uint64_t address) { return unwrap(ddog_prof_Profile_intern_location(&p,f,address,0), DDOG_PROF_LOCATION_ID_RESULT_OK_GENERATIONAL_ID_LOCATION_ID); }
  Stack stack(const Location* ids, size_t n) { return unwrap(ddog_prof_Profile_intern_stacktrace(&p,{ids,n}), DDOG_PROF_STACK_TRACE_ID_RESULT_OK_GENERATIONAL_ID_STACK_TRACE_ID); }
  Labels labels() { ddog_prof_LabelId dummy{}; return unwrap(ddog_prof_Profile_intern_labelset(&p,{&dummy,0}), DDOG_PROF_LABEL_SET_ID_RESULT_OK_GENERATIONAL_ID_LABEL_SET_ID); }
  Labels labels(String key, String value) { auto l = unwrap(ddog_prof_Profile_intern_label_str(&p,key,value), DDOG_PROF_LABEL_ID_RESULT_OK_GENERATIONAL_ID_LABEL_ID); return unwrap(ddog_prof_Profile_intern_labelset(&p,{&l,1}), DDOG_PROF_LABEL_SET_ID_RESULT_OK_GENERATIONAL_ID_LABEL_SET_ID); }
  void record(Stack s, Labels l, bool timestamped, size_t i) { int64_t values[] = {10000000,20000000}; check(ddog_prof_Profile_intern_sample(&p,s,{values,2},l,timestamped ? int64_t(i+1) : 0)); }
  void encode(size_t end) { ddog_Timespec start{0,0}, stop{int64_t(end/1000000000ULL),uint32_t(end%1000000000ULL)};
    encoded = unwrap(ddog_prof_Profile_serialize(&p,&start,&stop), DDOG_PROF_PROFILE_SERIALIZE_RESULT_OK); has_output = true; }
  auto bytes() { return unwrap(ddog_prof_EncodedProfile_bytes(&encoded), DDOG_PROF_RESULT_BYTE_SLICE_OK_BYTE_SLICE); }
  void free_output() { if (has_output) { ddog_prof_EncodedProfile_drop(&encoded); has_output = false; } }
  ~Backend() { free_output(); ddog_prof_Profile_drop(&p); }
};
#else
static void check(ddc_profile_status s) { require(s == DDC_PROFILE_OK, "C API status failure"); }
using String = ddc_profile_id; using Function = ddc_profile_id; using Location = ddc_profile_id; using Stack = ddc_profile_id; using Labels = ddc_profile_id;
struct Backend {
  ddc_profile* p = nullptr; std::vector<uint8_t> output;
  Backend() { ddc_profile_value_type types[] = {{{"cpu-time",8},{"nanoseconds",11}},{{"wall-time",9},{"nanoseconds",11}}};
    check(ddc_profile_create(types,2,10000000,nullptr,&p)); }
  String string(const char* s) { ddc_profile_id id; check(ddc_profile_intern_string(p,{s,std::strlen(s)},&id)); return id; }
  Function function() { ddc_profile_function f{}; ddc_profile_id id; check(ddc_profile_intern_function(p,&f,&id)); return id; }
  Location location(Function f, uint64_t address) { ddc_profile_location l{}; l.function=f; l.address=address; ddc_profile_id id; check(ddc_profile_intern_location(p,&l,&id)); return id; }
  Stack stack(const Location* ids, size_t n) { ddc_profile_id id; check(ddc_profile_intern_stack(p,ids,n,&id)); return id; }
  Labels labels() { ddc_profile_id id; check(ddc_profile_intern_labels(p,nullptr,0,&id)); return id; }
  Labels labels(String key, String value) { ddc_profile_label l{}; l.key=key; l.str=value; ddc_profile_id id; check(ddc_profile_intern_labels(p,&l,1,&id)); return id; }
  void record(Stack s, Labels l, bool timestamped, size_t i) { int64_t values[] = {10000000,20000000}; check(ddc_profile_record(p,s,l,values,2,timestamped,int64_t(i+1))); }
  static ddc_profile_status sink(void* context, const uint8_t* bytes, size_t n) { auto& out = static_cast<Backend*>(context)->output;
    try { out.insert(out.end(),bytes,bytes+n); return DDC_PROFILE_OK; } catch (...) { return DDC_PROFILE_OUTPUT; } }
  void encode(size_t end) { check(ddc_profile_serialize(p,0,int64_t(end),sink,this)); }
  struct Bytes { const uint8_t* ptr; size_t len; };
  Bytes bytes() { return {output.data(),output.size()}; }
  void reset() { check(ddc_profile_reset(p)); }
  void free_output() { std::vector<uint8_t>().swap(output); }
  ~Backend() { ddc_profile_destroy(p); }
};
#endif
struct State { std::array<Location,256> locations{}; size_t depth; Stack cached_stack{}; Labels cached_labels{}; };
static State seed(Backend& b, size_t depth) {
  State s{}; s.depth=depth;
  b.string("thread_name");
  // Preserve the older campaign's 256 setup calls even for shallow stacks.
  for(size_t j=0;j<256;++j) s.locations[j]=b.location(b.function(),j);
  s.cached_stack=b.stack(s.locations.data(),s.depth); s.cached_labels=b.labels(); return s;
}
static void sample(Backend& b, State& s, const std::string& workload, bool timestamped, size_t i, bool preinterned) {
  if(preinterned) { b.record(s.cached_stack,s.cached_labels,timestamped,i); return; }
  if(workload=="unique" || workload=="churn") s.locations[0]=b.location(b.function(),i+256);
  auto stack=b.stack(s.locations.data(),s.depth);
  Labels labels;
  if(workload=="labels") {
    char name[64]; std::snprintf(name,sizeof(name),"worker-%zu",i);
    auto key=b.string("thread_name"); auto value=b.string(name); labels=b.labels(key,value);
  } else labels=b.labels();
  b.record(stack,labels,timestamped,i);
}

struct Options {
  std::string workload="repeated", output="run", fixture;
  size_t samples=100000, flush_every=1000, depth=16;
  bool timestamped=true, preinterned=false;
};
static Options options(int argc,char** argv) {
  Options o;
  for(int i=1;i<argc;++i) {
    std::string k=argv[i]; require(i+1<argc,"missing option value"); std::string v=argv[++i];
    if(k=="--workload") o.workload=v; else if(k=="--output") o.output=v;
    else if(k=="--fixture") o.fixture=v; else if(k=="--samples") o.samples=std::stoull(v);
    else if(k=="--flush-every") o.flush_every=std::stoull(v); else if(k=="--depth") o.depth=std::stoull(v);
    else if(k=="--timestamped") { require(v=="0" || v=="1","timestamped must be 0/1"); o.timestamped=v=="1"; }
    else if(k=="--preinterned") { require(v=="0" || v=="1","preinterned must be 0/1"); o.preinterned=v=="1"; }
    else throw std::runtime_error("unknown option: "+k);
  }
  require(o.samples>0 && o.samples<=10000000 && o.flush_every>0,"counts out of range");
  require(o.depth==16 || o.depth==256,"depth outside approved domain");
  require(o.workload=="repeated" || o.workload=="unique" || o.workload=="labels" || o.workload=="churn","invalid workload");
  require(!o.preinterned || (o.workload=="repeated" && o.depth==256),"preinterned is separate shared deep recipe only");
  return o;
}
static std::ofstream csv(const std::string& path,const char* header) {
  std::ofstream f(path); require(bool(f),"cannot open output CSV"); f<<header<<'\n'; return f;
}
int main(int argc,char** argv) try {
  auto o=options(argc,argv); (void)tick();
  auto stages=csv(o.output+"-stages.csv","cycle,phase,samples,ns,compressed_bytes");
  auto mem=csv(o.output+"-memory.csv","cycle,stage,samples,rss_bytes,pss_bytes,private_resident_bytes,lifetime_peak_rss_bytes,launcher_inclusive_ru_maxrss_bytes");
  auto totals=csv(o.output+"-summary.csv","backend,workload,depth,preinterned,timestamped,allocator_instrumented,samples,flushes,create_ns,seed_ns,ingest_ns,serialize_ns,required_reset_ns,compatibility_reset_ns,output_free_ns,destroy_ns,combined_ns,compressed_bytes");
  auto snapshot=[&](size_t cycle,const char* stage,size_t n) { auto m=memory(); mem<<cycle<<','<<stage<<','<<n<<','<<m.rss<<','<<m.pss<<','<<m.private_resident<<','<<m.peak_rss<<','<<m.launcher_inclusive_ru_maxrss<<'\n'; };
  uint64_t create_ns=0,seed_ns=0,ingest_ns=0,encode_ns=0,reset_ns=0,free_ns=0,destroy_ns=0;
  size_t total=0,compressed=0;
  Backend* b=nullptr;
  auto phase=[&](size_t cycle,const char* name,size_t n,auto&& fn) {
    auto t=tick(); fn(); auto ns=tick()-t;
    stages<<cycle<<','<<name<<','<<n<<','<<ns<<',';
    if(std::strcmp(name,"serialize")==0) stages<<b->bytes().len; else stages<<"NA";
    stages<<'\n'; return ns;
  };
  snapshot(0,"initial",0);
  create_ns=phase(0,"create",0,[&]{b=new Backend();});
  const size_t cycles=o.workload=="churn" ? (o.samples+o.flush_every-1)/o.flush_every : 1;
  for(size_t cycle=0;cycle<cycles;++cycle) {
    const size_t n=o.workload=="churn" ? std::min(o.flush_every,o.samples-total) : o.samples;
    // Reseed every generation, including Rust serialize's native interner rotation.
    State state{}; seed_ns+=phase(cycle,"seed",n,[&]{state=seed(*b,o.depth);});
    snapshot(cycle,"after_seed",n);
    ingest_ns+=phase(cycle,"ingest",n,[&]{for(size_t j=0;j<n;++j) sample(*b,state,o.workload,o.timestamped,total+j,o.preinterned);});
    total+=n; snapshot(cycle,"before_serialize",n);
    encode_ns+=phase(cycle,"serialize",n,[&]{b->encode(total);});
    auto bytes=b->bytes(); compressed+=bytes.len;
    snapshot(cycle,"after_serialize_with_output",n);
    // Disk and snapshot work are never inside a measured phase.
    if(!o.fixture.empty()) { std::ofstream f(o.fixture+"-"+std::to_string(cycle)+".pprof",std::ios::binary); require(bool(f),"fixture open"); f.write(reinterpret_cast<const char*>(bytes.ptr),bytes.len); require(bool(f),"fixture write"); }
#ifdef PA_BENCH_V47
    // serialize already drains ordinary interners. No redundant compatibility reset.
    stages<<cycle<<",required_reset,"<<n<<",0,NA\n";
#else
    reset_ns+=phase(cycle,"required_reset",n,[&]{b->reset();});
#endif
    snapshot(cycle,"after_required_reset_with_output",n);
    free_ns+=phase(cycle,"output_free",n,[&]{b->free_output();});
    snapshot(cycle,"after_reset_output_free",n);
  }
  destroy_ns=phase(cycles,"destroy",0,[&]{delete b;});
  snapshot(cycles,"after_destroy",0);
  const auto combined=create_ns+seed_ns+ingest_ns+encode_ns+reset_ns+free_ns+destroy_ns;
  totals<<BACKEND_NAME<<','<<o.workload<<','<<o.depth<<','<<o.preinterned<<','<<o.timestamped<<",0,"<<total<<','<<cycles<<','<<create_ns<<','<<seed_ns<<','<<ingest_ns<<','<<encode_ns<<','<<reset_ns<<",0,"<<free_ns<<','<<destroy_ns<<','<<combined<<','<<compressed<<'\n';
  require(bool(totals) && bool(stages) && bool(mem),"CSV write failed");
  std::printf("PASS backend=%s workload=%s depth=%zu preinterned=%d timestamped=%d samples=%zu flushes=%zu\n",BACKEND_NAME,o.workload.c_str(),o.depth,o.preinterned,o.timestamped,total,cycles);
  return 0;
} catch(const std::exception& e) { std::fprintf(stderr,"FAIL: %s\n",e.what()); return 1; }
