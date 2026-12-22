// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// 48 kcomplex/s, complementary half-band pair. Centre-first Q14.
// HQ pass edge 9 kHz, ROBUST 7.4 kHz. Identical group delay.
static const int16_t rxFir[]={8192,5145,0,-1558,0,766,0,-399,0,198,0,-86,0,30,0};
static const int16_t robustFir[]={8192,5116,0,-1462,0,639,0,-277,0,105,0,-31,0,6,0};
