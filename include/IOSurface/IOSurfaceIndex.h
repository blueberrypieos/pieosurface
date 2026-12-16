/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef _IOSURFACE_INDEX_H
#define _IOSURFACE_INDEX_H

#include <IOKit/IOLib.h>

template <class T>
struct IOSurfaceIndex {
	T **buckets;
	uint32_t capacity;
	uint32_t count;

	T *find(uint32_t id) const
	{
		if (capacity != 0) {
			for (T *p = buckets[bucket(id)]; p != NULL; p = p->next) {
				if (p->id == id) {
					return p;
				}
			}
		}
		return NULL;
	}

	bool insert(T *p)
	{
		if (count == capacity && (capacity > UINT32_MAX / 2 ||
		    !resize(capacity ? capacity * 2 : 64))) {
			return false;
		}
		link(p);
		count++;
		return true;
	}

	IOReturn assignID(T *p, uint32_t *next)
	{
		for (uint32_t tries = 0; tries < 1u << 20; tries++) {
			uint32_t id = (*next)++;
			if (*next == 0) {
				*next = 1;
			}
			if (id == 0 || find(id) != NULL) {
				continue;
			}
			p->id = id;
			if (insert(p)) {
				return kIOReturnSuccess;
			}
			p->id = 0;
			return kIOReturnNoMemory;
		}
		return kIOReturnNoResources;
	}

	void remove(T *p)
	{
		*p->prev = p->next;
		if (p->next != NULL) {
			p->next->prev = p->prev;
		}
		p->prev = NULL;
		p->next = NULL;
		if (--count == 0) {
			IOFree(buckets, capacity * sizeof(T *));
			buckets = NULL;
			capacity = 0;
		} else if (capacity > 64 && count < capacity / 4) {
			resize(capacity / 2);
		}
	}

	T *first(uint32_t &cursor) const
	{
		while (count != 0) {
			if (cursor >= capacity) {
				cursor = 0;
			}
			if (buckets[cursor] != NULL) {
				return buckets[cursor];
			}
			cursor++;
		}
		return NULL;
	}

private:
	uint32_t bucket(uint32_t id) const
	{
		uint32_t hash = id * 2654435769u;
		return (hash ^ (hash >> 16)) & (capacity - 1);
	}

	void link(T *p)
	{
		T **head = &buckets[bucket(p->id)];
		p->prev = head;
		p->next = *head;
		if (*head != NULL) {
			(*head)->prev = &p->next;
		}
		*head = p;
	}

	bool resize(uint32_t size)
	{
		T **array = static_cast<T **>(IOMallocZero(size * sizeof(T *)));
		if (array == NULL) {
			return false;
		}
		T **old = buckets;
		uint32_t oldSize = capacity;
		buckets = array;
		capacity = size;
		for (uint32_t b = 0; b < oldSize; b++) {
			for (T *p = old[b]; p != NULL;) {
				T *next = p->next;
				link(p);
				p = next;
			}
		}
		if (old != NULL) {
			IOFree(old, oldSize * sizeof(T *));
		}
		return true;
	}
};

#endif
