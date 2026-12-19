FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake ninja-build ccache patch pkg-config ca-certificates zlib1g-dev uuid-dev libsqlite3-dev libssl-dev libgtest-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY server/install-drogon.cmake server/drogon-1.9.14.patch server/
ARG KRUG_RELEASE_FLAGS="-O1 -DNDEBUG"
RUN CMAKE_BUILD_PARALLEL_LEVEL=1 cmake -DCMAKE_CXX_FLAGS_RELEASE="${KRUG_RELEASE_FLAGS}" \
    -DKRUG_DROGON_PCH=ON -P server/install-drogon.cmake
COPY CMakeLists.txt start.sh ./
COPY server/ server/
COPY vendor/ vendor/
COPY tests/ tests/
ARG TARGETARCH
ENV CCACHE_DIR=/var/cache/ccache CCACHE_MAXSIZE=512M
RUN --mount=type=cache,id=krug-server-${TARGETARCH},target=/var/cache/ccache,sharing=locked \
    cmake -B build -G Ninja -DKRUG_SERVER=ON -DKRUG_CLIENT=OFF -DCMAKE_BUILD_TYPE=Release \
       -DCMAKE_CXX_FLAGS_RELEASE="${KRUG_RELEASE_FLAGS}" -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
 && ccache --zero-stats \
 && cmake --build build --parallel 1 \
 && ccache --show-stats \
 && ccache --print-stats | awk '$1 == "cache_miss" {print "krug_compile_misses=" $2}' \
 && ctest --test-dir build --no-tests=error --output-on-failure \
 && strip build/krug

FROM debian:bookworm-slim AS runtime
RUN apt-get update && apt-get install -y --no-install-recommends \
    libsqlite3-0 libssl3 libstdc++6 zlib1g libuuid1 && rm -rf /var/lib/apt/lists/* \
 && mkdir -p /data && chown 10001:10001 /data
COPY --from=build /src/build/krug /usr/local/bin/krug
COPY licenses/ /usr/share/doc/krug/
WORKDIR /data
USER 10001:10001
ENV KRUG_DB=/data/krug.sqlite KRUG_PORT=8787
ENTRYPOINT ["/usr/local/bin/krug"]
