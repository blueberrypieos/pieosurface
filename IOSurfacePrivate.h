/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef _IOSURFACE_PRIVATE_H
#define _IOSURFACE_PRIVATE_H

#include <IOKit/IOUserClient.h>
#include <IOSurface/IOSurfaceKernel.h>

#define IOSURFACE_LOG(fmt, ...) IOLog("IOSurface: " fmt "\n", ## __VA_ARGS__)

struct IOSurfaceClientRef {
	IOSurfaceClientRef *next, **prev;
	IOSurface *surface;
	uint32_t id;
	uint32_t refs;
	uint32_t readLocks, writeLocks;
	bool inUse;
	bool charged;
};

struct IOSurfaceClientPromise;

struct IOSurfaceClientTimelineRef {
	IOSurfaceClientTimelineRef *next, **prev;
	IOSurfaceTimeline *timeline;
	uint32_t id;
	uint32_t refs;
	uint32_t slot;
	volatile uint64_t *slotAddress;
	IOSurfaceClientTimelineRef *slotNext;
	IOSurfaceClientPromise *promise;
};

struct IOSurfaceClientPromise {
	IOSurfaceClientPromise *next, **prev;
	IOSurfaceClientPromise *timelineNext, **timelinePrev;
	IOSurfaceClientTimelineRef *ref;
	IOSurfaceTimeline *timeline;
	IOSurfaceRootUserClient *client;
	uint64_t value;
	uint32_t pointCount;
	uint32_t scan;
	uint64_t points[kIOSurfaceABIMaxPromisePoints];
};

struct IOSurfaceDeferredFail {
	IOSurfaceDeferredFail *next;
	IOSurfaceDeferredFail *clientNext, **clientPrev;
	IOSurfaceRootUserClient *client;
	IOSurfaceTimeline *timeline;
	uint64_t value;
	uint32_t targetCount;
	uint64_t targets[kIOSurfaceABIMaxFailTargets];
};

bool IOSurfaceDeferredAdd(IOSurfaceDeferredFail *d, uint64_t floor, uint64_t value);
bool IOSurfaceDeferredMerge(IOSurfaceDeferredFail *into, IOSurfaceDeferredFail *from, uint64_t floor);

#define kIOSurfaceNoSlot UINT32_MAX

enum { kIOSurfaceWaiterKernel = 1, kIOSurfaceWaiterSleep, kIOSurfaceWaiterNotify };
enum { kIOSurfaceWaiterIdle = 0, kIOSurfaceWaiterArmed, kIOSurfaceWaiterQueued, kIOSurfaceWaiterFiring };

struct IOSurfaceWaitContext {
	uint32_t reached;
};

struct IOSurfaceWaiterImpl {
	IOSurfaceWaiterImpl *next;
	IOSurfaceWaiterImpl *fireNext;
	IOSurfaceTimeline *timeline;
	uint64_t point;
	uint64_t value;
	uint8_t kind, state;
	bool pendingMode;
	bool legacy;
	bool reached;
	bool failed;
	IOSurfaceTimelineCallback callback;
	void *refcon;
	IOSurfaceWaitContext *ctx;
	IOSurfaceRootUserClient *client;
	IOSurfaceWaiterImpl *clientNext;
	uint64_t cookie;
	io_user_reference_t *ref;
	mach_port_t wakePort;
};

class IOSurfaceRootUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(IOSurfaceRootUserClient);

public:
	virtual bool initWithTask(task_t owningTask, void *securityToken, UInt32 type,
	    OSDictionary *properties) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose() APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
	    IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;

protected:
	virtual void free() APPLE_KEXT_OVERRIDE;

private:
	friend class IOSurfaceRoot;
	friend class IOSurfaceTimeline;

	IOSurfaceClientRef *findSurface(uint32_t id) const;
	IOReturn holdSurface(IOSurface *surface, bool charged);
	IOSurface *dropSurface(IOSurfaceClientRef *ref);

	IOSurfaceClientTimelineRef *findTimeline(uint32_t id) const;
	IOReturn holdTimeline(IOSurfaceTimeline *timeline, uint64_t *slot, bool lookup);

	void assignSlot(IOSurfaceClientTimelineRef *ref);
	void freeSlot(IOSurfaceClientTimelineRef *ref);
	IOSurfaceTimeline *copyHeldTimeline(uint32_t id);

	IOReturn waitTimelines(IOSurfaceTimeline **timelines, const uint64_t *values, uint32_t count, uint32_t flags,
	    uint64_t timeout, uint32_t *index);

	static void sendNotification(io_user_reference_t *ref, uint32_t id, uint64_t value, uint64_t cookie,
	    bool failed);

	IOReturn promise(IOSurfaceClientTimelineRef *ref, uint64_t point);
	void orphanDeferred();
	void keptPromise(IOSurfaceClientTimelineRef *ref);
	void dropPromise(IOSurfaceClientPromise *promise);
	void prunePromises();

	uint32_t disarmNotifies(IOSurfaceTimeline *timeline, bool all, mach_port_t wakePort, uint64_t cookie,
	    IOSurfaceWaiterImpl **list);

	static void freeNotifies(IOSurfaceWaiterImpl *list);

	void dropAll();

	void releaseDropped(IOSurface *surface);

	IOReturn copyIn(IOExternalMethodArguments *args, void *buf, uint32_t max, uint32_t *size);
	IOReturn copyOut(IOExternalMethodArguments *args, const void *buf, uint32_t size);

#define IOSURFACE_METHOD(name) \
	static IOReturn name(OSObject *target, void *reference, IOExternalMethodArguments *args); \
	IOReturn name ## Impl(IOExternalMethodArguments *args)
	IOSURFACE_METHOD(sCreate);
	IOSURFACE_METHOD(sRelease);
	IOSURFACE_METHOD(sLookupID);
	IOSURFACE_METHOD(sCreatePort);
	IOSURFACE_METHOD(sLookupPort);
	IOSURFACE_METHOD(sLock);
	IOSURFACE_METHOD(sUnlock);
	IOSURFACE_METHOD(sGetSeed);
	IOSURFACE_METHOD(sSetInUse);
	IOSURFACE_METHOD(sGetUseCount);
	IOSURFACE_METHOD(sSetValue);
	IOSURFACE_METHOD(sCopyValue);
	IOSURFACE_METHOD(sRemoveValue);
	IOSURFACE_METHOD(sCopyAllValues);
	IOSURFACE_METHOD(sRemoveAllValues);
	IOSURFACE_METHOD(sSetPurgeable);
	IOSURFACE_METHOD(sMap);
	IOSURFACE_METHOD(sTimelineCreate);
	IOSURFACE_METHOD(sTimelineRelease);
	IOSURFACE_METHOD(sTimelineCreatePort);
	IOSURFACE_METHOD(sTimelineLookupPort);
	IOSURFACE_METHOD(sTimelineSignal);
	IOSURFACE_METHOD(sTimelineAddPending);
	IOSURFACE_METHOD(sTimelineGetValue);
	IOSURFACE_METHOD(sTimelineMapValues);
	IOSURFACE_METHOD(sTimelineWait);
	IOSURFACE_METHOD(sTimelineWaitMultiple);
	IOSURFACE_METHOD(sTimelineNotify);
	IOSURFACE_METHOD(sTimelineCancelNotify);
	IOSURFACE_METHOD(sTimelineFail);
	IOSURFACE_METHOD(sTimelineGetFailedValue);
	IOSURFACE_METHOD(sTimelineReserve);
	IOSURFACE_METHOD(sStats);
	IOSURFACE_METHOD(sDebugSegments);
	IOSURFACE_METHOD(sUnsupported);
#undef IOSURFACE_METHOD
	static const IOExternalMethodDispatch sMethods[kIOSurfaceABIMethodCount];

	IOReturn infoOut(IOExternalMethodArguments *args, IOSurface *surface);
	IOReturn lookUp(IOSurface *surface, IOExternalMethodArguments *args);

	IOSurfaceRoot *fRoot;
	task_t fTask;
	IOSurfaceRootUserClient *fNextClient;
	IOSurfaceIndex<IOSurfaceClientRef> fSurfaces;
	uint64_t fChargedBytes;
	IOSurfaceIndex<IOSurfaceClientTimelineRef> fTimelines;
	IOSurfaceWaiterImpl *fNotifies;
	uint32_t fNotifyCount;
	IOSurfaceClientPromise *fPromises;
	uint32_t fPromiseCount;
	IOSurfaceDeferredFail *fDeferred;
	uint32_t fDeferredCount;

	IOBufferMemoryDescriptor *fValues;
	IOMemoryMap *fValuesMap;
	volatile uint64_t *fValueSlots;
	uint64_t fSlotsUsed[kIOSurfaceABIValueSlots / 64];
	uint32_t fSlotCount;
	uid_t fUID;
	pid_t fPID;
	bool fOpen;
};

struct IOSurfacePoolPiece {
	IOSurfacePoolPiece *next;
	uint64_t offset, length;
	IOMemoryDescriptor *memory;
	bool retired;
};

IOReturn IOSurfaceCheckGeometry(IOSurfaceABIGeometry *g);

#endif
