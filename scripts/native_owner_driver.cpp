// Execute actual native owner captures using the shared owner AXI runtime.
#include "native_owner_runtime.hpp"
#ifdef OPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE
#include "native_sample_visibility_runtime.hpp"
#endif
#include <cstdlib>
#include <type_traits>

static std::chrono::milliseconds native_response_timeout() {
  const char *text=std::getenv("OPENGPU_NATIVE_HOST_TIMEOUT");
  if(!text)return std::chrono::minutes(5);
  constexpr unsigned maximum=86400;
  const char *message="OPENGPU_NATIVE_HOST_TIMEOUT must be within 1..86400 seconds";
  native_owner::require(*text,message);
  unsigned seconds=0;
  for(const char *at=text;*at;++at) {
    native_owner::require(*at>='0' && *at<='9',message);
    const unsigned digit=unsigned(*at-'0');
    native_owner::require(seconds<=(maximum-digit)/10,message);
    seconds=seconds*10+digit;
  }
  native_owner::require(seconds!=0,message);
  return std::chrono::seconds(seconds);
}

int main(int argc,char **argv) {
  try {
    using namespace native_owner;
    const auto response_timeout=native_response_timeout();
    const std::string mode=argc>1?argv[1]:"";
#ifdef OPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE
    if(mode=="--probe-sample-profile") {
      require(argc==3 && !std::filesystem::exists(argv[2]),"usage: native_owner_driver --probe-sample-profile NEW.json");
      Memory memory;Simulation sim(argc,argv);sim.reset(Simulation::SramPresence::functional);Agent agent(memory);
      ReplayBus<Simulation> bus(sim,agent,100000);
      const auto observed=probe_sample_profile(sim,agent,bus);
      atomic_json(argv[2],[&](auto &out){sample_profile_json(out,observed);});
      sim.model->final();return 0;
    }
    const bool continued_sample=mode=="--active-gl-multisample" || mode=="--active-gl-depth-texture";
    if(mode=="--active-owner" || continued_sample || mode=="--active-gl-visibility") {
      const bool visibility=mode=="--active-gl-visibility";
      require(argc==5 || (visibility && argc==6),
        "usage: native_owner_driver MODE INPUT.memory NEW_OUTPUT SESSION [VISIBILITY_SAMPLES]");
      unsigned samples=1;
      if(argc==6) {
        const std::string requested=argv[5];
        require(requested=="1" || requested=="2" || requested=="4","invalid visibility sample count");
        samples=unsigned(requested.front()-'0');
      }
      const std::filesystem::path output=argv[3],session=argv[4];
      require(std::filesystem::is_directory(session) && !std::filesystem::is_symlink(session),
        "invalid native sample session");
      require(!std::filesystem::exists(output),"native sample output already exists");
      wait_input(session/"record-0.capture",session,response_timeout);
      const auto capture=SampleCapture::read((session/"record-0.capture").string(),true);
      Memory memory=Memory::read(argv[2]);verify_readonly(memory,memory,capture.writable);
      require(std::filesystem::create_directory(output),"cannot create native sample output");
      Simulation sim(argc,argv);sim.reset(Simulation::SramPresence::functional);
      Agent agent(memory);ReplayBus<Simulation> bus(sim,agent,100000);
      if(visibility)
        active_sample_visibility(sim,agent,bus,memory,capture,output,session,response_timeout,samples);
      else
        active_sample_owner(sim,agent,bus,memory,capture,output,session,response_timeout,{},continued_sample);
      sim.model->final();return 0;
    }
#endif
    const bool compute_probe=mode=="--probe-compute-profile";
    const bool joint_probe=mode=="--probe-joint-profile";
    const bool joint_geometry_probe=mode=="--probe-joint-geometry-profile";
    if(mode=="--probe-profile" || compute_probe || joint_probe || joint_geometry_probe) {
      require(argc==3,"usage: native_owner_driver --probe[-compute|-joint|-joint-geometry]-profile NEW_OUTPUT.json");
      require(!std::filesystem::exists(argv[2]),"profile output already exists");
      Memory memory;Simulation sim(argc,argv);
      sim.reset(joint_probe || joint_geometry_probe ? Simulation::SramPresence::functional : Simulation::SramPresence::required);
      Agent agent(memory);
      ReplayBus<Simulation> bus(sim,agent,100000);
      std::ostringstream observed;
      if(joint_geometry_probe)joint_geometry_profile_json(observed,probe_joint_geometry_profile(sim,agent,bus));
      else if(joint_probe)joint_profile_json(observed,probe_joint_profile(sim,agent,bus));
      else profile_json(observed,probe_profile(sim,agent,bus,compute_probe),compute_probe);
      std::ofstream output(argv[2],std::ios::binary);require(bool(output),"cannot create profile output");
      output<<observed.str();output.close();require(bool(output),"cannot write profile output");
      sim.model->final();return 0;
    }
#ifdef OPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE
    const bool vertex_feedback=mode=="--active-vertex-feedback-append";
#else
    constexpr bool vertex_feedback=false;
#endif
    const bool feedback_append=mode=="--active-joint-feedback-append" || vertex_feedback;
    if(mode=="--active-joint-feedback" || feedback_append) {
      require(argc==5,"feedback replay requires UNION.memory NEW_OUTPUT_DIR SESSION_DIR");
      const std::filesystem::path output=argv[3],session=argv[4];
      require(std::filesystem::is_directory(session) && !std::filesystem::is_symlink(session),
        "invalid joint feedback session directory");
      require(std::filesystem::create_directory(output),"cannot create joint feedback output directory");
      Memory memory=Memory::read(argv[2]);
      Simulation sim(argc,argv);
      sim.reset(Simulation::SramPresence::functional);
      Agent agent(memory);
      ReplayBus<Simulation> bus(sim,agent,100000);
#ifdef OPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE
      if(vertex_feedback)(void)probe_sample_profile(sim,agent,bus);
#endif
      active_joint_feedback(sim,agent,bus,memory,output,session,response_timeout,feedback_append,vertex_feedback);
      sim.model->final();
      return 0;
    }
    const bool joint=mode=="--active-joint-owner-series";
    const bool continuation=mode=="--active-joint-geometry-continuation";
#ifdef OPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE
    const bool joint_then_sample=mode=="--active-joint-then-sample";
#else
    constexpr bool joint_then_sample=false;
#endif
    const bool watchdog=mode=="--active-joint-geometry-timeout-peer";
    const bool timeout_peer=watchdog || mode=="--active-joint-geometry-scheduler-peer";
    const bool joint_geometry=mode=="--active-joint-geometry-owner-series" || continuation || joint_then_sample || timeout_peer;
    if(mode=="--active-series" || mode=="--active-owner-series" || joint || joint_geometry) {
      const bool cleanup=mode!="--active-series";
      require(argc==6,"usage: native_owner_driver --active[-owner|-joint-owner|-joint-geometry-owner]-series "
          "UNION.memory NEW_OUTPUT_DIR SESSION_DIR COUNT (or --active-joint-geometry-continuation/"
          "--active-joint-then-sample with count 2)");
      size_t used=0;const auto count=std::stoull(argv[5],&used);
      require(used==std::string(argv[5]).size() && count>=((joint || joint_geometry)?1u:2u) && count<=0xffffffffu,"invalid active record count");
      require(!(continuation || joint_then_sample) || count==2,"joint geometry continuation requires two original draws");
      require(!timeout_peer || count==1,"timeout requires one original geometry command");
      const std::filesystem::path output=argv[3],session=argv[4];
      require(std::filesystem::is_directory(session) && !std::filesystem::is_symlink(session),"invalid active session directory");
      require(!std::filesystem::exists(output),"owner replay output already exists");
      Memory memory=Memory::read(argv[2]);
      wait_input(session/"record-0.capture",session,response_timeout);
      const auto first_path=(session/"record-0.capture").string();
      auto run=[&](const auto &first) {
        verify_readonly(memory,memory,first.writable);
        require(std::filesystem::create_directory(output),"cannot create active output directory");
        Simulation sim(argc,argv);
        sim.reset(joint || joint_geometry ? Simulation::SramPresence::functional : Simulation::SramPresence::required);
        Agent agent(memory);ReplayBus<Simulation> bus(sim,agent,100000);
#ifdef OPENGPU_OWNER_SAMPLE_JOINT_GEOMETRY_STAGE
        if constexpr(std::decay_t<decltype(first)>::geometry_completion) {
          if(joint_then_sample) {
            active_joint_then_sample(sim,agent,bus,memory,first,output,session,response_timeout);
            sim.model->final();
            return;
          }
        }
#endif
        PtePages pte;
        uint32_t idle_asid=0;
        if constexpr(std::decay_t<decltype(first)>::geometry_completion) {
          if(timeout_peer) {
            require(first.cancel_read && !first.companion,"timeout requires an isolated held read");
            std::ifstream peer(session/"timeout-peer.vm",std::ios::binary);
            magic(peer,"OGJVM001");
            const uint32_t owner=read_le(peer,4),context=read_le(peer,4);
            const uint32_t active=read_le(peer,4),idle=read_le(peer,4);
            require(peer.peek()==EOF && owner && context && owner!=context && active==owner_enqueued_satp(first),
              "timeout peer does not match the original geometry command");
            const auto root=uint64_t(idle&0x3fffffu)<<12;
            for(const auto &r:first.writable)
              require(r.end<=root || r.first>=root+4096,"timeout peer root aliases a writable view");
            // Observe active roots and child pages before admitting the idle VM.
            pte.observe_tables(memory,first.trace);
            pte.observe_empty(memory,idle);
            idle_asid=(idle>>GPU_SATP_ASID_SHIFT)&GPU_SATP_ASID_MASK;
          }
        }
        const auto [read_faults,write_faults]=active_records(sim,agent,bus,memory,output,session,first,count,std::cout,
          response_timeout,cleanup?&pte:nullptr,continuation,watchdog);
        if(cleanup)cleanup_records(sim,agent,bus,memory,session,pte,count,response_timeout,read_faults,write_faults,idle_asid);
        sim.model->final();
      };
      if(joint_geometry)run(JointGeometryCapture::read(first_path));
      else if(joint)run(JointCapture::read(first_path));
      else run(Capture::read(first_path,true));
      return 0;
    }
    const bool series=argc>1 && std::string(argv[1])=="--series";
    require(series?argc>=6:argc==4,
      "usage: native_owner_driver INPUT.memory INPUT.capture OUTPUT.memory | --series INPUT.memory OUTPUT_DIR CAPTURE... (at least two)");
    const std::filesystem::path output=argv[3];
    require(!std::filesystem::exists(output),"owner replay output already exists");
    std::vector<Capture> captures;
    if(series) for(int n=4;n<argc;++n)captures.push_back(Capture::read(argv[n]));
    else captures.push_back(Capture::read(argv[2]));
    Memory memory=Memory::read(argv[series?2:1]);
    for(const auto &c:captures)verify_readonly(memory,memory,c.writable);
    // All owners must already be prepared and remain mapped/leased in this
    // single exported physical memory. Never load another RAM image or reset
    // between records: either would erase prior outputs or cache/coherence state.
    if(series)require(std::filesystem::create_directory(output),"cannot create owner replay output directory");
    Simulation sim(argc,argv);sim.reset();Agent agent(memory);
    ReplayBus<Simulation> bus(sim,agent,captures.front().max_cycles);
    for(size_t n=0;n<captures.size();++n) {
      const auto result=replay_record(sim,agent,bus,memory,captures[n]);
      memory.write(series?(output/("record-"+std::to_string(n)+".memory")).string():output.string());
      report_record(result,n,captures[n].command_id,bus.cycles);
    }
    sim.model->final();
    return 0;
  } catch(const std::exception &e) {
    std::cerr<<"native owner replay failed: "<<e.what()<<'\n';return 1;
  }
}
