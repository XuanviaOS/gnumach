#include <chips/busses.h>
#include <device/ns16550.h>
#include <loongarch64/autoconf.h>

extern struct bus_driver ns16550_driver;

static const struct ns16550_config uart_config = {
  .reg_shift = 0,
  .reg_io_width = 1,
  .clock_frequency = 1843200,
  .baud_rate = 115200,
  .irq = -1,
};

struct bus_ctlr bus_master_init[] = {
  {0}
};

struct bus_device bus_device_init[] = {
  {&ns16550_driver, "nsuart", 0, ns16550_intr, 0, 0, 0x1fe001e0,
   '?', 0, -1, -1, 0, 0, 0, (vm_offset_t)&uart_config, 0},
  {0}
};
