/*
 * Copyright (c) 2024 Free Software Foundation.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <device/dtb.h>
#include <device/device_types.h>
#include <device/io_req.h>

void pl011_early_init(dtb_node_t node, dtb_ranges_map_t map);
void pl011_init(dtb_node_t node, dtb_ranges_map_t map);

io_return_t pl011_open(dev_t dev, int mode, io_req_t ior);
void pl011_close(dev_t dev, int flags);
io_return_t pl011_read(dev_t dev, io_req_t ior);
io_return_t pl011_write(dev_t dev, io_req_t ior);
io_return_t pl011_getstat(dev_t dev, dev_flavor_t, dev_status_t,
			mach_msg_type_number_t *);
io_return_t pl011_setstat(dev_t dev, dev_flavor_t, dev_status_t,
			mach_msg_type_number_t);
io_return_t pl011_portdeath(dev_t dev, mach_port_t);
