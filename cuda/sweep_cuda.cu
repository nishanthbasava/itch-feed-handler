// The CUDA sweep: every (stock, parameter set) pair gets its own thread.
//
// One backtest is sequential and stays on one thread; the parallelism is
// that there are four million of them. The launch shape follows the data:
//
//   block x = one stock      thread x = parameter sets, strided
//
// Every thread of a block walks the SAME bars in lockstep — at each time
// step the whole warp loads one 16-byte Bar from the same address, which
// the hardware turns into a single broadcast. That access pattern is why
// the bar file is stock-major AoS, and why this first version already has
// a sensible memory story with no shared-memory staging yet (that is the
// next commit, measured against this one).
//
// The strategy code is the same strategy_step/strategy_close the CPU
// backtester runs — integer arithmetic, so "same" means bit-identical,
// and the tests compare the two backtesters result for result.
#include <cuda_runtime.h>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "sweep_cuda.hpp"

namespace itchbook {
namespace {

// Every CUDA call either succeeds or names the call that did not.
void check(cudaError_t err, const char* what) {
  if (err != cudaSuccess) {
    throw std::runtime_error(std::string(what) + ": " + cudaGetErrorString(err));
  }
}

// An RAII device allocation: the GPU analogue of MappedFile's reset().
template <typename T>
class DeviceBuffer {
 public:
  explicit DeviceBuffer(std::size_t count) : count_(count) {
    check(cudaMalloc(&data_, count * sizeof(T)), "cudaMalloc");
  }
  ~DeviceBuffer() { cudaFree(data_); }
  DeviceBuffer(const DeviceBuffer&) = delete;
  DeviceBuffer& operator=(const DeviceBuffer&) = delete;

  T* get() noexcept { return data_; }
  std::size_t bytes() const noexcept { return count_ * sizeof(T); }

 private:
  T* data_ = nullptr;
  std::size_t count_;
};

// A stopwatch made of CUDA events, so it measures device time, not the
// host's view of it.
class GpuTimer {
 public:
  GpuTimer() {
    check(cudaEventCreate(&start_), "cudaEventCreate");
    check(cudaEventCreate(&stop_), "cudaEventCreate");
  }
  ~GpuTimer() {
    cudaEventDestroy(start_);
    cudaEventDestroy(stop_);
  }
  GpuTimer(const GpuTimer&) = delete;
  GpuTimer& operator=(const GpuTimer&) = delete;

  void begin() { check(cudaEventRecord(start_), "cudaEventRecord"); }
  double end() {
    check(cudaEventRecord(stop_), "cudaEventRecord");
    check(cudaEventSynchronize(stop_), "cudaEventSynchronize");
    float ms = 0;
    check(cudaEventElapsedTime(&ms, start_, stop_), "cudaEventElapsedTime");
    return ms / 1000.0;
  }

 private:
  cudaEvent_t start_;
  cudaEvent_t stop_;
};

__global__ void sweep_kernel(const Bar* bars, std::uint32_t bars_per_stock,
                             const StrategyParams* params, std::uint32_t param_count,
                             SweepResult* out) {
  const Bar* series = bars + std::size_t{blockIdx.x} * bars_per_stock;
  for (std::uint32_t p = threadIdx.x; p < param_count; p += blockDim.x) {
    const StrategyParams prm = params[p];
    StrategyState s;
    for (std::uint32_t t = 0; t < bars_per_stock; ++t) {
      strategy_step(prm, series[t], s);
    }
    strategy_close(s);
    out[std::size_t{blockIdx.x} * param_count + p] = SweepResult{s.cash, s.trades, 0};
  }
}

}  // namespace

GpuSweepReport run_sweep_cuda(const Bar* bars, std::uint32_t stock_count,
                              std::uint32_t bars_per_stock,
                              std::span<const StrategyParams> params) {
  GpuSweepReport report{};
  report.results.resize(std::size_t{stock_count} * params.size());
  if (report.results.empty()) return report;

  DeviceBuffer<Bar> d_bars(std::size_t{stock_count} * bars_per_stock);
  DeviceBuffer<StrategyParams> d_params(params.size());
  DeviceBuffer<SweepResult> d_out(report.results.size());

  GpuTimer timer;
  timer.begin();
  check(cudaMemcpy(d_bars.get(), bars, d_bars.bytes(), cudaMemcpyHostToDevice), "upload bars");
  check(cudaMemcpy(d_params.get(), params.data(), d_params.bytes(), cudaMemcpyHostToDevice),
        "upload params");
  report.upload_s = timer.end();

  // 128 threads covers the whole warp-scheduling menu while letting small
  // parameter grids still fill a block's worth of work per stock.
  timer.begin();
  sweep_kernel<<<stock_count, 128>>>(d_bars.get(), bars_per_stock, d_params.get(),
                                     static_cast<std::uint32_t>(params.size()), d_out.get());
  check(cudaGetLastError(), "sweep_kernel launch");
  report.kernel_s = timer.end();

  timer.begin();
  check(cudaMemcpy(report.results.data(), d_out.get(), d_out.bytes(), cudaMemcpyDeviceToHost),
        "download results");
  report.download_s = timer.end();
  return report;
}

}  // namespace itchbook
