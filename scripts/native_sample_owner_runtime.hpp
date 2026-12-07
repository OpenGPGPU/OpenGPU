#pragma once
#include "native_sample_owner_capture.hpp"
#include "native_owner_runtime.hpp"
#include <functional>
#include <sstream>

namespace native_owner {
template<class Sim>
ProfileObservation probe_sample_profile(Sim &sim,Agent &agent,ReplayBus<Sim> &bus) {
  ProfileObservation result;result.factory=sample_owner_factory();
  const auto id=bus.read(GPU_REG_ID),caps=bus.read(GPU_REG_CAPABILITIES);
  require((id&0xffff0000u)==0x47550000u && (id&0xffffu)>=GPU_ABI_COMPUTE_RESOURCE_VERSION &&
    (caps&required_owner_caps)==required_owner_caps,"sample profile requires a protected command ABI");
  for(const auto &word:SampleCapture::profile()) {
    const auto actual=bus.read(word.address);
    require(actual==word.value,"actual DUT lacks the exact complete sample owner");
    result.words.push_back({word.address,actual});
  }
  result.registers={{GPU_REG_ID,id},{GPU_REG_CAPABILITIES,caps}};
  for(uint32_t address:std::array<uint32_t,3>{{GPU_REG_BIN_CAPABILITY_PTR,0x320,GPU_REG_SHADER_CONFIG}})
    result.registers.push_back({address,bus.read(address)});
  auto discovery=result.words;discovery.insert(discovery.end(),result.registers.begin(),result.registers.end());
  SampleCapture::validate_discovery(discovery);
  require(!(bus.read(GPU_REG_UCMD_STATUS)&GPU_UCMD_STATUS_COMPLETION) && !sim.model->io_m_irq &&
    agent.drained() && !agent.traffic.reads && !agent.traffic.writes,"sample probe encountered active work");
  return result;
}
inline void sample_profile_json(std::ostream &out,const ProfileObservation &profile) {
  require(profile.factory==sample_owner_factory(),"sample profile factory changed");
  auto discovery=profile.words;discovery.insert(discovery.end(),profile.registers.begin(),profile.registers.end());
  SampleCapture::validate_discovery(discovery);
  out<<"{\"schema\":\"opengpu-native-sample-owner-profile-v1\",\"ownerProfile\":\""
    <<owner_factory_id(profile.factory)<<"\",\"ownerResourceStage\":\""<<owner_factory_stage(profile.factory)<<"\","
    "\"ownerResourceVersion\":2,\"fullResourceQualification\":false,\"words\":[";
  for(size_t n=0;n<profile.words.size();++n)out<<(n?",":"")<<"{\"address\":"
    <<profile.words[n].address<<",\"value\":"<<profile.words[n].value<<"}";
  out<<"],\"registers\":[";
  for(size_t n=0;n<profile.registers.size();++n)out<<(n?",":"")<<"{\"address\":"
    <<profile.registers[n].address<<",\"value\":"<<profile.registers[n].value<<"}";
  out<<"],\"resetCount\":1,\"sourceQualificationRequired\":true,\"gpuExecution\":false,"
    "\"clockQualified\":false,\"fpsQualified\":false}\n";
}
inline void sample_receipt_json(std::ostream &out,const RecordResult &result,uint32_t command_id,
    uint64_t cycles,bool retired=false,unsigned record=0) {
  std::ostringstream base;
  if(retired)report_record(result,record,command_id,cycles,base);
  else held_json(base,result,record,command_id);
  auto text=base.str();require(text.size()>=2 && text.substr(text.size()-2)=="}\n","invalid native receipt encoding");
  text.resize(text.size()-2);
  out<<text<<",\"schema\":\"opengpu-native-sample-owner-"<<(retired?"retired":"held")<<"-v1\","
    "\"ownerProfile\":\""<<owner_factory_id(sample_owner_factory())<<"\",\"resetCount\":1";
  if(!retired)out<<",\"clockQualified\":false,\"fpsQualified\":false";
  out<<"}\n";
}

inline std::string subsequent_sample_capture(const std::filesystem::path &path,
    const std::filesystem::path &session,std::chrono::milliseconds timeout) {
  wait_input(path,session,timeout);
  const auto bytes=std::filesystem::file_size(path);
  require(bytes>0 && bytes<=2097152,"sample capture exceeds its bounded admission wire");
  std::ifstream input(path,std::ios::binary);
  std::string data(bytes,'\0');
  input.read(&data[0],std::streamsize(bytes));
  require(input.gcount()==std::streamsize(bytes) && input.peek()==EOF,
    "sample capture changed while being read");
  return data;
}

inline void admit_sample_capture(const std::filesystem::path &path,const std::filesystem::path &session,
    std::chrono::milliseconds timeout,unsigned record,const std::string &data) {
  wait_input(path,session,timeout);
  std::ifstream admission(path,std::ios::binary);
  magic(admission,"OGNGA001");
  require(read_le(admission,4)==record && read_le(admission,4)==data.size(),
    "sample admission changed the record or capture size");
  for(unsigned char byte:data)require(read_le(admission,1)==byte,"sample admission changed capture bytes");
  require(admission.peek()==EOF,"sample admission has trailing bytes");
}

inline SampleCapture continue_sample_record(Memory &memory,PtePages &pte,const Agent &agent,
    const Capture &previous,const std::filesystem::path &output,const std::filesystem::path &session,
    std::chrono::milliseconds timeout,unsigned index) {
  const auto stem="record-"+std::to_string(index);
  const auto data=subsequent_sample_capture(session/(stem+".capture"),session,timeout);
  std::istringstream parsed(data);
  auto capture=SampleCapture::read(parsed,true);
  const auto satp=owner_enqueued_satp(capture);
  require(satp==owner_enqueued_satp(previous) && capture.command_id!=previous.command_id && agent.drained(),
    "continued sample command must follow its original draw in the same drained context");
  append_joint_memory(memory,pte,satp,session,session/(stem+".append.memory"),
    session/(stem+".append.ptes"),timeout);
  const auto baseline=output/(stem+".before.memory");
  const auto temporary=baseline.string()+".tmp";
  memory.write(temporary);
  std::filesystem::rename(temporary,baseline);
  admit_sample_capture(session/(stem+".admit"),session,timeout,index,data);
  return capture;
}

template<class Sim>
void run_sample_record(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,Memory &memory,PtePages &pte,
    const ProfileObservation &profile,const SampleCapture &capture,const std::filesystem::path &output,
    const std::filesystem::path &session,std::chrono::milliseconds timeout,unsigned index,unsigned count,
    native_frame::ExecutionProgress *progress) {
  const auto stem="record-"+std::to_string(index);
  match_profile(capture,profile);
  verify_readonly(memory,memory,capture.writable);
  pte.observe(memory,capture);
  if(progress)progress->begin(stem,index+1,count,capture.max_cycles,
    native_frame::progress_counters(0,bus.cycles,agent.traffic));
  auto held=hold_record(sim,agent,bus,memory,capture,true,progress);
  atomic_json(session/(stem+".held.json"),[&](auto &out){
    sample_receipt_json(out,held.result,capture.command_id,bus.cycles,false,index);
  });
  wait_input(session/(stem+".retire"),session,timeout);
  const auto retirement=Retirement::read((session/(stem+".retire")).string());
  const auto result=retire_record(sim,agent,bus,memory,capture,held,&retirement);
  memory.write((output/(stem+".memory")).string());
  atomic_json(session/(stem+".retired.json"),[&](auto &out){
    sample_receipt_json(out,result,capture.command_id,bus.cycles,true,index);
  });
  if(progress)progress->finish(native_frame::progress_counters(result.cycles,bus.cycles,agent.traffic));
}

template<class Sim>
void active_sample_owner(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,Memory &memory,
    const SampleCapture &first,const std::filesystem::path &output,const std::filesystem::path &session,
    std::chrono::milliseconds timeout,const std::function<uint64_t()> &after_retirement={},
    bool continued=false) {
  first.validate(true);
  const auto profile=probe_sample_profile(sim,agent,bus);
  const unsigned count=continued?2:1;
  std::optional<native_frame::ExecutionProgress> progress;
  if(continued)progress.emplace(output);
  PtePages pte;
  run_sample_record(sim,agent,bus,memory,pte,profile,first,output,session,timeout,0,count,progress?&*progress:nullptr);
  if(continued) {
    const auto second=continue_sample_record(memory,pte,agent,first,output,session,timeout,1);
    run_sample_record(sim,agent,bus,memory,pte,profile,second,output,session,timeout,1,count,&*progress);
  }
  const auto expected_write_faults=after_retirement?after_retirement():0;
  // The live producer may request PTE release only after the controller has
  // independently checked stored samples, images, GNY2 and all original bytes.
  cleanup_records(sim,agent,bus,memory,session,pte,count,timeout,0,expected_write_faults);
}

template<class Sim>
void active_joint_then_sample(Sim &sim,Agent &agent,ReplayBus<Sim> &bus,Memory &memory,
    const JointGeometryCapture &first,const std::filesystem::path &output,const std::filesystem::path &session,
    std::chrono::milliseconds timeout) {
  require(!first.companion && !first.cancel_read && !first.write_fault &&
    first.uniform_read_fault==JointUniformReadFault::none && !first.patch_status,
    "shared-context replay requires an ordinary successful joint geometry draw");
  const auto profile=probe_sample_profile(sim,agent,bus);
  PtePages pte;
  const auto [read_faults,write_faults]=active_records(sim,agent,bus,memory,output,session,first,1,std::cout,timeout,&pte);
  const auto second=continue_sample_record(memory,pte,agent,first,output,session,timeout,1);
  native_frame::ExecutionProgress progress(output);
  run_sample_record(sim,agent,bus,memory,pte,profile,second,output,session,timeout,1,2,&progress);
  cleanup_records(sim,agent,bus,memory,session,pte,2,timeout,read_faults,write_faults);
}
} // namespace native_owner
