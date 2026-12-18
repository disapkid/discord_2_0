FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake ninja-build libsqlite3-dev libssl-dev libgtest-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt start.sh ./
COPY server/ server/
COPY vendor/ vendor/
COPY tests/ tests/
RUN cmake -B build -G Ninja -DKRUG_SERVER=ON -DKRUG_CLIENT=OFF -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE="-O1 -DNDEBUG" \
 && cmake --build build --parallel 1 \
 && ctest --test-dir build --no-tests=error --output-on-failure \
 && strip build/krug

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    libsqlite3-0 libssl3 libstdc++6 && rm -rf /var/lib/apt/lists/* \
 && mkdir -p /data && chown 10001:10001 /data
COPY --from=build /src/build/krug /usr/local/bin/krug
WORKDIR /data
USER 10001:10001
ENV KRUG_DB=/data/krug.sqlite KRUG_PORT=8787
ENTRYPOINT ["/usr/local/bin/krug"]
