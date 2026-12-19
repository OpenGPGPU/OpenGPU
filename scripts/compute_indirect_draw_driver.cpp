// One shared DUT executes a compute producer, cache publication and optional draw.
#define OPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE 1
#define OPENGPU_COMPUTE_OWNER_LIBRARY 1
#include "compute_owner_driver.cpp"
#include "compute_owner_phase.hpp"
#include "native_sample_owner_runtime.hpp"

namespace {
using namespace compute_owner;

void finish_buffer_producer(Simulation &sim,Agent &agent,ReplayBus<Simulation> &bus,Memory &memory,
    const ComputeCapture &dispatch,const compute_phase::Originals &originals,uint64_t physical,uint64_t bytes,
    const PtePages &ptes,const std::filesystem::path &session,std::chrono::milliseconds timeout) {
  wait_input(session/"cleanup.begin",session,timeout);
  std::ifstream begin(session/"cleanup.begin",std::ios::binary);
  magic(begin,"OGCLB001");
  require(read_le(begin,4)==1 && begin.peek()==EOF,"incorrect indirect producer cleanup request");
  Memory expected=memory;const auto traffic=agent.traffic;
  unsigned sequence=0,clears=0,shootdowns=0;
  bool published=false,closed=false;
  for(;;) {
    const auto stem="cleanup-"+std::to_string(sequence);
    const auto trace=session/(stem+".trace"),done=session/"cleanup.done";
    const auto deadline=std::chrono::steady_clock::now()+timeout;
    while(!std::filesystem::exists(trace) && !std::filesystem::exists(done)) {
      require(!std::filesystem::exists(session/"error") && std::chrono::steady_clock::now()<deadline,
          "indirect producer cleanup failed or timed out");
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if(std::filesystem::exists(done)) {
      std::ifstream receipt(done,std::ios::binary);magic(receipt,"OGCLD001");
      require(read_le(receipt,4)==sequence && receipt.peek()==EOF && !std::filesystem::exists(trace),
          "indirect producer finished across an unacknowledged batch");
      break;
    }
    require(!closed && agent.drained() && !sim.model->io_m_irq,"indirect producer batch starts with live work");
    wait_input(trace,session,timeout);
    std::ifstream wire(trace,std::ios::binary);
    const auto batch=compute_phase::Batch::read(wire,"OGCLN001");
    const auto submits=std::count_if(batch.actions.begin(),batch.actions.end(),[](const auto &action) {
      return action.kind==Kind::write && action.address==GPU_REG_UCMD_SUBMIT;
    });
    Cleanup scope{batch.actions};
    if(submits) {
      require(!published && submits==1,"expected one buffer publication");
      // The physical invalidate may reprogram the current VM without a
      // shootdown. Only an idempotent pair before the submit is permitted.
      compute_phase::Batch publication;
      unsigned repeated_satps=0;
      bool submitted=false;
      for(const auto &action:batch.actions) {
        if(action.kind==Kind::write) {
          if(action.address==GPU_REG_UCMD_VECTOR_SATP || action.address==GPU_REG_UCMD_INSTRUCTION_SATP) {
            const unsigned bit=action.address==GPU_REG_UCMD_VECTOR_SATP?1u:2u;
            require(!submitted && !action.mask && !(repeated_satps&bit) &&
                ptes.satps.count(action.value) && action.value==bus.read(action.address),
                "publication switched the active VM instead of reasserting it");
            repeated_satps|=bit;
            continue;
          }
          if(action.address==GPU_REG_UCMD_SOURCE)
            require(action.value==physical,"publication changed the original buffer GEM");
          if(action.address==GPU_REG_UCMD_BYTES)
            require(action.value==bytes,"publication changed the original buffer span");
          submitted|=action.address==GPU_REG_UCMD_SUBMIT;
        }
        publication.actions.push_back(action);
      }
      require(!repeated_satps || (repeated_satps==3 &&
          bus.read(GPU_REG_UCMD_VECTOR_SATP)==bus.read(GPU_REG_UCMD_INSTRUCTION_SATP)),
          "publication reasserted only one SATP");
      scope=publication.revocations(originals,dispatch.writable);
      published=true;
    }else scope.validate();
    ptes.validate_scope(scope,&memory);
    closed=scope.closes_context();
    bus.begin_record(dispatch.max_cycles);
    for(const auto &action:batch.actions) {
      if(action.kind==Kind::pte_clear){ptes.clear(expected,action);ptes.clear(memory,action);++clears;}
      else {
        bus.action(action);
        shootdowns+=action.kind==Kind::write && action.address==GPU_REG_UCMD_TLB_FLUSH;
      }
    }
    for(unsigned n=0;n<8;n++)bus.step();
    const auto status=bus.read(GPU_REG_UCMD_STATUS),irq=bus.read(GPU_REG_IRQ);
    require(status==GPU_UCMD_STATUS_READY && irq==GPU_IRQ_ENABLE && !sim.model->io_m_irq && agent.drained(),
        "indirect producer batch did not retire idle, drained and IRQ-free");
    if(closed)require(!bus.read(GPU_REG_UCMD_VECTOR_SATP) && !bus.read(GPU_REG_UCMD_INSTRUCTION_SATP),
        "indirect producer did not publish both bare SATPs");
    traffic_unchanged(traffic,agent.traffic);
    verify_readonly(expected,memory,{});
    atomic_json(session/(stem+".observed"),[&](auto &out) {
      out.write("OGCLA001",8);
      for(uint32_t value:{sequence,status,irq,0u,1u})write_le(out,value,4);
    });
    require(++sequence<65536,"indirect producer exceeded its cleanup batch bound");
  }
  require(published && closed && clears && shootdowns,"incomplete indirect producer publication or cleanup");
  ptes.revoked(memory);
  atomic_json(session/"cleanup.json",[&](auto &out) {
    out<<"{\"phase\":\"cleanup\",\"ownerCleanupObserved\":true,\"contextCleanupObserved\":true,\"records\":1"
       <<",\"batches\":"<<sequence<<",\"pteClears\":"<<clears<<",\"shootdowns\":"<<shootdowns
       <<",\"resetCount\":1,\"ramReplaced\":false,\"imagesPreserved\":true,\"externalDrained\":true"
       <<",\"sourceQualificationRequired\":true,\"clockQualified\":false,\"fpsQualified\":false}\n";
  });
}

void replay_buffer_producer(int argc,char **argv,const std::filesystem::path &output,
    const std::filesystem::path &session,std::chrono::milliseconds timeout,bool draw_indirect) {
  const auto compute=draw_indirect?session/"compute":session,graphics=session/"graphics";
  const auto compute_output=draw_indirect?output/"compute":output,graphics_output=output/"graphics";
  require(std::filesystem::create_directory(output),"buffer producer requires a fresh output directory");
  if(draw_indirect)
    require(std::filesystem::create_directory(compute_output) && std::filesystem::create_directory(graphics_output),
        "indirect draw requires fresh compute and graphics directories");
  wait_input(compute/"union.memory",compute,timeout);
  wait_input(compute/"record-0.capture",compute,timeout);
  wait_input(compute/"originals.bytes",compute,timeout);
  const auto dispatch=ComputeCapture::read((compute/"record-0.capture").string());
  const auto originals=compute_phase::Originals::read((compute/"originals.bytes").string());
  auto memory=Memory::read((compute/"union.memory").string());
  originals.verify(memory,dispatch.command_id,0,0);
  PtePages compute_ptes;
  dispatch.observe_contexts(memory,compute_ptes);
  const uint64_t bytes=draw_indirect?8192:64;
  const auto buffer=std::find_if(originals.objects.begin(),originals.objects.end(),[&](const auto &object) {
    if(draw_indirect)return object.bytes.size()==bytes && originals.publication(object.physical,bytes,dispatch.writable);
    return std::any_of(dispatch.writable.begin(),dispatch.writable.end(),[&](const auto &range) {
      return range.first==object.physical && range.end==range.first+bytes;
    }) && originals.publication(object.physical,bytes,dispatch.writable);
  });
  require(buffer!=originals.objects.end(),"compute did not bind the original output range");

  Simulation sim(argc,argv);sim.reset(Simulation::SramPresence::functional);
  Agent agent(memory);ReplayBus<Simulation> bus(sim,agent,100000);
  const auto sample_profile=probe_sample_profile(sim,agent,bus);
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

  finish_buffer_producer(sim,agent,bus,memory,dispatch,originals,buffer->physical,bytes,compute_ptes,compute,timeout);
  if(!draw_indirect) {
    sim.model->final();
    return;
  }
  memory.write((compute_output/"cleanup.memory").string());

  wait_input(graphics/"union.memory",graphics,timeout);
  wait_input(graphics/"record-0.capture",graphics,timeout);
  memory.append_disjoint(Memory::read((graphics/"union.memory").string()));
  const auto baseline=graphics_output/"record-0.before.memory";
  const auto pending=baseline.string()+".tmp";
  memory.write(pending);
  std::filesystem::rename(pending,baseline);
  const auto draw=SampleCapture::read((graphics/"record-0.capture").string(),true);
  PtePages graphics_ptes;
  native_frame::ExecutionProgress progress(graphics_output);
  run_sample_record(sim,agent,bus,memory,graphics_ptes,sample_profile,draw,graphics_output,graphics,timeout,0,1,&progress);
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
    const bool draw=argc==4 && std::string(argv[1])=="--active-indirect-draw";
    require(draw || (argc==4 && std::string(argv[1])=="--active-ssbo-publication"),
      "usage: compute_indirect_draw_driver --active-indirect-draw|--active-ssbo-publication NEW_OUTPUT SESSION");
    replay_buffer_producer(argc,argv,argv[2],argv[3],compute_response_timeout(),draw);return 0;
  }catch(const std::exception &e) {std::cerr<<"indirect draw replay failed: "<<e.what()<<'\n';return 1;}
}
