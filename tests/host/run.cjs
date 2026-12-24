'use strict';
const { harness } = require('./support/native.cjs');
const native = { groups: [] };

const portable = ["pi-transport","pi-queries","powmr-pv2","pv-total","qpigs2","pv2-polling","ha-discovery","status-led","modbus-blocks","modbus"];
const groups = [...portable, ...native.groups];

async function runGroup(group) {
  if (group === 'modbus') return require('./modbus/run.cjs').runTests();
  if (group === 'modbus-blocks') return require('./run_modbus_blocks.cjs').runTests();
  if (group === 'status-led') return require('./run_status_led.cjs').runTests();
  if (group === 'ha-discovery') return require('./run_ha_discovery.cjs').runTests();
  if (group === 'pi-queries') {
    const script = require.resolve('./run_pi_queries.cjs');
    delete require.cache[script];
    return require(script);
  }
  if (native.groups.includes(group)) return native.runGroup(group);
  if (group === 'pv2-polling') return require('./run_pv2_polling.cjs').runTests();
  if (group === 'qpigs2') return require('./run_qpigs2.cjs').runTests();
  if (group === 'pv-total') {
    delete require.cache[require.resolve('./test_pv_total.cjs')];
    return require('./test_pv_total.cjs');
  }
  const file = { 'pi-transport': 'test_pi_serial.cpp', 'powmr-pv2': 'test_powmr_pv2.cpp' }[group];
  if (!file) throw Error('Unknown host test group: ' + group);
  const h = harness(group);
  try {
    h.run(h.compile('tests/host/' + file, [], { mocked: false }), []);
  } finally {
    h.cleanup();
  }
}

async function main(args = []) {
  if (args.length > 1 && ['--list', 'all', 'portable'].includes(args[0]))
    throw Error('Use ' + args[0] + ' alone');
  if (args[0] === '--list') return console.log(groups.join('\n'));
  const selected = args.length === 0 || args[0] === 'all' ? groups : args[0] === 'portable' ? portable : args;
  for (const group of selected) if (!groups.includes(group)) throw Error('Unknown host test group: ' + group);
  for (const group of selected) {
    console.log('\nRunning ' + group);
    await runGroup(group);
  }
  console.log('\nPassed ' + selected.length + ' host test groups.');
}

module.exports = { groups, portable, runGroup, main };
if (require.main === module) main(process.argv.slice(2)).catch(error => { console.error(error); process.exitCode = 1; });
