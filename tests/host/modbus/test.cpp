#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <utility>
#include <vector>

#include "modbus/modbus.h"
#include "solar/InverterHardware.h"

namespace {
unsigned long clockMs = 0;
}

unsigned long millis() { return clockMs++; }
void delay(unsigned long ms) { clockMs += ms; }
void writeLog(const char *, ...) {}

InverterHardwareConfig g_inverterHardwareConfig{-1, -1, -1};
JsonObject deviceJson;
JsonObject staticData;
JsonObject liveData;

namespace {

enum class Reply { Valid, Missing, Delayed, Empty, Short, Odd, Long, Truncated, BadCrc, Exception };

uint16_t crc16(const std::vector<uint8_t> &data, size_t length) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1U) ? (crc >> 1) ^ 0xA001 : crc >> 1;
        }
    }
    return crc;
}

class TestSerial : public HardwareSerial {
public:
    explicit TestSerial(uint8_t slave = 1) : slave(slave) {}

    int available() override { return clockMs < readyAt ? 0 : static_cast<int>(incoming.size()); }
    int read() override {
        if (!available()) return -1;
        const auto value = incoming.front();
        incoming.pop_front();
        return value;
    }

    size_t write(uint8_t value) override {
        outgoing.push_back(value);
        return 1;
    }

    void flush() override {
        auto request = std::move(outgoing);
        outgoing.clear();
        assert(request.size() == 8);
        assert(crc16(request, 6) == word(request[7], request[6]));
        if (request[0] != slave) return;

        const uint8_t function = request[1];
        const uint16_t address = word(request[2], request[3]);
        const uint16_t argument = word(request[4], request[5]);
        ++requests[address];
        if (!respond) return;

        const Reply reply = nextReply(address);
        if (reply == Reply::Missing) return;
        std::vector<uint8_t> frame{slave, function};
        if (reply == Reply::Exception) {
            frame = {slave, static_cast<uint8_t>(function | 0x80), 2};
        } else if (function == 6) {
            assert(address == 5022);
            registers[4541] = static_cast<uint16_t>(argument << 8);
            frame = std::move(request);
            frame.resize(6);
        } else {
            assert(function == 3 || function == 4);
            uint16_t wordCount = argument;
            if (reply == Reply::Empty) wordCount = 0;
            if (reply == Reply::Short) --wordCount;
            if (reply == Reply::Long) ++wordCount;
            frame.push_back(static_cast<uint8_t>(2 * wordCount));
            for (uint16_t i = 0; i < wordCount; ++i) {
                const auto value = readWord(address + i);
                frame.push_back(highByte(value));
                frame.push_back(lowByte(value));
            }
            if (reply == Reply::Odd) {
                ++frame[2];
                frame.push_back(0);
            }
        }

        const auto crc = crc16(frame, frame.size());
        frame.push_back(lowByte(crc));
        frame.push_back(highByte(crc));
        if (reply == Reply::BadCrc) frame.back() ^= 1U;
        if (reply == Reply::Truncated) frame.pop_back();
        readyAt = clockMs + (reply == Reply::Delayed ? 30UL : 0UL);
        incoming.assign(frame.begin(), frame.end());
    }

    void queueReply(uint16_t address, Reply reply, unsigned count = 1) {
        auto &queued = replies[address];
        queued.insert(queued.end(), count, reply);
    }

    unsigned requestsAt(uint16_t address) const {
        const auto request = requests.find(address);
        return request == requests.end() ? 0 : request->second;
    }

    bool respond = true;
    std::map<uint16_t, uint16_t> registers{
        {100, 11}, {171, 0x7803}, {184, 11}, {201, 3}, {215, 265}, {216, 0xFFBA},
        {229, 65}, {232, 0xFFBA}, {301, 3}, {643, 4200}, {644, 8},
        {4541, 0x1400}, {4563, 0xB80B}, {4564, 0xE402},
    };

private:
    Reply nextReply(uint16_t address) {
        const auto found = replies.find(address);
        if (found == replies.end() || found->second.empty()) return Reply::Valid;
        const auto reply = found->second.front();
        found->second.pop_front();
        return reply;
    }

    uint16_t readWord(uint16_t address) const {
        if (address >= 186 && address < 198) return 0x4142;
        const auto entry = registers.find(address);
        return entry == registers.end() ? 0 : entry->second;
    }

    uint8_t slave;
    unsigned long readyAt = 0;
    std::deque<uint8_t> incoming;
    std::vector<uint8_t> outgoing;
    std::map<uint16_t, unsigned> requests;
    std::map<uint16_t, std::deque<Reply>> replies;
};

class Poller {
    JsonDocument document;

public:
    explicit Poller(uint8_t slave = 1) : serial(slave), modbus(&serial, -1, -1) {
        clockMs = 0;
        auto root = document.to<JsonObject>();
        deviceJson = root["Device"].to<JsonObject>();
        staticData = root["Settings"].to<JsonObject>();
        liveData = root["LiveData"].to<JsonObject>();
        assert(modbus.Init());
    }

    void poll(unsigned iterations = 1) {
        for (unsigned i = 0; i < iterations; ++i) {
            delay(250);
            modbus.loop();
        }
    }

    TestSerial serial;
    MODBUS modbus;
};

constexpr const char *sub = "PV-Utility-Battery (SUB)";

void expectPriority(const char *expected) {
    const auto reported = staticData[DESCR_Output_Source_Priority].as<const char *>();
    assert(reported && std::strcmp(reported, expected) == 0);
}

void testSmgCurrentAndPriorities() {
    // Signed tenths of an amp, including all three discharge examples from PR #44.
    struct Sample {
        uint16_t priorityCode;
        uint16_t rawCurrent;
        float current;
    };
    const Sample samples[] = {{0, 0xFFBA, -7.0f}, {1, 0xFFC8, -5.6f}, {2, 56, 5.6f},
                              {3, 0, 0.0f}, {3, 0xFE86, -37.8f}};
    const char *priorities[] = {"Utility-PV-Battery", "PV-Utility-Battery", "PV-Battery-Utility", sub};
    for (const auto &sample : samples) {
        Poller poller;
        poller.serial.registers[301] = sample.priorityCode;
        poller.serial.registers[232] = sample.rawCurrent;
        assert(poller.modbus.forceProtocol(MODBUS_SMG));
        poller.poll(145);
        expectPriority(priorities[sample.priorityCode]);
        const auto current = liveData[DESCR_Battery_Load];
        assert(!current.isNull() && std::fabs(current.as<float>() - sample.current) < 0.001f);
        assert(poller.modbus.connection && poller.serial.requestsAt(184) == 1);
    }

    Poller automatic;
    assert(automatic.modbus.autoDetect() == MODBUS_SMG);
    automatic.poll(145);
    expectPriority(sub);
}

void testSmgIssue49() {
    // Issue #49 reports -3273.99 A for Battery_Load and -2.8 A average current.
    // Use inferred raw words and a synthetic nonmatching identity pending a device capture.
    constexpr uint16_t rawCurrent = 0xFFE4;
    constexpr float expectedCurrent = -2.8f;
    Poller poller;
    poller.serial.registers[171] = 0;
    poller.serial.registers[643] = 6000;
    poller.serial.registers[215] = 533;
    poller.serial.registers[216] = rawCurrent;
    poller.serial.registers[217] = 0xFF6B;
    poller.serial.registers[232] = rawCurrent;
    poller.serial.registers[301] = 3;

    assert(poller.modbus.forceProtocol(MODBUS_SMG));
    poller.poll(145);
    assert(poller.modbus.connection);
    assert(std::fabs(liveData[DESCR_Battery_Load].as<float>() - expectedCurrent) < 0.001f);
    assert(std::fabs(liveData[DESCR_Battery_Average_Current].as<float>() - expectedCurrent) < 0.001f);
    assert(liveData[DESCR_Battery_Average_Power].as<int>() == -149);
    assert(std::fabs(liveData[DESCR_Battery_Voltage].as<float>() - 53.3f) < 0.001f);
    expectPriority("Reserved");
}

void testSmgUnmatchedProfiles() {
    const uint16_t identities[][3] = {{2, 0x7803, 4200}, {11, 0x7804, 4200},
                                      {11, 0x7803, 4000}, {11, 0x7903, 6200}};
    for (const auto &identity : identities) {
        Poller poller;
        poller.serial.registers[184] = identity[0];
        poller.serial.registers[171] = identity[1];
        poller.serial.registers[643] = identity[2];
        assert(poller.modbus.forceProtocol(MODBUS_SMG));
        poller.poll(145);
        expectPriority("Reserved");
        assert(poller.serial.requestsAt(184) == 1);
    }
}

void testSmgIdentificationRetry() {
    Poller poller;
    poller.serial.queueReply(184, Reply::Missing);
    assert(poller.modbus.forceProtocol(MODBUS_SMG));
    assert(poller.serial.requestsAt(184) == 1);

    poller.serial.respond = false;
    poller.poll();
    assert(poller.serial.requestsAt(184) == 1);
    poller.serial.respond = true;
    poller.poll();
    assert(poller.serial.requestsAt(184) == 2);
    assert(poller.modbus.requestStaticData && poller.modbus.static_info.curr_register == 0);
    const auto settingsReads = poller.serial.requestsAt(300);
    poller.poll();
    assert(poller.serial.requestsAt(300) == settingsReads + 1);
    poller.poll(145);
    expectPriority(sub);
    assert(poller.serial.requestsAt(184) == 2);
}

void testSmgFailedIdentification() {
    const std::pair<uint16_t, Reply> failures[] = {{184, Reply::Missing}, {171, Reply::BadCrc}, {643, Reply::Short}};
    for (const auto &failure : failures) {
        Poller poller;
        poller.serial.queueReply(failure.first, failure.second, 2);
        assert(poller.modbus.forceProtocol(MODBUS_SMG));
        poller.poll(145);
        expectPriority("Reserved");
        poller.modbus.requestStaticData = true;
        poller.poll(145);
        expectPriority("Reserved");
        assert(poller.serial.requestsAt(failure.first) == 2);
    }
}

void testStrictReadReplies() {
    MODBUS_COM comm;
    TestSerial serial;
    comm.getModbusMaster()->begin(1, serial);
    comm.setResponseTimeout(333);
    const Reply invalid[] = {Reply::Empty, Reply::Short, Reply::Odd, Reply::Long,
                             Reply::Truncated, Reply::BadCrc, Reply::Exception};
    for (const Reply reply : invalid) {
        serial.queueReply(643, reply);
        uint16_t words[] = {0x1234, 0x5678};
        uint8_t result = ModbusMaster::ku8MBSuccess;
        assert(!comm.readHoldingBlockOnce(643, 2, words, 2, 200, &result));
        assert(result != ModbusMaster::ku8MBSuccess);
        if (reply == Reply::Short) assert(result == ModbusMaster::ku8MBInvalidResponseLength);
        assert(words[0] == 0x1234 && words[1] == 0x5678);
        assert(comm.getResponseTimeout() == 333);

        serial.queueReply(643, Reply::Delayed);
        const auto start = clockMs;
        assert(comm.readHoldingBlockOnce(643, 2, words, 2, 200, &result));
        assert(result == ModbusMaster::ku8MBSuccess && words[0] == 4200 && words[1] == 8);
        assert(clockMs - start >= 30 && comm.getResponseTimeout() == 333);
    }
}

void testPowMrPv2Recovery() {
    TestSerial serial(5);
    serial.queueReply(4563, Reply::Short);
    MODBUS_COM comm;
    PowMr powMr;
    powMr.init(serial, -1, -1, comm, false);
    JsonDocument document;
    auto live = document.to<JsonObject>();
    live[DESCR_PV_Input_Power] = 150;

    powMr.pollPv2(comm, live);
    assert(live[DESCR_PV2_Input_Voltage].isNull() && live[DESCR_PV2_Input_Power].isNull());
    assert(live[DESCR_PV_Total_Input_Power].isNull());
    powMr.pollPv2(comm, live);
    assert(serial.requestsAt(4563) == 1);

    delay(PowMrPv2::kFailureBackoffMs);
    powMr.pollPv2(comm, live);
    assert(serial.requestsAt(4563) == 2 && comm.getResponseTimeout() == MODBUS_TIMEOUT_MS);
    assert(live[DESCR_PV2_Input_Voltage].as<float>() == 300.0f);
    assert(live[DESCR_PV2_Input_Power].as<unsigned>() == 740);
    assert(live[DESCR_PV_Total_Input_Power].as<unsigned>() == 890);
}

void testPowMrSettingsReload() {
    for (const bool acceptWrite : {false, true}) {
        Poller poller(5);
        assert(poller.modbus.forceProtocol(MODBUS_POWMR));
        poller.poll(7);
        assert(poller.modbus.static_info.curr_register == 7);
        assert(staticData[DESCR_Current_Max_Charging_Current].as<unsigned>() == 20);
        assert(poller.serial.requestsAt(4535) == 1);

        if (!acceptWrite) poller.serial.queueReply(5022, Reply::Exception, MODBUS_RETRIES);
        const auto reply = poller.modbus.requestData("powmr charge 50");
        if (acceptWrite) {
            assert(reply.startsWith("OK: Max charging current = 50"));
            assert(poller.serial.requestsAt(5022) == 1);
            assert(poller.modbus.requestStaticData && poller.modbus.static_info.curr_register == 0);
            poller.poll(7);
            assert(poller.serial.requestsAt(4535) == 2);
            assert(staticData[DESCR_Current_Max_Charging_Current].as<unsigned>() == 50);
        } else {
            assert(reply.startsWith("ERROR: Modbus write failed"));
            assert(poller.serial.requestsAt(5022) == MODBUS_RETRIES);
            assert(poller.modbus.static_info.curr_register == 7);
            assert(staticData[DESCR_Current_Max_Charging_Current].as<unsigned>() == 20);
        }
    }
}

void testPowMrPassStatus() {
    Poller poller(5);
    assert(poller.modbus.forceProtocol(MODBUS_POWMR));
    poller.modbus.requestStaticData = false;
    const auto livePassLength = static_cast<unsigned>(poller.modbus.live_info.array_size);
    assert(livePassLength > 1);
    poller.poll(livePassLength - 1);
    assert(poller.modbus.consumePowMrLivePass() == MODBUS::PowMrLivePass::None);
    poller.poll();
    assert(poller.modbus.consumePowMrLivePass() == MODBUS::PowMrLivePass::WithData);
    assert(poller.modbus.consumePowMrLivePass() == MODBUS::PowMrLivePass::None);
    poller.serial.respond = false;
    poller.poll(livePassLength);
    assert(poller.modbus.consumePowMrLivePass() == MODBUS::PowMrLivePass::NoData);
}

} // namespace

int main() {
    testSmgIssue49();
    testSmgCurrentAndPriorities();
    testSmgUnmatchedProfiles();
    testSmgIdentificationRetry();
    testSmgFailedIdentification();
    testStrictReadReplies();
    testPowMrPv2Recovery();
    testPowMrSettingsReload();
    testPowMrPassStatus();
    std::puts("Modbus: SMG current and profiles, strict replies, and PowMr polling and settings passed.");
}
