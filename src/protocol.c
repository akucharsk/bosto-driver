#include "protocol.h"

#include <string.h>

const uint8_t T501_DRIVER_MODE_CMD[8] = { T501_MODE_REPORT_ID, 0x03, 0, 0, 0, 0, 0, 0 };

const uint8_t T501_KEY_BIT[T501_NUM_KEYS] = { 9, 10, 7, 8, 6, 11, 5, 0, 4, 1, 3, 2 };

/*
 * Positions just beyond the top/left edge arrive as 0xf000 | distance;
 * clamp them (and anything past the far edges) onto the surface.
 */
static uint16_t axis(uint8_t hi, uint8_t lo)
{
	unsigned v = (unsigned)hi << 8 | lo;

	if (v & 0x8000)
		return 0;
	return v > T501_AXIS_MAX ? T501_AXIS_MAX : (uint16_t)v;
}

bool t501_parse(const uint8_t *b, size_t len, struct t501_report *r)
{
	if (len < T501_REPORT_MINLEN || b[0] != T501_REPORT_ID)
		return false;

	memset(r, 0, sizeof(*r));
	r->x = axis(b[1], b[2]);
	r->y = axis(b[3], b[4]);
	r->pressure = (uint16_t)(b[5] << 8 | b[6]);

	switch (b[10] & 0x03) {
	case 0x01:
		r->state = PEN_TOUCH;
		break;
	case 0x02:
		r->state = PEN_HOVER;
		break;
	default:
		r->state = PEN_OUT;
		break;
	}

	r->button_lower = b[9] == 0x04;
	r->button_upper = b[9] == 0x06;
	r->tilt_x = (int8_t)b[13];
	r->tilt_y = (int8_t)b[14];
	r->signal = b[15];

	unsigned released = b[11] | (b[12] & 0x03u) << 8 | (b[12] & 0x30u) << 6;
	r->keys = (uint16_t)(~released & 0x0fffu);
	return true;
}

bool t501_is_stock_report(const uint8_t *buf, size_t len)
{
	if (len == 0)
		return false;
	switch (buf[0]) {
	case 0x02: /* keyboard (interface 2) */
	case 0x03: /* mouse (interface 1) */
	case 0x04: /* consumer control (interface 2) */
	case 0x05: /* pen, mobile area (interface 2) */
	case 0x09: /* pen, mobile area (interface 1) */
		return true;
	default:
		return false;
	}
}
