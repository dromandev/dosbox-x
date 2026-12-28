// GwMfm.hh
// Copyright (C) 2026 DROMAN. GPL 2 or later, like DOSBox-X.
// Paso de flujo magnético a bytes MFM y al revés, para discos DD (MSX, CPC, Spectrum +3) y HD (PC).
// Compartido con el parche de openMSX de RetroSystem. No depende de ningún emulador.

#pragma once

#include "GwDevice.hh"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace retro::gw {

// Una vuelta de la pista, empezando en el agujero de índice. 'idam' son las
// posiciones del byte FE de cada marca de dirección.
struct MfmTrack
{
	std::vector<uint8_t> data;
	std::vector<unsigned> idam;
};

// Celdas MFM de 2 µs nominales en una pista DD (250 kbit/s a 300 rpm).
constexpr unsigned NOMINAL_CELLS = 100000;

// El ritmo de la pista: cuánto dura una celda y cuántas caben en una vuelta.
// DD: 2 µs y 100000 a 300 rpm. HD (1,44 MB de PC): 1 µs y 200000.
struct MfmRate
{
	double cellSeconds;
	unsigned cells;
};
constexpr MfmRate RATE_DD{2e-6, NOMINAL_CELLS};
constexpr MfmRate RATE_HD{1e-6, 2 * NOMINAL_CELLS};

// Lectura que dura algo más de una vuelta, sin esperar al índice.
constexpr double FAST_READ_REVOLUTIONS = 1.15;

// Convierte una lectura en una vuelta completa desde el índice. Con dos pulsos
// de índice usa la vuelta entre ambos. Con uno solo empalma el final de la
// lectura con su principio en el hueco que precede a una marca de dirección
// que aparezca dos veces. Devuelve nullopt si no puede hacerlo con seguridad;
// entonces 'unformatted' dice si es porque la lectura no tiene ninguna marca.
std::optional<MfmTrack> decodeRotation(const FluxTrack& flux, bool* unformatted = nullptr, MfmRate rate = RATE_DD);

// Codifica una vuelta en intervalos de flujo para la escritura, añadiendo
// 'padBytes' bytes 4E al final para cubrir una vuelta algo más lenta.
std::vector<uint32_t> encodeTrack(std::span<const uint8_t> data, uint32_t sampleFrequency, unsigned padBytes, MfmRate rate = RATE_DD);

// La precompensación de escritura de las controladoras de PC, solo para alta
// densidad: dos cambios de flujo muy juntos se apartan al grabarlos, así que cada
// uno se graba un pelo arrimado al vecino que tiene más cerca. Los 100 ns están
// medidos con un disco real, de la pista 1 a la 79. En doble densidad no hace falta.
constexpr double PRECOMPENSATION_SECONDS = 100e-9;
[[nodiscard]] std::vector<uint32_t> precompensate(const std::vector<uint32_t>& intervals, uint32_t sampleFrequency, MfmRate rate);

} // namespace retro::gw
