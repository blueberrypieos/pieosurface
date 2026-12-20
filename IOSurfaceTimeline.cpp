/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <libkern/OSAtomic.h>

#include "IOSurfacePrivate.h"

OSDefineMetaClassAndStructors(IOSurfaceTimeline, OSObject);

static_assert(sizeof(IOSurfaceWaiterImpl) <= sizeof(IOSurfaceTimelineWaiter),
    "IOSurfaceTimelineWaiter is too small for IOSurfaceWaiterImpl");

bool
IOSurfaceTimeline::initWithRoot(IOSurfaceRoot *root, uint64_t value)
{
	if (!OSObject::init()) {
		return false;
	}
	root->retain();
	fRoot = root;
	fLink.object = this;
	fValue = fPending = value;
	OSIncrementAtomic(&root->fTimelineCount);
	return true;
}

void
IOSurfaceTimeline::free()
{
	if (fRoot != NULL) {
		OSDecrementAtomic(&fRoot->fTimelineCount);
		fRoot->release();
	}
	OSObject::free();
}

void
IOSurfaceTimeline::taggedRelease(const void *tag) const
{
	taggedRelease(tag, 1);
}

void
IOSurfaceTimeline::taggedRelease(const void *tag, const int when) const
{
	IOSurfaceRoot *root = fRoot;
	if (root == NULL || fLink.id == 0) {
		OSObject::taggedRelease(tag, when);
		return;
	}
	root->retain();
	IOLockLock(root->fTableLock);
	if (getRetainCount() <= when) {
		root->fTimelineIDs.remove(const_cast<IOSurfaceIDLink *>(&fLink));
	}
	OSObject::taggedRelease(tag, when);
	IOLockUnlock(root->fTableLock);
	root->release();
}

uint32_t
IOSurfaceTimeline::getID() const
{
	return fLink.id;
}

uint64_t
IOSurfaceTimeline::getValue() const
{
	IOLockLock(fRoot->fLock);
	uint64_t v = fValue;
	IOLockUnlock(fRoot->fLock);
	return v;
}

uint64_t
IOSurfaceTimeline::getPending() const
{
	IOLockLock(fRoot->fLock);
	uint64_t v = fPending;
	IOLockUnlock(fRoot->fLock);
	return v;
}

uint64_t
IOSurfaceTimeline::getFailed() const
{
	IOLockLock(fRoot->fLock);
	uint64_t v = fFailed;
	IOLockUnlock(fRoot->fLock);
	return v;
}

bool
IOSurfaceTimeline::isFailed(uint64_t point) const
{
	IOLockLock(fRoot->fLock);
	bool failed = failedLocked(point);
	IOLockUnlock(fRoot->fLock);
	return failed;
}

bool
IOSurfaceTimeline::failedLocked(uint64_t point) const
{
	for (uint32_t i = 0; i < fFailedRangeCount; i++) {
		if (point > fFailedRanges[i].low && point <= fFailedRanges[i].high) {
			return true;
		}
	}
	return false;
}

#pragma mark waiter lists (fLock held)

uint64_t
IOSurfaceTimeline::legacyValueLocked(bool pending) const
{
	return fFailedRangeCount != 0 ? fFailedRanges[0].low : (pending ? fPending : fValue);
}

uint64_t
IOSurfaceTimeline::notificationValueLocked(uint64_t point, bool legacy) const
{
	if (fFailedRangeCount != 0 && (legacy || (fValue == fFailed && !failedLocked(point)))) {
		return point;
	}
	return fValue;
}

bool
IOSurfaceTimeline::reached(const IOSurfaceTimeline *t, const IOSurfaceWaiterImpl *w)
{
	return (w->pendingMode ? t->fPending : t->fValue) >= w->point;
}

void
IOSurfaceTimeline::arm(IOSurfaceTimeline *t, IOSurfaceWaiterImpl *w)
{
	w->timeline = t;
	w->state = kIOSurfaceWaiterArmed;
	w->next = t->fWaiters;
	t->fWaiters = w;
	t->fRoot->fWaiterCount++;
}

bool
IOSurfaceTimeline::disarm(IOSurfaceWaiterImpl *w)
{
	IOSurfaceTimeline *t = w->timeline;
	IOSurfaceRoot *root = t->fRoot;
	if (w->state == kIOSurfaceWaiterArmed) {
		for (IOSurfaceWaiterImpl **p = &t->fWaiters; *p != NULL; p = &(*p)->next) {
			if (*p == w) {
				*p = w->next;
				break;
			}
		}
	} else if (w->state == kIOSurfaceWaiterQueued) {
		IOSurfaceWaiterImpl *prev = NULL;
		for (IOSurfaceWaiterImpl *q = root->fFireHead; q != NULL; prev = q, q = q->fireNext) {
			if (q == w) {
				if (prev != NULL) {
					prev->fireNext = w->fireNext;
				} else {
					root->fFireHead = w->fireNext;
				}
				if (root->fFireTail == w) {
					root->fFireTail = prev;
				}
				break;
			}
		}
	} else {
		return false;
	}
	w->next = w->fireNext = NULL;
	w->state = kIOSurfaceWaiterIdle;
	root->fWaiterCount--;
	return true;
}

void
IOSurfaceTimeline::reachWaiters()
{
	IOSurfaceTimeline *t = this;
	IOSurfaceRoot *root = t->fRoot;
	for (IOSurfaceWaiterImpl **p = &t->fWaiters; *p != NULL;) {
		IOSurfaceWaiterImpl *w = *p;
		if (!reached(t, w) || (w->reached && !t->failedLocked(w->point))) {
			p = &w->next;
			continue;
		}
		if (w->kind == kIOSurfaceWaiterSleep) {
			if (!w->reached) {
				w->reached = true;
				w->ctx->reached++;
			}
			IOLockWakeup(root->fLock, w->ctx, false);
			p = &w->next;
			continue;
		}
		*p = w->next;
		w->next = NULL;
		w->value = t->notificationValueLocked(w->point, w->legacy);
		w->failed = t->failedLocked(w->point);
		root->queueFire(w);
	}
}

void
IOSurfaceRoot::queueFire(IOSurfaceWaiterImpl *w)
{
	w->state = kIOSurfaceWaiterQueued;
	w->fireNext = NULL;
	if (fFireTail != NULL) {
		fFireTail->fireNext = w;
	} else {
		fFireHead = w;
	}
	fFireTail = w;
	thread_call_enter(fCall);
}

void
IOSurfaceRoot::fireWaiters(thread_call_param_t p0, thread_call_param_t)
{
	IOSurfaceRoot *root = (IOSurfaceRoot *)p0;
	root->retain();
	IOLockLock(root->fLock);
	IOSurfaceWaiterImpl *w;
	while ((w = root->fFireHead) != NULL) {
		root->fFireHead = w->fireNext;
		if (root->fFireHead == NULL) {
			root->fFireTail = NULL;
		}
		w->fireNext = NULL;
		root->fWaiterCount--;
		IOSurfaceTimeline *t = w->timeline;
		uint64_t value = w->value;
		if (w->kind == kIOSurfaceWaiterKernel) {
			IOSurfaceTimelineCallback cb = w->callback;
			void *refcon = w->refcon;
			w->state = kIOSurfaceWaiterIdle;
			root->fCallbacksRunning++;
			IOLockUnlock(root->fLock);
			cb(t, (IOSurfaceTimelineWaiter *)w, value, refcon);
			t->release();
			IOLockLock(root->fLock);
			if (--root->fCallbacksRunning == 0) {
				IOLockWakeup(root->fLock, &root->fCallbacksRunning, false);
			}
		} else {
			w->state = kIOSurfaceWaiterFiring;
			IOSurfaceRootUserClient *client = w->client;
			if (client != NULL) {
				for (IOSurfaceWaiterImpl **p = &client->fNotifies; *p != NULL; p = &(*p)->clientNext) {
					if (*p == w) {
						*p = w->clientNext;
						break;
					}
				}
				client->fNotifyCount--;
			}
			uint32_t id = t->getID();
			uint64_t cookie = w->cookie;
			io_user_reference_t *ref = w->ref;
			bool failed = w->failed;
			IOLockUnlock(root->fLock);
			IOSurfaceRootUserClient::sendNotification(ref, id, value, cookie, failed);
			IOFreeData(ref, sizeof(OSAsyncReference64));
			IOFreeType(w, IOSurfaceWaiterImpl);
			t->release();
			IOLockLock(root->fLock);
		}
	}
	IOLockUnlock(root->fLock);
	root->release();
}

#pragma mark the kernel interface

void
IOSurfaceRoot::waitForCallbacks()
{
	IOLockLock(fLock);
	while (fCallbacksRunning != 0) {
		IOLockSleep(fLock, &fCallbacksRunning, THREAD_UNINT);
	}
	IOLockUnlock(fLock);
}

void
IOSurfaceTimeline::storeSlot(volatile uint64_t *slot) const
{
	__atomic_store_n(&slot[kIOSurfaceABIValueSlots], fFailed, __ATOMIC_RELEASE);
	__atomic_store_n(slot, fValue, __ATOMIC_RELEASE);
	__atomic_store_n(&slot[2 * kIOSurfaceABIValueSlots], legacyValueLocked(), __ATOMIC_RELEASE);
}

void
IOSurfaceTimeline::storeSlots()
{
	for (IOSurfaceClientTimelineRef *r = fSlotRefs; r != NULL; r = r->slotNext) {
		storeSlot(r->slotAddress);
	}
}

void
IOSurfaceTimeline::finishLocked(uint64_t oldValue)
{
	if (fValue > fPending) {
		fPending = fValue;
	}
	if (fValue != oldValue) {
		storeSlots();
	}
	reachWaiters();
}

void
IOSurfaceTimeline::signalLocked(uint64_t value)
{
	uint64_t old = fValue;
	if (value > fValue) {
		markJumpLocked(value);
		fValue = value;
		settleLocked();
	}
	finishLocked(old);
}

void
IOSurfaceTimeline::signal(uint64_t value)
{
	IOLockLock(fRoot->fLock);
	signalLocked(value);
	IOLockUnlock(fRoot->fLock);
}

void
IOSurfaceTimeline::appendFailedLocked(uint64_t low, uint64_t high)
{
	if (high <= low) {
		return;
	}
	uint32_t n = fFailedRangeCount;
	if (n > 0 && fFailedRanges[n - 1].high >= low) {
		if (high > fFailedRanges[n - 1].high) {
			fFailedRanges[n - 1].high = high;
		}
	} else {
		if (n == sizeof(fFailedRanges) / sizeof(fFailedRanges[0])) {
			fFailedRanges[0].high = fFailedRanges[1].high;
			for (uint32_t i = 1; i + 1 < n; i++) {
				fFailedRanges[i] = fFailedRanges[i + 1];
			}
			n--;
		}
		fFailedRanges[n].low = low;
		fFailedRanges[n].high = high;
		fFailedRangeCount = n + 1;
	}
	if (high > fFailed) {
		fFailed = high;
	}
}

void
IOSurfaceTimeline::failLocked(uint64_t value)
{
	if (value <= fValue) {
		return;
	}
	uint64_t old = fValue;
	appendFailedLocked(fValue, value);
	fValue = value;
	settleLocked();
	finishLocked(old);
}

bool
IOSurfaceTimeline::coveredLocked(const IOSurfaceRootUserClient *client, uint64_t point) const
{
	for (const IOSurfaceDeferredFail *d = fDeferred; d != NULL; d = d->next) {
		if (d->client == client && point <= d->value) {
			return true;
		}
	}
	return false;
}

void
IOSurfaceTimeline::startScanLocked()
{
	for (IOSurfaceClientPromise *p = fPromises; p != NULL; p = p->timelineNext) {
		uint32_t i = 0;
		while (i < p->pointCount && p->points[i] <= fValue) {
			i++;
		}
		p->scan = i;
	}
}

bool
IOSurfaceTimeline::scanNextLocked(uint64_t *point, bool *kept)
{
	bool found = false;
	uint64_t next = 0;
	for (const IOSurfaceClientPromise *p = fPromises; p != NULL; p = p->timelineNext) {
		if (p->scan < p->pointCount && (!found || p->points[p->scan] < next)) {
			next = p->points[p->scan];
			found = true;
		}
	}
	if (!found) {
		return false;
	}
	bool live = false;
	for (IOSurfaceClientPromise *p = fPromises; p != NULL; p = p->timelineNext) {
		if (p->scan < p->pointCount && p->points[p->scan] == next) {
			p->scan++;
			live = live || !coveredLocked(p->client, next);
		}
	}
	for (const IOSurfaceDeferredFail *d = fDeferred; d != NULL && live; d = d->next) {
		for (uint32_t i = 0; i < d->targetCount && live; i++) {
			live = d->targets[i] != next;
		}
	}
	*point = next;
	*kept = live;
	return true;
}

uint64_t
IOSurfaceTimeline::deferredLimitLocked() const
{
	uint64_t limit = 0;
	for (const IOSurfaceDeferredFail *d = fDeferred; d != NULL; d = d->next) {
		if (d->value > limit) {
			limit = d->value;
		}
	}
	return limit;
}

void
IOSurfaceTimeline::markJumpLocked(uint64_t value)
{
	uint64_t limit = deferredLimitLocked();
	if (value < limit) {
		limit = value;
	}
	if (limit <= fValue) {
		return;
	}
	uint64_t cur = fValue, point;
	bool kept;
	startScanLocked();
	while (scanNextLocked(&point, &kept) && point <= limit) {
		if (kept) {
			appendFailedLocked(cur, point - 1);
			cur = point;
		}
	}
	appendFailedLocked(cur, limit);
}

void
IOSurfaceTimeline::settleLocked()
{
	uint64_t high = deferredLimitLocked();
	if (high > fValue) {
		uint64_t point;
		bool kept;
		startScanLocked();
		while (scanNextLocked(&point, &kept) && point <= high) {
			if (kept) {
				high = point - 1;
				break;
			}
		}
		if (high > fValue) {
			appendFailedLocked(fValue, high);
			fValue = high;
		}
	}
	for (IOSurfaceDeferredFail **link = &fDeferred; *link != NULL;) {
		IOSurfaceDeferredFail *d = *link;
		IOSurfaceDeferredAdd(d, fValue, 0);
		if (d->value > fValue) {
			link = &d->next;
			continue;
		}
		*link = d->next;
		fDeferredCount--;
		if (d->client != NULL) {
			*d->clientPrev = d->clientNext;
			if (d->clientNext != NULL) {
				d->clientNext->clientPrev = d->clientPrev;
			}
			d->client->fDeferredCount--;
		}
		IOFreeType(d, IOSurfaceDeferredFail);
	}
}

static bool
hasPoint(const uint64_t *points, uint32_t count, uint64_t point)
{
	for (uint32_t i = 0; i < count; i++) {
		if (points[i] == point) {
			return true;
		}
	}
	return false;
}

bool
IOSurfaceDeferredAdd(IOSurfaceDeferredFail *d, uint64_t floor, uint64_t value)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < d->targetCount; i++) {
		if (d->targets[i] > floor) {
			d->targets[n++] = d->targets[i];
		}
	}
	d->targetCount = n;
	if (value <= floor || hasPoint(d->targets, n, value)) {
		return true;
	}
	if (n == kIOSurfaceABIMaxFailTargets) {
		return false;
	}
	d->targets[d->targetCount++] = value;
	return true;
}

bool
IOSurfaceDeferredMerge(IOSurfaceDeferredFail *into, IOSurfaceDeferredFail *from, uint64_t floor)
{
	IOSurfaceDeferredAdd(into, floor, 0);
	IOSurfaceDeferredAdd(from, floor, 0);
	uint32_t n = into->targetCount;
	for (uint32_t i = 0; i < from->targetCount; i++) {
		n += !hasPoint(into->targets, into->targetCount, from->targets[i]);
	}
	if (n > kIOSurfaceABIMaxFailTargets) {
		return false;
	}
	for (uint32_t i = 0; i < from->targetCount; i++) {
		IOSurfaceDeferredAdd(into, floor, from->targets[i]);
	}
	if (from->value > into->value) {
		into->value = from->value;
	}
	return true;
}

void
IOSurfaceTimeline::deferFailLocked(IOSurfaceRootUserClient *client, uint64_t value)
{
	if (value <= fValue) {
		return;
	}
	uint64_t target = value;
	if (client == NULL) {
		for (const IOSurfaceClientPromise *p = fPromises; p != NULL; p = p->timelineNext) {
			if (hasPoint(p->points, p->pointCount, value) && !coveredLocked(p->client, value)) {
				target = 0;
				value--;
				break;
			}
		}
		if (value == fValue) {
			return;
		}
	}
	IOSurfaceDeferredFail *d;
	bool full = false;
	for (d = fDeferred; d != NULL; d = d->next) {
		if (d->client == client) {
			if (IOSurfaceDeferredAdd(d, fValue, target)) {
				break;
			}
			full = true;
		}
	}
	if (d == NULL && (!full || client == NULL) && fDeferredCount < kIOSurfaceABIMaxTimelineDeferredFails &&
	    (client == NULL || client->fDeferredCount < kIOSurfaceABIMaxClientDeferredFails)) {
		d = IOMallocType(IOSurfaceDeferredFail);
		if (d != NULL) {
			d->client = client;
			d->timeline = this;
			d->value = 0;
			d->targetCount = target != 0 ? 1 : 0;
			d->targets[0] = target;
			d->next = fDeferred;
			fDeferred = d;
			fDeferredCount++;
			d->clientNext = NULL;
			d->clientPrev = NULL;
			if (client != NULL) {
				d->clientNext = client->fDeferred;
				d->clientPrev = &client->fDeferred;
				if (client->fDeferred != NULL) {
					client->fDeferred->clientPrev = &d->clientNext;
				}
				client->fDeferred = d;
				client->fDeferredCount++;
			}
		}
	}
	if (d == NULL) {
		failLocked(value);
		return;
	}
	if (value > d->value) {
		d->value = value;
	}
	uint64_t old = fValue;
	settleLocked();
	finishLocked(old);
}

void
IOSurfaceTimeline::fail(uint64_t value)
{
	IOLockLock(fRoot->fLock);
	failLocked(value);
	IOLockUnlock(fRoot->fLock);
}

void
IOSurfaceTimeline::addPending(uint64_t point)
{
	IOLockLock(fRoot->fLock);
	if (point > fPending) {
		fPending = point;
		reachWaiters();
	}
	IOLockUnlock(fRoot->fLock);
}

bool
IOSurfaceTimeline::addWaiter(IOSurfaceTimelineWaiter *waiter, uint64_t point, IOSurfaceTimelineCallback callback,
    void *refcon)
{
	IOSurfaceWaiterImpl *w = (IOSurfaceWaiterImpl *)waiter;
	IOLockLock(fRoot->fLock);
	if (fValue >= point) {
		IOLockUnlock(fRoot->fLock);
		return true;
	}
	if (w->state != kIOSurfaceWaiterIdle) {
		IOLockUnlock(fRoot->fLock);
		panic("IOSurfaceTimeline::addWaiter: waiter %p is in use", waiter);
	}
	bzero(w, sizeof(*w));
	w->kind = kIOSurfaceWaiterKernel;
	w->point = point;
	w->callback = callback;
	w->refcon = refcon;
	retain();
	arm(this, w);
	IOLockUnlock(fRoot->fLock);
	return false;
}

bool
IOSurfaceTimeline::removeWaiter(IOSurfaceTimelineWaiter *waiter)
{
	IOSurfaceWaiterImpl *w = (IOSurfaceWaiterImpl *)waiter;
	IOLockLock(fRoot->fLock);
	bool removed = w->kind == kIOSurfaceWaiterKernel && w->timeline == this && disarm(w);
	IOLockUnlock(fRoot->fLock);
	if (removed) {
		release();
	}
	return removed;
}
