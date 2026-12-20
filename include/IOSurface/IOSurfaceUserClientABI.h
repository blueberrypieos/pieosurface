/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
/*
 * <IOSurface/IOSurfaceUserClientABI.h>: the private interface between the
 * IOSurface kext and IOSurface.framework. Programs use the framework API.
 *
 * Open one connection to IOSurfaceRoot with IOServiceOpen, type 0. Surface
 * and timeline IDs name references held by that connection. Create and
 * look-up calls add a reference; Release drops one. Send rights and kernel
 * references also keep an object alive.
 *
 * Map surface memory with IOConnectMapMemory64, using its ID as the memory
 * type. Unmap it before releasing the surface. For a display-pool surface,
 * identified by kIOSurfaceABIInfoDisplayPool, use Map as documented below.
 *
 * Timeline notifications belong to the connection. TimelineCancelNotify,
 * the last TimelineRelease or closing the connection disarms unsent
 * notifications. Do not wait for a message from a disarmed notification.
 *
 * Methods use IOConnectCallMethod. The selector comments give scalar
 * inputs, scalar outputs and structures in order. Geometry uses version
 * kIOSurfaceABIVersion and includes a DRM format modifier. Create rejects
 * any other version with kIOReturnUnsupported.
 * Wrong argument counts or structure sizes return kIOReturnBadArgument.
 *
 * TimelineMapValues maps read-only pages with kIOSurfaceABIValueSlots
 * aligned 64-bit slots each. TimelineCreate returns ID and slot index.
 * TimelineLookupPort returns ID, legacy value and slot index. A slot is
 * kIOSurfaceABINoSlot when the connection has no value page or all slots
 * are in use. Without a usable mapping use TimelineGetValue for the legacy
 * view or TimelineGetFailedValue for the failure-aware view, even when
 * a slot index was returned. References to the same timeline on one
 * connection share a slot. Releasing the last reference zeros it.
 *
 * TimelineCreate and TimelineLookupPort do not require a mapped page.
 * Both return kIOReturnNotOpen for a closed connection, kIOReturnNoMemory
 * for allocation failure and kIOReturnNoResources for a reference limit.
 * TimelineCreate also returns kIOReturnNoResources when no ID is free.
 * TimelineLookupPort returns kIOReturnNotFound for an invalid send right
 * and kIOReturnBadArgument when its port names another kind of object.
 *
 * Read slots with acquire semantics. A slot is never above the timeline's
 * value. Once a value is observed, writes preceding its signal are visible.
 * A value may change immediately after it is read.
 *
 * Value-page mappings belong to the opening task and are not inherited
 * across fork. Repeating a call maps the same pages again. Unmap with
 * mach_vm_deallocate. A mapping survives closing the connection, with
 * every slot zero, and does not prevent unloading the kext. A different
 * task receives kIOReturnNotPermitted when it tries to map the page.
 * TimelineMapValues returns kIOReturnNotOpen for a closed connection and
 * kIOReturnNoMemory when allocation, preparation or mapping lacks memory.
 * It returns kIOReturnBadArgument for unknown flags or another mapping
 * error. Mapping failure leaves timeline calls available. A later call
 * may retry the mapping. IOKit and Mach transport errors also propagate.
 *
 * With flags zero, TimelineMapValues maps one legacy page. Its slots,
 * TimelineLookupPort and both outputs of TimelineGetValue stop at the
 * value before the first failure, even after a later signal. A promise
 * can therefore disappear from the legacy pending value on failure.
 * Use TimelineWait or TimelineWaitMultiple to check individual points.
 * They succeed for signalled points even after an earlier failure.
 * A failed point returns kIOReturnDeviceError, including when waiting
 * for pending points. Only an interruption returns kIOReturnAborted.
 * TimelineNotify reports the same per-point result asynchronously.
 * After a failure its message gives the requested point.
 *
 * TimelineMapValues with kIOSurfaceABIMapValuesFailed maps a separate
 * reached value page followed by a failed value page. All three pages
 * share the same slot indices on the connection. Each failed slot
 * holds its timeline's failed value, and is stored before its value slot.
 * A point above the failed value that the value slot reaches has been
 * signalled. Ask the kernel about points at or below the failed value.
 *
 * TimelineFail fails the unreached points up to value. It keeps each
 * point that another connection promised below value and has not
 * reached. Such a point is protected. It stays protected while any other
 * connection promises it and has not failed it, even when the caller
 * promised it too. A failure by the connection that promised it, or the
 * close of that connection, ends its part of the protection.
 * The failure applies at once from the reached value up to the first
 * protected point. The rest is deferred. It continues as each protected
 * point is reached or failed. A signal past deferred points fails them,
 * but not the protected ones. The caller's own points stay unreached
 * until the failure reaches them, and a promise it adds below its own
 * deferred failure is not protected.
 * Closing a connection removes its records and fails unreached points
 * up to its highest promise on each timeline. The same protection
 * applies even to that highest point. TimelineFail still fails its
 * exact target. Deferred failures outlive the connection.
 * A connection's deferred failures on one timeline join into one.
 * A timeline holds kIOSurfaceABIMaxTimelineDeferredFails deferred
 * failures and a connection kIOSurfaceABIMaxClientDeferredFails. At
 * either limit, or when memory runs out, the failure applies at once
 * from the reached value up to value, as in pieosurface 3.
 * A deferred failure keeps kIOSurfaceABIMaxFailTargets of the points
 * that were failed exactly. A failure that needs one more applies at once
 * in the same way. A closed connection's deferred failure joins another
 * closed connection's only while their points fit in one.
 * A record keeps kIOSurfaceABIMaxPromisePoints of a connection's
 * unreached promises: the lowest ones and the highest. A failure may
 * cover the others. A timeline holds kIOSurfaceABIMaxTimelinePromises
 * records.
 *
 * TimelineReserve adds a promise as TimelineAddPending does, but only
 * while the timeline's pending and reached values equal the given ones.
 * The reached value includes failures, as TimelineGetFailedValue reports.
 * Otherwise it returns kIOReturnBusy and changes nothing. It returns
 * AddPending's errors, which also change nothing.
 */
#ifndef _IOSURFACE_IOSURFACEUSERCLIENTABI_H
#define _IOSURFACE_IOSURFACEUSERCLIENTABI_H

#include <stdint.h>

#define kIOSurfaceRootServiceClass   "IOSurfaceRoot"
#define kIOSurfaceABIVersion         1
#define kIOSurfaceABIModifierInvalid 0x00ffffffffffffffull   /* DRM_FORMAT_MOD_INVALID */

/* Limits the kernel enforces (and the framework reports). */
#define kIOSurfaceABIMaxPlanes        4
#define kIOSurfaceABIMaxDimension     16384u            /* width and height */
#define kIOSurfaceABIMaxBytesPerElement 64u
#define kIOSurfaceABIMaxElementSize   16u               /* element width and height */
#define kIOSurfaceABIMaxAllocSize     (256ull << 20)    /* per surface */
#define kIOSurfaceABIMaxValueSize     (64u << 10)       /* one value's serialized blob */
#define kIOSurfaceABIMaxValuesSize    (1u << 20)        /* all of a surface's values */
#define kIOSurfaceABIMaxKeySize       256u              /* a key, UTF-8, with its NUL */
#define kIOSurfaceABIMaxNameSize      64u               /* kIOSurfaceName, with its NUL */
#define kIOSurfaceABIMaxWaitTimelines 64u               /* timeline wait-multiple */
#define kIOSurfaceABIMaxSegments      64u               /* debug segments */
#define kIOSurfaceABIMaxClientSurfaces  65536u          /* surfaces one connection holds */
#define kIOSurfaceABIMaxClientTimelines 65536u          /* timelines one connection holds */
#define kIOSurfaceABIMaxClientNotifies  4096u           /* notifications one connection has armed */
#define kIOSurfaceABIMaxClientPromises  4096u           /* timelines with points one connection promised */
#define kIOSurfaceABIMaxTimelineDeferredFails 16u       /* deferred failures on one timeline */
#define kIOSurfaceABIMaxClientDeferredFails   64u       /* timelines with a connection's deferred failure */
#define kIOSurfaceABIMaxPromisePoints   8u              /* unreached promises a record keeps */
#define kIOSurfaceABIMaxFailTargets     8u              /* failed points a deferred failure keeps */
#define kIOSurfaceABIMaxTimelinePromises 64u            /* promise records on one timeline */
#define kIOSurfaceABIValuePageSize      16384u          /* the value page */
#define kIOSurfaceABIValueSlots         (kIOSurfaceABIValuePageSize / 8u)  /* 2048 */
#define kIOSurfaceABINoSlot             (~0ull)         /* a timeline with no slot in the value page */
/* Alignments the framework applies to the values it computes. */
#define kIOSurfaceABIBytesPerRowAlignment  64u
#define kIOSurfaceABIPlaneOffsetAlignment  4096u

enum {
	/* Surfaces */
	kIOSurfaceABICreate,            /* struct IOSurfaceABIGeometry -> struct IOSurfaceABIInfo */
	kIOSurfaceABIRelease,           /* id */
	kIOSurfaceABILookupID,          /* id -> struct IOSurfaceABIInfo */
	kIOSurfaceABICreatePort,        /* id -> port name (one send right) */
	kIOSurfaceABILookupPort,        /* port name -> struct IOSurfaceABIInfo */
	kIOSurfaceABILock,              /* id, lock options -> seed */
	kIOSurfaceABIUnlock,            /* id, lock options -> seed */
	kIOSurfaceABIGetSeed,           /* id -> seed */
	kIOSurfaceABISetInUse,          /* id, 1 or 0: this process's use count left or reached 0 */
	kIOSurfaceABIGetUseCount,       /* id -> the system's use count (processes in use + kernel users) */
	kIOSurfaceABISetValue,          /* struct IOSurfaceABIValueHeader, key, value */
	kIOSurfaceABICopyValue,         /* struct IOSurfaceABIKey -> the value */
	kIOSurfaceABIRemoveValue,       /* struct IOSurfaceABIKey */
	kIOSurfaceABICopyAllValues,     /* id -> IOSurfaceABIValueHeader records (key, value; 8-byte aligned) */
	kIOSurfaceABIRemoveAllValues,   /* id */
	kIOSurfaceABISetPurgeable,      /* id, new state -> old state */
	kIOSurfaceABIMap,               /* id, map flags -> address, size (a display pool surface; see below) */
	/* Timelines */
	kIOSurfaceABITimelineCreate,    /* initial value -> id, slot */
	kIOSurfaceABITimelineRelease,   /* id (the last reference: the connection's notifications on it are disarmed) */
	kIOSurfaceABITimelineCreatePort,/* id -> port name (one send right) */
	kIOSurfaceABITimelineLookupPort,/* port name -> id, value, slot */
	kIOSurfaceABITimelineSignal,    /* id, value */
	kIOSurfaceABITimelineAddPending, /* id, value */
	kIOSurfaceABITimelineGetValue,  /* id -> value, pending */
	kIOSurfaceABITimelineMapValues, /* flags -> address, size (the value page; see above) */
	kIOSurfaceABITimelineWait,      /* id, value, wait flags, timeout (ns, ~0: forever) */
	kIOSurfaceABITimelineWaitMultiple, /* struct IOSurfaceABIWaitMultiple -> the index that was reached */
	kIOSurfaceABITimelineNotify,    /* async: id, value, cookie; completes with (id, value, cookie) */
	kIOSurfaceABITimelineCancelNotify, /* id, cookie, cancel flags -> how many were disarmed (see below) */
	/* Diagnostics */
	kIOSurfaceABIStats,             /* -> struct IOSurfaceABIStats */
	kIOSurfaceABIDebugSegments,     /* id -> struct IOSurfaceABISegment[] (root, boot-arg iosurface_debug=1) */
	/* Timeline failure */
	kIOSurfaceABITimelineFail,      /* id, value */
	kIOSurfaceABITimelineGetFailedValue, /* id -> value, pending, failed */
	kIOSurfaceABITimelineWaitMultipleStatus, /* struct IOSurfaceABIWaitMultiple -> index, status */
	kIOSurfaceABITimelineWaitWithFailure, /* id, value, wait flags, timeout in ns */
	kIOSurfaceABITimelineNotifyWithFailure, /* async: id, value, cookie -> id, value, cookie */
	/* Conditional promise */
	kIOSurfaceABITimelineReserve,   /* id, expected pending, expected reached, value */
	kIOSurfaceABIMethodCount
};

/* Geometry flags. */
#define kIOSurfaceABIFlagGlobal              0x1u  /* kIOSurfaceIsGlobal */
#define kIOSurfaceABIFlagScanout             0x2u  /* kIOSurfacePIEScanout */
#define kIOSurfaceABIFlagPixelSizeCasting    0x4u  /* kIOSurfacePixelSizeCastingAllowed */
#define kIOSurfaceABIFlagsKnown              0x7u

/* Cache modes (kIOSurfaceCacheMode: IOSurfaceTypes.h's values). */
#define kIOSurfaceABICacheDefault        0u     /* write-combined here */
#define kIOSurfaceABICacheInhibit        1u
#define kIOSurfaceABICacheWriteThru      2u
#define kIOSurfaceABICacheCopyback       3u     /* cacheable: Lock and Unlock do the cache maintenance */
#define kIOSurfaceABICacheWriteCombine   4u
#define kIOSurfaceABICacheCopybackInner  5u     /* as Copyback */

/* Lock options (IOSurfaceLockOptions). */
#define kIOSurfaceABILockReadOnly        0x1u
#define kIOSurfaceABILockAvoidSync       0x2u

/* Timeline wait flags. */
#define kIOSurfaceABIWaitAll             0x1u   /* wait-multiple: every timeline (else any) */
#define kIOSurfaceABIWaitPending         0x2u   /* until the point is pending (or reached) */
#define kIOSurfaceABIWaitForever         (~0ull)

/* TimelineMapValues flags. */
#define kIOSurfaceABIMapValuesFailed     0x1u   /* also the failed value page */

/*
 * TimelineFail marks the points above the value, up to value, as failed.
 * It raises value and pending to at least value, and wakes their waiters.
 * The failed value is the highest failed point; it is never above the
 * value. Points that were signalled stay signalled: a value at or below
 * the current value changes nothing. A timeline keeps 16 failed ranges.
 * A 17th joins the two oldest, and the points between them read as
 * failed.
 *
 * TimelineWaitWithFailure returns kIOReturnDeviceError for a failed point.
 * TimelineWaitMultipleStatus returns success with two scalars. The first
 * is the first reached index and the second is kIOReturnSuccess. If any
 * reached point failed, with or without kIOSurfaceABIWaitAll, it returns
 * success with the first failed index and kIOReturnDeviceError instead.
 * The status is a zero-extended 32-bit IOReturn. Failure takes precedence
 * over timeout. With kIOSurfaceABIWaitAll and kIOSurfaceABIWaitPending,
 * a pending point can still fail until the whole wait completes.
 * Both waits return kIOReturnAborted on interruption.
 * A timeout or other call error returns no scalars.
 *
 * TimelineNotifyWithFailure sends the ID, reached value and cookie with
 * completion result kIOReturnDeviceError for a failed point and
 * kIOReturnSuccess for a signalled point. If the reached value itself
 * failed, a success message gives the requested signalled point instead.
 * TimelineCancelNotify applies to both kinds of notification.
 */

/*
 * TimelineAddPending promises to signal value on a timeline
 * the connection holds. It raises pending without changing the value.
 * A point at or below the reached value changes nothing and succeeds.
 * A point at or below pending leaves pending unchanged but may need a
 * record. Waiters for pending points are woken when reached.
 *
 * The connection records its highest promise above the value on each
 * timeline. Closing the connection fails unreached promises except
 * those protected by another connection as described above. Releasing
 * the last reference keeps the record.
 * A connection records promises on at most kIOSurfaceABIMaxClientPromises
 * timelines. A timeline holds at most kIOSurfaceABIMaxTimelinePromises
 * records. Records whose value has been reached are dropped. At either
 * limit, a promise that needs a new record returns kIOReturnNoResources
 * and changes nothing.
 */

/*
 * TimelineCancelNotify disarms unsent notifications on the connection's
 * timeline. Call IOConnectCallAsyncScalarMethod with the notification's
 * wake port and cookie. kIOSurfaceABICancelAll disarms all notifications
 * on that timeline and ignores port and cookie; a scalar call is allowed.
 * The output is the number disarmed. A zero count may mean the message
 * has already been sent or is being sent. Disarmed messages are not sent.
 */
#define kIOSurfaceABICancelAll           0x1u

/*
 * Map maps a display-pool surface into the calling process. Pass its ID
 * and map flags; receive address and size. The mapping is write-combined,
 * read-only with kIOSurfaceABIMapReadOnly. Only the connection's opening
 * task may call it; other tasks receive kIOReturnNotPermitted.
 *
 * Each call creates a mapping that survives releasing the surface or
 * closing the connection. Unmap it with mach_vm_deallocate before
 * releasing the surface, including any aliases made with mach_vm_remap.
 * Use IOConnectMapMemory64 for a non-pool surface: Map returns
 * kIOReturnUnsupported for it. IOConnectMapMemory64 returns
 * kIOReturnBadArgument for a pool surface.
 */
#define kIOSurfaceABIMapReadOnly         0x1u
#define kIOSurfaceABIMapFlagsKnown       0x1u

/* Surface info flags. */
#define kIOSurfaceABIInfoDisplayPool     0x1u   /* from the display pool: Map maps it */

typedef struct {
	uint64_t offset;                /* from the surface's base */
	uint64_t size;                  /* bytesPerRow times the rows of elements */
	uint32_t width, height;         /* pixels */
	uint32_t bytesPerRow;
	uint32_t bytesPerElement;
	uint32_t elementWidth, elementHeight;
	uint32_t reserved[2];
} IOSurfaceABIPlane;

typedef struct {
	uint32_t version;               /* kIOSurfaceABIVersion */
	uint32_t flags;                 /* kIOSurfaceABIFlag* */
	uint32_t width, height;
	uint32_t pixelFormat;
	uint32_t bytesPerElement;
	uint32_t bytesPerRow;
	uint32_t elementWidth, elementHeight;
	uint32_t cacheMode;             /* kIOSurfaceABICache* */
	uint32_t planeCount;            /* 0: not planar */
	uint32_t reserved0;
	uint64_t allocSize;             /* the kernel rounds it up to the page size */
	uint64_t offset;                /* of the image of a surface that is not planar */
	IOSurfaceABIPlane planes[kIOSurfaceABIMaxPlanes];
	char name[kIOSurfaceABIMaxNameSize];
	/* DRM format modifier at offset 320. Fixed at creation; 0 is LINEAR.
	 * DRM_FORMAT_MOD_INVALID is not allowed. For a non-linear layout,
	 * bytesPerRow is the layout pitch. Allocate enough for the layout,
	 * with rows fitting bytesPerRow and row storage fitting allocSize. */
	uint64_t modifier;
	uint32_t reserved[6];
} IOSurfaceABIGeometry;

#ifdef __cplusplus
static_assert(sizeof(IOSurfaceABIGeometry) == 352 && __builtin_offsetof(IOSurfaceABIGeometry, modifier) == 320,
    "IOSurfaceABIGeometry's layout is the ABI");
#else
_Static_assert(sizeof(IOSurfaceABIGeometry) == 352 && __builtin_offsetof(IOSurfaceABIGeometry, modifier) == 320,
    "IOSurfaceABIGeometry's layout is the ABI");
#endif

typedef struct {
	uint32_t id;
	uint32_t creatorUID;
	uint32_t creatorPID;
	uint32_t flags;                 /* kIOSurfaceABIInfo* */
	IOSurfaceABIGeometry geometry;  /* returned geometry */
} IOSurfaceABIInfo;

/* A key (SetValue, CopyValue, RemoveValue): the header, then the key (UTF-8, NUL-terminated). */
typedef struct {
	uint32_t id;                    /* the surface; unused in CopyAllValues records */
	uint32_t keySize;               /* with its NUL */
	uint32_t valueSize;             /* SetValue and CopyAllValues: the value (IOCFSerialize's) after the key */
	uint32_t reserved;
} IOSurfaceABIValueHeader;

typedef IOSurfaceABIValueHeader IOSurfaceABIKey;

typedef struct {
	uint32_t flags;                 /* kIOSurfaceABIWaitAll, kIOSurfaceABIWaitPending */
	uint32_t count;                 /* at most kIOSurfaceABIMaxWaitTimelines */
	uint64_t timeout;               /* ns, kIOSurfaceABIWaitForever */
	struct {
		uint32_t id;
		uint32_t reserved;
		uint64_t value;
	} timelines[kIOSurfaceABIMaxWaitTimelines];
} IOSurfaceABIWaitMultiple;

typedef struct {
	uint64_t surfaces;              /* alive */
	uint64_t surfaceBytes;          /* their memory */
	uint64_t timelines;             /* alive */
	uint64_t clients;               /* open connections */
	uint64_t waiters;               /* threads waiting, notifications and kernel waiters armed */
	uint64_t clientSurfaces;        /* surfaces this connection holds */
	uint64_t clientBytes;           /* the memory of those it created, charged to it */
	uint64_t clientTimelines;       /* timelines this connection holds */
	uint64_t limitTotal;            /* the most memory all surfaces may have */
	uint64_t limitClient;           /* the most one connection may be charged */
	uint64_t scanoutMask;           /* scan-out surfaces lie below this physical address mask */
	uint64_t created;               /* surfaces created since load */
	uint64_t clientNotifies;        /* notifications this connection has armed (not yet sent) */
	uint64_t clientSlots;           /* slots in use in this connection's value page */
	uint64_t clientPromises;        /* timelines with this connection's recorded promises */
	uint64_t reserved[1];
} IOSurfaceABIStats;

typedef struct {
	uint64_t address;               /* physical */
	uint64_t length;
} IOSurfaceABISegment;

#endif
