/*
 * Wire protocol of the SZ PING-IT "[T501] Driver Inside Tablet" (USB 08f2:6811),
 * sold under the Bosto brand.
 *
 * Out of the box the tablet runs in a plain HID mode intended for phones: its
 * standard pen reports only cover the small "mobile" area printed on the
 * surface. Sending feature report 8 with command 0x03 (what the vendor's
 * macOS driver does on attach) switches it to a vendor mode in which every
 * pen/key event arrives as 64-byte input report 0x06 on USB interface 1 and
 * covers the whole drawing surface. The stock HID reports stop entirely.
 *
 * Report 0x06 layout (multi-byte values are big-endian):
 *   [0]      0x06 report id
 *   [1..2]   X, 0..4095 across the full surface; 0xf000 | n when the pen is
 *            n units beyond the left edge
 *   [3..4]   Y, likewise (0xf000 | n beyond the top edge)
 *   [5..6]   pressure, inverted: ~1600-1650 with no force, ~740 at full force
 *   [9]      pen side buttons: 0x02 none, 0x04 lower, 0x06 upper
 *   [10]     pen state (low two bits): 2 = hovering, 1 = "touching", 3 = out of
 *            range. "Touching" really means strong signal: it stays set
 *            with the pen a hair above the surface and drops out while
 *            pressing hard with a tilted pen, so contact is taken from
 *            pressure instead (see tracker.c).
 *   [11]     express keys, hardware bits 0-7, active low
 *   [12]     express keys, hardware bits 8,9 in bits 0,1 and 10,11 in bits 4,5,
 *            active low
 *   [13..14] tilt X / Y, signed
 *   [15..16] signal strength
 *
 * When the pen is pulled away quickly the tablet goes quiet for ~220 ms, then
 * repeats its last report verbatim followed by one report with pressure
 * 0x060e. Those stale reports may still claim "touching", so they must not be
 * taken at face value (see tracker.c).
 */
#ifndef BOSTO_PROTOCOL_H
#define BOSTO_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TABLET_VID 0x08f2
#define TABLET_PID 0x6811

/* Feature report that enables full-surface vendor mode. */
#define T501_MODE_REPORT_ID 0x08
extern const uint8_t T501_DRIVER_MODE_CMD[8];

#define T501_REPORT_ID         0x06
#define T501_REPORT_MINLEN     17
#define T501_AXIS_MAX          4095
#define T501_PRESSURE_SENTINEL 0x060e
#define T501_NUM_KEYS          12

/*
 * Hardware key bit for each express key, in physical order (top to bottom,
 * then the next column), as measured on the device.
 */
extern const uint8_t T501_KEY_BIT[T501_NUM_KEYS];

enum pen_state { PEN_OUT = 0, PEN_HOVER, PEN_TOUCH };

struct t501_report {
	uint16_t x, y;
	uint16_t pressure; /* raw, inverted */
	enum pen_state state;
	bool button_lower, button_upper;
	int8_t tilt_x, tilt_y;
	uint16_t keys; /* bit n set = express key with hardware bit n held */
	uint8_t signal;
};

/* Parse a vendor-mode report. Returns false for anything else. */
bool t501_parse(const uint8_t *buf, size_t len, struct t501_report *r);

/*
 * True if buf is a report from the stock HID mode, meaning the tablet has
 * dropped out of vendor mode (e.g. after a USB reset on resume).
 */
bool t501_is_stock_report(const uint8_t *buf, size_t len);

#endif
