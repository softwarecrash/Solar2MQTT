#include <Arduino.h>
#include <cassert>
#include <cmath>
#include <iostream>
#include "modbus/modbus_com.h"
#include "solar/InverterHardware.h"
#include "smg_registers.h"

uint32_t testNow = 0;
std::deque<ModbusReply> replies;
unsigned readCalls = 0;
InverterHardwareConfig g_inverterHardwareConfig{-1, -1, -1};
void writeLog(const char *, ...) {}

static std::vector<uint16_t> liveWords(int16_t current)
{
    std::vector<uint16_t> words(34, 0);
    words[215 - 201] = 265;
    words[216 - 201] = static_cast<uint16_t>(current);
    words[232 - 201] = static_cast<uint16_t>(current);
    return words;
}

static void checkCurrent(JsonObject live, double expected)
{
    assert(std::abs(live[DESCR_Battery_Load].as<double>() - expected) < 0.001);
    assert(std::abs(live[DESCR_Battery_Average_Current].as<double>() - expected) < 0.001);
}

int main()
{
    MODBUS_COM com;
    JsonDocument doc;
    JsonObject live = doc.to<JsonObject>();
    const size_t liveCount = sizeof(registers_live) / sizeof(registers_live[0]) - 2;
    modbus_register_info_t info{&live, registers_live + 2, liveCount, 0};

    // Both current registers change together, including on the next polling pass.
    for (int16_t current : {-56, -70, -378, -28, 0, 42, -350, 0})
    {
        replies.push_back({201, 34, liveWords(current)});
        const auto calls = readCalls;
        const auto now = testNow;
        assert(com.parseModbusToJson(info) == READ_OK);
        assert(com.isAllRegistersRead(info));
        assert(readCalls == calls + 1 && replies.empty());
        assert(testNow == now);
        checkCurrent(live, current / 10.0);
    }

    // Incomplete, oversized and failed replies leave every previous field intact.
    for (int kind = 0; kind < 3; ++kind)
    {
        std::string before;
        serializeJson(doc, before);
        auto words = liveWords(-350);
        if (kind == 0) words.resize(16);
        if (kind == 1) words.push_back(123);
        const uint8_t error = kind == 2 ? ModbusMaster::ku8MBInvalidCRC : 0;
        for (unsigned attempt = 0; attempt < MODBUS_RETRIES; ++attempt)
            replies.push_back({201, 34, words, error});
        assert(com.parseModbusToJson(info) == READ_FAIL);
        assert(com.isAllRegistersRead(info) && replies.empty());
        std::string after;
        serializeJson(doc, after);
        assert(before == after);
    }

    // Retrying without skipping stays at the start of the failed block.
    info.curr_register = 0;
    for (unsigned attempt = 0; attempt < MODBUS_RETRIES; ++attempt)
        replies.push_back({201, 34, {}, ModbusMaster::ku8MBResponseTimedOut});
    assert(com.parseModbusToJson(info, false) == READ_FAIL && info.curr_register == 0);
    replies.push_back({201, 34, liveWords(-56)});
    assert(com.parseModbusToJson(info, false) == READ_OK);
    checkCurrent(live, -5.6);

    // Status and measurement blocks remain separate requests.
    com.clearReadCache();
    info = {&live, registers_live, liveCount + 2, 0};
    replies.push_back({100, 10, std::vector<uint16_t>(10, 0)});
    assert(com.parseModbusToJson(info) == READ_OK && info.curr_register == 2);
    replies.push_back({201, 34, liveWords(42)});
    assert(com.parseModbusToJson(info) == READ_OK);
    checkCurrent(live, 4.2);

    // The selected Aninerel table decodes SUB within the same config block.
    com.clearReadCache();
    info = {&live, registers_static, sizeof(registers_static) / sizeof(registers_static[0]), 0};
    std::vector<uint16_t> config(38, 0);
    config[1] = 3;
    replies.push_back({300, 38, config});
    assert(com.parseModbusToJson(info) == READ_OK && com.isAllRegistersRead(info));
    assert(std::string(live[DESCR_Output_Source_Priority].as<const char *>()) == "PV-Utility-Battery (SUB)");

    // Entries without block definitions retain single-request polling.
    com.clearReadCache();
    const modbus_register_t singles[] = {
        {10, MODBUS_TYPE_HOLDING, REGISTER_TYPE_U16, "a", 0, {}},
        {11, MODBUS_TYPE_HOLDING, REGISTER_TYPE_U16, "b", 0, {}}};
    info = {&live, singles, 2, 0};
    replies.push_back({10, 1, {12}});
    replies.push_back({11, 1, {34}});
    assert(com.parseModbusToJson(info) == READ_OK && info.curr_register == 1);
    assert(live["a"].as<int>() == 12);
    assert(com.parseModbusToJson(info) == READ_OK && info.curr_register == 2);
    assert(live["b"].as<int>() == 34 && replies.empty());
    info = {&live, nullptr, 0, 0};
    assert(com.parseModbusToJson(info) == READ_FAIL);
    std::cout << "Modbus block, signed current and SUB regressions passed\n";
}
