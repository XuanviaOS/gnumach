#include <stdint.h>
#include <string.h>
#include <device/ds_routines.h>
#if defined(__aarch64__) || defined(__riscv)
#include <device/dtb.h>
#define VIRTIO_MMIO_TRANSPORT 1
#endif
#include <device/io_req.h>
#include <device/virtio_blk.h>
#include <kern/lock.h>
#include <kern/mach_clock.h>
#include <kern/printf.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error VirtIO block requires a little-endian target
#endif

enum {
  MMIO_MAGIC = 0x000, MMIO_VERSION = 0x004, MMIO_DEVICE = 0x008,
  MMIO_FEATURES = 0x010, MMIO_FEATURES_SEL = 0x014,
  MMIO_DRIVER = 0x020, MMIO_DRIVER_SEL = 0x024,
  MMIO_QUEUE_SEL = 0x030, MMIO_QUEUE_MAX = 0x034, MMIO_QUEUE_NUM = 0x038,
  MMIO_QUEUE_READY = 0x044, MMIO_NOTIFY = 0x050,
  MMIO_ISR = 0x060, MMIO_ACK = 0x064, MMIO_STATUS = 0x070,
  MMIO_DESC = 0x080, MMIO_AVAIL = 0x090, MMIO_USED = 0x0a0,
  MMIO_GENERATION = 0x0fc, MMIO_CAPACITY = 0x100,
};

enum {
  STATUS_ACKNOWLEDGE = 1, STATUS_DRIVER = 2, STATUS_DRIVER_OK = 4,
  STATUS_FEATURES_OK = 8, STATUS_NEEDS_RESET = 64, STATUS_FAILED = 128,
  FEATURE_RO = 1 << 5, FEATURE_FLUSH = 1 << 9, FEATURE_VERSION_1_HIGH = 1,
  DESC_NEXT = 1, DESC_WRITE = 2, AVAIL_NO_INTERRUPT = 1,
  BLK_IN = 0, BLK_OUT = 1, BLK_FLUSH = 4,
  QUEUE_SIZE = 4, SECTOR_SIZE = 512, MAX_DISKS = 4, IO_TIMEOUT_SECONDS = 5,
};

struct descriptor {
  uint64_t address;
  uint32_t length;
  uint16_t flags;
  uint16_t next;
};

struct queue {
  struct descriptor desc[QUEUE_SIZE];
  struct {
    uint16_t flags;
    uint16_t index;
    uint16_t ring[QUEUE_SIZE];
  } avail;
  struct {
    uint16_t flags;
    uint16_t index;
    struct {
      uint32_t id;
      uint32_t length;
    } ring[QUEUE_SIZE];
  } used;
  struct {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
  } header;
  uint8_t status;
};

_Static_assert(sizeof(struct queue) <= PAGE_SIZE, "VirtIO queue spans pages");
_Static_assert(PAGE_SIZE % SECTOR_SIZE == 0, "unaligned VirtIO data buffer");

struct virtio_disk {
  volatile uint32_t *regs;
  volatile uint8_t *common;
  volatile uint32_t *config;
  volatile uint8_t *isr;
  volatile uint16_t *notify;
  uint32_t notify_length;
  uint32_t notify_multiplier;
  struct queue *queue;
  void *bounce;
  phys_addr_t queue_phys;
  phys_addr_t bounce_phys;
  struct lock lock;
  uint64_t sectors;
  uint16_t index;
  boolean_t readonly;
  boolean_t failed;
};

static struct virtio_disk disks[MAX_DISKS];
static unsigned int disk_count;

static unsigned int
pci_common_offset(unsigned int reg)
{
  switch (reg) {
  case MMIO_FEATURES_SEL: return 0;
  case MMIO_FEATURES: return 4;
  case MMIO_DRIVER_SEL: return 8;
  case MMIO_DRIVER: return 12;
  case MMIO_STATUS: return 20;
  case MMIO_GENERATION: return 21;
  case MMIO_QUEUE_SEL: return 22;
  case MMIO_QUEUE_NUM:
  case MMIO_QUEUE_MAX: return 24;
  case MMIO_QUEUE_READY: return 28;
  case MMIO_DESC: return 32;
  case MMIO_DESC + 4: return 36;
  case MMIO_AVAIL: return 40;
  case MMIO_AVAIL + 4: return 44;
  case MMIO_USED: return 48;
  case MMIO_USED + 4: return 52;
  default: __builtin_trap();
  }
}

static uint32_t
read_register(const struct virtio_disk *disk, unsigned int reg)
{
  uint32_t value;

  if (disk->regs)
    value = disk->regs[reg / sizeof(uint32_t)];
  else if (reg == MMIO_ISR)
    value = *disk->isr;
  else if (reg >= MMIO_CAPACITY)
    value = disk->config[(reg - MMIO_CAPACITY) / sizeof(uint32_t)];
  else {
    volatile uint8_t *addr = disk->common + pci_common_offset(reg);

    if (reg == MMIO_STATUS || reg == MMIO_GENERATION)
      value = *addr;
    else if (reg == MMIO_QUEUE_MAX || reg == MMIO_QUEUE_READY)
      value = *(volatile uint16_t *)addr;
    else
      value = *(volatile uint32_t *)addr;
  }
  __sync_synchronize();
  return value;
}

static void
write_register(const struct virtio_disk *disk, unsigned int reg, uint32_t value)
{
  __sync_synchronize();
  if (disk->regs)
    disk->regs[reg / sizeof(uint32_t)] = value;
  else if (reg == MMIO_NOTIFY)
    *disk->notify = value;
  else if (reg != MMIO_ACK) {
    volatile uint8_t *addr = disk->common + pci_common_offset(reg);

    if (reg == MMIO_STATUS)
      *addr = value;
    else if (reg == MMIO_QUEUE_SEL || reg == MMIO_QUEUE_NUM ||
             reg == MMIO_QUEUE_READY)
      *(volatile uint16_t *)addr = value;
    else
      *(volatile uint32_t *)addr = value;
  }
}

static void
write_address(const struct virtio_disk *disk, unsigned int reg, phys_addr_t addr)
{
  write_register(disk, reg, addr);
  write_register(disk, reg + 4, (uint64_t)addr >> 32);
}

static boolean_t
setup_queue(struct virtio_disk *disk)
{
  vm_offset_t queue_addr;
  vm_offset_t bounce_addr;

  write_register(disk, MMIO_QUEUE_SEL, 0);
  if (read_register(disk, MMIO_QUEUE_READY) ||
      read_register(disk, MMIO_QUEUE_MAX) < QUEUE_SIZE)
    return FALSE;
  if (disk->common) {
    uint16_t notify_index = *(volatile uint16_t *)(disk->common + 30);
    uint64_t offset = (uint64_t)notify_index * disk->notify_multiplier;

    if (offset % sizeof(uint16_t) ||
        offset > disk->notify_length - sizeof(uint16_t))
      return FALSE;
    disk->notify += offset / sizeof(uint16_t);
  }

  if (kmem_alloc_wired(kernel_map, &queue_addr, PAGE_SIZE) != KERN_SUCCESS)
    return FALSE;
  if (kmem_alloc_wired(kernel_map, &bounce_addr, PAGE_SIZE) != KERN_SUCCESS) {
    kmem_free(kernel_map, queue_addr, PAGE_SIZE);
    return FALSE;
  }

  disk->queue = (void *)queue_addr;
  disk->bounce = (void *)bounce_addr;
  disk->queue_phys = pmap_extract(kernel_pmap, queue_addr);
  disk->bounce_phys = pmap_extract(kernel_pmap, bounce_addr);
  memset(disk->queue, 0, sizeof(*disk->queue));
  disk->queue->avail.flags = AVAIL_NO_INTERRUPT;
  write_register(disk, MMIO_QUEUE_NUM, QUEUE_SIZE);
  write_address(disk, MMIO_DESC,
                  disk->queue_phys + offsetof(struct queue, desc));
  write_address(disk, MMIO_AVAIL,
                  disk->queue_phys + offsetof(struct queue, avail));
  write_address(disk, MMIO_USED,
                  disk->queue_phys + offsetof(struct queue, used));
  write_register(disk, MMIO_QUEUE_READY, 1);
  return TRUE;
}

static boolean_t
setup_disk(struct virtio_disk *disk)
{
  uint32_t status = STATUS_ACKNOWLEDGE | STATUS_DRIVER;
  uint32_t features;
  unsigned int attempt;

  write_register(disk, MMIO_STATUS, 0);
  for (attempt = 0; attempt < 10000; ++attempt)
    if (read_register(disk, MMIO_STATUS) == 0)
      break;
  if (attempt == 10000)
    return FALSE;

  write_register(disk, MMIO_STATUS, STATUS_ACKNOWLEDGE);
  write_register(disk, MMIO_STATUS, status);
  write_register(disk, MMIO_FEATURES_SEL, 1);
  if (!(read_register(disk, MMIO_FEATURES) & FEATURE_VERSION_1_HIGH))
    goto fail;
  write_register(disk, MMIO_FEATURES_SEL, 0);
  features = read_register(disk, MMIO_FEATURES) & (FEATURE_RO | FEATURE_FLUSH);
  disk->readonly = (features & FEATURE_RO) || !(features & FEATURE_FLUSH);
  write_register(disk, MMIO_DRIVER_SEL, 0);
  write_register(disk, MMIO_DRIVER, features);
  write_register(disk, MMIO_DRIVER_SEL, 1);
  write_register(disk, MMIO_DRIVER, FEATURE_VERSION_1_HIGH);
  status |= STATUS_FEATURES_OK;
  write_register(disk, MMIO_STATUS, status);
  if (!(read_register(disk, MMIO_STATUS) & STATUS_FEATURES_OK))
    goto fail;

  for (attempt = 0; attempt < 16; ++attempt) {
    uint32_t generation = read_register(disk, MMIO_GENERATION);
    uint32_t low = read_register(disk, MMIO_CAPACITY);
    uint32_t high = read_register(disk, MMIO_CAPACITY + 4);

    if (generation == read_register(disk, MMIO_GENERATION)) {
      disk->sectors = ((uint64_t)high << 32) | low;
      break;
    }
  }
  if (!disk->sectors || disk->sectors > UINT64_MAX / SECTOR_SIZE ||
      !setup_queue(disk))
    goto fail;

  lock_init(&disk->lock, TRUE);
  write_register(disk, MMIO_STATUS, status | STATUS_DRIVER_OK);
  printf("vd%u: VirtIO block, %llu sectors%s\n", disk_count,
         (unsigned long long)disk->sectors, disk->readonly ? " (read-only)" : "");
  ++disk_count;
  return TRUE;

fail:
  write_register(disk, MMIO_STATUS, status | STATUS_FAILED);
  return FALSE;
}

#ifdef VIRTIO_MMIO_TRANSPORT
static void
probe_node(dtb_node_t node, dtb_ranges_map_t map)
{
  struct dtb_prop reg = dtb_node_find_prop(node, "reg");
  struct dtb_prop status = dtb_node_find_prop(node, "status");
  struct virtio_disk *disk = &disks[disk_count];
  vm_size_t offset = 0;
  phys_addr_t physical;
  vm_size_t size;
  vm_offset_t mapping;

  if (!DTB_IS_SENTINEL(status) &&
      !((status.length == 5 && !memcmp(status.data, "okay", 5)) ||
        (status.length == 3 && !memcmp(status.data, "ok", 3))))
    return;
  if (DTB_IS_SENTINEL(reg) || node->address_cells < 1 ||
      node->address_cells > 2 || node->size_cells < 1 ||
      node->size_cells > 2 ||
      reg.length < 4U * (node->address_cells + node->size_cells))
    return;

  physical = dtb_map_address(map, dtb_prop_read_cells(&reg, node->address_cells,
                                                     &offset));
  size = dtb_prop_read_cells(&reg, node->size_cells, &offset);
  if (size < MMIO_CAPACITY + 8 || physical % 4 ||
      (physical & PAGE_MASK) > PAGE_SIZE - MMIO_CAPACITY - 8)
    return;
  if (kmem_alloc_pageable(kernel_map, &mapping, PAGE_SIZE) != KERN_SUCCESS)
    return;

  pmap_map_bd(mapping, trunc_page(physical), trunc_page(physical) + PAGE_SIZE,
              VM_PROT_READ | VM_PROT_WRITE);
  disk->regs = (void *)(mapping + (physical & PAGE_MASK));
  if (read_register(disk, MMIO_MAGIC) != 0x74726976 ||
      read_register(disk, MMIO_VERSION) != 2 ||
      read_register(disk, MMIO_DEVICE) != 2 || !setup_disk(disk)) {
    pmap_remove(kernel_pmap, mapping, mapping + PAGE_SIZE);
    kmem_free(kernel_map, mapping, PAGE_SIZE);
    memset(disk, 0, sizeof(*disk));
  }
}
static void
walk_bus(dtb_node_t node, dtb_ranges_map_t parent)
{
  struct dtb_node child;
  struct dtb_ranges_map ranges;

  if (dtb_node_is_compatible(node, "virtio,mmio")) {
    if (disk_count < MAX_DISKS)
      probe_node(node, parent);
    return;
  }
  if (dtb_node_is_compatible(node, "simple-bus")) {
    ranges = dtb_node_make_ranges_map(node);
    ranges.next = parent;
    parent = &ranges;
  }
  dtb_for_each_child(*node, child)
    walk_bus(&child, parent);
}

void
virtio_blk_mmio_init(void)
{
  struct dtb_node root = dtb_root_node();

  if (!DTB_IS_SENTINEL(root))
    walk_bus(&root, NULL);
}
#endif

#if defined(__loongarch__) || defined(__mips__)
enum {
  PCI_COMMAND = 0x04, PCI_BAR0 = 0x10, PCI_CAP_PTR = 0x34,
  PCI_COMMAND_MEMORY = 2, PCI_COMMAND_MASTER = 4,
  PCI_COMMAND_INTX_DISABLE = 0x400, PCI_STATUS_CAP_LIST = 0x00100000,
  PCI_BAR_IO = 1, PCI_BAR_TYPE_MASK = 6, PCI_BAR_64 = 4,
  PCI_CAP_VENDOR = 9, PCI_VIRTIO_BLK = 0x10421af4,
  CAP_COMMON = 1, CAP_NOTIFY = 2, CAP_ISR = 3, CAP_DEVICE = 4,
  BAR_COUNT = 6,
};

struct pci_window {
  uint32_t (*read_config)(unsigned int, unsigned int);
  void (*write_config)(unsigned int, unsigned int, uint32_t);
  phys_addr_t base;
  phys_addr_t end;
  phys_addr_t next;
};

struct pci_bar {
  phys_addr_t base;
  uint64_t size;
};

struct pci_cap {
  volatile void *base;
  uint32_t size;
  uint32_t multiplier;
};

static struct pci_bar
pci_probe_bar(const struct pci_window *window, unsigned int function,
              unsigned int bar)
{
  unsigned int reg = PCI_BAR0 + bar * 4;
  uint32_t low = window->read_config(function, reg);
  uint32_t high = 0;
  uint32_t mask_low;
  uint32_t mask_high = UINT32_MAX;
  uint64_t mask;

  if ((low & PCI_BAR_IO) ||
      ((low & PCI_BAR_TYPE_MASK) && (low & PCI_BAR_TYPE_MASK) != PCI_BAR_64))
    return (struct pci_bar) { 0 };
  if ((low & PCI_BAR_TYPE_MASK) == PCI_BAR_64) {
    if (bar + 1 == BAR_COUNT)
      return (struct pci_bar) { 0 };
    high = window->read_config(function, reg + 4);
    window->write_config(function, reg + 4, UINT32_MAX);
  }
  window->write_config(function, reg, UINT32_MAX);
  mask_low = window->read_config(function, reg);
  window->write_config(function, reg, low);
  if ((low & PCI_BAR_TYPE_MASK) == PCI_BAR_64) {
    mask_high = window->read_config(function, reg + 4);
    window->write_config(function, reg + 4, high);
  }

  mask = ((uint64_t)mask_high << 32) | (mask_low & ~15U);
  return (struct pci_bar) { ((uint64_t)high << 32) | (low & ~15U), -mask };
}

static boolean_t
pci_assign_bar(struct pci_window *window, unsigned int function,
               unsigned int bar, struct pci_bar *range)
{
  unsigned int reg = PCI_BAR0 + bar * 4;
  uint32_t low = window->read_config(function, reg);
  phys_addr_t floor = window->end - 0x100000;

  if (!range->size || (range->size & (range->size - 1)))
    return FALSE;
  if (!range->base) {
    if (window->next - floor < range->size)
      return FALSE;
    range->base = (window->next - range->size) & ~(range->size - 1);
    if (range->base < floor)
      return FALSE;
    window->next = range->base;
    window->write_config(function, reg, (uint32_t)range->base | (low & 15U));
    if ((low & PCI_BAR_TYPE_MASK) == PCI_BAR_64)
      window->write_config(function, reg + 4, range->base >> 32);
  }
  return range->base >= window->base && range->base < window->end &&
         range->size <= window->end - range->base;
}

static boolean_t
pci_find_caps(struct pci_window *window, unsigned int function,
              struct pci_cap caps[CAP_DEVICE + 1])
{
  struct pci_bar bars[BAR_COUNT] = { 0 };
  unsigned int cap = window->read_config(function, PCI_CAP_PTR) & 0xff;
  unsigned int steps;

  for (steps = 0; cap != 0 && steps < 48; ++steps) {
    uint32_t header;
    unsigned int type;
    unsigned int length;
    unsigned int bar;
    uint32_t offset;
    uint32_t size;

    if (cap < 0x40 || cap > 0xfc || cap % 4)
      return FALSE;
    header = window->read_config(function, cap);
    length = (header >> 16) & 0xff;
    type = header >> 24;
    if ((header & 0xff) == PCI_CAP_VENDOR && type >= CAP_COMMON &&
        type <= CAP_DEVICE && !caps[type].base &&
        length >= (type == CAP_NOTIFY ? 20 : 16) && length <= 0x100 - cap) {
      bar = window->read_config(function, cap + 4) & 0xff;
      if (bar >= BAR_COUNT)
        return FALSE;
      if (!bars[bar].size) {
        bars[bar] = pci_probe_bar(window, function, bar);
        if (!pci_assign_bar(window, function, bar, &bars[bar]))
          return FALSE;
      }
      offset = window->read_config(function, cap + 8);
      size = window->read_config(function, cap + 12);
      if (offset >= bars[bar].size || size > bars[bar].size - offset)
        return FALSE;
      caps[type].base = (void *)(UNCACHED_MAP_VA_BASE + bars[bar].base + offset);
      caps[type].size = size;
      if (type == CAP_NOTIFY)
        caps[type].multiplier = window->read_config(function, cap + 16);
    }
    cap = (header >> 8) & 0xff;
  }

  return !cap && caps[CAP_COMMON].size >= 56 && caps[CAP_DEVICE].size >= 8 &&
         caps[CAP_ISR].size >= 1 && caps[CAP_NOTIFY].size >= 2 &&
         (vm_offset_t)caps[CAP_COMMON].base % 4 == 0 &&
         (vm_offset_t)caps[CAP_DEVICE].base % 4 == 0 &&
         (vm_offset_t)caps[CAP_NOTIFY].base % 2 == 0;
}

void
virtio_blk_pci_init(uint32_t (*read_config)(unsigned int, unsigned int),
                    void (*write_config)(unsigned int, unsigned int, uint32_t),
                    phys_addr_t base, vm_size_t size)
{
  struct pci_window window = { read_config, write_config, base, base + size,
                               base + size };
  unsigned int function;

  for (function = 0; function < 256 && disk_count < MAX_DISKS; ++function) {
    struct pci_cap caps[CAP_DEVICE + 1] = { 0 };
    struct virtio_disk *disk = &disks[disk_count];
    uint32_t command;

    if (read_config(function, 0) != PCI_VIRTIO_BLK)
      continue;
    command = read_config(function, PCI_COMMAND);
    if (!(command & PCI_STATUS_CAP_LIST))
      continue;
    command &= UINT16_MAX;
    write_config(function, PCI_COMMAND,
                 command & ~(PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER));
    if (pci_find_caps(&window, function, caps)) {
      disk->common = caps[CAP_COMMON].base;
      disk->config = caps[CAP_DEVICE].base;
      disk->isr = caps[CAP_ISR].base;
      disk->notify = caps[CAP_NOTIFY].base;
      disk->notify_length = caps[CAP_NOTIFY].size;
      disk->notify_multiplier = caps[CAP_NOTIFY].multiplier;
      write_config(function, PCI_COMMAND, command | PCI_COMMAND_MEMORY |
                   PCI_COMMAND_MASTER | PCI_COMMAND_INTX_DISABLE);
      if (setup_disk(disk))
        continue;
      memset(disk, 0, sizeof(*disk));
    }
    write_config(function, PCI_COMMAND, command);
  }
}
#endif

static int
submit(struct virtio_disk *disk, uint32_t type, uint64_t sector, size_t size)
{
  struct queue *queue = disk->queue;
  unsigned int tail = size ? 2 : 1;
  unsigned int slot = disk->index % QUEUE_SIZE;
  int64_t start;
  uint32_t written = type == BLK_IN ? size + 1 : 1;

  if (disk->failed)
    return D_DEVICE_DOWN;
  if (read_register(disk, MMIO_STATUS) & STATUS_NEEDS_RESET)
    goto fail;

  queue->header.type = type;
  queue->header.sector = sector;
  __atomic_store_n(&queue->status, UINT8_MAX, __ATOMIC_RELAXED);
  queue->desc[0] = (struct descriptor) {
    disk->queue_phys + offsetof(struct queue, header), sizeof(queue->header),
    DESC_NEXT, 1,
  };
  if (size)
    queue->desc[1] = (struct descriptor) {
      disk->bounce_phys, size, DESC_NEXT | (type == BLK_IN ? DESC_WRITE : 0), 2,
    };
  queue->desc[tail] = (struct descriptor) {
    disk->queue_phys + offsetof(struct queue, status), 1, DESC_WRITE, 0,
  };
  queue->avail.ring[slot] = 0;
  __sync_synchronize();
  queue->avail.index = ++disk->index;
  write_register(disk, MMIO_NOTIFY, 0);

  start = __atomic_load_n(&uptime.seconds, __ATOMIC_RELAXED);
  while (__atomic_load_n(&queue->used.index, __ATOMIC_ACQUIRE) != disk->index) {
    if (__atomic_load_n(&uptime.seconds, __ATOMIC_RELAXED) - start >=
        IO_TIMEOUT_SECONDS)
      goto fail;
  }
  write_register(disk, MMIO_ACK, read_register(disk, MMIO_ISR) & 3);
  if (queue->used.ring[slot].id != 0)
    goto fail;
  if (__atomic_load_n(&queue->status, __ATOMIC_RELAXED) != 0 ||
      queue->used.ring[slot].length != written)
    return D_IO_ERROR;
  return D_SUCCESS;

fail:
  disk->failed = TRUE;
  write_register(disk, MMIO_STATUS, read_register(disk, MMIO_STATUS) | STATUS_FAILED);
  return D_IO_ERROR;
}

int
virtio_blk_open(dev_t dev, int mode, io_req_t ior)
{
  if ((unsigned int)dev >= disk_count)
    return D_NO_SUCH_DEVICE;
  return (mode & D_WRITE) && disks[dev].readonly ? D_READ_ONLY : D_SUCCESS;
}

int
virtio_blk_getstat(dev_t dev, dev_flavor_t flavor, dev_status_t status,
                   mach_msg_type_number_t *count)
{
  uint64_t size = disks[dev].sectors;

  switch (flavor) {
  case DEV_GET_SIZE:
    size *= SECTOR_SIZE;
    break;
  case DEV_GET_RECORDS:
    break;
  case DEV_GET_RECORDS64:
    if (*count < DEV_GET_RECORDS64_COUNT)
      return D_INVALID_SIZE;
    status[DEV_GET_RECORDS64_DEVICE_RECORDS_LO] = (uint32_t)size;
    status[DEV_GET_RECORDS64_DEVICE_RECORDS_HI] = (uint32_t)(size >> 32);
    status[DEV_GET_RECORDS64_RECORD_SIZE] = SECTOR_SIZE;
    *count = DEV_GET_RECORDS64_COUNT;
    return D_SUCCESS;
  default:
    return D_INVALID_OPERATION;
  }
  if (*count < 2)
    return D_INVALID_SIZE;
  status[0] = size <= INT32_MAX ? size : 0;
  status[1] = SECTOR_SIZE;
  *count = 2;
  return D_SUCCESS;
}

int
virtio_blk_setstat(dev_t dev, dev_flavor_t flavor, dev_status_t status,
                   mach_msg_type_number_t count)
{
  struct virtio_disk *disk = &disks[dev];
  int result;

  if (flavor != DEV_FLUSH_CACHE)
    return D_INVALID_OPERATION;
  if (count != 0)
    return D_INVALID_SIZE;
  if (disk->readonly)
    return D_READ_ONLY;

  lock_write(&disk->lock);
  result = submit(disk, BLK_FLUSH, 0, 0);
  lock_done(&disk->lock);
  return result;
}

int
virtio_blk_info(dev_t dev, int flavor, int *info)
{
  if (flavor != D_INFO_BLOCK_SIZE)
    return D_INVALID_OPERATION;
  *info = SECTOR_SIZE;
  return D_SUCCESS;
}

int
virtio_blk_read(dev_t dev, io_req_t ior)
{
  struct virtio_disk *disk = &disks[dev];
  uint64_t sector = ior->io_recnum;
  uint64_t capacity;
  size_t left;
  size_t done = 0;
  int result;

  if (sector >= disk->sectors)
    return D_INVALID_RECNUM;
  if (ior->io_count < 0)
    return D_INVALID_SIZE;
  if (ior->io_count == 0)
    return D_SUCCESS;
  capacity = (disk->sectors - sector) * SECTOR_SIZE;
  left = ior->io_count;
  if (left > capacity)
    left = capacity;
  result = device_read_alloc(ior, left);
  if (result != D_SUCCESS)
    return result;

  lock_write(&disk->lock);
  while (left) {
    size_t chunk = left < PAGE_SIZE ? left : PAGE_SIZE;
    size_t aligned = (chunk + SECTOR_SIZE - 1) & ~(SECTOR_SIZE - 1);

    result = submit(disk, BLK_IN, sector, aligned);
    if (result != D_SUCCESS)
      break;
    memcpy(ior->io_data + done, disk->bounce, chunk);
    sector += aligned / SECTOR_SIZE;
    done += chunk;
    left -= chunk;
  }
  lock_done(&disk->lock);
  ior->io_residual = ior->io_count - done;
  return result;
}

int
virtio_blk_write(dev_t dev, io_req_t ior)
{
  struct virtio_disk *disk = &disks[dev];
  uint64_t sector = ior->io_recnum;
  boolean_t wait;
  size_t done = 0;
  int result;

  if (disk->readonly)
    return D_READ_ONLY;
  if (sector >= disk->sectors)
    return D_INVALID_RECNUM;
  if (ior->io_count < 0 || ior->io_count % SECTOR_SIZE ||
      (uint64_t)ior->io_count / SECTOR_SIZE > disk->sectors - sector)
    return D_INVALID_SIZE;
  if (ior->io_count == 0)
    return D_SUCCESS;
  result = device_write_get(ior, &wait);
  if (result != D_SUCCESS)
    return result;

  if (ior->io_count % SECTOR_SIZE)
    result = D_INVALID_SIZE;
  else {
    lock_write(&disk->lock);
    while (done < ior->io_count) {
      size_t chunk = ior->io_count - done;

      if (chunk > PAGE_SIZE)
        chunk = PAGE_SIZE;
      memcpy(disk->bounce, ior->io_data + done, chunk);
      result = submit(disk, BLK_OUT, sector, chunk);
      if (result != D_SUCCESS)
        break;
      sector += chunk / SECTOR_SIZE;
      done += chunk;
    }
    if (done) {
      int flush_result = submit(disk, BLK_FLUSH, 0, 0);

      if (result == D_SUCCESS)
        result = flush_result;
    }
    lock_done(&disk->lock);
  }
  ior->io_residual = ior->io_count - done;
  ior->io_error = result;
  return result;
}
