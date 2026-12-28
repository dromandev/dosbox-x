// GwSerialPort.cc
// Copyright (C) 2026 DROMAN. GPL 2 or later, like DOSBox-X.

#include "GwSerialPort.hh"

#include <chrono>
#include <stdexcept>

#ifdef __linux__
// En Linux usamos termios2, que permite velocidades arbitrarias (10000 baudios).
// No se puede incluir <termios.h> a la vez que <asm/termbits.h>, por eso
// declaramos ioctl a mano en vez de incluir <sys/ioctl.h>.
#include <asm/termbits.h>
#include <asm/ioctls.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
extern "C" int ioctl(int fd, unsigned long request, ...);
#endif

namespace retro::gw {

SerialPort::~SerialPort()
{
    close();
}

#ifdef _WIN32
// ---------------------------------------------------------------- Windows

void SerialPort::open(const std::string& name)
{
    portName = name;

    // "COM10" o superior necesita el prefijo \\.\ ; con él funcionan todos.
    std::string fullName = "\\\\.\\" + name;
    handle = CreateFileA(fullName.c_str(), GENERIC_READ | GENERIC_WRITE,
                         0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        throw std::runtime_error("No se puede abrir " + name +
                                 " (error " + std::to_string(GetLastError()) + ")");

    DCB settings = {};
    settings.DCBlength = sizeof(settings);
    if (!GetCommState(handle, &settings))
        throw std::runtime_error("No se puede consultar el puerto " + name);
    settings.BaudRate = 9600;
    settings.ByteSize = 8;
    settings.Parity = NOPARITY;
    settings.StopBits = ONESTOPBIT;
    settings.fBinary = TRUE;
    settings.fOutxCtsFlow = FALSE;
    settings.fOutxDsrFlow = FALSE;
    settings.fDtrControl = DTR_CONTROL_ENABLE;
    settings.fRtsControl = RTS_CONTROL_ENABLE;
    settings.fOutX = FALSE;
    settings.fInX = FALSE;
    if (!SetCommState(handle, &settings))
        throw std::runtime_error("No se puede configurar " + name);
}

void SerialPort::close()
{
    if (handle != INVALID_HANDLE_VALUE)
    {
        CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }
}

bool SerialPort::isOpen() const
{
    return handle != INVALID_HANDLE_VALUE;
}

void SerialPort::setBaudRate(int baudRate)
{
    DCB settings = {};
    settings.DCBlength = sizeof(settings);
    if (!GetCommState(handle, &settings))
        throw std::runtime_error("No se puede consultar la velocidad del puerto");
    settings.BaudRate = baudRate;
    if (!SetCommState(handle, &settings))
        throw std::runtime_error("No se puede cambiar la velocidad del puerto");
}

void SerialPort::discardBuffers()
{
    PurgeComm(handle, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT);
}

void SerialPort::writeAll(const uint8_t* data, size_t length)
{
    size_t sent = 0;
    while (sent < length)
    {
        DWORD written = 0;
        if (!WriteFile(handle, data + sent, (DWORD)(length - sent), &written, nullptr) || written == 0)
            throw std::runtime_error("Error escribiendo en el puerto serie");
        sent += written;
    }
}

std::vector<uint8_t> SerialPort::readSome(int timeoutMs, size_t maxBytes)
{
    // Con esta combinación ReadFile vuelve en cuanto hay algún byte,
    // o tras 'timeoutMs' si no llega nada.
    COMMTIMEOUTS timeouts = {};
    timeouts.ReadIntervalTimeout = MAXDWORD;
    timeouts.ReadTotalTimeoutMultiplier = MAXDWORD;
    timeouts.ReadTotalTimeoutConstant = timeoutMs;
    timeouts.WriteTotalTimeoutConstant = 1000;
    if (!SetCommTimeouts(handle, &timeouts))
        throw std::runtime_error("No se puede configurar el tiempo de espera del puerto");

    std::vector<uint8_t> buffer(maxBytes);
    DWORD received = 0;
    if (!ReadFile(handle, buffer.data(), (DWORD)buffer.size(), &received, nullptr))
        throw std::runtime_error("Error leyendo del puerto serie");
    buffer.resize(received);
    return buffer;
}

#elif defined(__linux__)
// ---------------------------------------------------------------- Linux

void SerialPort::open(const std::string& name)
{
    portName = name;
    fileDescriptor = ::open(name.c_str(), O_RDWR | O_NOCTTY);
    if (fileDescriptor < 0)
        throw std::runtime_error("No se puede abrir " + name + ": " + std::strerror(errno));

    // Modo "raw": sin eco, sin traducir saltos de línea, 8 bits.
    struct termios2 settings;
    ioctl(fileDescriptor, TCGETS2, &settings);
    settings.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
    settings.c_oflag &= ~OPOST;
    settings.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    settings.c_cflag &= ~(CSIZE | PARENB | CSTOPB | CRTSCTS);
    settings.c_cflag |= CS8 | CLOCAL | CREAD;
    settings.c_cc[VMIN] = 0;
    settings.c_cc[VTIME] = 0;
    if (ioctl(fileDescriptor, TCSETS2, &settings) != 0)
        throw std::runtime_error("No se puede configurar " + name);

    setBaudRate(9600);
}

void SerialPort::close()
{
    if (fileDescriptor >= 0)
    {
        ::close(fileDescriptor);
        fileDescriptor = -1;
    }
}

bool SerialPort::isOpen() const
{
    return fileDescriptor >= 0;
}

void SerialPort::setBaudRate(int baudRate)
{
    struct termios2 settings;
    ioctl(fileDescriptor, TCGETS2, &settings);
    settings.c_cflag &= ~CBAUD;
    settings.c_cflag |= BOTHER;
    settings.c_ispeed = baudRate;
    settings.c_ospeed = baudRate;
    if (ioctl(fileDescriptor, TCSETS2, &settings) != 0)
        throw std::runtime_error("No se puede cambiar la velocidad del puerto");
}

void SerialPort::discardBuffers()
{
    ioctl(fileDescriptor, TCFLSH, TCIOFLUSH);
}

void SerialPort::writeAll(const uint8_t* data, size_t length)
{
    size_t sent = 0;
    while (sent < length)
    {
        ssize_t written = ::write(fileDescriptor, data + sent, length - sent);
        if (written < 0)
        {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            throw std::runtime_error(std::string("Error escribiendo en el puerto serie: ") +
                                     std::strerror(errno));
        }
        sent += written;
    }
}

std::vector<uint8_t> SerialPort::readSome(int timeoutMs, size_t maxBytes)
{
    struct pollfd waitInfo = {};
    waitInfo.fd = fileDescriptor;
    waitInfo.events = POLLIN;

    std::vector<uint8_t> buffer;
    int ready = poll(&waitInfo, 1, timeoutMs);
    if (ready <= 0)
        return buffer;

    buffer.resize(maxBytes);
    ssize_t received = ::read(fileDescriptor, buffer.data(), buffer.size());
    if (received < 0)
        throw std::runtime_error(std::string("Error leyendo del puerto serie: ") +
                                 std::strerror(errno));
    buffer.resize(received);
    return buffer;
}

#else
void SerialPort::open(const std::string&) { throw std::runtime_error("Unsupported serial port platform"); }
void SerialPort::close() {}
bool SerialPort::isOpen() const { return false; }
void SerialPort::setBaudRate(int) { throw std::runtime_error("Unsupported serial port platform"); }
void SerialPort::discardBuffers() {}
void SerialPort::writeAll(const uint8_t*, size_t) { throw std::runtime_error("Unsupported serial port platform"); }
std::vector<uint8_t> SerialPort::readSome(int, size_t) { throw std::runtime_error("Unsupported serial port platform"); }
#endif
// ---------------------------------------------------------------- Común

void SerialPort::writeAll(const std::vector<uint8_t>& data)
{
    writeAll(data.data(), data.size());
}

std::vector<uint8_t> SerialPort::readExactly(size_t length, int timeoutMs)
{
    std::vector<uint8_t> result;
    auto startTime = std::chrono::steady_clock::now();

    while (result.size() < length)
    {
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - startTime).count();
        int remainingMs = timeoutMs - (int)elapsed;
        if (remainingMs <= 0)
            throw std::runtime_error("Tiempo agotado esperando respuesta de la Greaseweazle");

        // Pedimos solo lo que falta, para no "comernos" bytes de la
        // siguiente respuesta.
        std::vector<uint8_t> chunk = readSome(remainingMs, length - result.size());
        result.insert(result.end(), chunk.begin(), chunk.end());
    }

    return result;
}

} // namespace retro::gw
