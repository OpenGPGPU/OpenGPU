#pragma once
#define OPENGPU_FLASHSIM_NATIVE 1
// Common native and ARTI driver interface. Bound checks require a model
// generated with FlashSim's --assertions option and separate qualification.
#include "dut.h"
#include "verilated.h"
#include <cstdint>
#ifdef OPENGPU_FLASHSIM_ARTI
#include <cstdio>
#include <cstdlib>
#include <exception>
#endif
class FlashSimHostAdapter : public GpuHostSystemAxiDut {
  uint8_t last_clock = 0;
  template<class T>
  static auto drive_model_clock(T &dut, uint8_t value, int)
      -> decltype(dut.io_s_axi_aclk = value, void()) { dut.io_s_axi_aclk = value; }
  // Older implicit-clock models omit the clock member entirely.
  template<class T> static void drive_model_clock(T &, uint8_t, long) {}
  template<class T>
  static auto evaluate_sram_presence(T &dut, int)
      -> decltype(dut.eval_macroModelsPresent(), void()) {
    dut.eval_macroModelsPresent();
  }
  template<class T> static void evaluate_sram_presence(T &, long) {}
  template<class T>
  static auto evaluate_counters(T &dut, int)
      -> decltype(dut.eval_io_performance_system_cycles(), void()) {
    dut.eval_io_performance_system_cycles();
    dut.eval_io_performance_fragmentPhaseWorkerCycles_0();
    dut.eval_io_performance_fragmentPhaseWorkerCycles_1();
    dut.eval_io_performance_fragmentPhaseWorkerCycles_2();
    dut.eval_io_performance_fragmentPhaseWorkerCycles_3();
    dut.eval_io_performance_fragmentPhaseWorkerCycles_4();
    dut.eval_io_performance_fragmentPhaseWorkerCycles_5();
  }
  template<class T> static void evaluate_counters(T &, long) {}
public:
  uint8_t io_s_axi_aclk = 0;
  uint32_t io_m_axi_rdata[8] = {};
  uint32_t io_m_axi_wdata[8] = {};
  explicit FlashSimHostAdapter(VerilatedContext *, const char * = nullptr) {}
  // Evaluate lazy monitoring outputs without advancing the clock.
  template<class T = GpuHostSystemAxiDut>
  void sample_performance() {
    auto &dut = static_cast<T &>(*this);
    dut.eval_io_performance_system_activeCuCycles();
    dut.eval_io_performance_stagingOutstandingCycles();
    dut.eval_io_performance_stagingBlockedCycles();
    dut.eval_io_performance_fragmentOutputBlockedCycles();
    dut.eval_io_performance_payloadSpills();
  }
  template<class T = GpuHostSystemAxiDut>
  auto sample_joint_patch_reply() -> decltype(static_cast<T *>(nullptr)->eval_io_jointPatchReplies_reply_valid(), void()) {
    auto &dut = static_cast<T &>(*this);
    dut.eval_io_jointPatchReplies_reply_valid();
    dut.eval_io_jointPatchReplies_reply_bits_source();
    dut.eval_io_jointPatchReplies_reply_bits_invocation();
    dut.eval_io_jointPatchReplies_reply_bits_result_status();
    dut.eval_io_jointPatchReplies_reply_bits_result_data();
    dut.eval_io_jointPatchReplies_replyAccepted();
    dut.eval_io_jointPatchReplies_inputSealed();
  }
  void final() {}
#ifdef OPENGPU_FLASHSIM_ARTI
  // ARTI enters the C++ model through QEMU's C callbacks. Preserve the
  // failing assertion without unwinding through the C event loop.
  void eval() noexcept {
    try {
      evaluate();
    } catch (const std::exception &error) {
      std::fprintf(stderr, "FlashSim ARTI evaluation failed: %s\n", error.what());
      std::fflush(stderr);
      std::abort();
    }
  }
#else
  void eval() { evaluate(); }
#endif
private:
  void evaluate() {
    static_assert(sizeof(GpuHostSystemAxiDut::io_m_axi_rdata) == 32, "H6 read width");
    static_assert(sizeof(GpuHostSystemAxiDut::io_m_axi_wdata) == 32, "H6 write width");
    drive_model_clock(static_cast<GpuHostSystemAxiDut &>(*this), io_s_axi_aclk, 0);
    for (unsigned i = 0; i < 4; ++i)
      GpuHostSystemAxiDut::io_m_axi_rdata[i] = uint64_t(io_m_axi_rdata[2*i]) |
                                               (uint64_t(io_m_axi_rdata[2*i+1]) << 32);
    if (!last_clock && io_s_axi_aclk) tick();
    else poke_inputs();
    last_clock = io_s_axi_aclk;
    eval_io_s_axi_awready();
    eval_io_s_axi_wready();
    eval_io_s_axi_bvalid();
    eval_io_s_axi_bresp();
    eval_io_s_axi_arready();
    eval_io_s_axi_rvalid();
    eval_io_s_axi_rresp();
    eval_io_s_axi_rdata();
    eval_io_m_axi_arvalid();
    eval_io_m_axi_araddr();
    eval_io_m_axi_arid();
    eval_io_m_axi_arlen();
    eval_io_m_axi_arsize();
    eval_io_m_axi_arburst();
    eval_io_m_axi_awvalid();
    eval_io_m_axi_awaddr();
    eval_io_m_axi_awid();
    eval_io_m_axi_awlen();
    eval_io_m_axi_awsize();
    eval_io_m_axi_awburst();
    eval_io_m_axi_wvalid();
    eval_io_m_axi_wlast();
    eval_io_m_axi_wstrb();
    eval_io_m_axi_wdata();
    eval_io_m_axi_rready();
    eval_io_m_axi_bready();
    eval_io_m_irq();
#ifdef OPENGPU_FLASHSIM_ARTI_OBSERVER
    // The Linux memory observer reads the full address attributes and
    // completion state on the pre-edge sample. FlashSim outputs are lazy.
    eval_io_m_axi_awcache();
    eval_io_m_axi_awprot();
    eval_io_m_axi_awlock();
    eval_io_m_axi_awqos();
    eval_io_m_axi_arcache();
    eval_io_m_axi_arprot();
    eval_io_m_axi_arlock();
    eval_io_m_axi_arqos();
    eval_io_s_axi_rlast();
    eval_io_performance_activeComputeUnits();
#endif
#ifndef OPENGPU_FLASHSIM_ARTI
    // The ARTI bridge only samples the buses and IRQ. Keep the extra
    // lazy performance outputs for standalone simulations.
    auto &dut = static_cast<GpuHostSystemAxiDut &>(*this);
    evaluate_sram_presence(dut, 0);
    evaluate_counters(dut, 0);
#endif
    for (unsigned i = 0; i < 4; ++i) {
      io_m_axi_wdata[2*i] = uint32_t(GpuHostSystemAxiDut::io_m_axi_wdata[i]);
      io_m_axi_wdata[2*i+1] = uint32_t(GpuHostSystemAxiDut::io_m_axi_wdata[i] >> 32);
    }
  }
};
// ARTI's generated bridge and the native driver share this source-level API.
using VGpuHostSystemAxi = FlashSimHostAdapter;
