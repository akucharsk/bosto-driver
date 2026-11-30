/* Finding the tablet's hidraw nodes and switching it into vendor mode. */
#ifndef BOSTO_TABLET_H
#define BOSTO_TABLET_H

#include <stdint.h>

#define TABLET_MAX_NODES 4

struct tablet {
	int n;
	int fd[TABLET_MAX_NODES];
	char node[TABLET_MAX_NODES][32];   /* e.g. /dev/hidraw6 */
	int iface[TABLET_MAX_NODES];       /* USB interface number */
	int has_mode_report[TABLET_MAX_NODES];
	char name[128];                    /* USB product string */
	uint16_t version;                  /* bcdDevice */
};

enum tablet_open_result {
	TABLET_OK,
	TABLET_NOT_FOUND,
	TABLET_NO_ACCESS, /* present, but the hidraw nodes are not readable */
};

enum tablet_open_result tablet_open(struct tablet *t);
void tablet_close(struct tablet *t);

/* Sends the vendor-mode command. Returns 0 if at least one node accepted it. */
int tablet_enable_full_area(struct tablet *t);

#endif
