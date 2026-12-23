/*
  Copyright (c) 2014-2015 Arduino LLC.  All right reserved.
  Copyright (c) 2016 Sandeep Mistry All right reserved.
  Copyright (c) 2018, Adafruit Industries (adafruit.com)

  This library is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation; either
  version 2.1 of the License, or (at your option) any later version.

  This library is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
  See the GNU Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include "variant.h"
#include "Arduino.h" // delayMicroseconds()
#include "nrf.h"
#include "wiring_constants.h"
#include "wiring_digital.h"

const uint32_t g_ADigitalPinMap[] = {
    // P0
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,

    // P1
    32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47};

// RAIL DE 3,3 V (PIN_3V3_EN, P0.13): SE CORTA AL DORMIR. NO QUITAR PARA AHORRAR CORRIENTE.
// Resumen de las pruebas de banco del operador en la Faketec con la serie 2.8:
//   rail CORTADO dormido   -> 19cccc8, 7bbc48b, 8bcdfa8, G5 : duermen y despiertan.
//   rail ENCENDIDO dormido -> d44ccf8, 926a9f9, 378b98e, 98da162, G16, G17 : no despiertan o arrancan mal.
//   excepcion: 3c920b3 (rail encendido) desperto UNA vez a 3,83 V con 0,08 mA; pruebas posteriores no lo repitieron.
// La V5.3.1 (2.7.26) despierta sin cortarlo; por que la 2.8 lo necesita NO esta demostrado. Cuesta ~1 mA
// dormido. 8d57ec7 lo quito para llegar a 0,08 mA y el despertar volvio a fallar.
// NAVA_RAIL_ENCENDIDO (solo ensayo): lo deja encendido y a cambio lo apaga un momento en cada arranque.
void initVariant()
{
    pinMode(PIN_3V3_EN, OUTPUT);
#ifdef NAVA_RAIL_ENCENDIDO
    digitalWrite(PIN_3V3_EN, LOW);
    delayMicroseconds(200000); // espera activa: aqui el planificador aun no ha arrancado
#endif
    digitalWrite(PIN_3V3_EN, HIGH);
}

void variant_shutdown()
{
    // El boton tambien despierta (pull-up + SENSE por nivel bajo)
    nrf_gpio_cfg_input(BUTTON_PIN, NRF_GPIO_PIN_PULLUP);
    nrf_gpio_pin_sense_t sense = NRF_GPIO_PIN_SENSE_LOW;
    nrf_gpio_cfg_sense_set(BUTTON_PIN, sense);

#ifndef NAVA_RAIL_ENCENDIDO
    digitalWrite(PIN_3V3_EN, LOW);
#endif
}
