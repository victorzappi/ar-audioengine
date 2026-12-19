/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

// Best-effort disconnecting of chosen USB devices for the run, reconnected on
// exit (see usb_off.h). A device's own bus activity can couple into a sensitive
// analog input: on the RUBIK Pi 3 the onboard USB Ethernet chip (0b95:1790)
// talks to its USB controller every 32 ms, even with no cable, and each burst
// is a click in the headset-mic input (a 31.25 Hz buzz).
//
// A device is disconnected by writing 0 to /sys/bus/usb/devices/<name>/authorized:
// the kernel unbinds its drivers and the device stops all activity. Writing 1
// brings it back as before.

#include "usb_off.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define USB_DEVICES_DIR "/sys/bus/usb/devices"
// room for the directory, a full-length entry name (NAME_MAX) and the attribute
#define SYSFS_PATH_LEN  (sizeof(USB_DEVICES_DIR) + 256 + 16)

static bool g_verbose = false;

void set_usb_off_verbose(bool verbose)
{
    g_verbose = verbose;
}

// read the first line of a small sysfs file into buf, newline stripped
static int read_line(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char *ok = fgets(buf, (int)len, f);
    fclose(f);
    if (!ok)
        return -1;
    buf[strcspn(buf, "\n")] = '\0';
    return 0;
}

static int write_str(const char *path, const char *s)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    int ok = fputs(s, f) >= 0;
    // sysfs reports write errors at close
    ok = (fclose(f) == 0) && ok;
    return ok ? 0 : -1;
}

static bool is_hex4(const char *s, size_t n)
{
    if (n != 4)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!isxdigit((unsigned char)s[i]))
            return false;
    return true;
}

int validate_usb_off_spec(const char *spec)
{
    const size_t len = strlen(spec);
    if (len == 0 || len >= USB_OFF_NAME_LEN)
        return -1;
    const char *colon = strchr(spec, ':');
    if (colon)
        return (is_hex4(spec, (size_t)(colon - spec)) && is_hex4(colon + 1, strlen(colon + 1))) ? 0 : -1;
    // a sysfs device name: digits, '-' and '.', or a root hub "usbN"
    if (strncmp(spec, "usb", 3) == 0)
        spec += 3;
    for (const char *p = spec; *p; p++)
        if (!isdigit((unsigned char)*p) && *p != '-' && *p != '.')
            return -1;
    return 0;
}

// does the device /sys/bus/usb/devices/<dev> match spec (sysfs name or vendor:product)?
static bool device_matches(const char *dev, const char *spec)
{
    const char *colon = strchr(spec, ':');
    if (!colon)
        return strcmp(dev, spec) == 0;

    char path[SYSFS_PATH_LEN], vid[16], pid[16];
    snprintf(path, sizeof(path), USB_DEVICES_DIR "/%s/idVendor", dev);
    if (read_line(path, vid, sizeof(vid)) != 0)
        return false;
    snprintf(path, sizeof(path), USB_DEVICES_DIR "/%s/idProduct", dev);
    if (read_line(path, pid, sizeof(pid)) != 0)
        return false;
    return strncasecmp(vid, spec, (size_t)(colon - spec)) == 0 && strlen(vid) == (size_t)(colon - spec) &&
           strcasecmp(pid, colon + 1) == 0;
}

int disconnect_usb_devices(const char *const *specs, int nspecs, struct usb_off_snapshot *snap)
{
    snap->count = 0;

    for (int s = 0; s < nspecs; s++) {
        DIR *dir = opendir(USB_DEVICES_DIR);
        if (!dir) {
            fprintf(stderr, "warning: could not open " USB_DEVICES_DIR "; not disconnecting USB device '%s'\n", specs[s]);
            continue;
        }

        bool found = false;
        struct dirent *e;
        while ((e = readdir(dir)) != nullptr) {
            // devices only: interfaces ("3-3:2.0"), "." / ".." and names longer
            // than any USB device's are skipped
            if (e->d_name[0] == '.' || strchr(e->d_name, ':') || strlen(e->d_name) >= USB_OFF_NAME_LEN)
                continue;
            if (!device_matches(e->d_name, specs[s]))
                continue;
            found = true;

            char path[SYSFS_PATH_LEN], state[8];
            snprintf(path, sizeof(path), USB_DEVICES_DIR "/%s/authorized", e->d_name);
            if (read_line(path, state, sizeof(state)) != 0) {
                fprintf(stderr, "warning: could not read %s; leaving USB device %s connected\n", path, e->d_name);
                continue;
            }
            if (strcmp(state, "0") == 0)
                continue;  // already disconnected: nothing to do or to restore

            if (snap->count >= MAX_USB_OFF_DEVICES) {
                fprintf(stderr, "warning: more than %d USB devices to disconnect; leaving %s connected\n",
                        MAX_USB_OFF_DEVICES, e->d_name);
                continue;
            }
            if (write_str(path, "0") != 0) {
                fprintf(stderr, "warning: could not disconnect USB device %s (permission denied?); leaving it connected\n",
                        e->d_name);
                continue;
            }

            snprintf(snap->name[snap->count], sizeof(snap->name[0]), "%s", e->d_name);
            snap->count++;
            if (g_verbose)
                printf("Disconnecting USB device %s (matches '%s') for the run\n", e->d_name, specs[s]);
        }
        closedir(dir);

        if (!found)
            fprintf(stderr, "warning: no USB device matches '%s'\n", specs[s]);
    }

    return 0;
}

void reconnect_usb_devices(const struct usb_off_snapshot *snap)
{
    for (int i = 0; i < snap->count; i++) {
        char path[SYSFS_PATH_LEN];
        snprintf(path, sizeof(path), USB_DEVICES_DIR "/%s/authorized", snap->name[i]);
        if (write_str(path, "1") != 0)
            fprintf(stderr, "warning: could not reconnect USB device %s (write 1 to %s)\n", snap->name[i], path);
        else if (g_verbose)
            printf("Reconnecting USB device %s\n", snap->name[i]);
    }
}
