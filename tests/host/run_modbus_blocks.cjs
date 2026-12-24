'use strict';
const { harness } = require('./support/native.cjs');

function runTests() {
  const h = harness('modbus-blocks');
  try {
    require('./ota_support/mocks.cjs')(h);
    h.write('ModbusMaster.h', h.read('tests/host/support/modbus_master.h'));
    const source = h.read('src/modbus/device/smg/smg.h');
    const constants = source.match(/    static constexpr uint16_t k\w+ = \d+;/g);
    if (!constants) throw Error('Missing SMG block definitions');
    const tables = ['live', 'static'].map(name => {
      const declaration = 'inline static const modbus_register_t registers_' + name + '[] = {';
      const start = source.indexOf(declaration);
      const end = source.indexOf('\n    };', start);
      if (start < 0 || end < 0) throw Error('Missing SMG register table: ' + name);
      return source.slice(start, end + '\n    };'.length)
        .replace('inline static ', '').replaceAll('UseAninerelOutputPriority', 'true');
    });
    h.write('smg_registers.h', constants.join('\n') + '\n' + tables.join('\n'));
    h.run(h.compile('tests/host/test_modbus_blocks.cpp', ['src/modbus/modbus_com.cpp']), []);
  } finally { h.cleanup(); }
}
module.exports = { runTests };
if (require.main === module) runTests();
