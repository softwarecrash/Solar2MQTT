'use strict';
const {harness} = require('./support/native.cjs');

function runTests() {
  const h = harness('ha-discovery');
  try {
    require('./ota_support/mocks.cjs')(h);
    // Discovery and sensor serialization run against a recording MQTT transport.
    const source = h.read('src/core/MqttHandler.cpp');
    const signatures = [
      'constexpr const char *kPowMrPiBusKeys[]', 'constexpr char kPowMrPiBusAvailabilitySuffix[]',
      'const HaEntityDescriptor *findDescriptor(', 'bool containsTopic(', 'void appendTopicIfMissing(',
      'bool isPowMrProtocolName(', 'bool isPowMrPiHybridProtocolName(',
      'const char *getPowMrPiBusStatus(', 'bool hasPowMrPiBusValues(', 'int findPowMrPiBusKey(',
      'bool isPowMrWritableSettingKey(', 'bool isPowMrParallelOnlyKey(',
      'bool stringEqualsAny(', 'bool isPowMrEqualizationKey(', 'bool isDiscoverableValue(',
      'bool isApprovedHaDiscoveryKey(',
      'String buildDiscoveryTopic(', 'String buildUniqueId(',
      'void purgeHaDiscoveryKey(', 'void purgeHaDiscoveryComponent(',
      'void publishJsonValue(',
      'void MqttHandler::publishSensorImmediate(',
      'bool MqttHandler::ensureConnected()', 'void MqttHandler::triggerHaDiscovery()',
      'void MqttHandler::publishState()', 'void MqttHandler::publishFlatState(',
      'void MqttHandler::publishObjectSection(', 'void MqttHandler::publishPowMrPiBusAvailability(',
      'void MqttHandler::publishHaDiscovery(bool force)',
      'void MqttHandler::publishHaFirmwareUpdate(', 'void MqttHandler::loopFirmwareUpdate(',
      'void MqttHandler::publishHaSection(',
      'bool MqttHandler::hasHaDiscoveryTopic(',
      'void MqttHandler::loop()',
      'void MqttHandler::handleMessage(', 'void MqttHandler::startHaDiscoverySweep()',
      'void MqttHandler::stopHaDiscoverySweep()', 'void MqttHandler::setupSubscriptions()'
    ];
    h.write('ha_production.h', signatures.map(signature => {
      const start = source.indexOf(signature);
      const terminator = signature.startsWith('constexpr ') ? ';' : '\n}';
      const end = source.indexOf(terminator, start);
      if (start < 0 || end < 0) throw Error('Missing production function: ' + signature);
      return source.slice(start, end + terminator.length);
    }).join('\n\n'));
    h.run(h.compile('tests/host/test_ha_discovery.cpp'), []);
  } finally { h.cleanup(); }
}
module.exports = {runTests};
if (require.main === module) runTests();
