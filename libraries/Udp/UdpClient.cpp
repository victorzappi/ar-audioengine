/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#include "UdpClient.h"
#include "UdpThread.h"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

// largest payload of an IPv4 UDP packet
static const size_t kUdpMaxPayload = 65507;
// waking the thread up would take a system call in send(), so it polls instead
static const unsigned int kPollPeriodUs = 1000;

UdpClient::~UdpClient()
{
	stop();
}

int UdpClient::setup(int port, const char *address, size_t maxPacketSize, unsigned int queueLength)
{
	stop();

	if(port < 1 || port > 65535 || address == nullptr || maxPacketSize == 0 ||
	   maxPacketSize > kUdpMaxPayload || queueLength < 2)
	{
		fprintf(stderr, "UdpClient: invalid port, address, packet size or queue length\n");
		return -1;
	}

	struct addrinfo hints = {};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_DGRAM;
	struct addrinfo *found = nullptr;
	int error = getaddrinfo(address, nullptr, &hints, &found);
	if(error != 0)
	{
		fprintf(stderr, "UdpClient: could not resolve '%s': %s\n", address, gai_strerror(error));
		return -1;
	}
	memcpy(&destination_, found->ai_addr, sizeof(destination_));
	destination_.sin_port = htons((uint16_t)port);
	freeaddrinfo(found);

	maxPacketSize_ = maxPacketSize;
	numSlots_ = queueLength;
	storage_.assign(numSlots_ * maxPacketSize_, 0);
	slots_.reset(new Slot[numSlots_]);
	for(size_t i = 0; i < numSlots_; ++i)
	{
		slots_[i].turn.store(i, std::memory_order_relaxed);
		slots_[i].size = 0;
		slots_[i].data = storage_.data() + i * maxPacketSize_;
	}
	writeCount_.store(0, std::memory_order_relaxed);
	readCount_ = 0;
	sendFailed_ = false;

	socket_ = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	int broadcast = 1;
	if(socket_ < 0 || setsockopt(socket_, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast)) != 0)
		error = errno;
	else
	{
		char name[16];
		snprintf(name, sizeof(name), "udp-out-%d", port);
		running_.store(true, std::memory_order_release);
		error = startUdpThread(&thread_, threadFunc, this, name);
	}

	if(error != 0)
	{
		fprintf(stderr, "UdpClient: could not start: %s\n", strerror(error));
		running_.store(false, std::memory_order_release);
		if(socket_ >= 0)
			close(socket_);
		socket_ = -1;
		return -1;
	}

	return 0;
}

int UdpClient::send(const void *data, size_t size)
{
	if(!running_.load(std::memory_order_acquire) || size > maxPacketSize_)
		return -1;

	// claim the next slot
	size_t count = writeCount_.load(std::memory_order_relaxed);
	Slot *slot;
	while(true)
	{
		slot = &slots_[count % numSlots_];
		const intptr_t ahead = (intptr_t)(slot->turn.load(std::memory_order_acquire) - count);
		if(ahead < 0)
			return -1;  // full: the slot still holds a packet from one lap ago
		if(ahead > 0)
			count = writeCount_.load(std::memory_order_relaxed);  // another thread took it
		else if(writeCount_.compare_exchange_weak(count, count + 1, std::memory_order_relaxed))
			break;
	}

	if(size > 0)
		memcpy(slot->data, data, size);
	slot->size = size;
	slot->turn.store(count + 1, std::memory_order_release);
	return 0;
}

void UdpClient::stop()
{
	// the queue stays allocated, so a send() from another thread at this moment is
	// harmless
	if(!running_.exchange(false, std::memory_order_acq_rel))
		return;

	pthread_join(thread_, nullptr);
	close(socket_);
	socket_ = -1;
}

void *UdpClient::threadFunc(void *client)
{
	((UdpClient *)client)->sendLoop();
	return nullptr;
}

void UdpClient::sendLoop()
{
	while(true)
	{
		// read before emptying the queue, so that everything queued before stop() goes out
		const bool stopping = !running_.load(std::memory_order_acquire);
		while(sendNext())
			;
		if(stopping)
			return;
		usleep(kPollPeriodUs);
	}
}

bool UdpClient::sendNext()
{
	Slot &slot = slots_[readCount_ % numSlots_];
	if(slot.turn.load(std::memory_order_acquire) != readCount_ + 1)
		return false;  // empty

	const bool failed = sendto(socket_, slot.data, slot.size, 0, (const struct sockaddr *)&destination_,
	                           sizeof(destination_)) < 0;
	// printed once per series of failures: a lost network would fill the terminal
	if(failed && !sendFailed_)
		fprintf(stderr, "UdpClient: send failed: %s\n", strerror(errno));
	sendFailed_ = failed;

	slot.turn.store(readCount_ + numSlots_, std::memory_order_release);
	++readCount_;
	return true;
}
