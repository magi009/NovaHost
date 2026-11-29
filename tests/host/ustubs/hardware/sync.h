#pragma once
static inline uint32_t save_and_disable_interrupts(void){return 0;}
static inline void restore_interrupts(uint32_t x){(void)x;}
static inline void hw_write_masked(volatile uint32_t*a,uint32_t v,uint32_t m){*a=(*a&~m)|(v&m);}
