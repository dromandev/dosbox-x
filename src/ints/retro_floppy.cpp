/*
 *  Cambiar el disquete de A: con el PC en marcha, a las ordenes de RetroSystem.
 *  Una ventana de mensajes, "RetroSystemFloppy", recibe la ruta de la imagen con WM_COPYDATA. El cambio se hace en
 *  GFX_Events, donde tambien se atienden los menus, y se pregunta como ha ido con WM_APP.
 *  Parte de RetroSystem. GPL 2 o posterior, como DOSBox-X.
 *  Copyright (C) 2026 DROMAN
 */

#include "dosbox.h"

#if defined(WIN32) && !defined(HX_DOS)

#include "bios_disk.h"
#include "dos_inc.h"
#include "imagedisk_vfd.h"
#include "logging.h"
#include "../dos/drives.h"

#include <windows.h>

#include <string>
#include <vector>

extern bool dos_kernel_disabled, qmount;
void runImgmount(const char *str);
FILE *fopen_lock(const char *fname, const char *mode, bool &readonly);
void updateFloppyDPT(void);
bool AttachToBiosByIndex(imageDisk* image, const unsigned char bios_drive_index);

namespace {

const ULONG_PTR InsertFloppy = 0x52464431;   // "RFD1"
enum State { Idle = 0, Pending = 1, Done = 2, Failed = 3 };

std::string wanted;
State state = Idle;

LRESULT CALLBACK Receive(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
	if (message == WM_COPYDATA) {
		const COPYDATASTRUCT *data = (const COPYDATASTRUCT*)lParam;
		if (data == NULL || data->dwData != InsertFloppy || data->lpData == NULL || data->cbData == 0 || data->cbData >= MAX_PATH) return 0;
		if (state == Pending) return 0;
		wanted.assign((const char*)data->lpData, data->cbData);
		if (wanted.find('"') != std::string::npos) return 0;
		state = Pending;
		return 1;
	}
	if (message == WM_APP) return state;
	return DefWindowProcA(window, message, wParam, lParam);
}

// Discos que se han sacado con archivos abiertos: siguen vivos, y son los que vuelven si se meten otra vez
std::vector<fatDrive*> kept;

bool Holds(const fatDrive *drive, const std::string &file) {
	return lstrcmpiA(drive->info, ("fatDrive " + file).c_str()) == 0;
}

// La misma imagen que ya esta puesta: DOSBox-X la tiene abierta en exclusiva y no se puede volver a abrir
bool IsInserted(const std::string &file) {
	const fatDrive *drive = dos_kernel_disabled ? NULL : dynamic_cast<fatDrive*>(Drives[0]);
	return imageDiskList[0] != NULL &&
		(lstrcmpiA(imageDiskList[0]->diskname.c_str(), file.c_str()) == 0 ||
		(drive != NULL && Holds(drive, file)));
}

fatDrive *Open(const std::string &file) {
	const bool used = DriveManager::HasOpenFiles(0);
	fatDrive *back = NULL;
	for (size_t i = kept.size(); i-- > 0;) {
		if (back == NULL && Holds(kept[i], file)) back = kept[i];
		else if (used) continue;
		else delete kept[i];
		kept.erase(kept.begin() + (ptrdiff_t)i);
	}
	if (back != NULL) return back;
	std::vector<std::string> options;
	fatDrive *drive = new fatDrive(file.c_str(), 0, 0, 0, 0, options);
	if (drive->created_successfully && drive->loadedDisk != NULL && !drive->loadedDisk->hardDrive) return drive;
	delete drive;
	return NULL;
}

// La imagen a secas, para la BIOS. Un fatDrive es del DOS de DOSBox-X, que con otro sistema arrancado ya no existe
imageDisk *OpenImage(const std::string &file) {
	bool readonly = false;
	FILE *image = fopen_lock(file.c_str(), "rb+", readonly);
	if (image == NULL) return NULL;
	setbuf(image, NULL);
	char start[256];
	const bool read = fseek(image, 0, SEEK_SET) == 0 && fread(start, sizeof(start), 1, image) == 1;
	fseek(image, 0, SEEK_END);
	const long size = ftell(image);
	if (!read || size <= 0 || size > 2880 * 1024) {
		fclose(image);
		return NULL;
	}
	imageDisk *disk = memcmp(start, "VFD1.", 5) == 0
		? new imageDiskVFD(image, file.c_str(), (uint32_t)(size / 1024), false)
		: new imageDisk(image, file.c_str(), (uint64_t)size, false);
	if (disk->active) return disk;
	delete disk;
	return NULL;
}

bool Insert(const std::string &file) {
	if (IsInserted(file)) {
		imageDiskChange[0] = true;
		return true;
	}

	if (dos_kernel_disabled) {
		// Otro sistema, arrancado con BOOT. Las unidades del DOS de DOSBox-X siguen ahi sin que las use nadie, con sus imagenes
		// abiertas en exclusiva: se sueltan, o no se podrian volver a meter
		for (fatDrive *drive : kept) delete drive;
		kept.clear();
		if (dynamic_cast<fatDrive*>(Drives[0]) != NULL) {
			DriveManager::UnmountDrive(0);
			Drives[0] = NULL;
		}
		imageDisk *disk = OpenImage(file);
		if (disk == NULL) return false;
		AttachToBiosByIndex(disk, 0);
	}
	else if (Drives[0] == NULL) {
		// Sin nada en A:, se monta como lo haria el usuario
		const bool before = qmount;
		qmount = true;
		runImgmount(("A \"" + file + "\" -t floppy -q").c_str());
		qmount = before;
		return Drives[0] != NULL;
	}
	else {
		// A: puede ser una carpeta u otra cosa que no es un disquete
		fatDrive *old = dynamic_cast<fatDrive*>(Drives[0]);
		if (old == NULL) return false;
		fatDrive *drive = Open(file);
		if (drive == NULL) return false;
		if (DriveManager::HasOpenFiles(0)) kept.push_back(old);
		DriveManager::ChangeDisk(0, drive);
		// La carpeta en la que se estaba puede no existir en este
		if (drive->curdir[0] != 0 && !drive->TestDir(drive->curdir)) drive->curdir[0] = 0;
	}
	imageDiskChange[0] = true;
	updateFloppyDPT();
	return true;
}

}

void RetroFloppy_Poll(void) {
	static bool tried = false;
	if (!tried) {
		tried = true;
		WNDCLASSA type = {};
		type.lpfnWndProc = Receive;
		type.hInstance = GetModuleHandleA(NULL);
		type.lpszClassName = "RetroSystemFloppy";
		if (RegisterClassA(&type)) CreateWindowExA(0, type.lpszClassName, "", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, type.hInstance, NULL);
	}
	if (state != Pending) return;
	const bool ok = Insert(wanted);
	LOG_MSG("RetroSystem: %s %s", ok ? "disquete nuevo en A:" : "no se puede poner en A:", wanted.c_str());
	state = ok ? Done : Failed;
}

#endif
