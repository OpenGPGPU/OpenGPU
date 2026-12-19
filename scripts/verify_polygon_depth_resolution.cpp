#include <cmath>
#include <cstdint>
#include <cstring>
#include <cfenv>
#include <iostream>

static float number(uint32_t b) { float v; std::memcpy(&v,&b,4); return v; }
static uint32_t bits(float v) { uint32_t b; std::memcpy(&b,&v,4); return b; }
static uint32_t quant(float v, uint32_t n) {
  if(v<=0) return 0;
  if(v>=1) return n;
  return static_cast<uint32_t>(std::nearbyint(static_cast<double>(v)*n));
}
static float first(uint32_t code,uint32_t n) {
  if(code==0) return 0;
  uint32_t b=bits(static_cast<float>((static_cast<double>(code)-0.5)/n));
  while(quant(number(b),n)<code) ++b;
  while(b && quant(number(b-1),n)==code) --b;
  return number(b);
}
static float last(uint32_t code,uint32_t n) {
  if(code==n) return 1;
  uint32_t b=bits(static_cast<float>((static_cast<double>(code)+0.5)/n));
  while(quant(number(b),n)>code) --b;
  while(b<bits(1.f) && quant(number(b+1),n)==code) ++b;
  return number(b);
}
static bool verify(unsigned precision,uint32_t resolution) {
  const uint32_t n=(uint32_t(1)<<precision)-1; const float r=number(resolution);
  uint64_t checks=0;
  for(uint32_t code=0;code<=n;++code) {
    const float lo=first(code,n),hi=last(code,n);
    if(quant(lo,n)!=code || quant(hi,n)!=code) std::abort();
    if(static_cast<double>(lo)+r<=1) {
      volatile float shifted=lo+r;
      ++checks;
      if(quant(shifted,n)==code) {
        std::cout<<"FAIL bits="<<precision<<" r=0x"<<std::hex<<resolution<<" z=0x"<<bits(lo)<<std::dec<<" code="<<code<<" direction=positive\n";
        return false;
      }
    }
    if(static_cast<double>(hi)-r>=0) {
      volatile float shifted=hi-r;
      ++checks;
      if(quant(shifted,n)==code) {
        std::cout<<"FAIL bits="<<precision<<" r=0x"<<std::hex<<resolution<<" z=0x"<<bits(hi)<<std::dec<<" code="<<code<<" direction=negative\n";
        return false;
      }
    }
  }
  std::cout<<"PASS bits="<<precision<<" r=0x"<<std::hex<<resolution<<std::dec<<" cells="<<(uint64_t(n)+1)<<" checks="<<checks<<" positiveAndNegative=true\n";
  return true;
}
// Two equal XY triangles with the same exact FP32 depth translation r have
// identical rounded edge weights, depth differences and division results.
// Their final additions before RNE differ by r. Clipping each sum to its
// own vertex range preserves r and commutes with RNE at FP32 endpoints.
//
// Above cutoff the FP32 spacing is already twice the least set bit of r.
// No vertex and its exact translate can both be represented there. Check
// every reachable low code's complete RNE preimage, including both ties.
static bool translated_planes(unsigned precision, uint32_t resolution, float cutoff) {
  const uint32_t n = (uint32_t(1) << precision) - 1;
  const double r = number(resolution);
  const double spacing = number(bits(cutoff) + 1) - static_cast<double>(cutoff);
  if (std::fmod(r, spacing) != spacing / 2) return false;
  const double maximum_low = number(bits(cutoff) - 1);
  uint32_t code = 0;
  for (; code <= n; ++code) {
    const uint32_t lo = bits(first(code, n));
    const double begin = lo ? (static_cast<double>(number(lo - 1)) + number(lo)) / 2 : 0;
    if (begin > maximum_low) break;
    const uint32_t hi = bits(last(code, n));
    const double end = (static_cast<double>(number(hi)) + number(hi + 1)) / 2;
    if (end - begin >= r) {
      std::cerr << "translation can overlap fixed code " << code << " for D" << precision << '\n';
      return false;
    }
  }
  std::cout << "PASS D" << precision << " translated plane code intervals=" << code << '\n';
  return code == quant(number(bits(cutoff) - 1), n) + 1;
}

int main() {
  if(std::fesetround(FE_TONEAREST)!=0) return 2;
  const bool a=verify(16,0x37804001);
  const bool b=verify(16,0x37804000);
  const bool c=verify(24,0x33c00001);
  const bool d=verify(24,0x33c00000);
  const bool e=verify(24,0x33bfffff);
  const bool translated16 = translated_planes(16, 0x37804001, 0x1p-15f);
  const bool translated24 = translated_planes(24, 0x33c00000, 0.5f);
  return a && !b && c && d && !e && translated16 && translated24 ? 0 : 1;
}
