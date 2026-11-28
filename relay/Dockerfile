# mslink relay infrastructure image: mslink_master + mslink_forwarder.
# Build context is the repository root:
#   docker build -f relay/Dockerfile -t mslink-relay .
#
# One image carries both binaries; the compose file (or the command line)
# picks the role. The image only needs libuv - no Qt, no FFmpeg, no libsodium.

FROM debian:bookworm-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ cmake make libuv1-dev libsodium-dev ca-certificates \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt ./
COPY core/include ./core/include
COPY relay ./relay

RUN cmake -B build \
      -DCMAKE_BUILD_TYPE=Release \
      -DMSLINK_BUILD_HOST=OFF \
      -DMSLINK_BUILD_CLIENT=OFF \
      -DMSLINK_BUILD_TESTS=OFF \
 && cmake --build build --parallel

FROM debian:bookworm-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends libuv1 libsodium23 \
 && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/build/bin/mslink_master /usr/local/bin/mslink_master
COPY --from=build /src/build/bin/mslink_forwarder /usr/local/bin/mslink_forwarder

# 47810/udp: master discovery. 47811/udp: forwarder data plane.
EXPOSE 47810/udp 47811/udp
CMD ["mslink_master"]
