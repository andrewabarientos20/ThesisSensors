import math

def calculate_dissolved_ammonia(gas_ppm, water_temp_c, ph_level):
    # --- CONSTANTS ---
    # Standard Henry's Constant for NH3 at 25C (mol/L*atm)
    KH_STP = 58.0 
    # Temperature correction constant for NH3 (Kelvin)
    C_CONSTANT = 4100.0 
    # Standard Temperature in Kelvin
    T_STP = 298.15 
    
    # --- STEP 1: CONVERT TEMP TO KELVIN ---
    temp_k = water_temp_c + 273.15
    
    # --- STEP 2: TEMPERATURE CORRECTION FOR HENRY'S LAW ---
    # Calculates the specific solubility constant for your current temp
    kh_corrected = KH_STP * math.exp(C_CONSTANT * (1/temp_k - 1/T_STP))
    
    # --- STEP 3: CONVERT GAS PPM TO PARTIAL PRESSURE (atm) ---
    # ppm in air to atm (simplified for sea level)
    p_gas = gas_ppm / 1000000.0
    
    # --- STEP 4: CALCULATE DISSOLVED UN-IONIZED AMMONIA (NH3) ---
    # Concentration in mol/L
    c_nh3_mol_l = kh_corrected * p_gas
    # Convert mol/L to mg/L (ppm) using Nitrogen's molar mass (14.01)
    nh3_mg_l = c_nh3_mol_l * 14010.0
    
    # --- STEP 5: CALCULATE TOTAL AMMONIA NITROGEN (TAN) ---
    # To find the total ammonia (including the ionized NH4+), we need pH.
    # First, find pKa (the ionization constant) for this temperature.
    pka = 0.09018 + (2729.92 / temp_k)
    
    # Fraction of Total Ammonia that is Un-ionized (NH3)
    f = 1 / (10**(pka - ph_level) + 1)
    
    # Final Calculation: Total Ammonia = NH3 / fraction
    total_ammonia_mg_l = nh3_mg_l / f
    
    return {
        "unionized_nh3_mg_l": round(nh3_mg_l, 4),
        "total_ammonia_mg_l": round(total_ammonia_mg_l, 4)
    }

# Example Usage:
# Sensor reads 10ppm gas, Water is 28°C, pH is 8.0
results = calculate_dissolved_ammonia(10, 28, 8.0)
print(f"Toxic NH3: {results['unionized_nh3_mg_l']} mg/L")
print(f"Total Ammonia (TAN): {results['total_ammonia_mg_l']} mg/L")