/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <libkern/OSAtomic.h>
#include <sys/proc.h>
#include <sys/kauth.h>

#include "IOSurfacePrivate.h"

OSDefineMetaClassAndStructors(IOSurface, OSObject);

static bool
mul_ok(uint64_t a, uint64_t b, uint64_t *out)
{
	return !__builtin_mul_overflow(a, b, out);
}

static IOReturn
check_image(uint32_t width, uint32_t height, uint32_t bytesPerRow, uint32_t bytesPerElement,
    uint32_t elementWidth, uint32_t elementHeight, uint64_t offset, uint64_t allocSize, uint64_t *size)
{
	if (width == 0 || height == 0 || width > kIOSurfaceABIMaxDimension || height > kIOSurfaceABIMaxDimension ||
	    bytesPerElement == 0 || bytesPerElement > kIOSurfaceABIMaxBytesPerElement ||
	    elementWidth == 0 || elementWidth > kIOSurfaceABIMaxElementSize ||
	    elementHeight == 0 || elementHeight > kIOSurfaceABIMaxElementSize) {
		return kIOReturnBadArgument;
	}
	uint64_t columns = (width + elementWidth - 1) / elementWidth;
	uint64_t rows = (height + elementHeight - 1) / elementHeight;
	uint64_t minRow, bytes, end;
	if (!mul_ok(columns, bytesPerElement, &minRow) || bytesPerRow < minRow ||
	    !mul_ok(rows, bytesPerRow, &bytes) || __builtin_add_overflow(offset, bytes, &end) || end > allocSize) {
		return kIOReturnBadArgument;
	}
	*size = bytes;
	return kIOReturnSuccess;
}

IOReturn
IOSurfaceCheckGeometry(IOSurfaceABIGeometry *g)
{
	if (g->version != kIOSurfaceABIVersion) {
		return kIOReturnUnsupported;
	}

	if (g->modifier == kIOSurfaceABIModifierInvalid) {
		return kIOReturnBadArgument;
	}
	if ((g->flags & ~kIOSurfaceABIFlagsKnown) != 0 || g->cacheMode > kIOSurfaceABICacheCopybackInner ||
	    g->planeCount > kIOSurfaceABIMaxPlanes || g->allocSize == 0 || g->allocSize > kIOSurfaceABIMaxAllocSize ||
	    g->width == 0 || g->height == 0 || g->width > kIOSurfaceABIMaxDimension ||
	    g->height > kIOSurfaceABIMaxDimension) {
		return kIOReturnBadArgument;
	}

	uint64_t alloc = (g->allocSize + PAGE_MAX_MASK) & ~(uint64_t)PAGE_MAX_MASK;
	if (alloc > kIOSurfaceABIMaxAllocSize) {
		return kIOReturnBadArgument;
	}
	g->name[sizeof(g->name) - 1] = '\0';
	g->reserved0 = 0;
	bzero(g->reserved, sizeof(g->reserved));
	if (g->elementWidth == 0) {
		g->elementWidth = 1;
	}
	if (g->elementHeight == 0) {
		g->elementHeight = 1;
	}
	uint64_t size;
	IOReturn ret;
	if (g->planeCount == 0) {
		ret = check_image(g->width, g->height, g->bytesPerRow, g->bytesPerElement, g->elementWidth,
		    g->elementHeight, g->offset, g->allocSize, &size);
		if (ret != kIOReturnSuccess) {
			return ret;
		}
		bzero(g->planes, sizeof(g->planes));
		g->allocSize = alloc;
		return kIOReturnSuccess;
	}

	if (g->bytesPerElement > kIOSurfaceABIMaxBytesPerElement || g->elementWidth > kIOSurfaceABIMaxElementSize ||
	    g->elementHeight > kIOSurfaceABIMaxElementSize || g->offset != 0) {
		return kIOReturnBadArgument;
	}
	for (uint32_t i = 0; i < kIOSurfaceABIMaxPlanes; i++) {
		IOSurfaceABIPlane *p = &g->planes[i];
		if (i >= g->planeCount) {
			bzero(p, sizeof(*p));
			continue;
		}
		if (p->elementWidth == 0) {
			p->elementWidth = 1;
		}
		if (p->elementHeight == 0) {
			p->elementHeight = 1;
		}
		ret = check_image(p->width, p->height, p->bytesPerRow, p->bytesPerElement, p->elementWidth,
		    p->elementHeight, p->offset, g->allocSize, &size);
		if (ret != kIOReturnSuccess) {
			return ret;
		}
		if (p->size == 0) {
			p->size = size;
		}
		uint64_t end;
		if (p->size < size || __builtin_add_overflow(p->offset, p->size, &end) || end > g->allocSize) {
			return kIOReturnBadArgument;
		}
		bzero(p->reserved, sizeof(p->reserved));
	}
	g->allocSize = alloc;
	return kIOReturnSuccess;
}

static IOOptionBits
map_cache(uint32_t mode)
{
	switch (mode) {
	case kIOSurfaceABICacheInhibit:
		return kIOMapInhibitCache;
	case kIOSurfaceABICacheWriteThru:
		return kIOMapWriteThruCache;
	case kIOSurfaceABICacheCopyback:
	case kIOSurfaceABICacheCopybackInner:
		return kIOMapDefaultCache;
	default:
		return kIOMapWriteCombineCache;
	}
}

IOReturn
IOSurface::initWithGeometry(IOSurfaceRoot *root, const IOSurfaceABIGeometry *geometry)
{
	if (!OSObject::init()) {
		return kIOReturnNoMemory;
	}
	fGeometry = *geometry;
	fLink.object = this;
	fCreatorUID = kauth_getuid();
	fCreatorPID = proc_selfpid();
	fValues = OSDictionary::withCapacity(4);
	if (fValues == NULL) {
		return kIOReturnNoMemory;
	}
	IOOptionBits cache = map_cache(fGeometry.cacheMode);
	uint64_t size = fGeometry.allocSize;
	if (fGeometry.flags & kIOSurfaceABIFlagScanout) {
		if (fGeometry.cacheMode == kIOSurfaceABICacheDefault ||
		    fGeometry.cacheMode == kIOSurfaceABICacheWriteCombine) {
			fDisplay = root->allocDisplayMemory(size, root->getScanoutMask());
		}
		if (fDisplay != NULL) {
			fMemory = fDisplay->getMemoryDescriptor();
			fMemory->retain();
		} else {
			uint64_t mask = root->getScanoutMask() & ~(uint64_t)PAGE_MASK;
			fMemory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
			    kIOMemoryPhysicallyContiguous | kIOMemoryKernelUserShared | kIODirectionInOut | cache, size, mask);
		}
	} else {
		fMemory = IOBufferMemoryDescriptor::inTaskWithOptions(NULL,
		    kIOMemoryPageable | kIOMemoryKernelUserShared | kIODirectionInOut | cache, size, page_size);
	}
	if (fMemory == NULL) {
		IOSURFACE_LOG("no memory for a surface of %llu bytes%s", size,
		    (fGeometry.flags & kIOSurfaceABIFlagScanout) ? " (scan-out)" : "");
		return kIOReturnNoMemory;
	}
	IOReturn ret = fMemory->prepare();
	if (ret != kIOReturnSuccess) {
		IOSURFACE_LOG("cannot wire a surface of %llu bytes: 0x%x", size, ret);
		return kIOReturnNoMemory;
	}
	fPrepared = true;
	if (fGeometry.flags & kIOSurfaceABIFlagScanout) {
		uint64_t mask = root->getScanoutMask();
		IOByteCount len = 0;
		addr64_t pa = fMemory->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
		if (pa == 0 || len < size || ((pa + size - 1) & ~mask) != 0) {
			IOSURFACE_LOG("scan-out memory of %llu bytes at 0x%llx (%llu contiguous) is not below 0x%llx",
			    size, pa, (uint64_t)len, mask);
			return kIOReturnNoMemory;
		}
	}

	if (fDisplay == NULL) {
		fMemory->performOperation(kIOMemoryIncoherentIOFlush, 0, size);
	}

	root->retain();
	fRoot = root;
	OSIncrementAtomic(&root->fSurfaceCount);
	return kIOReturnSuccess;
}

void *
IOSurface::getKernelAddress() const
{
	IOMemoryMap *map = fKernelMap;
	if (map == NULL) {
		map = fMemory->createMappingInTask(kernel_task, 0, kIOMapAnywhere | map_cache(fGeometry.cacheMode));
		if (map == NULL) {
			return NULL;
		}
		IOSurface *me = const_cast<IOSurface *>(this);
		if (!OSCompareAndSwapPtr(NULL, map, &me->fKernelMap)) {
			map->release();
			map = fKernelMap;
		}
	}
	return (void *)map->getVirtualAddress();
}

void
IOSurface::free()
{
	OSSafeReleaseNULL(fKernelMap);
	if (fMemory != NULL) {
		if (fPrepared) {
			fMemory->complete();
		}
		OSSafeReleaseNULL(fMemory);
	}
	OSSafeReleaseNULL(fDisplay);
	OSSafeReleaseNULL(fValues);
	if (fRoot != NULL) {
		OSAddAtomic64(-(SInt64)fGeometry.allocSize, &fRoot->fTotalBytes);
		OSDecrementAtomic(&fRoot->fSurfaceCount);
		fRoot->release();
	}
	OSObject::free();
}

void
IOSurface::taggedRelease(const void *tag) const
{
	taggedRelease(tag, 1);
}

void
IOSurface::taggedRelease(const void *tag, const int when) const
{
	IOSurfaceRoot *root = fRoot;
	if (root == NULL || fLink.id == 0) {
		OSObject::taggedRelease(tag, when);
		return;
	}

	root->retain();
	IOLockLock(root->fTableLock);
	if (getRetainCount() <= when) {
		root->removeID(const_cast<IOSurfaceIDLink *>(&fLink), root->fSurfaceIDs, kIOSurfaceIDBuckets);
	}
	OSObject::taggedRelease(tag, when);
	IOLockUnlock(root->fTableLock);
	root->release();
}
