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

#ifndef _AARCH64_IRQ_
#define _AARCH64_IRQ_

#include <device/dtb.h>

struct irq_src {
	void	(*handle_irq)(struct irq_src *);
};

typedef enum {
	IRQ_DESC_TYPE_DT = 0,
} irq_desc_type;

struct irq_desc {
	irq_desc_type	type;
};

struct irq_desc_dt {
	irq_desc_type	type;
	dtb_prop_t	prop;
};

struct irq_ctlr {
	void	(*add_src)(struct irq_ctlr		*ctlr,
			   struct irq_src		*src,
			   const struct irq_desc	*desc);
};

extern struct irq_src	*root_irq_src;

#endif /* _AARCH64_IRQ_ */
