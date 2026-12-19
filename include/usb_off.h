/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

// usb_off.h
#ifndef USB_OFF_H
#define USB_OFF_H

#define MAX_USB_OFF_DEVICES 8   // devices disconnected for one run (--usb-off, repeatable)
#define USB_OFF_NAME_LEN    32  // longest sysfs device name or vendor:product, with the NUL

// gate this module's informational printf() output; error/warning fprintf(stderr, ...)
// output is always printed regardless. call once, before any other usb_off function.
void set_usb_off_verbose(bool verbose);

// check the syntax of a --usb-off argument: a sysfs USB device name (e.g. "3-3",
// "1-1.2") or vendor:product in hex (e.g. "0b95:1790"). returns 0 if valid.
int validate_usb_off_spec(const char *spec);

// the USB devices disconnected for the run, so they can be reconnected after it
struct usb_off_snapshot {
    char name[MAX_USB_OFF_DEVICES][USB_OFF_NAME_LEN];  // sysfs names, e.g. "3-3"
    int  count;
};

// disconnect every USB device matching one of specs[0 .. nspecs-1] (sysfs name or
// vendor:product), by writing 0 to its sysfs "authorized" flag, and record the ones
// actually disconnected in *snap. best-effort: a spec that matches nothing, or a
// device whose flag is not writable (e.g. not root), is warned about and skipped.
// Always returns 0 -- there is no fatal-error path by design.
int disconnect_usb_devices(const char *const *specs, int nspecs, struct usb_off_snapshot *snap);

// reconnect every device recorded in *snap. safe to call on a zeroed snapshot
// (count == 0 -> no-op). best-effort; warns, does not fail, on a write error.
void reconnect_usb_devices(const struct usb_off_snapshot *snap);

#endif // USB_OFF_H
