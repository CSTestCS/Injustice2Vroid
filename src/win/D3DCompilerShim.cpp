// D3DCompile without a load-time dependency on d3dcompiler_47.dll: a missing DLL in
// the import table would stop the game from starting at all. The compiler is
// loaded on first use instead (Dear ImGui's DX11 backend calls D3DCompile).
#include <windows.h>
#include <d3dcompiler.h>

extern "C" HRESULT WINAPI D3DCompile(LPCVOID data, SIZE_T size, LPCSTR name, const D3D_SHADER_MACRO* defines,
                                     ID3DInclude* include, LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2,
                                     ID3DBlob** code, ID3DBlob** errors) {
    static pD3DCompile fn = [] {
        HMODULE h = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!h) h = LoadLibraryW(L"d3dcompiler_43.dll");
        return h ? reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(h, "D3DCompile"))) : nullptr;
    }();
    if (code) *code = nullptr;
    if (errors) *errors = nullptr;
    return fn ? fn(data, size, name, defines, include, entry, target, flags1, flags2, code, errors) : E_FAIL;
}
