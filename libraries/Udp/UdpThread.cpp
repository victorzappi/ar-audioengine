/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#include "UdpThread.h"

#include <sched.h>
#include <signal.h>
#include <unistd.h>

// the CPUs a network thread may run on; false if they can't be read
static bool getNetworkCpus(cpu_set_t *cpus)
{
	// the main thread's CPUs: the engine pins only the audio thread, so these are the
	// ones the process started with
	if(sched_getaffinity(getpid(), sizeof(*cpus), cpus) != 0)
		return false;

	cpu_set_t caller;
	if(pthread_getaffinity_np(pthread_self(), sizeof(caller), &caller) != 0 || CPU_COUNT(&caller) != 1)
		return true;  // not pinned

	cpu_set_t others = *cpus;
	for(int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
	{
		if(CPU_ISSET(cpu, &caller))
			CPU_CLR(cpu, &others);
	}

	// empty when the whole process is confined to the caller's CPU
	if(CPU_COUNT(&others) > 0)
		*cpus = others;
	return true;
}

int startUdpThread(pthread_t *thread, void *(*func)(void *), void *arg, const char *name)
{
	pthread_attr_t attr;
	pthread_attr_init(&attr);

	struct sched_param param = {};
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
	pthread_attr_setschedparam(&attr, &param);

	cpu_set_t cpus;
	if(getNetworkCpus(&cpus))
		pthread_attr_setaffinity_np(&attr, sizeof(cpus), &cpus);

	// the new thread inherits the signal mask
	sigset_t all, previous;
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &previous);
	int ret = pthread_create(thread, &attr, func, arg);
	pthread_sigmask(SIG_SETMASK, &previous, nullptr);

	pthread_attr_destroy(&attr);

	if(ret == 0)
		pthread_setname_np(*thread, name);
	return ret;
}
