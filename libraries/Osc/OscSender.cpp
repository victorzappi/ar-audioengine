/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#include "OscSender.h"

#include <arpa/inet.h>
#include <cstring>

// OSC aligns everything to 4 bytes
static size_t padded(size_t size)
{
	return (size + 3) & ~(size_t)3;
}

int OscSender::setup(int port, const char *address, unsigned int queueLength)
{
	return client_.setup(port, address, Message::kMaxSize, queueLength);
}

void OscSender::stop()
{
	client_.stop();
}

OscSender::Message::Message(UdpClient &client, const char *address) : client_(client)
{
	const size_t length = strlen(address);
	addressSize_ = padded(length + 1);
	if(address[0] != '/' || addressSize_ > kMaxSize)
	{
		ok_ = false;
		return;
	}
	memset(packet_ + addressSize_ - 4, 0, 4);
	memcpy(packet_, address, length);
}

// reserves space for an argument, already padded with zeros; null if it doesn't fit
char *OscSender::Message::addArgument(char type, size_t size)
{
	if(!ok_ || numArguments_ == kMaxArguments || size > kMaxSize || padded(size) > kMaxSize - argumentsSize_)
	{
		ok_ = false;
		return nullptr;
	}
	types_[numArguments_++] = type;
	char *argument = arguments_ + argumentsSize_;
	argumentsSize_ += padded(size);
	if(size > 0)
		memset(arguments_ + argumentsSize_ - 4, 0, 4);
	return argument;
}

void OscSender::Message::add32(char type, uint32_t bits)
{
	bits = htonl(bits);
	if(char *argument = addArgument(type, sizeof(bits)))
		memcpy(argument, &bits, sizeof(bits));
}

OscSender::Message &OscSender::Message::add(int value)
{
	add32('i', (uint32_t)value);
	return *this;
}

OscSender::Message &OscSender::Message::add(float value)
{
	uint32_t bits;
	memcpy(&bits, &value, sizeof(bits));
	add32('f', bits);
	return *this;
}

OscSender::Message &OscSender::Message::add(double value)
{
	return add((float)value);
}

OscSender::Message &OscSender::Message::add(bool value)
{
	addArgument(value ? 'T' : 'F', 0);
	return *this;
}

OscSender::Message &OscSender::Message::add(const char *text)
{
	const size_t length = strlen(text);
	if(char *argument = addArgument('s', length + 1))
		memcpy(argument, text, length);
	return *this;
}

OscSender::Message &OscSender::Message::add(const void *data, size_t size)
{
	// the size, then the bytes
	if(size > kMaxSize)
	{
		ok_ = false;
		return *this;
	}
	if(char *argument = addArgument('b', 4 + size))
	{
		const uint32_t bits = htonl((uint32_t)size);
		memcpy(argument, &bits, 4);
		if(size > 0)
			memcpy(argument + 4, data, size);
	}
	return *this;
}

int OscSender::Message::send()
{
	// a comma, one letter per argument and the final zero
	const size_t typesSize = padded(1 + numArguments_ + 1);
	if(!ok_ || addressSize_ + typesSize + argumentsSize_ > kMaxSize)
		return -1;

	char *types = packet_ + addressSize_;
	memset(types + typesSize - 4, 0, 4);
	types[0] = ',';
	memcpy(types + 1, types_, numArguments_);
	memcpy(types + typesSize, arguments_, argumentsSize_);
	return client_.send(packet_, addressSize_ + typesSize + argumentsSize_);
}
