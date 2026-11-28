// CRT152: CRT151 monitoring-only ablation plus per-build process-tree memory.
// Every process the builder creates (compiler, linker, debug gate) is started
// suspended, assigned to a Job Object created for that ONE build, then resumed.
// The gate's own child (the monitored compiler/linker) inherits the job. After the
// build: PeakJobMemoryUsed = peak committed memory of the whole build's process
// tree (tools run sequentially, so this is a real per-build peak, not a sum).
// The driver process itself is never in the job.
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
static HANDLE g_build_job=nullptr;
static BOOL crt152_CreateProcessW(LPCWSTR app,LPWSTR cmd,LPSECURITY_ATTRIBUTES pa,LPSECURITY_ATTRIBUTES ta,BOOL inherit,DWORD flags,LPVOID env,LPCWSTR cwd,LPSTARTUPINFOW si,LPPROCESS_INFORMATION pi){
 if(!g_build_job)return ::CreateProcessW(app,cmd,pa,ta,inherit,flags,env,cwd,si,pi);
 const bool keep_suspended=(flags&CREATE_SUSPENDED)!=0;
 if(!::CreateProcessW(app,cmd,pa,ta,inherit,flags|CREATE_SUSPENDED,env,cwd,si,pi))return FALSE;
 if(!AssignProcessToJobObject(g_build_job,pi->hProcess)){
  DWORD err=GetLastError();TerminateProcess(pi->hProcess,1);CloseHandle(pi->hThread);CloseHandle(pi->hProcess);SetLastError(err);return FALSE;
 }
 if(!keep_suspended)ResumeThread(pi->hThread);
 return TRUE;
}
#define CreateProcessW crt152_CreateProcessW
#endif
#define CRT148_NO_MAIN
#include "crt148_select.cpp"
#include <array>
#include <fstream>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <vector>
namespace {
struct Step {std::string receipt,root,raw,first;U groups=0,trial=0;};
std::vector<Step> read_plan152(const std::string&p){
 std::ifstream in(p);if(!in)throw std::runtime_error("missing step plan");
 std::vector<Step>out;std::string line;
 while(std::getline(in,line)){if(line.empty())continue;std::istringstream ss(line);std::vector<std::string>v;std::string part;
  while(std::getline(ss,part,'\t'))v.push_back(part);
  if(v.size()!=6)throw std::runtime_error("bad plan row");
  Step s; s.receipt=v[0];s.root=v[1];s.raw=v[2];s.first=v[5];s.groups=std::stoull(v[3]);s.trial=std::stoull(v[4]);out.push_back(s);
 }return out;
}
// Same pin set the monitored builder takes from the policy, plus gate and policy file.
std::vector<std::pair<std::string,Digest>> policy_pins(const std::string&policy,const Digest&policy_sha,const std::string&gate,const Digest&gate_sha){
 if(hash_file(policy)!=policy_sha)throw std::runtime_error("allowlist anchor mismatch");
 std::ifstream input(policy);if(!input)throw std::runtime_error("missing scoped policy");
 std::vector<std::pair<std::string,Digest>> out;std::string line;
 while(std::getline(input,line)){
  if(line.empty())continue;
  auto a=line.find('\t'),b=(a==std::string::npos?std::string::npos:line.find('\t',a+1));
  if(a==std::string::npos||b==std::string::npos)throw std::runtime_error("allowlist must contain ID, path, SHA256");
  auto sha=line.substr(b+1);if(sha.size()!=64)throw std::runtime_error("malformed policy digest");
  out.push_back({line.substr(a+1,b-a-1),unhex(sha)});
 }
 if(out.empty())throw std::runtime_error("empty monitored allowlist");
 out.push_back({gate,gate_sha});out.push_back({policy,policy_sha});
 return out;
}
struct JobMem{long long peak_job_kib=-1,peak_process_kib=-1,processes=-1;double drain_ms=0;std::string lingering;};
struct BuildJob{
 HANDLE h=nullptr;
 BuildJob(){
#ifdef _WIN32
  h=CreateJobObjectW(nullptr,nullptr);if(!h)throw std::runtime_error("CreateJobObjectW failed: "+std::to_string(GetLastError()));
  g_build_job=h;
#endif
 }
 JobMem finish(){
  JobMem m;
#ifdef _WIN32
  g_build_job=nullptr;
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION x{};JOBOBJECT_BASIC_ACCOUNTING_INFORMATION b{};
  if(!QueryInformationJobObject(h,JobObjectExtendedLimitInformation,&x,sizeof(x),nullptr))throw std::runtime_error("job memory query failed");
  // A process can still be exiting (e.g. a console host) when the build returns.
  // Wait up to 5 s for the job to drain; record the wait and what was lingering.
  // Anything still alive after that is a failure, not a partial measurement.
  const auto drain_start=Clock::now();
  for(;;){
   if(!QueryInformationJobObject(h,JobObjectBasicAccountingInformation,&b,sizeof(b),nullptr))throw std::runtime_error("job accounting query failed");
   if(b.ActiveProcesses==0)break;
   if(m.lingering.empty()){
    struct {JOBOBJECT_BASIC_PROCESS_ID_LIST l;ULONG_PTR more[63];} ids{};ids.l.NumberOfAssignedProcesses=64;
    if(QueryInformationJobObject(h,JobObjectBasicProcessIdList,&ids,sizeof(ids),nullptr))
     for(DWORD k=0;k<ids.l.NumberOfProcessIdsInList;k++){
      HANDLE p=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,DWORD(ids.l.ProcessIdList[k]));
      wchar_t name[MAX_PATH];DWORD n=MAX_PATH;std::string s="pid"+std::to_string(ids.l.ProcessIdList[k]);
      if(p&&QueryFullProcessImageNameW(p,0,name,&n)){std::wstring w(name,n);auto pos=w.find_last_of(L"\\/");w=(pos==std::wstring::npos?w:w.substr(pos+1));s.assign(w.begin(),w.end());}
      if(p)CloseHandle(p);
      m.lingering+=(m.lingering.empty()?"":",")+s;
     }
    if(m.lingering.empty())m.lingering="unknown";
   }
   if(milli(drain_start,Clock::now())>5000)throw std::runtime_error("build left processes running in its job after 5 s: "+m.lingering);
   Sleep(5);
  }
  m.drain_ms=milli(drain_start,Clock::now());
  m.peak_job_kib=(long long)(x.PeakJobMemoryUsed/1024);m.peak_process_kib=(long long)(x.PeakProcessMemoryUsed/1024);m.processes=(long long)b.TotalProcesses;
#endif
  return m;
 }
 ~BuildJob(){
#ifdef _WIN32
  if(g_build_job==h)g_build_job=nullptr;if(h)CloseHandle(h);
#endif
 }
};
void emit152(const Step&s,U step,const std::string&strategy,const std::string&mode,U position,const std::string&order,const std::string&out,const Result&r,double wall,double patch,const JobMem&jm){
 std::cout<<std::fixed<<std::setprecision(5)
  <<"CRT152_ROW {\"step\":"<<step<<",\"trial\":"<<s.trial<<",\"groups\":"<<s.groups
  <<",\"strategy\":"<<json_string(strategy)<<",\"mode\":"<<json_string(mode)
  <<",\"position\":"<<position<<",\"order\":"<<json_string(order)
  <<",\"identity_ms\":"<<r.compiler_identity_ms<<",\"compile_ms\":"<<r.compilation_ms
  <<",\"cache_check_ms\":"<<r.cache_validation_ms<<",\"link_ms\":"<<r.link_ms
  <<",\"build_wall_ms\":"<<wall<<",\"proof_patch_ms\":"<<patch
  <<",\"job_peak_commit_kib\":"<<jm.peak_job_kib<<",\"job_peak_process_commit_kib\":"<<jm.peak_process_kib<<",\"job_processes\":"<<jm.processes<<",\"job_drain_ms\":"<<jm.drain_ms<<",\"job_lingering\":"<<json_string(jm.lingering)<<",\"launched_peak_kib\":"<<r.max_compiler_peak<<",\"link_launched_peak_kib\":"<<r.link_peak
  <<",\"compiled\":"<<r.compiled<<",\"reused\":"<<r.reused
  <<",\"output\":"<<json_string(out)<<",\"raw\":"<<json_string(s.raw)
  <<",\"root\":"<<json_string(s.root)<<"}"<<std::endl;
}
}
int main(int argc,char**argv){try{
 auto raw=field("--base-raw",argc,argv),state=field("--base-state",argc,argv),plan=field("--steps",argc,argv);
 auto tr=field("--trusted-raw-sha",argc,argv),ts=field("--trusted-source-sha",argc,argv),root=field("--trusted-base-root",argc,argv);
 auto compiler=field("--compiler",argc,argv,"clang++"),dir=field("--cache",argc,argv),verifier=field("--verifier-obj",argc,argv);
 auto sha=field("--trusted-compiler-sha",argc,argv),gate=field("--execution-gate",argc,argv),gate_sha=field("--trusted-gate-sha",argc,argv);
 auto policy=field("--execution-policy",argc,argv),policy_sha=field("--trusted-policy-sha",argc,argv);
 if(raw.empty()||state.empty()||plan.empty()||tr.empty()||ts.empty()||root.empty()||dir.empty()||verifier.empty()||sha.empty()||gate.empty()||gate_sha.empty()||policy.empty()||policy_sha.empty())throw std::runtime_error("missing rooted source or toolchain anchors");
 Session session(raw,state,unhex(tr),unhex(ts),unhex(root));
 Builder rehash(session,compiler,(std::filesystem::path(dir)/"rehash").string(),64,verifier);
 Builder pinned(session,compiler,(std::filesystem::path(dir)/"pinned").string(),64,verifier);
 Builder monitored(session,compiler,(std::filesystem::path(dir)/"monitored").string(),64,verifier);
 if(rehash.compiler_digest!=unhex(sha)||pinned.compiler_digest!=unhex(sha)||monitored.compiler_digest!=unhex(sha))throw std::runtime_error("compiler identity anchor mismatch");
 pinned.start_experimental_pin(policy_pins(policy,unhex(policy_sha),gate,unhex(gate_sha)));
 monitored.start_monitored_execution(gate,unhex(gate_sha),policy,unhex(policy_sha),{});
 auto arm=[&](const std::string&w)->Builder&{return w=="rehash"?rehash:(w=="pinned"?pinned:monitored);};
 auto begin=Clock::now();
 for(const std::string w:{"rehash","pinned","monitored"}){
  Builder&b=arm(w);active_execution_gate.enabled=(w=="monitored");
  auto r=b.build({},(std::filesystem::path(dir)/(w+"_base.exe")).string());
  auto x=b.build_whole((std::filesystem::path(dir)/(w+"_base_whole.exe")).string());b.calibrate(r,x);
 }
 std::cout<<"CRT152_SETUP {\"calibration_wall_ms\":"<<milli(begin,Clock::now())<<"}"<<std::endl;
 const std::array<std::array<const char*,3>,6> orders{{
  {"rehash","pinned","monitored"},{"pinned","monitored","rehash"},{"monitored","rehash","pinned"},
  {"rehash","monitored","pinned"},{"monitored","pinned","rehash"},{"pinned","rehash","monitored"}}};
 auto steps=read_plan152(plan);U step=0;
 for(auto&s:steps){
  const auto indices=changed_indices(s.receipt);
  auto at=Clock::now();U changed=session.apply(s.receipt,unhex(s.root));double patch=milli(at,Clock::now());
  if(changed!=s.groups||indices.size()!=s.groups)throw std::runtime_error("rooted change-count mismatch");
  for(const std::string w:{"rehash","pinned","monitored"})
   if(arm(w).predict(indices,"auto").cache_miss_groups!=s.groups)throw std::runtime_error("unexpected cache population");
  const auto&ord=orders[step%6];
  const std::string order=std::string(ord[0])+">"+ord[1]+">"+ord[2];
  for(auto&mode:{s.first,(s.first=="whole"?std::string("fragment"):std::string("whole"))}){
   U position=0;
   for(const char* c:ord){
    const std::string which(c);Builder&b=arm(which);
    active_execution_gate.enabled=(which=="monitored");
    auto out=(std::filesystem::path(dir)/("crt152_"+std::to_string(step)+"_"+mode+"_"+which+".exe")).string();
    BuildJob job;const auto tick=Clock::now();auto r=(mode=="whole"?b.build_whole(out):b.build(indices,out));double wall=milli(tick,Clock::now());const JobMem jm=job.finish();
    if(mode=="fragment"&&(r.compiled!=s.groups||r.reused!=b.groups.size()-s.groups))throw std::runtime_error("invalid cache-reuse accounting");
    emit152(s,step,which,mode,position++,order,out,r,wall,patch,jm);
   }
  }
  step++;
 }
 active_execution_gate.enabled=false;
 std::cout<<"CRT152_DONE {\"revisions\":"<<step<<",\"builds\":"<<step*6<<",\"final_root\":\""<<hex(session.current)<<"\"}"<<std::endl;
 return 0;
}catch(const std::exception&e){std::cerr<<"CRT152_REJECTED "<<e.what()<<std::endl;return 1;}}
