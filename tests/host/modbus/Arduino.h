#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <type_traits>

using byte = uint8_t;
using std::max;
using std::min;
using std::pow;

constexpr int SERIAL_8N1 = 0;
constexpr int OUTPUT = 1;
constexpr int HEX = 16;

unsigned long millis();
void delay(unsigned long ms);
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
inline bool isDigit(unsigned char value) { return std::isdigit(value) != 0; }
inline uint8_t highByte(uint16_t value) { return static_cast<uint8_t>(value >> 8); }
inline uint8_t lowByte(uint16_t value) { return static_cast<uint8_t>(value); }
inline uint16_t word(uint16_t value) { return value; }
inline uint16_t word(uint8_t high, uint8_t low) { return (uint16_t(high) << 8) | low; }

#define bitRead(value, bit) (((value) >> (bit)) & 1U)
#define bitWrite(value, bit, state) ((value) = (state) ? (value) | (1UL << (bit)) : (value) & ~(1UL << (bit)))

class String {
public:
    String() = default;
    String(const char *text) : value(text) {}
    String(const std::string &text) : value(text) {}
    String(char character) : value(1, character) {}

    template <typename Integer, std::enable_if_t<std::is_integral_v<Integer>, int> = 0>
    String(Integer number, int base = 10) {
        if (base == HEX) {
            char buffer[24];
            std::snprintf(buffer, sizeof(buffer), "%llx", static_cast<unsigned long long>(number));
            value = buffer;
        } else {
            value = std::to_string(number);
        }
    }

    String(float number, int decimalPlaces) {
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "%.*f", decimalPlaces, static_cast<double>(number));
        value = buffer;
    }

    const char *c_str() const { return value.c_str(); }
    bool isEmpty() const { return value.empty(); }
    size_t length() const { return value.size(); }
    void reserve(size_t size) { value.reserve(size); }
    bool startsWith(const char *prefix) const { return value.rfind(prefix, 0) == 0; }
    String substring(size_t start) const { return value.substr(start); }
    String substring(size_t start, size_t end) const { return value.substr(start, end - start); }
    long toInt() const { return std::strtol(value.c_str(), nullptr, 10); }
    int indexOf(char character) const {
        const auto pos = value.find(character);
        return pos == std::string::npos ? -1 : static_cast<int>(pos);
    }

    void trim() {
        const auto first = value.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) {
            value.clear();
        } else {
            value = value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
        }
    }

    void toUpperCase() {
        for (auto &character : value) {
            character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
        }
    }

    void toLowerCase() {
        for (auto &character : value) {
            character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
        }
    }

    char operator[](size_t index) const { return value[index]; }
    bool operator==(const String &other) const { return value == other.value; }
    bool operator!=(const String &other) const { return !(*this == other); }
    String operator+(const String &other) const { return value + other.value; }
    String &operator+=(const String &other) {
        value += other.value;
        return *this;
    }

private:
    std::string value;
};

inline String operator+(const char *left, const String &right) { return String(left) + right; }

class Stream {
public:
    virtual ~Stream() = default;
    virtual int available() = 0;
    virtual int read() = 0;
    virtual size_t write(uint8_t value) = 0;
    virtual void flush() = 0;
};

class HardwareSerial : public Stream {
public:
    void begin(unsigned long, int, int, int) {}
};
