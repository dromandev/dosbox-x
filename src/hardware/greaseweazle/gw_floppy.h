// gw_floppy.h
// Copyright (C) 2026 DROMAN. GPL 2 or later, like DOSBox-X.
// Una disquetera de PC de verdad, conectada con una Greaseweazle, vista sector a sector.
// No incluye nada de Windows ni de DOSBox-X: lo usa imagedisk_greaseweazle.cpp.
// Parte de RetroSystem. GPL 2 o posterior, como DOSBox-X.

#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace retro::gw {

class FloppyDrive
{
public:
	struct Geometry
	{
		int cylinders = 80;
		int heads = 2;
		int sectors = 18;
		int sectorSize = 512;
		bool highDensity = true;
	};

	enum class Result { Ok, NotFound, DataError, NoDisk, WriteProtected };

	// Se conecta con la placa del puerto (COM8, /dev/ttyACM0) y mira qué disco hay.
	// Lanza std::runtime_error, con el motivo en castellano, si no puede.
	static std::unique_ptr<FloppyDrive> open(const std::string& port);

	virtual ~FloppyDrive() = default;

	// Cómo es el disco que hay: lo dice su sector de arranque o, si no, la pista 0.
	virtual Geometry geometry() const = 0;
	virtual bool present() const = 0;

	virtual Result read(int cylinder, int head, int sector, uint8_t* data, int size) = 0;
	virtual Result write(int cylinder, int head, int sector, const uint8_t* data, int size) = 0;

	// Cierto una vez después de que se cambie el disquete. Entonces la geometría puede ser otra.
	virtual bool takeChange() = 0;

	// Graba lo pendiente antes de volver.
	virtual void flush() = 0;
};

} // namespace retro::gw
