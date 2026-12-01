#include <device/conf.h>
#include <device/polled_tty.h>
#include <machine/spl.h>

static void
polled_tty_input(void *param)
{
	struct polled_tty *serial = param;
	struct tty *tty = &serial->tty;
	spl_t spl = simple_lock_irq(&tty->t_lock);

	if (tty->t_state & TS_ISOPEN) {
		for (unsigned int count = 0; count < 256; ++count) {
			int byte = serial->getc(tty->t_dev, 0);

			if (byte < 0)
				break;
			ttyinput(byte, tty);
		}
		set_timeout(&serial->poll, 1);
	}
	simple_unlock_irq(spl, &tty->t_lock);
}

static void
polled_tty_start(struct tty *tty)
{
}

static void
polled_tty_stop(struct tty *tty, int flags)
{
}

io_return_t
polled_tty_open(struct polled_tty *serial, dev_t dev, int mode, io_req_t ior,
		int (*getc)(dev_t, int))
{
	struct tty *tty = &serial->tty;
	io_return_t result;
	spl_t spl;

	if (!serial->getc) {
		simple_lock_init_irq(&tty->t_lock);
		ttychars(tty);
		tty->t_start = polled_tty_start;
		tty->t_stop = polled_tty_stop;
		tty->t_ispeed = tty->t_ospeed = B115200;
		tty->t_state |= TS_CARR_ON;
		serial->poll.fcn = polled_tty_input;
		serial->poll.param = serial;
		serial->getc = getc;
	}

	result = char_open(dev, tty, mode, ior);
	if (result != D_SUCCESS)
		return result;

	spl = simple_lock_irq(&tty->t_lock);
	tty->t_state &= ~TS_MIN;
	set_timeout(&serial->poll, 1);
	simple_unlock_irq(spl, &tty->t_lock);
	return D_SUCCESS;
}

void
polled_tty_close(struct polled_tty *serial)
{
	struct tty *tty = &serial->tty;
	spl_t spl = simple_lock_irq(&tty->t_lock);

	reset_timeout_check(&serial->poll);
	ttyclose(tty);
	cb_clear(&tty->t_inq);
	simple_unlock_irq(spl, &tty->t_lock);
}

io_return_t
polled_tty_read(struct polled_tty *serial, io_req_t ior)
{
	return char_read(&serial->tty, ior);
}

io_return_t
polled_tty_getstat(struct polled_tty *serial, dev_flavor_t flavor,
		   dev_status_t data, mach_msg_type_number_t *count)
{
	if (flavor == TTY_MODEM) {
		if (*count < TTY_MODEM_COUNT)
			return D_INVALID_OPERATION;
		*count = TTY_MODEM_COUNT;
		*data = TM_CAR | TM_CTS | TM_DTR | TM_RTS;
		return D_SUCCESS;
	}
	return tty_get_status(&serial->tty, flavor, data, count);
}

io_return_t
polled_tty_setstat(struct polled_tty *serial, dev_flavor_t flavor,
		   dev_status_t data, mach_msg_type_number_t count)
{
	if (flavor == TTY_MODEM)
		return count < TTY_MODEM_COUNT ? D_INVALID_OPERATION : D_SUCCESS;
	return tty_set_status(&serial->tty, flavor, data, count);
}

io_return_t
polled_tty_portdeath(struct polled_tty *serial, mach_port_t port)
{
	return tty_portdeath(&serial->tty, (ipc_port_t)port);
}
