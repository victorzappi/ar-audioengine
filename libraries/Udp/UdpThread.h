/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#pragma once

#include <pthread.h>

/**
 * Starts a thread for network work, used by UdpServer and UdpClient.
 *
 * setup() runs on the audio thread, and a plain pthread_create() or std::thread
 * there would inherit the audio thread's real-time priority and its CPU. This
 * thread has normal priority and stays off the audio thread's CPU: it may run on
 * the CPUs the process started with, except the one the calling thread is pinned
 * to, if any. All signals are blocked in it, so the engine's own threads keep
 * handling them.
 *
 * @param name shown by ps and top, at most 15 characters
 * @return 0 on success, otherwise an errno value.
 */
int startUdpThread(pthread_t *thread, void *(*func)(void *), void *arg, const char *name);
