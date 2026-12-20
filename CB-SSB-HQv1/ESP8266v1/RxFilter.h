#pragma once
// Output filter, Q14 from centre outwards. tools/rx_filter.py
static const int16_t rxFir[]={13990,2475,-2346,1833,-1199,566,-31,-343,531,-544,425,-234,33,129,-222,240,-196,116,-28,-44,85,-94,76,-44,11,13,-24};

// V16 ROBUST response at 40 kHz. Retain 9.8 kHz for the V14 noise detector
// and null the ISB marker at 17.5 kHz. Same 26-pair delay as HQ. See filter.py.
static const int16_t robustFir[]={10200,4627,-1478,-475,566,-66,-84,4,-1,1,-1,1,-2,2,-2,1,0,0,1,-2,3,-3,2,-1,0,1,-2};
