#include <Arduino.h>
#include <cassert>
#include <limits>
#include <vector>
#include "solar/HaDiscoveryCatalog.h"

uint32_t testNow = 10000;
FakeEsp ESP;
uint32_t esp_random() { static uint32_t n = 0; return ++n; }
struct OtaMock {
    int checks = 0, installs = 0;
    bool busy = false;
    const char *state = "idle";
    const char *error = "";
    bool available = false;
    unsigned progress = 0;
    bool requestCheck() { ++checks; return true; }
    bool startUpdate() { if (busy) return false; ++installs; busy = true; state = "downloading"; return true; }
    bool isBusy() const { return busy; }
    void statusTo(JsonDocument &doc) const {
        doc.clear();
        doc["state"] = state;
        doc["current"] = "2.0.6";
        doc["latest"] = available ? "2.0.7" : "";
        doc["asset"] = available ? "firmware.bin.ota" : "";
        doc["releaseUrl"] = "https://github.com/softwarecrash/Solar2MQTT/releases/tag/V2.0.7";
        doc["bytesTotal"] = 100;
        doc["progress"] = progress;
        if (*error) doc["error"] = error;
    }
};
struct SettingsMock {
    bool enabled = false;
    bool json = false;
    bool mqttHAEnabled() const { return enabled; }
    bool mqttJson() const { return json; }
    const char *mqttUser() const { return ""; }
    const char *mqttPassword() const { return ""; }
    const char *mqttTriggerPath() const { return ""; }
} settings;
struct { SettingsMock &get = settings; } _settings;
// The MAC is only used for the MQTT client ID in the reconnect path.
#define ESP testEsp
struct { uint64_t getEfuseMac() const { return 123; } } testEsp;
void writeLog(const char *, ...) {}
String getHaDeviceId() { return "test-device"; }
void populateDeviceInfo(JsonDocument &, JsonDocument &) {}
void populateEqualizationDeviceInfo(JsonDocument &, JsonDocument &) {}
struct PubSubClient {
    struct Message { String topic, payload; bool retained; };
    bool online = false;
    std::vector<Message> messages;
    std::vector<String> subscribed;
    bool publishOk = true;
    int subscriptions = 0;
    bool connected() const { return online; }
    template<class... Args> bool connect(Args...) { online = true; return true; }
    bool publish(const char *topic, const char *payload, bool retained) {
        if (!publishOk) return false;
        messages.push_back({topic, payload, retained}); return true;
    }
    bool subscribe(const char *topic) {
        subscribed.push_back(topic);
        if (String(topic).startsWith("homeassistant/")) ++subscriptions;
        return true;
    }
    void unsubscribe(const char *) { --subscriptions; }
    void loop() {}
    void disconnect() { online = false; }
};
bool parseOwnHaDiscoveryTopic(const String &topic, const String &, String &, String &) {
    return topic.startsWith("homeassistant/");
}
struct State {
    JsonDocument doc;
    void snapshotTo(JsonDocument &out) { out.set(doc); }
};
struct EnergyBacklog {
    enum class ReplayResult { InProgress, Complete, Failed };
    void updateBatteryEnergy(State &, bool, unsigned long) {}
    void captureIfNeeded(State &, bool, unsigned long) {}
    void cancelReplay() {}
    bool startReplay() { return false; }
    ReplayResult replayBatch(PubSubClient &, const String &, int) { return ReplayResult::Complete; }
};
struct MqttHandler {
    PubSubClient _mqtt;
    State _state;
    struct {
        void queueCommand(const String &) {}
        bool isConnected() const { return true; }
        bool hasCommandAnswer() const { return false; }
        String consumeCommandAnswer() { return ""; }
    } _inverterService;
    struct { bool getConnectionState() const { return true; } } _wifiManager;
    EnergyBacklog _energyBacklog;
    OtaMock _otaUpdater;
    String _firmwareInstallPayload, _lastFirmwareState;
    uint32_t _nextFirmwareCheckAt = 30000, _lastFirmwarePublish = 0, _lastFirmwareStateSent = 0;
    bool _pendingFirmwareInstall = false;
    uint32_t publishInterval = 0;
    unsigned long _lastAlivePublish = testNow;
    bool _configured = true, _lastConnected = false, _replayingEnergyBacklog = false;
    unsigned long _lastReconnectAttempt = 0, _lastStatePublish = 0;
    unsigned long _delayedHaDiscoveryAt = 0, _haDiscoverySweepStartedMs = 0;
    bool _pendingHaDiscovery = false, _forceHaDiscovery = false;
    bool _powMrPiBusDiscoveryDeferred = false;
    bool _powMrPiBusAvailabilityDiscovery[2] = {};
    bool _pendingDelayedHaDiscovery = false, _pendingLegacyDs18Cleanup = false;
    bool _pendingFullPublish = false, _haDiscoverySweepActive = false;
    bool _haDiscoverySweepPowMr = false;
    String _haDiscoverySweepTopic;
    std::vector<String> _haDiscoveryTopics;
    bool ensureConnected();
    void loop();
    void triggerHaDiscovery();
    void publishHaDiscovery(bool);
    void publishHaFirmwareUpdate(JsonDocument &, std::vector<String> &, bool);
    void loopFirmwareUpdate(uint32_t);
    bool hasHaDiscoveryTopic(const String &) const;
    void handleMessage(char *, uint8_t *, unsigned int);
    void startHaDiscoverySweep();
    void stopHaDiscoverySweep();
    bool usesImmediateStatePublishing() const { return statePublishIntervalMs() == 0; }
    String baseTopic() const { return "solar/test"; }
    void setupSubscriptions();
    void publishAlive() { _mqtt.publish("solar/test/Alive", "true", true); }
    void triggerFullStatePublish() { _pendingFullPublish = true; }
    uint32_t statePublishIntervalMs() const { return publishInterval; }
    void publishPowMrPiBusAvailability(bool available);
    void publishState();
    void publishSensorImmediate(uint8_t, float);
    void publishFlatState(JsonDocument &);
    void publishObjectSection(const char *, JsonObjectConst);
    void publishJsonState(JsonDocument &) {}
    void publishRawState(JsonObjectConst) {}
    void publishHaSection(JsonDocument &, const char *section, JsonObjectConst values,
                          const HaEntityDescriptor *, size_t,
                          std::vector<String> &topics, bool);
    void publishHaEspInternalTemperature(JsonDocument &, JsonObjectConst, std::vector<String> &, bool) {}
    void publishHaDs18b20(JsonDocument &, JsonObjectConst, std::vector<String> &, bool) {}
    void publishHaPowMrSettings(JsonDocument &, JsonObjectConst, std::vector<String> &, bool) {}
};
#include "ha_production.h"

size_t haMessages(const MqttHandler &handler, bool empty) {
    size_t count = 0;
    for (const auto &m : handler._mqtt.messages)
        if (m.topic.startsWith("homeassistant/") && m.payload.isEmpty() == empty) ++count;
    return count;
}
void assertSilent(const MqttHandler &handler) {
    assert(haMessages(handler, true) == 0);
    assert(haMessages(handler, false) == 0);
}

bool publishedDiscovery(const MqttHandler &handler, const String &topic, bool empty)
{
    for (const auto &message : handler._mqtt.messages)
    {
        if (message.topic == topic && message.retained && message.payload.isEmpty() == empty)
            return true;
    }
    return false;
}

const PubSubClient::Message *lastRetainedMessage(const MqttHandler &handler, const String &topic)
{
    for (auto it = handler._mqtt.messages.rbegin(); it != handler._mqtt.messages.rend(); ++it)
    {
        if (it->topic == topic && it->retained)
            return &*it;
    }
    return nullptr;
}

const PubSubClient::Message *lastTelemetryMessage(const MqttHandler &handler, const String &topic)
{
    for (auto it = handler._mqtt.messages.rbegin(); it != handler._mqtt.messages.rend(); ++it)
    {
        if (it->topic == topic && !it->retained)
            return &*it;
    }
    return nullptr;
}

JsonDocument readSensorConfig(const MqttHandler &handler, const char *key)
{
    const String topic = buildDiscoveryTopic(getHaDeviceId(), "sensor", key);
    const auto *message = lastRetainedMessage(handler, topic);
    assert(message && !message->payload.isEmpty());
    JsonDocument config;
    assert(!deserializeJson(config, message->payload.c_str()));
    return config;
}

void assertBusConfig(const MqttHandler &handler, const char *key, const char *unit, bool autoMode = true)
{
    const JsonDocument config = readSensorConfig(handler, key);
    assert(config["state_topic"] == (String("solar/test/LiveData/") + key).c_str());
    assert(config["unique_id"] == (String("test-device.LiveData.") + key).c_str());
    assert(config["unit_of_measurement"] == unit);
    if (!autoMode)
    {
        assert(config["availability"].isNull());
        assert(config["availability_topic"] == "solar/test/Alive");
        return;
    }

    assert(config["availability_topic"].isNull() && config["availability_mode"] == "all");
    const JsonArrayConst availability = config["availability"].as<JsonArrayConst>();
    assert(availability.size() == 2);
    assert(availability[0]["topic"] == "solar/test/Alive");
    assert(availability[1]["topic"] == "solar/test/Availability/PowMrPiBus");
    for (JsonObjectConst source : availability)
    {
        assert(source["payload_available"] == "true");
        assert(source["payload_not_available"] == "false");
    }
}

void powMrBusDiscovery()
{
    MqttHandler handler;
    settings.enabled = true;
    auto status = handler._state.doc["Status"].to<JsonObject>();
    status["protocol"] = "MODBUS_POWMR";
    status["powMrPiBus"] = "pending";
    const String voltage = buildDiscoveryTopic(getHaDeviceId(), "sensor", DESCR_Inverter_Bus_Voltage);
    const String temperature = buildDiscoveryTopic(getHaDeviceId(), "sensor", DESCR_Inverter_Bus_Temperature);
    handler._haDiscoveryTopics = {voltage, temperature};
    handler.publishHaDiscovery(true);
    assert(!publishedDiscovery(handler, voltage, true) && !publishedDiscovery(handler, temperature, true));
    assert(handler.hasHaDiscoveryTopic(voltage) && handler.hasHaDiscoveryTopic(temperature));
    assert(publishedDiscovery(handler, buildDiscoveryTopic(getHaDeviceId(), "sensor", DESCR_Battery_Load), true));

    status["powMrPiBus"] = "supported";
    auto live = handler._state.doc["LiveData"].to<JsonObject>();
    live[DESCR_Inverter_Bus_Voltage] = 422;
    live[DESCR_Inverter_Bus_Temperature] = 49;
    handler._mqtt.messages.clear();
    handler.publishHaDiscovery(true);
    assertBusConfig(handler, DESCR_Inverter_Bus_Voltage, "V");
    assertBusConfig(handler, DESCR_Inverter_Bus_Temperature, HA_UNIT_CELSIUS);
    assert(!publishedDiscovery(handler, voltage, true) && !publishedDiscovery(handler, temperature, true));

    live.clear();
    handler._mqtt.messages.clear();
    handler.publishHaDiscovery(true);
    assert(handler.hasHaDiscoveryTopic(voltage) && handler.hasHaDiscoveryTopic(temperature));
    assert(!publishedDiscovery(handler, voltage, true) && !publishedDiscovery(handler, temperature, true));

    // A broker may lose its retained configs while the ESP still remembers them.
    // Both forced discovery passes can finish before the next valid PI reply.
    testNow += 10000;
    handler.publishHaDiscovery(true);
    handler._mqtt.messages.clear();
    live[DESCR_Inverter_Bus_Voltage] = 422;
    live[DESCR_Inverter_Bus_Temperature] = 49;
    handler.publishHaDiscovery(false);
    assertBusConfig(handler, DESCR_Inverter_Bus_Voltage, "V");
    assertBusConfig(handler, DESCR_Inverter_Bus_Temperature, HA_UNIT_CELSIUS);
    handler._mqtt.messages.clear();
    handler.publishHaDiscovery(false);
    assert(haMessages(handler, false) == 0);

    live.clear();
    status["powMrPiBus"] = "unsupported";
    handler._mqtt.messages.clear();
    handler.publishHaDiscovery(false);
    assert(handler._mqtt.messages.empty());
    handler.publishHaDiscovery(true);
    assert(!publishedDiscovery(handler, voltage, true) && !publishedDiscovery(handler, temperature, true));
    assert(handler.hasHaDiscoveryTopic(voltage) && handler.hasHaDiscoveryTopic(temperature));

    status["protocol"] = "NoD";
    status.remove("powMrPiBus");
    handler._mqtt.messages.clear();
    handler.publishHaDiscovery(true);
    assert(!publishedDiscovery(handler, voltage, true) && !publishedDiscovery(handler, temperature, true));
    assert(handler.hasHaDiscoveryTopic(voltage) && handler.hasHaDiscoveryTopic(temperature));

    // Explicit Modbus-only selection follows the existing discovery cleanup.
    status["protocol"] = "MODBUS_POWMR";
    handler._mqtt.messages.clear();
    handler.publishHaDiscovery(true);
    assert(publishedDiscovery(handler, voltage, true) && publishedDiscovery(handler, temperature, true));
    assert(!handler.hasHaDiscoveryTopic(voltage) && !handler.hasHaDiscoveryTopic(temperature));
}

String displayedBusReading(const MqttHandler &handler, const char *key)
{
    const JsonDocument config = readSensorConfig(handler, key);
    assert(config["availability_mode"] == "all");
    for (JsonObjectConst source : config["availability"].as<JsonArrayConst>())
    {
        const auto *availability = lastRetainedMessage(handler, source["topic"].as<const char *>());
        if (!availability || availability->payload != source["payload_available"].as<const char *>())
            return "unavailable";
    }
    const auto *state = lastTelemetryMessage(handler, config["state_topic"].as<const char *>());
    assert(state);
    return state->payload;
}

void powMrBusAvailability()
{
    MqttHandler handler;
    settings.enabled = true;
    settings.json = true; // Home Assistant still receives flat topics in JSON mode.
    JsonObject status = handler._state.doc["Status"].to<JsonObject>();
    status["protocol"] = "MODBUS_POWMR";
    status["powMrPiBus"] = "supported";
    JsonObject live = handler._state.doc["LiveData"].to<JsonObject>();
    live[DESCR_Inverter_Bus_Voltage] = 422;
    live[DESCR_Inverter_Bus_Temperature] = 49;
    live[DESCR_AC_Out_Watt] = 750;
    handler.loop();

    const String piAvailabilityTopic = "solar/test/Availability/PowMrPiBus";
    const String voltageStateTopic = String("solar/test/LiveData/") + DESCR_Inverter_Bus_Voltage;
    const String temperatureStateTopic = String("solar/test/LiveData/") + DESCR_Inverter_Bus_Temperature;
    assertBusConfig(handler, DESCR_Inverter_Bus_Voltage, "V");
    assertBusConfig(handler, DESCR_Inverter_Bus_Temperature, HA_UNIT_CELSIUS);
    assert(readSensorConfig(handler, DESCR_AC_Out_Watt)["availability_topic"] == "solar/test/Alive");
    assert(displayedBusReading(handler, DESCR_Inverter_Bus_Voltage) == "422");
    assert(displayedBusReading(handler, DESCR_Inverter_Bus_Temperature) == "49");

    live.remove(DESCR_Inverter_Bus_Voltage);
    live.remove(DESCR_Inverter_Bus_Temperature);
    live[DESCR_AC_Out_Watt] = 775;
    handler.triggerFullStatePublish();
    handler.loop();
    assert(lastRetainedMessage(handler, piAvailabilityTopic)->payload == "false");
    assert(lastRetainedMessage(handler, "solar/test/Alive")->payload == "true");
    assert(lastTelemetryMessage(handler, String("solar/test/LiveData/") + DESCR_AC_Out_Watt)->payload == "775");
    assert(lastTelemetryMessage(handler, voltageStateTopic)->payload == "422");
    assert(lastTelemetryMessage(handler, temperatureStateTopic)->payload == "49");
    assert(displayedBusReading(handler, DESCR_Inverter_Bus_Voltage) == "unavailable");
    assert(displayedBusReading(handler, DESCR_Inverter_Bus_Temperature) == "unavailable");

    // Home Assistant keeps the configs and its last received values after the ESP reboots.
    MqttHandler restarted;
    restarted._mqtt.messages = handler._mqtt.messages;
    restarted._state.doc.set(handler._state.doc);
    auto restartedStatus = restarted._state.doc["Status"].as<JsonObject>();
    restartedStatus["protocol"] = "NoD";
    restartedStatus.remove("powMrPiBus");
    restarted._mqtt.publish(piAvailabilityTopic.c_str(), "true", true); // Last state before power loss.
    restarted.loop();
    assert(displayedBusReading(restarted, DESCR_Inverter_Bus_Voltage) == "unavailable");
    assert(displayedBusReading(restarted, DESCR_Inverter_Bus_Temperature) == "unavailable");

    restartedStatus["protocol"] = "MODBUS_POWMR";
    restarted._state.doc["Status"]["powMrPiBus"] = "unsupported";
    restarted.triggerHaDiscovery();
    restarted.loop();
    assert(displayedBusReading(restarted, DESCR_Inverter_Bus_Voltage) == "unavailable");
    assert(displayedBusReading(restarted, DESCR_Inverter_Bus_Temperature) == "unavailable");
    assert(lastTelemetryMessage(restarted, voltageStateTopic)->payload == "422");
    assert(lastTelemetryMessage(restarted, temperatureStateTopic)->payload == "49");

    // Reconnect during an outage with periodic publishing enabled. Mask stale
    // availability before announcing the ESP, even before the next state publish.
    handler.publishInterval = 60000;
    handler._mqtt.online = false;
    const size_t reconnectStart = handler._mqtt.messages.size();
    testNow += 6000;
    assert(handler.ensureConnected());
    const auto *reconnectAvailability = lastRetainedMessage(handler, piAvailabilityTopic);
    assert(reconnectAvailability && reconnectAvailability >= handler._mqtt.messages.data() + reconnectStart);
    assert(reconnectAvailability < lastRetainedMessage(handler, "solar/test/Alive"));
    assert(reconnectAvailability->payload == "false");
    handler.loop();

    handler.publishInterval = 0;
    live[DESCR_Inverter_Bus_Voltage] = 431;
    handler.triggerFullStatePublish();
    handler.loop();
    assert(displayedBusReading(handler, DESCR_Inverter_Bus_Voltage) == "unavailable");
    assert(displayedBusReading(handler, DESCR_Inverter_Bus_Temperature) == "unavailable");

    live[DESCR_Inverter_Bus_Temperature] = 0; // Zero is a valid measurement.
    handler.triggerFullStatePublish();
    handler.loop();
    const auto *recovered = lastRetainedMessage(handler, piAvailabilityTopic);
    assert(recovered && recovered->payload == "true");
    assert(lastTelemetryMessage(handler, voltageStateTopic) < recovered);
    assert(lastTelemetryMessage(handler, temperatureStateTopic) < recovered);
    assert(displayedBusReading(handler, DESCR_Inverter_Bus_Voltage) == "431");
    assert(displayedBusReading(handler, DESCR_Inverter_Bus_Temperature) == "0");

    // Switching modes also refreshes already cached configs without a broker reconnect.
    status["protocol"] = "MODBUS_POWMR_PI";
    status.remove("powMrPiBus");
    handler._mqtt.messages.clear();
    handler.triggerFullStatePublish();
    handler.loop();
    assert(!lastRetainedMessage(handler, piAvailabilityTopic));
    assertBusConfig(handler, DESCR_Inverter_Bus_Voltage, "V", false);
    assertBusConfig(handler, DESCR_Inverter_Bus_Temperature, HA_UNIT_CELSIUS, false);
    status["protocol"] = "MODBUS_POWMR";
    status["powMrPiBus"] = "supported";
    handler._mqtt.messages.clear();
    handler.triggerFullStatePublish();
    handler.loop();
    assertBusConfig(handler, DESCR_Inverter_Bus_Voltage, "V");
    assertBusConfig(handler, DESCR_Inverter_Bus_Temperature, HA_UNIT_CELSIUS);

    settings.enabled = false;
    settings.json = false;
    handler._mqtt.messages.clear();
    handler.triggerFullStatePublish();
    handler.loop();
    assert(!lastRetainedMessage(handler, piAvailabilityTopic));
    assert(lastTelemetryMessage(handler, voltageStateTopic)->payload == "431");
}

void telemetryIsNotRetained()
{
    MqttHandler handler;
    settings.enabled = false;
    handler._state.doc["EspData"]["Wifi_RSSI"] = -50;
    handler._state.doc["DeviceData"][DESCR_Device_Model] = "Test inverter";
    handler._state.doc["LiveData"][DESCR_AC_In_Voltage_L1] = 230;
    handler._state.doc["LiveData"][DESCR_Battery_Voltage] = 52;
    JsonDocument snapshot;
    handler._state.snapshotTo(snapshot);
    handler.publishFlatState(snapshot);
    handler._mqtt.online = true;
    handler.publishSensorImmediate(0, 21.5f);
    assert(handler._mqtt.messages.size() == 5);
    for (const auto &message : handler._mqtt.messages)
    {
        assert(!message.retained && !message.payload.isEmpty());
    }
    assert(lastTelemetryMessage(handler, "solar/test/LiveData/DS18B20_0"));
    assert(!lastRetainedMessage(handler, "solar/test/LiveData/AC_In_Voltage_L1"));
}

void firmwareUpdates()
{
    const uint32_t savedNow = testNow;
    MqttHandler handler;
    settings.enabled = false;
    handler.loopFirmwareUpdate(100000);
    assert(handler._otaUpdater.checks == 0 && handler._mqtt.messages.empty());
    settings.enabled = true;
    testNow = 10000;
    assert(handler.ensureConnected());
    bool subscribed = false;
    for (const auto &topic : handler._mqtt.subscribed)
        subscribed = subscribed || topic == "solar/test/Firmware/Install";
    assert(subscribed);
    assert(isApprovedHaDiscoveryKey("update", "Firmware", false));
    assert(isApprovedHaDiscoveryKey("update", "Firmware", true));
    assert(!isApprovedHaDiscoveryKey("update", "Unknown", false));

    JsonDocument snapshot;
    std::vector<String> topics;
    handler.publishHaFirmwareUpdate(snapshot, topics, true);
    const String configTopic = "homeassistant/update/test-device/Firmware/config";
    JsonDocument config;
    assert(!deserializeJson(config, lastRetainedMessage(handler, configTopic)->payload.c_str()));
    assert(config["device_class"] == "firmware" && !config["retain"].as<bool>());
    assert(config["state_topic"] == "solar/test/Firmware/State");
    assert(config["value_template"].as<String>().startsWith("{{ dict(installed_version="));
    assert(config["payload_install"].as<String>() == handler._firmwareInstallPayload);

    handler.loopFirmwareUpdate(29999);
    assert(handler._otaUpdater.checks == 0 && handler._otaUpdater.installs == 0);
    handler.loopFirmwareUpdate(30000);
    assert(handler._otaUpdater.checks == 1 && handler._otaUpdater.installs == 0);
    handler._otaUpdater.available = true;
    handler._otaUpdater.state = "update_available";
    handler.loopFirmwareUpdate(31000);
    const String stateTopic = "solar/test/Firmware/State";
    JsonDocument state;
    assert(!deserializeJson(state, lastTelemetryMessage(handler, stateTopic)->payload.c_str()));
    assert(state["installed_version"] == "2.0.6" && state["latest_version"] == "2.0.7");
    assert(!state["in_progress"].as<bool>() && state["update_percentage"].isNull());
    assert(state["release_url"] == "https://github.com/softwarecrash/Solar2MQTT/releases/tag/V2.0.7");
    assert(!lastRetainedMessage(handler, stateTopic));

    const String staleCommand = handler._firmwareInstallPayload;
    handler._mqtt.online = false;
    testNow += 6000;
    assert(handler.ensureConnected());
    assert(staleCommand != handler._firmwareInstallPayload);
    char commandTopic[] = "solar/test/Firmware/Install";
    auto send = [&](const String &value) {
        handler.handleMessage(commandTopic, reinterpret_cast<uint8_t *>(const_cast<char *>(value.c_str())), value.length());
    };
    send("install");
    send(staleCommand);
    assert(!handler._pendingFirmwareInstall && handler._otaUpdater.installs == 0);
    send(handler._firmwareInstallPayload);
    assert(handler._pendingFirmwareInstall && handler._otaUpdater.installs == 0);
    handler._otaUpdater.progress = 50;
    handler.loopFirmwareUpdate(32000);
    assert(handler._otaUpdater.installs == 1);
    assert(!deserializeJson(state, lastTelemetryMessage(handler, stateTopic)->payload.c_str()));
    assert(state["in_progress"].as<bool>() && state["update_percentage"].as<int>() == 50);
    send(handler._firmwareInstallPayload);
    handler.loopFirmwareUpdate(33000);
    assert(handler._otaUpdater.installs == 1);

    handler._otaUpdater.busy = false;
    handler._otaUpdater.state = "error";
    handler._otaUpdater.error = "Download failed";
    handler._mqtt.publishOk = false;
    const String previous = handler._lastFirmwareState;
    handler.loopFirmwareUpdate(34000);
    assert(handler._lastFirmwareState == previous);
    handler._mqtt.publishOk = true;
    handler.loopFirmwareUpdate(35000);
    assert(!deserializeJson(state, lastTelemetryMessage(handler, stateTopic)->payload.c_str()));
    assert(state["error"] == "Download failed" && !state["in_progress"].as<bool>());
    assert(state["latest_version"] == "2.0.7");
    assert(state["status"] == "error");
    const auto count = handler._mqtt.messages.size();
    handler.loopFirmwareUpdate(64000);
    assert(handler._mqtt.messages.size() == count);
    handler.loopFirmwareUpdate(65000);
    assert(handler._mqtt.messages.size() == count + 1);

    const auto nextCheck = handler._nextFirmwareCheckAt;
    handler._otaUpdater.busy = true;
    handler.loopFirmwareUpdate(nextCheck);
    assert(handler._otaUpdater.checks == 1);
    handler._otaUpdater.busy = false;
    handler.loopFirmwareUpdate(nextCheck + 1);
    assert(handler._otaUpdater.checks == 2 && handler._otaUpdater.installs == 1);
    send(handler._firmwareInstallPayload);
    settings.enabled = false;
    handler.loopFirmwareUpdate(nextCheck + 2);
    send(handler._firmwareInstallPayload);
    assert(!handler._pendingFirmwareInstall && handler._otaUpdater.installs == 1);
    handler._nextFirmwareCheckAt = 100;
    settings.enabled = true;
    handler.loopFirmwareUpdate(0xfffffff0UL);
    assert(handler._otaUpdater.checks == 2);
    handler.loopFirmwareUpdate(100);
    assert(handler._otaUpdater.checks == 3);
    settings.enabled = false;
    testNow = savedNow;
}

int main() {
    firmwareUpdates();
    assert(String(0u) == "0");
    assert(String(255u) == "255");
    const auto maxUnsigned = std::numeric_limits<unsigned int>::max();
    assert(String(maxUnsigned).text == std::to_string(maxUnsigned));
    telemetryIsNotRetained();
    MqttHandler handler;
    handler._state.doc["Status"]["protocol"] = "MODBUS_POWMR";
    handler._state.doc["DeviceData"]["Uncatalogued_Debug"] = 1;
    handler._state.doc["LiveData"]["Uncatalogued_Live"] = 1;
    handler._state.doc["LiveData"][DESCR_Battery_Voltage] = 50;
    // Disabled from first connection: no configs, no empty retained cleanup.
    assert(handler.ensureConnected());
    assert(handler._mqtt.messages.size() == 1); // Normal availability still works.
    assert(handler._mqtt.subscriptions == 0);
    assert(!handler._pendingDelayedHaDiscovery);
    handler.triggerHaDiscovery();
    assert(!handler._pendingHaDiscovery && !handler._forceHaDiscovery);
    handler.publishHaDiscovery(true);
    handler.publishHaDiscovery(false);
    assertSilent(handler);
    // Reconnect with discovery enabled: cleanup and publication still work.
    settings.enabled = true;
    handler._mqtt.online = false;
    testNow += 6000;
    assert(handler.ensureConnected());
    assert(handler._mqtt.subscriptions == 1);
    assert(handler._pendingDelayedHaDiscovery && handler._pendingHaDiscovery);
    handler.publishHaDiscovery(true);
    assert(haMessages(handler, true) > 0);
    assert(haMessages(handler, false) > 0);
    // Disable with queued work and a retained cleanup reply in flight.
    settings.enabled = false;
    handler._mqtt.messages.clear();
    handler.publishHaDiscovery(true);
    handler.publishHaDiscovery(false);
    char topic[] = "homeassistant/sensor/test-device/obsolete/config";
    uint8_t payload[] = {'{', '}'};
    handler.handleMessage(topic, payload, sizeof payload);
    assertSilent(handler);
    handler._pendingFullPublish = true;
    handler.loop();
    assert(!handler._pendingHaDiscovery && !handler._forceHaDiscovery);
    assert(!handler._pendingDelayedHaDiscovery && !handler._haDiscoverySweepActive);
    assertSilent(handler);
    assert(handler._mqtt.subscriptions == 0);
    handler._mqtt.online = false;
    testNow += 6000;
    assert(handler.ensureConnected());
    assertSilent(handler);
    puts("HA discovery: disabled connect/reconnect, manual/queued publish and in-flight cleanup stay silent; enabled cleanup/configs pass.");
    powMrBusDiscovery();
    puts("HA discovery: PowMr bus configs survive failed AUTO probing and are re-sent after broker restart and PI recovery.");
    powMrBusAvailability();
    puts("HA availability: both PowMr AUTO PI sensors become unavailable during an outage, recover with fresh values, and preserve manual hybrid discovery.");
}
