FROM ubuntu:24.04

ARG BUILD_REVISION=unknown
LABEL org.opencontainers.image.title="Agrarian MiningRate GPU QA"
LABEL org.opencontainers.image.description="Reusable Ubuntu/OpenCL build environment for isolated Agrarian GPU mining-rate regression tests"
LABEL org.opencontainers.image.source="https://github.com/pacificao/agrarian-core"
LABEL org.opencontainers.image.revision="$BUILD_REVISION"

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential ca-certificates libboost-dev ocl-icd-opencl-dev opencl-headers \
        pkg-config python3 qt6-base-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /qa
COPY miningrate_opencl_loopback.py /qa/miningrate_opencl_loopback.py
ENTRYPOINT ["python3", "/qa/miningrate_opencl_loopback.py"]
