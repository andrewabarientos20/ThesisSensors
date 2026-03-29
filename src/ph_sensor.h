#ifndef PH_SENSOR_H
#define PH_SENSOR_H

void  ph_init();
void  ph_tick();
float get_stable_ph();    // returns avg of last 5 stable readings, or -1 if not stable
bool  ph_has_data();

#endif