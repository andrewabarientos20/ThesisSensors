#ifndef TEMPERATURE_SENSOR_H
#define TEMPERATURE_SENSOR_H

void  temperature_init();
void  temperature_tick();
float get_stable_temperature();   // returns avg of last 5 stable readings, or -127 if not stable
bool  temperature_has_data();

#endif