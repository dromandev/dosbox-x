// GwDevice.cc
// Copyright (C) 2026 DROMAN. GPL 2 or later, like DOSBox-X.

#include "GwDevice.hh"

#include <stdexcept>

namespace retro::gw {

namespace
{
// Números de comando (ver class Cmd en usb.py)
const uint8_t CMD_GET_INFO = 0;
const uint8_t CMD_SEEK = 2;
const uint8_t CMD_HEAD = 3;
const uint8_t CMD_MOTOR = 6;
const uint8_t CMD_READ_FLUX = 7;
const uint8_t CMD_GET_FLUX_STATUS = 9;
const uint8_t CMD_SELECT = 12;
const uint8_t CMD_DESELECT = 13;
const uint8_t CMD_SET_BUS_TYPE = 14;
const uint8_t CMD_SET_PARAMS = 4;
const uint8_t CMD_GET_PARAMS = 5;
const uint8_t CMD_WRITE_FLUX = 8;
const uint8_t CMD_GET_PIN = 20;
const uint8_t CMD_NO_CLICK_STEP = 22;

const uint8_t GET_INFO_FIRMWARE = 0;
const uint8_t PARAMS_DELAYS = 0;

// Opcodes dentro del stream de flujo (van precedidos de un byte 0xFF)
const uint8_t FLUXOP_INDEX = 1;
const uint8_t FLUXOP_SPACE = 2;
const uint8_t FLUXOP_ASTABLE = 3;

std::string commandName(uint8_t command)
{
    switch (command)
    {
    case CMD_GET_INFO: return "GetInfo";
    case CMD_SEEK: return "Seek";
    case CMD_HEAD: return "Head";
    case CMD_MOTOR: return "Motor";
    case CMD_READ_FLUX: return "ReadFlux";
    case CMD_GET_FLUX_STATUS: return "GetFluxStatus";
    case CMD_SELECT: return "Select";
    case CMD_DESELECT: return "Deselect";
    case CMD_SET_BUS_TYPE: return "SetBusType";
    case CMD_SET_PARAMS: return "SetParams";
    case CMD_GET_PARAMS: return "GetParams";
    case CMD_WRITE_FLUX: return "WriteFlux";
    case CMD_GET_PIN: return "GetPin";
    case CMD_NO_CLICK_STEP: return "NoClickStep";
    default: return "comando " + std::to_string(command);
    }
}

std::string ackToText(uint8_t code)
{
    switch (code)
    {
    case 1: return "comando no válido";
    case 2: return "no hay pulso de índice (¿hay disco metido?)";
    case 3: return "no se encuentra la pista 0";
    case 4: return "desbordamiento de flujo (USB demasiado lento)";
    case 5: return "flujo insuficiente al escribir";
    case 6: return "disco protegido contra escritura";
    case 7: return "no hay unidad seleccionada";
    case 8: return "no se ha indicado el tipo de bus";
    case 9: return "número de unidad no válido";
    case 10: return "pin no válido";
    case 11: return "cilindro no válido";
    default: return "error desconocido " + std::to_string(code);
    }
}

uint32_t readLittleEndian32(const std::vector<uint8_t>& data, size_t offset)
{
    return data[offset] | (data[offset + 1] << 8) | (data[offset + 2] << 16) |
           ((uint32_t)data[offset + 3] << 24);
}

uint16_t readLittleEndian16(const std::vector<uint8_t>& data, size_t offset)
{
    return (uint16_t)(data[offset] | (data[offset + 1] << 8));
}
} // namespace

void Greaseweazle::open(const std::string& name)
{
    portName = name;
    port.open(portName);
    resetCommunication();

    // Pedimos la información del firmware: 32 bytes de respuesta.
    // Justo después de cerrar el puerto la placa puede tardar en contestar:
    // reiniciamos y probamos otra vez.
    std::vector<uint8_t> info;
    for (int attempt = 1; ; attempt++)
    {
        try
        {
            port.writeAll({CMD_GET_INFO, 3, GET_INFO_FIRMWARE});
            auto answer = port.readExactly(2, 300);
            if (answer[0] != CMD_GET_INFO || answer[1] != 0)
                throw std::runtime_error("GetInfo: respuesta inesperada de la Greaseweazle");
            info = port.readExactly(32, 300);
            break;
        }
        catch (const std::exception&)
        {
            if (attempt == 8)
                throw;
            resetCommunication();
        }
    }

    firmwareInfo.major = info[0];
    firmwareInfo.minor = info[1];
    firmwareInfo.isMainFirmware = info[2] != 0;
    firmwareInfo.maxCommand = info[3];
    firmwareInfo.sampleFrequency = readLittleEndian32(info, 4);
    firmwareInfo.hardwareModel = info[8];
    firmwareInfo.hardwareSubmodel = info[9];
    firmwareInfo.usbSpeed = info[10];
    firmwareInfo.mcuMhz = readLittleEndian16(info, 12);
    firmwareInfo.mcuSramKb = readLittleEndian16(info, 14);

    if (!firmwareInfo.isMainFirmware || !firmwareInfo.sampleFrequency)
        throw std::runtime_error("La Greaseweazle está en modo actualización de firmware");
}

void Greaseweazle::close()
{
    port.close();
}

void Greaseweazle::resetCommunication()
{
    // Igual que usb.py: poner 10000 baudios y volver a 9600 hace que el
    // firmware olvide cualquier comando a medias. usb.py además cierra y
    // vuelve a abrir el puerto, pero en Windows cerrar cuesta más de un
    // segundo y basta con vaciar lo pendiente.
    port.discardBuffers();
    port.setBaudRate(10000);
    port.setBaudRate(9600);
    port.discardBuffers();
}

void Greaseweazle::sendCommand(const std::vector<uint8_t>& command)
{
    port.writeAll(command);

    // Cada comando responde con 2 bytes: el número de comando y el resultado.
    std::string name = commandName(command[0]);
    std::vector<uint8_t> answer;
    try
    {
        answer = port.readExactly(2, 2000);
    }
    catch (const std::exception& e)
    {
        throw std::runtime_error(name + ": " + e.what());
    }
    if (answer[0] != command[0])
        throw std::runtime_error(name + ": respuesta inesperada de la Greaseweazle");
    // Sin índice, ReadFlux puede terminar por tiempo o devolver NoIndex.
    if (answer[1] != 0 && !(command[0] == CMD_GET_FLUX_STATUS && answer[1] == 2))
        throw std::runtime_error(name + ": " + ackToText(answer[1]));
}

void Greaseweazle::setBusType(BusType bus)
{
    sendCommand({CMD_SET_BUS_TYPE, 3, (uint8_t)bus});
}

void Greaseweazle::selectDrive(int unit)
{
    sendCommand({CMD_SELECT, 3, (uint8_t)unit});
}

void Greaseweazle::deselectDrive()
{
    sendCommand({CMD_DESELECT, 2});
}

void Greaseweazle::setMotor(int unit, bool on)
{
    // El firmware ya espera a que el motor coja velocidad.
    sendCommand({CMD_MOTOR, 4, (uint8_t)unit, (uint8_t)(on ? 1 : 0)});
}

void Greaseweazle::seek(int cylinder, int head)
{
    if (cylinder < 0 || cylinder > 100)
        throw std::runtime_error("Cilindro fuera de rango");

    sendCommand({CMD_SEEK, 3, (uint8_t)cylinder});
    sendCommand({CMD_HEAD, 3, (uint8_t)head});
}

FluxTrack Greaseweazle::readTrack(int revolutions)
{
    // Limita la espera a 500 ms para una vuelta si no hay pulso de índice.
    // Para una vuelta completa a 300 rpm hacen falta como máximo 400 ms.
    uint16_t indexCount = (uint16_t)(revolutions + 1);
    uint32_t limit = firmwareInfo.sampleFrequency * uint32_t(revolutions + 1) / 4;
    return readFlux(limit, indexCount);
}

bool Greaseweazle::getPin(uint8_t pin)
{
    sendCommand({CMD_GET_PIN, 3, pin});
    return port.readExactly(1, 1000)[0] != 0;
}

void Greaseweazle::noClickStep()
{
    sendCommand({CMD_NO_CLICK_STEP, 2});
}

Greaseweazle::Delays Greaseweazle::getDelays()
{
    sendCommand({CMD_GET_PARAMS, 4, PARAMS_DELAYS, 10});
    auto data = port.readExactly(10, 1000);
    return {readLittleEndian16(data, 0), readLittleEndian16(data, 2), readLittleEndian16(data, 4),
            readLittleEndian16(data, 6), readLittleEndian16(data, 8)};
}

void Greaseweazle::setDelays(const Delays& delays)
{
    std::vector<uint8_t> command{CMD_SET_PARAMS, 13, PARAMS_DELAYS};
    for (uint16_t value : {delays.select, delays.step, delays.settle, delays.motor, delays.watchdog}) {
        command.push_back(uint8_t(value));
        command.push_back(uint8_t(value >> 8));
    }
    sendCommand(command);
}

void Greaseweazle::writeFlux(const std::vector<uint32_t>& intervals, bool cueAtIndex, bool terminateAtIndex)
{
    // Codificación de usb.py (_encode_flux). El último valor es de sacrificio:
    // la escritura se corta en cuanto entra en el temporizador.
    std::vector<uint8_t> stream;
    stream.reserve(intervals.size() * 2 + 16);
    auto write28 = [&](uint32_t x) {
        stream.push_back(uint8_t(1 | ((x << 1) & 255)));
        stream.push_back(uint8_t(1 | ((x >> 6) & 255)));
        stream.push_back(uint8_t(1 | ((x >> 13) & 255)));
        stream.push_back(uint8_t(1 | ((x >> 20) & 255)));
    };
    const uint32_t nfaThreshold = uint32_t(150e-6 * firmwareInfo.sampleFrequency + 0.5);
    const uint32_t nfaPeriod = uint32_t(1.25e-6 * firmwareInfo.sampleFrequency + 0.5);
    const uint32_t dummy = uint32_t(100e-6 * firmwareInfo.sampleFrequency + 0.5);
    auto add = [&](uint32_t value) {
        if (value == 0) return;
        if (value < 250) {
            stream.push_back(uint8_t(value));
        } else if (value > nfaThreshold) {
            stream.push_back(0xFF); stream.push_back(FLUXOP_SPACE); write28(value);
            stream.push_back(0xFF); stream.push_back(FLUXOP_ASTABLE); write28(nfaPeriod);
        } else if (uint32_t high = (value - 250) / 255; high < 5) {
            stream.push_back(uint8_t(250 + high));
            stream.push_back(uint8_t(1 + (value - 250) % 255));
        } else {
            stream.push_back(0xFF); stream.push_back(FLUXOP_SPACE); write28(value - 249);
            stream.push_back(249);
        }
    };
    for (auto value : intervals) add(value);
    add(dummy);
    stream.push_back(0);

    sendCommand({CMD_WRITE_FLUX, 4, uint8_t(cueAtIndex), uint8_t(terminateAtIndex)});
    port.writeAll(stream);
    port.readExactly(1, 3000); // sincronía: la placa ha terminado de escribir
    sendCommand({CMD_GET_FLUX_STATUS, 2});
}

FluxTrack Greaseweazle::readFlux(uint32_t ticks, uint16_t indexCount)
{
    sendCommand({CMD_READ_FLUX, 8, uint8_t(ticks), uint8_t(ticks >> 8),
                 uint8_t(ticks >> 16), uint8_t(ticks >> 24),
                 (uint8_t)(indexCount & 0xFF), (uint8_t)(indexCount >> 8)});

    // El stream termina con un byte 0 (ese valor no aparece en ningún otro sitio).
    std::vector<uint8_t> stream;
    while (stream.empty() || stream.back() != 0)
    {
        std::vector<uint8_t> chunk = port.readSome(3000);
        if (chunk.empty())
            throw std::runtime_error("Tiempo agotado leyendo la pista");
        if (stream.size() + chunk.size() > 512 * 1024)
            throw std::runtime_error("Stream de flujo demasiado largo");
        stream.insert(stream.end(), chunk.begin(), chunk.end());
    }

    // Comprobamos si hubo algún problema durante la lectura.
    sendCommand({CMD_GET_FLUX_STATUS, 2});

    return parseFluxStream(stream, firmwareInfo.sampleFrequency);
}

FluxTrack parseFluxStream(const std::vector<uint8_t>& stream, uint32_t sampleFrequency)
{
    if (stream.empty() || stream.back() != 0)
        throw std::runtime_error("Stream de flujo sin terminador");
    FluxTrack track;
    track.sampleFrequency = sampleFrequency;

    uint64_t timeOfLastFlux = 0;   // posición absoluta del último cambio de flujo
    uint32_t pendingTicks = 0;     // ticks acumulados que aún no forman un cambio de flujo
    size_t pos = 0;
    size_t end = stream.size() - 1; // el último byte es el 0 final

    // Los números de 28 bits van en 4 bytes, usando los 7 bits altos de cada uno.
    auto read28Bits = [&]() -> uint32_t {
        if (pos + 4 > end)
            throw std::runtime_error("Stream de flujo cortado");
        uint32_t value = (stream[pos] & 0xFE) >> 1;
        value += (uint32_t)(stream[pos + 1] & 0xFE) << 6;
        value += (uint32_t)(stream[pos + 2] & 0xFE) << 13;
        value += (uint32_t)(stream[pos + 3] & 0xFE) << 20;
        pos += 4;
        return value;
    };

    while (pos < end)
    {
        uint8_t byte = stream[pos++];

        if (byte == 0xFF)
        {
            if (pos == end) throw std::runtime_error("Stream de flujo cortado");
            uint8_t opcode = stream[pos++];
            if (opcode == FLUXOP_INDEX)
            {
                uint32_t offset = read28Bits();
                track.indexPositions.push_back(timeOfLastFlux + pendingTicks + offset);
            }
            else if (opcode == FLUXOP_SPACE)
            {
                pendingTicks += read28Bits();
            }
            else
            {
                throw std::runtime_error("Opcode desconocido en el stream de flujo");
            }
        }
        else
        {
            uint32_t interval;
            if (byte < 250)
            {
                interval = byte;
            }
            else
            {
                // 250..254: valor largo que ocupa dos bytes
                interval = 250 + (byte - 250) * 255;
                if (pos == end) throw std::runtime_error("Stream de flujo cortado");
                interval += stream[pos++] - 1;
            }
            interval += pendingTicks;
            pendingTicks = 0;

            track.fluxIntervals.push_back(interval);
            timeOfLastFlux += interval;
        }
    }

    return track;
}

} // namespace retro::gw
