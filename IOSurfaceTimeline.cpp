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
IOSurfaceTimeline::signalLocked(uint64_t value)
{
	if (value > fValue) {
		fValue = value;
		storeSlots();
	}
	if (fValue > fPending) {
		fPending = fValue;
	}
	reachWaiters();
}

void
IOSurfaceTimeline::signal(uint64_t value)
{
	IOLockLock(fRoot->fLock);
	signalLocked(value);
	IOLockUnlock(fRoot->fLock);
}

void
IOSurfaceTimeline::failLocked(uint64_t value)
{
	if (value <= fValue) {
		return;
	}
	uint32_t n = fFailedRangeCount;
	if (n > 0 && fFailedRanges[n - 1].high == fValue) {
		fFailedRanges[n - 1].high = value;
	} else {
		if (n == sizeof(fFailedRanges) / sizeof(fFailedRanges[0])) {
			fFailedRanges[0].high = fFailedRanges[1].high;
			for (uint32_t i = 1; i + 1 < n; i++) {
				fFailedRanges[i] = fFailedRanges[i + 1];
			}
			n--;
		}
		fFailedRanges[n].low = fValue;
		fFailedRanges[n].high = value;
		fFailedRangeCount = n + 1;
	}
	fFailed = value;
	signalLocked(value);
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
