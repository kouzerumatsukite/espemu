#pragma once
#include <stdint.h>
#ifndef __EMSCRIPTEN__
void storage_rom(uint32_t at,uint32_t n,uint64_t start,uint64_t dt);
void storage_mapped(uint32_t at);
void storage_refill(uint32_t at,int data);
void storage_uart(int u,uint8_t b);
#else
static inline void storage_rom(uint32_t at,uint32_t n,uint64_t start,uint64_t dt){(void)at;(void)n;(void)start;(void)dt;}
static inline void storage_mapped(uint32_t at){(void)at;}
static inline void storage_refill(uint32_t at,int data){(void)at;(void)data;}
static inline void storage_uart(int u,uint8_t b){(void)u;(void)b;}
#endif
