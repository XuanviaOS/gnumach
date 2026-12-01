#include <chips/busses.h>
#include <device/ns16550.h>
#include <mips64el/autoconf.h>

extern struct bus_driver ns16550_driver;

static const struct ns16550_config uart_config = {
  .reg_shift = 3,
  .reg_io_width = 1,
  .clock_frequency = 3686400,
  .baud_rate = 115200,
  .irq = -1,
};

static const struct ns16550_config loongson3_virt_uart = {
  .reg_io_width = 1,
  .clock_frequency = 1843200,
  .baud_rate = 115200,
  .irq = -1,
};

struct bus_ctlr bus_master_init[] = {
  {0}
};

struct bus_device bus_device_init[] = {
  {&ns16550_driver, "nsuart", 0, ns16550_intr, 0, 0, 0x1f000900,
   '?', 0, -1, -1, 0, 0, 0, (vm_offset_t)&uart_config, 0},
  {0}
};

void
mips_configure_loongson3_virt_console(void)
{
  bus_device_init[0].phys_address = 0x1fe001e0;
  bus_device_init[0].sysdep = (vm_offset_t)&loongson3_virt_uart;
}
