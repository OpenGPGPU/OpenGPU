#pragma once
// Replay only actual production-owner captures. No shader, descriptor, VA or
// output byte is generated here. An independent image oracle remains required.
#include "owner_factory.hpp"
#include "native_execution_progress.hpp"
#include "native_host_simulation.hpp"
#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <thread>
#include <utility>

#ifdef OPENGPU_FLASHSIM_NATIVE
static_assert(GpuHostSystemAxiDut::assertion_count > 0,"assertion-free owner replay DUT");
#ifdef OPENGPU_EXPECTED_ASSERTIONS
static_assert(GpuHostSystemAxiDut::assertion_count == OPENGPU_EXPECTED_ASSERTIONS,"wrong owner replay assertion model");
#endif
#endif

namespace native_owner {
template<class Sim> class ReplayBus {
  static constexpr unsigned control_response_limit=1024;
  Sim &sim;
  Agent &agent;
  uint64_t limit;
  native_frame::ExecutionProgress *progress=nullptr;
  uint64_t progress_origin=0;
  void check_response(uint32_t response,const char *operation,uint32_t address,uint32_t value,
      uint32_t expected=0) const {
    if(response==expected)return;
    std::ostringstream message;
    message<<"captured MMIO "<<operation<<" fault: address=0x"<<std::hex<<address
      <<" value=0x"<<value<<" response=0x"<<response;
    if(expected)message<<" expected=0x"<<expected;
    message<<std::dec<<" cycles="<<cycles;
    throw std::runtime_error(message.str());
  }
public:
  uint64_t cycles=0;
  ReplayBus(Sim &s,Agent &a,uint64_t maximum):sim(s),agent(a),limit(maximum) {}
  void begin_record(uint64_t maximum) {
    require(maximum && maximum<=std::numeric_limits<uint64_t>::max()-cycles,
      "invalid captured record cycle budget");
    limit=cycles+maximum;
  }
  void monitor_progress(native_frame::ExecutionProgress *monitor) {
    progress=monitor;
    progress_origin=cycles;
  }
  template<class Observe> void step(Observe observe) {
    require(cycles<limit,"captured owner exceeded its total cycle budget");
    sim.step(agent,cycles++,observe);
    if(progress && !(cycles & 255))
      progress->update(native_frame::progress_counters(cycles-progress_origin,cycles,agent.traffic));
  }
  void step() {step([](const auto &) {});}
  void wait_before_status_poll(unsigned interval) {
    // Keep polling at the original cadence near the record deadline.
    const unsigned steps=limit-cycles>uint64_t(interval)+control_response_limit?interval:1;
    for(unsigned n=0;n<steps;++n)step();
  }
  uint32_t read(uint32_t address) {
    auto &d=*sim.model;uint32_t value=0;bool ar=false,r=false;
    d.io_s_axi_araddr=address;d.io_s_axi_arlen=0;d.io_s_axi_arsize=2;d.io_s_axi_arburst=0;
    d.io_s_axi_arvalid=d.io_s_axi_rready=1;
    for(unsigned n=0;n<control_response_limit && !r;++n) {
      step([&](const auto &m) {
        if(m.io_s_axi_arvalid && m.io_s_axi_arready)ar=true;
        if(m.io_s_axi_rvalid && m.io_s_axi_rready) {
          require(ar,"captured MMIO response preceded its read address");
          check_response(m.io_s_axi_rresp,"read",address,m.io_s_axi_rdata);
          value=m.io_s_axi_rdata;r=true;
        }
      });
      if(ar)d.io_s_axi_arvalid=0;
    }
    d.io_s_axi_arvalid=d.io_s_axi_rready=0;
    require(r,"captured MMIO read handshake timed out");return value;
  }
  void write(uint32_t address,uint32_t value,uint32_t expected=0) {
    auto &d=*sim.model;bool aw=false,w=false,b=false;
    d.io_s_axi_awaddr=address;d.io_s_axi_awlen=0;d.io_s_axi_awsize=2;d.io_s_axi_awburst=0;
    d.io_s_axi_wdata=value;d.io_s_axi_wstrb=15;d.io_s_axi_wlast=1;
    d.io_s_axi_awvalid=d.io_s_axi_wvalid=d.io_s_axi_bready=1;
    for(unsigned n=0;n<control_response_limit && !b;++n) {
      step([&](const auto &m) {
        if(m.io_s_axi_awvalid && m.io_s_axi_awready)aw=true;
        if(m.io_s_axi_wvalid && m.io_s_axi_wready)w=true;
        if(m.io_s_axi_bvalid && m.io_s_axi_bready) {
          require(aw && w,"captured MMIO response preceded its write request");
          check_response(m.io_s_axi_bresp,"write",address,value,expected);b=true;
        }
      });
      if(aw)d.io_s_axi_awvalid=0;
      if(w)d.io_s_axi_wvalid=d.io_s_axi_wlast=0;
    }
    d.io_s_axi_awvalid=d.io_s_axi_wvalid=d.io_s_axi_wlast=d.io_s_axi_bready=0;
    require(b,"captured MMIO write handshake timed out");
  }
  void action(const Action &a) {
    if(a.kind==Kind::write)write(a.address,a.value);
    else if(a.kind==Kind::poll) {while((read(a.address)&a.mask)!=a.value) {}}
    else require((read(a.address)&a.mask)==a.value,"captured MMIO check differs");
  }
};
inline void traffic_unchanged(const Traffic &a,const Traffic &b) {
  require(a.reads==b.reads && a.writes==b.writes && a.read_beats==b.read_beats &&
    a.write_beats==b.write_beats && a.acknowledgements==b.acknowledgements,
    "native completion allowed late external memory traffic");
}
// Observations from the actual held slot and its retirement. These may be
// returned to a still-live original driver session; expected capture values
// must never be substituted for MMIO read results when authorizing release.
struct RecordResult {
  uint64_t cycles=0, read_bytes=0, write_bytes=0, append_read_bytes=0;
  uint64_t physical_read_faults=0, physical_read_fault_line=0, physical_write_faults=0;
  uint64_t companion_read_line=0, companion_held_cycles=0;
  uint32_t completion=0, held_legacy_status=0, held_status=0, held_irq=0, retired_status=0, retired_irq=0;
  std::array<uint32_t,12> gnx{};
  std::array<uint32_t,OPENGPU_TESS_JOINT_HOST_COMPLETION_WORDS> gnz2{};
  std::array<uint32_t,OPENGPU_JOINT_GEOMETRY_COMPLETION_WORDS> gnz3{};
  bool joint_completion=false;
  bool geometry_completion=false;
  bool held_irq_asserted=false, retired_irq_asserted=false, external_drained=false;
};
struct ProfileObservation {
  OwnerFactory factory=OwnerFactory::v1;
  std::vector<Command> words,registers;
};
template<class Sim>
ProfileObservation probe_profile(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,bool compute=false,
    OwnerFactory factory=OwnerFactory::v1,const Traffic *prior_traffic=nullptr) {
  require(compute || factory==OwnerFactory::v1,"resource factory requires compute observations");
  const auto initial_traffic=agent.traffic;
  if(prior_traffic) {
    require(agent.drained(),"reused profile probe began before external drain");
    traffic_unchanged(*prior_traffic,initial_traffic);
  }
  ProfileObservation observed;observed.factory=factory;
  const auto id=bus.read(GPU_REG_ID),caps=bus.read(GPU_REG_CAPABILITIES);
  require((id&0xffffu)>=GPU_ABI_COMPUTE_RESOURCE_VERSION && (caps&required_owner_caps)==required_owner_caps,
    "profile probe requires a protected unified-command ABI");
  observed.registers={{GPU_REG_ID,id},{GPU_REG_CAPABILITIES,caps}};
  // The first three reads establish GCR presence/version/protected sources.
  // Never probe dependent GUC/GNC/GSE windows after a rejected prerequisite.
  for(const auto &required:owner_factory_words(factory)) {
    const auto value=bus.read(required.address);
    require(value==required.value,"actual DUT lacks the complete native source profile");
    observed.words.push_back({required.address,value});
  }
  const auto pointer=bus.read(GPU_REG_BIN_CAPABILITY_PTR),quota=bus.read(0x320);
  require(pointer==GPU_REG_BIN_CAPABILITIES && quota,"profile probe lacks native discovery/live quota");
  observed.registers.push_back({GPU_REG_BIN_CAPABILITY_PTR,pointer});observed.registers.push_back({0x320,quota});
  const auto shader=bus.read(GPU_REG_SHADER_CONFIG);
  require_owner_shader_profile(caps,shader);
  observed.registers.push_back({GPU_REG_SHADER_CONFIG,shader});
  if(compute) {
    // GCR bits 4..8 advertise these five command transports. These are
    // expected wire contracts; append only the actual MMIO observations.
    require((observed.words.at(2).value&0x1f0u)==0x1f0u,
      "compute transport probe requires advertised command support");
    const std::array<Command,5> transports{{{0x494,0x47544d01},{0x43c,0x47534d01},
      {0x3fc,0x47494d01},{0x4bc,0x47414d01},{0x460,0x47554d01}}};
    for(const auto &transport:transports) {
      const auto value=bus.read(transport.address);
      require(value==transport.value,"actual DUT lacks an advertised compute command transport");
      observed.registers.push_back({transport.address,value});
    }
  }
  require(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION) && !sim.model->io_m_irq,
    "profile-only probe encountered an active completion");
  traffic_unchanged(initial_traffic,agent.traffic);
  require(agent.drained() && (prior_traffic || (!agent.traffic.reads && !agent.traffic.writes)),
    "profile-only probe encountered external memory work");
  return observed;
}
inline void profile_json(std::ostream &out,const ProfileObservation &profile,bool compute=false) {
  const bool stage=profile.factory==OwnerFactory::compute_stage;
  const bool full=profile.factory==OwnerFactory::geometry_compute || owner_factory_has_sample(profile.factory);
  require(compute || (!stage && !full),"resource observations cannot use a native profile schema");
  const auto expected=owner_factory_words(profile.factory);
  require(profile.words.size()==expected.size() && profile.registers.size()==(compute?10u:5u),
    "profile observations do not match their selected schema");
  for(size_t n=0;n<expected.size();++n)
    require(profile.words[n].address==expected[n].address && profile.words[n].value==expected[n].value,
      "profile observations do not match their exact factory");
  out<<"{\"schema\":\""<<(full?"opengpu-compute-owner-profile-v3":stage?"opengpu-compute-owner-profile-v2":compute?"opengpu-compute-owner-profile-v1":"opengpu-native-owner-profile-v1")<<'"';
  if(stage || full)out<<",\"ownerProfile\":\""<<owner_factory_id(profile.factory)
    <<"\",\"ownerResourceVersion\":2,\"ownerResourceStage\":\""<<owner_factory_stage(profile.factory)
    <<"\",\"fullResourceQualification\":false";
  out<<",\"words\":[";
  const auto &words=profile.words;
  for(size_t n=0;n<words.size();++n)
    out<<(n?",":"")<<"{\"address\":"<<words[n].address<<",\"value\":"<<words[n].value<<"}";
  out<<"],\"registers\":[";
  for(size_t n=0;n<profile.registers.size();++n)
    out<<(n?",":"")<<"{\"address\":"<<profile.registers[n].address<<",\"value\":"<<profile.registers[n].value<<"}";
  out<<"],\"resetCount\":1,\"sourceQualificationRequired\":true,\"gpuExecution\":false,"
    "\"clockQualified\":false,\"fpsQualified\":false}\n";
}
template<class Sim>
std::vector<Command> probe_joint_profile(Sim &sim,Agent &agent,ReplayBus<Sim> &bus) {
  require(agent.drained() && !sim.model->io_m_irq,"joint profile probe requires idle memory and IRQ");
  const auto initial=agent.traffic;
  const auto id=bus.read(GPU_REG_ID),caps=bus.read(GPU_REG_CAPABILITIES);
  require((id&0xffff0000u)==0x47550000u && (id&0xffffu)>=GPU_ABI_COMPUTE_RESOURCE_VERSION &&
    (caps&required_owner_caps)==required_owner_caps && bus.read(0x360)==0x47435201 &&
    bus.read(0x364)==16 && bus.read(0x368)==JointCapture::resource_flags,
    "actual DUT lacks the protected joint discovery guarantee");
  std::vector<Command> words;
  for(const auto address:JointCapture::discovery_addresses())words.push_back({address,bus.read(address)});
  JointCapture::validate_discovery(words);
  require(agent.drained() && !sim.model->io_m_irq &&
    !(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),"joint profile probe encountered active work");
  traffic_unchanged(initial,agent.traffic);
  return words;
}
inline void joint_profile_json(std::ostream &out,const std::vector<Command> &words) {
  JointCapture::validate_discovery(words);
  const auto boundary=words.size()-JointCapture::auxiliary_words;
  out<<"{\"schema\":\"opengpu-protected-joint-owner-profile-v1\",\"words\":[";
  for(size_t n=0;n<words.size();++n) {
    if(n==boundary)out<<"],\"registers\":[";
    else if(n)out<<',';
    out<<"{\"address\":"<<words[n].address<<",\"value\":"<<words[n].value<<'}';
  }
  out<<"],\"resetCount\":1,\"gpuExecution\":false}\n";
}
template<class Sim>
std::vector<Command> probe_joint_geometry_profile(Sim &sim,Agent &agent,ReplayBus<Sim> &bus) {
  require(agent.drained() && !sim.model->io_m_irq,"joint geometry profile probe requires idle memory and IRQ");
  const auto initial=agent.traffic;
  const auto id=bus.read(GPU_REG_ID),caps=bus.read(GPU_REG_CAPABILITIES);
  require((id&0xffff0000u)==0x47550000u && (id&0xffffu)>=GPU_ABI_COMPUTE_RESOURCE_VERSION &&
    (caps&required_owner_caps)==required_owner_caps && bus.read(0x360)==0x47435201 &&
    bus.read(0x364)==16,
    "actual DUT lacks the protected joint geometry discovery guarantee");
  const auto flags=bus.read(0x368);
  require(flags&OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_GEOMETRY_V1,
    "actual DUT lacks the joint geometry discovery record");
  const bool advanced_blend=flags&OPENGPU_COMPUTE_RESOURCE_NATIVE_ADVANCED_BLEND_V1;
  const bool sample_transport=flags==JointGeometryCapture::sample_joint_resource_flags;
  const auto magic=bus.read(OPENGPU_JOINT_GEOMETRY_PROFILE_BASE);
  require(sample_transport ? JointGeometryCapture::checked_texture_profile(magic) :
    flags==JointGeometryCapture::resource_flags(magic,advanced_blend),
    "actual DUT has incompatible joint geometry discovery flags");
  std::vector<Command> words;
  for(const auto address:JointGeometryCapture::discovery_addresses(advanced_blend,sample_transport))
    words.push_back({address,bus.read(address)});
  JointGeometryCapture::validate_discovery(words);
  require(agent.drained() && !sim.model->io_m_irq &&
    !(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),"joint geometry profile probe encountered active work");
  traffic_unchanged(initial,agent.traffic);
  return words;
}
inline void joint_geometry_profile_json(std::ostream &out,const std::vector<Command> &words) {
  JointGeometryCapture::validate_discovery(words);
  const auto boundary=words.size()-JointGeometryCapture::auxiliary_words;
  out<<"{\"schema\":\"opengpu-protected-joint-geometry-owner-profile-v1\",\"words\":[";
  for(size_t n=0;n<words.size();++n) {
    if(n==boundary)out<<"],\"registers\":[";
    else if(n)out<<',';
    out<<"{\"address\":"<<words[n].address<<",\"value\":"<<words[n].value<<'}';
  }
  out<<"],\"resetCount\":1,\"gpuExecution\":false}\n";
}
struct HeldRecord {
  RecordResult result;
  Memory initial;
  Traffic start_traffic,completed;
  uint64_t start_cycles;
  unsigned companion_read_faults=0;
};
inline uint32_t owner_enqueued_satp(const Capture &capture) {
  const auto satp=std::find_if(capture.trace.rbegin(),capture.trace.rend(),[](const auto &action) {
    return action.kind==Kind::write && action.address==GPU_REG_UCMD_VECTOR_SATP;
  });
  require(satp!=capture.trace.rend(),"owner capture lacks its final vector SATP");
  return satp->value;
}

template<class Sim>
void replay_enqueue_prefix(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,const Capture &capture) {
  require(agent.drained() && !sim.model->io_m_irq,"owner record starts before prior retirement/drain");
  bus.begin_record(capture.max_cycles);
  // GCR's explicit protected-source presence guarantee must be checked before
  // probing GUC/GSE/GNC. A standalone GNP host need not map those windows.
  for(uint32_t address=0x360;address<0x3a0;address+=4) {
    auto word=std::find_if(capture.discovery.begin(),capture.discovery.end(),
      [address](const auto &item){return item.address==address;});
    require(word!=capture.discovery.end() && bus.read(address)==word->value,
      "actual DUT lacks the captured source profile");
  }
  for(const auto &r:capture.discovery) if(r.address<0x360 || r.address>=0x3a0)
    require(bus.read(r.address)==r.value,"actual DUT differs from captured discovery");
  require(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),
    "owner record starts with an unretired completion");
  for(auto it=capture.trace.begin();it!=capture.trace.end()-1;++it)bus.action(*it);
  const auto satp=owner_enqueued_satp(capture);
  require(bus.read(GPU_REG_UCMD_VECTOR_SATP)==satp && bus.read(GPU_REG_UCMD_INSTRUCTION_SATP)==satp,
    "native enqueue did not activate both captured Sv32 roots on the DUT");
}
template<class Sim,class CaptureType>
HeldRecord hold_record(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,
                       Memory &memory,const CaptureType &capture,bool prefix_only=false,
                       native_frame::ExecutionProgress *progress=nullptr,uint64_t read_fault_line=0,
                       const std::function<unsigned()> &submit={},uint64_t companion_read_line=0) {
  capture.validate(prefix_only);
  HeldRecord held_record;held_record.initial=memory;
  verify_readonly(held_record.initial,memory,capture.writable);
  held_record.start_cycles=bus.cycles;held_record.start_traffic=agent.traffic;
  bus.monitor_progress(progress);
  replay_enqueue_prefix(sim,agent,bus,capture);
  const auto initial_injected_reads=agent.injected_read_faults();
  const auto initial_injected_writes=agent.injected_write_faults();
  if constexpr(CaptureType::joint_completion) {
    require(bool(read_fault_line)==bool(capture.uniform_read_fault),"joint read fault is missing its exact read line");
    if(read_fault_line)agent.arm_read_faults(read_fault_line,read_fault_line+64);
    if(capture.write_fault) {
      const auto address=capture.write_fault->physical;
      agent.arm_first_write_fault(address,address+64);
    }
  }
  if(submit)held_record.companion_read_faults=submit();
  else bus.action(capture.trace.back());
  auto owner_drained=[&] {
    return companion_read_line ? agent.sole_held_read_cycles(companion_read_line)!=0 : agent.drained();
  };
  // IRQ is sticky and may still describe a preceding invalidation whose
  // result was drained by polling. Observe the actual unified slot before
  // treating this record as complete; polling continues to service AXI.
  while(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION))
    bus.wait_before_status_poll(CaptureType::joint_completion?32:1);
  bus.monitor_progress(nullptr);
  require(sim.model->io_m_irq,"native unified completion has no asserted IRQ");
  require(owner_drained(),"native completion preceded external memory drain");
  const auto completed=agent.traffic;
  const auto completion=bus.read(GPU_REG_UCMD_COMPLETION);
  auto &result=held_record.result;result.completion=completion;
  result.companion_read_line=companion_read_line;
  result.joint_completion=CaptureType::joint_completion;
  result.geometry_completion=CaptureType::geometry_completion;
  if constexpr(CaptureType::joint_completion) {
    const unsigned expected_reads=bool(read_fault_line)+held_record.companion_read_faults;
    const unsigned expected_writes=bool(capture.write_fault);
    if(completed.read_faults!=held_record.start_traffic.read_faults+expected_reads ||
        completed.write_faults!=held_record.start_traffic.write_faults+expected_writes ||
        agent.injected_read_faults()!=initial_injected_reads+expected_reads ||
        agent.injected_write_faults()!=initial_injected_writes+expected_writes) {
      std::ostringstream message;
      message<<"protected joint completion has unexpected physical fault traffic: expected read="<<expected_reads
        <<" write="<<expected_writes<<" observed read="<<completed.read_faults-held_record.start_traffic.read_faults
        <<" write="<<completed.write_faults-held_record.start_traffic.write_faults
        <<" injected read="<<agent.injected_read_faults()-initial_injected_reads
        <<" write="<<agent.injected_write_faults()-initial_injected_writes;
      if(capture.write_fault)message<<" target="<<capture.write_fault->physical;
      throw std::runtime_error(message.str());
    }
    if(expected_reads && !companion_read_line)agent.disarm_read_faults();
    if(capture.write_fault) {
      require(agent.first_write_attempts()==1,"protected joint store retried a failed physical line");
      agent.disarm_first_write_fault();
    }
    result.physical_read_faults=bool(read_fault_line);result.physical_read_fault_line=read_fault_line;
    result.physical_write_faults=expected_writes;
  }
  result.held_legacy_status=bus.read(GPU_REG_STATUS);
  result.held_status=bus.read(GPU_REG_UCMD_STATUS);
  result.held_irq=bus.read(GPU_REG_IRQ);result.held_irq_asserted=bool(sim.model->io_m_irq);
  const auto append_lo=bus.read(GPU_REG_UCMD_COMPLETION_BYTES_LO);
  const auto append_hi=bus.read(GPU_REG_UCMD_COMPLETION_BYTES_HI);
  result.append_read_bytes=(uint64_t(append_hi)<<32)|append_lo;
  if(!(result.held_status&GPU_UCMD_STATUS_COMPLETION)) {
    std::ostringstream message;
    message<<"native completion status missing after IRQ: cycles="
      <<bus.cycles-held_record.start_cycles<<std::hex
      <<" completion=0x"<<completion<<" legacy_status=0x"<<result.held_legacy_status
      <<" ucmd_status=0x"<<result.held_status<<" irq=0x"<<result.held_irq
      <<" irq_asserted="<<result.held_irq_asserted;
    throw std::runtime_error(message.str());
  }
  std::vector<uint32_t> held;
  for(const auto &c:capture.checks) {
    const auto value=bus.read(c.address);
    if((value&c.mask)!=c.expected) {
      std::ostringstream message;
      message<<(CaptureType::geometry_completion?"joint geometry completion/GNZ3 check differs: address=0x":
        CaptureType::joint_completion?"joint completion/GNZ2 check differs: address=0x":
        "native completion/GNX check differs: address=0x")<<std::hex<<c.address
        <<" actual=0x"<<value<<" mask=0x"<<c.mask<<" expected=0x"<<c.expected;
      if constexpr(CaptureType::geometry_completion) {
        message<<" GNZ3=";
        for(unsigned word=0;word<result.gnz3.size();++word)
          message<<(word?",":"")<<bus.read(joint_geometry_detail_address(word));
        message<<std::dec<<" metadataReadBytes="<<result.append_read_bytes
          <<" readBusBytes="<<completed.read_bus_bytes-held_record.start_traffic.read_bus_bytes
          <<" writeBusBytes="<<completed.write_bus_bytes-held_record.start_traffic.write_bus_bytes;
      }else if constexpr(CaptureType::joint_completion) {
        for(unsigned word=0;word<result.gnz2.size();++word)
          message<<(word?",":"")<<bus.read(joint_detail_address(word));
        message<<std::dec<<" metadataReadBytes="<<result.append_read_bytes
          <<" readBusBytes="<<completed.read_bus_bytes-held_record.start_traffic.read_bus_bytes
          <<" writeBusBytes="<<completed.write_bus_bytes-held_record.start_traffic.write_bus_bytes;
      }
      throw std::runtime_error(message.str());
    }
    held.push_back(value);
    if constexpr(CaptureType::geometry_completion) {
      for(unsigned word=0;word<result.gnz3.size();++word)
        if(c.address==joint_geometry_detail_address(word))result.gnz3[word]=value;
    }else if constexpr(CaptureType::joint_completion) {
      for(unsigned word=0;word<result.gnz2.size();++word)
        if(c.address==joint_detail_address(word))result.gnz2[word]=value;
    } else if(c.address>=0x180 && c.address<0x1b0)result.gnx[(c.address-0x180)/4]=value;
  }
  for(uint32_t n=0;n<capture.hold_cycles;++n) {
    require(sim.model->io_m_irq,"native completion IRQ disappeared while held");bus.step();
    require(owner_drained(),"held native completion leaked external traffic");
  }
  require(bus.read(GPU_REG_UCMD_COMPLETION)==completion,"held native completion changed");
  for(size_t n=0;n<capture.checks.size();++n)
    require(bus.read(capture.checks[n].address)==held[n],
      CaptureType::geometry_completion?"held joint geometry completion/GNZ3 changed":
        CaptureType::joint_completion?"held joint completion/GNZ2 changed":"held native completion/GNX changed");
  require(bus.read(GPU_REG_UCMD_STATUS)==result.held_status && bus.read(GPU_REG_IRQ)==result.held_irq &&
    bus.read(GPU_REG_UCMD_COMPLETION_BYTES_LO)==append_lo && bus.read(GPU_REG_UCMD_COMPLETION_BYTES_HI)==append_hi,
    "held native completion status, IRQ or append telemetry changed");
  require(sim.model->io_m_irq,"native completion IRQ disappeared before retirement");
  traffic_unchanged(completed,agent.traffic);
  verify_readonly(held_record.initial,memory,capture.writable);
  held_record.completed=completed;result.external_drained=agent.drained();
  if(companion_read_line)result.companion_held_cycles=agent.sole_held_read_cycles(companion_read_line);
  result.cycles=bus.cycles-held_record.start_cycles;
  result.read_bytes=agent.traffic.read_bus_bytes-held_record.start_traffic.read_bus_bytes;
  result.write_bytes=agent.traffic.write_bus_bytes-held_record.start_traffic.write_bus_bytes;
  return held_record;
}
template<class Sim,class CaptureType>
RecordResult retire_record(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,
    Memory &memory,const CaptureType &capture,HeldRecord &held_record,const Retirement *retirement=nullptr) {
  auto &result=held_record.result;
  auto owner_drained=[&] {
    return result.companion_read_line ? agent.sole_held_read_cycles(result.companion_read_line)!=0 : agent.drained();
  };
  require(sim.model->io_m_irq && owner_drained(),"driver retirement lost held completion ownership");
  traffic_unchanged(held_record.completed,agent.traffic);
  if constexpr(CaptureType::joint_completion)
    require(retirement,"protected joint owner requires an observed driver retirement");
  if(retirement){retirement->validate(CaptureType::joint_completion,CaptureType::geometry_completion);for(const auto &a:retirement->actions)bus.action(a);}
  else {capture.validate();for(const auto &w:capture.finish)bus.write(w.address,w.value);}
  result.retired_status=bus.read(GPU_REG_UCMD_STATUS);
  require(!(result.retired_status&GPU_UCMD_STATUS_COMPLETION),"native completion POP did not retire the slot");
  for(unsigned n=0;n<8;++n)bus.step();
  result.retired_irq=bus.read(GPU_REG_IRQ);result.retired_irq_asserted=bool(sim.model->io_m_irq);
  traffic_unchanged(held_record.completed,agent.traffic);
  require(owner_drained(),"owner replay left external traffic");
  if constexpr(!CaptureType::joint_completion)
    require(!agent.traffic.read_faults && !agent.traffic.write_faults,"owner replay faulted");
  require(!sim.model->io_m_irq,"native completion retirement left an asserted IRQ");
  verify_readonly(held_record.initial,memory,capture.writable);
  result.cycles=bus.cycles-held_record.start_cycles;
  result.read_bytes=agent.traffic.read_bus_bytes-held_record.start_traffic.read_bus_bytes;
  result.write_bytes=agent.traffic.write_bus_bytes-held_record.start_traffic.write_bus_bytes;
  result.external_drained=agent.drained();
  if(result.companion_read_line)result.companion_held_cycles=agent.sole_held_read_cycles(result.companion_read_line);
  return result;
}
template<class Sim,class CaptureType>
RecordResult replay_record(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,Memory &memory,const CaptureType &capture) {
  auto held=hold_record(sim,agent,bus,memory,capture);
  return retire_record(sim,agent,bus,memory,capture,held);
}
inline void completion_detail_json(std::ostream &out,const RecordResult &result) {
  out<<(result.geometry_completion?",\"gnz3\":[":result.joint_completion?",\"gnz2\":[":",\"gnx\":[");
  if(result.geometry_completion) {
    for(size_t n=0;n<result.gnz3.size();++n)out<<(n?",":"")<<result.gnz3[n];
  }else if(result.joint_completion) {
    for(size_t n=0;n<result.gnz2.size();++n)out<<(n?",":"")<<result.gnz2[n];
  }else {
    for(size_t n=0;n<result.gnx.size();++n)out<<(n?",":"")<<result.gnx[n];
  }
  out<<']';
  if(result.joint_completion)out<<",\"physicalWriteFaults\":"<<result.physical_write_faults
    <<",\"physicalReadFaults\":"<<result.physical_read_faults
    <<",\"physicalReadFaultLine\":"<<result.physical_read_fault_line;
  if(result.companion_read_line)out<<",\"companionReadLine\":"<<result.companion_read_line
    <<",\"companionHeldReadCycles\":"<<result.companion_held_cycles;
}
inline void held_json(std::ostream &out,const RecordResult &r,size_t index,uint32_t command_id) {
  out<<"{\"phase\":\"held\",\"record\":"<<index<<",\"commandId\":"<<command_id
    <<",\"completion\":"<<r.completion;
  completion_detail_json(out,r);
  out<<(r.joint_completion?",\"metadataReadBytes\":":",\"appendReadBytes\":")<<r.append_read_bytes
    <<",\"heldLegacyStatus\":"<<r.held_legacy_status<<",\"heldStatus\":"<<r.held_status<<",\"heldIrq\":"<<r.held_irq
    <<",\"heldIrqAsserted\":"<<(r.held_irq_asserted?"true":"false")
    <<",\"heldCompletionDrained\":"<<((r.external_drained || r.companion_held_cycles)?"true":"false")
    <<",\"sourceQualificationRequired\":true,\"readOnlyGuards\":true}\n";
}
inline void report_record(const RecordResult &r,size_t index,uint32_t command_id,uint64_t cycles,std::ostream &out=std::cout) {
  out<<"{\"phase\":\"retired\",\"ownerReplay\":true,\"record\":"<<index<<",\"commandId\":"<<command_id
    <<",\"serviceCycles\":"<<r.cycles<<",\"cumulativeServiceCycles\":"<<cycles
    <<",\"readBusBytes\":"<<r.read_bytes<<",\"writeBusBytes\":"<<r.write_bytes
    <<",\"completion\":"<<r.completion;
  completion_detail_json(out,r);
  out<<(r.joint_completion?",\"metadataReadBytes\":":",\"appendReadBytes\":")<<r.append_read_bytes
    <<",\"heldLegacyStatus\":"<<r.held_legacy_status<<",\"heldStatus\":"<<r.held_status<<",\"heldIrq\":"<<r.held_irq
    <<",\"heldIrqAsserted\":"<<(r.held_irq_asserted?"true":"false")
    <<",\"retiredStatus\":"<<r.retired_status<<",\"retiredIrq\":"<<r.retired_irq
    <<",\"retiredIrqAsserted\":"<<(r.retired_irq_asserted?"true":"false")
    <<",\"externalDrained\":"<<(r.external_drained?"true":"false")
    <<",\"resets\":1,\"resetsBetweenRecords\":false,\"heldCompletionDrained\":true,"
      "\"readOnlyGuards\":true,\"independentImagesRequired\":true,"
      "\"sourceQualificationRequired\":true,\"clockQualified\":false,\"fpsQualified\":false}\n";
}
template<class Write>
void atomic_json(const std::filesystem::path &path,Write write) {
  auto temporary=path;temporary+=".tmp";
  require(!std::filesystem::exists(path) && !std::filesystem::exists(temporary),"active response already exists");
  try {
    std::ofstream out(temporary,std::ios::binary);require(bool(out),"cannot create active response");
    write(out);out.close();require(bool(out),"cannot write active response");
    std::filesystem::rename(temporary,path);
  }catch(...){std::filesystem::remove(temporary);throw;}
}
inline void wait_input(const std::filesystem::path &path,const std::filesystem::path &session,
                       std::chrono::milliseconds timeout=std::chrono::minutes(5)) {
  require(!std::filesystem::exists(session/"error"),"original driver session reported an error");
  const auto deadline=std::chrono::steady_clock::now()+timeout;
  while(!std::filesystem::exists(path)) {
    require(!std::filesystem::exists(session/"error"),"original driver session reported an error");
    require(std::chrono::steady_clock::now()<deadline,"original driver session response timed out");
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  require(!std::filesystem::exists(session/"error"),"original driver session reported an error");
  require(std::filesystem::is_regular_file(path) && !std::filesystem::is_symlink(path),"active input is not a regular file");
}
inline void match_profile(const Capture &capture,const ProfileObservation &profile) {
  std::map<uint32_t,uint32_t> words;
  for(const auto &word:capture.discovery)words.emplace(word.address,word.value);
  for(const auto &word:profile.registers) {
    const auto at=words.find(word.address);
    require(at!=words.end() && at->second==word.value,"active capture differs from actual probe identity/quota");
  }
}
inline uint64_t joint_read_line(std::istream &plan,const Capture &capture) {
  const auto physical=read_le(plan,8);
  require(physical && physical<Memory::limit && !(physical&63) && plan.peek()==EOF &&
    std::none_of(capture.writable.begin(),capture.writable.end(),[physical](const auto &r) {
      return physical<r.end && r.first<physical+64;
    }),"joint read plan requires one aligned read-only physical line");
  return physical;
}
template<class Sim,class CaptureType>
void cancel_joint_read(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,Memory &memory,
    const CaptureType &capture,const std::filesystem::path &output,const std::filesystem::path &session,
    uint64_t index,std::chrono::milliseconds timeout,uint64_t companion_line,bool watchdog) {
  const auto stem="record-"+std::to_string(index);
  const auto reset_stem=stem+".reset.";
  const auto plan_path=session/(reset_stem+"plan");
  wait_input(plan_path,session,timeout);
  std::ifstream plan(plan_path,std::ios::binary);
  std::string format(8,'\0');
  plan.read(format.data(),format.size());
  require(format=="OGJCP001" || format=="OGJCP002","unknown joint read hold plan");
  const auto physical=joint_read_line(plan,capture);

  const auto initial=memory;
  const auto traffic=agent.traffic;
  const auto start=bus.cycles;
  const auto previous_holds=agent.held_read_cycles();
  replay_enqueue_prefix(sim,agent,bus,capture);
  const auto satp=bus.read(GPU_REG_UCMD_VECTOR_SATP);
  auto verify_vm=[&] {
    require((satp&GPU_SATP_ENABLE) && bus.read(GPU_REG_UCMD_VECTOR_SATP)==satp &&
      bus.read(GPU_REG_UCMD_INSTRUCTION_SATP)==satp,"joint reset changed the original Sv32 context");
  };
  verify_vm();
  agent.arm_response_hold(ResponseChannel::read,physical,physical+64,bool(companion_line),companion_line);
  bus.action(capture.trace.back());
  uint32_t companion_tag=0;
  if constexpr(CaptureType::geometry_completion) {
    if(companion_line) {
      require(capture.companion.has_value(),"paired reset is missing the original compute enqueue");
      companion_tag=capture.companion->command_id;
      for(const auto &action:capture.companion->trace)bus.action(action);
    }
  }
  while(agent.held_read_cycles()==previous_holds || (companion_line && !agent.held_companion_cycles())) {
    bus.step();
    if((bus.cycles-start)%64==0)
      require(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),
        "joint job completed before the selected read response was held");
  }
  auto held_cycles=[&] {return agent.held_read_cycles()-previous_holds;};
  uint64_t companion_held=agent.held_companion_cycles(), companion_alone=0;
  struct ResetState {
    uint32_t legacy,status,irq;
    bool pin,drained;
  };
  auto observe=[&] {
    const auto legacy=bus.read(GPU_REG_STATUS);
    const auto status=bus.read(GPU_REG_UCMD_STATUS);
    const auto irq=bus.read(GPU_REG_IRQ);
    return ResetState{legacy,status,irq,bool(sim.model->io_m_irq),agent.drained()};
  };
  auto publish=[&](const char *phase,const ResetState &s,uint64_t reset_holds) {
    atomic_json(session/(reset_stem+phase+".json"),[&](auto &out) {
      out<<"{\"phase\":\""<<phase<<"\",\"record\":"<<index<<",\"commandId\":"<<capture.command_id
        <<",\"legacyStatus\":"<<s.legacy<<",\"status\":"<<s.status<<",\"irq\":"<<s.irq
        <<",\"irqAsserted\":"<<(s.pin?"true":"false")<<",\"externalDrained\":"<<(s.drained?"true":"false")
        <<(format=="OGJCP001"?",\"physicalIndexLine\":":",\"physicalReadLine\":")<<physical
        <<",\"satp\":"<<satp<<",\"heldReadCycles\":"<<held_cycles()
        <<",\"resetHeldReadCycles\":"<<reset_holds<<",\"serviceCycles\":"<<bus.cycles-start;
      if(companion_line)
        out<<",\"companionCommandId\":"<<companion_tag<<",\"companionReadLine\":"<<companion_line
          <<",\"companionHeldReadCycles\":"<<companion_held<<",\"companionOnlyResetCycles\":"<<companion_alone;
      out<<"}\n";
    });
  };
  const auto held=observe();
  require(!held.legacy && !held.drained && (held.status&GPU_UCMD_STATUS_VM_BUSY) &&
    !(held.status&~(GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_VM_BUSY)) && (held.irq&GPU_IRQ_ENABLE) &&
    !(held.irq&~(GPU_IRQ_ENABLE|GPU_IRQ_PENDING)) && held.pin==bool(held.irq&GPU_IRQ_PENDING),
    "joint read response was not held by a live command");
  auto last_completion=[&] {
    return std::array{bus.read(GPU_REG_UCMD_COMPLETION),bus.read(GPU_REG_UCMD_COMPLETION_BYTES_LO),
      bus.read(GPU_REG_UCMD_COMPLETION_BYTES_HI)};
  };
  const auto previous_completion=last_completion();
  publish("held",held,0);
  auto replay=[&](const char *suffix,ResetPhase phase) {
    const auto path=session/(reset_stem+suffix);
    wait_input(path,session,timeout);
    const auto trace=OwnerResetTrace::read(path,phase,capture.command_id);
    for(const auto &a:trace.actions)bus.action(a);
  };
  replay("request",watchdog?ResetPhase::watchdog_request:ResetPhase::request_with_irq);
  const auto before_reset_hold=held_cycles();
  const auto before_companion_hold=agent.held_companion_cycles();
  auto check_waiting_reset=[&] {
    require((bus.read(GPU_REG_UCMD_STATUS)&~GPU_UCMD_STATUS_READY)==
      (GPU_UCMD_STATUS_RESET_BUSY|GPU_UCMD_STATUS_VM_BUSY) && !agent.drained(),
      "joint reset released the owner before its held read response drained");
  };
  for(unsigned cycle=0;cycle<capture.hold_cycles;++cycle) {
    bus.step();
    check_waiting_reset();
  }
  verify_vm();
  const auto reset_holds=held_cycles()-before_reset_hold;
  require(reset_holds>=capture.hold_cycles,"joint reset lost its withheld read response");
  if(companion_line)
    require(agent.held_companion_cycles()-before_companion_hold>=capture.hold_cycles,
      "joint reset lost the withheld compute response");
  agent.release_response_hold();
  if(companion_line) {
    while(agent.read_pending(physical)) {
      bus.step();
      check_waiting_reset();
    }
    const auto before=agent.held_companion_cycles();
    for(unsigned cycle=0;cycle<capture.hold_cycles;++cycle) {
      bus.step();
      check_waiting_reset();
      require(agent.read_pending(companion_line),"compute response escaped the remaining reset hold");
    }
    companion_held=agent.held_companion_cycles();
    companion_alone=companion_held-before;
    require(companion_alone>=capture.hold_cycles,"compute response never held reset after graphics drained");
    agent.release_companion_response_hold();
  }
  while(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_RESET_BUSY)bus.step();
  require(agent.drained(),"joint reset acknowledged before external drain");
  agent.disarm_response_hold();
  verify_vm();
  // The raw completion registers retain the last result after its valid bit clears.
  require(last_completion()==previous_completion,"cancelled joint job replaced the last completion");
  if constexpr(CaptureType::geometry_completion) {
    for(unsigned word=0;word<OPENGPU_JOINT_GEOMETRY_COMPLETION_WORDS;++word)
      require(!bus.read(joint_geometry_detail_address(word)),"cancelled geometry job exposed stale GNZ3");
    for(uint32_t address=OPENGPU_JOINT_GEOMETRY_COMPLETION_RESERVED_BASE;
        address<OPENGPU_JOINT_GEOMETRY_COMPLETION_END;address+=4)
      require(!bus.read(address),"cancelled geometry job exposed stale reserved completion data");
  }else {
    for(unsigned word=0;word<OPENGPU_TESS_JOINT_HOST_COMPLETION_WORDS;++word)
      require(!bus.read(joint_detail_address(word)),"cancelled joint job exposed stale GNZ2");
  }
  require(agent.traffic.read_faults==traffic.read_faults && agent.traffic.write_faults==traffic.write_faults,
    "joint cancellation encountered an unexpected AXI fault");
  const auto completed=agent.traffic;
  for(unsigned cycle=0;cycle<32;++cycle)bus.step();
  const auto ack=observe();
  require(!ack.legacy && ack.status==GPU_UCMD_STATUS_READY && ack.irq==(GPU_IRQ_ENABLE|GPU_IRQ_PENDING) &&
    ack.pin && ack.drained,"joint reset did not acknowledge an idle drained command path");
  traffic_unchanged(completed,agent.traffic);
  verify_readonly(initial,memory,capture.writable);
  memory.write((output/(stem+".memory")).string());
  publish("ack",ack,reset_holds);

  replay("irq",ResetPhase::retire);
  const auto retired=observe();
  require(!retired.legacy && retired.status==GPU_UCMD_STATUS_READY && retired.irq==GPU_IRQ_ENABLE &&
    !retired.pin && retired.drained,"original joint reset IRQ did not retire idle and drained");
  verify_vm();
  traffic_unchanged(completed,agent.traffic);
  publish("retired",retired,reset_holds);
}
struct GeometryPairPlan {
  uint64_t first,end,companion_line;
  bool hold_geometry_read,geometry_first,companion_fault;
  enum class PatchReply { none, input_write, evaluation_read };
  PatchReply patch_reply=PatchReply::none;
  bool cancel_patch_owner=false, reject_patch_access=false;
};
inline GeometryPairPlan read_geometry_pair_plan(const std::filesystem::path &path,const JointGeometryCapture &capture) {
  std::ifstream plan(path,std::ios::binary);
  std::string format(8, '\0');
  plan.read(format.data(),format.size());
  if(format=="OGJPG001" || format=="OGJPG002" || format=="OGJPG003") {
    auto patch_reply=GeometryPairPlan::PatchReply::none;
    bool geometry_first=true,cancel_patch_owner=false,reject_patch_access=false;
    if(format=="OGJPG003") {
      const auto control=read_le(plan,4),reply=control&3u;
      require(!(control&~31u),"invalid patch reply control");
      require(reply==1 || reply==2,"invalid patch reply selector");
      patch_reply=static_cast<GeometryPairPlan::PatchReply>(reply);
      cancel_patch_owner=control&4u;
      reject_patch_access=control&8u;
      geometry_first=!(control&16u);
      require(!(reply==1 && cancel_patch_owner && reject_patch_access),
        "VS rejection and cancellation require separate patch cases");
    }
    const auto line=joint_read_line(plan,capture);
    const unsigned status=cancel_patch_owner ? 4 : reject_patch_access ?
      (patch_reply==GeometryPairPlan::PatchReply::input_write ? 2 : 1) : 0;
    require(capture.patch_status==status,"paired plan changed the captured patch outcome");
    return {line,line+64,line,false,geometry_first,format=="OGJPG002",patch_reply,cancel_patch_owner,reject_patch_access};
  }
  require(!capture.patch_status,"patch failure capture requires a patch hold plan");
  const bool companion_fault=format=="OGJPF001";
  const bool hold_read=companion_fault || format=="OGJPR002";
  require(bool(plan) && (hold_read || format=="OGJPP001"),"unknown geometry pair plan");
  const auto first=read_le(plan,8),end=read_le(plan,8);
  const auto companion_line=hold_read ? read_le(plan,8) : 0;
  require(plan.peek()==EOF && first && first<end && end<=Memory::limit && !((first|end)&63) &&
    (!hold_read || (companion_line && companion_line<=Memory::limit-64 && !(companion_line&63))),
    "invalid geometry pair hold interval");
  const auto in_writable=std::any_of(capture.writable.begin(),capture.writable.end(),[&](const auto &r) {
    if(hold_read)return (r.first<end && first<r.end) ||
      (r.first<companion_line+64 && companion_line<r.end);
    return r.first<=first && end<=r.end;
  });
  require(hold_read ? end-first==64 && !in_writable : in_writable,
    "geometry pair plan requires a read-only line or an owned image write range");
  return {first,end,companion_line,hold_read,false,companion_fault};
}
template<class Sim>
void verify_paired_vm(ReplayBus<Sim> &bus,uint32_t satp) {
  require((satp&GPU_SATP_ENABLE) && bus.read(GPU_REG_UCMD_VECTOR_SATP)==satp &&
    bus.read(GPU_REG_UCMD_INSTRUCTION_SATP)==satp,"paired replay changed the original Sv32 root");
}
template<class Sim,class GeometryHeld,class DescribeHold>
unsigned retire_compute_with_held_geometry(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,
    const JointGeometryCapture &capture,const GeometryPairPlan &plan,const std::filesystem::path &session,
    const std::string &stem,uint64_t index,std::chrono::milliseconds timeout,uint32_t satp,
    const Traffic &before,uint64_t injected_before,GeometryHeld geometry_held,DescribeHold describe_hold) {
  while(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION)) {
    require(geometry_held(),"geometry response was consumed before the compute completion");
    bus.wait_before_status_poll(32);
  }
  const auto status=bus.read(GPU_REG_UCMD_STATUS),irq=bus.read(GPU_REG_IRQ);
  const auto legacy=bus.read(GPU_REG_STATUS),completion=bus.read(GPU_REG_UCMD_COMPLETION);
  const auto lo=bus.read(GPU_REG_UCMD_COMPLETION_BYTES_LO),hi=bus.read(GPU_REG_UCMD_COMPLETION_BYTES_HI);
  const auto command=capture.companion->command_id;
  const auto expected_completion=(plan.companion_fault ? GPU_UCMD_KERNEL_EXECUTION_FAILED<<11 : 0x8000u) |
    (GPU_UCMD_OP_KERNEL<<8) | command;
  const auto read_faults=agent.traffic.read_faults-before.read_faults;
  require((status&~GPU_UCMD_STATUS_READY)==(GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY) &&
    irq==(GPU_IRQ_ENABLE|GPU_IRQ_PENDING) && sim.model->io_m_irq && !legacy && !lo && !hi &&
    completion==expected_completion && geometry_held() &&
    agent.traffic.read_bus_bytes>before.read_bus_bytes && read_faults==unsigned(plan.companion_fault) &&
    agent.injected_read_faults()==injected_before+read_faults &&
    agent.traffic.write_faults==before.write_faults,
    "compute completion did not arrive with the geometry response still held");
  verify_paired_vm(bus,satp);
  atomic_json(session/(stem+".companion.held.json"),[&](auto &out) {
    out<<"{\"record\":"<<index<<",\"commandId\":"<<command<<",\"completion\":"<<completion
      <<",\"status\":"<<status<<",\"irq\":"<<irq<<",\"irqAsserted\":true,\"legacyStatus\":"<<legacy
      <<",\"bytes\":0,\"satp\":"<<satp
      <<",\"readBusBytes\":"<<agent.traffic.read_bus_bytes-before.read_bus_bytes;
    describe_hold(out,read_faults);
    out<<"}\n";
  });
  const auto trace=session/(stem+".companion.retire");
  wait_input(trace,session,timeout);
  for(const auto &action:Retirement::read(trace.string(),false,false,true).actions)bus.action(action);
  verify_paired_vm(bus,satp);
  constexpr uint32_t live=GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_VM_BUSY;
  const auto retired_status=bus.read(GPU_REG_UCMD_STATUS),retired_irq=bus.read(GPU_REG_IRQ);
  require(retired_status==live && retired_irq==GPU_IRQ_ENABLE && !sim.model->io_m_irq && geometry_held(),
    "compute IRQ retirement also consumed or released geometry ownership");
  atomic_json(session/(stem+".companion.retired.json"),[&](auto &out) {
    out<<"{\"record\":"<<index<<",\"commandId\":"<<command<<",\"satp\":"<<satp
      <<",\"status\":"<<retired_status<<",\"irq\":"<<retired_irq<<",\"geometryPending\":true}\n";
  });
  return unsigned(read_faults);
}
template<class Sim>
unsigned submit_geometry_pair(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,
    const JointGeometryCapture &capture,const GeometryPairPlan &plan,const std::filesystem::path &session,
    const std::string &stem,uint64_t index,std::chrono::milliseconds timeout) {
  const auto &companion=*capture.companion;
  const auto first=plan.first,end=plan.end,companion_line=plan.companion_line;
  const bool hold_read=plan.hold_geometry_read,companion_fault=plan.companion_fault;
  const auto satp=bus.read(GPU_REG_UCMD_VECTOR_SATP);
  verify_paired_vm(bus,satp);
  auto held_cycles=[&] { return hold_read ? agent.held_read_cycles() : agent.held_write_cycles(); };
  const auto holds=held_cycles();
  agent.arm_response_hold(hold_read ? ResponseChannel::read : ResponseChannel::write,first,end,hold_read,
    companion_line);
  if(companion_fault)agent.arm_read_faults(companion_line,companion_line+64);
  bus.action(capture.trace.back());
  constexpr uint32_t live=GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_VM_BUSY;
  while(held_cycles()==holds) {
    require(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),
      "geometry completed before its original physical response was held");
    bus.wait_before_status_poll(32);
  }
  require(bus.read(GPU_REG_UCMD_STATUS)==live && !agent.drained(),
    "paired kernel requires a live geometry command and a held response");
  const auto before=agent.traffic;
  const auto injected_before=agent.injected_read_faults();
  for(const auto &action:companion.trace)bus.action(action);
  if(hold_read) {
    // Keep both responses pending until the original compute argument read
    // has reached memory while the selected geometry read is still held.
    try {
      while(held_cycles()-holds<=capture.hold_cycles || !agent.held_companion_cycles()) {
        require(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),
          "a paired owner completed before both original read responses were held");
        bus.wait_before_status_poll(32);
      }
    } catch(const std::runtime_error &error) {
      std::ostringstream detail;
      detail<<error.what()<<" while waiting for both original reads"
        <<" (geometry held cycles="<<held_cycles()-holds<<", compute held cycles="<<agent.held_companion_cycles()
        <<", AXI reads="<<agent.traffic.reads-before.reads<<")";
      throw std::runtime_error(detail.str());
    }
    agent.release_companion_response_hold();
  }
  const auto read_faults=retire_compute_with_held_geometry(sim,agent,bus,capture,plan,session,stem,index,timeout,
    satp,before,injected_before,[&] { return !agent.drained(); },[&](auto &out,uint64_t faults) {
      const auto cycles=held_cycles()-holds;
      require(cycles>capture.hold_cycles,"compute completed before the geometry AXI response was held long enough");
      const char *channel=hold_read ? "Read" : "Write";
      out<<",\"geometry"<<channel<<"First\":"<<first<<",\"geometry"<<channel<<"End\":"<<end
        <<",\"held"<<channel<<"Cycles\":"<<cycles;
      if(hold_read)out<<",\"companionReadLine\":"<<companion_line
        <<",\"companionHeldReadCycles\":"<<agent.held_companion_cycles()
        <<",\"companionReadFaults\":"<<faults;
    });
  agent.release_response_hold();
  return read_faults;
}

template<class Model>
auto sample_patch_reply(Model &model,int) -> decltype(model.sample_joint_patch_reply(),void()) {
  model.sample_joint_patch_reply();
}
template<class Model>
void sample_patch_reply(Model &,long) {}

template<class Sim>
auto submit_pair_with_held_patch_reply(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,
    const JointGeometryCapture &capture,const GeometryPairPlan &plan,const std::filesystem::path &session,
    const std::string &stem,uint64_t index,std::chrono::milliseconds timeout,int)
    -> decltype(sim.model->io_jointPatchReplies_holdInputWrite=0,unsigned{}) {
  using PatchReply=GeometryPairPlan::PatchReply;
  auto &model=*sim.model;
  const bool input=plan.patch_reply==PatchReply::input_write;
  const auto source=input ? 0u : 2u;
  model.io_jointPatchReplies_holdInputWrite=input;
  model.io_jointPatchReplies_holdEvaluationRead=!input;
  model.io_jointPatchReplies_rejectHeldAccess=plan.reject_patch_access;
  bus.action(capture.trace.back());
  auto available=[&] {
    sample_patch_reply(model,0);
    return model.io_jointPatchReplies_reply_valid && model.io_jointPatchReplies_reply_bits_source==source;
  };
  auto contents=[&] {
    return std::array<uint32_t,3>{model.io_jointPatchReplies_reply_bits_invocation,
      model.io_jointPatchReplies_reply_bits_result_status,model.io_jointPatchReplies_reply_bits_result_data};
  };
  while(!available()) {
    require(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),
      "geometry completed before the selected SRAM reply was available");
    bus.wait_before_status_poll(32);
  }
  const auto held=contents();
  require(held[0]==0 && held[1]==unsigned(plan.reject_patch_access),"unexpected status of the original patch access");
  const auto satp=bus.read(GPU_REG_UCMD_VECTOR_SATP);
  verify_paired_vm(bus,satp);
  const auto before=agent.traffic;
  const auto injected_before=agent.injected_read_faults();
  const auto start=bus.cycles;
  const auto initial_holds=agent.held_read_cycles();
  agent.arm_response_hold(ResponseChannel::read,plan.first,plan.end,true);
  for(const auto &action:capture.companion->trace)bus.action(action);
  auto patch_pending=[&] {
    return available() && contents()==held && !model.io_jointPatchReplies_replyAccepted &&
      (!input || !model.io_jointPatchReplies_inputSealed);
  };
  auto check_pending=[&] {
    require(patch_pending(),"held patch SRAM reply changed, was consumed or allowed VS input to seal");
    require(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),
      "a paired owner completed before the patch reply drained");
  };
  while(agent.held_read_cycles()-initial_holds<=capture.hold_cycles) {
    check_pending();
    bus.wait_before_status_poll(32);
  }
  check_pending();
  if(plan.cancel_patch_owner) {
    model.io_jointPatchReplies_cancelGeometry=1;
    bus.step();
    model.io_jointPatchReplies_cancelGeometry=0;
    for(unsigned cycle=0;cycle<capture.hold_cycles;++cycle)check_pending();
  }
  if(!plan.geometry_first) {
    const auto companion_held=agent.held_read_cycles()-initial_holds;
    agent.release_response_hold();
    retire_compute_with_held_geometry(sim,agent,bus,capture,plan,session,stem,index,timeout,
      satp,before,injected_before,patch_pending,[&](auto &out,uint64_t faults) {
        out<<",\"geometryPatchSource\":\""<<(input?"input-write":"evaluation-read")<<"\""
          <<",\"geometryPatchStatus\":"<<held[1]<<",\"heldPatchCycles\":"<<bus.cycles-start
          <<",\"companionReadLine\":"<<plan.companion_line<<",\"companionHeldReadCycles\":"<<companion_held
          <<",\"companionReadFaults\":"<<faults;
        if(input)out<<",\"patchInputSealed\":false";
      });
  }
  model.io_jointPatchReplies_holdInputWrite=0;
  model.io_jointPatchReplies_holdEvaluationRead=0;
  model.io_jointPatchReplies_rejectHeldAccess=0;
  bool accepted=false;
  bus.step([&](auto &dut) {
    accepted=available() && contents()==held && dut.io_jointPatchReplies_replyAccepted;
  });
  require(accepted,"the selected SRAM reply did not transfer after release");
  std::cout<<"Original "<<(input?"VS patch write":"TES patch read")<<" reply drained after "<<bus.cycles-start
    <<" held cycles "<<(plan.geometry_first?"while compute awaited memory":"after compute retired")<<"\n";
  return 0;
}

template<class Sim>
unsigned submit_pair_with_held_patch_reply(Sim &,Agent &,ReplayBus<Sim> &,
    const JointGeometryCapture &,const GeometryPairPlan &,const std::filesystem::path &,const std::string &,
    uint64_t,std::chrono::milliseconds,long) {
  throw std::runtime_error("selected GJP4 simulation lacks the joint patch reply qualification ports");
}

template<class Sim>
unsigned submit_pair_with_held_compute(Agent &agent,ReplayBus<Sim> &bus,const JointGeometryCapture &capture,
    const GeometryPairPlan &plan,uint64_t geometry_read_fault) {
  require(!geometry_read_fault || !plan.companion_fault,"the two owners require distinct fault recipes");
  if(plan.companion_fault)agent.arm_read_faults(plan.first,plan.end);
  const auto initial_holds=agent.held_read_cycles();
  agent.arm_response_hold(ResponseChannel::read,plan.first,plan.end,true,geometry_read_fault);
  bus.action(capture.trace.back());
  for(const auto &action:capture.companion->trace)bus.action(action);
  while(agent.held_read_cycles()==initial_holds ||
      (geometry_read_fault && (agent.held_companion_cycles()<capture.hold_cycles ||
        agent.held_read_cycles()-initial_holds<capture.hold_cycles))) {
    require(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),
      "a paired command completed before the compute argument read was held");
    bus.wait_before_status_poll(32);
  }
  if(geometry_read_fault)agent.release_companion_response_hold();
  return unsigned(plan.companion_fault);
}
template<class Sim>
void retire_held_compute(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,Memory &memory,
    const JointGeometryCapture &capture,const GeometryPairPlan &plan,const HeldRecord &geometry,
    const std::filesystem::path &session,const std::string &stem,uint64_t index,std::chrono::milliseconds timeout) {
  const auto ack_path=session/(stem+".geometry.verified");
  wait_input(ack_path,session,timeout);
  std::ifstream ack(ack_path,std::ios::binary);
  magic(ack,"OGJGA001");
  require(read_le(ack,4)==index && ack.peek()==EOF,"geometry fence acknowledgment changed record identity");
  constexpr uint32_t live=GPU_UCMD_STATUS_READY|GPU_UCMD_STATUS_VM_BUSY;
  const auto satp=bus.read(GPU_REG_UCMD_VECTOR_SATP);
  verify_paired_vm(bus,satp);
  const auto held_cycles=agent.sole_held_read_cycles(plan.companion_line);
  require(held_cycles>capture.hold_cycles && bus.read(GPU_REG_UCMD_STATUS)==live &&
    bus.read(GPU_REG_IRQ)==GPU_IRQ_ENABLE && !sim.model->io_m_irq,
    "geometry fence retirement did not leave the selected compute response pending");
  traffic_unchanged(geometry.completed,agent.traffic);
  const auto before=agent.traffic;
  const auto images=memory;
  agent.release_response_hold();
  while(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION))bus.wait_before_status_poll(32);
  const auto status=bus.read(GPU_REG_UCMD_STATUS),irq=bus.read(GPU_REG_IRQ);
  const auto completion=bus.read(GPU_REG_UCMD_COMPLETION);
  const auto command=capture.companion->command_id;
  const auto expected=(plan.companion_fault ? GPU_UCMD_KERNEL_EXECUTION_FAILED<<11 : 0x8000u) |
    (GPU_UCMD_OP_KERNEL<<8) | command;
  // The AXI agent counts an injected fault at AR, before the held R response.
  const auto read_faults=agent.traffic.read_faults-geometry.start_traffic.read_faults;
  const auto expected_faults=geometry.result.physical_read_faults+unsigned(plan.companion_fault);
  require((status&~GPU_UCMD_STATUS_READY)==(GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_VM_BUSY) &&
    irq==(GPU_IRQ_ENABLE|GPU_IRQ_PENDING) && sim.model->io_m_irq && completion==expected &&
    !bus.read(GPU_REG_STATUS) && !bus.read(GPU_REG_UCMD_COMPLETION_BYTES_LO) &&
    !bus.read(GPU_REG_UCMD_COMPLETION_BYTES_HI) && agent.drained() &&
    agent.traffic.read_bus_bytes>before.read_bus_bytes && read_faults==expected_faults &&
    agent.traffic.read_faults==before.read_faults &&
    agent.traffic.write_faults==before.write_faults && agent.traffic.writes==before.writes &&
    agent.traffic.write_beats==before.write_beats && agent.traffic.acknowledgements==before.acknowledgements,
    "compute completion did not retire its selected read after the geometry fence");
  verify_readonly(images,memory,{});
  verify_paired_vm(bus,satp);
  agent.disarm_response_hold();
  if(plan.companion_fault || capture.uniform_read_fault!=JointUniformReadFault::none)agent.disarm_read_faults();
  const auto completed=agent.traffic;
  atomic_json(session/(stem+".companion.held.json"),[&](auto &out) {
    out<<"{\"record\":"<<index<<",\"commandId\":"<<command<<",\"completion\":"<<completion
      <<",\"status\":"<<status<<",\"irq\":"<<irq<<",\"irqAsserted\":true,\"legacyStatus\":0,\"bytes\":0"
      <<",\"satp\":"<<satp<<",\"geometryRetired\":true,\"companionReadLine\":"<<plan.companion_line
      <<",\"companionHeldReadCycles\":"<<held_cycles<<",\"companionReadFaults\":"
      <<read_faults-geometry.result.physical_read_faults
      <<",\"readBusBytes\":"<<completed.read_bus_bytes-before.read_bus_bytes<<"}\n";
  });
  const auto trace=session/(stem+".companion.retire");
  wait_input(trace,session,timeout);
  for(const auto &action:Retirement::read(trace.string(),false,false,true).actions)bus.action(action);
  verify_paired_vm(bus,satp);
  const auto retired_status=bus.read(GPU_REG_UCMD_STATUS),retired_irq=bus.read(GPU_REG_IRQ);
  require(retired_status==GPU_UCMD_STATUS_READY && retired_irq==GPU_IRQ_ENABLE &&
    !sim.model->io_m_irq && agent.drained(),"compute fence retirement did not leave the pair drained");
  traffic_unchanged(completed,agent.traffic);
  atomic_json(session/(stem+".companion.retired.json"),[&](auto &out) {
    out<<"{\"record\":"<<index<<",\"commandId\":"<<command<<",\"satp\":"<<satp
      <<",\"status\":"<<retired_status<<",\"irq\":"<<retired_irq<<",\"geometryPending\":false}\n";
  });
}

inline void append_joint_memory(Memory &memory,PtePages &ptes,uint32_t satp,
    const std::filesystem::path &session,const std::filesystem::path &upload_path,
    const std::filesystem::path &pte_path,std::chrono::milliseconds timeout) {
  wait_input(upload_path,session,timeout);
  wait_input(pte_path,session,timeout);
  const auto upload=Memory::read(upload_path.string());
  require(!upload.ranges.empty() && !memory.ranges.empty() &&
    upload.ranges.front().start>=memory.ranges.back().end &&
    std::all_of(upload.ranges.begin(),upload.ranges.end(),[](const auto &r) {return !((r.start|r.end)&4095);}),
    "joint geometry append uploads must extend the original allocation set");

  std::ifstream wire(pte_path,std::ios::binary);
  magic(wire,"OGGFPTE1");
  const auto asid=(satp>>GPU_SATP_ASID_SHIFT)&GPU_SATP_ASID_MASK;
  const uint64_t root=uint64_t(satp&0x3fffffu)<<12;
  require(asid && ptes.satps.count(satp),"joint geometry append lacks its original protected address space");
  std::map<uint64_t,uint32_t> additions;
  while(wire.peek()!=EOF) {
    const auto address=read_le(wire,4);
    const uint32_t pte=read_le(wire,4);
    const uint64_t page=address&~uint64_t(4095),target=uint64_t(pte>>10)<<12;
    const auto owner=ptes.page_asids.find(page);
    require(owner!=ptes.page_asids.end() && owner->second==std::set<uint32_t>{asid} &&
      !PtePages::word(memory,address) && !(pte&0x20),"joint geometry append would replace or escape the original mappings");
    const unsigned access=pte&15;
    require(page==root ? access==1 && upload.contains_line(target) :
      (access==3 || access==7 || access==11) && (memory.contains_line(target) || upload.contains_line(target)),
      "joint geometry append mapping lacks its page or protected permissions");
    require(additions.size()<1u<<20 && additions.emplace(address,pte).second,
      "joint geometry append has too many or duplicate PTEs");
  }
  require(!additions.empty(),"joint geometry append has no new mappings");
  memory.append_disjoint(upload);
  for(const auto &[address,pte]:additions)
    for(unsigned n=0;n<4;++n)memory.byte(address+n,uint8_t(pte>>(8*n)));
  ptes.observe_satp(memory,satp);
}

template<class Sim,class CaptureType>
std::pair<uint64_t,uint64_t> active_records(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,Memory &memory,
    const std::filesystem::path &output,const std::filesystem::path &session,
    const CaptureType &first,uint64_t count,std::ostream &report=std::cout,
    std::chrono::milliseconds response_timeout=std::chrono::minutes(5),PtePages *pte=nullptr,
    bool continuation=false,bool watchdog=false) {
  ProfileObservation profile;
  if constexpr(CaptureType::geometry_completion)(void)probe_joint_geometry_profile(sim,agent,bus);
  else if constexpr(!CaptureType::joint_completion)profile=probe_profile(sim,agent,bus);
  std::optional<native_frame::ExecutionProgress> progress;
  if constexpr(CaptureType::joint_completion)progress.emplace(output);
  uint64_t completed_read_faults=0, completed_write_faults=0;
  for(uint64_t n=0;n<count;n++) {
    const auto stem="record-"+std::to_string(n);
    if(n)wait_input(session/(stem+".capture"),session,response_timeout);
    const auto capture=n?CaptureType::read((session/(stem+".capture")).string(),true):first;
    if (n && continuation) {
      const auto satp=owner_enqueued_satp(capture);
      // Preceding maintenance may use the kernel's ASID-0 identity root.
      require(pte && satp==owner_enqueued_satp(first) && pte->satps.count(satp) && agent.drained() &&
        std::all_of(pte->satps.begin(),pte->satps.end(),[satp](auto observed) {
          return observed==satp || !((observed>>GPU_SATP_ASID_SHIFT)&GPU_SATP_ASID_MASK);
        }),"joint geometry continuation requires the original drained address space");
      append_joint_memory(memory,*pte,satp,session,session/(stem+".append.memory"),
        session/(stem+".append.ptes"),response_timeout);
      const auto baseline=output/(stem+".before.memory");
      const auto unpublished=baseline.string()+".tmp";
      memory.write(unpublished);
      std::filesystem::rename(unpublished,baseline);
    }
    if constexpr(CaptureType::joint_completion) {
      require(std::equal(first.discovery.begin(),first.discovery.end(),capture.discovery.begin(),capture.discovery.end(),
        [](const auto &a,const auto &b){return a.address==b.address && a.value==b.value;}),
        "joint capture changed the bound device discovery within a session");
    }else match_profile(capture,profile);
    verify_readonly(memory,memory,capture.writable);
    if(pte)pte->observe(memory,capture);
    uint64_t read_fault_line=0;
    std::optional<GeometryPairPlan> pair;
    std::function<unsigned()> submit;
    if constexpr(CaptureType::geometry_completion) {
      require(bool(capture.companion)==bool(first.companion),"geometry session mixed single and paired records");
      if(capture.companion) {
        const auto path=session/(stem+".pair.plan");
        wait_input(path,session,response_timeout);
        pair=read_geometry_pair_plan(path,capture);
        if(capture.cancel_read || capture.uniform_read_fault!=JointUniformReadFault::none)
          require(pair->geometry_first && !pair->companion_fault,
            "paired geometry fault or cancellation requires a held healthy compute read");
        require(pair->patch_reply==GeometryPairPlan::PatchReply::none ||
          (!capture.cancel_read && capture.uniform_read_fault==JointUniformReadFault::none),
          "patch reply holds require an original draw without AXI fault injection");
        submit=[&] {
          if(pair->patch_reply!=GeometryPairPlan::PatchReply::none)
            return submit_pair_with_held_patch_reply(sim,agent,bus,capture,*pair,session,stem,n,response_timeout,0);
          if(pair->geometry_first)return submit_pair_with_held_compute(agent,bus,capture,*pair,read_fault_line);
          return submit_geometry_pair(sim,agent,bus,capture,*pair,session,stem,n,response_timeout);
        };
      }
    }
    if constexpr(CaptureType::joint_completion) {
      if(capture.cancel_read) {
        cancel_joint_read(sim,agent,bus,memory,capture,output,session,n,response_timeout,
          pair ? pair->companion_line : 0,watchdog);
        continue;
      }
      if(bool(capture.uniform_read_fault)) {
        const auto path=session/(stem+".uniform-fault.plan");
        wait_input(path,session,response_timeout);
        std::ifstream plan(path,std::ios::binary);
        magic(plan,"OGJFP001");
        read_fault_line=joint_read_line(plan,capture);
      }
    }
    if(progress)progress->begin(stem,n+1,count,capture.max_cycles,
      native_frame::progress_counters(0,bus.cycles,agent.traffic));
    const auto pending_compute_read=pair && pair->geometry_first ? pair->companion_line : 0;
    auto held=hold_record(sim,agent,bus,memory,capture,true,progress?&*progress:nullptr,
      read_fault_line,submit,pending_compute_read);
    if(submit && !pending_compute_read)agent.disarm_response_hold();
    atomic_json(session/(stem+".held.json"),[&](auto &out){held_json(out,held.result,n,capture.command_id);});
    wait_input(session/(stem+".retire"),session,response_timeout);
    const auto retirement=Retirement::read((session/(stem+".retire")).string(),
        CaptureType::joint_completion,CaptureType::geometry_completion);
    const auto result=retire_record(sim,agent,bus,memory,capture,held,&retirement);
    completed_read_faults+=result.physical_read_faults+held.companion_read_faults;
    completed_write_faults+=result.physical_write_faults;
    memory.write((output/(stem+".memory")).string());
    atomic_json(session/(stem+".retired.json"),[&](auto &out){report_record(result,n,capture.command_id,bus.cycles,out);});
    report_record(result,n,capture.command_id,bus.cycles,report);
    if constexpr(CaptureType::geometry_completion)
      if(pending_compute_read)retire_held_compute(sim,agent,bus,memory,capture,*pair,held,
        session,stem,n,response_timeout);
    if(progress)progress->finish(native_frame::progress_counters(result.cycles,bus.cycles,agent.traffic));
  }
  return {completed_read_faults,completed_write_faults};
}
template<class Sim>
void cleanup_records(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,Memory &memory,
    const std::filesystem::path &session,const PtePages &pte,uint64_t count,
    std::chrono::milliseconds timeout=std::chrono::minutes(5),uint64_t completed_read_faults=0,
    uint64_t completed_write_faults=0,uint32_t required_idle_asid=0) {
  require(agent.traffic.read_faults==completed_read_faults && agent.traffic.write_faults==completed_write_faults,
    "cleanup began with unexpected physical fault history");
  wait_input(session/"cleanup.begin",session,timeout);
  {
    std::ifstream in(session/"cleanup.begin",std::ios::binary);magic(in,"OGCLB001");
    require(read_le(in,4)==count && in.peek()==EOF,"cleanup authorization lost the complete record set");
  }
  Memory expected=memory;const auto traffic=agent.traffic;
  unsigned sequence=0;uint64_t clears=0,shootdowns=0;bool context_closed=false;
  bool idle_flushed=false;
  for(;;) {
    const auto stem="cleanup-"+std::to_string(sequence);
    const auto trace=session/(stem+".trace"),done=session/"cleanup.done";
    const auto deadline=std::chrono::steady_clock::now()+timeout;
    while(!std::filesystem::exists(trace) && !std::filesystem::exists(done)) {
      require(!std::filesystem::exists(session/"error"),"original driver cleanup failed");
      require(std::chrono::steady_clock::now()<deadline,"original driver cleanup batch timed out");
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if(std::filesystem::exists(done)) {
      wait_input(done,session,timeout);
      std::ifstream in(done,std::ios::binary);magic(in,"OGCLD001");
      require(read_le(in,4)==sequence && sequence && in.peek()==EOF,"cleanup done crossed an unacknowledged batch");
      require(!std::filesystem::exists(trace),"cleanup left a batch after its final marker");break;
    }
    require(!context_closed,"cleanup issued work after its final context shutdown");
    wait_input(trace,session,timeout);const auto batch=Cleanup::read(trace.string());pte.validate_scope(batch,&memory);
    const bool closing=batch.closes_context();
    require(agent.drained() && !sim.model->io_m_irq,"cleanup starts before native retirement drained");
    bus.begin_record(1000000);
    for(const auto &a:batch.actions) {
      if(a.kind==Kind::pte_clear){pte.clear(expected,a);pte.clear(memory,a);++clears;}
      else {
        bus.action(a);
        shootdowns+=a.kind==Kind::write && a.address==GPU_REG_UCMD_TLB_FLUSH;
        if(required_idle_asid && a.kind==Kind::write && a.address==GPU_REG_UCMD_TLB_FLUSH &&
           a.value!=GPU_TLB_FLUSH_FULL &&
           ((a.value>>GPU_TLB_FLUSH_ASID_SHIFT)&GPU_TLB_FLUSH_ASID_MASK)==required_idle_asid) {
          require(!idle_flushed && pte.empty_roots.count(required_idle_asid),"invalid idle peer shootdown");
          idle_flushed=true;
        }
      }
    }
    for(unsigned n=0;n<8;n++)bus.step();
    const auto status=bus.read(GPU_REG_UCMD_STATUS),irq=bus.read(GPU_REG_IRQ);
    require(status==GPU_UCMD_STATUS_READY && irq==GPU_IRQ_ENABLE && !sim.model->io_m_irq && agent.drained(),
      "cleanup did not retire idle, drained and IRQ-free on the live DUT");
    if(closing) {
      require(!bus.read(GPU_REG_UCMD_VECTOR_SATP) && !bus.read(GPU_REG_UCMD_INSTRUCTION_SATP),
        "final context shutdown did not publish both bare SATPs on the actual DUT");
      context_closed=true;
    }
    traffic_unchanged(traffic,agent.traffic);
    require(agent.traffic.read_faults==completed_read_faults && agent.traffic.write_faults==completed_write_faults,
      "cleanup encountered new external memory faults");
    atomic_json(session/(stem+".observed"),[&](auto &out) {
      out.write("OGCLA001",8);for(uint32_t v:{sequence,status,irq,0u,1u})write_le(out,v,4);
    });
    require(sequence<65535,"cleanup exceeded its batch bound");++sequence;
  }
  require(clears && shootdowns && context_closed,"cleanup lacks real owner revocation or final context shutdown");
  require(!required_idle_asid || idle_flushed,"cleanup omitted the original idle peer ASID");
  pte.revoked(memory);verify_readonly(expected,memory,{});
  atomic_json(session/"cleanup.json",[&](auto &out) {
    out<<"{\"phase\":\"cleanup\",\"ownerCleanupObserved\":true,\"contextCleanupObserved\":true,\"records\":"<<count
      <<",\"batches\":"<<sequence<<",\"pteClears\":"<<clears<<",\"shootdowns\":"<<shootdowns
      <<",\"resetCount\":1,\"ramReplaced\":false,\"imagesPreserved\":true,\"externalDrained\":true,"
        "\"sourceQualificationRequired\":true,\"clockQualified\":false,\"fpsQualified\":false}\n";
  });
}
template<class Sim>
void active_joint_feedback(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,Memory &memory,
    const std::filesystem::path &output,const std::filesystem::path &session,std::chrono::milliseconds timeout,
    bool append,bool vertex=false) {
  const auto profile=probe_joint_geometry_profile(sim,agent,bus);
  const auto magic=vertex ? OPENGPU_JOINT_GEOMETRY_PROFILE_SAMPLE_INPUT_MAGIC :
    OPENGPU_JOINT_GEOMETRY_PROFILE_FEEDBACK_MAGIC;
  require(std::any_of(profile.begin(),profile.end(),[magic](const auto &word) {
    return word.address==OPENGPU_JOINT_GEOMETRY_PROFILE_BASE &&
      word.value==magic;
  }),"feedback draw does not match its geometry profile");

  constexpr uint32_t control_opcode=GPU_UCMD_OP_TRANSFORM_FEEDBACK;
  const uint32_t draw_opcode=vertex ? GPU_UCMD_OP_NATIVE_BINNED_RENDER : GPU_UCMD_OP_TESSELLATION;
  const auto detail_address=[vertex](unsigned word) {
    return vertex ? OPENGPU_NATIVE_BINNED_COMPLETION_BASE+4*word : joint_geometry_detail_address(word);
  };
  struct Phase {uint32_t opcode,action;};
  const Phase phases[]={{control_opcode,OPENGPU_TF_ACTION_BEGIN},{draw_opcode,0},
    {control_opcode,OPENGPU_TF_ACTION_PAUSE},{control_opcode,OPENGPU_TF_ACTION_EVICT},{0,0},
    {control_opcode,OPENGPU_TF_ACTION_RESTORE},{control_opcode,OPENGPU_TF_ACTION_RESUME},{draw_opcode,0},
    {control_opcode,OPENGPU_TF_ACTION_PAUSE},{control_opcode,OPENGPU_TF_ACTION_EVICT},{0,0}};
  std::map<uint32_t,uint32_t> staged;
  PtePages ptes;
  uint32_t root=0,context=0,program=0,cookie=0;
  uint64_t control_page=0,checkpoint_hold=0;
  std::array<uint32_t,3> checkpoint_result{};
  for(uint32_t phase=0;phase<(append ? std::size(phases) : 5);++phase) {
    const auto [opcode,action]=phases[phase];
    if(phase==5) {
      require(agent.drained() && !sim.model->io_m_irq,"feedback append preceded the first draw drain");
      append_joint_memory(memory,ptes,root,session,session/"feedback-append.memory",session/"feedback-append.ptes",timeout);
      memory.write((output/"record-1.before.memory").string());
    }
    const std::string stem="feedback-"+std::to_string(phase);
    const auto command_path=session/(stem+".request");
    wait_input(command_path,session,timeout);
    const auto step=JointFeedbackStep::read(command_path,vertex);
    require(step.phase==phase && step.opcode==opcode,"joint feedback phase order changed");
    ptes.observe_tables(memory,step.actions);
    bus.begin_record(10000000);
    for(size_t i=0;i<step.actions.size()-bool(step.opcode);++i) {
      const auto &action=step.actions[i];
      bus.action(action);
      if(action.kind==Kind::write)staged[action.address]=action.value;
    }

    const bool control=step.opcode==control_opcode;
    if(step.opcode) {
      require(staged.at(GPU_REG_UCMD_OPCODE)==step.opcode && staged.at(GPU_REG_UCMD_ID)==step.command,
        "feedback command staging does not match the request");
      require(agent.drained() && !sim.model->io_m_irq &&
        bus.read(GPU_REG_UCMD_STATUS)==GPU_UCMD_STATUS_READY,"feedback started before the previous command drained");
      if(control) {
        if(!phase) {
          control_page=step.physical;
          context=step.control_word(OPENGPU_TF_CONTEXT_WORD);
          cookie=step.control_word(OPENGPU_TF_COOKIE_WORD);
          program=step.control_word(OPENGPU_TF_PROGRAM_WORD);
          root=step.control_word(OPENGPU_TF_ROOT_WORD);
        } else if(action==OPENGPU_TF_ACTION_RESTORE) {
          require(step.physical!=control_page &&
            (step.control_word(OPENGPU_TF_LAYOUT_FLAGS_WORD)&OPENGPU_TF_LAYOUT_PAUSED),
            "feedback restore requires a second private record and a paused checkpoint");
          for(unsigned n=OPENGPU_TF_OFFSETS_WORD;n<=OPENGPU_TF_STATE_STATUS_WORD;++n)
            require(step.control_word(n)==PtePages::word(memory,control_page+4*n),
              "feedback restore did not consume the first DUT checkpoint");
          control_page=step.physical;
        }
        const uint32_t source=staged.at(GPU_REG_UCMD_SOURCE);
        const uint64_t root_page=uint64_t(root&0x3fffffu)<<12;
        const auto next=PtePages::word(memory,root_page+4*uint64_t(source>>22));
        require((root&GPU_SATP_ENABLE) && (next&15)==1,"feedback record has no Sv32 table");
        const auto leaf=PtePages::word(memory,(uint64_t(next>>10)<<12)+4*((source>>12)&1023));
        require(!(source&4095) && (leaf&15)==7 && (uint64_t(leaf>>10)<<12)==step.physical,
          "feedback record is outside the driver's RW/NX mapping");
        require(step.physical==control_page && memory.contains_line(step.physical) &&
          step.control_word(OPENGPU_TF_ACTION_WORD)==action &&
          step.control_word(OPENGPU_TF_ROOT_WORD)==root &&
          step.control_word(OPENGPU_TF_CONTEXT_WORD)==context &&
          step.control_word(OPENGPU_TF_COOKIE_WORD)==cookie &&
          step.control_word(OPENGPU_TF_PROGRAM_WORD)==program &&
          staged.at(GPU_REG_UCMD_WIDTH)==context && staged.at(GPU_REG_UCMD_HEIGHT)==cookie &&
          staged.at(GPU_REG_UCMD_SOURCE_STRIDE)==program &&
          staged.at(GPU_REG_UCMD_BYTES)==OPENGPU_TF_RECORD_BYTES && !staged.at(GPU_REG_UCMD_FLAGS),
          "feedback control lost the accepted scope");
        for(size_t i=0;i<step.control.size();++i)memory.byte(step.physical+i,step.control[i]);
      } else {
        const auto flags=staged.at(GPU_REG_UCMD_FLAGS);
        require((flags&GPU_UCMD_FLAG_FEEDBACK_CAPTURE) &&
          !(flags&~(GPU_UCMD_FLAG_FEEDBACK_CAPTURE|GPU_UCMD_FLAG_RASTER_DISCARD)),
          "invalid feedback capture flags");
        if(vertex)
          require(staged.at(GPU_REG_UCMD_WIDTH)==context && staged.at(GPU_REG_UCMD_HEIGHT)==program &&
            staged.at(GPU_REG_UCMD_SOURCE_STRIDE)==cookie && !staged.at(GPU_REG_UCMD_DEST_STRIDE) &&
            bool(flags&GPU_UCMD_FLAG_RASTER_DISCARD)==(phase==7),"vertex draw lost its feedback scope or discard");
        else
          require(staged.at(GPU_REG_UCMD_GRID_X)==program && staged.at(GPU_REG_UCMD_GRID_Y)==cookie &&
            staged.at(GPU_REG_UCMD_HEIGHT)==context,"geometry draw lost the feedback scope");
      }
      require(bus.read(GPU_REG_UCMD_VECTOR_SATP)==root && bus.read(GPU_REG_UCMD_INSTRUCTION_SATP)==root,
        "feedback and geometry use different address spaces");
      const bool hold=control && action==OPENGPU_TF_ACTION_EVICT;
      const auto before_ack=agent.held_write_cycles();
      const auto checkpoint_traffic=agent.traffic;
      if(hold)agent.arm_response_hold(ResponseChannel::write,step.physical+128,step.physical+192);
      bus.action(step.actions.back());
      if(hold) {
        while(agent.held_write_cycles()==before_ack) {
          require(!sim.model->io_m_irq,"feedback eviction did not wait for its checkpoint store");
          bus.step();
        }
        require(agent.traffic.writes-checkpoint_traffic.writes==8 &&
          agent.traffic.acknowledgements-checkpoint_traffic.acknowledgements==7,
          "feedback eviction commit line preceded acknowledgement of the other lines");
        for(unsigned n=0;n<32;++n) {
          require(!sim.model->io_m_irq && !(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION),
            "feedback eviction completed before the held checkpoint acknowledgement");
          bus.step();
        }
        checkpoint_hold=agent.held_write_cycles()-before_ack;
        agent.release_response_hold();
      }
      while(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION))bus.wait_before_status_poll(32);
      require(agent.drained() && sim.model->io_m_irq,"feedback completed before AXI drain or IRQ");
      if(hold)agent.disarm_response_hold();
    }
    const auto status=bus.read(GPU_REG_UCMD_STATUS),completion=bus.read(GPU_REG_UCMD_COMPLETION);
    const auto low=bus.read(GPU_REG_UCMD_COMPLETION_BYTES_LO),high=bus.read(GPU_REG_UCMD_COMPLETION_BYTES_HI);
    const auto irq=bus.read(GPU_REG_IRQ);
    std::vector<uint32_t> result(vertex ? OPENGPU_NATIVE_BINNED_COMPLETION_WORDS :
      OPENGPU_JOINT_GEOMETRY_COMPLETION_WORDS);
    if(step.opcode) {
      require(GPU_UCMD_COMPLETION_ID(completion)==step.command &&
        GPU_UCMD_COMPLETION_OPCODE(completion)==step.opcode && GPU_UCMD_COMPLETION_SUCCESS(completion) &&
        !GPU_UCMD_COMPLETION_STATUS(completion) && irq==(GPU_IRQ_ENABLE|GPU_IRQ_PENDING),
        "feedback completion did not match the active command");
      if(control && action==OPENGPU_TF_ACTION_EVICT)checkpoint_result={completion,low,high};
      if(!control) {
        for(unsigned n=0;n<result.size();++n)result[n]=bus.read(detail_address(n));
        if(vertex)
          require(result[OPENGPU_NATIVE_BINNED_COMPLETION_MAGIC_WORD]==OPENGPU_NATIVE_BINNED_COMPLETION_MAGIC &&
            result[OPENGPU_NATIVE_BINNED_COMPLETION_CONTEXT_WORD]==context &&
            result[OPENGPU_NATIVE_BINNED_COMPLETION_PASS_WORD]==(phase==1 ? 1u : 2u) &&
            result[OPENGPU_NATIVE_BINNED_COMPLETION_GENERATION_WORD]==(phase==1 ? 1u : 2u),
            "vertex feedback completion belongs to a different draw");
      }
    } else {
      // POP clears validity and the detail words. The raw completion retains
      // the last result until another command overwrites it.
      require(status==GPU_UCMD_STATUS_READY && irq==GPU_IRQ_ENABLE &&
        !sim.model->io_m_irq && agent.drained() && !agent.traffic.read_faults && !agent.traffic.write_faults &&
        std::array{completion,low,high}==checkpoint_result && checkpoint_hold>=32,
        "feedback retirement did not drain or lost the evicted completion");
      for(unsigned n=0;n<result.size();++n)
        require(!bus.read(detail_address(n)),"feedback POP retained stale draw detail");
      memory.write((output/("record-"+std::to_string(phase==4 ? 0 : 1)+".memory")).string());
    }
    atomic_json(session/(stem+".response"),[&](auto &out) {
      out.write("OGGFACK1",8);
      for(uint32_t word:{phase,step.opcode,step.command,status,completion,low,high,irq})write_le(out,word,4);
      if(control)for(size_t i=0;i<step.control.size();++i)out.put(char(memory.byte(step.physical+i)));
      else if(step.opcode)for(uint32_t word:result)write_le(out,word,4);
    });
  }
  cleanup_records(sim,agent,bus,memory,session,ptes,append ? 2 : 1,timeout);
}
} // namespace native_owner
