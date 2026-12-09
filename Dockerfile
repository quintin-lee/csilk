# Multi-stage Alpine (musl) container image for csilk Web Core.
# Default build uses upstream Alpine repositories; pass
#   --build-arg ALPINE_MIRROR=https://mirrors.tuna.tsinghua.edu.cn/alpine
# to override the apk mirror when needed.

ARG ALPINE_MIRROR=""

FROM alpine:3.21 AS builder
ARG ALPINE_MIRROR

RUN if [ -n "${ALPINE_MIRROR}" ]; then \
      sed -i "s|https://dl-cdn.alpinelinux.org/alpine|${ALPINE_MIRROR}|g" /etc/apk/repositories; \
      unset http_proxy https_proxy HTTP_PROXY HTTPS_PROXY; \
    fi && \
    apk add --no-cache \
      build-base \
      cmake \
      ninja \
      pkgconf \
      libuv-dev \
      yaml-dev \
      zlib-dev \
      openssl-dev \
      nghttp2-dev \
      git \
      ca-certificates

WORKDIR /src
COPY . .

RUN cmake -G Ninja -B /tmp/build -S . \
      -DCMAKE_BUILD_TYPE=Release \
      -DCSILK_BUILD_STABLE=OFF \
      -DCSILK_BUILD_SHARED=OFF \
      -DCSILK_BUILD_TESTS=OFF \
      -DCSILK_BUILD_EXAMPLES=ON && \
    cmake --build /tmp/build --target example_rest_api -j"$(nproc)" && \
    strip /tmp/build/example_rest_api

FROM alpine:3.21 AS runtime
ARG ALPINE_MIRROR

RUN if [ -n "${ALPINE_MIRROR}" ]; then \
      sed -i "s|https://dl-cdn.alpinelinux.org/alpine|${ALPINE_MIRROR}|g" /etc/apk/repositories; \
      unset http_proxy https_proxy HTTP_PROXY HTTPS_PROXY; \
    fi && \
    apk add --no-cache \
      libuv \
      yaml \
      zlib \
      libssl3 \
      libcrypto3 \
      nghttp2-libs && \
    adduser -D -H -u 10001 csilk

COPY --from=builder /tmp/build/example_rest_api /usr/local/bin/csilk-server

USER csilk
EXPOSE 8080
ENTRYPOINT ["/usr/local/bin/csilk-server"]
