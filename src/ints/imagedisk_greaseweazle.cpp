/*
 *  Disquetera de verdad con una Greaseweazle.
 *  DOSBox-X pide sectores; la caché de pistas, la lectura por adelantado y la grabación
 *  comprobada están en src/hardware/greaseweazle/gw_floppy.cpp.
 *  Parte de RetroSystem. GPL 2 o posterior, como DOSBox-X.
 *  Copyright (C) 2026 DROMAN
 */

#include "dosbox.h"
#include "logging.h"
#include "imagedisk_greaseweazle.h"
#include "../hardware/greaseweazle/gw_floppy.h"

#include <cstring>
#include <stdexcept>
#include "support.h"

using retro::gw::FloppyDrive;

std::string imageDiskGreaseweazle::PortFromName(const char *name) {
	static const char prefix[] = "greaseweazle:";
	if (name == NULL || strncasecmp(name, prefix, sizeof(prefix) - 1) != 0) return std::string();
	return std::string(name + sizeof(prefix) - 1);
}

imageDiskGreaseweazle::imageDiskGreaseweazle(const std::string &port) : imageDisk(ID_GREASEWEAZLE) {
	drive = FloppyDrive::open(port);
	diskname = "greaseweazle:" + port;
	hardDrive = false;
	active = true;
	TakeGeometry();
	LOG_MSG("Greaseweazle %s: %u x %u x %u, %u bytes, %s", port.c_str(),
		(unsigned)cylinders, (unsigned)heads, (unsigned)sectors, (unsigned)sector_size,
		drive->present() ? "con disco" : "sin disco");
}

imageDiskGreaseweazle::~imageDiskGreaseweazle() {
	if (drive) drive->flush();
}

void imageDiskGreaseweazle::TakeGeometry(void) {
	FloppyDrive::Geometry g = drive->geometry();
	sector_size = (uint32_t)g.sectorSize;
	heads = (uint32_t)g.heads;
	cylinders = (uint32_t)g.cylinders;
	sectors = (uint32_t)g.sectors;
	image_length = (uint64_t)cylinders * heads * sectors * sector_size;
	diskSizeK = image_length / 1024;
	UpdateFloppyType();
}

// Si se ha cambiado el disquete, la forma puede ser otra y DOS tiene que volver a leer la FAT
void imageDiskGreaseweazle::CheckChange(void) {
	if (!drive->takeChange()) return;
	TakeGeometry();
	diskChangeFlag = true;
	for (unsigned int i = 0; i < 2; i++)
		if (imageDiskList[i] == this) imageDiskChange[i] = true;
	LOG_MSG("Greaseweazle: disco cambiado, %u x %u x %u", (unsigned)cylinders, (unsigned)heads, (unsigned)sectors);
}

static Int13Status ToStatus(FloppyDrive::Result r) {
	switch (r) {
		case FloppyDrive::Result::Ok: return Int13Status::NoError;
		case FloppyDrive::Result::NotFound: return Int13Status::SectorNotFound;
		case FloppyDrive::Result::DataError: return Int13Status::DataError;
		case FloppyDrive::Result::WriteProtected: return Int13Status::WriteProtected;
		case FloppyDrive::Result::NoDisk: return Int13Status::Timeout;   // sin disco, la BIOS da 80h
	}
	return Int13Status::SenseFailed;
}

Int13Status imageDiskGreaseweazle::Read_Sector(uint32_t head,uint32_t cylinder,uint32_t sector,void * data,unsigned int req_sector_size) {
	CheckChange();
	if (req_sector_size == 0) req_sector_size = sector_size;
	FloppyDrive::Result r = drive->read((int)cylinder, (int)head, (int)sector, (uint8_t*)data, (int)req_sector_size);
	CheckChange();
	return ToStatus(r);
}

Int13Status imageDiskGreaseweazle::Write_Sector(uint32_t head,uint32_t cylinder,uint32_t sector,const void * data,unsigned int req_sector_size) {
	CheckChange();
	if (req_sector_size == 0) req_sector_size = sector_size;
	return ToStatus(drive->write((int)cylinder, (int)head, (int)sector, (const uint8_t*)data, (int)req_sector_size));
}

Int13Status imageDiskGreaseweazle::Read_AbsoluteSector(uint32_t sectnum, void * data) {
	CheckChange();
	if (sectors == 0 || heads == 0) return Int13Status::SectorNotFound;
	uint32_t c = sectnum / (sectors * heads), h = (sectnum / sectors) % heads, s = sectnum % sectors + 1;
	return Read_Sector(h, c, s, data, 0);
}

Int13Status imageDiskGreaseweazle::Write_AbsoluteSector(uint32_t sectnum, const void * data) {
	CheckChange();
	if (sectors == 0 || heads == 0) return Int13Status::SectorNotFound;
	uint32_t c = sectnum / (sectors * heads), h = (sectnum / sectors) % heads, s = sectnum % sectors + 1;
	return Write_Sector(h, c, s, data, 0);
}

bool imageDiskGreaseweazle::detectDiskChange(void) {
	CheckChange();
	return imageDisk::detectDiskChange();
}
