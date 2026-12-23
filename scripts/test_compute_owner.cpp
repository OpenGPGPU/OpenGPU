// CPU transport peer only. No instruction executes and no DUT is qualified.
#define main compute_owner_driver_entry
#include "compute_owner_driver.cpp"
#undef main
#include <sstream>
#include <future>

using namespace compute_owner;
template<class F> static void rejects(F action) {
  bool rejected=false;try {action();}catch(const std::runtime_error &){rejected=true;}
  require(rejected,"malformed compute owner input was accepted");
}
static ComputeCapture fixture() {
  ComputeCapture c;c.max_cycles=100000;c.hold_cycles=64;c.command_id=17;
  c.discovery=owner_factory_words(compute_owner_factory());
  for(const auto &r:ComputeCapture::transports())c.discovery.push_back(r);
  for(const auto &r:std::vector<Command>{{GPU_REG_ID,0x47550002},
      {GPU_REG_CAPABILITIES,GPU_CAP_UNIFIED_COMMANDS|GPU_CAP_PROTECTED_VM_STATE|GPU_CAP_SHADER_CONFIG_INFO|GPU_CAP_COMPUTE_SCALAR_FPU|GPU_CAP_NATIVE_PIXEL_FORMATS|(128u<<GPU_CAP_FRAGMENT_BATCH_SHIFT)},
      {GPU_REG_BIN_CAPABILITY_PTR,GPU_REG_BIN_CAPABILITIES},{0x320,1048576},{GPU_REG_SHADER_CONFIG,0x02040810}})
    c.discovery.push_back(r);
  c.writable={{0x6000,0x6040}};
  auto write=[&](uint32_t a,uint32_t v){c.trace.push_back({Kind::write,a,v,0});};
  write(GPU_REG_IRQ,GPU_IRQ_ENABLE);
  write(GPU_REG_UCMD_VECTOR_SATP,0x80000003);write(GPU_REG_UCMD_INSTRUCTION_SATP,0x80000003);
  write(GPU_REG_UCMD_OPCODE,GPU_UCMD_OP_INVALIDATE);write(GPU_REG_UCMD_ID,16);
  write(GPU_REG_UCMD_SOURCE,0x5000);write(GPU_REG_UCMD_BYTES,4096);write(GPU_REG_UCMD_SUBMIT,1);
  c.trace.push_back({Kind::poll,GPU_REG_UCMD_STATUS,GPU_UCMD_STATUS_COMPLETION,GPU_UCMD_STATUS_COMPLETION});
  c.trace.push_back({Kind::check,GPU_REG_UCMD_COMPLETION,0x8510,0xffffffffu});
  write(GPU_REG_UCMD_COMPLETION_POP,1);write(GPU_REG_IRQ,3);
  write(GPU_REG_UCMD_VECTOR_SATP,0x80400001);write(GPU_REG_UCMD_INSTRUCTION_SATP,0x80400001);
  write(GPU_REG_UCMD_OPCODE,0);write(GPU_REG_UCMD_ID,17);write(GPU_REG_UCMD_KERNEL_PC,0x1000000);
  write(GPU_REG_UCMD_KERNARG,0x1001000);
  for(unsigned axis=0;axis<3;axis++) {write(GPU_REG_UCMD_GRID_X+4*axis,axis?1:4);write(GPU_REG_UCMD_LOCAL_X+4*axis,axis?1:128);}
  write(GPU_REG_UCMD_FLAGS,0);write(GPU_REG_UCMD_WAIT_EVENT,0);write(GPU_REG_UCMD_SIGNAL_EVENT,0);
  write(GPU_REG_UCMD_SUBMIT,1);c.validate();return c;
}
static std::string encode(const ComputeCapture &c) {
  const bool contexts=!c.empty_contexts.empty();
  std::ostringstream out;out.write(contexts?"OGCMP003":compute_capture_magic(),8);write_le(out,c.max_cycles,8);write_le(out,c.hold_cycles,4);write_le(out,c.command_id,4);
  write_le(out,c.discovery.size(),4);for(const auto &r:c.discovery){write_le(out,r.address,4);write_le(out,r.value,4);}
  write_le(out,c.writable.size(),4);for(const auto &r:c.writable){write_le(out,r.first,8);write_le(out,r.end,8);}
  if(contexts) {
    write_le(out,c.empty_contexts.size(),4);for(const auto &r:c.empty_contexts){write_le(out,r.context,4);write_le(out,r.satp,4);}
  }
  write_le(out,c.trace.size(),4);for(const auto &a:c.trace) {
    write_le(out,uint32_t(a.kind),4);write_le(out,a.address,4);write_le(out,a.value,4);write_le(out,a.mask,4);
  }return out.str();
}
static ComputeRetirement retirement() {
  ComputeRetirement r;r.actions={{Kind::poll,GPU_REG_UCMD_STATUS,GPU_UCMD_STATUS_COMPLETION,GPU_UCMD_STATUS_COMPLETION},
    {Kind::check,GPU_REG_UCMD_COMPLETION,0x8011,0xffffffffu},
    {Kind::check,GPU_REG_UCMD_COMPLETION_BYTES_LO,0,0xffffffffu},
    {Kind::check,GPU_REG_UCMD_COMPLETION_BYTES_HI,0,0xffffffffu},
    {Kind::write,GPU_REG_UCMD_COMPLETION_POP,1,0},{Kind::write,GPU_REG_IRQ,3,0}};r.validate();return r;
}
static std::string encode(const ComputeRetirement &r) {
  std::ostringstream out;out.write("OGCMT001",8);write_le(out,r.actions.size(),4);
  for(const auto &a:r.actions) {write_le(out,uint32_t(a.kind),4);write_le(out,a.address,4);write_le(out,a.value,4);write_le(out,a.mask,4);}
  return out.str();
}
static void put(Memory &m,uint64_t address,uint32_t value) {
  for(unsigned n=0;n<4;n++)m.byte(address+n,value>>(8*n));
}
static Memory memory_fixture() {
  Memory m;m.ranges={{0x1000,0x7000,0}};put(m,0x1010,0x801);put(m,0x2000,0x140f);put(m,0x2004,0x1807);
  put(m,0x3000,7);return m;
}
class ComputePeer:public Simulation {
  Memory &memory;
public:
  unsigned submitted=0,resets=0;
  uint64_t completed_at=0;
  bool wrong_completion=false,nonzero_bytes=false,corrupt_readonly=false,unstable=false,late_write=false,execution_failed=false;
  std::vector<uint32_t> reads;
  ComputePeer(int argc,char **argv,Memory &m):Simulation(argc,argv),memory(m) {}
  void reset() {
    ++resets;Simulation::reset();model->mmio_enabled=true;model->issue_read=false;
    for(const auto &r:fixture().discovery)model->registers[r.address]=r.value;
    model->registers[GPU_REG_UCMD_STATUS]=GPU_UCMD_STATUS_READY;
  }
  template<class Observe> void step(Agent &agent,uint64_t cycle,Observe observe) {
    bool written=false;Command write{};
    Simulation::step(agent,cycle,[&](const auto &m) {
      if(m.io_s_axi_arvalid && m.io_s_axi_arready)reads.push_back(m.io_s_axi_araddr);
      if(m.io_s_axi_awvalid && m.io_s_axi_awready && m.io_s_axi_wvalid && m.io_s_axi_wready) {
        written=true;write={m.io_s_axi_awaddr,m.io_s_axi_wdata};
      }observe(m);
    });
    auto &r=model->registers;
    if(submitted && unstable && cycle==completed_at+40)r[GPU_REG_UCMD_COMPLETION_BYTES_HI]^=1;
    if(!written)return;
    if(write.address==GPU_REG_UCMD_SUBMIT) {
      r[GPU_REG_UCMD_STATUS]=GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY;
      r[GPU_REG_UCMD_COMPLETION]=0x8000u|(r[GPU_REG_UCMD_OPCODE]<<8)|r[GPU_REG_UCMD_ID];
      if(r[GPU_REG_UCMD_OPCODE]==GPU_UCMD_OP_KERNEL) {
        ++submitted;completed_at=cycle;model->io_m_irq=1;r[GPU_REG_IRQ]=GPU_IRQ_ENABLE|GPU_IRQ_PENDING;
        if(execution_failed)r[GPU_REG_UCMD_COMPLETION]=(GPU_UCMD_KERNEL_EXECUTION_FAILED<<11)|r[GPU_REG_UCMD_ID];
        if(wrong_completion)r[GPU_REG_UCMD_COMPLETION]^=1;
        if(nonzero_bytes)r[GPU_REG_UCMD_COMPLETION_BYTES_LO]=4;
        if(!execution_failed)memory.byte(corrupt_readonly?0x5000:0x6000,0x55); // CPU-only protocol peer.
      }
    }else if(write.address==GPU_REG_UCMD_COMPLETION_POP) {
      // A forbidden post-held mutation must follow the actual retirement
      // boundary, independently of how many MMIO reads preceded it.
      if(submitted && late_write)memory.byte(0x6000,0xee);
      r[GPU_REG_UCMD_STATUS]=GPU_UCMD_STATUS_READY;r[GPU_REG_UCMD_COMPLETION]=0;model->io_m_irq=0;
    }else if(write.address==GPU_REG_IRQ)r[GPU_REG_IRQ]=write.value&1u;
  }
};
// Model the real prefix IRQ surviving a polled POP while the final kernel is
// still executing. This peer supplies no shader execution evidence.
class StickyPrefixPeer:public ComputePeer {
  uint64_t available_at=0;
  uint32_t completion=0,bytes=0;
public:
  using ComputePeer::ComputePeer;
  template<class Observe> void step(Agent &agent,uint64_t cycle,Observe observe) {
    ComputePeer::step(agent,cycle,observe);
    if(!submitted)return;
    auto &r=model->registers;
    if(!available_at) {
      available_at=cycle+96;completion=r[GPU_REG_UCMD_COMPLETION];
      bytes=r[GPU_REG_UCMD_COMPLETION_BYTES_LO];
    }
    if(cycle<available_at) {
      r[GPU_REG_UCMD_STATUS]=GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_VM_BUSY;
      r[GPU_REG_UCMD_COMPLETION]=0x8510;r[GPU_REG_UCMD_COMPLETION_BYTES_LO]=64;
    }else if(cycle==available_at) {
      r[GPU_REG_UCMD_STATUS]=GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY;
      r[GPU_REG_UCMD_COMPLETION]=completion;r[GPU_REG_UCMD_COMPLETION_BYTES_LO]=bytes;
    }
  }
};
static void deadline_checks() {
  require(compute_response_timeout(nullptr)==std::chrono::seconds(300),"changed standalone compute timeout default");
  for(const auto &item:std::vector<std::pair<const char *,unsigned>>{
      {"1",1},{"0001",1},{"3600",3600},{"604800",604800}})
    require(compute_response_timeout(item.first)==std::chrono::seconds(item.second),"lost compute phase timeout");
  for(const char *value:{"","0","604801","99999999999999999999999999999","-1","+1"," 1","1 ","1x","1.0"})
    rejects([&]{compute_response_timeout(value);});
  const char *inherited=std::getenv("OPENGPU_COMPUTE_HOST_TIMEOUT");
  const bool had_value=inherited;const std::string saved=inherited?inherited:"";
  require(!setenv("OPENGPU_COMPUTE_HOST_TIMEOUT","3600",1),"cannot configure compute timeout test");
  require(compute_response_timeout()==std::chrono::hours(1),"executor ignored the actual producer timeout environment");
  require(!setenv("OPENGPU_COMPUTE_HOST_TIMEOUT","0",1),"cannot configure rejected timeout");
  std::string program="compute-owner",mode="--probe-profile";
  std::string profile=(std::filesystem::path(std::getenv("TMPDIR"))/"rejected-timeout-profile.json").string();
  char *arguments[]={program.data(),mode.data(),profile.data()};
  std::ostringstream error;auto *previous=std::cerr.rdbuf(error.rdbuf());
  const auto status=compute_owner_driver_entry(3,arguments);std::cerr.rdbuf(previous);
  require(status==1 && error.str().find("timeout")!=std::string::npos && !std::filesystem::exists(profile),
    "malformed timeout reached the DUT profile/reset phase");
  if(had_value)require(!setenv("OPENGPU_COMPUTE_HOST_TIMEOUT",saved.c_str(),1),"cannot restore compute timeout");
  else require(!unsetenv("OPENGPU_COMPUTE_HOST_TIMEOUT"),"cannot restore absent compute timeout");
}
static void parser_checks() {
  const auto c=fixture();const auto wire=encode(c);std::istringstream input(wire);
  require(ComputeCapture::read(input).discovery.size()==c.discovery.size(),"lost complete compute profile");
  for(unsigned n=0;n<owner_factory_words(compute_owner_factory()).size();n++) {
    auto bad=c;bad.discovery[n].value^=1;rejects([&]{bad.validate();});
  }
  auto wrong_factory=c;wrong_factory.discovery[2].value^=1u<<18;
  rejects([&]{wrong_factory.validate();});
  auto mutate=[&](uint32_t address,uint32_t value) {
    auto bad=c;bool found=false;
    for(auto &a:bad.trace)if(a.kind==Kind::write && a.address==address){a.value=value;found=true;}
    require(found,"missing test mutation target");rejects([&]{bad.validate();});
  };
  for(const auto &r:ComputeCapture::transports()) {
    auto bad=c;for(auto &w:bad.discovery)if(w.address==r.address)w.value^=1;rejects([&]{bad.validate();});
  }
  for(uint32_t batch:{0u,64u,127u,255u}) {
    auto bad=c;for(auto &w:bad.discovery)if(w.address==GPU_REG_CAPABILITIES)
      w.value=(w.value&~GPU_CAP_FRAGMENT_BATCH_MASK)|(batch<<GPU_CAP_FRAGMENT_BATCH_SHIFT);
    rejects([&]{bad.validate();});
  }
  for(uint32_t flag:{GPU_CAP_UNIFIED_COMMANDS,GPU_CAP_PROTECTED_VM_STATE,GPU_CAP_COMPUTE_SCALAR_FPU,
                     GPU_CAP_SHADER_CONFIG_INFO,GPU_CAP_NATIVE_PIXEL_FORMATS}) {
    auto bad=c;for(auto &w:bad.discovery)if(w.address==GPU_REG_CAPABILITIES)w.value&=~flag;
    rejects([&]{bad.validate();});
  }
  for(uint32_t shader:{0x02000810u,0x02010810u,0x02030810u,0x04040810u}) {
    auto bad=c;bad.discovery.back().value=shader;rejects([&]{bad.validate();});
  }
  for(uint32_t shader:{0x02020810u,0x02100810u}) {
    auto valid=c;valid.discovery.back().value=shader;valid.validate();
    std::istringstream raw(encode(valid));
    require(ComputeCapture::read(raw).discovery.back().value==shader,"capture changed a legal raw bank count");
  }
  auto bad=c;bad.discovery.pop_back();rejects([&]{bad.validate();});
  bad=c;bad.discovery.back()=bad.discovery.front();rejects([&]{bad.validate();});
  bad=c;bad.discovery[2].value=0x7fff;rejects([&]{bad.validate();});
  bad=c;bad.writable.push_back({0x6008,0x6100});rejects([&]{bad.validate();});
  bad=c;bad.trace.push_back({Kind::write,GPU_REG_IRQ,3,0});rejects([&]{bad.validate();});
  bad=c;bad.trace.insert(bad.trace.begin(),{Kind::write,GPU_REG_UCMD_RESET,1,0});rejects([&]{bad.validate();});
  bad=c;bad.trace.insert(bad.trace.begin(),{Kind::check,0x180,0,0xffffffffu});rejects([&]{bad.validate();});
  mutate(GPU_REG_UCMD_OPCODE,GPU_UCMD_OP_NATIVE_BINNED_RENDER);mutate(GPU_REG_UCMD_KERNEL_PC,3);
  mutate(GPU_REG_UCMD_GRID_X,0);mutate(GPU_REG_UCMD_LOCAL_Y,2);mutate(GPU_REG_UCMD_FLAGS,1);
  mutate(GPU_REG_UCMD_VECTOR_SATP,0);mutate(GPU_REG_UCMD_INSTRUCTION_SATP,0x80000001);
  for(size_t size:{size_t(0),size_t(8),wire.size()-1}) {
    std::istringstream short_input(wire.substr(0,size));rejects([&]{ComputeCapture::read(short_input);});
  }
  std::istringstream extra(wire+"x");rejects([&]{ComputeCapture::read(extra);});
  auto native_wire=wire;native_wire.replace(0,8,"OGCAP001");std::istringstream wrong(native_wire);
  rejects([&]{ComputeCapture::read(wrong);});
  auto other_wire=wire;other_wire.replace(0,8,std::string(compute_capture_magic())=="OGCMP001"?"OGCMP002":"OGCMP001");
  std::istringstream other_capture(other_wire);rejects([&]{ComputeCapture::read(other_capture);});
  const auto r=retirement();const auto rw=encode(r);std::istringstream rin(rw);ComputeRetirement::read(rin);
  for(unsigned n=0;n<r.actions.size();n++) {auto invalid=r;invalid.actions.erase(invalid.actions.begin()+n);
    if(n!=5)rejects([&]{invalid.validate();});}
  auto invalid=r;invalid.actions.insert(invalid.actions.begin()+1,{Kind::check,0x180,0,0xffffffffu});
  rejects([&]{invalid.validate();});invalid=r;invalid.actions.push_back(r.actions[1]);rejects([&]{invalid.validate();});
  invalid=r;invalid.actions.push_back(r.actions[4]);rejects([&]{invalid.validate();});
  auto native_retirement=rw;native_retirement.replace(0,8,"OGRTR001");std::istringstream wrong_retire(native_retirement);
  rejects([&]{ComputeRetirement::read(wrong_retire);});
}
static ComputeResetTrace reset_trace_fixture(ResetPhase phase) {
  ComputeResetTrace r;r.command_id=17;
  if(phase==ResetPhase::request)r.actions={{Kind::write,GPU_REG_IRQ,0,0},
    {Kind::poll,GPU_REG_UCMD_STATUS,GPU_UCMD_STATUS_VM_BUSY,63},
    {Kind::write,GPU_REG_UCMD_RESET,GPU_UCMD_RESET_REQUEST,0}};
  else if(phase==ResetPhase::tail)r.actions={{Kind::write,GPU_REG_IRQ,GPU_IRQ_ENABLE,0}};
  else r.actions={{Kind::check,GPU_REG_STATUS,0,0xffffffffu},
    {Kind::check,GPU_REG_IRQ,3,0xffffffffu},{Kind::write,GPU_REG_IRQ,3,0},{Kind::write,GPU_REG_IRQ,1,0},
    {Kind::poll,GPU_REG_UCMD_STATUS,GPU_UCMD_STATUS_READY,63},
    {Kind::poll,GPU_REG_UCMD_STATUS,GPU_UCMD_STATUS_READY,63}};
  return r;
}
static std::string reset_trace_wire(const ComputeResetTrace &r,ResetPhase phase) {
  std::ostringstream out;out.write(phase==ResetPhase::request?"OGCRQ001":phase==ResetPhase::tail?"OGCRL001":"OGCRV001",8);
  write_le(out,r.command_id,4);write_le(out,r.actions.size(),4);
  for(const auto &a:r.actions)for(uint32_t v:{uint32_t(a.kind),a.address,a.value,a.mask})write_le(out,v,4);
  return out.str();
}
static void reset_memory_checks() {
  const auto original=memory_fixture();auto result=original;result.byte(0x6000,0x55);
  verify_reset_readonly(original,result,{{0x6000,0x6040}},"admitted kernel");
  for(bool metadata:{false,true}) {
    auto changed=result;changed.byte(metadata?0x5000:0x6000,0xee);
    bool rejected=false;
    try {verify_reset_readonly(result,changed,{},"after ACK");}
    catch(const std::runtime_error &e) {
      const std::string text=e.what();
      rejected=text.find("after ACK")!=std::string::npos &&
        text.find(metadata?"physical=0x5000":"physical=0x6000")!=std::string::npos;
    }
    require(rejected,"reset ACK diagnostics lost phase or allowed a late writable/metadata byte");
  }
  rejects([&]{verify_reset_readonly(original,result,{},"cold source hold");});
}
static void reset_parser_checks() {
  for(auto phase:{ResetPhase::request,ResetPhase::tail,ResetPhase::retire}) {
    const auto good=reset_trace_fixture(phase);good.validate(phase,17);
    auto wire=reset_trace_wire(good,phase);std::istringstream input(wire);ComputeResetTrace::read(input,phase,17);
    for(size_t n=0;n<good.actions.size();n++) {
      auto bad=good;bad.actions.erase(bad.actions.begin()+n);rejects([&]{bad.validate(phase,17);});
      bad=good;bad.actions[n].address=GPU_REG_UCMD_COMPLETION_POP;rejects([&]{bad.validate(phase,17);});
      bad=good;bad.actions[n].mask^=1;rejects([&]{bad.validate(phase,17);});
      bad=good;bad.actions[n].value|=0x80000000u;rejects([&]{bad.validate(phase,17);});
      bad=good;bad.actions[n].kind=Kind::pte_clear;rejects([&]{bad.validate(phase,17);});
    }
    auto bad=good;bad.command_id=18;rejects([&]{bad.validate(phase,17);});
    bad=good;bad.actions.push_back(good.actions.front());rejects([&]{bad.validate(phase,17);});
    for(auto broken:{wire.substr(0,7),wire.substr(0,wire.size()-1),wire+"x",std::string("OGCMT001")+wire.substr(8)}) {
      std::istringstream in(broken);rejects([&]{ComputeResetTrace::read(in,phase,17);});
    }
  }
  {
    std::ostringstream out;out.write("OGCRP002",8);write_le(out,1,4);
    for(uint64_t address:{0x5000,0x6000,0x7fe0,0x8000})write_le(out,address,8);
    const auto wire=out.str();
    std::istringstream in(wire);
    const auto plan=ComputeResetPlan::read(in,ResponseChannel::read);
    require(plan.prior_writes.size()==1 && plan.prior_writes[0].first==0x7fe0 &&
      plan.prior_writes[0].end==0x8000,"combined read hold lost its exact pre-hold counter window");
    std::istringstream wrong_channel(wire);rejects([&]{ComputeResetPlan::read(wrong_channel,ResponseChannel::write);});
    for(unsigned offset:{28u,36u}) {
      auto wrong=wire;wrong[offset]^=1;
      std::istringstream changed(wrong);rejects([&]{ComputeResetPlan::read(changed,ResponseChannel::read);});
    }
  }
  for(auto channel:{ResponseChannel::read,ResponseChannel::write}) {
    std::ostringstream out;out.write("OGCRP001",8);write_le(out,channel==ResponseChannel::read?1:2,4);
    write_le(out,0x5000,8);write_le(out,0x6000,8);const auto good=out.str();
    std::istringstream input(good);const auto p=ComputeResetPlan::read(input,channel);
    require(p.first==0x5000 && p.end==0x6000 && p.channel==channel,"reset plan replaced original source interval");
    for(auto bad:{good.substr(0,7),good.substr(0,good.size()-1),good+"x"}) {
      std::istringstream in(bad);rejects([&]{ComputeResetPlan::read(in,channel);});
    }
    std::istringstream other(good);rejects([&]{ComputeResetPlan::read(other,
      channel==ResponseChannel::read?ResponseChannel::write:ResponseChannel::read);});
    for(unsigned offset:{12u,20u}) {
      auto bad=good;bad[offset]=1;std::istringstream in(bad);rejects([&]{ComputeResetPlan::read(in,channel);});
    }
    for(unsigned phase=0;phase<4;phase++) {
      ComputeResetResult r;r.command=17;r.status=phase==0?33:phase==1?41:1;
      r.irq=phase==0 || phase==2?3:phase==1?2:1;r.pin=phase==0 || phase==2;r.drained=phase>=2;
      r.cycles=100+20*phase;r.read_holds=channel==ResponseChannel::read?5:0;r.write_holds=channel==ResponseChannel::write?5:0;
      const char *names[]={"held","busy","ack","retired"};
      const auto path=std::filesystem::path(std::getenv("TMPDIR"))/
        (std::string("reset-")+(channel==ResponseChannel::read?"read-":"write-")+names[phase]+".json");
      atomic_json(path,[&](auto &stream){compute_reset_json(stream,r,names[phase],channel);});
    }
  }
}
static void profile_checks(int argc,char **argv) {
  auto memory=memory_fixture();ComputePeer sim(argc,argv,memory);sim.reset();
  Agent agent(memory);ReplayBus<ComputePeer> bus(sim,agent,100000);
  const auto profile=probe_profile(sim,agent,bus,true,compute_owner_factory());
  require(!sim.submitted && profile.words.size()==owner_factory_words(compute_owner_factory()).size() && profile.registers.size()==10,
    "compute profile probe submitted work or lost actual observations");
  require(std::vector<uint32_t>(sim.reads.begin(),sim.reads.begin()+5)==
    std::vector<uint32_t>({GPU_REG_ID,GPU_REG_CAPABILITIES,0x360,0x364,0x368}),
    "compute probe read dependent windows before factory presence");
  const auto selected=owner_factory_words(compute_owner_factory());
  const auto frozen=owner_factory_words(OwnerFactory::v1),legacy=Capture::profile();
  require(frozen.size()==96 && legacy.size()==frozen.size(),"frozen v1 table changed");
  for(size_t n=0;n<frozen.size();++n)require(frozen[n].address==legacy[n].address &&
    frozen[n].value==legacy[n].value,"frozen v1 table changed");
  for(const auto other:{OwnerFactory::v1,OwnerFactory::compute_stage,
      OwnerFactory::geometry_compute,OwnerFactory::geometry_compute_sample,OwnerFactory::image_float_stage}) {
    if(other==compute_owner_factory())continue;
    auto wrong=fixture();wrong.discovery=owner_factory_words(other);
    for(const auto &r:ComputeCapture::transports())wrong.discovery.push_back(r);
    for(size_t n=fixture().discovery.size()-5;n<fixture().discovery.size();++n)
      wrong.discovery.push_back(fixture().discovery[n]);
    rejects([&]{wrong.validate();});
  }
  // Python consumes this actual CPU MMIO peer observation through the same
  // strict profile parser used by the live controller. No GPU executes here.
  atomic_json(std::filesystem::path(std::getenv("TMPDIR"))/"profile.json",
    [&](auto &out){profile_json(out,profile,true);});
  for(unsigned n=0;n<selected.size();n++) {
    auto m=memory_fixture();ComputePeer peer(argc,argv,m);peer.reset();
    peer.model->registers[selected[n].address]^=1;
    Agent a(m);ReplayBus<ComputePeer> b(peer,a,100000);
    rejects([&]{probe_profile(peer,a,b,true,compute_owner_factory());});
    require(!peer.submitted,"wrong factory profile submitted a kernel");
  }
  auto m=memory_fixture();ComputePeer peer(argc,argv,m);peer.reset();
  peer.model->registers[0x368]^=1u<<18;Agent a(m);ReplayBus<ComputePeer> b(peer,a,100000);
  rejects([&]{probe_profile(peer,a,b,true,compute_owner_factory());});
  require(!peer.submitted && peer.reads==std::vector<uint32_t>({GPU_REG_ID,GPU_REG_CAPABILITIES,0x360,0x364,0x368}),
    "opposite factory was accepted or probed dependent windows");
}
static void empty_context_checks() {
  auto memory=memory_fixture();memory.ranges.push_back({0x7000,0x8000,0});
  auto capture=fixture();capture.empty_contexts={{2,0x80800007}};
  PtePages pte;capture.observe_contexts(memory,pte);
  require(pte.empty_roots.size()==1 && !pte.pages.count(0x7000) && !pte.satps.count(0x80800007),
    "empty context acquired active PTE/SATP authority");
  Cleanup flush;flush.actions={{Kind::write,GPU_REG_UCMD_VECTOR_SATP,0x80000003,0},
    {Kind::write,GPU_REG_UCMD_INSTRUCTION_SATP,0x80000003,0},
    {Kind::write,GPU_REG_UCMD_TLB_FLUSH,GPU_TLB_FLUSH_ASID|(2u<<GPU_TLB_FLUSH_ASID_SHIFT),0}};
  pte.validate_scope(flush);
  auto bad=flush;bad.actions.back().value=GPU_TLB_FLUSH_ASID|(3u<<GPU_TLB_FLUSH_ASID_SHIFT);
  rejects([&]{pte.validate_scope(bad);});
  bad=flush;bad.actions.insert(bad.actions.begin(),{Kind::pte_clear,0x2000,0,0x140f});
  rejects([&]{pte.validate_scope(bad);});
  bad=flush;bad.actions[0].value=bad.actions[1].value=0x80800007;
  rejects([&]{pte.validate_scope(bad);});
  rejects([&]{pte.clear(memory,{Kind::pte_clear,0x7000,0,1});});
  for(uint32_t satp:{0x80800007u,0x80400007u,0x80c00003u,0x80c00009u})
    rejects([&]{pte.observe_empty(memory,satp);});
  auto nonempty=memory;put(nonempty,0x7ffc,1);
  rejects([&]{PtePages p;capture.observe_contexts(nonempty,p);});
  auto aliased=capture;aliased.writable.push_back({0x7000,0x7004});
  rejects([&]{PtePages p;aliased.observe_contexts(memory,p);});
  const auto wire=encode(capture);
  if(owner_factory_has_sample(compute_owner_factory())) {
    std::istringstream in(wire);const auto decoded=ComputeCapture::read(in);
    require(decoded.empty_contexts.size()==1,"complete compute parser dropped original inactive context");
    PtePages p;decoded.observe_contexts(memory,p);
  }else rejects([&]{std::istringstream in(wire);ComputeCapture::read(in);});
}
static void execution_checks(int argc,char **argv) {
  const auto c=fixture();auto memory=memory_fixture();ComputePeer sim(argc,argv,memory);sim.reset();
  Agent agent(memory);ReplayBus<ComputePeer> bus(sim,agent,100000);PtePages pte;pte.observe_tables(memory,c.trace);
  require(pte.required_revocations.size()==2,"compute lost original code/data PTEs");
  auto held=hold_compute(sim,agent,bus,memory,c);
  require(sim.resets==1 && sim.submitted==1 && memory.byte(0x6000)==0x55,"CPU control peer lost output or reset count");
  std::ostringstream json;compute_json(json,held.result,c.command_id);
  require(json.str().find("opengpu-compute-owner-held-v1")!=std::string::npos &&
    json.str().find("\"processedBytes\":0")!=std::string::npos && json.str().find("gnx")==std::string::npos,
    "compute receipt borrowed native fields");
  const auto result=retire_compute(sim,agent,bus,memory,held,retirement());
  require(result.retired_status==GPU_UCMD_STATUS_READY && result.retired_irq==GPU_IRQ_ENABLE && !result.retired_pin,
    "compute retirement lost raw observations");
  require(std::none_of(sim.reads.begin(),sim.reads.end(),[](auto address){return address>=0x180 && address<0x1b0;}),
    "compute executor read native GNX");
  for(auto failure:{ImageFailure::none,ImageFailure::source_read,ImageFailure::permission}) {
    // CPU receipt/guard only: the failed peer runs no shader and emits no AXI fault.
    auto m=memory_fixture();const auto original=m;ComputePeer peer(argc,argv,m);peer.reset();peer.execution_failed=true;
    Agent a(m);ReplayBus<ComputePeer> b(peer,a,100000);
    if(failure==ImageFailure::permission) {
      auto h=hold_compute(peer,a,b,m,c,failure);
      rejects([&]{retire_compute(peer,a,b,m,h,retirement());});
      auto failed_retirement=retirement();
      failed_retirement.actions[1].value=(GPU_UCMD_KERNEL_EXECUTION_FAILED<<11)|c.command_id;
      retire_compute(peer,a,b,m,h,failed_retirement);
    }else rejects([&]{hold_compute(peer,a,b,m,c,failure);});
    verify_readonly(original,m,{});
    require(!a.traffic.read_faults && !a.traffic.write_faults && !a.injected_read_faults(),
      "permission CPU receipt invented physical errors");
  }
  {
    // A permission failure leaves real read traffic, but no physical error.
    // Only an explicit exact retained-traffic baseline admits healthy reuse.
    auto m=memory_fixture();ComputePeer peer(argc,argv,m);peer.reset();Agent a(m);
    native_frame::Requests request;request.arvalid=true;request.araddr=0x5000;
    a.observe(0,request,a.drive(0));request={};request.rready=true;a.observe(3,request,a.drive(3));
    require(a.drained() && a.traffic.reads && !a.traffic.read_faults,"wrong CPU error-free read history");
    const auto before=a.traffic;ReplayBus<ComputePeer> b(peer,a,100000);
    rejects([&]{hold_compute(peer,a,b,m,c);});
    auto bad=before;++bad.read_beats;
    rejects([&]{hold_compute(peer,a,b,m,c,ImageFailure::none,0,&bad);});
    require(!peer.submitted,"mismatched error-free traffic submitted a command");
    auto h=hold_compute(peer,a,b,m,c,ImageFailure::none,0,&before);retire_compute(peer,a,b,m,h,retirement());
    require(peer.resets==1 && !a.traffic.read_faults,"error-free CPU recovery reset its peer");
  }
  {
    // CPU transport guard only: obtain real AXI-service error history, then
    // verify that only the explicit matching baseline permits a healthy peer.
    auto m=memory_fixture();ComputePeer peer(argc,argv,m);peer.reset();Agent a(m);
    a.arm_read_faults(0x5000,0x5040);
    native_frame::Requests request;request.arvalid=true;request.araddr=0x5000;
    a.observe(0,request,a.drive(0));request={};request.rready=true;
    a.observe(3,request,a.drive(3));a.disarm_read_faults();
    require(a.drained() && a.traffic.read_faults==1 && a.injected_read_faults()==1,"lost CPU AXI fault history");
    ReplayBus<ComputePeer> b(peer,a,100000);
    rejects([&]{probe_profile(peer,a,b,true,compute_owner_factory());});
    auto wrong_history=a.traffic;++wrong_history.reads;
    rejects([&]{probe_profile(peer,a,b,true,compute_owner_factory(),&wrong_history);});
    rejects([&]{hold_compute(peer,a,b,m,c);});
    rejects([&]{hold_compute(peer,a,b,m,c,ImageFailure::none,2);});
    require(!peer.submitted,"wrong fault baseline submitted an original command");
    auto h=hold_compute(peer,a,b,m,c,ImageFailure::none,1);
    retire_compute(peer,a,b,m,h,retirement());
    require(peer.resets==1 && a.traffic.read_faults==1 && a.injected_read_faults()==1,
      "healthy CPU transport reset its peer or cleared physical fault history");
  }
  for(unsigned scenario=0;scenario<3;scenario++) {
    auto m=memory_fixture();StickyPrefixPeer peer(argc,argv,m);peer.reset();
    Agent a(m);ReplayBus<StickyPrefixPeer> b(peer,a,100000);
    peer.wrong_completion=scenario==1;peer.nonzero_bytes=scenario==2;
    auto run=[&] {
      auto h=hold_compute(peer,a,b,m,c);
      require(h.result.completion==0x8011 && !h.result.processed_bytes,
        "sticky prefix IRQ exposed a stale completion window");
      retire_compute(peer,a,b,m,h,retirement());
    };
    if(scenario)rejects(run);else run();
  }
  for(unsigned scenario=0;scenario<6;scenario++) {
    auto m=memory_fixture();ComputePeer peer(argc,argv,m);peer.reset();Agent a(m);ReplayBus<ComputePeer> b(peer,a,100000);
    peer.wrong_completion=scenario==0;peer.nonzero_bytes=scenario==1;peer.corrupt_readonly=scenario==2;
    peer.unstable=scenario==3;peer.late_write=scenario==4;
    if(scenario==5)peer.model->registers[0x494]^=1;
    rejects([&]{auto h=hold_compute(peer,a,b,m,c);retire_compute(peer,a,b,m,h,retirement());});
    if(scenario==5)require(!peer.submitted,"bad compute transport executed a kernel");
  }
}
static void phase_deadline_checks(int argc,char **argv) {
  for(unsigned scenario=0;scenario<7;scenario++) {
    const auto session=std::filesystem::path(std::getenv("TMPDIR"))/("compute-timeout-"+std::to_string(scenario));
    require(std::filesystem::create_directory(session),"cannot create compute deadline session");
    const auto output=session/"output";std::filesystem::create_directory(output);
    const auto timeout=std::chrono::milliseconds(20);
    rejects([&]{wait_input(session/"record-0.capture",session,timeout);});
    if(scenario)atomic_json(session/"record-0.retire",[&](auto &out) {
      if(scenario==1){out.write("OGCMT001",8);write_le(out,1,4);}else out<<encode(retirement());
    });
    if(scenario>=3)atomic_json(session/"cleanup.begin",[&](auto &out) {
      out.write("OGCLB001",8);if(scenario!=3)write_le(out,1,4);
    });
    if(scenario==5)atomic_json(session/"cleanup-0.trace",[](auto &out) {
      out.write("OGCLN001",8);write_le(out,1,4);
    });
    if(scenario==6)atomic_json(session/"cleanup.done",[](auto &out){out.write("OGCLD001",8);});
    auto memory=memory_fixture();ComputePeer sim(argc,argv,memory);sim.reset();
    Agent agent(memory);ReplayBus<ComputePeer> bus(sim,agent,100000);
    rejects([&]{active_compute(sim,agent,bus,memory,fixture(),output,session,timeout);});
    require(!std::filesystem::exists(session/"cleanup.json") && sim.resets==1 &&
      memory.byte(0x6000)==0x55 && PtePages::word(memory,0x2000)==0x140f && PtePages::word(memory,0x2004)==0x1807,
      "missing/truncated IPC authorized cleanup, replaced RAM or reset the compute owner");
    std::filesystem::remove_all(session);
  }
}
static void active_protocol(int argc,char **argv) {
  auto memory=memory_fixture();const auto capture=fixture();ComputePeer sim(argc,argv,memory);sim.reset();
  Agent agent(memory);ReplayBus<ComputePeer> bus(sim,agent,100000);
  const auto session=std::filesystem::path(std::getenv("TMPDIR"))/"compute-active";
  require(std::filesystem::create_directory(session),"cannot create compute CPU session");
  const auto output=session/"output";std::filesystem::create_directory(output);
  const auto timeout=std::chrono::seconds(5);
  auto producer=std::async(std::launch::async,[&] {
    wait_input(session/"record-0.held.json",session,timeout);
    atomic_json(session/"record-0.retire",[&](auto &out){out<<encode(retirement());});
    wait_input(session/"record-0.retired.json",session,timeout);
    const auto returned=Memory::read((output/"record-0.memory").string());
    require(returned.byte(0x6000)==0x55,"CPU protocol export lost the original output");
    atomic_json(session/"cleanup.begin",[](auto &out){out.write("OGCLB001",8);write_le(out,1,4);});
    for(unsigned n=0;n<3;n++) {
      Cleanup c;
      if(!n)c.actions={{Kind::pte_clear,0x2000,0,0x140f},{Kind::pte_clear,0x2004,0,0x1807},
        {Kind::write,GPU_REG_UCMD_TLB_FLUSH,GPU_TLB_FLUSH_ASID|8u,0}};
      else c.actions={{Kind::write,GPU_REG_UCMD_VECTOR_SATP,n==1?0x80000003u:0u,0},
        {Kind::write,GPU_REG_UCMD_INSTRUCTION_SATP,n==1?0x80000003u:0u,0},
        {Kind::write,GPU_REG_UCMD_TLB_FLUSH,n==1?(GPU_TLB_FLUSH_ASID|8u):GPU_TLB_FLUSH_FULL,0}};
      c.validate();const auto stem="cleanup-"+std::to_string(n);
      atomic_json(session/(stem+".trace"),[&](auto &out) {
        out.write("OGCLN001",8);write_le(out,c.actions.size(),4);
        for(const auto &a:c.actions) {write_le(out,uint32_t(a.kind),4);write_le(out,a.address,4);write_le(out,a.value,4);write_le(out,a.mask,4);}
      });
      wait_input(session/(stem+".observed"),session,timeout);
      std::ifstream ack(session/(stem+".observed"),std::ios::binary);magic(ack,"OGCLA001");
      require(read_le(ack,4)==n && read_le(ack,4)==GPU_UCMD_STATUS_READY && read_le(ack,4)==GPU_IRQ_ENABLE &&
        !read_le(ack,4) && read_le(ack,4)==1 && ack.peek()==EOF,"compute cleanup lost actual ACK fields");
    }
    atomic_json(session/"cleanup.done",[](auto &out){out.write("OGCLD001",8);write_le(out,3,4);});
  });
  try {active_compute(sim,agent,bus,memory,capture,output,session,timeout);producer.get();}
  catch(...) {if(producer.valid())producer.get();std::filesystem::remove_all(session);throw;}
  std::ifstream final(session/"cleanup.json");std::string json((std::istreambuf_iterator<char>(final)),{});
  require(json.find("\"contextCleanupObserved\":true")!=std::string::npos &&
    json.find("\"records\":1")!=std::string::npos && sim.resets==1 && sim.submitted==1 &&
    memory.byte(0x6000)==0x55 && !PtePages::word(memory,0x2000) && !PtePages::word(memory,0x2004),
    "compute cleanup lost context, retained PTEs or replaced output RAM");
  std::filesystem::remove_all(session);
}
int main(int argc,char **argv) {
  if(argc==3 && (std::string(argv[1])=="--reset-transport" || std::string(argv[1])=="--watchdog-transport")) {
    const bool watchdog=std::string(argv[1])=="--watchdog-transport";
    const std::filesystem::path directory=argv[2];const auto capture=ComputeCapture::read((directory/"record-0.capture").string());
    const auto phase=watchdog?ResetPhase::compute_watchdog_request:ResetPhase::request;
    auto request=ComputeResetTrace::read(directory/"record-0.reset.request",phase,capture.command_id);
    const auto other=watchdog?ResetPhase::request:ResetPhase::compute_watchdog_request;
    rejects([&]{request.validate(other,capture.command_id);});
    request.actions.push_back({Kind::write,GPU_REG_UCMD_COMPLETION_POP,1,0});
    rejects([&]{request.validate(phase,capture.command_id);});
    ComputeResetTrace::read(directory/"record-0.reset.tail",ResetPhase::tail,capture.command_id);
    ComputeResetTrace::read(directory/"record-0.reset.retire",ResetPhase::retire,capture.command_id);return 0;
  }
  if(argc==3) {const auto m=Memory::read(argv[1]);const auto c=ComputeCapture::read(argv[2]);
    verify_readonly(m,m,c.writable);PtePages p;c.observe_contexts(m,p);return 0;}
  deadline_checks();parser_checks();reset_memory_checks();reset_parser_checks();profile_checks(argc,argv);empty_context_checks();execution_checks(argc,argv);phase_deadline_checks(argc,argv);active_protocol(argc,argv);
  std::cout<<"compute owner CPU protocol/guard checks: PASS\n";
}
