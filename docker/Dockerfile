# Build environment for the PS Vita port. Every compile happens inside this image.
FROM vitasdk/vitasdk:latest

# Build FluxGL in scripts/prepare_fluxgl.sh using this shader toolchain.
RUN vdpm vitashark     && \
    vdpm SceShaccCgExt && \
    vdpm mathneon      && \
    vdpm kubridge      && \
    vdpm zlib          && \
    vdpm libpng        || true

ARG VITASHARK_COMMIT=df24065e65098b2d1ac533760109ad4367573f28
RUN git init -q /tmp/vitashark && cd /tmp/vitashark && \
    git remote add origin https://github.com/Rinnegatamante/vitaShaRK && \
    git fetch -q --depth 1 origin $VITASHARK_COMMIT && git checkout -q FETCH_HEAD && \
    make -j"$(nproc)" && make install && \
    rm -rf /tmp/vitashark

# Host-side helpers. The crash-dump symboliser runs in here too, because it
# needs arm-vita-eabi-addr2line and arm-vita-eabi-objdump.
RUN apt-get update && \
    apt-get install -y --no-install-recommends \
        bash python3 python3-pyelftools && \
    rm -rf /var/lib/apt/lists/*

WORKDIR /src
