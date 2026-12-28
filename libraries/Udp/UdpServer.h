/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#pragma once

#include <cstddef>
#include <functional>
#include <pthread.h>
#include <vector>

/**
 * Receives UDP packets (IPv4) and hands each one to a callback.
 *
 * The callback runs on the server's own thread, at normal priority and off the
 * audio thread's CPU (see UdpThread.h), never on the audio thread. It may print,
 * allocate memory or send a reply. To pass a value on to render(), store it in a
 * std::atomic; larger data needs a lock-free buffer. Never take a lock that
 * render() also takes.
 *
 *   static UdpServer server;
 *   static void onPacket(const void *data, size_t size, const char *from, void *arg) { ... }
 *
 *   in setup():    if(server.setup(7563, onPacket) != 0) return -1;
 *   in cleanup():  server.stop();
 */
class UdpServer
{
public:
	/**
	 * @param data the packet's bytes, valid only during the call
	 * @param size number of bytes, 0 for an empty packet
	 * @param from the sender, as "address:port"
	 * @param arg  the argument given to setup()
	 */
	using Callback = std::function<void(const void *data, size_t size, const char *from, void *arg)>;

	UdpServer() = default;
	~UdpServer();
	UdpServer(const UdpServer &) = delete;
	UdpServer &operator=(const UdpServer &) = delete;

	/**
	 * Opens the port, on every network interface, and starts the receiving thread.
	 * Prints the reason if it fails, for example because the port is already in use.
	 * Must not be called from the callback.
	 *
	 * @param port from 1 to 65535
	 * @return 0 on success.
	 */
	int setup(int port, Callback onPacket, void *arg = nullptr);

	/**
	 * Waits for a running callback to return, then ends the thread and closes the
	 * port. Does nothing if the server isn't running, so cleanup() can always call
	 * it. Must not be called from the callback.
	 */
	void stop();

private:
	static void *threadFunc(void *server);
	void receiveLoop();

	int socket_ = -1;
	int stopEvent_ = -1;  // eventfd that wakes the thread up to end it
	pthread_t thread_ = {};
	bool running_ = false;

	Callback onPacket_;
	void *arg_ = nullptr;
	std::vector<char> buffer_;
};
