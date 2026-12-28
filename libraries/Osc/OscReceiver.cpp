/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#include "OscReceiver.h"

#include <cstdio>
#include <utility>

int OscReceiver::setup(int port, Callback onMessage, void *arg)
{
	if(!onMessage)
	{
		fprintf(stderr, "OscReceiver: no callback\n");
		return -1;
	}

	return server_.setup(port, [this, onMessage = std::move(onMessage)](const void *data, size_t size,
	                                                                    const char *from, void *arg) {
		reader_.init(data, size);
		if(!reader_.isOk())
		{
			fprintf(stderr, "OscReceiver: skipped an invalid OSC packet from %s (%zu bytes, oscpkt error %d)\n",
			        from, size, (int)reader_.getErr());
			return;
		}
		while(oscpkt::Message *msg = reader_.popMessage())
			onMessage(msg, from, arg);
	}, arg);
}

void OscReceiver::stop()
{
	server_.stop();
}
