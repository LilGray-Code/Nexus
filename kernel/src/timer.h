#ifndef NEXUS_TIMER_H
#define NEXUS_TIMER_H

#include <stdint.h>

void timer_init(uint32_t frequency_hz);
/* Legacy scheduler timebase: 100 ticks per second, independent of PIT rate. */
uint64_t timer_ticks(void);
/* Raw monotonic PIT interrupt count and the configured integer tick rate. */
uint64_t timer_subticks(void);
uint32_t timer_frequency_hz(void);
void timer_interrupt_tick(void);
void pic_irq_eoi(uint8_t irq);
void pic_irq_unmask(uint8_t irq);

#endif
