#ifndef _I386AT_VTD_IRQ_H_
#define _I386AT_VTD_IRQ_H_

#include <stdint.h>
#include <mach/boolean.h>

boolean_t vtd_irq_requested(void);
void vtd_irq_prepare(void);
void vtd_irq_enable(void);
void vtd_irq_add(unsigned int irq, unsigned int controller, unsigned int vector,
                 boolean_t level, uint32_t destination);
void vtd_irq_move(unsigned int irq, uint32_t destination);

#endif
