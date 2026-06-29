# Makefile for envman — Environment Manager plugin for far2l
#
# Usage:
#   make FAR2L=/path/to/far2l/sources
#   make install FAR2L=/path/to/far2l/sources PREFIX=~/.local
#
# FAR2L defaults to the directory one level up from this Makefile
# (convenient when this project lives inside the far2l source tree).

FAR2L  ?= $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
PREFIX ?= $(HOME)/.local

PLUGIN_NAME = envman
PLUGIN_OUT  = $(PLUGIN_NAME).far-plug-mb

CXX      = g++
CXXFLAGS = -std=c++14 -O2 -fPIC -Wall -Wextra \
           -I$(FAR2L)/WinPort \
           -I$(FAR2L)/far2l/far2sdk \
           -DWINPORT_DIRECT

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
LDFLAGS  = -bundle
POST_LINK = codesign --force --sign - $@
else
LDFLAGS  = -shared -Wl,-soname,$(PLUGIN_OUT)
POST_LINK = :
endif

SRCS = envman.cpp
OBJS = $(SRCS:.cpp=.o)

.PHONY: all clean install

all: $(PLUGIN_OUT)

$(PLUGIN_OUT): $(OBJS)
	$(CXX) $(LDFLAGS) $^ -o $@
	$(POST_LINK)

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

install: $(PLUGIN_OUT)
	install -d $(PREFIX)/lib/far2l/Plugins/$(PLUGIN_NAME)/plug
	install -m 644 $(PLUGIN_OUT) $(PREFIX)/lib/far2l/Plugins/$(PLUGIN_NAME)/plug/

clean:
	rm -f $(OBJS) $(PLUGIN_OUT)
