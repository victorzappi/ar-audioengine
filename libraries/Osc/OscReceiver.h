/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#pragma once

#include "UdpServer.h"
#include "oscpkt.hh"

#include <functional>

/**
 * Receives Open Sound Control (OSC) messages over UDP and hands each one to a
 * callback.
 *
 * The callback runs on the receiver's own thread, never on the audio thread; what it
 * may do is the same as for UdpServer. It has the same form as in Bela and LDSP:
 *
 *   static OscReceiver receiver;
 *   static std::atomic<float> drive{0.5f};
 *
 *   static void onMessage(oscpkt::Message *msg, const char *from, void *arg)
 *   {
 *       float value;
 *       if(msg->match("/drive").popNumber(value).isOkNoMoreArgs())
 *           drive = value;
 *   }
 *
 *   in setup():    if(receiver.setup(7562, onMessage) != 0) return -1;
 *   in render():   float d = drive;
 *   in cleanup():  receiver.stop();
 *
 * popNumber() takes a number of any type. popFloat(), popInt32(), popStr() and the
 * others in oscpkt.hh take only their own.
 */
class OscReceiver
{
public:
	/**
	 * @param msg  the message, never null, valid only during the call
	 * @param from the sender, as "address:port"
	 * @param arg  the argument given to setup()
	 */
	using Callback = std::function<void(oscpkt::Message *msg, const char *from, void *arg)>;

	/**
	 * Opens the port and starts receiving. A bundle makes one call per message, in
	 * order; its time tag is ignored. A packet that isn't valid OSC is reported on
	 * stderr and skipped.
	 *
	 * @param port from 1 to 65535
	 * @return 0 on success.
	 */
	int setup(int port, Callback onMessage, void *arg = nullptr);

	/** Stops receiving and closes the port, as UdpServer::stop(). */
	void stop();

private:
	oscpkt::PacketReader reader_;
	UdpServer server_;  // last, so that its thread ends before the rest is destroyed
};
