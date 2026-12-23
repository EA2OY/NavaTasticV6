#pragma once
#include "PowerStatus.h"
#include "concurrency/OSThread.h"
#include "configuration.h"

#ifdef ARCH_ESP32
// #include <driver/adc.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <soc/adc_channel.h>
#endif

#ifndef NUM_OCV_POINTS
#define NUM_OCV_POINTS 11
#endif

// Device specific curves go in variant.h
#ifndef OCV_ARRAY
#if defined(ARCH_STM32) && BATTERY_PIN == AVBAT
// STM32 VDD/VBAT absolute maximum is 4V so use an LFP curve
#define OCV_ARRAY 3650, 3400, 3340, 3320, 3300, 3280, 3270, 3260, 3240, 3200, 2500
#else
#define OCV_ARRAY 4190, 4050, 3990, 3890, 3800, 3720, 3630, 3530, 3420, 3300, 3100
#endif
#endif

/*Note: 12V lead acid is 6 cells, most board accept only 1 cell LiIon/LiPo*/
#ifndef NUM_CELLS
#define NUM_CELLS 1
#endif

/// Consecutive below-cutoff readings needed before the low-battery deep sleep fires.
#ifndef LOW_VOLTAGE_SHUTDOWN_READINGS
#define LOW_VOLTAGE_SHUTDOWN_READINGS 10
#endif
static constexpr uint8_t LOW_VOLTAGE_READINGS_BEFORE_SHUTDOWN = LOW_VOLTAGE_SHUTDOWN_READINGS;

/// Advance the low-battery shutdown counter by one reading; true once the device should deep sleep.
bool updateLowVoltageCounter(uint8_t &counter, bool hasBattery, bool hasUsb, uint16_t battMv, uint16_t cutoffMv);

#if HAS_TELEMETRY && !MESHTASTIC_EXCLUDE_ENVIRONMENTAL_SENSOR
#include "modules/Telemetry/Sensor/nullSensor.h"
#if __has_include(<Adafruit_INA219.h>)
#include "modules/Telemetry/Sensor/INA219Sensor.h"
extern INA219Sensor ina219Sensor;
#else
extern NullSensor ina219Sensor;
#endif

#if __has_include(<INA226.h>)
#include "modules/Telemetry/Sensor/INA226Sensor.h"
extern INA226Sensor ina226Sensor;
#else
extern NullSensor ina226Sensor;
#endif

#if __has_include(<Adafruit_INA260.h>)
#include "modules/Telemetry/Sensor/INA260Sensor.h"
extern INA260Sensor ina260Sensor;
#else
extern NullSensor ina260Sensor;
#endif

#if __has_include(<INA3221.h>)
#include "modules/Telemetry/Sensor/INA3221Sensor.h"
extern INA3221Sensor ina3221Sensor;
#else
extern NullSensor ina3221Sensor;
#endif

#endif

#if HAS_TELEMETRY && !MESHTASTIC_EXCLUDE_ENVIRONMENTAL_SENSOR
#if !MESHTASTIC_EXCLUDE_I2C && __has_include(<Adafruit_MAX1704X.h>)
#include "modules/Telemetry/Sensor/MAX17048Sensor.h"
extern MAX17048Sensor max17048Sensor;
#else
extern NullSensor max17048Sensor;
#endif
#endif

#if HAS_TELEMETRY && !MESHTASTIC_EXCLUDE_ENVIRONMENTAL_SENSOR && HAS_RAKPROT
#include "modules/Telemetry/Sensor/RAK9154Sensor.h"
extern RAK9154Sensor rak9154Sensor;
#endif

#ifdef HAS_PMU
#include "XPowersAXP192.tpp"
#include "XPowersAXP2101.tpp"
#include "XPowersLibInterface.hpp"
extern XPowersLibInterface *PMU;
#endif

class Power : public concurrency::OSThread
{

  public:
    Observable<const meshtastic::PowerStatus *> newStatus;

    Power();

    void powerCommandsCheck();
    // NAVARICO-V6: "force" obtiene una lectura ADC REAL saltandose la cache de 5 s (lo usa el
    // pre-check de bateria del arranque). Por defecto false: comportamiento original de 2.8.
    void readPowerStatus(bool force = false);
    void logHeapUsage();
    virtual bool setup();
    virtual int32_t runOnce() override;
    void setStatusHandler(meshtastic::PowerStatus *handler) { statusHandler = handler; }
    // NAVARICO-V6: sin "const" para poder reescribir la curva desde /nava (set_vbat / set_chem).
    uint16_t OCV[11] = {OCV_ARRAY};
    // NAVARICO-V6 (portado de NavaTastic V5.1): ajuste en caliente de la curva OCV y del perfil de
    // quimica de la celula. Los usa /nava set_vbat y /nava set_chem.
    void updateOcvCurve(uint16_t cutoff);
    void setChemistryProfile(uint8_t chem);
    // MESHTASTIC 2.8.1: usa la constante del proyecto en vez del 10 escrito a mano.
    // NAVARICO-V6 (30/09/2026): OJO, hoy esta funcion NO TIENE NINGUN LLAMANTE en el arbol (git grep
    // isLowBattery: solo esta definicion), asi que no decide nada. Nuestro filtro de bateria baja usa
    // USERPREFS_LOW_BATTERY_READINGS_COUNT (8 lecturas) y el corte del perfil, y duerme desde
    // Power::readPowerStatus(), no desde aqui. Si algun dia se le da uso, el umbral tiene que salir
    // del perfil, no de esta constante, o nunca se cumplira.
    bool isLowBattery() { return low_voltage_counter >= LOW_VOLTAGE_READINGS_BEFORE_SHUTDOWN; };
    // V5.3 (portado 24/09/2026): ¿bateria AGOTADA? Sin USB, sin bateria detectada y con tension
    // medida = bateria agotada, no una placa sin bateria (una placa sin bateria y sin USB no estaria
    // encendida). Lo usan el pre-check del arranque (main.cpp) y readPowerStatus() para no informar
    // -1 mV. El parametro force se acepta por compatibilidad con V5.1; en 2.8 el forzado lo aplica
    // requestForcedRead() al principio de readPowerStatus().
    bool isBatteryExhausted(bool force = false);

#ifdef ARCH_ESP32
    int beforeLightSleep(void *unused);
    int afterLightSleep(esp_sleep_wakeup_cause_t cause);
#endif

    void attachPowerInterrupts();
    void detachPowerInterrupts();

  protected:
    meshtastic::PowerStatus *statusHandler;

    /// Setup a xpowers chip axp192/axp2101, return true if found
    bool axpChipInit();
    /// Setup a simple ADC input based battery sensor
    bool analogInit();
    /// Setup cw2015 battery level sensor
    bool cw2015Init();
    /// Setup a 17048 battery level sensor
    bool max17048Init();
    /// Setup a Lipo charger
    bool lipoChargerInit();
    /// Retry a fuel gauge that did not come up during setup
    void lipoChargerRetry();
    /// Setup a meshSolar battery sensor
    bool meshSolarInit();
    /// Setup a serial battery sensor
    bool serialBatteryInit();
    /// Setup a power-bank controller as the battery source
    bool powerBankInit();
#ifdef HAS_ADS1115
    /// Setup ADS1115 I2C battery level sensor
    bool ads1115Init();
#endif

  private:
    void shutdown();
    void reboot();
    // open circuit voltage lookup table
    uint8_t low_voltage_counter;
    uint32_t lastLogTime = 0;
    // Periodic free-heap logging: time of the last line emitted, and the reading it carried
    uint32_t lastHeapLogTime = 0;
    uint32_t lastHeapLogFree = 0;

#ifdef ARCH_ESP32
    // Get notified when lightsleep begins and ends
    CallbackObserver<Power, void *> lsObserver = CallbackObserver<Power, void *>(this, &Power::beforeLightSleep);
    CallbackObserver<Power, esp_sleep_wakeup_cause_t> lsEndObserver =
        CallbackObserver<Power, esp_sleep_wakeup_cause_t>(this, &Power::afterLightSleep);
#endif

#ifdef DEBUG_HEAP
    uint32_t lastheap;
#endif
};

void battery_adcEnable();

// NAVARICO-V6 (portado de NavaTastic V5.1): nivel de despertar por tension (1-5). Estado
// compartido entre el arranque (umbral LPCOMP) y el motor /nava (set_vwake). Default 3.
extern uint8_t currentWakeLevel;

extern Power *power;
