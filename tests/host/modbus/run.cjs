'use strict';

const { harness } = require('../support/native.cjs');

function runTests() {
  const h = harness('modbus');
  try {
    h.write('HardwareSerial.h', '#pragma once\n#include <Arduino.h>\n');
    h.write('main.h', '#pragma once\n#include <solar/SolarTypes.h>\nvoid writeLog(const char *, ...);\n');
    h.write('freertos/FreeRTOS.h', '#pragma once\n');
    h.write('freertos/task.h', `#pragma once
#include <Arduino.h>
using TaskHandle_t = void *;
constexpr int pdPASS = 1;
inline unsigned long pdMS_TO_TICKS(unsigned long ms) { return ms; }
inline void vTaskDelay(unsigned long ms) { delay(ms); }
inline void vTaskDelete(TaskHandle_t) {}
inline int xTaskCreate(void (*)(void *), const char *, unsigned, void *, unsigned, TaskHandle_t *) { return 0; }
`);

    const devices = ['anenji/anenji', 'anenji_srne/anenji_srne', 'deye/deye',
      'must_pv_ph18/must_pv_ph18', 'powmr/powmr', 'smg/smg', 'smg_ii_11kw/smg_ii_11kw'];
    const executable = h.compile('tests/host/modbus/test.cpp', [
      'lib/ModbusMaster/src/ModbusMaster.cpp',
      'src/modbus/modbus.cpp',
      'src/modbus/modbus_com.cpp',
      'src/modbus/powmr_hunt.cpp',
      'src/modbus/device/modbus_device.cpp',
      ...devices.map(device => `src/modbus/device/${device}.cpp`),
    ], { includeDirs: ['tests/host/modbus', 'lib/ModbusMaster/src'] });
    h.run(executable, []);
  } finally {
    h.cleanup();
  }
}

module.exports = { runTests };
