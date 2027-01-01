// The CUDA sweep: every (stock, parameter set) pair gets its own thread.
//
// One backtest is sequential and stays on one thread; the parallelism is
// that there are four million of them. The launch shape follows the data:
//
//   block x = one stock      thread x = parameter sets, strided
//
// Every thread of a block walks the SAME bars in lockstep — at each time
// step the whole warp loads one 16-byte Bar from the same address, which
// the hardware turns into a single broadcast. Measured on a T4, that
// serves bars faster than DRAM could if every thread fetched its own,
// which is why there is no shared-memory staging here: the first version
// was profiled, and the bus, not the kernel, was the bottleneck.
//
// So the optimization work went to the bus instead. The day of bars is
// split into chunks and ping-ponged across two device buffers: while the
// kernel backtests chunk k, the copy engine uploads chunk k+1, and end to
// end the upload hides behind the compute it feeds — measured on a T4,
// total time fell from the sum of the two to the larger of the two.
// Pinning the bars in place is also attempted (cudaHostRegister,
// read-only, for DMA instead of staged copies), but drivers may refuse
// file-backed pages — the T4 box did — so it is best effort and the
// report says which you got. The overlap is what carried the win.
//
// The strategy code is the same strategy_step/strategy_close the CPU
// backtester runs — integer arithmetic, so "same" means bit-identical,
// and the tests compare the two backtesters result for result.
#include <cuda_runtime.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "sweep_cuda.hpp"

namespace itchbook {
namespace {

// Every CUDA call either succeeds or names the call that did not.
void check(cudaError_t err, const char* what) {
  if (err != cudaSuccess) {
    throw std::runtime_error(std::string(what) + ": " + cudaGetErrorString(err));
  }
}

// RAII for the four device-side resources this file uses: the GPU
// analogue of MappedFile's reset().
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

class Stream {
 public:
  Stream() { check(cudaStreamCreate(&s_), "cudaStreamCreate"); }
  ~Stream() { cudaStreamDestroy(s_); }
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  cudaStream_t get() noexcept { return s_; }

 private:
  cudaStream_t s_;
};

class Event {
 public:
  Event() { check(cudaEventCreate(&e_), "cudaEventCreate"); }
  ~Event() { cudaEventDestroy(e_); }
  Event(const Event&) = delete;
  Event& operator=(const Event&) = delete;
  cudaEvent_t get() noexcept { return e_; }

 private:
  cudaEvent_t e_;
};

// Pins existing host memory for the object's lifetime, so copies from it
// are DMA. Pinning can fail (some drivers refuse file-backed mappings);
// that is a speed question, not a correctness one, so it downgrades to
// "not pinned" instead of throwing, and the report says which happened.
class HostPin {
 public:
  HostPin(const void* p, std::size_t bytes) {
    const auto start = std::chrono::steady_clock::now();
    pinned_ = cudaHostRegister(const_cast<void*>(p), bytes, cudaHostRegisterReadOnly) ==
              cudaSuccess;
    if (!pinned_) cudaGetLastError();  // swallow the error state
    seconds_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    p_ = p;
  }
  ~HostPin() {
    if (pinned_) cudaHostUnregister(const_cast<void*>(p_));
  }
  HostPin(const HostPin&) = delete;
  HostPin& operator=(const HostPin&) = delete;

  bool pinned() const noexcept { return pinned_; }
  double seconds() const noexcept { return seconds_; }

 private:
  const void* p_ = nullptr;
  bool pinned_ = false;
  double seconds_ = 0;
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
                              std::span<const StrategyParams> params,
                              std::uint32_t chunk_stocks) {
  const auto wall_start = std::chrono::steady_clock::now();
  GpuSweepReport report{};
  report.results.resize(std::size_t{stock_count} * params.size());
  if (report.results.empty()) return report;

  const HostPin pin(bars, std::size_t{stock_count} * bars_per_stock * sizeof(Bar));
  report.pinned = pin.pinned();
  report.pin_s = pin.seconds();

  DeviceBuffer<StrategyParams> d_params(params.size());
  DeviceBuffer<SweepResult> d_out(report.results.size());
  check(cudaMemcpy(d_params.get(), params.data(), d_params.bytes(), cudaMemcpyHostToDevice),
        "upload params");

  // Two bar buffers to ping-pong between the copy engine and the kernel.
  DeviceBuffer<Bar> d_bars[2] = {
      DeviceBuffer<Bar>(std::size_t{chunk_stocks} * bars_per_stock),
      DeviceBuffer<Bar>(std::size_t{chunk_stocks} * bars_per_stock),
  };
  Stream copy_stream, exec_stream;
  Event buffer_free[2];  // the kernel is done reading this buffer
  Event buffer_full[2];  // the copy engine is done filling it

  const std::uint32_t chunks = (stock_count + chunk_stocks - 1) / chunk_stocks;
  std::vector<Event> copy_t(2 * chunks), exec_t(2 * chunks);  // begin/end pairs

  for (std::uint32_t k = 0; k < chunks; ++k) {
    const int buf = int(k % 2);
    const std::uint32_t first = k * chunk_stocks;
    const std::uint32_t count = std::min(chunk_stocks, stock_count - first);

    // Copy engine: wait until the kernel has left this buffer, refill it.
    check(cudaStreamWaitEvent(copy_stream.get(), buffer_free[buf].get()), "wait free");
    check(cudaEventRecord(copy_t[2 * k].get(), copy_stream.get()), "record");
    check(cudaMemcpyAsync(d_bars[buf].get(), bars + std::size_t{first} * bars_per_stock,
                          std::size_t{count} * bars_per_stock * sizeof(Bar),
                          cudaMemcpyHostToDevice, copy_stream.get()),
          "upload bars");
    check(cudaEventRecord(copy_t[2 * k + 1].get(), copy_stream.get()), "record");
    check(cudaEventRecord(buffer_full[buf].get(), copy_stream.get()), "record full");

    // Kernel: wait until this buffer is filled, backtest its stocks.
    check(cudaStreamWaitEvent(exec_stream.get(), buffer_full[buf].get()), "wait full");
    check(cudaEventRecord(exec_t[2 * k].get(), exec_stream.get()), "record");
    sweep_kernel<<<count, 128, 0, exec_stream.get()>>>(
        d_bars[buf].get(), bars_per_stock, d_params.get(),
        static_cast<std::uint32_t>(params.size()),
        d_out.get() + std::size_t{first} * params.size());
    check(cudaGetLastError(), "sweep_kernel launch");
    check(cudaEventRecord(exec_t[2 * k + 1].get(), exec_stream.get()), "record");
    check(cudaEventRecord(buffer_free[buf].get(), exec_stream.get()), "record free");
  }
  check(cudaDeviceSynchronize(), "sweep");

  // The per-chunk times add up to engine-busy time; the chunks themselves
  // overlapped, which is why total_s is less than their sum.
  for (std::uint32_t k = 0; k < chunks; ++k) {
    float ms = 0;
    check(cudaEventElapsedTime(&ms, copy_t[2 * k].get(), copy_t[2 * k + 1].get()), "copy time");
    report.upload_s += ms / 1000.0;
    check(cudaEventElapsedTime(&ms, exec_t[2 * k].get(), exec_t[2 * k + 1].get()), "exec time");
    report.kernel_s += ms / 1000.0;
  }

  const auto dl_start = std::chrono::steady_clock::now();
  check(cudaMemcpy(report.results.data(), d_out.get(), d_out.bytes(), cudaMemcpyDeviceToHost),
        "download results");
  const auto wall_end = std::chrono::steady_clock::now();
  report.download_s = std::chrono::duration<double>(wall_end - dl_start).count();
  report.total_s = std::chrono::duration<double>(wall_end - wall_start).count();
  return report;
}

}  // namespace itchbook
