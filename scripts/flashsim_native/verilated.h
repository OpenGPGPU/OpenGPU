#pragma once
#include <cstdint>
class FlashSimContext {
public:
  void commandArgs(int, const char *const *) {}
  void timeInc(uint64_t) {}
  bool gotFinish() const { return false; }
};
using VerilatedContext = FlashSimContext;
