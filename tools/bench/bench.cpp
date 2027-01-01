#include <chrono>
#include <cstdio>
#include "ego_faces.h"
int main() {
  using namespace ego::faces;
  static uint8_t buf[kFrameBytes];
  reset(0, 7);
  setIntensity(100);
  setExpressionByName("car_mil");
  for (int i = 0; i < 200; ++i) { update(i * 33u); render(i * 33u, buf); }
  const int N = 20000;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < N; ++i) { update((uint32_t)(i * 33)); render((uint32_t)(i * 33), buf); }
  auto t1 = std::chrono::steady_clock::now();
  const double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / N;
  std::printf("update+render: %.2f us/frame (host, -O2)\n", us);
  return 0;
}
