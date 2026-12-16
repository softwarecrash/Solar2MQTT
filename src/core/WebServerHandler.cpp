#include "core/WebServerHandler.h"
#include "core/FirmwareWriter.h"
#include "core/JsonOutput.h"

#include <ArduinoJson.h>
#include <Update.h>
#include <WiFi.h>
#include <new>

#include "core/GitHubOtaUpdater.h"
#include "core/LogSerial.h"
#include "core/MqttHandler.h"
#include "core/SettingsPrefs.h"
#include "core/SolarState.h"
#include "core/WiFiManager.h"
#include "main.h"
#include "solar/SolarInverterService.h"
#include "www.h"

extern Settings _settings;

namespace
{
String s_restoreBody;

void updatePassword(AsyncWebServerRequest *request, const char *name,
                    void (SettingsSetter::*setter)(const String &))
{
    const String clearName = String(name) + "Clear";
    if (request->hasParam(clearName, true) && request->getParam(clearName, true)->value() == "1")
    {
        (_settings.set.*setter)("");
    }
    else if (request->hasParam(name, true) && !request->getParam(name, true)->value().isEmpty())
    {
        (_settings.set.*setter)(request->getParam(name, true)->value());
    }
}

bool validateApPassword(AsyncWebServerRequest *request)
{
    if (request->hasParam("apPassword", true))
    {
        const String &password = request->getParam("apPassword", true)->value();
        const size_t length = password.length();
        if (strlen(password.c_str()) != length || (length != 0 && (length < 8 || length > 63)))
        {
            request->send(400, "application/json", "{\"success\":false,\"message\":\"AP password must contain 8 to 63 characters.\"}");
            return false;
        }
    }
    return true;
}

void copyObjectSection(JsonDocument &target, const char *key, JsonObjectConst source)
{
    JsonObject destination = target[key].to<JsonObject>();
    if (source.isNull())
    {
        return;
    }

    for (JsonPairConst entry : source)
    {
        destination[entry.key()] = entry.value();
    }
}

bool serializeCompleteJson(const JsonDocument &doc, String &output)
{
    output = "";
    const size_t expected = measureJson(doc);
    if (doc.overflowed() || !output.reserve(expected))
        return false;
    JsonStringWriter writer{output};
    const size_t written = serializeJson(doc, writer);
    return written == expected && output.length() == expected;
}

class CheckedJsonResponse final : public AsyncBasicResponse
{
public:
    explicit CheckedJsonResponse(const String &payload)
        : AsyncBasicResponse(200, "application/json", payload.c_str()) {}
    bool complete(size_t expected) const { return _contentLength == expected; }
};

void sendCompleteJson(AsyncWebServerRequest *request, const String &payload)
{
    auto *response = new (std::nothrow) CheckedJsonResponse(payload);
    if (response == nullptr || !response->complete(payload.length()))
    {
        delete response;
        request->send(503, "application/json", "{\"error\":\"Not enough memory for JSON response\"}");
        return;
    }
    request->send(response);
}

namespace NetScanCache
{
uint32_t s_cacheTs = 0;
String s_cacheJson;
constexpr uint32_t kCacheMs = 10000;

bool cacheValid()
{
    if (s_cacheTs == 0 || s_cacheJson.isEmpty())
    {
        return false;
    }

    return (millis() - s_cacheTs) < kCacheMs;
}

void startAsyncScanIfNeeded(bool force)
{
    if (!force && cacheValid())
    {
        return;
    }

    const int scanState = WiFi.scanComplete();
    if (scanState == WIFI_SCAN_RUNNING)
    {
        return;
    }

    if (force)
    {
        if (scanState >= 0)
        {
            WiFi.scanDelete();
        }

        s_cacheJson = "";
        s_cacheTs = 0;
        (void)WiFi.scanNetworks(true, true);
        return;
    }

    if (scanState < 0)
    {
        (void)WiFi.scanNetworks(true, true);
    }
}

void collectIfFinished()
{
    const int count = WiFi.scanComplete();
    if (count == WIFI_SCAN_RUNNING || count < 0)
    {
        return;
    }

    JsonDocument doc;
    JsonArray networks = doc["networks"].to<JsonArray>();

    for (int index = 0; index < count; index++)
    {
        JsonObject entry = networks.add<JsonObject>();
        entry["ssid"] = WiFi.SSID(index);
        entry["rssi"] = WiFi.RSSI(index);
        entry["enc"] = (WiFi.encryptionType(index) != WIFI_AUTH_OPEN);
        entry["bssid"] = WiFi.BSSIDstr(index);
    }

    WiFi.scanDelete();

    s_cacheJson = "";
    serializeJson(doc, s_cacheJson);
    s_cacheTs = millis();
}

const String &json()
{
    return s_cacheJson;
}
} // namespace NetScanCache
}

WebServerHandler *WebServerHandler::s_self = nullptr;

WebServerHandler::WebServerHandler(AsyncWebServer &server,
                                   WiFiManager &wifiManager,
                                   SolarState &state,
                                   SolarInverterService &inverterService,
                                   MqttHandler &mqttHandler,
                                   GitHubOtaUpdater &otaUpdater)
    : _server(server),
      _wifiManager(wifiManager),
      _state(state),
      _inverterService(inverterService),
      _mqttHandler(mqttHandler),
      _otaUpdater(otaUpdater),
      _wsStatus("/ws-status"),
      _mqttConnected(false),
      _inverterConnected(false),
      _statusDirty(true),
      _lastStatusRefreshMs(0),
      _statusPayloadMutex(xSemaphoreCreateMutex())
{
    s_self = this;
}

void WebServerHandler::begin()
{
    registerRoutes();
    setupStatusWebSocket();
    LogSerial.begin(&_server, MONITOR_SPEED, 256);
    _server.begin();
}

void WebServerHandler::loop()
{
    const uint32_t now = millis();
    if (!_statusDirty.load(std::memory_order_relaxed) &&
        (now - _lastStatusRefreshMs) < 1000UL)
    {
        return;
    }

    refreshStatusPayload();
    _lastStatusRefreshMs = now;
    _statusDirty.store(false, std::memory_order_relaxed);
}

void WebServerHandler::notifyStatusBar()
{
    _statusDirty.store(true, std::memory_order_relaxed);
}

bool WebServerHandler::isAuthorized(AsyncWebServerRequest *request)
{
    if (!*_settings.get.webUIuser())
    {
        return true;
    }

    return request->authenticate(_settings.get.webUIuser(), _settings.get.webUIPassword());
}

void WebServerHandler::registerRoutes()
{
    // Cover WebSocket handshakes as well as HTTP routes with current credentials.
    _server.addMiddleware([this](AsyncWebServerRequest *request, ArMiddlewareNext next)
                         {
        if (!isAuthorized(request))
        {
            request->requestAuthentication();
            return;
        }
        next(); });
    auto serveAsset = [this](const char *path, const char *mime, const uint8_t *data, size_t len)
    {
        _server.on(path, HTTP_GET, [this, mime, data, len](AsyncWebServerRequest *request)
                   {
            if (!isAuthorized(request))
            {
                return request->requestAuthentication();
            }
            sendAsset(request, mime, data, len); });
    };

    _server.on("/", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        if (_wifiManager.isInApMode())
        {
            sendAsset(request, wifi_html_gz_mime, wifi_html_gz, wifi_html_gz_len);
            return;
        }

        sendAsset(request, index_html_gz_mime, index_html_gz, index_html_gz_len); });
    serveAsset("/status", index_html_gz_mime, index_html_gz, index_html_gz_len);
    serveAsset("/menu", menu_html_gz_mime, menu_html_gz, menu_html_gz_len);
    serveAsset("/settings", menu_html_gz_mime, menu_html_gz, menu_html_gz_len);
    serveAsset("/wifi", wifi_html_gz_mime, wifi_html_gz, wifi_html_gz_len);
    serveAsset("/wifisetup", wifi_html_gz_mime, wifi_html_gz, wifi_html_gz_len);
    serveAsset("/mqtt", mqtt_html_gz_mime, mqtt_html_gz, mqtt_html_gz_len);
    serveAsset("/mqttsettings", mqtt_html_gz_mime, mqtt_html_gz, mqtt_html_gz_len);
    serveAsset("/device", device_html_gz_mime, device_html_gz, device_html_gz_len);
    serveAsset("/settingsedit", device_html_gz_mime, device_html_gz, device_html_gz_len);
    serveAsset("/devicesettings", device_html_gz_mime, device_html_gz, device_html_gz_len);
    serveAsset("/invertersettings", inverter_html_gz_mime, inverter_html_gz, inverter_html_gz_len);
    serveAsset("/firmware", firmware_html_gz_mime, firmware_html_gz, firmware_html_gz_len);
    serveAsset("/firmwareupdate", firmware_html_gz_mime, firmware_html_gz, firmware_html_gz_len);
    serveAsset("/debug", debug_html_gz_mime, debug_html_gz, debug_html_gz_len);
    serveAsset("/webserial", webserial_html_gz_mime, webserial_html_gz, webserial_html_gz_len);
    serveAsset("/app.js", app_js_gz_mime, app_js_gz, app_js_gz_len);
    serveAsset("/inverter.js", inverter_js_gz_mime, inverter_js_gz, inverter_js_gz_len);
    serveAsset("/style.css", style_css_gz_mime, style_css_gz, style_css_gz_len);
    serveAsset("/backgroundCanvas.js", backgroundCanvas_js_gz_mime, backgroundCanvas_js_gz, backgroundCanvas_js_gz_len);
    serveAsset("/statusbar.js", statusbar_js_gz_mime, statusbar_js_gz, statusbar_js_gz_len);
    serveAsset("/favicon.svg", favicon_svg_gz_mime, favicon_svg_gz, favicon_svg_gz_len);
    serveAsset("/logo.svg", logo_svg_gz_mime, logo_svg_gz, logo_svg_gz_len);
    serveAsset("/solar2mqtt.png", solar2mqtt_png_gz_mime, solar2mqtt_png_gz, solar2mqtt_png_gz_len);

    auto captivePortalRedirect = [this](AsyncWebServerRequest *request)
    {
        if (!_wifiManager.isInApMode())
        {
            request->send(404, "text/plain", "Not found");
            return;
        }

        const String redirectUrl = String("http://") + _wifiManager.ipAddress() + "/";
        request->redirect(redirectUrl);
    };

    const char *const captiveProbePaths[] = {
        "/generate_204",
        "/gen_204",
        "/connecttest.txt",
        "/ncsi.txt",
        "/hotspot-detect.html",
        "/library/test/success.html",
        "/canonical.html",
        "/success.txt",
    };

    for (const char *path : captiveProbePaths)
    {
        _server.on(path, HTTP_GET, captivePortalRedirect);
        _server.on(path, HTTP_HEAD, captivePortalRedirect);
    }

    _server.onNotFound([this, captivePortalRedirect](AsyncWebServerRequest *request)
                       {
        if (_wifiManager.isInApMode())
        {
            captivePortalRedirect(request);
            return;
        }

        request->send(404, "text/plain", "Not found"); });

    _server.on("/api/status", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        String cachedPayload;
        if (!copyLastStatusPayload(cachedPayload))
        {
            request->send(503, "application/json", "{\"error\":\"Not enough memory for status\"}");
            return;
        }
        if (cachedPayload.length() > 0)
        {
            sendCompleteJson(request, cachedPayload);
            return;
        }

        String json;
        {
            JsonDocument doc;
            doc["mqttConnected"] = _mqttConnected;
            doc["inverterConnected"] = _inverterConnected;
            doc["wifiConnected"] = _wifiManager.getConnectionState();
            doc["ethActive"] = _wifiManager.isEthActive();
            doc["apMode"] = _wifiManager.isInApMode();
            doc["ip"] = _wifiManager.ipAddress();
            doc["hostName"] = _wifiManager.hostName();
            doc["protocol"] = _inverterService.protocolName();
            doc["deviceName"] = _settings.get.deviceName();
            if (!serializeCompleteJson(doc, json))
            {
                doc.clear();
                request->send(503, "application/json", "{\"error\":\"Not enough memory for status\"}");
                return;
            }
        }
        sendCompleteJson(request, json); });

    _server.on("/api/data", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        JsonDocument snapshot;
        _state.snapshotTo(snapshot);
        String json;
        serializeJson(snapshot, json);
        request->send(200, "application/json", json); });

    _server.on("/api/settings", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        JsonDocument doc;
        JsonObject network = doc["network"].to<JsonObject>();
        network["deviceName"] = _settings.get.deviceName();
        network["wifiSsid0"] = _settings.get.wifiSsid0();
        network["wifiPassword0Set"] = *_settings.get.wifiPassword0() != 0;
        network["wifiBssid0"] = _settings.get.wifiBssid0();
        network["wifiSsid1"] = _settings.get.wifiSsid1();
        network["wifiPassword1Set"] = *_settings.get.wifiPassword1() != 0;
        network["wifiBssid1"] = _settings.get.wifiBssid1();
        network["wifiBssidLock"] = _settings.get.wifiBssidLock();
        network["staticIP"] = _settings.get.staticIP();
        network["staticGW"] = _settings.get.staticGW();
        network["staticSN"] = _settings.get.staticSN();
        network["staticDNS"] = _settings.get.staticDNS();
        network["webUIuser"] = _settings.get.webUIuser();
        network["webUIPasswordSet"] = *_settings.get.webUIPassword() != 0;
        network["apPasswordSet"] = *_settings.get.apPassword() != 0;
        network["ethEnabled"] = _settings.get.ethEnabled();
        network["lanSupported"] = _wifiManager.hasLanSupport();

        JsonObject mqtt = doc["mqtt"].to<JsonObject>();
        mqtt["host"] = _settings.get.mqttHost();
        mqtt["user"] = _settings.get.mqttUser();
        mqtt["passwordSet"] = *_settings.get.mqttPassword() != 0;
        mqtt["port"] = _settings.get.mqttPort();
        mqtt["topic"] = _settings.get.mqttTopic();
        mqtt["refresh"] = _settings.get.mqttRefresh();
        mqtt["ssl"] = _settings.get.mqttSSL();
        mqtt["jsonMode"] = _settings.get.mqttJson();
        mqtt["ha"] = _settings.get.mqttHAEnabled();
        mqtt["triggerTopic"] = _settings.get.mqttTriggerPath();

        JsonObject device = doc["device"].to<JsonObject>();
        device["uartRx"] = _settings.get.inverterRxPin();
        device["uartTx"] = _settings.get.inverterTxPin();
        device["uartDir"] = _settings.get.inverterDirPin();
        device["protocol"] = _settings.get.inverterProtocol();
        device["ds18b20Pin"] = _settings.get.ds18b20Pin();
        device["statusLedPin"] = _settings.get.statusLedPin();
        device["statusLedBrightness"] = _settings.get.statusLedBrightness();
        device["pollIntervalMs"] = _settings.get.pollIntervalMs();
        device["factoryResetEnabled"] = _settings.get.factoryResetEnabled();

        String json;
        serializeJson(doc, json);
        AsyncWebServerResponse *response = request->beginResponse(200, "application/json", json);
        response->addHeader("Cache-Control", "no-store");
        request->send(response); });

    _server.on("/netconf.json", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        JsonDocument doc;
        doc["deviceName"] = _settings.get.deviceName();
        doc["ssid0"] = _settings.get.wifiSsid0();
        doc["pass0Set"] = *_settings.get.wifiPassword0() != 0;
        doc["bssid0"] = _settings.get.wifiBssid0();
        doc["bssidLock"] = _settings.get.wifiBssidLock();
        doc["ssid1"] = _settings.get.wifiSsid1();
        doc["pass1Set"] = *_settings.get.wifiPassword1() != 0;
        doc["bssid1"] = _settings.get.wifiBssid1();

        IPAddress ip;
        IPAddress subnet;
        IPAddress gateway;
        IPAddress dns;
        doc["ip"] = (ip.fromString(_settings.get.staticIP()) && ip != IPAddress(0, 0, 0, 0)) ? _settings.get.staticIP() : "";
        doc["subnet"] = (subnet.fromString(_settings.get.staticSN()) && subnet != IPAddress(0, 0, 0, 0)) ? _settings.get.staticSN() : "";
        doc["gateway"] = (gateway.fromString(_settings.get.staticGW()) && gateway != IPAddress(0, 0, 0, 0)) ? _settings.get.staticGW() : "";
        doc["dns"] = (dns.fromString(_settings.get.staticDNS()) && dns != IPAddress(0, 0, 0, 0)) ? _settings.get.staticDNS() : "";

        doc["webUser"] = _settings.get.webUIuser();
        doc["webPassSet"] = *_settings.get.webUIPassword() != 0;
        doc["apPasswordSet"] = *_settings.get.apPassword() != 0;
        doc["lanSupported"] = _wifiManager.hasLanSupport();
        doc["ethEnabled"] = _settings.get.ethEnabled();
        doc["ethActive"] = _wifiManager.isEthActive();

        String json;
        serializeJson(doc, json);
        AsyncWebServerResponse *response = request->beginResponse(200, "application/json", json);
        response->addHeader("Cache-Control", "no-store");
        request->send(response); });

    _server.on("/netlist", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        const bool force = request->hasParam("force");
        NetScanCache::startAsyncScanIfNeeded(force);
        NetScanCache::collectIfFinished();

        const char *emptyPayload = "{\"networks\":[]}";
        AsyncWebServerResponse *response = nullptr;
        if (NetScanCache::cacheValid())
        {
            response = request->beginResponse(200, "application/json", NetScanCache::json());
        }
        else
        {
            response = request->beginResponse(200, "application/json", emptyPayload);
        }

        response->addHeader("Cache-Control", "no-store");
        request->send(response); });

    _server.on("/api/settings/network", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        if (!validateApPassword(request)) return;
        const String oldApPassword = _settings.get.apPassword();
        const String oldDeviceName = _settings.get.deviceName();
        const String oldWifiSsid0 = _settings.get.wifiSsid0();
        const String oldWifiPassword0 = _settings.get.wifiPassword0();
        const String oldWifiBssid0 = _settings.get.wifiBssid0();
        const String oldWifiSsid1 = _settings.get.wifiSsid1();
        const String oldWifiPassword1 = _settings.get.wifiPassword1();
        const String oldWifiBssid1 = _settings.get.wifiBssid1();
        const String oldStaticIp = _settings.get.staticIP();
        const String oldStaticGw = _settings.get.staticGW();
        const String oldStaticSn = _settings.get.staticSN();
        const String oldStaticDns = _settings.get.staticDNS();
        const bool oldBssidLock = _settings.get.wifiBssidLock();
        const bool oldEthEnabled = _settings.get.ethEnabled();

        for (int i = 0; i < request->params(); ++i)
        {
            const AsyncWebParameter *param = request->getParam(i);
            const String &name = param->name();
            const String &value = param->value();

            if (name == "deviceName") _settings.set.deviceName(value);
            else if (name == "wifiSsid0") _settings.set.wifiSsid0(value);
            else if (name == "wifiBssid0") _settings.set.wifiBssid0(value);
            else if (name == "wifiSsid1") _settings.set.wifiSsid1(value);
            else if (name == "wifiBssid1") _settings.set.wifiBssid1(value);
            else if (name == "wifiBssidLock") _settings.set.wifiBssidLock(value.toInt() != 0);
            else if (name == "staticIP") _settings.set.staticIP(value);
            else if (name == "staticGW") _settings.set.staticGW(value);
            else if (name == "staticSN") _settings.set.staticSN(value);
            else if (name == "staticDNS") _settings.set.staticDNS(value);
            else if (name == "webUIuser") _settings.set.webUIuser(value);
            else if (name == "ethEnabled") _settings.set.ethEnabled(value.toInt() != 0);
        }

        updatePassword(request, "wifiPassword0", &SettingsSetter::wifiPassword0);
        updatePassword(request, "wifiPassword1", &SettingsSetter::wifiPassword1);
        updatePassword(request, "webUIPassword", &SettingsSetter::webUIPassword);
        updatePassword(request, "apPassword", &SettingsSetter::apPassword);
        _settings.save();

        const bool networkTransportChanged =
            oldApPassword != String(_settings.get.apPassword()) ||
            oldWifiSsid0 != String(_settings.get.wifiSsid0()) ||
            oldWifiPassword0 != String(_settings.get.wifiPassword0()) ||
            oldWifiBssid0 != String(_settings.get.wifiBssid0()) ||
            oldWifiSsid1 != String(_settings.get.wifiSsid1()) ||
            oldWifiPassword1 != String(_settings.get.wifiPassword1()) ||
            oldWifiBssid1 != String(_settings.get.wifiBssid1()) ||
            oldStaticIp != String(_settings.get.staticIP()) ||
            oldStaticGw != String(_settings.get.staticGW()) ||
            oldStaticSn != String(_settings.get.staticSN()) ||
            oldStaticDns != String(_settings.get.staticDNS()) ||
            oldBssidLock != _settings.get.wifiBssidLock() ||
            oldEthEnabled != _settings.get.ethEnabled();
        const bool deviceNameChanged = oldDeviceName != String(_settings.get.deviceName());

        if (deviceNameChanged && !networkTransportChanged)
        {
            _wifiManager.refreshMdns();
        }

        if (networkTransportChanged)
        {
            g_pendingNetworkReconfigure = true;
            g_networkReconfigureAt = millis() + 50;
        }

        _mqttHandler.triggerFullStatePublish();
        if (_settings.get.mqttHAEnabled())
        {
            _mqttHandler.triggerHaDiscovery();
        }
        notifyStatusBar();

        JsonDocument response;
        response["success"] = true;
        response["restartRequired"] = false;
        response["connectionMayChange"] = networkTransportChanged;
        response["hostName"] = _wifiManager.hostName();
        response["statusPath"] = "/status";
        response["statusUrlHint"] = String("http://") + _wifiManager.hostName() + ".local/status";
        response["statusUrlIpHint"] = "";
        if (*_settings.get.staticIP())
        {
            response["statusUrlIpHint"] = String("http://") + _settings.get.staticIP() + "/status";
        }
        response["message"] = networkTransportChanged
                                  ? "Network settings saved. Connection is being reconfigured."
                                  : "Settings saved.";
        String json;
        serializeJson(response, json);
        request->send(200, "application/json", json); });

    _server.on("/submitConfig", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        const bool wasApMode = _wifiManager.isInApMode();
        if (!validateApPassword(request)) return;
        const String oldApPassword = _settings.get.apPassword();
        const String oldDeviceName = _settings.get.deviceName();
        const String oldWifiSsid0 = _settings.get.wifiSsid0();
        const String oldWifiPassword0 = _settings.get.wifiPassword0();
        const String oldWifiBssid0 = _settings.get.wifiBssid0();
        const String oldWifiSsid1 = _settings.get.wifiSsid1();
        const String oldWifiPassword1 = _settings.get.wifiPassword1();
        const String oldWifiBssid1 = _settings.get.wifiBssid1();
        const String oldStaticIp = _settings.get.staticIP();
        const String oldStaticGw = _settings.get.staticGW();
        const String oldStaticSn = _settings.get.staticSN();
        const String oldStaticDns = _settings.get.staticDNS();
        const bool oldBssidLock = _settings.get.wifiBssidLock();
        const bool oldEthEnabled = _settings.get.ethEnabled();

        for (int i = 0; i < request->params(); ++i)
        {
            const AsyncWebParameter *param = request->getParam(i);
            const String &name = param->name();
            const String &value = param->value();

            if (name == "devicename") _settings.set.deviceName(value);
            else if (name == "ssid0") _settings.set.wifiSsid0(value);
            else if (name == "bssid0") _settings.set.wifiBssid0(value);
            else if (name == "bssidLock") _settings.set.wifiBssidLock(value.toInt() != 0);
            else if (name == "ssid1") _settings.set.wifiSsid1(value);
            else if (name == "bssid1") _settings.set.wifiBssid1(value);
            else if (name == "ip") _settings.set.staticIP(value);
            else if (name == "subnet") _settings.set.staticSN(value);
            else if (name == "gateway") _settings.set.staticGW(value);
            else if (name == "dns") _settings.set.staticDNS(value);
            else if (name == "webUser") _settings.set.webUIuser(value);
            else if (name == "ethEnabled") _settings.set.ethEnabled(value.toInt() != 0);
        }

        updatePassword(request, "password0", &SettingsSetter::wifiPassword0);
        updatePassword(request, "password1", &SettingsSetter::wifiPassword1);
        updatePassword(request, "webPass", &SettingsSetter::webUIPassword);
        updatePassword(request, "apPassword", &SettingsSetter::apPassword);
        _settings.save();

        const bool networkTransportChanged =
            oldApPassword != String(_settings.get.apPassword()) ||
            oldWifiSsid0 != String(_settings.get.wifiSsid0()) ||
            oldWifiPassword0 != String(_settings.get.wifiPassword0()) ||
            oldWifiBssid0 != String(_settings.get.wifiBssid0()) ||
            oldWifiSsid1 != String(_settings.get.wifiSsid1()) ||
            oldWifiPassword1 != String(_settings.get.wifiPassword1()) ||
            oldWifiBssid1 != String(_settings.get.wifiBssid1()) ||
            oldStaticIp != String(_settings.get.staticIP()) ||
            oldStaticGw != String(_settings.get.staticGW()) ||
            oldStaticSn != String(_settings.get.staticSN()) ||
            oldStaticDns != String(_settings.get.staticDNS()) ||
            oldBssidLock != _settings.get.wifiBssidLock() ||
            oldEthEnabled != _settings.get.ethEnabled();
        const bool deviceNameChanged = oldDeviceName != String(_settings.get.deviceName());
        const bool shouldReconfigureNetwork = wasApMode || networkTransportChanged;

        if (deviceNameChanged && !shouldReconfigureNetwork)
        {
            _wifiManager.refreshMdns();
        }

        if (shouldReconfigureNetwork)
        {
            g_pendingNetworkReconfigure = true;
            g_networkReconfigureAt = millis() + 50;
        }

        _mqttHandler.triggerFullStatePublish();
        if (_settings.get.mqttHAEnabled())
        {
            _mqttHandler.triggerHaDiscovery();
        }
        notifyStatusBar();

        JsonDocument response;
        response["success"] = true;
        response["restartRequired"] = false;
        response["connectionMayChange"] = shouldReconfigureNetwork;
        response["hostName"] = _wifiManager.hostName();
        response["statusPath"] = "/status";
        response["statusUrlHint"] = String("http://") + _wifiManager.hostName() + ".local/status";
        response["statusUrlIpHint"] = "";
        if (*_settings.get.staticIP())
        {
            response["statusUrlIpHint"] = String("http://") + _settings.get.staticIP() + "/status";
        }
        response["message"] = shouldReconfigureNetwork
                                  ? "Network settings saved. Connection is being reconfigured."
                                  : "Settings saved.";
        String json;
        serializeJson(response, json);
        request->send(200, "application/json", json); });

    _server.on("/api/settings/mqtt", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        for (int i = 0; i < request->params(); ++i)
        {
            const AsyncWebParameter *param = request->getParam(i);
            const String &name = param->name();
            const String &value = param->value();

            if (name == "host") _settings.set.mqttHost(value);
            else if (name == "user") _settings.set.mqttUser(value);
            else if (name == "topic") _settings.set.mqttTopic(value);
            else if (name == "triggerTopic") _settings.set.mqttTriggerPath(value);
            else if (name == "port") _settings.set.mqttPort(static_cast<uint16_t>(value.toInt()));
            else if (name == "refresh") _settings.set.mqttRefresh(static_cast<uint16_t>(value.toInt()));
            else if (name == "ssl") _settings.set.mqttSSL(value.toInt() != 0);
            else if (name == "jsonMode") _settings.set.mqttJson(value.toInt() != 0);
            else if (name == "ha") _settings.set.mqttHAEnabled(value.toInt() != 0);
        }

        updatePassword(request, "password", &SettingsSetter::mqttPassword);
        if (_settings.get.mqttJson() && _settings.get.mqttHAEnabled())
        {
            _settings.set.mqttJson(false);
        }

        _settings.save();
        _mqttHandler.reconfigure();
        setMqttConnected(_mqttHandler.isConnected());
        notifyStatusBar();

        JsonDocument response;
        response["success"] = true;
        response["restartRequired"] = false;
        response["message"] = strlen(_settings.get.mqttHost()) > 0
                                  ? "MQTT settings applied. Broker reconnecting."
                                  : "MQTT disabled.";
        String json;
        serializeJson(response, json);
        request->send(200, "application/json", json); });

    _server.on("/api/settings/device", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        for (int i = 0; i < request->params(); ++i)
        {
            const AsyncWebParameter *param = request->getParam(i);
            const String &name = param->name();
            const String &value = param->value();

            if (name == "uartRx") _settings.set.inverterRxPin(value.toInt());
            else if (name == "uartTx") _settings.set.inverterTxPin(value.toInt());
            else if (name == "uartDir") _settings.set.inverterDirPin(value.toInt());
            else if (name == "protocol")
            {
                protocol_type_t selectedProtocol = NoD;
                if (value == "AUTO" ||
                    (protocolFromString(value.c_str(), selectedProtocol) && selectedProtocol != PI30_UNKNOWN))
                {
                    _settings.set.inverterProtocol(value);
                }
            }
            else if (name == "ds18b20Pin") _settings.set.ds18b20Pin(value.toInt());
            else if (name == "statusLedPin") _settings.set.statusLedPin(value.toInt());
            else if (name == "statusLedBrightness") _settings.set.statusLedBrightness(static_cast<uint16_t>(value.toInt()));
            else if (name == "pollIntervalMs") _settings.set.pollIntervalMs(value.toInt());
            else if (name == "factoryResetEnabled") _settings.set.factoryResetEnabled(value.toInt() != 0);
        }

        _settings.save();
        g_pendingInverterReconfigure = true;
        g_inverterReconfigureAt = millis() + 50;

        JsonDocument response;
        response["success"] = true;
        response["restartRequired"] = false;
        response["message"] = "Device settings applied. Inverter transport is being reconfigured.";
        String json;
        serializeJson(response, json);
        request->send(200, "application/json", json); });

    _server.on("/api/command", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        String command;
        if (request->hasParam("command", true))
        {
            command = request->getParam("command", true)->value();
        }
        else if (request->hasParam("command"))
        {
            command = request->getParam("command")->value();
        }

        _inverterService.queueCommand(command);
        request->send(200, "application/json", "{\"success\":true}"); });

    _server.on("/api/mqtt/discovery", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }
        if (!_settings.get.mqttHAEnabled())
        {
            request->send(409, "application/json", "{\"success\":false,\"error\":\"Home Assistant discovery is disabled\"}");
            return;
        }
        _mqttHandler.triggerHaDiscovery();
        request->send(200, "application/json", "{\"success\":true}"); });

    _server.on("/api/reboot", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }
        g_pendingRestart = true;
        g_restartAt = millis() + 500;
        request->send(200, "application/json", "{\"success\":true}"); });

    _server.on("/api/loopback/start", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }
        const bool started = _inverterService.requestLoopback();
        request->send(started ? 200 : 409,
                      "application/json",
                      started ? "{\"success\":true}" : "{\"success\":false}"); });

    /*
    _server.on("/api/loopback/status", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        JsonDocument doc;
        doc["running"] = _inverterService.loopbackRunning();
        doc["done"] = _inverterService.loopbackDone();
        doc["ok"] = _inverterService.loopbackOk();
        doc["message"] = _inverterService.loopbackMessage();
        String json;
        serializeJson(doc, json);
        request->send(200, "application/json", json); });
    */

    _server.on("/api/debug/report", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }
        AsyncResponseStream *response = request->beginResponseStream("text/plain; charset=utf-8");
        response->addHeader("Cache-Control", "no-store");
        response->addHeader("Content-Disposition", "attachment; filename=solar2mqtt-debug.txt");
        _state.writeDebugReport(*response);
        request->send(response); });

    _server.on("/api/settings/backup", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        bool pretty = false;
        if (request->hasParam("pretty"))
        {
            pretty = request->getParam("pretty")->value().toInt() != 0;
        }

        AsyncWebServerResponse *response = request->beginResponse(200, "application/json", _settings.backup(pretty));
        response->addHeader("Cache-Control", "no-store");
        request->send(response); });

    _server.on(
        "/api/settings/restore",
        HTTP_POST,
        [this](AsyncWebServerRequest *request)
        {
            if (!isAuthorized(request))
            {
                return request->requestAuthentication();
            }
        },
        nullptr,
        [this](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total)
        {
            if (!isAuthorized(request))
            {
                request->requestAuthentication();
                return;
            }

            static bool saveAfter = true;

            if (index == 0)
            {
                s_restoreBody = "";
                s_restoreBody.reserve(total);
                saveAfter = true;

                if (request->hasParam("save"))
                {
                    saveAfter = request->getParam("save")->value().toInt() != 0;
                }
            }

            s_restoreBody.concat(reinterpret_cast<const char *>(data), len);
            if (index + len < total)
            {
                return;
            }

            if (!s_restoreBody.length())
            {
                request->send(400, "application/json", "{\"success\":false,\"message\":\"Empty request body\"}");
                return;
            }

            const bool ok = _settings.restore(s_restoreBody, saveAfter);
            if (!ok)
            {
                request->send(400, "application/json", "{\"success\":false,\"message\":\"Failed to parse or restore settings\"}");
                return;
            }

            if (saveAfter)
            {
                g_pendingRestart = true;
                g_restartAt = millis() + 2000;
            }

            request->send(200, "application/json", "{\"success\":true,\"message\":\"Settings restored\"}");
        });

    _server.on("/api/ping", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        JsonDocument doc;
        doc["ok"] = true;
        doc["uptimeMs"] = millis();
        doc["restartPending"] = g_pendingRestart;
        if (g_pendingRestart)
        {
            int32_t remaining = static_cast<int32_t>(g_restartAt) - static_cast<int32_t>(millis());
            if (remaining < 0)
            {
                remaining = 0;
            }
            doc["restartInMs"] = remaining;
        }

        String json;
        serializeJson(doc, json);
        AsyncWebServerResponse *response = request->beginResponse(200, "application/json", json);
        response->addHeader("Cache-Control", "no-store");
        request->send(response); });

    struct ManualUpdateContext
    {
        bool failed;
        bool rejected;
        bool complete;
        size_t bytes;
    };
    auto finishUpdate = [this](AsyncWebServerRequest *request)
    {
        if (!isAuthorized(request))
            return request->requestAuthentication();
        auto *ctx = static_cast<ManualUpdateContext *>(request->_tempObject);
        if (!ctx || ctx->failed || !ctx->complete || ctx->bytes == 0)
        {
            firmwareWriter.cancel(request);
            request->send(ctx && ctx->rejected ? 409 : 500, "application/json", "{\"success\":false}");
            return;
        }
        // Finalize only after the full multipart request has been received, so
        // a second file cannot leave a committed image behind on rejection.
        if (!Update.end(true))
        {
            firmwareWriter.cancel(request);
            request->send(500, "application/json", "{\"success\":false}");
            return;
        }
        firmwareWriter.commit(request);
        g_pendingRestart = true;
        g_restartAt = millis() + 500;
        request->send(200, "application/json", "{\"success\":true}");
    };

    auto uploadUpdate = [this](AsyncWebServerRequest *request, const String &filename,
                               size_t index, uint8_t *data, size_t len, bool final)
    {
        if (!isAuthorized(request)) return;
        auto *ctx = static_cast<ManualUpdateContext *>(request->_tempObject);
        if (index == 0)
        {
            if (ctx)
            {
                ctx->failed = true;
                firmwareWriter.cancel(request);
                return;
            }
            ctx = static_cast<ManualUpdateContext *>(calloc(1, sizeof(ManualUpdateContext)));
            if (!ctx) return;
            request->_tempObject = ctx;
            request->onDisconnect([request]() { firmwareWriter.cancel(request); });
            if (!firmwareWriter.acquire(request))
            {
                ctx->failed = ctx->rejected = true;
                return;
            }
            if (!Update.begin(UPDATE_SIZE_UNKNOWN))
            {
                ctx->failed = true;
                firmwareWriter.cancel(request);
                return;
            }
        }
        if (!ctx || ctx->failed || ctx->complete) return;
        if (len && Update.write(data, len) != len)
        {
            ctx->failed = true;
            firmwareWriter.cancel(request);
            return;
        }
        ctx->bytes += len;
        if (final) ctx->complete = true;
    };

    _server.on("/update_firmware", HTTP_POST, finishUpdate, uploadUpdate);
    _server.on("/update", HTTP_POST, finishUpdate, uploadUpdate);

    _server.on("/ota/status", HTTP_GET, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        const String json = _otaUpdater.statusJson();
        AsyncWebServerResponse *response = request->beginResponse(200, "application/json", json);
        response->addHeader("Cache-Control", "no-store");
        request->send(response); });

    _server.on("/ota/check", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        _otaUpdater.requestCheck();
        const String json = _otaUpdater.statusJson();
        AsyncWebServerResponse *response = request->beginResponse(200, "application/json", json);
        response->addHeader("Cache-Control", "no-store");
        request->send(response); });

    _server.on("/ota/update", HTTP_POST, [this](AsyncWebServerRequest *request)
               {
        if (!isAuthorized(request))
        {
            return request->requestAuthentication();
        }

        _otaUpdater.startUpdate();
        const String json = _otaUpdater.statusJson();
        AsyncWebServerResponse *response = request->beginResponse(200, "application/json", json);
        response->addHeader("Cache-Control", "no-store");
        request->send(response); });
}

void WebServerHandler::setupStatusWebSocket()
{
    _wsStatus.onEvent([this](AsyncWebSocket *, AsyncWebSocketClient *client, AwsEventType type, void *, uint8_t *, size_t)
                      {
        if (type == WS_EVT_CONNECT)
        {
            GitHubOtaUpdater::StatusGuard guard(_otaUpdater);
            if (!guard)
                return;
            String payload;
            if (copyLastStatusPayload(payload) && payload.length() > 0)
            {
                client->text(payload);
            }
        } });

    _server.addHandler(&_wsStatus);
}

bool WebServerHandler::buildStatusJson(JsonDocument &doc)
{
    JsonDocument snapshot;
    _state.snapshotTo(snapshot);
    if (snapshot.overflowed())
        return false;

    const bool snapshotMqttConnected =
        snapshot["Status"]["mqttConnected"].is<bool>() ? snapshot["Status"]["mqttConnected"].as<bool>() :
        (snapshot["EspData"]["MQTTStatus"].is<bool>() ? snapshot["EspData"]["MQTTStatus"].as<bool>() : _mqttConnected);
    const bool snapshotInverterConnected =
        snapshot["Status"]["inverterConnected"].is<bool>() ? snapshot["Status"]["inverterConnected"].as<bool>() :
        (snapshot["EspData"]["Inverter_Connected"].is<bool>() ? snapshot["EspData"]["Inverter_Connected"].as<bool>() : _inverterConnected);

    const bool wifiConnected = _wifiManager.getConnectionState();
    const bool ethActive = _wifiManager.isEthActive();
    const bool apMode = _wifiManager.isInApMode();
    const int wifiRssi = _wifiManager.rssi();
    const String ip = _wifiManager.ipAddress();
    const char *networkType = ethActive ? "ethernet" : (apMode ? "ap" : (wifiConnected ? "wifi" : "offline"));

    doc["mqttConnected"] = snapshotMqttConnected;
    doc["inverterConnected"] = snapshotInverterConnected;
    doc["wifiConnected"] = wifiConnected;
    doc["ethActive"] = ethActive;
    doc["apMode"] = apMode;
    doc["ip"] = ip;
    doc["hostName"] = _wifiManager.hostName();
    doc["networkType"] = networkType;
    doc["protocol"] = _inverterService.protocolName();
    const JsonVariantConst busStatus = snapshot["Status"]["powMrPiBus"];
    if (!busStatus.isNull())
    {
        doc["powMrPiBus"] = busStatus;
    }
    doc["simulation"] = _inverterService.simulationEnabled();
    doc["simulationProtocol"] = _inverterService.simulationEnabled() ? "PI30" : "";
    doc["deviceName"] = snapshot["EspData"]["Device_name"];
    doc["fw"] = snapshot["EspData"]["sw_version"];
    doc["buildVariant"] = BUILD_VARIANT;
    doc["build"] = BUILD_VARIANT;
    doc["wifi"]["connected"] = wifiConnected;
    doc["wifi"]["apMode"] = apMode;
    doc["wifi"]["rssi"] = wifiRssi;
    doc["wifi"]["ethActive"] = ethActive;
    doc["wifi"]["type"] = networkType;
    doc["mqtt"] = snapshotMqttConnected;
    doc["inverter"] = snapshotInverterConnected;
    doc["service"]["apMode"] = apMode;
    doc["service"]["loopbackRunning"] = _inverterService.loopbackRunning();
    doc["service"]["loopbackOk"] = _inverterService.loopbackOk();
    doc["service"]["simulationEnabled"] = _inverterService.simulationEnabled();
    doc["loopback"]["running"] = _inverterService.loopbackRunning();
    doc["loopback"]["done"] = _inverterService.loopbackDone();
    doc["loopback"]["ok"] = _inverterService.loopbackOk();
    doc["loopback"]["message"] = _inverterService.loopbackMessage();
    copyObjectSection(doc, "EspData", snapshot["EspData"].as<JsonObjectConst>());
    copyObjectSection(doc, "DeviceData", snapshot["DeviceData"].as<JsonObjectConst>());
    copyObjectSection(doc, "LiveData", snapshot["LiveData"].as<JsonObjectConst>());
    return !doc.overflowed();
}

void WebServerHandler::refreshStatusPayload()
{
    GitHubOtaUpdater::StatusGuard guard(_otaUpdater);
    if (!guard)
        return;
    String payload;
    {
        JsonDocument doc;
        if (!buildStatusJson(doc) || !serializeCompleteJson(doc, payload))
            return;
    }
    setLastStatusPayload(payload);
    if (_wsStatus.count() > 0 && _wsStatus.availableForWriteAll())
        _wsStatus.textAll(payload);
}

bool WebServerHandler::copyLastStatusPayload(String &payload)
{
    if (_statusPayloadMutex == nullptr)
    {
        const size_t expected = _lastStatusPayload.length();
        payload = _lastStatusPayload;
        return payload.length() == expected;
    }

    if (xSemaphoreTake(_statusPayloadMutex, portMAX_DELAY) != pdTRUE)
        return false;
    const size_t expected = _lastStatusPayload.length();
    payload = _lastStatusPayload;
    const bool complete = payload.length() == expected;
    xSemaphoreGive(_statusPayloadMutex);
    return complete;
}

void WebServerHandler::setLastStatusPayload(const String &payload)
{
    if (_statusPayloadMutex == nullptr)
    {
        if (_lastStatusPayload.reserve(payload.length()))
            _lastStatusPayload = payload;
        return;
    }

    if (xSemaphoreTake(_statusPayloadMutex, portMAX_DELAY) == pdTRUE)
    {
        if (_lastStatusPayload.reserve(payload.length()))
            _lastStatusPayload = payload;
        xSemaphoreGive(_statusPayloadMutex);
    }
}

void WebServerHandler::sendAsset(AsyncWebServerRequest *request, const char *mime, const uint8_t *data, size_t len)
{
    AsyncWebServerResponse *response = request->beginResponse(200, mime, data, len);
    response->addHeader("Content-Encoding", "gzip");
    response->addHeader("Cache-Control", "no-store");
    request->send(response);
}
