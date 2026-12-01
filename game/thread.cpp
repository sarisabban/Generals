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

#include "thread.h"
#include "except.h"
#include "wwdebug.h"
#include "systimer.h"
#include <thread>

// PORT: implemented on std::thread. Win32 structured exception handlers are not
// available; crashes are reported by the platform crash handler instead.

ThreadClass::ThreadClass(const char *thread_name, ExceptionHandlerType exception_handler) : running(false), handle(0), impl(0), thread_priority(0)
{
	if (thread_name) {
		assert(strlen(thread_name) < sizeof(ThreadName) - 1);
		strcpy(ThreadName, thread_name);
	} else {
		strcpy(ThreadName, "No name");
	}
	ThreadID = 0;
	ExceptionHandler = exception_handler;
}

ThreadClass::~ThreadClass()
{
	Stop();
}

void ThreadClass::Internal_Thread_Function(void* params)
{
	ThreadClass* tc=reinterpret_cast<ThreadClass*>(params);
	tc->ThreadID = GetCurrentThreadId();
	Register_Thread_ID(tc->ThreadID, tc->ThreadName);
	// PORT: running is set by Execute(); if Stop() ran before this thread got
	// scheduled (e.g. the owner is already being destroyed) do not call into
	// the possibly half-destroyed object.
	if (tc->running)
		tc->Thread_Function();
	Unregister_Thread_ID(tc->ThreadID, tc->ThreadName);
	tc->ThreadID = 0;
	tc->handle=0;
}

void ThreadClass::Execute()
{
	WWASSERT(!handle);	// Only one thread at a time!
	if (impl) {
		std::thread *old = static_cast<std::thread *>(impl);
		if (old->joinable()) old->join();
		delete old;
		impl = 0;
	}
	handle = this;
	running = true;
	impl = new std::thread(&Internal_Thread_Function, this);
	WWDEBUG_SAY(("ThreadClass::Execute: Started thread %s\n", ThreadName));
}

void ThreadClass::Set_Priority(int priority)
{
	// Thread priorities are advisory and not portable; the scheduler decides.
	thread_priority=priority;
}

void ThreadClass::Stop(unsigned ms)
{
	running=false;
	unsigned time=TIMEGETTIME();
	while (handle) {
		if ((TIMEGETTIME()-time)>ms) {
			// The original called TerminateThread here. That is not possible
			// portably, so the thread is detached and left to finish on its own.
			WWDEBUG_WARNING(("ThreadClass::Stop: thread %s did not stop in time\n", ThreadName));
			if (impl) { static_cast<std::thread *>(impl)->detach(); delete static_cast<std::thread *>(impl); impl = 0; }
			handle=0;
			return;
		}
		Sleep(1);
	}
	if (impl) {
		std::thread *t = static_cast<std::thread *>(impl);
		if (t->joinable()) t->join();
		delete t;
		impl = 0;
	}
}

void ThreadClass::Sleep_Ms(unsigned ms)
{
	Sleep(ms);
}

void ThreadClass::Switch_Thread()
{
	// The original waited 1 ms on an event to force a real context switch.
	std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

// Return calling thread's unique thread id
unsigned ThreadClass::_Get_Current_Thread_ID()
{
	return GetCurrentThreadId();
}

bool ThreadClass::Is_Running()
{
	return !!handle;
}
