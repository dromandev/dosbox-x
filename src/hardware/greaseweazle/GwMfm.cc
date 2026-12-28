// GwMfm.cc
// Copyright (C) 2026 DROMAN. GPL 2 or later, like DOSBox-X.

#include "GwMfm.hh"

#include <algorithm>
#include <array>
#include <cmath>

namespace retro::gw {

namespace {

constexpr uint64_t SYNC_A1 = 0x448944894489; // A1 A1 A1 sin el reloj que falta
constexpr uint64_t SYNC_C2 = 0x522452245224; // C2 C2 C2 sin el reloj que falta
constexpr uint64_t SYNC_MASK = 0xffffffffffff;
// Empalme a 700 celdas (44 bytes) de las A1: cae en el hueco 4E del sector
// anterior, donde unas celdas de más o de menos no afectan a ningún dato.
constexpr size_t SPLICE_BEFORE_MARK = 700;

struct Cells
{
	std::vector<uint8_t> bits;
	std::vector<size_t> index; // celda en la que pasa cada pulso de índice
};

// El PLL sigue la velocidad del motor. Cada índice se convierte en el número
// de celdas que lleva producidas el PLL hasta ese instante.
Cells toCells(const FluxTrack& flux, MfmRate rate)
{
	const size_t maxCells = 4 * size_t(rate.cells);
	Cells result;
	if (flux.sampleFrequency == 0) return result;
	const double nominal = rate.cellSeconds * flux.sampleFrequency;
	double clock = nominal;
	double phase = 0;
	uint64_t ticks = 0;
	result.bits.reserve(size_t(1.3 * rate.cells));
	size_t nextIndex = 0;
	const auto& index = flux.indexPositions;
	for (auto interval : flux.fluxIntervals) {
		phase += interval;
		auto cells = size_t(std::max(0.0, std::floor(phase / clock + 0.5)));
		if (result.bits.size() + cells > maxCells) break;
		while (nextIndex < index.size() && index[nextIndex] <= ticks + interval) {
			auto elapsed = index[nextIndex] - ticks;
			result.index.push_back(result.bits.size() + (elapsed * cells + interval / 2) / std::max(interval, 1u));
			++nextIndex;
		}
		ticks += interval;
		if (cells == 0) continue;
		result.bits.insert(result.bits.end(), cells - 1, 0);
		result.bits.push_back(1);
		phase -= double(cells) * clock;
		clock += 0.05 * (cells <= 4 ? phase : nominal - clock);
		clock = std::clamp(clock, 0.9 * nominal, 1.1 * nominal);
		phase *= 0.4;
	}
	// Al terminar puede faltar el flujo que sigue al último índice.
	while (nextIndex < index.size()) {
		auto gap = index[nextIndex] > ticks ? index[nextIndex] - ticks : 0;
		if (gap > flux.sampleFrequency / 3) break;
		result.index.push_back(result.bits.size() + size_t(std::round(double(gap) / clock)));
		++nextIndex;
	}
	return result;
}

// Cada marca real vuelve a alinear los bytes. Los rellenos, CRC y marcas se
// conservan incluso si el sector tiene un error o un número repetido.
MfmTrack toBytes(std::span<const uint8_t> rotation)
{
	const auto byteCount = unsigned((rotation.size() + 8) / 16);
	const int bitCount = int(rotation.size());
	auto bitAt = [&](int pos) {
		int offset = pos % bitCount;
		return rotation[offset < 0 ? offset + bitCount : offset];
	};
	auto byteAt = [&](int pos) {
		uint8_t result = 0;
		for (int b = 1; b < 16; b += 2) result = uint8_t((result << 1) | bitAt(pos + b));
		return result;
	};

	std::vector<std::optional<int>> alignment(byteCount);
	std::vector<bool> idam(byteCount);
	std::optional<int> firstAlignment;
	uint64_t sync = 0;
	for (int pos = -47; pos < bitCount; ++pos) {
		sync = ((sync << 1) | bitAt(pos + 47)) & SYNC_MASK;
		if (pos < 0 || (sync != SYNC_A1 && sync != SYNC_C2)) continue;
		uint8_t mark = byteAt(pos + 48);
		bool address = sync == SYNC_A1 && mark == 0xfe;
		bool data = sync == SYNC_A1 && (mark == 0xfb || mark == 0xf8);
		bool trackIndex = sync == SYNC_C2 && mark == 0xfc;
		if (!address && !data && !trackIndex) continue;
		unsigned slot = unsigned((pos + 8) / 16);
		int shift = pos - int(slot * 16);
		alignment[slot % byteCount] = shift;
		if (!firstAlignment) firstAlignment = shift;
		if (address) idam[(slot + 3) % byteCount] = true;
	}
	MfmTrack result;
	result.data.resize(byteCount);
	int shift = firstAlignment.value_or(0);
	for (unsigned slot = 0; slot < byteCount; ++slot) {
		if (alignment[slot]) shift = *alignment[slot];
		result.data[slot] = byteAt(int(slot * 16) + shift);
		if (idam[slot]) result.idam.push_back(slot);
	}
	return result;
}

struct AddressMark
{
	size_t cell; // primera celda de las tres A1
	uint32_t id; // cilindro, cara, sector y tamaño
};

std::vector<AddressMark> findAddressMarks(std::span<const uint8_t> bits)
{
	std::vector<AddressMark> marks;
	auto byteAt = [&](size_t pos) {
		uint8_t result = 0;
		for (size_t b = 1; b < 16; b += 2) result = uint8_t((result << 1) | bits[pos + b]);
		return result;
	};
	uint64_t sync = 0;
	for (size_t pos = 0; pos + 16 * 6 < bits.size(); ++pos) {
		sync = ((sync << 1) | bits[pos]) & SYNC_MASK;
		if (pos < 47 || sync != SYNC_A1) continue;
		size_t start = pos - 47;
		if (byteAt(start + 48) != 0xfe) continue;
		uint32_t id = 0;
		for (size_t i = 0; i < 4; ++i) id = (id << 8) | byteAt(start + 64 + 16 * i);
		marks.push_back({start, id});
	}
	return marks;
}

} // namespace

std::optional<MfmTrack> decodeRotation(const FluxTrack& flux, bool* unformatted, MfmRate rate)
{
	if (unformatted) *unformatted = false;
	auto cells = toCells(flux, rate);
	const auto& bits = cells.bits;
	if (cells.index.empty()) return std::nullopt;
	const size_t first = cells.index[0];
	if (cells.index.size() >= 2) {
		size_t length = cells.index[1] - first;
		if (length < rate.cells * 8 / 10 || length > rate.cells * 12 / 10) return std::nullopt;
		return toBytes(std::span(bits).subspan(first, length));
	}

	// Un solo índice: la misma marca aparece al principio y una vuelta después.
	auto marks = findAddressMarks(bits);
	if (unformatted) *unformatted = marks.empty();
	for (const auto& early : marks) {
		if (early.cell < SPLICE_BEFORE_MARK + 100 || early.cell > first + SPLICE_BEFORE_MARK) continue;
		for (const auto& late : marks) {
			if (late.id != early.id || late.cell <= early.cell) continue;
			size_t length = late.cell - early.cell;
			if (length < rate.cells * 96 / 100 || length > rate.cells * 104 / 100) continue;
			size_t splice = late.cell - SPLICE_BEFORE_MARK;
			std::vector<uint8_t> rotation;
			rotation.reserve(length);
			rotation.insert(rotation.end(), bits.begin() + ptrdiff_t(first), bits.begin() + ptrdiff_t(splice));
			rotation.insert(rotation.end(), bits.begin() + ptrdiff_t(splice - length), bits.begin() + ptrdiff_t(first));
			return toBytes(rotation);
		}
	}
	return std::nullopt;
}

std::vector<uint32_t> encodeTrack(std::span<const uint8_t> data, uint32_t sampleFrequency, unsigned padBytes, MfmRate rate)
{
	const size_t n = data.size();
	// Las A1 y C2 de las marcas se escriben sin uno de sus relojes. Solo cuentan
	// las que siguen a los ceros de sincronía y preceden a un tipo de marca, para
	// no tocar datos de usuario que contengan esos mismos bytes.
	enum : uint8_t { NORMAL, MARK_A1, MARK_C2 };
	std::vector<uint8_t> kind(n, NORMAL);
	for (size_t i = 1; i + 3 < n; ++i) {
		if (data[i - 1] != 0x00) continue;
		uint8_t mark = data[i + 3];
		if (data[i] == 0xa1 && data[i + 1] == 0xa1 && data[i + 2] == 0xa1 &&
		    (mark == 0xfe || mark == 0xfb || mark == 0xf8 || mark == 0xf9 || mark == 0xfa)) {
			kind[i] = kind[i + 1] = kind[i + 2] = MARK_A1;
		} else if (data[i] == 0xc2 && data[i + 1] == 0xc2 && data[i + 2] == 0xc2 && mark == 0xfc) {
			kind[i] = kind[i + 1] = kind[i + 2] = MARK_C2;
		}
	}

	std::vector<uint32_t> intervals;
	intervals.reserve((n + padBytes) * 8);
	const double cellTicks = rate.cellSeconds * sampleFrequency;
	uint64_t cell = 0, lastFlux = 0;
	auto emit = [&](uint16_t pattern) {
		for (int b = 15; b >= 0; --b, ++cell) {
			if (!((pattern >> b) & 1)) continue;
			auto now = uint64_t(std::llround(double(cell) * cellTicks));
			auto then = uint64_t(std::llround(double(lastFlux) * cellTicks));
			intervals.push_back(uint32_t(now - then));
			lastFlux = cell;
		}
	};
	bool previous = false;
	auto encode = [&](uint8_t byte) {
		uint16_t pattern = 0;
		for (int b = 7; b >= 0; --b) {
			bool bit = (byte >> b) & 1;
			bool clock = !previous && !bit;
			pattern = uint16_t((pattern << 2) | (clock ? 2 : 0) | (bit ? 1 : 0));
			previous = bit;
		}
		emit(pattern);
	};
	for (size_t i = 0; i < n; ++i) {
		switch (kind[i]) {
		case MARK_A1: emit(0x4489); previous = true; break;
		case MARK_C2: emit(0x5224); previous = false; break;
		default: encode(data[i]);
		}
	}
	for (unsigned i = 0; i < padBytes; ++i) encode(0x4e);
	return intervals;
}

std::vector<uint32_t> precompensate(const std::vector<uint32_t>& intervals, uint32_t sampleFrequency, MfmRate rate)
{
	const double cell = rate.cellSeconds * sampleFrequency;
	const auto move = int64_t(std::llround(PRECOMPENSATION_SECONDS * sampleFrequency));
	std::vector<uint32_t> result;
	result.reserve(intervals.size());
	int64_t before = 0; // lo que se ha movido el cambio anterior
	for (size_t i = 0; i < intervals.size(); ++i) {
		int64_t now = 0;
		// Los de menos de dos celdas no son MFM: el primero de la pista puede ser cero.
		if (i + 1 < intervals.size() && intervals[i] > 1.5 * cell && intervals[i + 1] > 1.5 * cell) {
			double difference = double(intervals[i + 1]) - double(intervals[i]);
			now = difference > cell / 2 ? -move : difference < -cell / 2 ? move : 0;
		}
		result.push_back(uint32_t(int64_t(intervals[i]) + now - before));
		before = now;
	}
	return result;
}

} // namespace retro::gw
