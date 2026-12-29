/* gpu.c: how many graphics cards the PC has (plat_window.h). Not in window.c: the helpers link that file, but not DXGI. */
#define COBJMACROS
#include "win.h"

#include <dxgi.h>
#include <string.h>

#include "../plat_window.h"

bool plat_window_two_gpus(void) {
    static int count = -1;
    if (count >= 0) return count > 1;
    count = 0;
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    LUID seen[8];
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory))) return false;
    for (UINT i = 0; count < 8 && SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, i, &adapter)); i++) {
        DXGI_ADAPTER_DESC1 d;
        bool real = SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE);
        for (int k = 0; real && k < count; k++) if (!memcmp(&seen[k], &d.AdapterLuid, sizeof(LUID))) real = false;
        if (real) seen[count++] = d.AdapterLuid;
        IDXGIAdapter1_Release(adapter);
    }
    IDXGIFactory1_Release(factory);
    return count > 1;
}
