#pragma once
#include <cassert>
#include <cstdint>
#include <deque>
#include <vector>

struct ModbusReply
{
    uint16_t start;
    uint16_t count;
    std::vector<uint16_t> words;
    uint8_t result = 0;
};
extern std::deque<ModbusReply> replies;
extern unsigned readCalls;

class ModbusMaster
{
public:
    static constexpr uint8_t ku8MBSuccess = 0, ku8MBIllegalFunction = 1,
        ku8MBIllegalDataAddress = 2, ku8MBIllegalDataValue = 3, ku8MBSlaveDeviceFailure = 4,
        ku8MBInvalidSlaveID = 0xE0, ku8MBInvalidFunction = 0xE1,
        ku8MBResponseTimedOut = 0xE2, ku8MBInvalidCRC = 0xE3,
        ku8MBInvalidResponseLength = 0xE4;
    void setResponseTimeout(uint16_t value) { timeout = value; }
    uint16_t getResponseTimeout() const { return timeout; }
    void preTransmission(void (*)()) {}
    void postTransmission(void (*)()) {}
    uint8_t writeSingleRegister(uint16_t, uint16_t) { assert(false); return 1; }
    uint8_t readHoldingRegisters(uint16_t start, uint16_t count, bool exact = false)
    {
        assert(!replies.empty());
        const auto reply = replies.front();
        replies.pop_front();
        assert(reply.start == start && reply.count == count);
        words = reply.words;
        ++readCalls;
        if (exact && reply.result == 0 && words.size() != count) return ku8MBInvalidResponseLength;
        return reply.result;
    }
    uint8_t getResponseSize() const { return static_cast<uint8_t>(words.size()); }
    uint16_t getResponseBuffer(uint8_t index) const
    {
        assert(index < words.size());
        return words[index];
    }
private:
    uint16_t timeout = 0;
    std::vector<uint16_t> words;
};
