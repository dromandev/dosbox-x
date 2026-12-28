/*
 *  Disquetera de verdad con una Greaseweazle: IMGMOUNT A greaseweazle:COM8 -t floppy
 *  Parte de RetroSystem. GPL 2 o posterior, como DOSBox-X.
 *  Copyright (C) 2026 DROMAN
 */

#ifndef DOSBOX_IMAGEDISK_GREASEWEAZLE_H
#define DOSBOX_IMAGEDISK_GREASEWEAZLE_H

#include "bios_disk.h"

#include <memory>
#include <string>

namespace retro { namespace gw { class FloppyDrive; } }

class imageDiskGreaseweazle : public imageDisk {
public:
	// El puerto de un nombre como "greaseweazle:COM8", o vacío si no lo es
	static std::string PortFromName(const char *name);

	// Lanza std::runtime_error, con el motivo, si no puede abrir la placa
	explicit imageDiskGreaseweazle(const std::string &port);
	~imageDiskGreaseweazle() override;

	Int13Status Read_Sector(uint32_t head,uint32_t cylinder,uint32_t sector,void * data,unsigned int req_sector_size=0) override;
	Int13Status Write_Sector(uint32_t head,uint32_t cylinder,uint32_t sector,const void * data,unsigned int req_sector_size=0) override;
	Int13Status Read_AbsoluteSector(uint32_t sectnum, void * data) override;
	Int13Status Write_AbsoluteSector(uint32_t sectnum, const void * data) override;
	uint64_t getLBA(void) override { LBA = (uint64_t)cylinders * heads * sectors; return LBA; }
	bool detectDiskChange(void) override;

private:
	void CheckChange(void);
	void TakeGeometry(void);

	std::unique_ptr<retro::gw::FloppyDrive> drive;
};

#endif
