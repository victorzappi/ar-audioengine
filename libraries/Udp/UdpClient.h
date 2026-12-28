/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <netinet/in.h>
#include <pthread.h>
#include <vector>

/**
 * Sends UDP packets (IPv4) to one destination, also from render().
 *
 * send() only copies the packet into a queue: it makes no system call, takes no
 * lock and allocates no memory, so it is safe on a real-time audio thread. The
 * client's own thread, at normal priority and off the audio thread's CPU (see
 * UdpThread.h), looks at the queue every millisecond and sends what it finds, in
 * order.
 *
 *   static UdpClient client;
 *
 *   in setup():    if(client.setup(7564, "192.168.1.5") != 0) return -1;
 *   in render():   client.send(values, sizeof(values));
 *   in cleanup():  client.stop();
 */
class UdpClient
{
public:
	/**
	 * The largest packet that crosses an Ethernet or Wi-Fi network in one piece.
	 * Larger ones are split in fragments, and losing one fragment loses the packet.
	 */
	static const size_t kDefaultMaxPacketSize = 1472;

	UdpClient() = default;
	~UdpClient();
	UdpClient(const UdpClient &) = delete;
	UdpClient &operator=(const UdpClient &) = delete;

	/**
	 * Looks up the address, allocates the queue and starts the sending thread.
	 * Prints the reason if it fails. A destination that doesn't exist or doesn't
	 * listen is not an error: UDP can't tell.
	 *
	 * @param port          from 1 to 65535
	 * @param address       IPv4 address or host name; a broadcast address also works
	 * @param maxPacketSize largest packet send() accepts, up to 65507 bytes
	 * @param queueLength   packets the queue holds, at least 2
	 * @return 0 on success.
	 */
	int setup(int port, const char *address = "127.0.0.1", size_t maxPacketSize = kDefaultMaxPacketSize,
	          unsigned int queueLength = 64);

	/**
	 * Queues a copy of the packet. Can be called from any thread, also from several
	 * at once.
	 *
	 * @return 0 on success, -1 if the packet is dropped: the queue is full, the
	 *         packet is larger than maxPacketSize, or the client isn't running.
	 */
	int send(const void *data, size_t size);

	/**
	 * Sends what is still in the queue, then ends the thread. Does nothing if the
	 * client isn't running, so cleanup() can always call it. If a server's callback
	 * uses this client, stop the server first.
	 */
	void stop();

private:
	// bounded queue with any number of writers and one reader (D. Vyukov's design):
	// a slot's turn says whether it is free for the packet number turn, or holds the
	// packet number turn - 1
	struct Slot
	{
		std::atomic<size_t> turn;
		size_t size;
		char *data;
	};

	static void *threadFunc(void *client);
	void sendLoop();
	bool sendNext();

	int socket_ = -1;
	struct sockaddr_in destination_ = {};
	pthread_t thread_ = {};
	std::atomic<bool> running_{false};
	bool sendFailed_ = false;  // the last packet could not be sent

	std::unique_ptr<Slot[]> slots_;
	std::vector<char> storage_;
	size_t numSlots_ = 0;
	size_t maxPacketSize_ = 0;
	std::atomic<size_t> writeCount_{0};
	size_t readCount_ = 0;
};
