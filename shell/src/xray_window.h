#pragma once
#include <windows.h>

// Native AI Decision X-Ray Lab window (/xray or launched from Settings > 快速上手).
// Loads the real local zhuin_ffi.dll + model.bin + ZLM1 int8 neural reranker and displays
// live N-gram vs ZLM1 Top-5 comparison, Rank-1 flips, 64-char context, and latency.
int RunXRayWindow(HINSTANCE inst, int show);
