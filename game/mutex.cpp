#include "compat.h"
/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "mutex.h"
#include "wwdebug.h"
#include <mutex>
#include <chrono>

// PORT: implemented on the C++ standard library instead of Win32 kernel objects.
// Named (inter-process) mutexes were only used for the single-instance check,
// which the platform layer now handles, so the name is ignored.

// ----------------------------------------------------------------------------

MutexClass::MutexClass(const char* /*name*/) : handle(new std::recursive_timed_mutex), locked(0)
{
}

MutexClass::~MutexClass()
{
	WWASSERT(!locked); // Can't delete locked mutex!
	delete static_cast<std::recursive_timed_mutex*>(handle);
}

bool MutexClass::Lock(int time)
{
	auto* m = static_cast<std::recursive_timed_mutex*>(handle);
	if (time == WAIT_INFINITE) {
		m->lock();
	} else if (!m->try_lock_for(std::chrono::milliseconds(time))) {
		return false;
	}
	locked++;
	return true;
}

void MutexClass::Unlock()
{
	WWASSERT(locked);
	locked--;
	static_cast<std::recursive_timed_mutex*>(handle)->unlock();
}

// ----------------------------------------------------------------------------

MutexClass::LockClass::LockClass(MutexClass& mutex_,int time) : mutex(mutex_)
{
	failed=!mutex.Lock(time);
}

MutexClass::LockClass::~LockClass()
{
	if (!failed) mutex.Unlock();
}

// ----------------------------------------------------------------------------

CriticalSectionClass::CriticalSectionClass() : handle(new std::recursive_mutex), locked(0)
{
}

CriticalSectionClass::~CriticalSectionClass()
{
	WWASSERT(!locked); // Can't delete locked mutex!
	delete static_cast<std::recursive_mutex*>(handle);
}

void CriticalSectionClass::Lock()
{
	static_cast<std::recursive_mutex*>(handle)->lock();
	locked++;
}

void CriticalSectionClass::Unlock()
{
	WWASSERT(locked);
	locked--;
	static_cast<std::recursive_mutex*>(handle)->unlock();
}

// ----------------------------------------------------------------------------

CriticalSectionClass::LockClass::LockClass(CriticalSectionClass& critical_section) : CriticalSection(critical_section)
{
	CriticalSection.Lock();
}

CriticalSectionClass::LockClass::~LockClass()
{
	CriticalSection.Unlock();
}
