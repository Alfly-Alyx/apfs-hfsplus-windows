/* SPDX-License-Identifier: GPL-2.0-only */
#include "bitlocker.h"
#include <winioctl.h>
#include "../core/bitlocker.h"

BOOL UnderBitLocker(HANDLE Volume)
{
    union { VOLUME_DISK_EXTENTS v; BYTE b[FIELD_OFFSET(VOLUME_DISK_EXTENTS, Extents) + 32 * sizeof(DISK_EXTENT)]; } x;
    BYTE *First;
    WCHAR Name[40];
    DWORD n, i;
    BOOL Found = FALSE;
    if (!DeviceIoControl(Volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &x, sizeof(x), &n, NULL)) return FALSE;
    First = VirtualAlloc(NULL, 4096, MEM_COMMIT, PAGE_READWRITE);
    for (i = 0; First && !Found && i < x.v.NumberOfDiskExtents; i++) {
        HANDLE h;
        wsprintfW(Name, L"\\\\.\\PhysicalDrive%lu", x.v.Extents[i].DiskNumber);
        h = CreateFileW(Name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        Found = SetFilePointerEx(h, x.v.Extents[i].StartingOffset, NULL, FILE_BEGIN) && ReadFile(h, First, 4096, &n, NULL) && n == 4096 && is_bitlocker(First);
        CloseHandle(h);
    }
    if (First) VirtualFree(First, 0, MEM_RELEASE);
    return Found;
}
