#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef struct { uint32_t ctrl; } dma_channel_config;
enum dma_channel_transfer_size { DMA_SIZE_8, DMA_SIZE_16, DMA_SIZE_32 };
typedef volatile uint32_t io_rw_32;
#define DMA_CH0_CTRL_TRIG_EN_BITS 1u
static inline void hw_set_bits(io_rw_32 *a, uint32_t m) { *a |= m; }
static inline void hw_clear_bits(io_rw_32 *a, uint32_t m) { *a &= ~m; }
typedef struct { volatile uint32_t read_addr, write_addr, transfer_count, ctrl_trig, al1_ctrl, al1_transfer_count_trig; } dma_channel_hw_t;
typedef struct { volatile uint32_t ints0; dma_channel_hw_t ch[16]; } dma_hw_t;
extern dma_hw_t g_dma_hw;
#define dma_hw (&g_dma_hw)
extern int g_dma_next_channel;
extern const volatile void *g_dma_read[16];
static inline int dma_claim_unused_channel(bool required) { (void)required; return g_dma_next_channel++; }
static inline int dma_claim_unused_timer(bool required) { (void)required; return 0; }
static inline void dma_timer_set_fraction(unsigned t, uint16_t n, uint16_t d) { (void)t; (void)n; (void)d; }
static inline unsigned dma_get_timer_dreq(unsigned t) { return t; }
static inline dma_channel_config dma_channel_get_default_config(unsigned ch) { (void)ch; dma_channel_config c = { 0 }; return c; }
static inline void channel_config_set_transfer_data_size(dma_channel_config *c, enum dma_channel_transfer_size s) { (void)c; (void)s; }
static inline void channel_config_set_read_increment(dma_channel_config *c, bool v) { (void)c; (void)v; }
static inline void channel_config_set_write_increment(dma_channel_config *c, bool v) { (void)c; (void)v; }
static inline void channel_config_set_dreq(dma_channel_config *c, unsigned d) { (void)c; (void)d; }
static inline void channel_config_set_chain_to(dma_channel_config *c, unsigned ch) { (void)c; (void)ch; }
static inline void dma_channel_configure(unsigned ch, const dma_channel_config *c, volatile void *w,
                                         const volatile void *r, unsigned n, bool trig) {
    (void)c; (void)w; (void)n; (void)trig;
    g_dma_read[ch] = r;
    dma_hw->ch[ch].al1_ctrl |= DMA_CH0_CTRL_TRIG_EN_BITS;
}
static inline void dma_channel_set_read_addr(unsigned ch, const volatile void *r, bool trig) { (void)trig; g_dma_read[ch] = r; }
static inline void dma_channel_set_irq0_enabled(unsigned ch, bool e) { (void)ch; (void)e; }
static inline void dma_channel_start(unsigned ch) { (void)ch; }
