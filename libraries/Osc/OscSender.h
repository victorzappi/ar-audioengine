/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#pragma once

#include "UdpClient.h"

#include <cstddef>
#include <cstdint>
#include <string>

/**
 * Sends Open Sound Control (OSC) messages over UDP, also from render().
 *
 *   static OscSender sender;
 *
 *   in setup():    if(sender.setup(7563, "192.168.1.5") != 0) return -1;
 *   in render():   sender.newMessage("/level").add(peak).send();
 *   in cleanup():  sender.stop();
 *
 * A message is built in place, with no memory allocation, and send() puts it in the
 * queue of a UdpClient, so all of this is safe on a real-time audio thread. Each
 * message is an object of its own: several threads can use one sender at the same
 * time.
 */
class OscSender
{
public:
	/** One message being built; get it from newMessage(). */
	class Message
	{
	public:
		Message &add(int value);           // OSC type i
		Message &add(float value);         // f
		Message &add(double value);        // f too: not every receiver knows OSC's d
		Message &add(bool value);          // T or F
		Message &add(const char *text);    // s
		Message &add(const std::string &text) { return add(text.c_str()); }
		Message &add(const void *data, size_t size);  // b, a block of bytes

		/**
		 * Queues the message.
		 *
		 * @return 0 on success, -1 if it is dropped: the address doesn't start with
		 *         '/', the message is too long (1472 bytes, 64 arguments), the queue
		 *         is full, or the sender isn't running.
		 */
		int send();

	private:
		friend class OscSender;
		Message(UdpClient &client, const char *address);
		char *addArgument(char type, size_t size);
		void add32(char type, uint32_t bits);

		static const size_t kMaxSize = UdpClient::kDefaultMaxPacketSize;
		static const size_t kMaxArguments = 64;

		UdpClient &client_;
		bool ok_ = true;
		size_t addressSize_ = 0;  // with its padding, as argumentsSize_
		size_t argumentsSize_ = 0;
		size_t numArguments_ = 0;
		// left uninitialized: only the parts in use are read
		char packet_[kMaxSize];  // the address, until send() appends the rest
		char types_[kMaxArguments];
		char arguments_[kMaxSize];
	};

	/**
	 * Starts the sender. See UdpClient::setup() for the parameters.
	 *
	 * @return 0 on success.
	 */
	int setup(int port, const char *address = "127.0.0.1", unsigned int queueLength = 64);

	/** Starts a message to an OSC address, such as "/level". */
	Message newMessage(const char *address) { return Message(client_, address); }

	/** Sends what is still in the queue, then stops, as UdpClient::stop(). */
	void stop();

private:
	UdpClient client_;
};
