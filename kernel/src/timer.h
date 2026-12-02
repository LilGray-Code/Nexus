#ifndef NEXUS_TIMER_H
#define NEXUS_TIMER_H

#include <stdbool.h>
#include <stdint.h>

void timer_init(uint32_t frequency_hz);
uint64_t timer_ticks(void);
uint64_t timer_monotonic_ns(void);
uint64_t timer_tick_period_ns(void);
uint64_t timer_monotonic_resolution_ns(void);
bool timer_monotonic_high_resolution(void);
uint64_t timer_tsc_frequency_hz(void);
void timer_interrupt_tick(void);
void pic_irq_eoi(uint8_t irq);
void pic_irq_unmask(uint8_t irq);

#endif
