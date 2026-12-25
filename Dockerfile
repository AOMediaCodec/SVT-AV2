FROM buildpack-deps:bookworm as BUILDER

WORKDIR /app

RUN apt-get update && apt-get install -y \
    cmake \
    yasm \
    && rm -rf /var/lib/apt/lists/*

ENV LDFLAGS "-static -static-libgcc"

RUN git clone --depth 1 https://github.com/AOMediaCodec/SVT-AV2.git && \
    cd ./SVT-AV2/Build/linux && \
    ./build.sh release static



FROM alpine as RELEASE

COPY --from=BUILDER /app/SVT-AV2/Bin/Release/svtav2 /app/

ENTRYPOINT ["/app/svtav2"]
CMD [ "--help" ]
