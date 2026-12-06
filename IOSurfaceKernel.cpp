/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <sys/proc.h>
#include <sys/kauth.h>

#include "IOSurfacePrivate.h"

extern "C" void *get_bsdtask_info(task_t);

uint32_t
IOSurface::getID() const
{
	return fLink.id;
}

uint32_t
IOSurface::getWidth() const
{
	return fGeometry.width;
}

uint32_t
IOSurface::getHeight() const
{
	return fGeometry.height;
}

uint32_t
IOSurface::getPixelFormat() const
{
	return fGeometry.pixelFormat;
}

uint64_t
IOSurface::getAllocSize() const
{
	return fGeometry.allocSize;
}

uint32_t
IOSurface::getPlaneCount() const
{
	return fGeometry.planeCount;
}

uint64_t
IOSurface::getPlaneOffset(uint32_t plane) const
{
	if (fGeometry.planeCount == 0) {
		return plane == 0 ? fGeometry.offset : 0;
	}
	return plane < fGeometry.planeCount ? fGeometry.planes[plane].offset : 0;
}

uint32_t
IOSurface::getPlaneWidth(uint32_t plane) const
{
	if (fGeometry.planeCount == 0) {
		return plane == 0 ? fGeometry.width : 0;
	}
	return plane < fGeometry.planeCount ? fGeometry.planes[plane].width : 0;
}

uint32_t
IOSurface::getPlaneHeight(uint32_t plane) const
{
	if (fGeometry.planeCount == 0) {
		return plane == 0 ? fGeometry.height : 0;
	}
	return plane < fGeometry.planeCount ? fGeometry.planes[plane].height : 0;
}

uint32_t
IOSurface::getPlaneBytesPerRow(uint32_t plane) const
{
	if (fGeometry.planeCount == 0) {
		return plane == 0 ? fGeometry.bytesPerRow : 0;
	}
	return plane < fGeometry.planeCount ? fGeometry.planes[plane].bytesPerRow : 0;
}

uint32_t
IOSurface::getPlaneBytesPerElement(uint32_t plane) const
{
	if (fGeometry.planeCount == 0) {
		return plane == 0 ? fGeometry.bytesPerElement : 0;
	}
	return plane < fGeometry.planeCount ? fGeometry.planes[plane].bytesPerElement : 0;
}

uint64_t
IOSurface::getModifier() const
{
	return fGeometry.modifier;
}

bool
IOSurface::isScanout() const
{
	return (fGeometry.flags & kIOSurfaceABIFlagScanout) != 0;
}

uint32_t
IOSurface::getCacheMode() const
{
	return fGeometry.cacheMode;
}

IOMemoryDescriptor *
IOSurface::getMemoryDescriptor() const
{
	return fMemory;
}

void
IOSurface::incrementUseCount()
{
	IOLockLock(fRoot->fLock);
	fUseCount++;
	IOLockUnlock(fRoot->fLock);
}

void
IOSurface::decrementUseCount()
{
	IOLockLock(fRoot->fLock);
	if (fUseCount > 0) {
		fUseCount--;
	}
	IOLockUnlock(fRoot->fLock);
}

static uid_t
task_uid(task_t task)
{
	proc_t p = (proc_t)get_bsdtask_info(task);
	if (p == NULL) {
		return (uid_t)-1;
	}
	kauth_cred_t cred = kauth_cred_proc_ref(p);
	uid_t uid = kauth_cred_getuid(cred);
	kauth_cred_unref(&cred);
	return uid;
}

IOSurface *
IOSurfaceRoot::copySurface(task_t task, uint32_t surfaceID)
{
	IOSurface *surface = copySurfaceByID(surfaceID);
	if (surface == NULL) {
		return NULL;
	}
	bool held = false;
	IOLockLock(fLock);
	for (IOSurfaceRootUserClient *c = fClients; c != NULL && !held; c = c->fNextClient) {
		held = c->fTask == task && c->findSurface(surfaceID) != NULL;
	}
	IOLockUnlock(fLock);
	if (!held && !canLookUpGlobal(surface, task_uid(task))) {
		surface->release();
		return NULL;
	}
	return surface;
}

IOSurface *
IOSurfaceRoot::copySurfaceForPort(task_t task, mach_port_name_t port)
{
	OSObject *obj = NULL;
	if (IOUserClient::copyObjectForPortNameInTask(task, port, &obj) != kIOReturnSuccess || obj == NULL) {
		return NULL;
	}
	IOSurface *surface = OSDynamicCast(IOSurface, obj);
	if (surface == NULL) {
		obj->release();
	}
	return surface;
}

IOSurfaceTimeline *
IOSurfaceRoot::copyTimeline(task_t task, uint32_t timelineID)
{
	IOLockLock(fTableLock);
	IOSurfaceTimeline *t = OSDynamicCast(IOSurfaceTimeline, copyID(timelineID, fTimelineIDs, kIOTimelineIDBuckets));
	IOLockUnlock(fTableLock);
	if (t == NULL) {
		return NULL;
	}
	bool held = false;
	IOLockLock(fLock);
	for (IOSurfaceRootUserClient *c = fClients; c != NULL && !held; c = c->fNextClient) {
		held = c->fTask == task && c->findTimeline(timelineID) != NULL;
	}
	IOLockUnlock(fLock);
	if (!held) {
		t->release();
		return NULL;
	}
	return t;
}

IOSurfaceTimeline *
IOSurfaceRoot::copyTimelineForPort(task_t task, mach_port_name_t port)
{
	OSObject *obj = NULL;
	if (IOUserClient::copyObjectForPortNameInTask(task, port, &obj) != kIOReturnSuccess || obj == NULL) {
		return NULL;
	}
	IOSurfaceTimeline *t = OSDynamicCast(IOSurfaceTimeline, obj);
	if (t == NULL) {
		obj->release();
	}
	return t;
}
