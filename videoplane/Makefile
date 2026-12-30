SDK ?= /workspace/tv-native-stills/webos-sdk/arm-webos-linux-gnueabi_sdk-buildroot
CC  := $(SDK)/bin/arm-webos-linux-gnueabi-gcc
CXX := $(SDK)/bin/arm-webos-linux-gnueabi-g++

CFLAGS   := -O3 -Wall -Wextra -std=c11
CXXFLAGS := -O3 -Wall -Wextra -std=c++17
LDFLAGS  := -static-libstdc++ -static-libgcc -Wl,-rpath,'$$ORIGIN'
LIBS     := -lturbojpeg -lpng16 -lcurl -lSDL2 -lwayland-client -lwayland-webos-client -lEGL -lGLESv2 -ljson-c -ldl -lpthread -lm

C_SRCS   := vp_wayland.c vp_vo.c vp_gpu.c vp_media.c vp_main.c
CXX_SRCS := vp_pipeline.cpp
OBJS     := $(C_SRCS:.c=.o) $(CXX_SRCS:.cpp=.o)

TARGET := nativeframe-vp

all: $(TARGET)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(TARGET): $(OBJS)
	$(CXX) -O3 -o $@ $(OBJS) $(LDFLAGS) $(LIBS)

clean:
	rm -f $(OBJS) $(TARGET)
