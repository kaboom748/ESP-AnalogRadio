// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// 48 kcomplex/s, complementary half-band pair. Centre-first Q14.
// HQ pass edge 9 kHz, ROBUST 7.4 kHz. Identical group delay.
static const int16_t rxFir[]={8192,5180,0,-1634,0,877,0,-528,0,326,0,-199,0,116,0,-64,0,33,0,-15,0,6,0,-2,0,0,0};
static const int16_t robustFir[]={8192,5159,0,-1580,0,799,0,-440,0,241,0,-125,0,60,0,-26,0,10,0,-3,0,1,0,0,0,0,0};
