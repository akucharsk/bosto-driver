/* Virtual input devices (via /dev/uinput) that the desktop actually sees. */
#ifndef BOSTO_VDEV_H
#define BOSTO_VDEV_H

#include <stdbool.h>
#include <stdint.h>

#include "config.h"
#include "tracker.h"

struct vdev {
	int pen_fd;
	int keys_fd;                 /* -1 if no action needs a keyboard/mouse */
	const struct config *cfg;
	struct pen_output sent;
	uint16_t keys_sent;          /* hardware key bits currently acted on */
};

/* Returns 0, or -1 with errno set (EACCES: no permission on /dev/uinput). */
int vdev_create(struct vdev *v, const struct config *cfg, const char *product, uint16_t version);
void vdev_update(struct vdev *v, const struct pen_output *pen, uint16_t keys);
void vdev_release_all(struct vdev *v);
void vdev_destroy(struct vdev *v);

#endif
