#pragma once

// Canonical IT4062 persistent motor calibration configuration.
// Directly included by firmware/ESP32_BLE_Car/ESP32_BLE_Car.ino and validated
// at compile time. Neutral 100% defaults are initial values, not measured data.

#define IT4062_MOTOR_CALIBRATION_SCHEMA_VERSION 1
#define IT4062_MOTOR_CALIBRATION_REVISION 1u
#define IT4062_MOTOR_GAIN_MIN_PERCENT 50
#define IT4062_MOTOR_GAIN_MAX_PERCENT 100

#ifndef IT4062_M1_GAIN_PERCENT
#define IT4062_M1_GAIN_PERCENT 100
#endif
#ifndef IT4062_M2_GAIN_PERCENT
#define IT4062_M2_GAIN_PERCENT 100
#endif
#ifndef IT4062_M3_GAIN_PERCENT
#define IT4062_M3_GAIN_PERCENT 100
#endif
#ifndef IT4062_M4_GAIN_PERCENT
#define IT4062_M4_GAIN_PERCENT 100
#endif

#ifndef IT4062_DIR_M1
#define IT4062_DIR_M1 +1
#endif
#ifndef IT4062_DIR_M2
#define IT4062_DIR_M2 +1
#endif
#ifndef IT4062_DIR_M3
#define IT4062_DIR_M3 +1
#endif
#ifndef IT4062_DIR_M4
#define IT4062_DIR_M4 +1
#endif

static_assert(IT4062_MOTOR_CALIBRATION_SCHEMA_VERSION == 1,
              "Unsupported motor calibration schema version");
static_assert(IT4062_MOTOR_CALIBRATION_REVISION >= 1u,
              "Motor calibration revision must be >= 1");
static_assert(IT4062_M1_GAIN_PERCENT >= IT4062_MOTOR_GAIN_MIN_PERCENT &&
              IT4062_M1_GAIN_PERCENT <= IT4062_MOTOR_GAIN_MAX_PERCENT &&
              IT4062_M2_GAIN_PERCENT >= IT4062_MOTOR_GAIN_MIN_PERCENT &&
              IT4062_M2_GAIN_PERCENT <= IT4062_MOTOR_GAIN_MAX_PERCENT &&
              IT4062_M3_GAIN_PERCENT >= IT4062_MOTOR_GAIN_MIN_PERCENT &&
              IT4062_M3_GAIN_PERCENT <= IT4062_MOTOR_GAIN_MAX_PERCENT &&
              IT4062_M4_GAIN_PERCENT >= IT4062_MOTOR_GAIN_MIN_PERCENT &&
              IT4062_M4_GAIN_PERCENT <= IT4062_MOTOR_GAIN_MAX_PERCENT,
              "Motor calibration gains must be in [50, 100] percent");
static_assert((IT4062_DIR_M1 == 1 || IT4062_DIR_M1 == -1) &&
              (IT4062_DIR_M2 == 1 || IT4062_DIR_M2 == -1) &&
              (IT4062_DIR_M3 == 1 || IT4062_DIR_M3 == -1) &&
              (IT4062_DIR_M4 == 1 || IT4062_DIR_M4 == -1),
              "Motor direction signs must be +1 or -1");
