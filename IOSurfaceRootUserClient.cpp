/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <libkern/OSAtomic.h>
#include <sys/proc.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <sys/mman.h>
#include <pie/mmap.h>

#include "IOSurfacePrivate.h"

OSDefineMetaClassAndStructors(IOSurfaceRootUserClient, IOUserClient);

#define V kIOUCVariableStructureSize

const IOExternalMethodDispatch IOSurfaceRootUserClient::sMethods[kIOSurfaceABIMethodCount] = {
	[kIOSurfaceABICreate]           = { &sCreate, 0, sizeof(IOSurfaceABIGeometry), 0, sizeof(IOSurfaceABIInfo) },
	[kIOSurfaceABIRelease]          = { &sRelease, 1, 0, 0, 0 },
	[kIOSurfaceABILookupID]         = { &sLookupID, 1, 0, 0, sizeof(IOSurfaceABIInfo) },
	[kIOSurfaceABICreatePort]       = { &sCreatePort, 1, 0, 1, 0 },
	[kIOSurfaceABILookupPort]       = { &sLookupPort, 1, 0, 0, sizeof(IOSurfaceABIInfo) },
	[kIOSurfaceABILock]             = { &sLock, 2, 0, 1, 0 },
	[kIOSurfaceABIUnlock]           = { &sUnlock, 2, 0, 1, 0 },
	[kIOSurfaceABIGetSeed]          = { &sGetSeed, 1, 0, 1, 0 },
	[kIOSurfaceABISetInUse]         = { &sSetInUse, 2, 0, 0, 0 },
	[kIOSurfaceABIGetUseCount]      = { &sGetUseCount, 1, 0, 1, 0 },
	[kIOSurfaceABISetValue]         = { &sSetValue, 0, V, 0, 0 },
	[kIOSurfaceABICopyValue]        = { &sCopyValue, 0, V, 0, V },
	[kIOSurfaceABIRemoveValue]      = { &sRemoveValue, 0, V, 0, 0 },
	[kIOSurfaceABICopyAllValues]    = { &sCopyAllValues, 1, 0, 1, V },
	[kIOSurfaceABIRemoveAllValues]  = { &sRemoveAllValues, 1, 0, 0, 0 },
	[kIOSurfaceABISetPurgeable]     = { &sSetPurgeable, 2, 0, 1, 0 },
	[kIOSurfaceABIMap]              = { &sMap, 2, 0, 2, 0 },
	[kIOSurfaceABITimelineCreate]   = { &sTimelineCreate, 1, 0, 2, 0 },
	[kIOSurfaceABITimelineRelease]  = { &sTimelineRelease, 1, 0, 0, 0 },
	[kIOSurfaceABITimelineCreatePort] = { &sTimelineCreatePort, 1, 0, 1, 0 },
	[kIOSurfaceABITimelineLookupPort] = { &sTimelineLookupPort, 1, 0, 3, 0 },
	[kIOSurfaceABITimelineSignal]   = { &sTimelineSignal, 2, 0, 0, 0 },
	[kIOSurfaceABITimelineAddPending] = { &sTimelineAddPending, 2, 0, 0, 0 },
	[kIOSurfaceABITimelineGetValue] = { &sTimelineGetValue, 1, 0, 2, 0 },
	[kIOSurfaceABITimelineMapValues] = { &sTimelineMapValues, 1, 0, 2, 0 },
	[kIOSurfaceABITimelineWait]     = { &sTimelineWait, 4, 0, 0, 0 },
	[kIOSurfaceABITimelineWaitMultiple] = { &sTimelineWaitMultiple, 0, V, 1, 0 },
	[kIOSurfaceABITimelineNotify]   = { &sTimelineNotify, 3, 0, 0, 0 },
	[kIOSurfaceABITimelineCancelNotify] = { &sTimelineCancelNotify, 3, 0, 1, 0 },
	[kIOSurfaceABIStats]            = { &sStats, 0, 0, 0, sizeof(IOSurfaceABIStats) },
	[kIOSurfaceABIDebugSegments]    = { &sDebugSegments, 1, 0, 0, V },
	[kIOSurfaceABITimelineFail]     = { &sTimelineFail, 2, 0, 0, 0 },
	[kIOSurfaceABITimelineGetFailedValue] = { &sTimelineGetFailedValue, 1, 0, 3, 0 },
	[kIOSurfaceABITimelineWaitMultipleStatus] = { &sTimelineWaitMultiple, 0, V, 2, 0 },
	[kIOSurfaceABITimelineWaitWithFailure] = { &sTimelineWait, 4, 0, 0, 0 },
	[kIOSurfaceABITimelineNotifyWithFailure] = { &sTimelineNotify, 3, 0, 0, 0 },
	[kIOSurfaceABITimelineReserve]  = { &sTimelineReserve, 4, 0, 0, 0 },
};

#undef V

#define METHOD(name) \
	IOReturn IOSurfaceRootUserClient::name(OSObject *target, void *, IOExternalMethodArguments *args) \
	{ \
		return ((IOSurfaceRootUserClient *)target)->name ## Impl(args); \
	} \
	IOReturn IOSurfaceRootUserClient::name ## Impl(IOExternalMethodArguments *args)

bool
IOSurfaceRootUserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type, OSDictionary *properties)
{
	if (type != 0 || !IOUserClient::initWithTask(owningTask, securityToken, type, properties)) {
		return false;
	}
	setProperty(kIOUserClientDefaultLockingKey, kOSBooleanFalse);
	setProperty(kIOUserClientDefaultLockingSetPropertiesKey, kOSBooleanFalse);
	setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse);
	fTask = owningTask;
	fUID = kauth_getuid();
	fPID = proc_selfpid();
	return true;
}

bool
IOSurfaceRootUserClient::start(IOService *provider)
{
	IOSurfaceRoot *root = OSDynamicCast(IOSurfaceRoot, provider);
	if (root == NULL || !IOUserClient::start(provider)) {
		return false;
	}
	fRoot = root;
	IOLockLock(root->fLock);
	fNextClient = root->fClients;
	root->fClients = this;
	root->fClientCount++;
	fOpen = true;
	IOLockUnlock(root->fLock);
	return true;
}

IOReturn
IOSurfaceRootUserClient::clientClose()
{
	dropAll();
	terminate();
	return kIOReturnSuccess;
}

void
IOSurfaceRootUserClient::dropAll()
{
	if (fRoot == NULL) {
		return;
	}
	IOLockLock(fRoot->fLock);
	if (fOpen) {
		for (IOSurfaceRootUserClient **p = &fRoot->fClients; *p != NULL; p = &(*p)->fNextClient) {
			if (*p == this) {
				*p = fNextClient;
				break;
			}
		}
		fRoot->fClientCount--;
		fOpen = false;
	}

	IOSurfaceWaiterImpl *gone = NULL;
	while (fNotifies != NULL) {
		IOSurfaceWaiterImpl *w = fNotifies;
		fNotifies = w->clientNext;
		w->clientNext = NULL;
		w->client = NULL;
		if (IOSurfaceTimeline::disarm(w)) {
			w->clientNext = gone;
			gone = w;
		}
	}
	fNotifyCount = 0;
	orphanDeferred();
	while (fPromises != NULL) {
		IOSurfaceClientPromise *p = fPromises;
		IOSurfaceTimeline *t = p->timeline;
		uint64_t value = p->value;
		t->retain();
		dropPromise(p);
		t->deferFailLocked(NULL, value);
		t->release();
	}
	uint32_t timelineBucket = 0;
	while (IOSurfaceClientTimelineRef *r = fTimelines.first(timelineBucket)) {
		fTimelines.remove(r);
		freeSlot(r);
		r->timeline->release();
		IOFreeType(r, IOSurfaceClientTimelineRef);
	}

	IOBufferMemoryDescriptor *values = fValues;
	IOMemoryMap *valuesMap = fValuesMap;
	fValues = NULL;
	fValuesMap = NULL;
	fValueSlots = NULL;
	IOLockUnlock(fRoot->fLock);
	freeNotifies(gone);
	OSSafeReleaseNULL(valuesMap);
	if (values != NULL) {
		values->complete();
		values->release();
	}

	uint32_t surfaceBucket = 0;
	for (;;) {
		IOLockLock(fRoot->fLock);
		IOSurfaceClientRef *r = fSurfaces.first(surfaceBucket);
		IOSurface *s = r != NULL ? dropSurface(r) : NULL;
		IOLockUnlock(fRoot->fLock);
		if (s == NULL) {
			break;
		}
		releaseDropped(s);
	}
}

void
IOSurfaceRootUserClient::free()
{
	dropAll();
	IOUserClient::free();
}

IOReturn
IOSurfaceRootUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    IOExternalMethodDispatch *, OSObject *, void *)
{
	if (selector >= kIOSurfaceABIMethodCount || !fOpen) {
		return selector >= kIOSurfaceABIMethodCount ? kIOReturnUnsupported : kIOReturnNotOpen;
	}
	return IOUserClient::externalMethod(selector, args, (IOExternalMethodDispatch *)&sMethods[selector], this,
	           NULL);
}

IOReturn
IOSurfaceRootUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
	IOMemoryDescriptor *md = NULL;
	bool pool = false;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = fOpen ? findSurface(type) : NULL;
	if (ref != NULL && ref->surface->fDisplay != NULL) {
		pool = true;
	} else if (ref != NULL) {
		md = ref->surface->fMemory;
		md->retain();
	}
	IOLockUnlock(fRoot->fLock);
	if (pool) {
		return kIOReturnUnsupported;
	}
	if (md == NULL) {
		return kIOReturnNotFound;
	}
	*options = 0;
	*memory = md;
	return kIOReturnSuccess;
}

#pragma mark references

IOSurfaceClientRef *
IOSurfaceRootUserClient::findSurface(uint32_t id) const
{
	return fSurfaces.find(id);
}

IOReturn
IOSurfaceRootUserClient::holdSurface(IOSurface *surface, bool charged)
{
	uint32_t id = surface->getID();
	IOSurfaceClientRef *ref = findSurface(id);
	if (ref != NULL) {
		if (ref->refs == UINT32_MAX) {
			return kIOReturnNoResources;
		}
		ref->refs++;
		surface->release();
		return kIOReturnSuccess;
	}
	if (fSurfaces.count >= fRoot->fLimitClientSurfaces) {
		return kIOReturnNoResources;
	}
	ref = IOMallocType(IOSurfaceClientRef);
	if (ref == NULL) {
		return kIOReturnNoMemory;
	}
	ref->surface = surface;
	ref->id = id;
	ref->refs = 1;
	ref->charged = charged;
	if (!fSurfaces.insert(ref)) {
		IOFreeType(ref, IOSurfaceClientRef);
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

IOSurface *
IOSurfaceRootUserClient::dropSurface(IOSurfaceClientRef *ref)
{
	fSurfaces.remove(ref);
	IOSurface *s = ref->surface;
	if (ref->inUse && s->fUseCount > 0) {
		s->fUseCount--;
	}
	if (ref->charged) {
		fChargedBytes -= s->fGeometry.allocSize;
	}
	if (ref->writeLocks > 0) {
		s->fSeed++;
	}
	IOFreeType(ref, IOSurfaceClientRef);
	return s;
}

void
IOSurfaceRootUserClient::releaseDropped(IOSurface *surface)
{
	IOMemoryMap *map;
	while ((map = removeMappingForDescriptor(surface->fMemory)) != NULL) {
		map->release();
	}
	surface->release();
}

#pragma mark structures

IOReturn
IOSurfaceRootUserClient::copyIn(IOExternalMethodArguments *args, void *buf, uint32_t max, uint32_t *size)
{
	IOMemoryDescriptor *md = args->structureInputDescriptor;
	if (md == NULL) {
		if (args->structureInputSize > max) {
			return kIOReturnBadArgument;
		}
		bcopy(args->structureInput, buf, args->structureInputSize);
		*size = args->structureInputSize;
		return kIOReturnSuccess;
	}
	IOByteCount len = md->getLength();
	if (len > max) {
		return kIOReturnBadArgument;
	}
	IOReturn ret = md->prepare();
	if (ret != kIOReturnSuccess) {
		return ret;
	}
	if (md->readBytes(0, buf, len) != len) {
		ret = kIOReturnVMError;
	}
	md->complete();
	*size = (uint32_t)len;
	return ret;
}

IOReturn
IOSurfaceRootUserClient::copyOut(IOExternalMethodArguments *args, const void *buf, uint32_t size)
{
	IOMemoryDescriptor *md = args->structureOutputDescriptor;
	if (md == NULL) {
		if (size > args->structureOutputSize) {
			return kIOReturnNoSpace;
		}
		bcopy(buf, args->structureOutput, size);
		args->structureOutputSize = size;
		return kIOReturnSuccess;
	}
	if (size > args->structureOutputDescriptorSize) {
		return kIOReturnNoSpace;
	}
	IOReturn ret = md->prepare();
	if (ret != kIOReturnSuccess) {
		return ret;
	}
	if (size > 0 && md->writeBytes(0, buf, size) != size) {
		ret = kIOReturnVMError;
	}
	md->complete();
	args->structureOutputDescriptorSize = size;
	return ret;
}

IOReturn
IOSurfaceRootUserClient::infoOut(IOExternalMethodArguments *args, IOSurface *surface)
{
	IOSurfaceABIInfo *info = (IOSurfaceABIInfo *)args->structureOutput;
	bzero(info, sizeof(*info));
	info->id = surface->getID();
	info->creatorUID = surface->fCreatorUID;
	info->creatorPID = surface->fCreatorPID;
	info->flags = surface->fDisplay != NULL ? kIOSurfaceABIInfoDisplayPool : 0;
	info->geometry = surface->fGeometry;
	args->structureOutputSize = sizeof(*info);
	return kIOReturnSuccess;
}

#pragma mark surfaces

METHOD(sCreate)
{
	IOSurfaceABIGeometry g;
	bcopy(args->structureInput, &g, sizeof(g));
	IOReturn ret = IOSurfaceCheckGeometry(&g);
	if (ret != kIOReturnSuccess) {
		return ret;
	}
	uint64_t size = g.allocSize;

	IOLockLock(fRoot->fLock);
	if (!fOpen) {
		ret = kIOReturnNotOpen;
	} else if (fChargedBytes + size > fRoot->fLimitClient ||
	    (uint64_t)fRoot->fTotalBytes + size > fRoot->fLimitTotal) {
		ret = kIOReturnNoResources;
	} else {
		fChargedBytes += size;
		OSAddAtomic64((SInt64)size, &fRoot->fTotalBytes);
	}
	IOLockUnlock(fRoot->fLock);
	if (ret != kIOReturnSuccess) {
		return ret;
	}

	IOSurface *surface = OSTypeAlloc(IOSurface);
	if (surface == NULL) {
		ret = kIOReturnNoMemory;
	} else if ((ret = surface->initWithGeometry(fRoot, &g)) == kIOReturnSuccess) {
		IOLockLock(fRoot->fTableLock);
		ret = fRoot->fSurfaceIDs.assignID(&surface->fLink, &fRoot->fNextSurfaceID);
		IOLockUnlock(fRoot->fTableLock);
	}
	if (ret != kIOReturnSuccess) {
		bool initialized = surface != NULL && surface->fRoot != NULL;
		OSSafeReleaseNULL(surface);
		IOLockLock(fRoot->fLock);
		fChargedBytes -= size;
		if (!initialized) {
			OSAddAtomic64(-(SInt64)size, &fRoot->fTotalBytes);
		}
		IOLockUnlock(fRoot->fLock);
		return ret;
	}

	IOLockLock(fRoot->fLock);
	fRoot->fCreated++;
	if (fOpen) {
		ret = holdSurface(surface, true);
	} else {
		ret = kIOReturnNotOpen;
	}
	if (ret != kIOReturnSuccess) {
		fChargedBytes -= size;
		IOLockUnlock(fRoot->fLock);
		surface->release();
		return ret;
	}
	infoOut(args, surface);
	IOLockUnlock(fRoot->fLock);
	return kIOReturnSuccess;
}

METHOD(sRelease)
{
	IOSurface *drop = NULL;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface((uint32_t)args->scalarInput[0]);
	if (ref != NULL && --ref->refs == 0) {
		drop = dropSurface(ref);
	}
	IOLockUnlock(fRoot->fLock);
	if (drop != NULL) {
		releaseDropped(drop);
	}
	return ref != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

IOReturn
IOSurfaceRootUserClient::lookUp(IOSurface *surface, IOExternalMethodArguments *args)
{
	IOLockLock(fRoot->fLock);
	IOReturn ret = fOpen ? holdSurface(surface, false) : kIOReturnNotOpen;
	if (ret == kIOReturnSuccess) {
		infoOut(args, surface);
	}
	IOLockUnlock(fRoot->fLock);
	if (ret != kIOReturnSuccess) {
		surface->release();
	}
	return ret;
}

METHOD(sLookupID)
{
	uint32_t id = (uint32_t)args->scalarInput[0];
	IOSurface *surface = fRoot->copySurfaceByID(id);
	if (surface == NULL) {
		return kIOReturnNotFound;
	}
	IOLockLock(fRoot->fLock);
	bool held = findSurface(id) != NULL;
	IOLockUnlock(fRoot->fLock);
	if (!held && !fRoot->canLookUpGlobal(surface, kauth_getuid())) {
		surface->release();
		return kIOReturnNotPermitted;
	}
	return lookUp(surface, args);
}

METHOD(sCreatePort)
{
	IOSurface *surface = NULL;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface((uint32_t)args->scalarInput[0]);
	if (ref != NULL) {
		surface = ref->surface;
		surface->retain();
	}
	IOLockUnlock(fRoot->fLock);
	if (surface == NULL) {
		return kIOReturnNotFound;
	}
	mach_port_name_t name = MACH_PORT_NULL;
	IOReturn ret = copyPortNameForObjectInTask(current_task(), surface, &name);
	surface->release();
	if (ret == kIOReturnSuccess && !MACH_PORT_VALID(name)) {
		ret = kIOReturnNoResources;
	}
	args->scalarOutput[0] = name;
	return ret;
}

METHOD(sLookupPort)
{
	OSObject *obj = NULL;
	if (copyObjectForPortNameInTask(current_task(), (mach_port_name_t)args->scalarInput[0], &obj) !=
	    kIOReturnSuccess || obj == NULL) {
		return kIOReturnNotFound;
	}
	IOSurface *surface = OSDynamicCast(IOSurface, obj);
	if (surface == NULL) {
		obj->release();
		return kIOReturnBadArgument;
	}
	return lookUp(surface, args);
}

METHOD(sMap)
{
	uint64_t flags = args->scalarInput[1];
	if ((flags & ~(uint64_t)kIOSurfaceABIMapFlagsKnown) != 0) {
		return kIOReturnBadArgument;
	}
	if (current_task() != fTask) {
		return kIOReturnNotPermitted;
	}
	IOSurface *surface = NULL;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = fOpen ? findSurface((uint32_t)args->scalarInput[0]) : NULL;
	if (ref != NULL) {
		surface = ref->surface;
		surface->retain();
	}
	IOLockUnlock(fRoot->fLock);
	if (surface == NULL) {
		return kIOReturnNotFound;
	}
	IOReturn ret = kIOReturnUnsupported;
	mach_vm_address_t addr = 0;
	if (surface->fDisplay != NULL) {
		ret = fRoot->mapDisplayMemory(surface->fDisplay, surface->fGeometry.allocSize,
		    (flags & kIOSurfaceABIMapReadOnly) != 0, &addr);
	}
	if (ret == kIOReturnSuccess) {
		args->scalarOutput[0] = addr;
		args->scalarOutput[1] = surface->fGeometry.allocSize;
	}
	surface->release();
	return ret;
}

METHOD(sLock)
{
	uint32_t options = (uint32_t)args->scalarInput[1];
	if (options & ~(kIOSurfaceABILockReadOnly | kIOSurfaceABILockAvoidSync)) {
		return kIOReturnBadArgument;
	}
	IOSurface *surface = NULL;
	IOReturn ret = kIOReturnSuccess;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface((uint32_t)args->scalarInput[0]);
	if (ref == NULL) {
		ret = kIOReturnNotFound;
	} else {
		uint32_t *count = (options & kIOSurfaceABILockReadOnly) ? &ref->readLocks : &ref->writeLocks;
		if (*count == UINT32_MAX) {
			ret = kIOReturnNoResources;
		} else {
			(*count)++;
			args->scalarOutput[0] = ref->surface->fSeed;
			surface = ref->surface;
			surface->retain();
		}
	}
	IOLockUnlock(fRoot->fLock);
	if (surface != NULL) {
		uint32_t mode = surface->fGeometry.cacheMode;
		if ((mode == kIOSurfaceABICacheCopyback || mode == kIOSurfaceABICacheCopybackInner) &&
		    !(options & kIOSurfaceABILockAvoidSync)) {
			surface->fMemory->performOperation(kIOMemoryIncoherentIOFlush, 0, surface->fGeometry.allocSize);
		}
		surface->release();
	}
	return ret;
}

METHOD(sUnlock)
{
	uint32_t options = (uint32_t)args->scalarInput[1];
	if (options & ~(kIOSurfaceABILockReadOnly | kIOSurfaceABILockAvoidSync)) {
		return kIOReturnBadArgument;
	}
	IOSurface *surface = NULL;
	IOReturn ret = kIOReturnSuccess;
	bool write = !(options & kIOSurfaceABILockReadOnly);
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface((uint32_t)args->scalarInput[0]);
	if (ref == NULL) {
		ret = kIOReturnNotFound;
	} else {
		uint32_t *count = write ? &ref->writeLocks : &ref->readLocks;
		if (*count == 0) {
			ret = kIOReturnNotOpen;
		} else {
			(*count)--;
			if (write) {
				ref->surface->fSeed++;
			}
			args->scalarOutput[0] = ref->surface->fSeed;
			surface = ref->surface;
			surface->retain();
		}
	}
	IOLockUnlock(fRoot->fLock);
	if (surface != NULL) {
		uint32_t mode = surface->fGeometry.cacheMode;
		if (write && (mode == kIOSurfaceABICacheCopyback || mode == kIOSurfaceABICacheCopybackInner) &&
		    !(options & kIOSurfaceABILockAvoidSync)) {
			surface->fMemory->performOperation(kIOMemoryIncoherentIOStore, 0, surface->fGeometry.allocSize);
		}
		surface->release();
	}
	return ret;
}

METHOD(sGetSeed)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface((uint32_t)args->scalarInput[0]);
	if (ref != NULL) {
		args->scalarOutput[0] = ref->surface->fSeed;
	}
	IOLockUnlock(fRoot->fLock);
	return ref != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

METHOD(sSetInUse)
{
	bool inUse = args->scalarInput[1] != 0;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface((uint32_t)args->scalarInput[0]);
	if (ref != NULL && ref->inUse != inUse) {
		ref->inUse = inUse;
		if (inUse) {
			ref->surface->fUseCount++;
		} else if (ref->surface->fUseCount > 0) {
			ref->surface->fUseCount--;
		}
	}
	IOLockUnlock(fRoot->fLock);
	return ref != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

METHOD(sGetUseCount)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface((uint32_t)args->scalarInput[0]);
	if (ref != NULL) {
		args->scalarOutput[0] = ref->surface->fUseCount;
	}
	IOLockUnlock(fRoot->fLock);
	return ref != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

#pragma mark values

static const OSSymbol *
value_key(const IOSurfaceABIValueHeader *h, const uint8_t *after, uint32_t avail)
{
	if (h->keySize < 2 || h->keySize > kIOSurfaceABIMaxKeySize || h->keySize > avail ||
	    after[h->keySize - 1] != '\0' || strnlen((const char *)after, h->keySize) != h->keySize - 1) {
		return NULL;
	}
	return OSSymbol::withCString((const char *)after);
}

METHOD(sSetValue)
{
	uint32_t max = sizeof(IOSurfaceABIValueHeader) + kIOSurfaceABIMaxKeySize + kIOSurfaceABIMaxValueSize, size;
	uint8_t *buf = (uint8_t *)IOMallocData(max);
	if (buf == NULL) {
		return kIOReturnNoMemory;
	}
	IOReturn ret = copyIn(args, buf, max, &size);
	const IOSurfaceABIValueHeader *h = (const IOSurfaceABIValueHeader *)buf;
	const OSSymbol *key = NULL;
	OSData *value = NULL;
	if (ret == kIOReturnSuccess &&
	    (size < sizeof(*h) || h->valueSize > kIOSurfaceABIMaxValueSize ||
	    (uint64_t)sizeof(*h) + h->keySize + h->valueSize != size ||
	    (key = value_key(h, buf + sizeof(*h), size - sizeof(*h))) == NULL)) {
		ret = kIOReturnBadArgument;
	}
	if (ret == kIOReturnSuccess &&
	    (value = OSData::withBytes(buf + sizeof(*h) + h->keySize, h->valueSize)) == NULL) {
		ret = kIOReturnNoMemory;
	}
	if (ret == kIOReturnSuccess) {
		IOLockLock(fRoot->fLock);
		IOSurfaceClientRef *ref = findSurface(h->id);
		if (ref == NULL) {
			ret = kIOReturnNotFound;
		} else {
			IOSurface *s = ref->surface;
			OSData *old = OSDynamicCast(OSData, s->fValues->getObject(key));
			uint32_t oldSize = old != NULL ? old->getLength() + key->getLength() : 0;
			uint32_t newSize = h->valueSize + key->getLength();
			if (s->fValuesSize - oldSize + newSize > kIOSurfaceABIMaxValuesSize) {
				ret = kIOReturnNoSpace;
			} else if (!s->fValues->setObject(key, value)) {
				ret = kIOReturnNoMemory;
			} else {
				s->fValuesSize = s->fValuesSize - oldSize + newSize;
			}
		}
		IOLockUnlock(fRoot->fLock);
	}
	OSSafeReleaseNULL(key);
	OSSafeReleaseNULL(value);
	IOFreeData(buf, max);
	return ret;
}

static const OSSymbol *
key_in(IOExternalMethodArguments *args, uint32_t *id)
{
	if (args->structureInputDescriptor != NULL || args->structureInputSize < sizeof(IOSurfaceABIValueHeader)) {
		return NULL;
	}
	const IOSurfaceABIValueHeader *h = (const IOSurfaceABIValueHeader *)args->structureInput;
	if ((uint64_t)sizeof(*h) + h->keySize != args->structureInputSize) {
		return NULL;
	}
	*id = h->id;
	return value_key(h, (const uint8_t *)(h + 1), args->structureInputSize - sizeof(*h));
}

METHOD(sCopyValue)
{
	uint32_t id;
	const OSSymbol *key = key_in(args, &id);
	if (key == NULL) {
		return kIOReturnBadArgument;
	}
	IOReturn ret = kIOReturnSuccess;
	OSData *value = NULL;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface(id);
	if (ref == NULL) {
		ret = kIOReturnNotFound;
	} else if ((value = OSDynamicCast(OSData, ref->surface->fValues->getObject(key))) == NULL) {
		ret = kIOReturnNotFound;
	} else {
		value->retain();
	}
	IOLockUnlock(fRoot->fLock);
	key->release();
	if (value != NULL) {
		ret = copyOut(args, value->getBytesNoCopy(), value->getLength());
		value->release();
	}
	return ret;
}

METHOD(sRemoveValue)
{
	uint32_t id;
	const OSSymbol *key = key_in(args, &id);
	if (key == NULL) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface(id);
	if (ref != NULL) {
		IOSurface *s = ref->surface;
		OSData *old = OSDynamicCast(OSData, s->fValues->getObject(key));
		if (old != NULL) {
			s->fValuesSize -= old->getLength() + key->getLength();
			s->fValues->removeObject(key);
		}
	}
	IOLockUnlock(fRoot->fLock);
	key->release();
	return ref != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

static uint32_t
record_size(uint32_t keySize, uint32_t valueSize)
{
	return (uint32_t)((sizeof(IOSurfaceABIValueHeader) + keySize + valueSize + 7) & ~7ul);
}

METHOD(sCopyAllValues)
{
	uint32_t id = (uint32_t)args->scalarInput[0];
	uint32_t capacity = args->structureOutputDescriptor != NULL ? args->structureOutputDescriptorSize :
	    args->structureOutputSize;
	uint8_t *buf = NULL;
	uint32_t bufSize = 0;
	IOReturn ret;
	for (int tries = 0;; tries++) {
		uint32_t need = 0, used = 0;
		ret = kIOReturnSuccess;
		IOLockLock(fRoot->fLock);
		IOSurfaceClientRef *ref = findSurface(id);
		OSCollectionIterator *it = NULL;
		if (ref == NULL) {
			ret = kIOReturnNotFound;
		} else if ((it = OSCollectionIterator::withCollection(ref->surface->fValues)) == NULL) {
			ret = kIOReturnNoMemory;
		} else {
			const OSSymbol *key;
			while ((key = OSDynamicCast(OSSymbol, it->getNextObject())) != NULL) {
				OSData *v = OSDynamicCast(OSData, ref->surface->fValues->getObject(key));
				uint32_t ks = key->getLength() + 1, vs = v != NULL ? v->getLength() : 0;
				uint32_t rs = record_size(ks, vs);
				if (buf != NULL && used + rs <= bufSize) {
					IOSurfaceABIValueHeader *h = (IOSurfaceABIValueHeader *)(buf + used);
					bzero(h, rs);
					h->id = id;
					h->keySize = ks;
					h->valueSize = vs;
					bcopy(key->getCStringNoCopy(), h + 1, ks);
					if (vs > 0) {
						bcopy(v->getBytesNoCopy(), (uint8_t *)(h + 1) + ks, vs);
					}
					used += rs;
				}
				need += rs;
			}
			it->release();
		}
		IOLockUnlock(fRoot->fLock);
		if (ret != kIOReturnSuccess) {
			break;
		}
		if (need > capacity) {
			args->scalarOutput[0] = need;
			if (args->structureOutputDescriptor != NULL) {
				args->structureOutputDescriptorSize = 0;
			} else {
				args->structureOutputSize = 0;
			}
			break;
		}
		if (buf != NULL && used == need) {
			args->scalarOutput[0] = 0;
			ret = copyOut(args, buf, used);
			break;
		}

		if (buf != NULL) {
			IOFreeData(buf, bufSize);
		}
		bufSize = need > 0 ? need : 8;
		if (tries > 8 || (buf = (uint8_t *)IOMallocData(bufSize)) == NULL) {
			buf = NULL;
			ret = kIOReturnNoMemory;
			break;
		}
	}
	if (buf != NULL) {
		IOFreeData(buf, bufSize);
	}
	return ret;
}

METHOD(sRemoveAllValues)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface((uint32_t)args->scalarInput[0]);
	if (ref != NULL) {
		ref->surface->fValues->flushCollection();
		ref->surface->fValuesSize = 0;
	}
	IOLockUnlock(fRoot->fLock);
	return ref != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

METHOD(sSetPurgeable)
{
	if (args->scalarInput[1] > 3) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fRoot->fLock);
	bool held = findSurface((uint32_t)args->scalarInput[0]) != NULL;
	IOLockUnlock(fRoot->fLock);
	args->scalarOutput[0] = 0;
	return held ? kIOReturnSuccess : kIOReturnNotFound;
}

#pragma mark timelines

IOSurfaceClientTimelineRef *
IOSurfaceRootUserClient::findTimeline(uint32_t id) const
{
	return fTimelines.find(id);
}

void
IOSurfaceRootUserClient::assignSlot(IOSurfaceClientTimelineRef *r)
{
	if (r->slot != kIOSurfaceNoSlot || fValueSlots == NULL || fSlotCount >= kIOSurfaceABIValueSlots) {
		return;
	}
	for (uint32_t w = 0; w < kIOSurfaceABIValueSlots / 64; w++) {
		if (fSlotsUsed[w] == ~0ull) {
			continue;
		}
		uint32_t bit = (uint32_t)__builtin_ctzll(~fSlotsUsed[w]);
		fSlotsUsed[w] |= 1ull << bit;
		fSlotCount++;
		r->slot = w * 64 + bit;
		r->slotAddress = &fValueSlots[r->slot];
		IOSurfaceTimeline *t = r->timeline;
		r->slotNext = t->fSlotRefs;
		t->fSlotRefs = r;
		t->storeSlot(r->slotAddress);
		return;
	}
}

void
IOSurfaceRootUserClient::freeSlot(IOSurfaceClientTimelineRef *r)
{
	if (r->slot == kIOSurfaceNoSlot) {
		return;
	}
	for (IOSurfaceClientTimelineRef **p = &r->timeline->fSlotRefs; *p != NULL; p = &(*p)->slotNext) {
		if (*p == r) {
			*p = r->slotNext;
			break;
		}
	}
	__atomic_store_n(r->slotAddress, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&r->slotAddress[kIOSurfaceABIValueSlots], 0, __ATOMIC_RELEASE);
	__atomic_store_n(&r->slotAddress[2 * kIOSurfaceABIValueSlots], 0, __ATOMIC_RELEASE);
	fSlotsUsed[r->slot / 64] &= ~(1ull << (r->slot % 64));
	fSlotCount--;
	r->slot = kIOSurfaceNoSlot;
	r->slotAddress = NULL;
	r->slotNext = NULL;
}

IOReturn
IOSurfaceRootUserClient::holdTimeline(IOSurfaceTimeline *t, uint64_t *slot, bool lookup)
{
	uint32_t id = t->getID();
	IOSurfaceClientTimelineRef *r = findTimeline(id);
	if (r != NULL) {
		if (r->refs == UINT32_MAX) {
			return kIOReturnNoResources;
		}
		r->refs++;
		t->release();
		assignSlot(r);
		*slot = r->slot != kIOSurfaceNoSlot ? r->slot : kIOSurfaceABINoSlot;
		return kIOReturnSuccess;
	}
	if (fTimelines.count >= fRoot->fLimitClientTimelines) {
		return kIOReturnNoResources;
	}
	r = IOMallocType(IOSurfaceClientTimelineRef);
	if (r == NULL) {
		return kIOReturnNoMemory;
	}
	r->timeline = t;
	r->id = id;
	r->refs = 1;
	r->slot = kIOSurfaceNoSlot;
	r->slotAddress = NULL;
	r->slotNext = NULL;
	r->promise = NULL;
	if (!fTimelines.insert(r)) {
		IOFreeType(r, IOSurfaceClientTimelineRef);
		return kIOReturnNoMemory;
	}
	if (lookup) {
		for (IOSurfaceClientPromise *p = fPromises; p != NULL; p = p->next) {
			if (p->ref == NULL && p->timeline == t) {
				p->ref = r;
				r->promise = p;
				keptPromise(r);
				break;
			}
		}
	}
	assignSlot(r);
	*slot = r->slot != kIOSurfaceNoSlot ? r->slot : kIOSurfaceABINoSlot;
	return kIOReturnSuccess;
}

IOSurfaceTimeline *
IOSurfaceRootUserClient::copyHeldTimeline(uint32_t id)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline(id);
	IOSurfaceTimeline *t = r != NULL ? r->timeline : NULL;
	if (t != NULL) {
		t->retain();
	}
	IOLockUnlock(fRoot->fLock);
	return t;
}

METHOD(sTimelineCreate)
{
	IOSurfaceTimeline *t = OSTypeAlloc(IOSurfaceTimeline);
	if (t == NULL || !t->initWithRoot(fRoot, args->scalarInput[0])) {
		OSSafeReleaseNULL(t);
		return kIOReturnNoMemory;
	}
	IOLockLock(fRoot->fTableLock);
	IOReturn ret = fRoot->fTimelineIDs.assignID(&t->fLink, &fRoot->fNextTimelineID);
	IOLockUnlock(fRoot->fTableLock);
	if (ret != kIOReturnSuccess) {
		t->release();
		return ret;
	}
	uint32_t id = t->getID();
	uint64_t slot = kIOSurfaceABINoSlot;
	IOLockLock(fRoot->fLock);
	ret = fOpen ? holdTimeline(t, &slot, false) : kIOReturnNotOpen;
	IOLockUnlock(fRoot->fLock);
	if (ret != kIOReturnSuccess) {
		t->release();
		return ret;
	}
	args->scalarOutput[0] = id;
	args->scalarOutput[1] = slot;
	return kIOReturnSuccess;
}

METHOD(sTimelineRelease)
{
	IOSurfaceTimeline *drop = NULL;
	IOSurfaceWaiterImpl *gone = NULL;
	uint32_t id = (uint32_t)args->scalarInput[0];
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline(id);
	if (r != NULL && --r->refs == 0) {
		fTimelines.remove(r);
		drop = r->timeline;
		disarmNotifies(drop, true, MACH_PORT_NULL, 0, &gone);
		keptPromise(r);
		if (r->promise != NULL) {
			r->promise->ref = NULL;
		}
		freeSlot(r);
		IOFreeType(r, IOSurfaceClientTimelineRef);
	}
	IOLockUnlock(fRoot->fLock);
	freeNotifies(gone);
	OSSafeReleaseNULL(drop);
	return r != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

METHOD(sTimelineCreatePort)
{
	IOSurfaceTimeline *t = copyHeldTimeline((uint32_t)args->scalarInput[0]);
	if (t == NULL) {
		return kIOReturnNotFound;
	}
	mach_port_name_t name = MACH_PORT_NULL;
	IOReturn ret = copyPortNameForObjectInTask(current_task(), t, &name);
	t->release();
	if (ret == kIOReturnSuccess && !MACH_PORT_VALID(name)) {
		ret = kIOReturnNoResources;
	}
	args->scalarOutput[0] = name;
	return ret;
}

METHOD(sTimelineLookupPort)
{
	OSObject *obj = NULL;
	if (copyObjectForPortNameInTask(current_task(), (mach_port_name_t)args->scalarInput[0], &obj) !=
	    kIOReturnSuccess || obj == NULL) {
		return kIOReturnNotFound;
	}
	IOSurfaceTimeline *t = OSDynamicCast(IOSurfaceTimeline, obj);
	if (t == NULL) {
		obj->release();
		return kIOReturnBadArgument;
	}
	uint32_t id = t->getID();
	uint64_t slot = kIOSurfaceABINoSlot;
	IOLockLock(fRoot->fLock);
	uint64_t value = t->legacyValueLocked();
	IOReturn ret = fOpen ? holdTimeline(t, &slot, true) : kIOReturnNotOpen;
	IOLockUnlock(fRoot->fLock);
	if (ret != kIOReturnSuccess) {
		t->release();
		return ret;
	}
	args->scalarOutput[0] = id;
	args->scalarOutput[1] = value;
	args->scalarOutput[2] = slot;
	return kIOReturnSuccess;
}

METHOD(sTimelineMapValues)
{
	if (args->scalarInput[0] & ~(uint64_t)kIOSurfaceABIMapValuesFailed) {
		return kIOReturnBadArgument;
	}
	bool legacy = args->scalarInput[0] == 0;
	mach_vm_offset_t offset = legacy ? 2 * kIOSurfaceABIValuePageSize : 0;
	mach_vm_size_t size = legacy ? kIOSurfaceABIValuePageSize : 2 * kIOSurfaceABIValuePageSize;
	const mach_vm_size_t total = 3 * kIOSurfaceABIValuePageSize;
	if (current_task() != fTask) {
		return kIOReturnNotPermitted;
	}
	IOLockLock(fRoot->fLock);
	bool open = fOpen;
	IOBufferMemoryDescriptor *md = fValues;
	if (md != NULL) {
		md->retain();
	}
	IOLockUnlock(fRoot->fLock);
	if (!open) {
		return kIOReturnNotOpen;
	}
	if (md == NULL) {
		IOBufferMemoryDescriptor *made = IOBufferMemoryDescriptor::inTaskWithOptions(NULL,
		    kIOMemoryPageable | kIOMemoryKernelUserShared | kIODirectionInOut, total, page_size);
		if (made == NULL) {
			return kIOReturnNoMemory;
		}
		if (made->prepare() != kIOReturnSuccess) {
			made->release();
			return kIOReturnNoMemory;
		}
		IOMemoryMap *map = made->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
		if (map == NULL) {
			made->complete();
			made->release();
			return kIOReturnNoMemory;
		}
		bzero((void *)map->getVirtualAddress(), total);
		IOLockLock(fRoot->fLock);
		open = fOpen;
		if (open && fValues == NULL) {
			fValues = made;
			fValuesMap = map;
			fValueSlots = (volatile uint64_t *)map->getVirtualAddress();
			made = NULL;
			map = NULL;
		}
		md = fValues;
		if (md != NULL) {
			md->retain();
		}
		IOLockUnlock(fRoot->fLock);
		if (made != NULL) {
			map->release();
			made->complete();
			made->release();
		}
		if (!open) {
			OSSafeReleaseNULL(md);
			return kIOReturnNotOpen;
		}
	}
	mach_vm_address_t addr = 0;
	int error = pie_mmap_memory(md, offset, get_task_map(current_task()), &addr, size, PROT_READ, 0,
	    kIOMapDefaultCache);
	md->release();
	if (error != 0) {
		return error == ENOMEM ? kIOReturnNoMemory : kIOReturnBadArgument;
	}
	args->scalarOutput[0] = addr;
	args->scalarOutput[1] = size;
	return kIOReturnSuccess;
}

void
IOSurfaceRootUserClient::orphanDeferred()
{
	while (fDeferred != NULL) {
		IOSurfaceDeferredFail *d = fDeferred;
		fDeferred = d->clientNext;
		d->client = NULL;
		d->clientNext = NULL;
		d->clientPrev = NULL;
		fDeferredCount--;
		IOSurfaceTimeline *t = d->timeline;
		for (IOSurfaceDeferredFail *o = t->fDeferred; o != NULL; o = o->next) {
			if (o != d && o->client == NULL && IOSurfaceDeferredMerge(o, d, t->fValue)) {
				IOSurfaceDeferredFail **link = &t->fDeferred;
				while (*link != d) {
					link = &(*link)->next;
				}
				*link = d->next;
				t->fDeferredCount--;
				IOFreeType(d, IOSurfaceDeferredFail);
				break;
			}
		}
		t->retain();
		uint64_t old = t->fValue;
		t->settleLocked();
		t->finishLocked(old);
		t->release();
	}
}

void
IOSurfaceRootUserClient::dropPromise(IOSurfaceClientPromise *p)
{
	*p->prev = p->next;
	if (p->next != NULL) {
		p->next->prev = p->prev;
	}
	*p->timelinePrev = p->timelineNext;
	if (p->timelineNext != NULL) {
		p->timelineNext->timelinePrev = p->timelinePrev;
	}
	if (p->ref != NULL) {
		p->ref->promise = NULL;
	}
	p->timeline->fPromiseCount--;
	fPromiseCount--;
	p->timeline->release();
	IOFreeType(p, IOSurfaceClientPromise);
}

void
IOSurfaceRootUserClient::keptPromise(IOSurfaceClientTimelineRef *r)
{
	if (r->promise != NULL && r->promise->value <= r->timeline->fValue) {
		dropPromise(r->promise);
	}
}

void
IOSurfaceRootUserClient::prunePromises()
{
	for (IOSurfaceClientPromise *p = fPromises, *next; p != NULL; p = next) {
		next = p->next;
		if (p->value <= p->timeline->fValue) {
			dropPromise(p);
		}
	}
}

static void
addPoint(IOSurfaceClientPromise *p, uint64_t point, uint64_t reached)
{
	uint32_t n = 0;
	bool known = false;
	for (uint32_t i = 0; i < p->pointCount; i++) {
		known |= p->points[i] == point;
		if (p->points[i] > reached) {
			p->points[n++] = p->points[i];
		}
	}
	p->pointCount = n;
	if (known) {
		return;
	}
	uint32_t i = n;
	if (n == kIOSurfaceABIMaxPromisePoints) {
		if (point < p->points[n - 2]) {
			i = n - 2;
		} else if (point > p->points[n - 1]) {
			p->points[n - 1] = point;
			return;
		} else {
			return;
		}
	} else {
		n++;
	}
	while (i > 0 && p->points[i - 1] > point) {
		p->points[i] = p->points[i - 1];
		i--;
	}
	p->points[i] = point;
	p->pointCount = n;
}

IOReturn
IOSurfaceRootUserClient::promise(IOSurfaceClientTimelineRef *r, uint64_t point)
{
	IOSurfaceTimeline *t = r->timeline;
	if (point <= t->fValue) {
		return kIOReturnSuccess;
	}
	IOSurfaceClientPromise *p = r->promise;
	if (p == NULL) {
		if (fPromiseCount >= fRoot->fLimitClientPromises) {
			prunePromises();
			if (fPromiseCount >= fRoot->fLimitClientPromises) {
				return kIOReturnNoResources;
			}
		}
		if (t->fPromiseCount >= kIOSurfaceABIMaxTimelinePromises) {
			for (IOSurfaceClientPromise *q = t->fPromises, *next; q != NULL; q = next) {
				next = q->timelineNext;
				if (q->value <= t->fValue) {
					q->client->dropPromise(q);
				}
			}
			if (t->fPromiseCount >= kIOSurfaceABIMaxTimelinePromises) {
				return kIOReturnNoResources;
			}
		}
		p = IOMallocType(IOSurfaceClientPromise);
		if (p == NULL) {
			return kIOReturnNoMemory;
		}
		t->retain();
		p->timeline = t;
		p->client = this;
		p->ref = r;
		p->value = point;
		p->pointCount = 0;
		p->next = fPromises;
		p->prev = &fPromises;
		if (fPromises != NULL) {
			fPromises->prev = &p->next;
		}
		fPromises = p;
		p->timelineNext = t->fPromises;
		p->timelinePrev = &t->fPromises;
		if (t->fPromises != NULL) {
			t->fPromises->timelinePrev = &p->timelineNext;
		}
		t->fPromises = p;
		t->fPromiseCount++;
		fPromiseCount++;
		r->promise = p;
	} else if (point > p->value) {
		p->value = point;
	}
	addPoint(p, point, t->fValue);
	if (t->fDeferred != NULL) {
		uint64_t old = t->fValue;
		t->settleLocked();
		t->finishLocked(old);
	}
	if (point > t->fPending) {
		t->fPending = point;
		t->reachWaiters();
	}
	return kIOReturnSuccess;
}

METHOD(sTimelineSignal)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline((uint32_t)args->scalarInput[0]);
	if (r != NULL) {
		r->timeline->signalLocked(args->scalarInput[1]);
		keptPromise(r);
	}
	IOLockUnlock(fRoot->fLock);
	return r != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

METHOD(sTimelineAddPending)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline((uint32_t)args->scalarInput[0]);
	IOReturn ret = r != NULL ? promise(r, args->scalarInput[1]) : kIOReturnNotFound;
	IOLockUnlock(fRoot->fLock);
	return ret;
}

METHOD(sTimelineFail)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline((uint32_t)args->scalarInput[0]);
	if (r != NULL) {
		r->timeline->deferFailLocked(this, args->scalarInput[1]);
		keptPromise(r);
	}
	IOLockUnlock(fRoot->fLock);
	return r != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

METHOD(sTimelineReserve)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline((uint32_t)args->scalarInput[0]);
	IOReturn ret = kIOReturnNotFound;
	if (r != NULL) {
		IOSurfaceTimeline *t = r->timeline;
		ret = t->fPending == args->scalarInput[1] && t->fValue == args->scalarInput[2] ?
		    promise(r, args->scalarInput[3]) : kIOReturnBusy;
	}
	IOLockUnlock(fRoot->fLock);
	return ret;
}

METHOD(sTimelineGetFailedValue)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline((uint32_t)args->scalarInput[0]);
	if (r != NULL) {
		args->scalarOutput[0] = r->timeline->fValue;
		args->scalarOutput[1] = r->timeline->fPending;
		args->scalarOutput[2] = r->timeline->fFailed;
	}
	IOLockUnlock(fRoot->fLock);
	return r != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

METHOD(sTimelineGetValue)
{
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline((uint32_t)args->scalarInput[0]);
	if (r != NULL) {
		args->scalarOutput[0] = r->timeline->legacyValueLocked();
		args->scalarOutput[1] = r->timeline->legacyValueLocked(true);
	}
	IOLockUnlock(fRoot->fLock);
	return r != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

IOReturn
IOSurfaceRootUserClient::waitTimelines(IOSurfaceTimeline **timelines, const uint64_t *values, uint32_t count,
    uint32_t flags, uint64_t timeout, uint32_t *index)
{
	IOSurfaceWaiterImpl *ws = IONewZero(IOSurfaceWaiterImpl, count);
	if (ws == NULL) {
		return kIOReturnNoMemory;
	}
	uint64_t deadline = 0;
	if (timeout != kIOSurfaceABIWaitForever && timeout != 0) {
		uint64_t abs;
		nanoseconds_to_absolutetime(timeout, &abs);
		deadline = mach_absolute_time() + abs;
		if (deadline < abs) {
			timeout = kIOSurfaceABIWaitForever;
		}
	}
	IOSurfaceWaitContext ctx = { 0 };
	IOReturn ret = kIOReturnSuccess;
	IOLockLock(fRoot->fLock);
	for (uint32_t i = 0; i < count; i++) {
		IOSurfaceWaiterImpl *w = &ws[i];
		w->kind = kIOSurfaceWaiterSleep;
		w->point = values[i];
		w->pendingMode = (flags & kIOSurfaceABIWaitPending) != 0;
		w->ctx = &ctx;
		w->timeline = timelines[i];
		if (IOSurfaceTimeline::reached(timelines[i], w)) {
			w->reached = true;
			ctx.reached++;
		}
		if (!w->reached || (flags & kIOSurfaceABIWaitAll)) {
			IOSurfaceTimeline::arm(timelines[i], w);
		}
	}
	uint32_t failed = UINT32_MAX;
	for (;;) {
		for (uint32_t i = 0; i < count && ctx.reached > 0; i++) {
			if (ws[i].reached && timelines[i]->failedLocked(ws[i].point)) {
				failed = i;
				break;
			}
		}
		if (failed != UINT32_MAX) {
			ret = kIOReturnDeviceError;
			break;
		}
		bool done = (flags & kIOSurfaceABIWaitAll) ? ctx.reached == count : ctx.reached > 0;
		if (done) {
			break;
		}
		if (timeout == 0) {
			ret = kIOReturnTimeout;
			break;
		}
		int wr = timeout == kIOSurfaceABIWaitForever ?
		    IOLockSleep(fRoot->fLock, &ctx, THREAD_INTERRUPTIBLE) :
		    IOLockSleepDeadline(fRoot->fLock, &ctx, deadline, THREAD_INTERRUPTIBLE);
		if (wr == THREAD_TIMED_OUT) {
			timeout = 0;
		} else if (wr == THREAD_INTERRUPTED || wr == THREAD_RESTART) {
			ret = kIOReturnAborted;
			break;
		}
	}
	*index = failed;
	for (uint32_t i = 0; i < count; i++) {
		if (ws[i].reached && *index == UINT32_MAX) {
			*index = i;
		}
		IOSurfaceTimeline::disarm(&ws[i]);
	}
	IOLockUnlock(fRoot->fLock);
	IODelete(ws, IOSurfaceWaiterImpl, count);
	return ret;
}

METHOD(sTimelineWait)
{
	IOSurfaceTimeline *t = copyHeldTimeline((uint32_t)args->scalarInput[0]);
	if (t == NULL) {
		return kIOReturnNotFound;
	}
	uint32_t flags = (uint32_t)args->scalarInput[2], index;
	IOReturn ret = (flags & ~(kIOSurfaceABIWaitAll | kIOSurfaceABIWaitPending)) ? kIOReturnBadArgument :
	    waitTimelines(&t, &args->scalarInput[1], 1, flags, args->scalarInput[3], &index);
	t->release();
	return ret;
}

METHOD(sTimelineWaitMultiple)
{
	IOSurfaceABIWaitMultiple *req = IOMallocType(IOSurfaceABIWaitMultiple);
	if (req == NULL) {
		return kIOReturnNoMemory;
	}
	uint32_t size = 0;
	IOReturn ret = copyIn(args, req, sizeof(*req), &size);
	uint32_t n = req->count;
	if (ret == kIOReturnSuccess &&
	    (size < offsetof(IOSurfaceABIWaitMultiple, timelines) || n == 0 || n > kIOSurfaceABIMaxWaitTimelines ||
	    size < offsetof(IOSurfaceABIWaitMultiple, timelines) + n * sizeof(req->timelines[0]) ||
	    (req->flags & ~(kIOSurfaceABIWaitAll | kIOSurfaceABIWaitPending)))) {
		ret = kIOReturnBadArgument;
	}
	IOSurfaceTimeline *ts[kIOSurfaceABIMaxWaitTimelines] = { };
	uint64_t values[kIOSurfaceABIMaxWaitTimelines];
	for (uint32_t i = 0; ret == kIOReturnSuccess && i < n; i++) {
		ts[i] = copyHeldTimeline(req->timelines[i].id);
		values[i] = req->timelines[i].value;
		if (ts[i] == NULL) {
			ret = kIOReturnNotFound;
		}
	}
	uint32_t index = UINT32_MAX;
	if (ret == kIOReturnSuccess) {
		bool legacy = args->selector == kIOSurfaceABITimelineWaitMultiple;
		ret = waitTimelines(ts, values, n, req->flags, req->timeout, &index);
		if (!legacy && (ret == kIOReturnSuccess || ret == kIOReturnDeviceError)) {
			args->scalarOutput[1] = (uint32_t)ret;
			ret = kIOReturnSuccess;
		}
	}
	for (uint32_t i = 0; i < n && i < kIOSurfaceABIMaxWaitTimelines; i++) {
		OSSafeReleaseNULL(ts[i]);
	}
	IOFreeType(req, IOSurfaceABIWaitMultiple);
	args->scalarOutput[0] = index;
	return ret;
}

void
IOSurfaceRootUserClient::sendNotification(io_user_reference_t *ref, uint32_t id, uint64_t value, uint64_t cookie,
    bool failed)
{
	io_user_reference_t res[3] = { id, value, cookie };
	sendAsyncResult64WithOptions(ref, failed ? kIOReturnDeviceError : kIOReturnSuccess, res, 3,
	    kIOUserNotifyOptionCanDrop);
	releaseAsyncReference64(ref);
}

METHOD(sTimelineNotify)
{
	if (args->asyncWakePort == MACH_PORT_NULL || args->asyncReferenceCount > kOSAsyncRef64Count) {
		return kIOReturnBadArgument;
	}
	uint32_t id = (uint32_t)args->scalarInput[0];
	uint64_t point = args->scalarInput[1], cookie = args->scalarInput[2];
	bool legacy = args->selector == kIOSurfaceABITimelineNotify;
	io_user_reference_t *ref = (io_user_reference_t *)IOMallocZeroData(sizeof(OSAsyncReference64));
	IOSurfaceWaiterImpl *w = IOMallocType(IOSurfaceWaiterImpl);
	if (ref == NULL || w == NULL) {
		if (ref != NULL) {
			IOFreeData(ref, sizeof(OSAsyncReference64));
		}
		if (w != NULL) {
			IOFreeType(w, IOSurfaceWaiterImpl);
		}
		return kIOReturnNoMemory;
	}
	bcopy(args->asyncReference, ref, args->asyncReferenceCount * sizeof(io_user_reference_t));
	IOReturn ret = kIOReturnSuccess;
	bool now = false, failed = false;
	uint64_t value = 0;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline(id);
	if (r == NULL) {
		ret = kIOReturnNotFound;
	} else if (fNotifyCount >= fRoot->fLimitClientNotifies) {
		ret = kIOReturnNoResources;
	} else if (r->timeline->fValue >= point) {
		now = true;
		value = r->timeline->notificationValueLocked(point, legacy);
		failed = r->timeline->failedLocked(point);
	} else {
		w->kind = kIOSurfaceWaiterNotify;
		w->legacy = legacy;
		w->point = point;
		w->cookie = cookie;
		w->client = this;
		w->ref = ref;
		w->wakePort = args->asyncWakePort;
		r->timeline->retain();
		IOSurfaceTimeline::arm(r->timeline, w);
		w->clientNext = fNotifies;
		fNotifies = w;
		fNotifyCount++;
		w = NULL;
		ref = NULL;
	}
	IOLockUnlock(fRoot->fLock);
	if (now) {
		sendNotification(ref, id, value, cookie, failed);
	}
	if (ref != NULL) {
		IOFreeData(ref, sizeof(OSAsyncReference64));
	}
	if (w != NULL) {
		IOFreeType(w, IOSurfaceWaiterImpl);
	}
	return ret;
}

uint32_t
IOSurfaceRootUserClient::disarmNotifies(IOSurfaceTimeline *t, bool all, mach_port_t wakePort, uint64_t cookie,
    IOSurfaceWaiterImpl **list)
{
	uint32_t n = 0;
	for (IOSurfaceWaiterImpl **p = &fNotifies; *p != NULL;) {
		IOSurfaceWaiterImpl *w = *p;

		if (w->timeline != t || (!all && (w->wakePort != wakePort || w->cookie != cookie)) ||
		    !IOSurfaceTimeline::disarm(w)) {
			p = &w->clientNext;
			continue;
		}
		*p = w->clientNext;
		w->client = NULL;
		w->clientNext = *list;
		*list = w;
		fNotifyCount--;
		n++;
	}
	return n;
}

void
IOSurfaceRootUserClient::freeNotifies(IOSurfaceWaiterImpl *list)
{
	while (list != NULL) {
		IOSurfaceWaiterImpl *w = list;
		list = w->clientNext;
		releaseAsyncReference64(w->ref);
		IOFreeData(w->ref, sizeof(OSAsyncReference64));
		w->timeline->release();
		IOFreeType(w, IOSurfaceWaiterImpl);
	}
}

METHOD(sTimelineCancelNotify)
{
	uint32_t id = (uint32_t)args->scalarInput[0];
	uint64_t cookie = args->scalarInput[1];
	uint32_t flags = (uint32_t)args->scalarInput[2];
	bool all = (flags & kIOSurfaceABICancelAll) != 0;
	args->scalarOutput[0] = 0;
	if ((flags & ~kIOSurfaceABICancelAll) || (!all && args->asyncWakePort == MACH_PORT_NULL)) {
		return kIOReturnBadArgument;
	}
	IOReturn ret = kIOReturnSuccess;
	IOSurfaceWaiterImpl *gone = NULL;
	uint32_t n = 0;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientTimelineRef *r = findTimeline(id);
	if (r == NULL) {
		ret = kIOReturnNotFound;
	} else {
		n = disarmNotifies(r->timeline, all, args->asyncWakePort, cookie, &gone);
	}
	IOLockUnlock(fRoot->fLock);
	freeNotifies(gone);
	if (ret == kIOReturnSuccess && args->asyncWakePort != MACH_PORT_NULL) {
		releaseAsyncReference64(args->asyncReference);
	}
	args->scalarOutput[0] = n;
	return ret;
}

#pragma mark diagnostics

METHOD(sStats)
{
	IOSurfaceABIStats *st = (IOSurfaceABIStats *)args->structureOutput;
	bzero(st, sizeof(*st));
	IOLockLock(fRoot->fLock);
	st->surfaces = (uint32_t)fRoot->fSurfaceCount;
	st->surfaceBytes = (uint64_t)fRoot->fTotalBytes;
	st->timelines = (uint32_t)fRoot->fTimelineCount;
	st->waiters = fRoot->fWaiterCount;
	st->clientTimelines = fTimelines.count;
	st->clients = fRoot->fClientCount;
	st->clientSurfaces = fSurfaces.count;
	st->clientBytes = fChargedBytes;
	st->limitTotal = fRoot->fLimitTotal;
	st->limitClient = fRoot->fLimitClient;
	st->scanoutMask = fRoot->fScanoutMask;
	st->created = fRoot->fCreated;
	st->clientNotifies = fNotifyCount;
	st->clientSlots = fSlotCount;
	st->clientPromises = fPromiseCount;
	IOLockUnlock(fRoot->fLock);
	args->structureOutputSize = sizeof(*st);
	return kIOReturnSuccess;
}

METHOD(sDebugSegments)
{
	if (!fRoot->fDebug || !kauth_cred_issuser(kauth_cred_get())) {
		return kIOReturnNotPrivileged;
	}
	IOSurface *surface = NULL;
	IOLockLock(fRoot->fLock);
	IOSurfaceClientRef *ref = findSurface((uint32_t)args->scalarInput[0]);
	if (ref != NULL) {
		surface = ref->surface;
		surface->retain();
	}
	IOLockUnlock(fRoot->fLock);
	if (surface == NULL) {
		return kIOReturnNotFound;
	}
	IOSurfaceABISegment segs[kIOSurfaceABIMaxSegments];
	uint32_t n = 0;
	IOByteCount offset = 0, total = surface->fMemory->getLength();
	while (offset < total && n < kIOSurfaceABIMaxSegments) {
		IOByteCount len = 0;
		addr64_t pa = surface->fMemory->getPhysicalSegment(offset, &len, kIOMemoryMapperNone);
		if (pa == 0 || len == 0) {
			break;
		}
		if (n > 0 && segs[n - 1].address + segs[n - 1].length == pa) {
			segs[n - 1].length += len;
		} else {
			segs[n].address = pa;
			segs[n].length = len;
			n++;
		}
		offset += len;
	}
	surface->release();
	return copyOut(args, segs, n * (uint32_t)sizeof(segs[0]));
}

METHOD(sUnsupported)
{
	(void)args;
	return kIOReturnUnsupported;
}
