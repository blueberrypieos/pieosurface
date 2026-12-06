/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSNumber.h>
#include <sys/errno.h>
#include <sys/mman.h>
#include <kern/task.h>
#include <pie/mmap.h>

#include "IOSurfacePrivate.h"

#include <mach/vm_param.h>

#define kIOSurfaceMemoryCacheShift 28

static volatile UInt32 gIOSurfacePoolClaimed;

OSDefineMetaClassAndStructors(IOSurfaceDisplayMemory, OSObject);

uint64_t
IOSurfaceDisplayMemory::getPhysicalAddress() const
{
	return fRoot->fPoolBase + fOffset;
}

uint64_t
IOSurfaceDisplayMemory::getLength() const
{
	return fLength;
}

IOMemoryDescriptor *
IOSurfaceDisplayMemory::getMemoryDescriptor() const
{
	return fMemory;
}

void
IOSurfaceDisplayMemory::free()
{
	if (fMemory != NULL) {
		if (fPrepared) {
			fMemory->complete();
		}
		OSSafeReleaseNULL(fMemory);
	}
	if (fRoot != NULL) {
		fRoot->retireDisplayMemory(fPiece);
		fRoot->release();
	}
	OSObject::free();
}

static uint64_t
round_max_page(uint64_t v)
{
	return (v + PAGE_MAX_MASK) & ~(uint64_t)PAGE_MAX_MASK;
}

void
IOSurfaceRoot::initDisplayPool()
{
	IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
	OSData *d = chosen != NULL ? OSDynamicCast(OSData, chosen->getProperty("pieboot,display-pool")) : NULL;
	if (d != NULL && d->getLength() == 2 * sizeof(uint64_t)) {
		uint64_t r[2];
		bcopy(d->getBytesNoCopy(), r, sizeof(r));
		uint64_t base = round_max_page(r[0]), end = (r[0] + r[1]) & ~(uint64_t)PAGE_MAX_MASK;
		if (r[1] != 0 && r[0] + r[1] > r[0] && end > base) {
			if (OSCompareAndSwap(0, 1, &gIOSurfacePoolClaimed)) {
				fPoolBase = base;
				fPoolSize = end - base;
			} else {
				IOSURFACE_LOG("display pool: still held by a stopped IOSurfaceRoot (a piece of it is "
				    "mapped): none for this root; unload and load the kext once nothing maps it");
			}
		}
	}
	OSSafeReleaseNULL(chosen);
	IOLockLock(fPoolLock);
	publishPoolStats();
	IOLockUnlock(fPoolLock);
}

void
IOSurfaceRoot::publishPoolStats()
{
	if (fPoolSize == 0) {
		return;
	}
	uint64_t largest = 0, at = 0, retired = 0;
	for (IOSurfacePoolPiece *p = fPoolPieces; p != NULL; p = p->next) {
		largest = IOMax(largest, p->offset - at);
		at = p->offset + p->length;
		retired += p->retired;
	}
	largest = IOMax(largest, fPoolSize - at);
	const struct {
		const char *key;
		uint64_t value;
	} stats[] = {
		{ "Base", fPoolBase },
		{ "Size", fPoolSize },
		{ "Used", fPoolUsed },
		{ "Free", fPoolSize - fPoolUsed },
		{ "LargestFree", largest },
		{ "Pieces", fPoolPieceCount },
		{ "PeakUsed", fPoolPeak },
		{ "Served", fPoolServed },
		{ "Fallbacks", fPoolFallbacks },
		{ "Retired", retired },
		{ "Mappings", fPoolMappings },
	};
	OSDictionary *dict = OSDictionary::withCapacity(sizeof(stats) / sizeof(stats[0]));
	if (dict == NULL) {
		return;
	}
	for (size_t i = 0; i < sizeof(stats) / sizeof(stats[0]); i++) {
		OSNumber *n = OSNumber::withNumber(stats[i].value, 64);
		if (n != NULL) {
			dict->setObject(stats[i].key, n);
			n->release();
		}
	}
	setProperty("IOSurfaceDisplayPool", dict);
	dict->release();
}

IOSurfaceDisplayMemory *
IOSurfaceRoot::allocDisplayMemory(uint64_t size, uint64_t physMask)
{
	if (fPoolSize == 0 || size == 0 || size > kIOSurfaceABIMaxAllocSize) {
		return NULL;
	}
	uint64_t len = round_max_page(size);

	uint64_t limit = fPoolSize;
	if (physMask < fPoolBase) {
		limit = 0;
	} else if (physMask - fPoolBase < fPoolSize - 1) {
		limit = (physMask - fPoolBase + 1) & ~(uint64_t)PAGE_MAX_MASK;
	}
	IOSurfaceDisplayMemory *dm = OSTypeAlloc(IOSurfaceDisplayMemory);
	IOSurfacePoolPiece *piece = IOMallocType(IOSurfacePoolPiece);
	if (dm == NULL || piece == NULL || !dm->init()) {
		OSSafeReleaseNULL(dm);
		if (piece != NULL) {
			IOFreeType(piece, IOSurfacePoolPiece);
		}
		return NULL;
	}

	IOLockLock(fPoolLock);
	IOSurfacePoolPiece *reclaimed = reclaimPieces();
	uint64_t at = 0;
	IOSurfacePoolPiece **link = &fPoolPieces;
	for (IOSurfacePoolPiece *p = fPoolPieces; p != NULL; p = p->next) {
		if (p->offset - at >= len) {
			break;
		}
		at = p->offset + p->length;
		link = &p->next;
	}
	bool fits = len <= limit && at <= limit - len;
	if (fits) {
		piece->offset = at;
		piece->length = len;
		piece->next = *link;
		*link = piece;
		fPoolUsed += len;
		fPoolPeak = IOMax(fPoolPeak, fPoolUsed);
		fPoolPieceCount++;
		fPoolServed++;
		dm->fRoot = this;
		dm->fPiece = piece;
		dm->fOffset = at;
		dm->fLength = len;
		retain();
	} else {
		fPoolFallbacks++;
	}
	publishPoolStats();
	IOLockUnlock(fPoolLock);
	freePieces(reclaimed);
	if (!fits) {
		IOFreeType(piece, IOSurfacePoolPiece);
		dm->release();
		return NULL;
	}

	IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(fPoolBase + at, len,
	    kIODirectionInOut | (kIOWriteCombineCache << kIOSurfaceMemoryCacheShift), TASK_NULL);
	if (md == NULL) {
		dm->release();
		return NULL;
	}
	IOLockLock(fPoolLock);
	piece->memory = md;
	IOLockUnlock(fPoolLock);
	md->retain();
	dm->fMemory = md;
	if (md->prepare() != kIOReturnSuccess) {
		dm->release();
		return NULL;
	}
	dm->fPrepared = true;

	IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
	if (map == NULL) {
		dm->release();
		return NULL;
	}
	bzero((void *)map->getVirtualAddress(), len);
	OSSynchronizeIO();
	map->release();
	return dm;
}

void
IOSurfaceRoot::retireDisplayMemory(IOSurfacePoolPiece *piece)
{
	IOLockLock(fPoolLock);
	piece->retired = true;
	IOSurfacePoolPiece *reclaimed = reclaimPieces();
	publishPoolStats();
	IOLockUnlock(fPoolLock);
	freePieces(reclaimed);
}

IOSurfacePoolPiece *
IOSurfaceRoot::reclaimPieces()
{
	IOSurfacePoolPiece *gone = NULL;
	for (IOSurfacePoolPiece **p = &fPoolPieces; *p != NULL;) {
		IOSurfacePoolPiece *piece = *p;
		if (!piece->retired || (piece->memory != NULL && piece->memory->getRetainCount() > 1)) {
			p = &piece->next;
			continue;
		}
		*p = piece->next;
		fPoolUsed -= piece->length;
		fPoolPieceCount--;
		piece->next = gone;
		gone = piece;
	}
	return gone;
}

void
IOSurfaceRoot::freePieces(IOSurfacePoolPiece *list)
{
	while (list != NULL) {
		IOSurfacePoolPiece *piece = list;
		list = piece->next;
		OSSafeReleaseNULL(piece->memory);
		IOFreeType(piece, IOSurfacePoolPiece);
	}
}

void
IOSurfaceRoot::freeDisplayPool()
{
	uint32_t mapped = 0;
	for (IOSurfacePoolPiece *p = fPoolPieces; p != NULL; p = p->next) {
		mapped += p->memory != NULL && p->memory->getRetainCount() > 1;
	}
	freePieces(fPoolPieces);
	fPoolPieces = NULL;
	if (fPoolSize == 0) {
		return;
	}
	if (mapped != 0) {
		IOSURFACE_LOG("%u pieces of the display pool are still mapped as it goes: no root has the pool "
		    "until the kext is loaded again", mapped);
	} else {
		OSCompareAndSwap(1, 0, &gIOSurfacePoolClaimed);
	}
}

IOSurfaceDisplayMemory *
IOSurfaceRoot::copyDisplayMemory(uint64_t size, uint64_t physMask)
{
	return allocDisplayMemory(size, physMask);
}

IOReturn
IOSurfaceRoot::mapDisplayMemory(IOSurfaceDisplayMemory *memory, uint64_t size, bool readOnly,
    mach_vm_address_t *address)
{
	if (size == 0 || (size & PAGE_MAX_MASK) != 0 || size > memory->fLength) {
		return kIOReturnBadArgument;
	}
	memory->retain();
	IOLockLock(fPoolLock);
	fPoolMappings++;
	publishPoolStats();
	IOLockUnlock(fPoolLock);
	*address = 0;
	int error = pie_mmap_physical(memory->fMemory, 0, get_task_map(current_task()), address, size,
	    PROT_READ | (readOnly ? 0 : PROT_WRITE), 0, kIOMapWriteCombineCache, displayMemoryUnmapped, memory);
	if (error != 0) {
		displayMemoryUnmapped(memory);
		return error == ENOMEM ? kIOReturnNoMemory : kIOReturnBadArgument;
	}
	return kIOReturnSuccess;
}

void
IOSurfaceRoot::displayMemoryUnmapped(void *arg)
{
	IOSurfaceDisplayMemory *memory = (IOSurfaceDisplayMemory *)arg;
	IOSurfaceRoot *root = memory->fRoot;
	IOLockLock(root->fPoolLock);
	root->fPoolMappings--;
	root->publishPoolStats();
	IOLockUnlock(root->fPoolLock);
	memory->release();
}
