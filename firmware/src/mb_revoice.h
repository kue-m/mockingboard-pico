#pragma once

#include <stdint.h>

#include "emu2149.h"
#include "mb_revoice_pack.h"

#define REVOICE_BLOCK 32

void revoice_init(const revoice_pack *pack, const uint32_t *voltbl, uint32_t clk, uint32_t rate);

int revoice_block(PSG *psg, int chip, int32_t *out, int n);
