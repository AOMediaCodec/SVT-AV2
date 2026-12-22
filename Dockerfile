FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake nasm glslang-tools libvulkan-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
ARG JOBS=3
RUN cmake -S . -B /build -DCMAKE_BUILD_TYPE=Release \
        -DSVT_AV2_VULKAN=ON -DSVT_AV2_LTO=OFF -DEXCLUDE_HASH=ON \
    && cmake --build /build --parallel "$JOBS" \
    && make -C Source/Lib/Vulkan build/check

FROM debian:trixie-slim AS runtime
RUN apt-get update && apt-get install -y --no-install-recommends \
    libvulkan1 mesa-vulkan-drivers \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/Bin/Release/ /opt/svt/
COPY --from=build /src/LICENSE.md /src/PATENTS /opt/svt/
ENV LD_LIBRARY_PATH=/opt/svt XDG_CACHE_HOME=/tmp
WORKDIR /data

FROM runtime AS test
RUN apt-get update && apt-get install -y --no-install-recommends \
    ffmpeg diffutils && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/Source/Lib/Vulkan/build/check /opt/svt/check
COPY --from=build /src/Source/Lib/Vulkan/check-encode.sh /opt/svt/
CMD ["sh", "-ec", "/opt/svt/check && sh /opt/svt/check-encode.sh /opt/svt/svtav2"]

FROM runtime AS encoder
ENTRYPOINT ["/opt/svt/svtav2"]
CMD ["--help"]
