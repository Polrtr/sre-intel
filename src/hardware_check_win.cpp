#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <iomanip>
#include <iostream>
#include <iterator>

using Microsoft::WRL::ComPtr;

namespace {
constexpr double kBytesPerGiB = 1024.0 * 1024.0 * 1024.0;

double to_gib(ULONGLONG bytes) {
    return static_cast<double>(bytes) / kBytesPerGiB;
}

const wchar_t* feature_level_name(D3D_FEATURE_LEVEL level) {
    switch (level) {
    case D3D_FEATURE_LEVEL_12_1: return L"12_1";
    case D3D_FEATURE_LEVEL_12_0: return L"12_0";
    case D3D_FEATURE_LEVEL_11_1: return L"11_1";
    case D3D_FEATURE_LEVEL_11_0: return L"11_0";
    default: return L"desconocido";
    }
}
} // namespace

int wmain() {
    std::wcout << L"\n=== SRE-INTEL: diagnostico de hardware ===\n\n";
    std::wcout << std::fixed << std::setprecision(1);

    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) {
        std::wcout << L"RAM instalada:             " << to_gib(memory.ullTotalPhys) << L" GiB\n";
        std::wcout << L"RAM disponible ahora:      " << to_gib(memory.ullAvailPhys) << L" GiB\n";
        std::wcout << L"Limite de memoria commit:  " << to_gib(memory.ullTotalPageFile) << L" GiB\n";
        std::wcout << L"Commit disponible:         " << to_gib(memory.ullAvailPageFile) << L" GiB\n";
        if (memory.ullAvailPageFile < 11ULL * 1024ULL * 1024ULL * 1024ULL) {
            std::wcout << L"[AVISO] El margen de memoria comprometible es inferior a unos 11 GiB.\n";
            std::wcout << L"        LARP-AMD indica que algunas asignaciones necesitan alrededor de 11 GB;\n";
            std::wcout << L"        revisa que el archivo de paginacion de Windows este administrado por el sistema.\n";
        }
    } else {
        std::wcout << L"[AVISO] Windows no ha permitido consultar el estado de memoria.\n";
    }

    std::wcout << L"\nAdaptadores graficos:\n";
    ComPtr<IDXGIFactory1> factory;
    const HRESULT factoryResult = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(factoryResult)) {
        std::wcout << L"[AVISO] No se pudo crear la fabrica DXGI (HRESULT "
                   << std::hex << factoryResult << std::dec << L").\n";
        std::wcout << L"El launcher continuara; no se ha podido confirmar la compatibilidad D3D12.\n";
        return 0;
    }

    bool foundD3D12Adapter = false;
    bool meshShaderKnown = false;
    bool meshShaderAvailable = false;
    unsigned int hardwareAdapterCount = 0;

    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT enumResult = factory->EnumAdapters1(index, &adapter);
        if (enumResult == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(enumResult)) continue;

        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(adapter->GetDesc1(&description))) continue;
        if ((description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;

        ++hardwareAdapterCount;
        std::wcout << L"\n - " << description.Description << L"\n";
        std::wcout << L"   VRAM dedicada informada: " << to_gib(description.DedicatedVideoMemory) << L" GiB\n";
        std::wcout << L"   Memoria compartida max.: " << to_gib(description.SharedSystemMemory) << L" GiB\n";
        std::wcout << L"   Nota: la memoria compartida usa RAM del sistema; no es VRAM dedicada.\n";

        ComPtr<ID3D12Device> device;
        const HRESULT deviceResult = D3D12CreateDevice(
            adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
        if (FAILED(deviceResult)) {
            std::wcout << L"   D3D12: no se pudo crear un dispositivo (HRESULT "
                       << std::hex << deviceResult << std::dec << L").\n";
            continue;
        }

        foundD3D12Adapter = true;
        std::wcout << L"   D3D12: dispositivo disponible.\n";

        const D3D_FEATURE_LEVEL requestedLevels[] = {
            D3D_FEATURE_LEVEL_12_1,
            D3D_FEATURE_LEVEL_12_0,
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0
        };
        D3D12_FEATURE_DATA_FEATURE_LEVELS featureLevels{};
        featureLevels.NumFeatureLevels = static_cast<UINT>(std::size(requestedLevels));
        featureLevels.pFeatureLevelsRequested = requestedLevels;
        if (SUCCEEDED(device->CheckFeatureSupport(
                D3D12_FEATURE_FEATURE_LEVELS, &featureLevels, sizeof(featureLevels)))) {
            std::wcout << L"   Feature level maximo: "
                       << feature_level_name(featureLevels.MaxSupportedFeatureLevel) << L"\n";
        } else {
            std::wcout << L"   Feature level maximo: no disponible.\n";
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS7 options{};
        const HRESULT meshResult = device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS7, &options, sizeof(options));
        if (SUCCEEDED(meshResult)) {
            meshShaderKnown = true;
            const auto tier = static_cast<unsigned int>(options.MeshShaderTier);
            const bool supported = options.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
            meshShaderAvailable = meshShaderAvailable || supported;
            std::wcout << L"   Mesh shaders: " << (supported ? L"SI" : L"NO")
                       << L" (tier " << tier << L")\n";
        } else {
            std::wcout << L"   Mesh shaders: no se pudo consultar (HRESULT "
                       << std::hex << meshResult << std::dec << L").\n";
        }
    }

    if (hardwareAdapterCount == 0) {
        std::wcout << L"[AVISO] DXGI no ha enumerado ningun adaptador grafico de hardware.\n";
    }
    if (!foundD3D12Adapter) {
        std::wcout << L"[AVISO] No se ha confirmado un dispositivo D3D12 utilizable.\n";
    } else if (meshShaderKnown && !meshShaderAvailable) {
        std::wcout << L"[AVISO] Ningun adaptador consultado anuncia soporte para mesh shaders.\n";
        std::wcout << L"        El README de la version LARP-AMD fijada indica que son necesarios.\n";
    } else if (!meshShaderKnown) {
        std::wcout << L"[AVISO] No se ha podido confirmar el soporte de mesh shaders.\n";
    } else {
        std::wcout << L"\n[OK] Se ha detectado al menos un adaptador D3D12 con mesh shaders.\n";
    }

    std::wcout << L"\nEste informe no garantiza que el juego arranque ni predice FPS.\n";
    std::wcout << L"El launcher continuara aunque aparezcan avisos.\n";
    return 0;
}
