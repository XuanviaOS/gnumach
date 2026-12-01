#ifndef _DEVICE_POLLED_TTY_H_
#define _DEVICE_POLLED_TTY_H_

#include <device/tty.h>

struct polled_tty {
	struct tty tty;
	struct timeout poll;
	int (*getc)(dev_t, int);
};

io_return_t polled_tty_open(struct polled_tty *, dev_t, int, io_req_t,
			   int (*)(dev_t, int));
void polled_tty_close(struct polled_tty *);
io_return_t polled_tty_read(struct polled_tty *, io_req_t);
io_return_t polled_tty_getstat(struct polled_tty *, dev_flavor_t,
			      dev_status_t, mach_msg_type_number_t *);
io_return_t polled_tty_setstat(struct polled_tty *, dev_flavor_t,
			      dev_status_t, mach_msg_type_number_t);
io_return_t polled_tty_portdeath(struct polled_tty *, mach_port_t);

#endif
