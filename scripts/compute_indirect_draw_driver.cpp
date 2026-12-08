// One shared DUT executes the original compute producer, cache publication and draw.
#define OPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE 1
#define OPENGPU_COMPUTE_OWNER_LIBRARY 1
#include "compute_owner_driver.cpp"
#include "compute_owner_phase.hpp"
#include "native_sample_owner_runtime.hpp"

namespace {
using namespace compute_owner;

void replay_indirect_draw(int argc,char **argv,const std::filesystem::path &output,
    const std::filesystem::path &session,std::chrono::milliseconds timeout) {
  const auto compute=session/"compute",graphics=session/"graphics";
  const auto compute_output=output/"compute",graphics_output=output/"graphics";
  require(std::filesystem::create_directory(output) &&
      std::filesystem::create_directory(compute_output) && std::filesystem::create_directory(graphics_output),
      "indirect draw requires a fresh output directory");
  wait_input(compute/"union.memory",compute,timeout);
  wait_input(compute/"record-0.capture",compute,timeout);
  wait_input(compute/"originals.bytes",compute,timeout);
  const auto dispatch=ComputeCapture::read((compute/"record-0.capture").string());
  const auto originals=compute_phase::Originals::read((compute/"originals.bytes").string());
  auto memory=Memory::read((compute/"union.memory").string());
  originals.verify(memory,dispatch.command_id,0,0);
  PtePages compute_ptes;
  dispatch.observe_contexts(memory,compute_ptes);
  const auto arguments=std::find_if(originals.objects.begin(),originals.objects.end(),[&](const auto &object) {
    return object.bytes.size()==8192 && originals.publication(object.physical,object.bytes.size(),dispatch.writable);
  });
  require(arguments!=originals.objects.end(),"compute did not bind the original argument GEM");

  Simulation sim(argc,argv);sim.reset(Simulation::SramPresence::functional);
  Agent agent(memory);ReplayBus<Simulation> bus(sim,agent,100000);
  auto held=hold_compute(sim,agent,bus,memory,dispatch);
  atomic_json(compute/"record-0.held.json",[&](auto &out){
    compute_json(out,held.result,dispatch.command_id,false,false);
  });
  wait_input(compute/"record-0.retire",compute,timeout);
  const auto result=retire_compute(sim,agent,bus,memory,held,
      ComputeRetirement::read((compute/"record-0.retire").string()));
  memory.write((compute_output/"record-0.memory").string());
  atomic_json(compute_output/"record-0.originals",[&](auto &out){ originals.write_actual(out,memory); });
  atomic_json(compute/"record-0.retired.json",[&](auto &out){
    compute_json(out,result,dispatch.command_id,true,false);
  });

  wait_input(compute/"publication.trace",compute,timeout);
  const auto publication=compute_phase::Batch::read((compute/"publication.trace").string());
  const auto scope=publication.revocations(originals,dispatch.writable);
  require(std::none_of(scope.actions.begin(),scope.actions.end(),[](const auto &action) {
    return action.kind==Kind::write || action.kind==Kind::pte_clear;
  }),"indirect publication changed the active VM");
  unsigned submits=0;
  for(const auto &action:publication.actions) {
    if(action.kind!=Kind::write)continue;
    if(action.address==GPU_REG_UCMD_SOURCE)
      require(action.value==arguments->physical,"publication changed the original argument GEM");
    if(action.address==GPU_REG_UCMD_BYTES)
      require(action.value==arguments->bytes.size(),"publication changed the original argument span");
    submits+=action.address==GPU_REG_UCMD_SUBMIT;
  }
  require(submits==1 && agent.drained() && !sim.model->io_m_irq,
      "publication did not follow one drained compute retirement");
  const auto before=memory;const auto traffic=agent.traffic;
  bus.begin_record(dispatch.max_cycles);
  for(const auto &action:publication.actions)bus.action(action);
  const auto status=bus.read(GPU_REG_UCMD_STATUS),irq=bus.read(GPU_REG_IRQ);
  require(status==GPU_UCMD_STATUS_READY && irq==GPU_IRQ_ENABLE && !sim.model->io_m_irq && agent.drained(),
      "actual argument publication did not retire idle, drained and IRQ-free");
  traffic_unchanged(traffic,agent.traffic);verify_readonly(before,memory,{});
  atomic_json(compute/"publication.observed",[&](auto &out) {
    out.write("OGCDP001",8);
    for(uint32_t value:{status,irq,0u,1u})write_le(out,value,4);
  });
  cleanup_records(sim,agent,bus,memory,compute,compute_ptes,1,timeout);
  memory.write((compute_output/"cleanup.memory").string());

  wait_input(graphics/"union.memory",graphics,timeout);
  wait_input(graphics/"record-0.capture",graphics,timeout);
  memory.append_disjoint(Memory::read((graphics/"union.memory").string()));
  const auto baseline=graphics_output/"record-0.before.memory";
  const auto pending=baseline.string()+".tmp";
  memory.write(pending);
  std::filesystem::rename(pending,baseline);
  const auto draw=SampleCapture::read((graphics/"record-0.capture").string(),true);
  const auto profile=probe_sample_profile(sim,agent,bus);
  PtePages graphics_ptes;
  native_frame::ExecutionProgress progress(graphics_output);
  run_sample_record(sim,agent,bus,memory,graphics_ptes,profile,draw,graphics_output,graphics,timeout,0,1,&progress);
  cleanup_records(sim,agent,bus,memory,graphics,graphics_ptes,1,timeout);
  sim.model->final();
}
} // namespace

int main(int argc,char **argv) {
  try {
    using namespace compute_owner;
    if(argc==3 && std::string(argv[1])=="--probe-profile") {
      probe_compute_owner(argc,argv,Simulation::SramPresence::functional);return 0;
    }
    require(argc==4 && std::string(argv[1])=="--active-indirect-draw",
      "usage: compute_indirect_draw_driver --active-indirect-draw NEW_OUTPUT SESSION");
    replay_indirect_draw(argc,argv,argv[2],argv[3],compute_response_timeout());return 0;
  }catch(const std::exception &e) {std::cerr<<"indirect draw replay failed: "<<e.what()<<'\n';return 1;}
}
