# build stage: net-only server and client
FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake make \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -B build -DSS_NET_ONLY=ON \
    && cmake --build build --target server client -j"$(nproc)"

# runtime stage: binaries plus the only asset a server loads
FROM debian:bookworm-slim
COPY --from=build /src/build/superscope/server /usr/local/bin/server
COPY --from=build /src/build/superscope/client /usr/local/bin/client
COPY --from=build /src/assets/sky_tonemap_texture.jpg /src/assets/
