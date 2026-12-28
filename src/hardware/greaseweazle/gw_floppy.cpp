// gw_floppy.cpp
// Copyright (C) 2026 DROMAN. GPL 2 or later, like DOSBox-X.
// La disquetera de PC con la Greaseweazle. DOSBox-X pide sectores; aquí se lee la pista
// entera la primera vez que se pide uno suyo, y mientras se usa el disco, un hilo lee el
// resto por adelantado. Lo que se graba cambia su pista en la caché y, cuando lleva
// 300 ms sin cambios, se graba de índice a índice y se relee para comprobarla.
//
// Sigue al de ZEsarUX (gw_dsk.cc), con discos DD (720 KB, 360 KB) y HD (1,44 MB, 1,2 MB)
// y las dos caras. DOSBox-X no tiene motor de disquetera: se enciende al usar el disco y
// se apaga 2 s después de dejar de usarlo.
// Parte de RetroSystem. GPL 2 o posterior, como DOSBox-X.

#include "gw_floppy.h"
#include "GwMfm.hh"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <vector>

namespace retro::gw {

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr int CYLINDERS = 84;                 // algunas unidades llegan algo más allá de la 79
constexpr int TRACKS = CYLINDERS * 2;
constexpr uint8_t PIN_WRPROT = 28, PIN_DSKCHG = 34;
constexpr int GAP3 = 0x54;
constexpr auto MOTOR_OFF_DELAY = 2s;          // sin pedir nada, se para el motor
constexpr auto KEEP_ALIVE = 3s;               // el firmware para el motor a los 10 s sin órdenes
constexpr auto WRITE_DELAY = 300ms;           // sin cambios en la pista antes de grabarla
constexpr auto PROBE_INTERVAL = 1500ms;       // sin disco, cada cuánto se mira si lo hay
constexpr auto IDLE_POLL = 200ms;
constexpr unsigned WRITE_PAD = 160;
constexpr int WRITE_ATTEMPTS = 3;

// Con RETRO_GW_TRACE=archivo se anota cada operación con su hora, para medir.
struct TraceFile
{
	FILE* file = nullptr;
	Clock::time_point start = Clock::now();
	std::mutex mutex;
	TraceFile()
	{
		if (const char* path = std::getenv("RETRO_GW_TRACE"); path && *path) file = std::fopen(path, "a");
	}
};

TraceFile& traceFile()
{
	static TraceFile instance;
	return instance;
}

template<typename... Args>
void trace(const char* format, Args... args)
{
	auto& out = traceFile();
	if (!out.file) return;
	std::scoped_lock lock(out.mutex);
	std::fprintf(out.file, "%8.1f ", std::chrono::duration<double, std::milli>(Clock::now() - out.start).count());
	std::fprintf(out.file, format, args...);
	std::fputc('\n', out.file);
	std::fflush(out.file);
}

double msSince(Clock::time_point t)
{
	return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

uint16_t crc16(uint16_t crc, uint8_t value)
{
	crc ^= uint16_t(value << 8);
	for (int i = 0; i < 8; ++i) crc = uint16_t(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
	return crc;
}

uint16_t markCrc(uint8_t mark)
{
	uint16_t crc = 0xffff;
	for (uint8_t b : {uint8_t(0xa1), uint8_t(0xa1), uint8_t(0xa1), mark}) crc = crc16(crc, b);
	return crc;
}

struct Sector
{
	uint8_t c = 0, h = 0, r = 0, n = 0;
	bool noData = false, bad = false, deleted = false;
	std::vector<uint8_t> data;
};

// Los sectores de una vuelta, en el orden en que pasan bajo el cabezal.
std::vector<Sector> parseTrack(const MfmTrack& track)
{
	std::vector<Sector> out;
	const size_t n = track.data.size();
	if (n < 16) return out;
	auto at = [&](size_t i) { return track.data[i % n]; };
	auto isMark = [&](size_t k, std::initializer_list<uint8_t> kinds) {
		if (at(k) != 0xa1 || at(k + 1) != 0xa1 || at(k + 2) != 0xa1) return false;
		return std::find(kinds.begin(), kinds.end(), at(k + 3)) != kinds.end();
	};
	for (unsigned fe : track.idam) {
		uint16_t crc = markCrc(0xfe);
		uint8_t id[4];
		for (int i = 0; i < 4; ++i) crc = crc16(crc, id[i] = at(fe + 1 + i));
		if (((at(fe + 5) << 8) | at(fe + 6)) != crc) continue;
		Sector s;
		s.c = id[0]; s.h = id[1]; s.r = id[2]; s.n = id[3];
		std::optional<size_t> mark;
		for (size_t k = fe + 7; k < fe + 7 + 60; ++k) {
			if (isMark(k, {0xfb, 0xf8})) { mark = k; break; }
			if (isMark(k, {0xfe})) break;
		}
		if (!mark) {
			s.noData = true;
			out.push_back(std::move(s));
			continue;
		}
		s.deleted = at(*mark + 3) == 0xf8;
		size_t size = std::min(size_t(128) << std::min<int>(s.n, 7), n - 8);
		uint16_t dataCrc = markCrc(at(*mark + 3));
		s.data.resize(size);
		for (size_t i = 0; i < size; ++i) dataCrc = crc16(dataCrc, s.data[i] = at(*mark + 4 + i));
		s.bad = ((at(*mark + 4 + size) << 8) | at(*mark + 5 + size)) != dataCrc;
		// Si el mismo sector sale dos veces (la vuelta empalmada), vale el bueno
		auto twin = std::find_if(out.begin(), out.end(), [&](const Sector& o) { return o.r == s.r && o.h == s.h && o.c == s.c; });
		if (twin != out.end()) {
			if (twin->bad && !s.bad) *twin = std::move(s);
			continue;
		}
		out.push_back(std::move(s));
	}
	return out;
}

int badSectors(const std::vector<Sector>& sectors)
{
	return int(std::count_if(sectors.begin(), sectors.end(), [](const Sector& s) { return s.bad || s.noData; }));
}

// La pista como bytes MFM de una vuelta, con el formato IBM de un PC.
std::vector<uint8_t> buildTrack(const std::vector<Sector>& sectors, int trackBytes)
{
	auto build = [&](int gap) {
		std::vector<uint8_t> t;
		t.reserve(size_t(trackBytes));
		auto put = [&](uint8_t b, int count) { t.insert(t.end(), size_t(count), b); };
		put(0x4e, 80); put(0x00, 12); put(0xc2, 3); put(0xfc, 1); put(0x4e, 50);
		for (const auto& s : sectors) {
			put(0x00, 12); put(0xa1, 3); put(0xfe, 1);
			uint16_t crc = markCrc(0xfe);
			for (uint8_t b : {s.c, s.h, s.r, s.n}) { t.push_back(b); crc = crc16(crc, b); }
			t.push_back(uint8_t(crc >> 8)); t.push_back(uint8_t(crc));
			put(0x4e, 22);
			if (s.noData) { put(0x4e, gap); continue; }
			uint8_t mark = s.deleted ? 0xf8 : 0xfb;
			put(0x00, 12); put(0xa1, 3); t.push_back(mark);
			uint16_t dataCrc = markCrc(mark);
			for (uint8_t b : s.data) { t.push_back(b); dataCrc = crc16(dataCrc, b); }
			t.push_back(uint8_t(dataCrc >> 8)); t.push_back(uint8_t(dataCrc));
			put(0x4e, gap);
		}
		return t;
	};
	int gap = GAP3;
	auto t = build(gap);
	if (int(t.size()) > trackBytes && !sectors.empty()) {
		int excess = int(t.size()) - trackBytes;
		gap -= (excess + int(sectors.size()) - 1) / int(sectors.size());
		if (gap < 1) return {};
		t = build(gap);
	}
	if (int(t.size()) < trackBytes) t.insert(t.end(), size_t(trackBytes) - t.size(), 0x4e);
	return t;
}

// ¿Están en el disco todos los sectores con datos de la pista grabada?
bool sameSectors(const std::vector<Sector>& written, const std::vector<Sector>& back)
{
	for (const auto& s : written) {
		if (s.noData) continue;
		auto found = std::find_if(back.begin(), back.end(), [&](const Sector& b) {
			return b.c == s.c && b.h == s.h && b.r == s.r && b.n == s.n && !b.bad && b.data == s.data;
		});
		if (found == back.end()) return false;
	}
	return true;
}

int trackIndex(int cylinder, int head) { return cylinder * 2 + head; }

class Drive final : public FloppyDrive
{
public:
	explicit Drive(std::string port_) : port(std::move(port_)) {}

	~Drive() override { stop(); }

	void start()
	{
		auto t0 = Clock::now();
		connect();
		trace("connect %s: %.0f ms", port.c_str(), msSince(t0));
		worker = std::jthread([this](std::stop_token stopToken) { run(stopToken); });
		// La pista 0 dice si hay disco, de qué densidad es y, con el sector de arranque, cómo es
		ensure(0);
	}

	Geometry geometry() const override
	{
		std::scoped_lock lock(mutex);
		return shape;
	}

	bool present() const override { return !absent.load(); }

	Result read(int cylinder, int head, int sector, uint8_t* data, int size) override
	{
		if (cylinder < 0 || cylinder >= CYLINDERS || head < 0 || head > 1) return Result::NotFound;
		int track = trackIndex(cylinder, head);
		ensure(track);
		std::scoped_lock lock(mutex);
		if (absent) return Result::NoDisk;
		for (const auto& s : sectors[track]) {
			if (s.r != sector || s.noData) continue;
			std::memset(data, 0, size_t(size));
			std::memcpy(data, s.data.data(), std::min(size_t(size), s.data.size()));
			return s.bad ? Result::DataError : Result::Ok;
		}
		return Result::NotFound;
	}

	Result write(int cylinder, int head, int sector, const uint8_t* data, int size) override
	{
		if (cylinder < 0 || cylinder >= CYLINDERS || head < 0 || head > 1) return Result::NotFound;
		int track = trackIndex(cylinder, head);
		ensure(track);
		std::scoped_lock lock(mutex);
		if (absent) return Result::NoDisk;
		if (writeProtected) return Result::WriteProtected;
		for (auto& s : sectors[track]) {
			if (s.r != sector) continue;
			size_t length = size_t(128) << std::min<int>(s.n, 7);
			s.data.assign(data, data + std::min(length, size_t(size)));
			s.data.resize(length, 0);
			s.noData = s.bad = s.deleted = false;
			if (generation[track]++ == saved[track]) trace("write c%d h%d queued", cylinder, head);
			lastWrite[track] = Clock::now();
			changed.notify_all();
			return Result::Ok;
		}
		return Result::NotFound;
	}

	bool takeChange() override { return diskChanged.exchange(false); }

	void flush() override
	{
		std::unique_lock lock(mutex);
		flushing = true;
		changed.notify_all();
		changed.wait_for(lock, 60s, [&] { return !anyPendingWrite() || absent; });
		flushing = false;
	}

	std::atomic<bool> writeProtected{false};
	std::atomic<bool> absent{false};
	std::atomic<bool> verified{false};    // DSKCHG mirada desde que arrancó el motor
	std::atomic<bool> diskChanged{false};

private:
	enum class Job { READ, WRITE, PROBE, WAKE, PREFETCH };

	void stop()
	{
		if (!worker.joinable()) return;
		{
			std::scoped_lock lock(mutex);
			flushing = true;
		}
		changed.notify_all();
		worker.request_stop();
		worker.join();
		try {
			if (device && spinning) device->setMotor(0, false);
			if (device) device->deselectDrive();
		} catch (const std::exception&) {}
		device.reset();
	}

	void ensure(int track)
	{
		lastAccess.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
		if (verified.load(std::memory_order_acquire) && loaded[track].load(std::memory_order_acquire)) return;
		std::unique_lock lock(mutex);
		if (absent && checkedOnce) {
			if (!loaded[track]) markEmpty(track);
			return;
		}
		auto t0 = Clock::now();
		requested = track;
		cursor = track + 1;
		changed.notify_all();
		auto ready = [&] { return (absent && checkedOnce) || (verified && loaded[track].load()); };
		if (!changed.wait_for(lock, 15s, ready) && !loaded[track]) markEmpty(track);
		if (absent && !loaded[track]) markEmpty(track);
		trace("read c%d h%d: waited %.0f ms", track / 2, track % 2, msSince(t0));
	}

	void markEmpty(int track)
	{
		sectors[track].clear();
		loaded[track].store(true, std::memory_order_release);
		if (requested == track) requested = -1;
	}

	void invalidate(const char* why)
	{
		int dropped = 0;
		for (int t = 0; t < TRACKS; ++t) {
			if (generation[t] != saved[t]) ++dropped;
			saved[t] = generation[t];
			loaded[t].store(false, std::memory_order_release);
			sectors[t].clear();
		}
		knowsShape = false;
		diskChanged = true;
		trace("cache cleared (%s)%s", why, dropped ? ", pending writes dropped" : "");
		if (dropped) std::fprintf(stderr, "Greaseweazle: se ha cambiado el disco con %d pistas sin grabar\n", dropped);
	}

	bool pendingWrite(Clock::time_point now, int& track) const
	{
		track = -1;
		for (int t = 0; t < TRACKS; ++t) {
			if (generation[t] == saved[t]) continue;
			if (!flushing && now - lastWrite[t] < WRITE_DELAY) continue;
			if (track < 0 || lastWrite[t] < lastWrite[track]) track = t;
		}
		return track >= 0;
	}

	bool anyPendingWrite() const
	{
		for (int t = 0; t < TRACKS; ++t) if (generation[t] != saved[t]) return true;
		return false;
	}

	bool active(Clock::time_point now) const
	{
		auto last = Clock::time_point(Clock::duration(lastAccess.load(std::memory_order_relaxed)));
		return now - last < MOTOR_OFF_DELAY;
	}

	// Mientras se usa el disco, lo que falta de él, empezando por detrás de lo último pedido
	std::optional<int> nextPrefetch(Clock::time_point now) const
	{
		if (absent || !knowsShape || !active(now)) return std::nullopt;
		int limit = std::min(TRACKS, shape.cylinders * shape.heads == 0 ? TRACKS : shape.cylinders * 2);
		for (int i = 0; i < limit; ++i) {
			int t = (cursor + i) % limit;
			if (t % 2 >= shape.heads) continue;
			if (!loaded[t].load(std::memory_order_relaxed)) return t;
		}
		return std::nullopt;
	}

	void connect()
	{
		for (int attempt = 1; ; ++attempt) {
			try {
				device = std::make_unique<Greaseweazle>();
				device->open(port);
				device->setBusType(BusType::IbmPc);
				device->selectDrive(0);
				return;
			} catch (const std::exception&) {
				device.reset();
				if (attempt == 10) throw;
				std::this_thread::sleep_for(200ms);
			}
		}
	}

	// DSKCHG: si está activa, un paso sin mover el cabezal la borra cuando hay disco.
	// Devuelve si hay disco y si ha cambiado. Si la unidad no tiene esa señal, se
	// confía en el índice y se deja de mirar.
	std::pair<bool, bool> checkLine()
	{
		device->selectDrive(0);
		if (ignoreLine) return {true, false};
		if (device->getPin(PIN_DSKCHG)) return {true, false};
		device->seek(0, 0);
		device->noClickStep();
		if (device->getPin(PIN_DSKCHG)) {
			lineWorks = true;
			return {true, true};
		}
		if (!lineWorks && spinning) {
			auto flux = device->readFlux(device->firmware().sampleFrequency / 4, 0);
			if (!flux.indexPositions.empty()) {
				ignoreLine = true;
				trace("DSKCHG never clears but there is an index: ignoring the line");
				return {true, true};
			}
		}
		return {false, true};
	}

	void spinUp()
	{
		if (spinning) return;
		device->selectDrive(0);
		device->setMotor(0, true);
		spinning = true;
		trace("motor on");
	}

	void stopMotor()
	{
		if (!spinning) return;
		spinning = false;
		verified = false;
		try {
			device->setMotor(0, false);
			device->deselectDrive();
		} catch (const std::exception&) {}
		trace("motor off");
	}

	std::vector<Sector> readWith(const FluxTrack& flux, MfmRate with, bool* unformatted)
	{
		if (auto rotation = decodeRotation(flux, unformatted, with)) return parseTrack(*rotation);
		return {};
	}

	// Lee una pista. Si no sale nada con la densidad de este disco, prueba con la otra.
	std::vector<Sector> readTrack(int track, bool& highDensity)
	{
		device->seek(track / 2, track % 2);
		auto ticks = uint32_t(device->firmware().sampleFrequency / 5 * FAST_READ_REVOLUTIONS);
		auto flux = device->readFlux(ticks, 0);
		if (flux.indexPositions.empty()) throw std::runtime_error("no index");
		bool unformatted = false;
		auto sectors = readWith(flux, highDensity ? RATE_HD : RATE_DD, &unformatted);
		if (sectors.empty()) {
			bool other = false;
			auto again = readWith(flux, highDensity ? RATE_DD : RATE_HD, &other);
			if (!again.empty()) {
				highDensity = !highDensity;
				trace("c%d h%d: %s", track / 2, track % 2, highDensity ? "HD" : "DD");
				sectors = std::move(again);
			}
		}
		if (!sectors.empty() && !badSectors(sectors)) return sectors;
		if (sectors.empty() && unformatted) return {};
		// Sector dañado o formato raro: una vuelta completa entre índices, y se queda con lo mejor
		flux = device->readTrack(1);
		auto again = readWith(flux, highDensity ? RATE_HD : RATE_DD, nullptr);
		if (sectors.empty() || (!again.empty() && badSectors(again) <= badSectors(sectors))) sectors = std::move(again);
		return sectors;
	}

	// Graba la pista y la relee. Devuelve un mensaje si no se ha podido.
	std::string writeTrack(int track, const std::vector<Sector>& copy, bool highDensity)
	{
		if (!device->getPin(PIN_WRPROT)) {
			writeProtected = true;
			return "write protected";
		}
		auto bytes = buildTrack(copy, highDensity ? 12500 : 6250);
		if (bytes.empty()) return "track does not fit";
		auto rate = highDensity ? RATE_HD : RATE_DD;
		auto flux = encodeTrack(bytes, device->firmware().sampleFrequency, highDensity ? 2 * WRITE_PAD : WRITE_PAD, rate);
		if (highDensity) flux = precompensate(flux, device->firmware().sampleFrequency, rate);
		auto ticks = uint32_t(device->firmware().sampleFrequency / 5 * FAST_READ_REVOLUTIONS);
		for (int attempt = 1; attempt <= WRITE_ATTEMPTS; ++attempt) {
			device->seek(track / 2, track % 2);
			device->writeFlux(flux, true, true);
			auto back = device->readFlux(ticks, 0);
			if (auto rotation = decodeRotation(back, nullptr, rate)) {
				if (sameSectors(copy, parseTrack(*rotation))) return {};
			}
			trace("write c%d h%d: verify failed (attempt %d)", track / 2, track % 2, attempt);
		}
		return "verify failed";
	}

	// La forma del disco: la del sector de arranque, si es razonable; si no, la de la pista 0.
	void learnShape(int track, const std::vector<Sector>& found, bool highDensity)
	{
		if (track != 0 || found.empty()) return;
		Geometry g;
		g.highDensity = highDensity;
		int most = 0;
		for (const auto& s : found) most = std::max<int>(most, s.r);
		g.sectors = most;
		g.sectorSize = 128 << std::min<int>(found.front().n, 7);
		g.cylinders = 80;
		g.heads = 2;
		auto boot = std::find_if(found.begin(), found.end(), [](const Sector& s) { return s.r == 1 && !s.bad && s.data.size() >= 512; });
		if (boot != found.end()) {
			const auto& d = boot->data;
			int bytes = d[11] | (d[12] << 8);
			int perTrack = d[24] | (d[25] << 8);
			int heads = d[26] | (d[27] << 8);
			int total = d[19] | (d[20] << 8);
			if (bytes == g.sectorSize && perTrack == g.sectors && (heads == 1 || heads == 2) && total > 0 && total % (perTrack * heads) == 0) {
				g.heads = heads;
				g.cylinders = std::min(CYLINDERS, total / (perTrack * heads));
			} else if (!highDensity && g.sectors <= 9 && bytes == 0) {
				g.cylinders = 80;   // sin BPB: DOS 1 o un disco de arranque propio; se supone el de 3½"
			}
		}
		shape = g;
		knowsShape = true;
		trace("shape: %d x %d x %d x %d %s", g.cylinders, g.heads, g.sectors, g.sectorSize, g.highDensity ? "HD" : "DD");
	}

	void run(std::stop_token stopToken)
	{
		std::unique_lock lock(mutex);
		Clock::time_point nextProbe = Clock::now();
		while (true) {
			auto now = Clock::now();
			int writeTrackIndex = -1;
			bool hasWrite = pendingWrite(now, writeTrackIndex);
			bool probe = (absent || !checkedOnce) && now >= nextProbe;
			bool wake = !absent && checkedOnce && active(now) && !verified;
			auto prefetch = nextPrefetch(now);
			if (stopToken.stop_requested() && !hasWrite) break;

			Job job;
			int track = -1;
			if (requested >= 0 && !stopToken.stop_requested()) { job = Job::READ; track = requested; }
			else if (hasWrite) { job = Job::WRITE; track = writeTrackIndex; }
			else if (probe) job = Job::PROBE;
			else if (wake) job = Job::WAKE;
			else if (prefetch) { job = Job::PREFETCH; track = *prefetch; }
			else {
				if (spinning && !active(now) && !anyPendingWrite()) {
					lock.unlock();
					stopMotor();
					lock.lock();
					continue;
				}
				if (spinning && now - lastCommand >= KEEP_ALIVE) {
					lock.unlock();
					std::optional<bool> tab, swapped;
					try {
						tab = !device->getPin(PIN_WRPROT);
						if (!ignoreLine) swapped = !device->getPin(PIN_DSKCHG);
					} catch (const std::exception&) {}
					lock.lock();
					lastCommand = Clock::now();
					if (tab) writeProtected = *tab;
					if (swapped && *swapped) {
						invalidate("disk changed");
						checkedOnce = false;
						nextProbe = Clock::now();
					}
					continue;
				}
				auto until = now + IDLE_POLL;
				if (spinning) until = std::min(until, lastCommand + KEEP_ALIVE);
				if (absent) until = std::min(until, nextProbe);
				changed.wait_until(lock, stopToken, until, [&] {
					int dummy;
					return requested >= 0 || pendingWrite(Clock::now(), dummy);
				});
				continue;
			}

			const bool needRead = track >= 0 && !loaded[track];
			const bool mustCheck = !verified;
			bool highDensity = shape.highDensity;
			std::vector<Sector> copy;
			uint32_t writingGeneration = 0;
			if (job == Job::WRITE) {
				copy = sectors[track];
				writingGeneration = generation[track];
			}
			lock.unlock();

			static constexpr const char* NAMES[] = {"READ", "WRITE", "PROBE", "WAKE", "PREFETCH"};
			auto jobStart = Clock::now();
			trace("job %s c%d h%d%s", NAMES[int(job)], track / 2, track % 2, spinning ? "" : " (motor off)");
			std::optional<std::vector<Sector>> found;
			std::optional<bool> present, swapped;
			std::string problem;
			bool failed = false;
			try {
				if (!device) connect();
				if (job == Job::PROBE) {
					if (!absent) spinUp();   // la primera vez, con el motor: así se ve si hay índice
					auto [isThere, changedLine] = checkLine();
					present = isThere;
					swapped = changedLine;
					if (isThere) writeProtected = !device->getPin(PIN_WRPROT);
				} else {
					spinUp();
					if (mustCheck) {
						auto [isThere, changedLine] = checkLine();
						present = isThere;
						swapped = changedLine;
						if (isThere) writeProtected = !device->getPin(PIN_WRPROT);
					}
					if (present.value_or(true)) {
						// Lo pendiente era para el disco de antes: no se graba en uno nuevo
						if (job == Job::WRITE) { if (!swapped.value_or(false)) problem = writeTrack(track, copy, highDensity); }
						else if (job != Job::WAKE && (needRead || swapped.value_or(false))) found = readTrack(track, highDensity);
					}
				}
			} catch (const std::exception& e) {
				problem = e.what();
				failed = true;
			}
			lock.lock();
			lastCommand = Clock::now();
			trace("job %s c%d h%d done %.0f ms %s", NAMES[int(job)], track / 2, track % 2, msSince(jobStart), problem.c_str());

			if (failed) {
				// Sin índice (no hay disco) o la placa no contesta: como si se hubiera sacado el disco
				if (problem != "no index") {
					std::fprintf(stderr, "Greaseweazle %s: %s\n", port.c_str(), problem.c_str());
					try { if (device) device->close(); } catch (const std::exception&) {}
					device.reset();
				}
				spinning = false;
				present = false;
				swapped = true;
			}
			if (present) {
				bool first = !checkedOnce;
				checkedOnce = true;
				bool wasAbsent = absent;
				absent = !*present;
				verified = *present && spinning;
				if (*swapped && (*present || !wasAbsent) && !first) invalidate(*present ? "new disk" : "no disk");
				if (absent) {
					for (int t = 0; t < TRACKS; ++t) if (!loaded[t]) markEmpty(t);
					nextProbe = Clock::now() + PROBE_INTERVAL;
					if (spinning) {
						lock.unlock();
						stopMotor();
						lock.lock();
					}
				}
			}
			if (job == Job::WRITE && (problem.empty() || problem == "write protected" || problem == "track does not fit")) {
				if (!problem.empty()) std::fprintf(stderr, "Greaseweazle: pista %d, cara %d, no grabada: %s\n", track / 2, track % 2, problem.c_str());
				saved[track] = writingGeneration;
			}
			if (found && !absent && !loaded[track]) {
				shape.highDensity = highDensity;
				learnShape(track, *found, highDensity);
				sectors[track] = std::move(*found);
				loaded[track].store(true, std::memory_order_release);
				if (requested == track) requested = -1;
			} else if (job == Job::READ && !loaded[track]) {
				markEmpty(track);
			}
			if (job == Job::READ && requested == track && loaded[track]) requested = -1;
			changed.notify_all();
		}
	}

	std::string port;
	std::unique_ptr<Greaseweazle> device;
	std::jthread worker;

	mutable std::mutex mutex;
	std::condition_variable_any changed;
	std::array<std::atomic<bool>, TRACKS> loaded{};
	std::array<std::vector<Sector>, TRACKS> sectors{};
	std::array<uint32_t, TRACKS> generation{}, saved{};
	std::array<Clock::time_point, TRACKS> lastWrite{};
	std::atomic<Clock::rep> lastAccess{0};
	Geometry shape;
	bool knowsShape = false;
	int requested = -1;
	int cursor = 0;
	bool flushing = false;
	bool spinning = false;
	bool checkedOnce = false;
	bool lineWorks = false;
	bool ignoreLine = false;
	Clock::time_point lastCommand{};
};

} // namespace

std::unique_ptr<FloppyDrive> FloppyDrive::open(const std::string& port)
{
	auto drive = std::make_unique<Drive>(port);
	try {
		drive->start();
	} catch (const std::exception& e) {
		throw std::runtime_error("no puedo abrir la Greaseweazle de " + port + ": " + e.what());
	}
	return drive;
}

} // namespace retro::gw
