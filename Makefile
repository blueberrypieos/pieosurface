# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 The Blueberry Pie OS Authors
#
# make [PIETOOLCHAIN=DIR] [KERNEL_DEV=DIR] [PIE_SDK=DIR] [O=DIR]
# make install DESTDIR=DIR [O=DIR]

PIETOOLCHAIN ?= /usr/lib/pietoolchain
PIE_SDK ?= $(PIETOOLCHAIN)/toolchain/sdk/MacOSX.platform/Developer/SDKs/MacOSX.sdk
KERNEL_DEV ?= /var/lib/pietoolchain/cross-root
O ?= build
override O := $(abspath $(O))
override KERNEL_DEV := $(abspath $(KERNEL_DEV))
override PIE_SDK := $(abspath $(PIE_SDK))

.DEFAULT_GOAL := all
KEXT := IOSurface
KEXT_SOURCES := IOSurfaceRoot.cpp IOSurfaceRootUserClient.cpp IOSurfaceBuffer.cpp \
	IOSurfaceKernel.cpp IOSurfaceTimeline.cpp IOSurfacePool.cpp
KEXT_OBJ := $(O)
KEXT_SDK := $(O)/sdk
KEXT_PLIST := $(CURDIR)/Info.plist
KEXT_SOCS := bcm2711 bcm2712 rk3566
KEXT_SYSTEM_DIR := $(KERNEL_DEV)/usr/lib/blueberry-pie-os/kernel
KEXT_CXXFLAGS := -Wall -Wextra -Werror -Wno-inconsistent-missing-override \
	-fvisibility=hidden -I$(CURDIR)/include -idirafter $(KEXT_SDK)/usr/include/kernel
KEXT_LDFLAGS := -Wl,-oso_prefix,$(CURDIR)/
include $(PIETOOLCHAIN)/toolchain/kernel/kext.mk

$(KEXT_SDK)/.stamp:
	rm -rf $(KEXT_SDK)
	mkdir -p $(KEXT_SDK)
	cp -a $(PIE_SDK)/. $(KEXT_SDK)/
	set -e; for d in System usr/include usr/lib; do \
		[ -d $(KERNEL_DEV)/$$d ] || continue; \
		mkdir -p $(KEXT_SDK)/$$d; \
		cp -a $(KERNEL_DEV)/$$d/. $(KEXT_SDK)/$$d/; \
	done
	touch $@

$(KEXT_OBJS): | $(KEXT_SDK)/.stamp

install: all
	install -d $(DESTDIR)/Library/Extensions \
		$(DESTDIR)/usr/include/IOSurface $(DESTDIR)/usr/lib/pkgconfig
	rm -rf $(DESTDIR)/Library/Extensions/IOSurface.kext
	cp -R $(KEXT_BUNDLE) $(DESTDIR)/Library/Extensions/
	install -m 644 include/IOSurface/*.h $(DESTDIR)/usr/include/IOSurface/
	install -m 644 pieosurface.pc $(DESTDIR)/usr/lib/pkgconfig/

.PHONY: install
