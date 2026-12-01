# remoteflash relay infrastructure image: remoteflash_master + remoteflash_forwarder.
# Build context is the repository root:
#   docker build -f relay/Dockerfile -t remoteflash-relay .
#
# One image carries both binaries; the compose file (or the command line)
# picks the role. The image only needs libuv and libsodium - no Qt, no FFmpeg.

FROM debian:bookworm-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ cmake make libuv1-dev libsodium-dev ca-certificates \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt ./
COPY cmake/RemoteflashLibuv.cmake ./cmake/
COPY core/include ./core/include
COPY relay ./relay

RUN cmake -B build \
      -DCMAKE_BUILD_TYPE=Release \
      -DREMOTEFLASH_BUILD_HOST=OFF \
      -DREMOTEFLASH_BUILD_CLIENT=OFF \
      -DREMOTEFLASH_BUILD_TESTS=OFF \
 && cmake --build build --parallel

FROM debian:bookworm-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends libuv1 libsodium23 \
 && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/build/bin/remoteflash_master /usr/local/bin/remoteflash_master
COPY --from=build /src/build/bin/remoteflash_forwarder /usr/local/bin/remoteflash_forwarder

# 47810/udp: master discovery. 47811/udp: forwarder data plane. 47812/udp: master NAT probe.
EXPOSE 47810/udp 47811/udp 47812/udp
CMD ["remoteflash_master"]
