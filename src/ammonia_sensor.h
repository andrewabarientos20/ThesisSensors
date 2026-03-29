#ifndef AMMONIA_SENSOR_H
#define AMMONIA_SENSOR_H

// Struct to hold the converted dissolved ammonia results
struct DissolvedAmmonia {
    float nh3_toxic;
    float tan;
};

void  ammonia_init();
void  ammonia_tick();
float get_stable_ammonia_gas(); // Must match the cpp file
DissolvedAmmonia calculate_dissolved_ammonia(float gas_ppm, float water_temp_c, float ph_level);
bool  ammonia_has_data();
void  handleSerialCommands();

#endif