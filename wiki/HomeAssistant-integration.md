# Home Assistant integration

Solar2MQTT supports Home Assistant MQTT discovery. In normal use you do not need to add devices manually in Home Assistant.

## Requirements

1. Working MQTT broker
   Use a different MQTT base topic for each ESP32.
2. Solar2MQTT connected to Wi-Fi
3. MQTT configured in Solar2MQTT
4. Valid inverter or sensor data already visible in the Web UI

## Enable discovery

1. Open `MQTT`
2. Enable `Home Assistant discovery`
3. Save settings
4. Wait for MQTT reconnect

You can also trigger a rediscovery later from the `Debug` page with the `HA Discovery` button.

## What gets added automatically

- Solar inverter values
- Device information values
- ESP internal temperature sensor if supported by the chip
- DS18B20 temperature sensors
- Solar2MQTT firmware update entity

Only values that actually exist on your device are added.

## Firmware updates

With MQTT discovery enabled, the device adds a `Firmware` update entity. It checks
for a stable GitHub release after about 30 seconds of uptime while MQTT is
connected, then every six hours. Installation is always started explicitly from
Home Assistant and uses the same board-specific OTA updater as the Web UI.
Only the ESP32 firmware is updated, never the inverter firmware.

The entity reports installed/available versions, a release-notes link, download progress
and status/error attributes. State is published without retain; discovery and
availability remain retained. The Install payload changes on each MQTT reconnect
so stale retained commands cannot trigger an installation. Automations should use
Home Assistant's update entity, not store or replay the raw MQTT Install payload.
The state is refreshed at least every 30 seconds to recover after a Home Assistant
restart without retaining telemetry.

## MQTT topics

Availability:

- `<MQTT topic>/Alive`

State topics:

- `<MQTT topic>/EspData/ESP_Internal_Temperature`
- `<MQTT topic>/DeviceData/<name>`
- `<MQTT topic>/LiveData/<name>`
- `<MQTT topic>/LiveData/DS18B20_<n>`

Telemetry is published without MQTT retain, including individual EspData, DeviceData and LiveData values, DS18B20 updates, JSON snapshots and replayed energy counters. Home Assistant discovery configs and availability remain retained.

Retained telemetry left by older firmware is not deleted automatically. Remove obsolete retained state topics manually in the MQTT broker; publishing new values without retain does not erase previously retained values.

## JSON mode

JSON mode and Home Assistant discovery can be used together.

When both are enabled:

- the full JSON payload is still published
- the normal MQTT datapoint topics are still published so Home Assistant can create entities

## If entities do not appear

- verify MQTT is connected
- verify the Web UI already shows valid values
- check that the MQTT broker is receiving data from Solar2MQTT
- trigger `HA Discovery` once from the Debug page
