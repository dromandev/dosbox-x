// GwSerialPort.hh
// Copyright (C) 2026 DROMAN. GPL 2 or later, like DOSBox-X.
// Puerto serie mínimo para hablar con la Greaseweazle.
// Funciona en Windows ("COM8") y en Linux ("/dev/ttyACM0").

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace retro::gw {

class SerialPort
{
public:
    SerialPort() = default;
    ~SerialPort();
    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;

    // Abre el puerto. Lanza std::runtime_error si falla.
    void open(const std::string& portName);
    void close();
    bool isOpen() const;

    // Cambia la velocidad. La Greaseweazle usa velocidades "especiales"
    // (10000 baudios) como señal para reiniciar la comunicación.
    void setBaudRate(int baudRate);

    // Vacía lo que haya pendiente de enviar o recibir.
    void discardBuffers();

    void writeAll(const uint8_t* data, size_t length);
    void writeAll(const std::vector<uint8_t>& data);

    // Lee exactamente 'length' bytes. Lanza error si pasa el tiempo límite.
    std::vector<uint8_t> readExactly(size_t length, int timeoutMs = 5000);

    // Lee lo que haya disponible (al menos 1 byte y como mucho 'maxBytes').
    // Devuelve vacío si no llega nada en 'timeoutMs'.
    std::vector<uint8_t> readSome(int timeoutMs, size_t maxBytes = 65536);

private:
    std::string portName;

#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
#else
    int fileDescriptor = -1;
#endif
};

} // namespace retro::gw
