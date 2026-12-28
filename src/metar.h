#pragma once

#include <Arduino.h>

// WMO 4677 weather-codes used by METAR reports.
const char* wmoText(int code);
bool wmoIsRain(int code);

// KJRB METAR string parsing (raw report + decoded sky cover).
bool metarHasRain(const char* txt);
String metarText(const char* txt);
int metarSkyCover(const char* txt);

// Sustained wind speed (mph) from a METAR/SPECI wind group, e.g.
// "03024G33KT" -> 27.6. Gusts are excluded (wind chill uses sustained
// wind); calm "00000KT" -> 0. Units KT/MPH/MPS/KMH (KM/H tolerated) are
// converted to mph; NaN when the report carries no well-formed wind group.
float metarWindMph(const char* txt);
