#ifndef EMBERWATCH_FIRE_SYSTEM_H
#define EMBERWATCH_FIRE_SYSTEM_H

#include <stdbool.h>

#include "fire_config.h"

void initFireSystem(void);
float readTemperatureData(void);
float readHumidityData(void);
int readAverageSmokeLevel(void);
int evaluateFireCondition(float temperature_c, int smoke_raw);
void triggerSystemAlerts(float temperature_c, float humidity_percent, int smoke_raw, int state);
void connectToWiFi(void);
bool sendReading(const fire_reading_t *reading, int state);

#endif
