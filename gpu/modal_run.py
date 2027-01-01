# Builds and runs the GPU backtester on a Modal T4, from a machine with no
# NVIDIA hardware at all (this repo is developed on an Apple-silicon Mac).
#
# One-time setup:
#
#   pip install modal && modal setup
#   modal volume create itch-data
#   modal volume put itch-data data/07302019.bars /07302019.bars
#
# Then, from the repository root:
#
#   modal run gpu/modal_run.py                 # build, unit tests, GPU sweep
#   modal run gpu/modal_run.py --check         # also the full CPU-vs-GPU diff
#
# The image compiles the repo with nvcc inside CUDA's official devel image;
# the bar file comes from the volume so the 3.1 GB upload happens once,
# not per run.

import subprocess

import modal

app = modal.App("itch-backtest")

image = (
    modal.Image.from_registry("nvidia/cuda:12.4.1-devel-ubuntu22.04", add_python="3.11")
    .apt_install("g++", "git")
    # Ubuntu 22.04's apt cmake is 3.22; the repo needs >= 3.25. The pip
    # wheel is current and lands on PATH.
    .pip_install("cmake>=3.25")
    .add_local_dir(
        ".",
        remote_path="/repo",
        # The build trees and market data never belong in the image.
        ignore=["build", "cmake-build-*", "data", ".git", ".idea"],
    )
)

data = modal.Volume.from_name("itch-data")


@app.function(image=image, gpu="T4", volumes={"/data": data}, timeout=1800)
def run(check: bool = False) -> None:
    def sh(cmd: str) -> None:
        print(f"+ {cmd}", flush=True)
        subprocess.run(cmd, shell=True, cwd="/repo", check=True)

    sh("cmake -S . -B build/gpu -DCMAKE_BUILD_TYPE=Release")
    sh("cmake --build build/gpu -j $(nproc)")
    # The whole suite: the CUDA differential test runs here, on the GPU.
    sh("ctest --test-dir build/gpu --output-on-failure")
    sh(f"./build/gpu/backtest_gpu /data/07302019.bars {'--check' if check else ''}")


@app.local_entrypoint()
def main(check: bool = False) -> None:
    run.remote(check)
