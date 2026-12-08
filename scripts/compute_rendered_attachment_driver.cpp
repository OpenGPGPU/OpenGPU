// Replay an original Gallium draw and an ESSL dispatch on the shared sample owner.
#define OPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE 1
#define OPENGPU_COMPUTE_OWNER_LIBRARY 1
#include "compute_owner_driver.cpp"
#include "native_sample_owner_runtime.hpp"

namespace compute_owner {
void active_rendered_attachment(int argc,char **argv,const std::filesystem::path &output,
    const std::filesystem::path &session,std::chrono::milliseconds timeout) {
  const auto graphics=session/"graphics",compute=session/"compute";
  for(const auto &phase:{graphics,compute})
    require(std::filesystem::is_directory(phase) && !std::filesystem::is_symlink(phase),
      "rendered attachment replay requires both original owner sessions");
  require(std::filesystem::create_directory(output),"rendered attachment output already exists");
  const auto graphics_output=output/"graphics",compute_output=output/"compute";
  require(std::filesystem::create_directory(graphics_output) && std::filesystem::create_directory(compute_output),
    "cannot create rendered attachment output phases");
  wait_input(graphics/"union.memory",graphics,timeout);
  wait_input(graphics/"record-0.capture",graphics,timeout);
  const auto draw=SampleCapture::read((graphics/"record-0.capture").string(),true);
  Memory memory=Memory::read((graphics/"union.memory").string());
  Simulation sim(argc,argv);sim.reset(Simulation::SramPresence::functional);
  Agent agent(memory);ReplayBus<Simulation> bus(sim,agent,100000);
  const auto profile=probe_sample_profile(sim,agent,bus);
  PtePages graphics_ptes;
  native_frame::ExecutionProgress progress(graphics_output);
  run_sample_record(sim,agent,bus,memory,graphics_ptes,profile,draw,graphics_output,graphics,timeout,0,1,&progress);

  wait_input(compute/"union.memory",compute,timeout);
  const auto compute_capture=subsequent_sample_capture(compute/"record-0.capture",compute,timeout);
  std::istringstream capture_stream(compute_capture);
  const auto dispatch=ComputeCapture::read(capture_stream);
  // Append only new compute allocations and PTE pages. The device-written
  // attachment and the still-live graphics mappings remain in this RAM.
  require(agent.drained(),"compute attachment read preceded graphics retirement");
  memory.append_disjoint(Memory::read((compute/"union.memory").string()));
  const auto baseline=compute_output/"record-0.before.memory";
  const auto pending_baseline=baseline.string()+".tmp";
  memory.write(pending_baseline);
  std::filesystem::rename(pending_baseline,baseline);
  admit_sample_capture(compute/"record-0.admit",compute,timeout,0,compute_capture);
  const auto prior=agent.traffic;
  active_compute(sim,agent,bus,memory,dispatch,compute_output,compute,timeout,ImageFailure::none,0,&prior);
  cleanup_records(sim,agent,bus,memory,graphics,graphics_ptes,1,timeout);
  sim.model->final();
}
} // namespace compute_owner

int main(int argc,char **argv) {
  try {
    using namespace compute_owner;
    if(argc==3 && std::string(argv[1])=="--probe-profile") {
      probe_compute_owner(argc,argv,Simulation::SramPresence::functional);return 0;
    }
    require(argc==4 && std::string(argv[1])=="--active-rendered-attachment",
      "usage: compute_rendered_attachment_driver --probe-profile NEW.json | --active-rendered-attachment NEW_OUTPUT_DIR SESSION_DIR");
    active_rendered_attachment(argc,argv,argv[2],argv[3],compute_response_timeout());return 0;
  }catch(const std::exception &e) {std::cerr<<"rendered attachment replay failed: "<<e.what()<<'\n';return 1;}
}
