// Renderer의 검증용 부가 경로: back buffer 캡처 readback과 PNG 쓰기(--capture), 지연 삭제 시험 버퍼(--release-test) (결정 0048).

#include "Renderer/Renderer.h"

#include "Asset/ImageWriter.h"
#include "Core/Log.h"
#include "Renderer/RendererInternal.h"

#include <cstring>
#include <string>

using RendererInternal::kReleaseTestCopyBytes;

namespace
{
    // 지연 삭제 시험 버퍼 크기. 기본 규칙에서 256KiB는 블록 안의 placed, 4KiB는 tight alignment가 없는 기기라면
    // committed(32KiB 이하 버퍼)가 된다. 환경 A(RTX 4070 Ti SUPER)는 tight alignment를 지원해 둘 다 placed다.
    constexpr uint64_t kReleaseTestSizes[] = { 4 * 1024, 256 * 1024 };
}

Renderer::ReleaseTestCopy Renderer::PrepareReleaseTest()
{
    const uint64_t size = kReleaseTestSizes[m_releaseTestCount % std::size(kReleaseTestSizes)];
    RHI::GpuResource buffer = m_allocator->CreateBuffer(size, D3D12_HEAP_TYPE_DEFAULT, L"ReleaseTestBuffer");
    if (!buffer)
    {
        Log::Fatal("Deferred release test: failed to create a {} byte buffer", size);
    }
    // GPU가 이 프레임에서 이 버퍼에 쓴다 (그래프의 "ReleaseTest" 패스). 버퍼는 COMMON에서 COPY_DEST로 암묵적으로 승격되고,
    // 실행이 끝나면 COMMON으로 돌아간다.
    const RHI::UploadRing::Allocation source = m_uploadRing->Allocate(kReleaseTestCopyBytes, 16);
    std::memset(source.cpu, static_cast<int>(m_releaseTestCount & 0xFF), kReleaseTestCopyBytes);
    ReleaseTestCopy copy;
    copy.buffer = buffer.Get();
    copy.size = size;
    copy.source = source.resource;
    copy.sourceOffset = source.offset;
    // 이 프레임의 list가 이 버퍼를 참조한다. 바로 놓으면 GPU가 쓰는 중에 파괴된다 (debug layer가 CORRUPTION으로 잡는다).
    // 큐에 넣으면 이 프레임의 펜스 값에 묶이고(제출 뒤 Commit), GPU가 끝낸 뒤의 BeginFrame에서 파괴된다.
    // 버퍼의 SRV를 bindless 힙에 만든다. 놓인 인덱스는 GPU가 끝낸 뒤에만 다시 발급되어야 한다.
    const uint32_t index = m_bindlessHeap->CreateRawBufferSrv(buffer.Get(), 0, size);
    if (m_releaseTestIndexFence[index] != 0)
    {
        ++m_releaseTestIndexReuses;
        if (m_directQueue->CompletedValue() < m_releaseTestIndexFence[index])
        {
            ++m_releaseTestEarlyReuses;
        }
    }
    m_releaseTestFrameIndex = index;
    m_releaseQueue->Release(std::move(buffer));
    // 인덱스도 같은 프레임에 놓는다. 버퍼와 같은 펜스 값에 묶여, GPU가 끝낸 뒤에 할당기로 돌아간다.
    m_bindlessHeap->Release(index);
    ++m_releaseTestCount;
    return copy;
}

RHI::GpuResource Renderer::CreateCaptureReadback(ID3D12Resource* backBuffer, D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint,
    uint64_t& totalBytes)
{
    const D3D12_RESOURCE_DESC desc = backBuffer->GetDesc();
    totalBytes = 0;
    m_device->Native()->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &totalBytes);
    // READBACK 힙 버퍼는 COPY_DEST로 만들어지고 그 상태로만 쓴다 (그래프에 Keep(COPY_DEST)로 import한다).
    return m_allocator->CreateBuffer(totalBytes, D3D12_HEAP_TYPE_READBACK, L"CaptureReadback");
}

void Renderer::WriteCapture(RHI::GpuResource&& readback, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, uint64_t fenceValue)
{
    const std::filesystem::path path = std::move(m_capturePath);
    m_capturePath.clear();
    if (!readback)
    {
        Log::Error("Capture failed: no readback buffer");
        return;
    }
    // 캡처 프레임만 GPU 완료를 기다린다 (측정 실행에서는 쓰지 않는다).
    m_directQueue->WaitForValue(fenceValue);
    void* mapped = nullptr;
    const D3D12_RANGE readRange{ 0, static_cast<SIZE_T>(footprint.Footprint.RowPitch) * footprint.Footprint.Height };
    RHI_CHECK(readback.Get()->Map(0, &readRange, &mapped));
    std::string error;
    // back buffer는 R8G8B8A8_UNORM이고 _SRGB RTV로 그렸으므로 바이트가 이미 sRGB 인코딩이다.
    const bool written = Asset::WritePngRgba8(path, static_cast<const uint8_t*>(mapped), footprint.Footprint.Width,
        footprint.Footprint.Height, footprint.Footprint.RowPitch, error);
    const D3D12_RANGE noWrite{ 0, 0 };
    readback.Get()->Unmap(0, &noWrite);
    m_releaseQueue->Release(std::move(readback));
    if (written)
    {
        Log::Info("Capture: frame {} written to {}", m_frameIndex, path.string());
    }
    else
    {
        Log::Error("Capture failed ({}): {}", path.string(), error);
    }
}
