// The GPU sweep's host-side face: plain C++, no CUDA types, so any file
// may include it. Only the implementation (sweep_cuda.cu) needs nvcc.
//
// The bars must be the bar file's own layout — stock-major, every stock
// the same length — which is why the interface takes a base pointer and a
// stride instead of per-stock spans: the mmap'd file IS the host buffer,
// with no marshalling between disk and device.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "itchbook/bars.hpp"
#include "itchbook/strategy.hpp"
#include "itchbook/sweep.hpp"

namespace itchbook {

struct GpuSweepReport {
  std::vector<SweepResult> results;  // stock-major, same layout as run_sweep
  bool pinned;        // whether the host bars could be page-locked for DMA
  double pin_s;       // cost of page-locking them
  double upload_s;    // copy-engine busy time, summed over chunks
  double kernel_s;    // kernel busy time, summed over chunks
  double download_s;  // device -> host, the results
  double total_s;     // wall clock, end to end; uploads and kernels overlap,
                      // so this is less than the busy times' sum
};

// Runs the whole sweep on the GPU. Throws std::runtime_error on any CUDA
// failure. Results are bit-identical to run_sweep over the same bars: the
// kernel calls the same strategy_step the CPU does, on integers.
//
// chunk_stocks sets the ping-pong granularity; the default keeps each
// chunk's upload a few hundred megabytes. Tests pass something tiny to
// force many chunks over little data.
GpuSweepReport run_sweep_cuda(const Bar* bars, std::uint32_t stock_count,
                              std::uint32_t bars_per_stock,
                              std::span<const StrategyParams> params,
                              std::uint32_t chunk_stocks = 1024);

}  // namespace itchbook
