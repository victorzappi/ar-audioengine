/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#include "UdpServer.h"
#include "UdpThread.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

// no UDP packet is larger than this
static const size_t kMaxPacketSize = 65536;
// pause after a receive error, so that a lasting one doesn't keep a CPU busy
static const unsigned int kErrorPauseUs = 100000;

// the server whose callbacks run on this thread, if any
static thread_local const UdpServer *callbackServer = nullptr;

UdpServer::~UdpServer()
{
	stop();
}

int UdpServer::setup(int port, Callback onPacket, void *arg)
{
	if(callbackServer == this)
	{
		fprintf(stderr, "UdpServer: setup() called from the callback, ignored\n");
		return -1;
	}
	stop();

	if(port < 1 || port > 65535 || !onPacket)
	{
		fprintf(stderr, "UdpServer: port %d: %s\n", port, onPacket ? "invalid port" : "no callback");
		return -1;
	}

	onPacket_ = std::move(onPacket);
	arg_ = arg;
	buffer_.resize(kMaxPacketSize);

	struct sockaddr_in local = {};
	local.sin_family = AF_INET;
	local.sin_addr.s_addr = htonl(INADDR_ANY);
	local.sin_port = htons((uint16_t)port);

	socket_ = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	stopEvent_ = eventfd(0, EFD_CLOEXEC);
	int error = 0;
	if(socket_ < 0 || stopEvent_ < 0 || bind(socket_, (struct sockaddr *)&local, sizeof(local)) != 0)
		error = errno;
	else
	{
		char name[16];
		snprintf(name, sizeof(name), "udp-in-%d", port);
		error = startUdpThread(&thread_, threadFunc, this, name);
	}

	if(error != 0)
	{
		fprintf(stderr, "UdpServer: could not listen on port %d: %s\n", port, strerror(error));
		if(socket_ >= 0)
			close(socket_);
		if(stopEvent_ >= 0)
			close(stopEvent_);
		socket_ = stopEvent_ = -1;
		return -1;
	}

	running_ = true;
	return 0;
}

void UdpServer::stop()
{
	if(callbackServer == this)
	{
		fprintf(stderr, "UdpServer: stop() called from the callback, ignored\n");
		return;
	}
	if(!running_)
		return;

	eventfd_write(stopEvent_, 1);
	pthread_join(thread_, nullptr);
	close(socket_);
	close(stopEvent_);
	socket_ = stopEvent_ = -1;
	running_ = false;
}

void *UdpServer::threadFunc(void *server)
{
	callbackServer = (UdpServer *)server;
	((UdpServer *)server)->receiveLoop();
	return nullptr;
}

void UdpServer::receiveLoop()
{
	struct pollfd fds[2] = {};
	fds[0].fd = socket_;
	fds[0].events = POLLIN;
	fds[1].fd = stopEvent_;
	fds[1].events = POLLIN;

	while(true)
	{
		if(poll(fds, 2, -1) < 0)
		{
			if(errno == EINTR)
				continue;
			fprintf(stderr, "UdpServer: poll failed: %s\n", strerror(errno));
			return;
		}
		if(fds[1].revents != 0)
			return;

		struct sockaddr_in sender = {};
		socklen_t senderSize = sizeof(sender);
		ssize_t size = recvfrom(socket_, buffer_.data(), buffer_.size(), MSG_DONTWAIT,
		                        (struct sockaddr *)&sender, &senderSize);
		if(size < 0)
		{
			// EAGAIN: the kernel dropped the packet after poll(), on a bad checksum
			if(errno != EAGAIN && errno != EINTR)
			{
				fprintf(stderr, "UdpServer: receive failed: %s\n", strerror(errno));
				usleep(kErrorPauseUs);
			}
			continue;
		}

		char address[INET_ADDRSTRLEN];
		inet_ntop(AF_INET, &sender.sin_addr, address, sizeof(address));
		char from[INET_ADDRSTRLEN + 6];
		snprintf(from, sizeof(from), "%s:%u", address, (unsigned int)ntohs(sender.sin_port));

		onPacket_(buffer_.data(), (size_t)size, from, arg_);
	}
}
