# SPDX-License-Identifier: Apache-2.0

.DEFAULT_GOAL := build

CXX ?= g++
CXXSTD ?= -std=c++11
CXXFLAGS ?= -O2 -g
CPPFLAGS ?=
LDFLAGS ?=

TARGET := libnccl-profiler-notify.so
SRCS := notify_plugin.cc
HEADERS := $(wildcard nccl/*.h)

build: $(TARGET)

$(TARGET): $(SRCS) $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXSTD) $(CXXFLAGS) -fPIC -Wall -Wextra -I. -shared -o $@ $(SRCS) -pthread $(LDFLAGS)

clean:
	rm -f $(TARGET)

.PHONY: build clean
