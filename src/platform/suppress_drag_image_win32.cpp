#include "WindowsMain.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <cstdint>

#ifdef _WIN32
// 拖出小卡已有完整视觉反馈；用 1×1 全透明拖影屏蔽 Windows 默认的文件名浮标。
void SuppressDefaultDragImage(IDataObject* dataObject) {
    if (!dataObject) return;
    IDragSourceHelper* helper = nullptr;
    if (FAILED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&helper))) || !helper) {
        return;
    }

    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = 1;
    info.bmiHeader.biHeight = -1;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP transparentBitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (transparentBitmap && bits) {
        *static_cast<uint32_t*>(bits) = 0;
        SHDRAGIMAGE image = {};
        image.sizeDragImage = { 1, 1 };
        image.ptOffset = { 0, 0 };
        image.hbmpDragImage = transparentBitmap;
        image.crColorKey = CLR_NONE;
        const HRESULT imageHr = helper->InitializeFromBitmap(&image, dataObject);
        if (FAILED(imageHr)) {
            AppendDiagLogF(L"StartFileDrag: InitializeFromBitmap failed hr=0x%08X", (unsigned int)imageHr);
        }
    } else if (transparentBitmap) {
        DeleteObject(transparentBitmap);
    }
    helper->Release();
}
#endif
