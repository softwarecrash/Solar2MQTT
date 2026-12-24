
#include "modbus_com.h"

#include "solar/InverterHardware.h"

//----------------------------------------------------------------------
//  Public Functions
//----------------------------------------------------------------------

extern void writeLog(const char *format, ...);

int _dir_pin;

namespace
{
uint16_t swapRegisterBytes(uint16_t value)
{
    return static_cast<uint16_t>((value >> 8) | (value << 8));
}

void waitBeforeRetry(uint8_t attempt)
{
    if (attempt + 1 < MODBUS_RETRIES)
    {
        delay(MODBUS_RETRY_DELAY_MS);
    }
}
} // namespace

MODBUS_COM::MODBUS_COM()
{
    _dir_pin = g_inverterHardwareConfig.dirPin;

    if (_dir_pin >= 0)
    {
        pinMode(_dir_pin, OUTPUT);
    }
    this->postTransmission();
    //set the default timeout
    _mb.setResponseTimeout(MODBUS_TIMEOUT_MS);
    // Callbacks allow us to configure the RS485 transceiver correctly
    _mb.preTransmission(preTransmission);
    _mb.postTransmission(postTransmission);
}

void MODBUS_COM::preTransmission()
{
    if (_dir_pin >= 0)
    {
        digitalWrite(_dir_pin, 1);
    }
}

void MODBUS_COM::postTransmission()
{
    if (_dir_pin >= 0)
    {
        digitalWrite(_dir_pin, 0);
    }
}

ModbusMaster *MODBUS_COM::getModbusMaster()
{
    return &_mb;
}

uint16_t MODBUS_COM::getResponseTimeout()
{
    return _mb.getResponseTimeout();
}

void MODBUS_COM::setResponseTimeout(uint16_t timeoutMs)
{
    _mb.setResponseTimeout(timeoutMs);
}

const char *MODBUS_COM::getModbusResultText(uint8_t result) const
{
    switch (result)
    {
    case ModbusMaster::ku8MBSuccess:
        return "OK";
    case ModbusMaster::ku8MBIllegalFunction:
        return "Illegal Function";
    case ModbusMaster::ku8MBIllegalDataAddress:
        return "Illegal Data Address";
    case ModbusMaster::ku8MBIllegalDataValue:
        return "Illegal Data Value";
    case ModbusMaster::ku8MBSlaveDeviceFailure:
        return "Slave Device Failure";
    case ModbusMaster::ku8MBInvalidSlaveID:
        return "Invalid Slave ID";
    case ModbusMaster::ku8MBInvalidFunction:
        return "Invalid Function";
    case ModbusMaster::ku8MBResponseTimedOut:
        return "Response Timed Out";
    case ModbusMaster::ku8MBInvalidCRC:
        return "Invalid CRC";
    case ModbusMaster::ku8MBInvalidResponseLength:
        return "Invalid Response Length";
    default:
        // Some inverter firmwares return the exception byte with bit 7 set.
        switch (result & 0x7F)
        {
        case 0x01:
            return "Illegal Function (vendor high-bit exception)";
        case 0x02:
            return "Illegal Data Address (vendor high-bit exception)";
        case 0x03:
            return "Illegal Data Value (vendor high-bit exception)";
        case 0x04:
            return "Slave Device Failure (vendor high-bit exception)";
        default:
            return "Unknown error";
        }
    }
}

bool MODBUS_COM::logModbusResult(uint8_t result, uint16_t startRegister, uint16_t registerCount)
{
    if (result == _mb.ku8MBSuccess)
    {
        return true;
    }

    writeLog("Modbus holding read failed start=%u count=%u result=%u (%s)",
             static_cast<unsigned int>(startRegister),
             static_cast<unsigned int>(registerCount),
             static_cast<unsigned int>(result),
             getModbusResultText(result));
    return false;
}

bool MODBUS_COM::readHoldingBlock(uint16_t startRegister, uint16_t registerCount, uint16_t *buffer, size_t bufferLen)
{
    if (buffer == nullptr || registerCount == 0 || registerCount > MAX_HOLDING_BLOCK_WORDS || bufferLen < registerCount)
    {
        return false;
    }

    if (!loadHoldingBlock(startRegister, registerCount))
    {
        return false;
    }

    memcpy(buffer, _cacheValues, registerCount * sizeof(uint16_t));
    return true;
}

bool MODBUS_COM::writeHoldingRegister(uint16_t registerId, uint16_t rawValue)
{
    clearReadCache();
    _lastWriteResult = 0;

    for (uint8_t i = 0; i < MODBUS_RETRIES; ++i)
    {
        // Victor/PowMr rejected function 0x10 with vendor exception 0x81.
        // For one holding register use standard Modbus function 0x06.
        const uint8_t result = _mb.writeSingleRegister(registerId, rawValue);
        _lastWriteResult = result;
        if (result == _mb.ku8MBSuccess)
        {
            writeLog("Modbus holding write 0x06 OK reg=%u raw=%u",
                     static_cast<unsigned int>(registerId),
                     static_cast<unsigned int>(rawValue));
            return true;
        }

        writeLog("Modbus holding write 0x06 failed reg=%u raw=%u result=%u (%s)",
                 static_cast<unsigned int>(registerId),
                 static_cast<unsigned int>(rawValue),
                 static_cast<unsigned int>(result),
                 getModbusResultText(result));
        waitBeforeRetry(i);
    }

    return false;
}

uint8_t MODBUS_COM::getLastWriteResult() const
{
    return _lastWriteResult;
}

const char *MODBUS_COM::getLastWriteResultText() const
{
    return getModbusResultText(_lastWriteResult);
}

bool MODBUS_COM::readHoldingBlockOnce(uint16_t startRegister, uint16_t registerCount,
                                     uint16_t *buffer, size_t bufferLen, uint16_t timeoutMs, uint8_t *resultOut)
{
    if (buffer == nullptr || registerCount == 0 || registerCount > MAX_HOLDING_BLOCK_WORDS || bufferLen < registerCount)
    {
        return false;
    }
    const uint16_t savedTimeout = getResponseTimeout();
    setResponseTimeout(timeoutMs);
    const uint8_t result = _mb.readHoldingRegisters(startRegister, registerCount, true);
    setResponseTimeout(savedTimeout);
    if (resultOut != nullptr) *resultOut = result;
    if (!logModbusResult(result, startRegister, registerCount))
    {
        return false;
    }
    for (uint16_t i = 0; i < registerCount; ++i)
    {
        buffer[i] = _mb.getResponseBuffer(i);
    }
    return true;
}

void MODBUS_COM::clearReadCache()
{
    _cacheValid = false;
    _cacheStartRegister = 0;
    _cacheRegisterCount = 0;
    memset(_cacheValues, 0, sizeof(_cacheValues));
}

bool MODBUS_COM::loadHoldingBlock(uint16_t startRegister, uint16_t registerCount)
{
    if (_cacheValid &&
        _cacheStartRegister == startRegister &&
        _cacheRegisterCount == registerCount)
    {
        return true;
    }

    for (uint8_t i = 0; i < MODBUS_RETRIES; i++)
    {
        uint8_t result = _mb.readHoldingRegisters(startRegister, registerCount, true);
        bool is_received = logModbusResult(result, startRegister, registerCount);
        if (is_received)
        {
            storeReadCache(startRegister, registerCount);
            return true;
        }

        waitBeforeRetry(i);
    }

    writeLog("Modbus holding read failed final start=%u count=%u",
             static_cast<unsigned int>(startRegister),
             static_cast<unsigned int>(registerCount));
    clearReadCache();
    return false;
}

void MODBUS_COM::storeReadCache(uint16_t startRegister, uint16_t registerCount)
{
    _cacheValid = true;
    _cacheStartRegister = startRegister;
    _cacheRegisterCount = registerCount;
    for (uint16_t i = 0; i < registerCount; ++i)
    {
        _cacheValues[i] = _mb.getResponseBuffer(i);
    }
}

bool MODBUS_COM::getCachedHoldingValue(uint16_t registerId, uint16_t *value_ptr) const
{
    if (!_cacheValid ||
        value_ptr == nullptr ||
        registerId < _cacheStartRegister ||
        registerId >= static_cast<uint32_t>(_cacheStartRegister) + _cacheRegisterCount)
    {
        return false;
    }

    *value_ptr = _cacheValues[registerId - _cacheStartRegister];
    return true;
}

bool MODBUS_COM::getModbusValue(uint16_t register_id,
                                modbus_entity_t modbus_entity,
                                uint16_t *value_ptr,
                                uint16_t readBytes,
                                uint16_t blockStart,
                                uint16_t blockCount)
{
    if (value_ptr == nullptr)
    {
        return false;
    }

    if (modbus_entity != MODBUS_TYPE_HOLDING)
    {
        writeLog("Unsupported Modbus entity type");
        return false;
    }

    if (blockCount > 0)
    {
        if (register_id < blockStart ||
            static_cast<uint32_t>(register_id) + readBytes > static_cast<uint32_t>(blockStart) + blockCount)
        {
            writeLog("Invalid Modbus block read definition");
            return false;
        }

        return loadHoldingBlock(blockStart, blockCount) && getCachedHoldingValue(register_id, value_ptr);
    }

    for (uint8_t i = 0; i < MODBUS_RETRIES; i++)
    {
        uint8_t result = _mb.readHoldingRegisters(register_id, readBytes);
        bool is_received = logModbusResult(result, register_id, readBytes);
        if (is_received)
        {
            storeReadCache(register_id, readBytes);
            *value_ptr = _mb.getResponseBuffer(0);
            return true;
        }

        waitBeforeRetry(i);
    }
    writeLog("Modbus holding read failed final start=%u count=%u",
             static_cast<unsigned int>(register_id),
             static_cast<unsigned int>(readBytes));
    clearReadCache();
    return false;
}

String MODBUS_COM::toBinary(uint16_t input)
{
    String output;
    while (input != 0)
    {
        output = (input % 2 == 0 ? "0" : "1") + output;
        input /= 2;
    }
    return output;
}

bool MODBUS_COM::decodeDiematicDecimal(uint16_t int_input, int8_t decimals, float *value_ptr)
{
    if (int_input == 65535)
    {
        value_ptr = nullptr;
        return false;
    }
    else
    {
        uint16_t masked_input = int_input & 0x7FFF;
        float output = static_cast<float>(masked_input);
        if (int_input >> 15 == 1)
        {
            output = -output;
        }
        *value_ptr = output / pow(10, decimals);
        return true;
    }
}

bool MODBUS_COM::readModbusRegisterToJson(const modbus_register_t *reg, JsonObject *variant)
{
    // register found
    if (reg == nullptr || variant == nullptr)
    {
        return false; // Return false if invalid input
    }
    uint16_t raw_value = 0;

    if (reg->type == REGISTER_TYPE_VIRTUAL_CALLBACK)
    {
        if (reg->callback != nullptr)
        {
            reg->callback(variant, 0, reg, *(this));
        }
        else
        {
            writeLog("No callback specified for %s", reg->name);
        }
        return true;
    }

    float final_value;

    uint16_t readBytes = 1;

    if (reg->type == REGISTER_TYPE_U32 || reg->type == REGISTER_TYPE_U32_ONE_DECIMAL)
    {
        readBytes = 2;
    }

    if (getModbusValue(reg->id,
                       reg->modbus_entity,
                       &raw_value,
                       readBytes,
                       reg->read_block_start,
                       reg->read_block_count))
    {
        switch (reg->type)
        {
        case REGISTER_TYPE_U16:
            (*variant)[reg->name] = raw_value + reg->offset;
            break;
        case REGISTER_TYPE_U16_SWAP:
            (*variant)[reg->name] = swapRegisterBytes(raw_value) + reg->offset;
            break;
        case REGISTER_TYPE_U16_SWAP_ONE_DECIMAL:
            (*variant)[reg->name] = (swapRegisterBytes(raw_value) / 10.0f) + reg->offset;
            break;
        case REGISTER_TYPE_INT16:
            (*variant)[reg->name] = static_cast<int16_t>(raw_value) + reg->offset;
            break;
        case REGISTER_TYPE_INT16_ONE_DECIMAL:
            (*variant)[reg->name] = (static_cast<int16_t>(raw_value) / 10.0f) + reg->offset;
            break;
        case REGISTER_TYPE_INT16_TWO_DECIMAL:
            (*variant)[reg->name] = (static_cast<int16_t>(raw_value) / 100.0f) + reg->offset;
            break;
        case REGISTER_TYPE_U32:
        {
            uint16_t secondWord = 0;
            if (!getCachedHoldingValue(reg->id + 1, &secondWord))
            {
                writeLog("Missing second word for %s", reg->name);
                return false;
            }
            (*variant)[reg->name] = (raw_value + (secondWord << 16)) + reg->offset;
            break;
        }
        case REGISTER_TYPE_U32_HIGH_FIRST:
        {
            uint16_t secondWord = 0;
            if (!getCachedHoldingValue(reg->id + 1, &secondWord))
            {
                writeLog("Missing second word for %s", reg->name);
                return false;
            }
            (*variant)[reg->name] = ((static_cast<uint32_t>(raw_value) << 16) | secondWord) + reg->offset;
            break;
        }
        case REGISTER_TYPE_U32_ONE_DECIMAL:
        {
            uint16_t secondWord = 0;
            if (!getCachedHoldingValue(reg->id + 1, &secondWord))
            {
                writeLog("Missing second word for %s", reg->name);
                return false;
            }
            (*variant)[reg->name] = (raw_value + (secondWord << 16)) * 0.1 + reg->offset;
            break;
        }
        case REGISTER_TYPE_DIEMATIC_ONE_DECIMAL:
            if (decodeDiematicDecimal(raw_value, 1, &final_value))
            {
                (*variant)[reg->name] = ((int)(final_value * 100 + 0.5) / 100.0) + reg->offset;
            }
            else
            {
                writeLog("Invalid Diematic value");
            }
            break;

        case REGISTER_TYPE_DIEMATIC_TWO_DECIMAL:
            if (decodeDiematicDecimal(raw_value, 2, &final_value))
            {
                (*variant)[reg->name] = ((int)(final_value * 1000 + 0.5) / 1000.0) + reg->offset;
            }
            else
            {
                writeLog("Invalid Diematic value");
            }
            break;
        case REGISTER_TYPE_BITFIELD:

            for (uint8_t j = 0; j < 16; ++j)
            {
                const char *bit_varname = reg->optional_param.bitfield[j];
                if (bit_varname == nullptr)
                {
                    writeLog("[bit%02d] end of bitfield reached", j);
                    break;
                }
                const uint8_t bit_value = raw_value >> j & 1;
                (*variant)[bit_varname] = bit_value;
            }
            break;

        case REGISTER_TYPE_CUSTOM_VAL_NAME:
        case REGISTER_TYPE_CUSTOM_VAL_NAME_SWAP:
        {
            const uint16_t enumValue = reg->type == REGISTER_TYPE_CUSTOM_VAL_NAME_SWAP
                                           ? swapRegisterBytes(raw_value)
                                           : raw_value;
            bool isfound = false;
            for (uint8_t j = 0; j < 16; ++j)
            {
                const char *bit_varname = reg->optional_param.bitfield[j];
                if (bit_varname == nullptr)
                {
                    writeLog("bitfield[%d] is null", j);
                    break;
                }
                if (j == enumValue)
                {
                    (*variant)[reg->name] = bit_varname;
                    isfound = true;
                    break;
                }
            }
            if (!isfound)
            {
                writeLog("CUSTOM_VAL_NAME not found for raw_value=%d register id=%d type=0x%x name=%s", enumValue, reg->id, reg->type, reg->name);
            }
            break;
        }
        case REGISTER_TYPE_ASCII:
        {
            String out = "";
            char high_byte = (raw_value >> 8) & 0xFF;
            char low_byte = raw_value & 0xFF;

            out += high_byte;
            out += low_byte;
            (*variant)[reg->name] = out;
            break;
        }
        case REGISTER_TYPE_CALLBACK:
            if (reg->callback != nullptr)
            {
                reg->callback(variant, 0, reg, *(this));
            }
            else
            {
                writeLog("No callback specified for %s", reg->name);
            }
            break;
        case REGISTER_TYPE_DEBUG:

            writeLog("Raw DEBUG value: %s=%#06x %s", reg->name, raw_value, toBinary(raw_value).c_str());
            break;

        default:
            // Unsupported type

            writeLog("Unsupported register type");
            break;
        }
    }
    else
    {
        const uint16_t requestStart = reg->read_block_count > 0 ? reg->read_block_start : reg->id;
        const uint16_t requestCount = reg->read_block_count > 0 ? reg->read_block_count : readBytes;
        writeLog("Request failed: reg=%u name=%s holding start=%u count=%u",
                 static_cast<unsigned int>(reg->id),
                 reg->name != nullptr ? reg->name : "",
                 static_cast<unsigned int>(requestStart),
                 static_cast<unsigned int>(requestCount));
        return false;
    }
    return true;
}

response_type_t MODBUS_COM::parseModbusToJson(modbus_register_info_t &register_info, bool skip_reg_on_error)
{
    if (register_info.curr_register >= register_info.array_size)
    {
        register_info.curr_register = 0;
        clearReadCache();
    }
    if (register_info.curr_register >= register_info.array_size)
    {
        return READ_FAIL;
    }

    const auto &first = register_info.registers[register_info.curr_register];
    size_t end = register_info.curr_register + 1;
    if (first.read_block_count > 0)
    {
        // One bus reply must be decoded in one pass, without per-value poll delays.
        while (end < register_info.array_size &&
               register_info.registers[end].read_block_start == first.read_block_start &&
               register_info.registers[end].read_block_count == first.read_block_count)
        {
            ++end;
        }
        if (!loadHoldingBlock(first.read_block_start, first.read_block_count))
        {
            if (skip_reg_on_error) register_info.curr_register = end;
            return READ_FAIL;
        }
    }

    bool success = true;
    do
    {
        const bool ok = readModbusRegisterToJson(&register_info.registers[register_info.curr_register], register_info.variant);
        if (!ok && !skip_reg_on_error) return READ_FAIL;
        success = success && ok;
        ++register_info.curr_register;
    } while (register_info.curr_register < end);
    return success ? READ_OK : READ_FAIL;
}

bool MODBUS_COM::isAllRegistersRead(modbus_register_info_t &register_info)
{
    if (register_info.curr_register >= register_info.array_size)
    {
        return true;
    }
    return false;
}
