// GwDevice.hh
// Copyright (C) 2026 DROMAN. GPL 2 or later, like DOSBox-X.
// Comandos básicos del protocolo USB de la Greaseweazle.
// Referencia: greaseweazle/src/greaseweazle/usb.py (Keir Fraser, dominio público).

#pragma once

#include "GwSerialPort.hh"

#include <cstdint>
#include <string>
#include <vector>

namespace retro::gw {

// Lo que devuelve una lectura de pista: los tiempos entre cambios de flujo
// magnético y en qué momento pasó el agujero de índice.
struct FluxTrack
{
    uint32_t sampleFrequency = 0;          // ticks por segundo (72 MHz en la V4.1)
    std::vector<uint32_t> fluxIntervals;   // ticks entre un cambio de flujo y el siguiente
    std::vector<uint64_t> indexPositions;  // posición absoluta (en ticks) de cada pulso de índice
};

struct FirmwareInfo
{
    int major = 0;
    int minor = 0;
    bool isMainFirmware = false;
    int maxCommand = 0;
    uint32_t sampleFrequency = 0;
    int hardwareModel = 0;
    int hardwareSubmodel = 0;
    int usbSpeed = 0;
    int mcuMhz = 0;
    int mcuSramKb = 0;
};

// Cómo está cableada la unidad. Con el cable de PC (el del cruce) la unidad
// es la "A" del bus IBM PC.
enum class BusType : uint8_t
{
    IbmPc = 1,
    Shugart = 2
};

class Greaseweazle
{
public:
    void open(const std::string& name);
    void close();

    const FirmwareInfo& firmware() const { return firmwareInfo; }

    void setBusType(BusType bus);
    void selectDrive(int unit);
    void deselectDrive();
    void setMotor(int unit, bool on);

    // Mueve el cabezal al cilindro indicado y elige la cara (0 o 1).
    void seek(int cylinder, int head);

    // Lee la pista actual durante 'revolutions' vueltas completas.
    FluxTrack readTrack(int revolutions);

    // Lee desde ya, sin esperar al índice, durante 'ticks' muestras.
    // maxIndex = 0 no corta por índices.
    FluxTrack readFlux(uint32_t ticks, uint16_t maxIndex);

    // Escribe los intervalos (en ticks) desde el índice hasta el índice siguiente.
    void writeFlux(const std::vector<uint32_t>& intervals, bool cueAtIndex, bool terminateAtIndex);

    // Nivel de un pin del bus (26 = TRK0, 28 = WRPROT, 34 = DSKCHG). true = alto.
    bool getPin(uint8_t pin);

    // Paso hacia fuera desde la pista 0, sin mover el cabezal: borra DSKCHG si hay disco.
    void noClickStep();

    // Retardos del firmware: paso en microsegundos, asentamiento y motor en milisegundos.
    struct Delays { uint16_t select = 0, step = 0, settle = 0, motor = 0, watchdog = 0; };
    Delays getDelays();
    void setDelays(const Delays& delays);

    bool isOpen() const { return port.isOpen(); }

private:
    void resetCommunication();
    void sendCommand(const std::vector<uint8_t>& command);

    SerialPort port;
    std::string portName;
    FirmwareInfo firmwareInfo;
};

// Convierte los bytes que manda la Greaseweazle en tiempos de flujo.
// Está separado para poder probarlo sin hardware.
FluxTrack parseFluxStream(const std::vector<uint8_t>& stream, uint32_t sampleFrequency);

} // namespace retro::gw
