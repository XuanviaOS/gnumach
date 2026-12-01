#ifndef _DEVICE_VIRTIO_BLK_H_
#define _DEVICE_VIRTIO_BLK_H_

#include <stdint.h>
#include <device/conf.h>
#include <vm/pmap.h>

void virtio_blk_mmio_init(void);
void virtio_blk_pci_init(uint32_t (*read_config)(unsigned int, unsigned int),
                         void (*write_config)(unsigned int, unsigned int,
                                              uint32_t),
                         phys_addr_t window, vm_size_t size);
int virtio_blk_open(dev_t dev, int mode, io_req_t ior);
int virtio_blk_read(dev_t dev, io_req_t ior);
int virtio_blk_write(dev_t dev, io_req_t ior);
int virtio_blk_getstat(dev_t dev, dev_flavor_t flavor, dev_status_t status,
                       mach_msg_type_number_t *count);
int virtio_blk_setstat(dev_t dev, dev_flavor_t flavor, dev_status_t status,
                       mach_msg_type_number_t count);
int virtio_blk_info(dev_t dev, int flavor, int *info);
boolean_t virtio_blk_lookup_unit(int unit, const char *suffix, int *minor);

#define VIRTIO_BLK_DEV_OPS { \
    .d_name = "vd", \
    .d_open = virtio_blk_open, \
    .d_close = nulldev_close, \
    .d_read = virtio_blk_read, \
    .d_write = virtio_blk_write, \
    .d_getstat = virtio_blk_getstat, \
    .d_setstat = virtio_blk_setstat, \
    .d_mmap = nomap, \
    .d_async_in = nodev_async_in, \
    .d_reset = nulldev_reset, \
    .d_port_death = nulldev_portdeath, \
    .d_dev_info = virtio_blk_info, \
    .d_lookup_unit = virtio_blk_lookup_unit, \
  }

#endif
