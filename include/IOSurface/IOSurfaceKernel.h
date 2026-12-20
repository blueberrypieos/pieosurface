/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
/*
 * <IOSurface/IOSurfaceKernel.h>: the IOSurface kext's interface for other
 * kexts, including GPU and display drivers.
 * A kext that uses it names com.blueberrypieos.iokit.IOSurface in its
 * OSBundleLibraries, and is loaded after it.
 *
 * - IOSurfaceRoot, the service: IOSurfaceRoot::get(), then the surfaces a
 *   task holds, by ID or by port name.
 * - IOSurface, an OSObject: a surface's geometry, placement and memory.
 *   Every copy* function returns a retained object: release() it, from
 *   thread context.
 * - IOSurfaceTimeline, an OSObject: a monotonic 64-bit timeline (the role
 *   of a shared event), with waiters that call back (IOSurfaceTimelineWaiter).
 * - IOSurfaceDisplayMemory, an OSObject: a piece of the display
 *   pool, for a display driver's own buffers (IOSurfaceRoot::copyDisplayMemory).
 *
 * Every function may block, and none may be called from interrupt
 * context or with a spin lock held.
 */
#ifndef _IOSURFACE_IOSURFACEKERNEL_H
#define _IOSURFACE_IOSURFACEKERNEL_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread_call.h>
#include <IOSurface/IOSurfaceUserClientABI.h>
#include <IOSurface/IOSurfaceIndex.h>

#define kIOSurfaceKextIdentifier "com.blueberrypieos.iokit.IOSurface"

#define IOSURFACE_KPI __attribute__((visibility("default")))

class IOSurfaceRoot;
class IOSurfaceRootUserClient;
class IOSurfaceTimeline;
class IOSurfaceDisplayMemory;
struct IOSurfacePoolPiece;
struct IOSurfaceClientTimelineRef;

struct IOSurfaceIDLink {
	IOSurfaceIDLink *next, **prev;
	OSObject *object;
	uint32_t id;
};

class IOSURFACE_KPI IOSurface : public OSObject
{
	OSDeclareDefaultStructors(IOSurface);

public:
	/* Geometry. A surface that is not planar has a plane count of 0, and
	 * its plane 0 is the whole surface. */
	uint32_t getID() const;
	uint32_t getWidth() const;
	uint32_t getHeight() const;
	uint32_t getPixelFormat() const;
	uint64_t getAllocSize() const;
	uint32_t getPlaneCount() const;
	uint64_t getPlaneOffset(uint32_t plane) const;
	uint32_t getPlaneWidth(uint32_t plane) const;
	uint32_t getPlaneHeight(uint32_t plane) const;
	uint32_t getPlaneBytesPerRow(uint32_t plane) const;
	uint32_t getPlaneBytesPerElement(uint32_t plane) const;
	/* The DRM format modifier, fixed at creation: 0 is LINEAR.
	 * For a non-linear layout, bytes per row is the layout's pitch. */
	uint64_t getModifier() const;

	/* isScanout reports physically contiguous memory below the scan-out mask.
	 * getCacheMode returns a kIOSurfaceABICache* value. */
	bool isScanout() const;
	uint32_t getCacheMode() const;

	/* Return the prepared memory descriptor or the kernel address in the
	 * surface's cache mode. Both remain valid while the caller holds the
	 * surface. getKernelAddress returns NULL when mapping fails.
	 * A scan-out surface may use display-pool RAM. Map that RAM only as
	 * write-combined and do not perform cache maintenance by physical
	 * address. The IOSurfaceDisplayMemory restrictions apply to it. */
	IOMemoryDescriptor *getMemoryDescriptor() const;
	void *getKernelAddress() const;

	/* A kernel use (e.g. scan-out) counts toward IOSurfaceIsInUse. */
	void incrementUseCount();
	void decrementUseCount();

	virtual void taggedRelease(const void *tag = NULL) const APPLE_KEXT_OVERRIDE;
	virtual void taggedRelease(const void *tag, const int when) const APPLE_KEXT_OVERRIDE;

protected:
	virtual void free() APPLE_KEXT_OVERRIDE;

private:
	friend class IOSurfaceRoot;
	friend class IOSurfaceRootUserClient;

	IOReturn initWithGeometry(IOSurfaceRoot *root, const IOSurfaceABIGeometry *geometry);

	IOSurfaceRoot *fRoot;
	IOSurfaceIDLink fLink;
	IOSurfaceABIGeometry fGeometry;
	uint32_t fCreatorUID, fCreatorPID;
	IOMemoryDescriptor *fMemory;
	IOMemoryMap *fKernelMap;
	bool fPrepared;

	uint32_t fSeed;
	uint32_t fUseCount;
	OSDictionary *fValues;
	uint32_t fValuesSize;
	IOSurfaceDisplayMemory *fDisplay;
};

/*
 * IOSurfaceDisplayMemory provides physically contiguous, zeroed display
 * memory aligned to PAGE_MAX_SIZE, in whole pages. Map it only as
 * write-combined. Do not perform cache maintenance by physical address.
 * Retain it until all your mappings and their aliases have been unmapped.
 */
class IOSURFACE_KPI IOSurfaceDisplayMemory : public OSObject
{
	OSDeclareDefaultStructors(IOSurfaceDisplayMemory);

public:
	uint64_t getPhysicalAddress() const;
	uint64_t getLength() const;
	/* Return a prepared physical descriptor, valid while the caller holds
	 * this object. Map it only as write-combined. */
	IOMemoryDescriptor *getMemoryDescriptor() const;

protected:
	virtual void free() APPLE_KEXT_OVERRIDE;

private:
	friend class IOSurfaceRoot;

	IOSurfaceRoot *fRoot;
	IOMemoryDescriptor *fMemory;
	IOSurfacePoolPiece *fPiece;
	uint64_t fOffset, fLength;
	bool fPrepared;
};

/*
 * A timeline waiter: a kext's own storage (zeroed before its first use),
 * which the timeline uses from addWaiter until the callback has been
 * called or removeWaiter returned true. It may be reused after that.
 */
struct IOSurfaceTimelineWaiter {
	uint64_t opaque[24];
};

/*
 * Called once the timeline reaches the waiter's point, with its current
 * value. A failed point also reaches it: check isFailed(point) in the
 * callback. The callback runs on a thread and may free or reuse the waiter.
 * The timeline remains valid until the callback returns. Call
 * IOSurfaceRoot::waitForCallbacks before unloading callback code.
 */
typedef void (*IOSurfaceTimelineCallback)(IOSurfaceTimeline *timeline, IOSurfaceTimelineWaiter *waiter,
    uint64_t value, void *refcon);

/*
 * IOSurfaceTimeline: a 64-bit value that only grows (signal raises it to
 * at least a value), and the highest value that something has promised to
 * signal (pending: a GPU job queued to signal it; never below the value).
 * Processes hold timelines by ID through their connections, and share
 * them as ports, as surfaces.
 */
class IOSURFACE_KPI IOSurfaceTimeline : public OSObject
{
	OSDeclareDefaultStructors(IOSurfaceTimeline);

public:
	uint32_t getID() const;
	uint64_t getValue() const;
	uint64_t getPending() const;

	/* Raise value and pending to at least value. Value-page slots reflect
	 * it before waiters are notified. Points that a deferred TimelineFail
	 * covers fail. */
	void signal(uint64_t value);
	/* Something will signal point: pending goes to at least point. */
	void addPending(uint64_t point);

	/* Fail the points above the value up to value at once. Promises
	 * of connections are not protected, unlike TimelineFail in
	 * <IOSurface/IOSurfaceUserClientABI.h>. */
	void fail(uint64_t value);
	/* The highest failed point, or 0. */
	uint64_t getFailed() const;
	/* Whether point is failed. A failed point is never signalled. */
	bool isFailed(uint64_t point) const;

	/*
	 * Call callback once the value reaches point. Returns true, without
	 * arming the waiter, if it has already; false if the waiter was armed.
	 * A failed point is reached: check isFailed(point).
	 */
	bool addWaiter(IOSurfaceTimelineWaiter *waiter, uint64_t point, IOSurfaceTimelineCallback callback,
	    void *refcon);
	/*
	 * Disarm a waiter: true if it was armed and will not be called; false
	 * if it was not armed, or has been called, or is being called now.
	 */
	bool removeWaiter(IOSurfaceTimelineWaiter *waiter);

	virtual void taggedRelease(const void *tag = NULL) const APPLE_KEXT_OVERRIDE;
	virtual void taggedRelease(const void *tag, const int when) const APPLE_KEXT_OVERRIDE;

protected:
	virtual void free() APPLE_KEXT_OVERRIDE;

private:
	friend class IOSurfaceRoot;
	friend class IOSurfaceRootUserClient;

	bool initWithRoot(IOSurfaceRoot *root, uint64_t value);

	static void arm(IOSurfaceTimeline *timeline, struct IOSurfaceWaiterImpl *w);
	static bool disarm(struct IOSurfaceWaiterImpl *w);
	static bool reached(const IOSurfaceTimeline *timeline, const struct IOSurfaceWaiterImpl *w);
	void reachWaiters();

	uint64_t legacyValueLocked(bool pending = false) const;
	uint64_t notificationValueLocked(uint64_t point, bool legacy) const;
	void storeSlot(volatile uint64_t *slot) const;
	void storeSlots();
	void signalLocked(uint64_t value);
	void failLocked(uint64_t value);
	bool failedLocked(uint64_t point) const;
	void appendFailedLocked(uint64_t low, uint64_t high);
	bool coveredLocked(const class IOSurfaceRootUserClient *client, uint64_t point) const;
	void startScanLocked();
	bool scanNextLocked(uint64_t *point, bool *kept);
	uint64_t deferredLimitLocked() const;
	void markJumpLocked(uint64_t value);
	void settleLocked();
	void deferFailLocked(class IOSurfaceRootUserClient *client, uint64_t value);
	void finishLocked(uint64_t oldValue);

	IOSurfaceRoot *fRoot;
	IOSurfaceIDLink fLink;

	uint64_t fValue, fPending;
	struct IOSurfaceWaiterImpl *fWaiters;
	struct IOSurfaceClientTimelineRef *fSlotRefs;

	uint64_t fFailed;
	uint32_t fFailedRangeCount;
	struct {
		uint64_t low, high;
	} fFailedRanges[16];

	struct IOSurfaceClientPromise *fPromises;
	uint32_t fPromiseCount;
	struct IOSurfaceDeferredFail *fDeferred;
	uint32_t fDeferredCount;
};

#define kIOSurfaceIDBuckets   1024
#define kIOTimelineIDBuckets  256

class IOSURFACE_KPI IOSurfaceRoot : public IOService
{
	OSDeclareDefaultStructors(IOSurfaceRoot);

public:
	/* The service, once it has started (NULL before, and after it stops). */
	static IOSurfaceRoot *get();

	/*
	 * A surface that the task holds (through its connection), or one made
	 * global (kIOSurfaceIsGlobal) by a process of the task's user, or any
	 * global one if the task's user is root; retained. NULL otherwise.
	 */
	IOSurface *copySurface(task_t task, uint32_t surfaceID);
	/* The surface whose port the task holds a send right to, by its name in
	 * the task (the right is not consumed); retained. */
	IOSurface *copySurfaceForPort(task_t task, mach_port_name_t port);

	/* A timeline that the task holds (through its connection); retained. */
	IOSurfaceTimeline *copyTimeline(task_t task, uint32_t timelineID);
	/* The timeline whose port the task holds a send right to; retained. */
	IOSurfaceTimeline *copyTimelineForPort(task_t task, mach_port_name_t port);

	/*
	 * Wait for timeline callbacks to finish. Call after all your waiters
	 * have completed or been removed, before unloading callback code.
	 * Do not call from a callback.
	 */
	void waitForCallbacks();

	/* Scan-out surfaces are allocated physically contiguous below this mask
	 * (by default 4 GB on the BCM2712, 1 GB on the BCM2711). A display
	 * driver may narrow it. */
	void setScanoutMask(uint64_t physMask);
	uint64_t getScanoutMask() const;

	/*
	 * Return retained, zeroed display-pool memory below physMask, rounded
	 * up to whole PAGE_MAX_SIZE pages. Map it only as write-combined.
	 * Return NULL when no pool or no suitable free space is available.
	 */
	IOSurfaceDisplayMemory *copyDisplayMemory(uint64_t size, uint64_t physMask);

	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
	/* On a debugging boot (iosurface_debug=1), root may lower the limits
	 * (IOSurfaceLimitTotal, IOSurfaceLimitClient: numbers of bytes;
	 * IOSurfaceLimitClientSurfaces, IOSurfaceLimitClientTimelines,
	 * IOSurfaceLimitClientNotifies, IOSurfaceLimitClientPromises: what one
	 * connection may hold, at most
	 * kIOSurfaceABIMaxClient*) and set the scan-out mask
	 * (IOSurfaceScanoutMask), for tests. */
	virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;

protected:
	virtual void free() APPLE_KEXT_OVERRIDE;

private:
	friend class IOSurface;
	friend class IOSurfaceTimeline;
	friend class IOSurfaceRootUserClient;
	friend class IOSurfaceDisplayMemory;

	void initDisplayPool();
	void freeDisplayPool();
	IOSurfaceDisplayMemory *allocDisplayMemory(uint64_t size, uint64_t physMask);
	void retireDisplayMemory(IOSurfacePoolPiece *piece);
	IOSurfacePoolPiece *reclaimPieces();
	static void freePieces(IOSurfacePoolPiece *list);
	void publishPoolStats();

	IOReturn mapDisplayMemory(IOSurfaceDisplayMemory *memory, uint64_t size, bool readOnly,
	    mach_vm_address_t *address);
	static void displayMemoryUnmapped(void *memory);

	OSObject *copyID(uint32_t id, const IOSurfaceIndex<IOSurfaceIDLink> &table);
	IOSurface *copySurfaceByID(uint32_t id);
	bool canLookUpGlobal(IOSurface *surface, uid_t uid);

	void queueFire(struct IOSurfaceWaiterImpl *w);
	static void fireWaiters(thread_call_param_t root, thread_call_param_t);

	IOLock *fLock;
	IOLock *fTableLock;
	IOSurfaceIndex<IOSurfaceIDLink> fSurfaceIDs;
	IOSurfaceIndex<IOSurfaceIDLink> fTimelineIDs;
	uint32_t fNextSurfaceID, fNextTimelineID;
	IOSurfaceRootUserClient *fClients;
	uint64_t fScanoutMask;
	uint64_t fLimitTotal, fLimitClient;
	uint32_t fLimitClientSurfaces, fLimitClientTimelines, fLimitClientNotifies;
	uint32_t fLimitClientPromises;
	volatile SInt64 fTotalBytes;
	volatile SInt32 fSurfaceCount, fTimelineCount;
	uint32_t fClientCount;
	uint64_t fCreated;
	bool fDebug;

	thread_call_t fCall;
	struct IOSurfaceWaiterImpl *fFireHead, *fFireTail;
	uint32_t fWaiterCount;
	uint32_t fCallbacksRunning;

	IOLock *fPoolLock;
	uint64_t fPoolBase, fPoolSize;
	IOSurfacePoolPiece *fPoolPieces;
	uint64_t fPoolUsed, fPoolPeak;
	uint32_t fPoolPieceCount;
	uint64_t fPoolServed, fPoolFallbacks;
	uint64_t fPoolMappings;
};

#endif
