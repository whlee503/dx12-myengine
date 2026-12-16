#include "RHI/Device.h"

#include "Core/Log.h"
#include "Core/Text.h"
#include "RHI/AgilitySDK.h"
#include "RHI/DebugLayer.h"

#include <array>

namespace
{
    // bindless(M2)에 필요한 Resource Binding Tier 3과 SM 6.6은 사실상 12_0 이상에서만 나온다.
    constexpr D3D_FEATURE_LEVEL kMinFeatureLevel = D3D_FEATURE_LEVEL_12_0;
    constexpr D3D_SHADER_MODEL kRequiredShaderModel = D3D_SHADER_MODEL_6_6;

    std::string FeatureLevelName(D3D_FEATURE_LEVEL level)
    {
        return std::format("{}_{}", (level >> 12) & 0xF, (level >> 8) & 0xF);
    }

    std::string ShaderModelName(D3D_SHADER_MODEL model)
    {
        return std::format("{}.{}", (model >> 4) & 0xF, model & 0xF);
    }

    std::string DriverVersion(IDXGIAdapter* adapter)
    {
        LARGE_INTEGER umdVersion{};
        if (FAILED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umdVersion)))
        {
            return "unknown";
        }
        return std::format("{}.{}.{}.{}",
            HIWORD(umdVersion.HighPart), LOWORD(umdVersion.HighPart),
            HIWORD(umdVersion.LowPart), LOWORD(umdVersion.LowPart));
    }

    // Agility SDK 1.620 런타임은 CheckFeatureSupport를 쓰면 경고(#989)를 낸다.
    // CheckFeatureSupport1에 SDK 버전을 넘기면 보고되는 기능이 그 버전에 있던 것으로 제한된다.
    HRESULT CheckFeature(ID3D12Device* device, D3D12_FEATURE feature, void* data, UINT size)
    {
        RHI::ComPtr<ID3D12Device16> device16;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device16))))
        {
            return device16->CheckFeatureSupport1(feature, data, size, D3D12_SDK_VERSION);
        }
        return device->CheckFeatureSupport(feature, data, size);
    }
}

RHI::Device::~Device()
{
    m_adapter.Reset();
    m_factory.Reset();
    if (m_debugLayerEnabled)
    {
        DebugLayer::ReleaseDeviceAndReportLiveObjects(m_device);
        DebugLayer::ReportDxgiLiveObjects();
    }
    else
    {
        m_device.Reset();
    }
}

bool RHI::Device::Initialize(const DeviceDesc& desc)
{
    if (!AgilitySDK::CheckRuntimeFiles())
    {
        return false;
    }

    // debug layer는 device를 만들기 전에 켜야 한다.
    if (desc.enableDebugLayer)
    {
        m_debugLayerEnabled = DebugLayer::Enable(desc.enableGpuBasedValidation);
    }
    else
    {
        Log::Info("D3D12 debug layer disabled");
    }

    if (!CreateFactory() || !SelectAdapter())
    {
        return false;
    }

    const HRESULT hr = ::D3D12CreateDevice(m_adapter.Get(), kMinFeatureLevel, IID_PPV_ARGS(&m_device));
    if (FAILED(hr))
    {
        Log::Error("D3D12CreateDevice failed: hr={}", HResultToString(hr));
        return false;
    }
    m_device->SetName(L"Device");

    if (m_debugLayerEnabled)
    {
        DebugLayer::AttachToDevice(m_device.Get());
    }

    // D3D12Core.dll은 첫 device를 만들 때 로드되므로 버전 확인은 여기서 한다.
    if (!AgilitySDK::VerifyLoadedRuntime(m_device.Get()))
    {
        return false;
    }

    LogCapabilities();
    CheckTearingSupport();
    return true;
}

bool RHI::Device::CreateFactory()
{
    UINT flags = m_debugLayerEnabled ? DXGI_CREATE_FACTORY_DEBUG : 0;
    HRESULT hr = ::CreateDXGIFactory2(flags, IID_PPV_ARGS(&m_factory));
    if (FAILED(hr) && flags != 0)
    {
        // DXGI 디버그(dxgidebug.dll)가 없는 환경. D3D12 debug layer만으로 계속한다.
        Log::Warning("CreateDXGIFactory2 with DXGI_CREATE_FACTORY_DEBUG failed: hr={}; retrying without it", HResultToString(hr));
        flags = 0;
        hr = ::CreateDXGIFactory2(flags, IID_PPV_ARGS(&m_factory));
    }
    if (FAILED(hr))
    {
        Log::Error("CreateDXGIFactory2 failed: hr={} (IDXGIFactory6 requires Windows 10 1803 or later)", HResultToString(hr));
        return false;
    }
    return true;
}

bool RHI::Device::SelectAdapter()
{
    // 고성능 GPU를 앞에 두는 순서로 열거하고, 소프트웨어 어댑터를 빼고 kMinFeatureLevel로
    // device를 만들 수 있는 첫 어댑터를 고른다.
    for (UINT index = 0;; ++index)
    {
        ComPtr<IDXGIAdapter4> adapter;
        const HRESULT hr = m_factory->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
        if (hr == DXGI_ERROR_NOT_FOUND)
        {
            break;
        }
        if (FAILED(hr))
        {
            Log::Warning("EnumAdapterByGpuPreference({}) failed: hr={}", index, HResultToString(hr));
            continue;
        }

        DXGI_ADAPTER_DESC3 desc{};
        adapter->GetDesc3(&desc);
        const std::string name = Text::ToUtf8(desc.Description);

        if (desc.Flags & DXGI_ADAPTER_FLAG3_SOFTWARE)
        {
            Log::Info("Adapter {}: {} (skipped: software adapter)", index, name);
            continue;
        }
        if (FAILED(::D3D12CreateDevice(adapter.Get(), kMinFeatureLevel, __uuidof(ID3D12Device), nullptr)))
        {
            Log::Info("Adapter {}: {} (skipped: feature level {} not supported)", index, name, FeatureLevelName(kMinFeatureLevel));
            continue;
        }

        Log::Info("Adapter {}: {} (selected)", index, name);
        Log::Info("  VendorId 0x{:04X}, DeviceId 0x{:04X}, dedicated video memory {} MiB, driver {}",
            desc.VendorId, desc.DeviceId, desc.DedicatedVideoMemory / (1024 * 1024), DriverVersion(adapter.Get()));
        m_adapter = std::move(adapter);
        return true;
    }

    Log::Error("No hardware adapter supports feature level {}", FeatureLevelName(kMinFeatureLevel));
    return false;
}

void RHI::Device::LogCapabilities()
{
    constexpr std::array kLevels = { D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_2 };
    D3D12_FEATURE_DATA_FEATURE_LEVELS levels{};
    levels.NumFeatureLevels = static_cast<UINT>(kLevels.size());
    levels.pFeatureLevelsRequested = kLevels.data();
    if (SUCCEEDED(CheckFeature(m_device.Get(), D3D12_FEATURE_FEATURE_LEVELS, &levels, sizeof(levels))))
    {
        Log::Info("Max feature level: {}", FeatureLevelName(levels.MaxSupportedFeatureLevel));
    }

    // 런타임이 모르는 셰이더 모델을 넣으면 E_INVALIDARG이므로 높은 것부터 내려가며 묻는다.
    D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{};
    bool shaderModelKnown = false;
    for (int model = D3D_HIGHEST_SHADER_MODEL; model >= D3D_SHADER_MODEL_6_0 && !shaderModelKnown; --model)
    {
        shaderModel.HighestShaderModel = static_cast<D3D_SHADER_MODEL>(model);
        shaderModelKnown = SUCCEEDED(CheckFeature(m_device.Get(), D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel)));
    }
    if (!shaderModelKnown)
    {
        Log::Warning("Shader model query failed; Shader Model {} support unknown", ShaderModelName(kRequiredShaderModel));
    }
    else if (shaderModel.HighestShaderModel < kRequiredShaderModel)
    {
        Log::Warning("Highest shader model {} < required {} (bindless from M2 will not work)",
            ShaderModelName(shaderModel.HighestShaderModel), ShaderModelName(kRequiredShaderModel));
    }
    else
    {
        Log::Info("Highest shader model: {} (Shader Model {} supported)",
            ShaderModelName(shaderModel.HighestShaderModel), ShaderModelName(kRequiredShaderModel));
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    if (SUCCEEDED(CheckFeature(m_device.Get(), D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))))
    {
        Log::Info("Resource binding tier: {}", static_cast<int>(options.ResourceBindingTier));
        // tier 2면 버퍼, 렌더 타깃/깊이 텍스처, 그 밖의 텍스처가 한 힙에 섞일 수 있다 (D3D12MA가 힙을 나누는 기준).
        Log::Info("Resource heap tier: {}", static_cast<int>(options.ResourceHeapTier));
    }

    // Enhanced Barriers 지원 여부 (결정 0027). 렌더러는 legacy 상태 전이를 쓰고, 전환은 PLAN의 선택 확장이다. 기록만 한다.
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12{};
    if (SUCCEEDED(CheckFeature(m_device.Get(), D3D12_FEATURE_D3D12_OPTIONS12, &options12, sizeof(options12))))
    {
        Log::Info("Enhanced barriers: {} (renderer uses legacy resource state transitions)",
            options12.EnhancedBarriersSupported ? "supported" : "not supported");
    }
    else
    {
        Log::Info("Enhanced barriers: unknown (D3D12_OPTIONS12 query failed)");
    }

    // DXR tier (M6-1, 결정 0042). 렌더러는 inline RayQuery만 쓰므로 Tier 1.1 이상이 필요하다.
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5{};
    if (SUCCEEDED(CheckFeature(m_device.Get(), D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))))
    {
        m_raytracingTier = options5.RaytracingTier;
    }
    const int tier = static_cast<int>(m_raytracingTier);
    Log::Info("Raytracing tier: {} ({}inline RayQuery)", m_raytracingTier == D3D12_RAYTRACING_TIER_NOT_SUPPORTED
        ? std::string("not supported") : std::format("{}.{}", tier / 10, tier % 10), IsRayQuerySupported() ? "" : "no ");
}

bool RHI::Device::CheckBindlessSupport() const
{
    D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{ kRequiredShaderModel };
    const bool shaderModelOk = SUCCEEDED(CheckFeature(m_device.Get(), D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel)))
        && shaderModel.HighestShaderModel >= kRequiredShaderModel;
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    const bool tierOk = SUCCEEDED(CheckFeature(m_device.Get(), D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))
        && options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
    if (!shaderModelOk || !tierOk)
    {
        Log::Error("Bindless rendering needs Shader Model {} and resource binding tier 3 (shader model {}, binding tier {})",
            ShaderModelName(kRequiredShaderModel), shaderModelOk ? "ok" : "missing", static_cast<int>(options.ResourceBindingTier));
        return false;
    }
    return true;
}

void RHI::Device::CheckTearingSupport()
{
    BOOL allowTearing = FALSE;
    if (FAILED(m_factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing, sizeof(allowTearing))))
    {
        allowTearing = FALSE;
    }
    m_tearingSupported = allowTearing == TRUE;
    Log::Info("Present with tearing (vsync off in windowed mode): {}", m_tearingSupported ? "supported" : "not supported");
}

void RHI::Device::FatalDeviceRemoved(HRESULT hr, const char* where) const
{
    const HRESULT reason = m_device ? m_device->GetDeviceRemovedReason() : E_FAIL;
    Log::Fatal("{} failed: hr={}, device removed reason={}", where, HResultToString(hr), HResultToString(reason));
}
