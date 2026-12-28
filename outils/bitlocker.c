/* SPDX-License-Identifier: GPL-2.0-only */
#include "bitlocker.h"
#include <winioctl.h>

static BOOL RawRead(HANDLE h, LONGLONG At, BYTE *Page)
{
    LARGE_INTEGER p;
    DWORD n;
    p.QuadPart = At;
    return SetFilePointerEx(h, p, NULL, FILE_BEGIN) && ReadFile(h, Page, 4096, &n, NULL) && n == 4096;
}

BOOL BitLockerZones(HANDLE Volume, struct fs_zone Zones[BITLOCKER_ZONES], DWORD *Count)
{
    union { VOLUME_DISK_EXTENTS v; BYTE b[FIELD_OFFSET(VOLUME_DISK_EXTENTS, Extents) + 32 * sizeof(DISK_EXTENT)]; } x;
    BYTE *Page;
    WCHAR Name[40];
    DWORD n, i;
    BOOL Found = FALSE;
    *Count = 0;
    if (!DeviceIoControl(Volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &x, sizeof(x), &n, NULL)) return FALSE;
    Page = VirtualAlloc(NULL, 4 * 4096, MEM_COMMIT, PAGE_READWRITE);
    for (i = 0; Page && !Found && i < x.v.NumberOfDiskExtents; i++) {
        LONGLONG Start = x.v.Extents[i].StartingOffset.QuadPart;
        uint64_t Size = (uint64_t)x.v.Extents[i].ExtentLength.QuadPart, Where[3];
        const uint8_t *const Meta[3] = { Page + 4096, Page + 2 * 4096, Page + 3 * 4096 };
        HANDLE h;
        wsprintfW(Name, L"\\\\.\\PhysicalDrive%lu", x.v.Extents[i].DiskNumber);
        h = CreateFileW(Name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        Found = RawRead(h, Start, Page) && is_bitlocker(Page);
        if (Found && x.v.NumberOfDiskExtents == 1 && bitlocker_where(Page, Size, Where)) {
            for (n = 0; n < 3 && RawRead(h, Start + (LONGLONG)Where[n], Page + (n + 1) * 4096); n++) {}
            if (n == 3 && bitlocker_zones(Where, Meta, Size, Zones)) *Count = BITLOCKER_ZONES;
        }
        CloseHandle(h);
    }
    if (Page) VirtualFree(Page, 0, MEM_RELEASE);
    return Found;
}

BOOL UnderBitLocker(HANDLE Volume)
{
    struct fs_zone Zones[BITLOCKER_ZONES];
    DWORD Count;
    return BitLockerZones(Volume, Zones, &Count);
}
