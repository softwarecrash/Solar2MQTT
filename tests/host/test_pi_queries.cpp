#include <ArduinoJson.h>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "descriptors.h"
#include "PI_Serial/PiReplyReader.h"
#include "PI_Serial/SerialSettingsGuard.h"

class String
{
public:
    String(const char *input = "") : value(input) {}
    explicit String(const std::string &input) : value(input) {}
    bool operator==(const char *other) const { return value == other; }
    bool startsWith(const char *prefix) const { return value.rfind(prefix, 0) == 0; }
    bool isEmpty() const { return value.empty(); }
    size_t length() const { return value.size(); }
    const char *c_str() const { return value.c_str(); }
    void toCharArray(char *output, size_t capacity) const
    {
        output[value.copy(output, capacity - 1)] = '\0';
    }
    String substring(size_t start) const { return String(value.substr(start)); }
    void trim()
    {
        const auto first = value.find_first_not_of(" \t\r\n");
        value = first == std::string::npos ? "" : value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
    }

private:
    std::string value;
};

using SemaphoreHandle_t = std::mutex *;
constexpr unsigned long portMAX_DELAY = 0;
void xSemaphoreTake(SemaphoreHandle_t mutex, unsigned long) { mutex->lock(); }
void xSemaphoreGive(SemaphoreHandle_t mutex) { mutex->unlock(); }
void writeLog(const char *, ...) {}

#include "pi_query_helpers.h"

static unsigned long now = 1;
unsigned long millis() { return now; }
JsonDocument device;
JsonObject staticData, liveData;

enum response_type_t { READ_FAIL, READ_OK };
struct modbus_register_t {};
struct modbus_register_info_t { const modbus_register_t *registers = nullptr; };
struct ModbusCom
{
    response_type_t response = READ_FAIL;
    bool passCompleted = false;
    unsigned reads = 0;

    response_type_t parseModbusToJson(modbus_register_info_t &) { ++reads; return response; }
    bool isAllRegistersRead(const modbus_register_info_t &) const { return passCompleted; }
};
struct ModbusDevice
{
    protocol_type_t protocol = MODBUS_POWMR;
    protocol_type_t getProtocol() const { return protocol; }
    const modbus_register_t *getStaticRegisters() const { return nullptr; }
};
struct SMG : ModbusDevice
{
    void selectRegisterProfile(ModbusCom &) { assert(false && "SMG profile selection in the PI test"); }
};
struct PowMr : ModbusDevice
{
    void pollPv2(ModbusCom &, JsonObject) {}
};
struct MODBUS
{
    #include "powmr_live_pass.h"

    static constexpr uint8_t MAX_CONNECTION_ATTEMPTS = 10;
    static constexpr unsigned long kCommandDelayMs = 200;
    unsigned long previousTime = 0;
    int connectionCounter = 0;
    bool requestStaticData = true;
    bool connection = false;
    bool _retrySmgRegisterProfile = false;
    bool _powmrDumpRunning = false, _powmrLivePassHasData = false;
    PowMrLivePass _powmrLivePass = PowMrLivePass::None;
    ModbusDevice *device = nullptr;
    ModbusCom _mCom;
    modbus_register_info_t static_info, live_info;
    std::function<void()> requestCallback;

    void loop();
    void restartStaticRead() { assert(false && "SMG static reload in the PI test"); }
    void stepPowmrHunt() {}
    void capturePowmrSocSample() {}
    String requestData(const String &) { return "MODBUS"; }
};

constexpr uint32_t SERIAL_8N1 = 0;
struct HardwareSerial
{
    uint32_t baud = 9600, timeout = 75;
    uint32_t baudRate() const { return baud; }
    uint32_t getTimeout() const { return timeout; }
    void begin(uint32_t rate, uint32_t, int8_t, int8_t) { baud = rate; }
    void setTimeout(uint32_t value) { timeout = value; }
};
struct { int dirPin = 18; } g_inverterHardwareConfig;

class PI_Serial
{
public:
    protocol_type_t protocol = PI30;
    std::atomic_bool suspendSerial{false};
    unsigned long delayTime = 100, nextDetectAt = 0, previousTime = 0, lastSuccessfulDynamicCycleAt = 0;
    unsigned requestCounter = 0, connectionCounter = 0;
    bool requestStaticData = true, connection = false, cycleHadSuccessfulReply = false, cycleBackupActive = false;
    bool customQuerySlot = false, lastCustomCommandWasQuery = false;
    bool powMrPiFlagRefreshRequested = false, powMrPiEqualizationRefreshRequested = false;
    enum class PowMrPiBusState { Pending, Unsupported, Supported };
    PowMrPiBusState powMrPiBusState = PowMrPiBusState::Pending;
    uint8_t powMrPiBusProbeFailures = 0;
    uint32_t lastPowMrPiBusQueryAt = 0;
    protocol_type_t forcedProtocol = NoD;
    unsigned serialIntfBaud = 9600;
    int8_t _rxPin = 19, _txPin = 23;
    HardwareSerial serial;
    HardwareSerial *my_serialIntf = &serial;
    const char *startChar = "#", *delimiter = ",";
    String customCommandBuffer;
    std::mutex commandMutex;
    SemaphoreHandle_t customCommandMutex = &commandMutex;
    struct { struct { String commandAnswer, qpigs; } raw; } get;
    JsonDocument cycleLiveBackup, cycleStaticBackup;
    std::function<void()> requestCallback;
    std::function<void()> onInquiry;
    MODBUS modbusStub;
    MODBUS *modbus = &modbusStub;
    PowMr powMr;
    String qpigsReply;
    std::vector<std::string> commands;
    bool failStatic = false, failDynamic = false;
    unsigned staticPolls = 0, livePolls = 0, hybridPolls = 0;

    void autoDetect() {}
    void refineProtocol() {}
    void logStaticSummary() {}
    void logDynamicSummary() {}
    void beginSerial(unsigned int baud)
    {
        serialIntfBaud = baud;
        serial.setTimeout(PiReplyReader::firstByteTimeoutMs(baud));
        serial.begin(baud, SERIAL_8N1, _rxPin, _txPin);
    }
    bool pollPowMrPiSupplement() { ++hybridPolls; return true; }
    bool requestUnsupportedPiStatic() { return true; }
    bool requestUnsupportedPiDynamic() { return true; }
    bool PIXX_QPIRI()
    {
        if (!requestStaticData)
            return dynamicReply();
        ++staticPolls;
        staticData["rating"] = 4000;
        cycleHadSuccessfulReply = !failStatic;
        return !failStatic;
    }
    bool PIXX_QMN() { return true; }
    bool PIXX_QPI() { return true; }
    bool PIXX_QFLAG() { return true; }
    bool PIXX_QPIGS() { return dynamicReply(); }
    bool PIXX_QPIGS2() { return true; }
    bool PIXX_QMOD() { return true; }
    bool PIXX_Q1() { return true; }
    bool PIXX_QEX() { return true; }
    bool PIXX_QPIWS() { return true; }
    bool dynamicReply()
    {
        liveData["reading"] = ++livePolls;
        cycleHadSuccessfulReply = !failDynamic;
        return !failDynamic;
    }
    String requestData(const String &command, int txEnablePin = -1)
    {
        commands.emplace_back(command.c_str());
        if (protocol == MODBUS_POWMR && command == "QPIGS")
        {
            assert(serial.baudRate() == 2400 && serialIntfBaud == 2400);
            assert(serial.getTimeout() == PiReplyReader::firstByteTimeoutMs(2400));
            assert(txEnablePin == g_inverterHardwareConfig.dirPin);
            return qpigsReply;
        }
        if (onInquiry)
            onInquiry();
        return "NAK";
    }
    bool loop();
    bool isModbus();
    bool sendCustomCommand();
    static bool isReadOnlyPiQuery(const String &command);
    String sendCommand(String command);
    void beginCycleBackup();
    void restoreCycleBackup();
    void clearCycleBackup();
    void markSuccessfulDynamicCycle();
    const char *powMrPiBusStatus() const;
    void pollPowMrPiBus();
};

#include "pi_query_methods.h"

static void reset()
{
    now = 1;
    device.clear();
    auto root = device.to<JsonObject>();
    liveData = root["live"].to<JsonObject>();
    staticData = root["static"].to<JsonObject>();
    liveData["reading"] = 0;
    staticData["rating"] = 1;
}

static void tick(PI_Serial &driver, unsigned count = 1)
{
    while (count-- > 0)
    {
        now += 101;
        assert(driver.loop());
    }
}

static void scheduledQueries(protocol_type_t protocol)
{
    reset();
    PI_Serial driver;
    driver.protocol = protocol;
    driver.sendCommand("Q1");
    tick(driver, 4);
    assert(driver.commands.empty() && !driver.requestStaticData);
    tick(driver, 8);
    assert(driver.commands.empty() && driver.connection && driver.lastSuccessfulDynamicCycleAt > 0);

    const auto firstSample = driver.lastSuccessfulDynamicCycleAt;
    const int reading = liveData["reading"];
    driver.onInquiry = [&] { driver.sendCommand("QED20261105"); };
    tick(driver);
    driver.onInquiry = {};
    assert(driver.commands.size() == 1 && driver.commands.back() == "Q1");
    assert(driver.get.raw.commandAnswer == "NAK" && driver.lastSuccessfulDynamicCycleAt == firstSample);
    assert(liveData["reading"] == reading && !driver.requestStaticData);

    tick(driver, 7);
    assert(driver.commands.size() == 1 && driver.cycleBackupActive);
    tick(driver);
    assert(driver.lastSuccessfulDynamicCycleAt > firstSample && driver.commands.size() == 1);
    const auto nextSample = driver.lastSuccessfulDynamicCycleAt;
    tick(driver);
    assert(driver.commands.size() == 2 && driver.commands.back() == "QED20261105");
    assert(driver.lastSuccessfulDynamicCycleAt == nextSample && driver.staticPolls == 1);

    // Unknown, malformed-date and control commands keep the original refresh path.
    for (const char *command : {"QUNKNOWN", "QED2026x105", "QED202611", "POP02"})
    {
        driver.requestStaticData = false;
        driver.sendCommand(command);
        tick(driver);
        assert(driver.commands.back() == command && driver.requestStaticData && driver.requestCounter == 0);
    }
}

static void failedPollingAllowsOneInquiry()
{
    reset();
    PI_Serial driver;
    driver.failStatic = true;
    driver.sendCommand("QPI");
    tick(driver);
    assert(driver.staticPolls == 1 && driver.commands.empty());
    tick(driver);
    assert(driver.commands.size() == 1 && driver.requestStaticData && !driver.connection);
    assert(staticData["rating"] == 1 && driver.lastSuccessfulDynamicCycleAt == 0);

    driver.sendCommand("QVFW4");
    tick(driver);
    assert(driver.staticPolls == 2 && driver.commands.size() == 1);
    tick(driver);
    assert(driver.commands.size() == 2 && driver.commands.back() == "QVFW4");

    driver.failStatic = false;
    tick(driver, 4);
    driver.failDynamic = true;
    driver.sendCommand("QPIGS");
    tick(driver);
    assert(driver.livePolls == 1 && driver.commands.size() == 2 && liveData["reading"] == 0);
    tick(driver);
    assert(driver.commands.size() == 3 && driver.commands.back() == "QPIGS");
    assert(!driver.requestStaticData && !driver.connection && driver.lastSuccessfulDynamicCycleAt == 0);
    driver.failDynamic = false;
    tick(driver, 8);
    assert(driver.connection && driver.lastSuccessfulDynamicCycleAt > 0);
}

static void legacyPaths()
{
    for (auto protocol : {PI15, PI18, MODBUS_POWMR, MODBUS_POWMR_PI})
    {
        reset();
        PI_Serial driver;
        driver.protocol = protocol;
        driver.requestStaticData = false;
        driver.sendCommand("Q1");
        tick(driver);
        assert(driver.requestStaticData && driver.requestCounter == 0);
        assert(driver.get.raw.commandAnswer == (driver.isModbus() ? "MODBUS" : "NAK"));
    }

    reset();
    PI_Serial driver;
    driver.protocol = MODBUS_POWMR_PI;
    driver.sendCommand("powmr pi PEa");
    tick(driver);
    assert(driver.commands.size() == 1 && driver.commands.front() == "PEa");
    assert(driver.protocol == MODBUS_POWMR_PI && driver.serialIntfBaud == 9600 && driver.powMrPiFlagRefreshRequested);
}

// Captured QPIGS payload from the PowMr HVM in issue #21.
static constexpr char kPowMrQpigs[] =
    "000.0 00.0 239.5 50.0 0359 0301 003 422 52.80 000 046 0049 01.5 315.1 00.00 00000 00010110 00 00 00483 010";

static void modbusRead(PI_Serial &driver, response_type_t response, bool completed, unsigned long elapsed = 250)
{
    driver.modbusStub._mCom.response = response;
    driver.modbusStub._mCom.passCompleted = completed;
    now += elapsed;
    assert(driver.loop());
}

static void powMrAutoBusPolling()
{
    reset();
    PI_Serial driver;
    driver.protocol = MODBUS_POWMR;
    driver.modbusStub.device = &driver.powMr;
    driver.qpigsReply = kPowMrQpigs;
    const auto originalTimeout = driver.serial.getTimeout();
    liveData[DESCR_AC_Out_Watt] = 750;
    unsigned callbacks = 0;
    driver.requestCallback = [&] { ++callbacks; };
    driver.modbusStub.requestCallback = driver.requestCallback;

    modbusRead(driver, READ_OK, true); // Static data.
    modbusRead(driver, READ_FAIL, true);
    modbusRead(driver, READ_OK, false);
    assert(callbacks == 2 && driver.commands.empty());
    assert(std::strcmp(driver.powMrPiBusStatus(), "pending") == 0);

    modbusRead(driver, READ_FAIL, true); // The completed pass contained a successful live read.
    assert(callbacks == 3 && driver.commands == std::vector<std::string>{"QPIGS"});
    assert(std::strcmp(driver.powMrPiBusStatus(), "supported") == 0);
    assert(driver.get.raw.qpigs == kPowMrQpigs);
    assert(driver.protocol == MODBUS_POWMR && driver.connection && driver.hybridPolls == 0);
    assert(liveData[DESCR_Inverter_Bus_Voltage] == 422 && liveData[DESCR_Inverter_Bus_Temperature] == 49);
    assert(liveData[DESCR_AC_Out_Watt] == 750 && liveData[DESCR_PV_Input_Power].isNull());
    assert(driver.serial.baudRate() == 9600 && driver.serialIntfBaud == 9600);
    assert(driver.serial.getTimeout() == originalTimeout);

    modbusRead(driver, READ_OK, true, 4999);
    assert(driver.commands.size() == 1);
    driver.qpigsReply =
        "000.0 00.0 239.5 50.0 0359 0301 003 431 52.80 000 046 0560 01.5 315.1 00.00 00000 00010110";
    modbusRead(driver, READ_OK, true);
    assert(driver.commands.size() == 2);
    assert(liveData[DESCR_Inverter_Bus_Voltage] == 431 && liveData[DESCR_Inverter_Bus_Temperature] == 56);

    driver.qpigsReply = "NOA";
    modbusRead(driver, READ_OK, true, 5000);
    assert(driver.commands.size() == 3 && driver.connection);
    assert(std::strcmp(driver.powMrPiBusStatus(), "supported") == 0);
    assert(liveData[DESCR_Inverter_Bus_Voltage].isNull() && liveData[DESCR_Inverter_Bus_Temperature].isNull());
    driver.qpigsReply = kPowMrQpigs;
    modbusRead(driver, READ_OK, true, 5000);
    assert(driver.commands.size() == 4 && liveData[DESCR_Inverter_Bus_Temperature] == 49);

    driver.sendCommand("powmr pi PEa");
    tick(driver);
    assert(driver.commands.size() == 4 && driver.get.raw.commandAnswer == "MODBUS");

    for (unsigned i = 0; i < driver.modbusStub.MAX_CONNECTION_ATTEMPTS; ++i)
        modbusRead(driver, READ_FAIL, true);
    assert(!driver.connection && std::strcmp(driver.powMrPiBusStatus(), "supported") == 0);
    assert(liveData[DESCR_Inverter_Bus_Voltage].isNull() && liveData[DESCR_Inverter_Bus_Temperature].isNull());

    driver.qpigsReply = "NOA";
    for (int i = 0; i < 3; ++i)
        modbusRead(driver, READ_OK, true, 5000);
    assert(driver.connection && std::strcmp(driver.powMrPiBusStatus(), "supported") == 0);
    driver.qpigsReply = kPowMrQpigs;
    modbusRead(driver, READ_OK, true, 5000);
    assert(driver.commands.size() == 8);
    assert(liveData[DESCR_Inverter_Bus_Voltage] == 422 && liveData[DESCR_Inverter_Bus_Temperature] == 49);
}

static void powMrInvalidProbeAndReconnect()
{
    for (const char *reply : {
            "", "NAK", "NOA", "ERCRC",
            "000.0 00.0 239.5 50.0 0359 0301 003 422 52.80 000 046 0049",
            "000.0 00.0 239.5 50.0 0359 0301 003 422 52.80 000 046 invalid 01.5 315.1 00.00 00000 00010110",
            "000.0 00.0 239.5 50.0 0359 0301 003 422V 52.80 000 046 0049 01.5 315.1 00.00 00000 00010110",
           "000.0 00.0 239.5 50.0 0359 0301 003 nan 52.80 000 046 0049 01.5 315.1 00.00 00000 00010110",
           "000.0 00.0 239.5 50.0 0359 0301 003 4e2 52.80 000 046 0049 01.5 315.1 00.00 00000 00010110",
           "000.0 00.0 239.5 50.0 0359 0301 003 422 52.80 000 046 0049 01.5 315.1 00.00 00000 3"})
    {
        reset();
        PI_Serial driver;
        driver.protocol = MODBUS_POWMR;
        driver.modbusStub.device = &driver.powMr;
        driver.modbusStub.requestStaticData = false;
        driver.qpigsReply = reply;
        const unsigned attempts = std::strcmp(reply, "NAK") == 0 ? 1 : 3;
        for (unsigned attempt = 0; attempt < attempts; ++attempt)
            modbusRead(driver, READ_OK, true, 5000);
        assert(driver.commands.size() == attempts && driver.connection);
        assert(std::strcmp(driver.powMrPiBusStatus(), "unsupported") == 0);
        assert(liveData[DESCR_Inverter_Bus_Voltage].isNull() && liveData[DESCR_Inverter_Bus_Temperature].isNull());
        modbusRead(driver, READ_OK, true, 10000);
        assert(driver.commands.size() == attempts && driver.modbusStub._mCom.reads == attempts + 1);

        for (unsigned i = 0; i < driver.modbusStub.MAX_CONNECTION_ATTEMPTS; ++i)
            modbusRead(driver, READ_FAIL, true);
        assert(!driver.connection && std::strcmp(driver.powMrPiBusStatus(), "pending") == 0);

        driver.qpigsReply =
            "000.0 00.0 239.5 50.0 0359 0301 003 000 52.80 000 046 0000 01.5 315.1 00.00 00000 00010110";
        modbusRead(driver, READ_OK, true);
        assert(driver.commands.size() == attempts + 1 && driver.connection);
        assert(std::strcmp(driver.powMrPiBusStatus(), "supported") == 0);
        assert(liveData[DESCR_Inverter_Bus_Voltage] == 0 && liveData[DESCR_Inverter_Bus_Temperature] == 0);
    }
}

static void powMrTransientStartupRecovers()
{
    reset();
    PI_Serial driver;
    driver.protocol = MODBUS_POWMR;
    driver.modbusStub.device = &driver.powMr;
    driver.modbusStub.requestStaticData = false;
    driver.qpigsReply = "NOA";
    modbusRead(driver, READ_OK, true);
    assert(driver.commands.size() == 1 && driver.connection);
    assert(std::strcmp(driver.powMrPiBusStatus(), "pending") == 0);
    modbusRead(driver, READ_OK, true, 4999);
    assert(driver.commands.size() == 1);
    driver.qpigsReply = "ERCRC";
    modbusRead(driver, READ_OK, true);
    assert(driver.commands.size() == 2 && std::strcmp(driver.powMrPiBusStatus(), "pending") == 0);
    driver.qpigsReply = kPowMrQpigs;
    modbusRead(driver, READ_OK, true, 5000);
    assert(driver.commands.size() == 3 && std::strcmp(driver.powMrPiBusStatus(), "supported") == 0);
    assert(liveData[DESCR_Inverter_Bus_Voltage] == 422 && liveData[DESCR_Inverter_Bus_Temperature] == 49);
}

static void powMrManualProtocolSelection()
{
    for (auto protocol : {MODBUS_POWMR, MODBUS_POWMR_PI, MODBUS_DEYE})
    {
        reset();
        PI_Serial driver;
        driver.protocol = protocol;
        driver.forcedProtocol = protocol == MODBUS_DEYE ? NoD : protocol;
        driver.powMr.protocol = protocol == MODBUS_DEYE ? MODBUS_DEYE : MODBUS_POWMR;
        driver.modbusStub.device = &driver.powMr;
        driver.modbusStub.requestStaticData = false;
        modbusRead(driver, READ_OK, true);
        assert(driver.commands.empty() && driver.powMrPiBusStatus() == nullptr);
        assert(driver.hybridPolls == (protocol == MODBUS_POWMR_PI ? 1U : 0U));
    }
}

int main()
{
    for (auto protocol : {PI16, PI30, PI30_UNKNOWN, PI30_MAX, PI30_PIP_GK, PI41, PI30_REVO})
        scheduledQueries(protocol);
    failedPollingAllowsOneInquiry();
    legacyPaths();
    std::puts("PI inquiries: complete cycles, one query per attempt, recovery, queue concurrency and legacy paths passed");
    powMrAutoBusPolling();
    powMrTransientStartupRecovers();
    powMrInvalidProbeAndReconnect();
    powMrManualProtocolSelection();
    std::puts("PowMr AUTO: successful live pass, read-only QPIGS, periodic refresh, invalid replies, reconnect and manual modes passed");
}
