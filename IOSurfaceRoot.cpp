/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/OSAtomic.h>
#include <pexpert/pexpert.h>
#include <sys/kauth.h>

#include "IOSurfacePrivate.h"

#include <mach/vm_param.h>

OSDefineMetaClassAndStructors(IOSurfaceRoot, IOService);

static IOSurfaceRoot *gIOSurfaceRoot;

static uint64_t
default_scanout_mask(void)
{
	uint64_t mask = ~0ULL;
	IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
	if (root == NULL) {
		return mask;
	}
	OSData *compat = OSDynamicCast(OSData, root->getProperty("compatible"));
	if (compat != NULL) {
		const char *p = (const char *)compat->getBytesNoCopy();
		unsigned int len = compat->getLength();
		for (unsigned int i = 0; i < len;) {
			const char *s = p + i;
			size_t n = strnlen(s, len - i);
			if (n == strlen("brcm,bcm2712") && strncmp(s, "brcm,bcm2712", n) == 0) {
				mask = 0xFFFFFFFFULL;
			} else if (n == strlen("brcm,bcm2711") && strncmp(s, "brcm,bcm2711", n) == 0) {
				mask = 0x3FFFFFFFULL;
			}
			i += n + 1;
		}
	}
	root->release();
	return mask;
}

bool
IOSurfaceRoot::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	fLock = IOLockAlloc();
	fTableLock = IOLockAlloc();
	fPoolLock = IOLockAlloc();

	fCall = thread_call_allocate_with_options(&IOSurfaceRoot::fireWaiters, this, THREAD_CALL_PRIORITY_HIGH, 0);
	if (fLock == NULL || fTableLock == NULL || fPoolLock == NULL || fCall == NULL) {
		return false;
	}
	initDisplayPool();
	fNextSurfaceID = 1;
	fNextTimelineID = 1;
	fScanoutMask = default_scanout_mask();
	fLimitTotal = max_mem / 2;
	fLimitClient = max_mem / 4;
	fLimitClientSurfaces = kIOSurfaceABIMaxClientSurfaces;
	fLimitClientTimelines = kIOSurfaceABIMaxClientTimelines;
	fLimitClientNotifies = kIOSurfaceABIMaxClientNotifies;
	uint32_t debug = 0;
	fDebug = PE_parse_boot_argn("iosurface_debug", &debug, sizeof(debug)) && debug != 0;
	setProperty("IOSurfaceScanoutMask", fScanoutMask, 64);
	setProperty("IOSurfaceLimitTotal", fLimitTotal, 64);
	setProperty("IOSurfaceLimitClient", fLimitClient, 64);
	setProperty("IOSurfaceLimitClientSurfaces", fLimitClientSurfaces, 32);
	setProperty("IOSurfaceLimitClientTimelines", fLimitClientTimelines, 32);
	setProperty("IOSurfaceLimitClientNotifies", fLimitClientNotifies, 32);
	gIOSurfaceRoot = this;
	registerService();
	IOSURFACE_LOG("started: scan-out mask 0x%llx, limits %llu MB in all, %llu MB a process%s", fScanoutMask,
	    fLimitTotal >> 20, fLimitClient >> 20, fDebug ? ", debugging" : "");
	if (fPoolSize != 0) {
		IOSURFACE_LOG("display pool: %llu MB at 0x%llx", fPoolSize >> 20, fPoolBase);
	}
	return true;
}

void
IOSurfaceRoot::stop(IOService *provider)
{
	if (gIOSurfaceRoot == this) {
		gIOSurfaceRoot = NULL;
	}
	IOService::stop(provider);
}

void
IOSurfaceRoot::free()
{
	if (fCall != NULL) {
		thread_call_free(fCall);
	}
	if (fLock != NULL) {
		IOLockFree(fLock);
	}
	if (fTableLock != NULL) {
		IOLockFree(fTableLock);
	}
	freeDisplayPool();
	if (fPoolLock != NULL) {
		IOLockFree(fPoolLock);
	}
	IOService::free();
}

IOReturn
IOSurfaceRoot::setProperties(OSObject *properties)
{
	OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
	if (dict == NULL) {
		return kIOReturnBadArgument;
	}
	if (!fDebug || !kauth_cred_issuser(kauth_cred_get())) {
		return kIOReturnNotPrivileged;
	}
	OSNumber *total = OSDynamicCast(OSNumber, dict->getObject("IOSurfaceLimitTotal"));
	OSNumber *client = OSDynamicCast(OSNumber, dict->getObject("IOSurfaceLimitClient"));
	OSNumber *mask = OSDynamicCast(OSNumber, dict->getObject("IOSurfaceScanoutMask"));

	static const struct {
		const char *key;
		uint32_t IOSurfaceRoot::*field;
		uint32_t max;
	} counts[] = {
		{ "IOSurfaceLimitClientSurfaces", &IOSurfaceRoot::fLimitClientSurfaces, kIOSurfaceABIMaxClientSurfaces },
		{ "IOSurfaceLimitClientTimelines", &IOSurfaceRoot::fLimitClientTimelines, kIOSurfaceABIMaxClientTimelines },
		{ "IOSurfaceLimitClientNotifies", &IOSurfaceRoot::fLimitClientNotifies, kIOSurfaceABIMaxClientNotifies },
	};
	OSNumber *count[3];
	bool any = total != NULL || client != NULL || mask != NULL;
	for (int i = 0; i < 3; i++) {
		count[i] = OSDynamicCast(OSNumber, dict->getObject(counts[i].key));
		any = any || count[i] != NULL;
	}
	if (!any) {
		return kIOReturnUnsupported;
	}
	if (mask != NULL) {
		setScanoutMask(mask->unsigned64BitValue());
	}
	IOLockLock(fLock);
	if (total != NULL) {
		fLimitTotal = IOMin(total->unsigned64BitValue(), max_mem / 2);
	}
	if (client != NULL) {
		fLimitClient = IOMin(client->unsigned64BitValue(), max_mem / 4);
	}
	for (int i = 0; i < 3; i++) {
		if (count[i] != NULL) {
			this->*counts[i].field = (uint32_t)IOMin(count[i]->unsigned64BitValue(), (uint64_t)counts[i].max);
		}
	}
	uint64_t t = fLimitTotal, c = fLimitClient;
	uint32_t n[3];
	for (int i = 0; i < 3; i++) {
		n[i] = this->*counts[i].field;
	}
	IOLockUnlock(fLock);
	setProperty("IOSurfaceLimitTotal", t, 64);
	setProperty("IOSurfaceLimitClient", c, 64);
	for (int i = 0; i < 3; i++) {
		setProperty(counts[i].key, n[i], 32);
	}
	IOSURFACE_LOG("limits now %llu bytes in all, %llu a process; a connection %u surfaces, %u timelines, "
	    "%u notifications; scan-out mask 0x%llx", t, c, n[0], n[1], n[2], fScanoutMask);
	return kIOReturnSuccess;
}

IOSurfaceRoot *
IOSurfaceRoot::get()
{
	return gIOSurfaceRoot;
}

void
IOSurfaceRoot::setScanoutMask(uint64_t physMask)
{
	IOLockLock(fLock);
	fScanoutMask = physMask;
	IOLockUnlock(fLock);
	setProperty("IOSurfaceScanoutMask", physMask, 64);
}

uint64_t
IOSurfaceRoot::getScanoutMask() const
{
	return fScanoutMask;
}

bool
IOSurfaceRoot::addID(IOSurfaceIDLink *link, IOSurfaceIDLink **table, uint32_t buckets, uint32_t *next)
{
	for (uint32_t tries = 0; tries < 1u << 20; tries++) {
		uint32_t id = (*next)++;
		if (*next == 0) {
			*next = 1;
		}
		if (id == 0) {
			continue;
		}
		IOSurfaceIDLink **bucket = &table[id % buckets];
		bool used = false;
		for (IOSurfaceIDLink *l = *bucket; l != NULL; l = l->next) {
			if (l->id == id) {
				used = true;
				break;
			}
		}
		if (used) {
			continue;
		}
		link->id = id;
		link->next = *bucket;
		*bucket = link;
		return true;
	}
	return false;
}

void
IOSurfaceRoot::removeID(IOSurfaceIDLink *link, IOSurfaceIDLink **table, uint32_t buckets)
{
	for (IOSurfaceIDLink **p = &table[link->id % buckets]; *p != NULL; p = &(*p)->next) {
		if (*p == link) {
			*p = link->next;
			link->next = NULL;
			return;
		}
	}
}

OSObject *
IOSurfaceRoot::copyID(uint32_t id, IOSurfaceIDLink **table, uint32_t buckets)
{
	for (IOSurfaceIDLink *l = table[id % buckets]; l != NULL; l = l->next) {
		if (l->id == id) {
			l->object->retain();
			return l->object;
		}
	}
	return NULL;
}

IOSurface *
IOSurfaceRoot::copySurfaceByID(uint32_t id)
{
	IOLockLock(fTableLock);
	IOSurface *s = OSDynamicCast(IOSurface, copyID(id, fSurfaceIDs, kIOSurfaceIDBuckets));
	IOLockUnlock(fTableLock);
	return s;
}

bool
IOSurfaceRoot::canLookUpGlobal(IOSurface *surface, uid_t uid)
{
	return (surface->fGeometry.flags & kIOSurfaceABIFlagGlobal) && (uid == 0 || uid == surface->fCreatorUID);
}
