# Isolated Agrarian GPU MiningRate QA on Unraid

This is a reusable Ubuntu 24.04/OpenCL toolchain image and a loopback-only test
for the first-party GPU worker's local hash-rate estimator. It must never be
pointed at a public pool or mainnet. The test sends only synthetic regtest
Stratum messages over the container's loopback interface and does not open a
wallet or use funds.

Image name: `pacificao/agrarian-miningrate-gpu-qa:ubuntu24.04`

The image contains only the compiler, Qt/OpenCL development headers, and Python;
source and the pinned kernel are mounted read-only per run. Keep the image for
future Agrarian Linux/OpenCL QA. Rebuild it when this Dockerfile or the supported
Ubuntu toolchain changes. Label each build with the reviewed source revision.

From Unraid, after placing the repository checkout at `/mnt/user/appdata/agrarian-miningrate-gpu-qa/source`:

```sh
docker build \
  --build-arg BUILD_REVISION=<reviewed-commit> \
  --label org.opencontainers.image.created=<UTC-date> \
  -t pacificao/agrarian-miningrate-gpu-qa:ubuntu24.04 \
  /mnt/user/appdata/agrarian-miningrate-gpu-qa/source/contrib/unraid-miningrate-gpu-qa
```

Stage the same pinned kernel used by the desktop worker, then run with the repo
mounted read-only and networking disabled:

```sh
mkdir -p /mnt/user/appdata/agrarian-miningrate-gpu-qa/kernel
bash /mnt/user/appdata/agrarian-miningrate-gpu-qa/source/contrib/stage-first-party-pool-worker.sh \
  /path/to/agrarian-pool-worker \
  /mnt/user/appdata/agrarian-miningrate-gpu-qa/kernel/staged
docker run --rm --gpus all --network none \
  --name agrarian-miningrate-gpu-qa \
  --label org.pacificao.purpose="isolated loopback GPU MiningRate regression test" \
  -v /mnt/user/appdata/agrarian-miningrate-gpu-qa/source:/src:ro \
  -v /mnt/user/appdata/agrarian-miningrate-gpu-qa/kernel/staged:/kernel:ro \
  pacificao/agrarian-miningrate-gpu-qa:ubuntu24.04
```

The GPU test performs the worker's Quark-vs-Core startup self-test, then checks
steady-state reported H/s against independently counted 256-hash GPU batches
for 45 seconds. It requires an NVIDIA Docker runtime and an OpenCL-capable GPU.
This validates one real GPU/driver combination, not AMD, Windows, or all OpenCL
devices. All detected shares are local fixture acknowledgements, never payouts.
