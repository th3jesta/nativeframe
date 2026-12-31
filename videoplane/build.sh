#!/bin/sh
set -eu
SDK="${SDK:-/workspace/tv-native-stills/webos-sdk/arm-webos-linux-gnueabi_sdk-buildroot}"
CC="$SDK/bin/arm-webos-linux-gnueabi-gcc"
CXX="$SDK/bin/arm-webos-linux-gnueabi-g++"
DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
cd "$DIR"
for src in vp_wayland.c vp_vo.c vp_gpu.c vp_media.c vp_main.c; do
  "$CC" -O3 -Wall -Wextra -std=c11 -c "$src" -o "${src%.c}.o"
done
"$CXX" -O3 -Wall -Wextra -std=c++17 -c vp_pipeline.cpp -o vp_pipeline.o
"$CXX" -O3 -o nativeframe-vp \
  vp_wayland.o vp_vo.o vp_gpu.o vp_media.o vp_main.o vp_pipeline.o \
  -static-libgcc \
  -Wl,-rpath,'$ORIGIN' \
  -lturbojpeg -lpng16 -lcurl -lSDL2 -lwayland-client -lwayland-webos-client \
  -lEGL -lGLESv2 -ljson-c -ldl -lpthread -lm
