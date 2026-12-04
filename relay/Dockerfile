# remoteflash relay image: Go master + C++ forwarder.
#
# One image carries both binaries; compose (or the command line) picks the
# role. The Go master is static. The forwarder needs libuv and libsodium.
#
# Build context is the repository root:
#   docker build -f relay/Dockerfile -t remoteflash-relay .

FROM golang:1.23-bookworm AS gobuild
WORKDIR /src/relay-go
COPY relay-go/go.mod relay-go/go.sum ./
RUN go mod download
COPY relay-go/*.go ./
COPY relay-go/admin.html ./
RUN CGO_ENABLED=0 go build -trimpath -ldflags="-s -w" -o /out/remoteflash_master .

FROM debian:bookworm-slim AS cppbuild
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
      -DREMOTEFLASH_BUILD_GO_MASTER=OFF \
  && cmake --build build --target remoteflash_forwarder --parallel

FROM debian:bookworm-slim
RUN apt-get update \
  && apt-get install -y --no-install-recommends libuv1 libsodium23 ca-certificates \
  && rm -rf /var/lib/apt/lists/*
COPY --from=gobuild /out/remoteflash_master /usr/local/bin/remoteflash_master
COPY --from=cppbuild /src/build/bin/remoteflash_forwarder /usr/local/bin/remoteflash_forwarder

# Device id bindings and account data live here; mount a volume to keep them
# across upgrades.
WORKDIR /data
VOLUME ["/data"]

# 47810/udp: master discovery. 47811/udp: forwarder data plane.
# 47812/udp: master NAT probe. 8081/tcp: admin console and account API.
EXPOSE 47810/udp 47811/udp 47812/udp 8081/tcp
CMD ["remoteflash_master", "--state-file", "/data/master.state"]
