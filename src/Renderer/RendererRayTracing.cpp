// Renderer의 TLAS 프레임 준비: 동작(건너뜀·refit·rebuild) 고르기와 인스턴스 desc 업로드(PrepareTlas), TLAS import와
// TlasBuild 패스(DeclareTlasPass) (결정 0048). RT 패스 상수는 RendererPassConstants.cpp, RT 통계 로그는 RendererStats.cpp.

#include "Renderer/Renderer.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "RHI/PixEvents.h"

#include <algorithm>
#include <cstring>
#include <span>

void Renderer::PrepareTlas(bool drawScene, std::span<const SceneObject> objects, bool skinnedInTlas, FrameGraphInputs& in)
{
    if (!m_features.rayTracing.tlas || !m_rtScene || !drawScene)
    {
        return;
    }
    const RayTracingGeometry& geometry = m_scene->RtGeometry();
    if (geometry.Empty())
    {
        if (!m_rtMissingBlasLogged)
        {
            m_rtMissingBlasLogged = true;
            Log::Warning("Ray tracing: the scene has no BLAS (load it with --rt-blas on); drawing without the TLAS");
        }
        return;
    }

    // 동적 메시 프록시(큐브)는 큐브 BLAS 하나를 같이 쓰는 인스턴스로 같은 TLAS에 들어간다 (M9-5, 결정 0064).
    // 스킨드 프록시(M10-3, 결정 0074, 0075)는 프록시마다 자기 BLAS로 큐브 뒤 동적 번호에 들어간다. 스키닝 패스가 있는 프레임(디퍼드)만.
    TlasDynamicInstances dynamic;
    if (m_rtDynamic.Built())
    {
        dynamic.objects = m_proxies.Objects(ProxyMesh::Cube);
        if (skinnedInTlas && m_skinning && m_skinning->FrameIndex() == m_frameIndex)
        {
            const SkinnedBlas::FrameResult blas = m_skinnedBlas.Prepare(*m_skinning, m_features.rayTracing.skinnedBlas);
            if (blas.layoutChanged)
            {
                ++m_rtStructureVersion; // BLAS 주소가 바뀌었다 (TLAS rebuild)
            }
            if (blas.contentChanged)
            {
                m_rtTransformsDirty = true; // BLAS 경계가 바뀌었다 (TLAS refit 이상)
            }
            if (blas.any)
            {
                dynamic.skinnedObjects = m_proxies.Objects(ProxyMesh::Skinned);
                dynamic.skinnedBlas = m_skinnedBlas.Addresses();
                in.tlasSkinned = true;
            }
        }
        const bool anyDynamic = !dynamic.objects.empty() || !dynamic.skinnedObjects.empty();
        dynamic.blas = anyDynamic ? m_rtDynamic.CubeBlas() : 0;
        if (dynamic.objects.size() + dynamic.skinnedObjects.size() > RayTracing::kMaxDynamicInstances)
        {
            Log::Fatal("Ray tracing: {} dynamic proxies exceed the TLAS InstanceID range", dynamic.objects.size() + dynamic.skinnedObjects.size());
        }
    }

    RayTracingScene::Stats& stats = m_rtScene->MutableStats();
    ++stats.frames;
    const RayTracing::TlasUpdateMode mode = m_features.rayTracing.update;
    const bool allowUpdate = RayTracing::TlasModeAllowsUpdate(mode);
    RayTracing::TlasFrameInput input;
    input.structureVersion = m_rtStructureVersion;
    // 구성이 그대로면 앞 수를 쓴다 (건너뛰는 프레임에 인스턴스를 세지 않는다).
    input.instanceCount = m_tlasState.built && m_tlasState.structureVersion == m_rtStructureVersion
        ? m_tlasState.instanceCount : RayTracingScene::CountInstances(geometry, m_proxies.SceneSlots(), m_rtTest, dynamic);
    input.transformsChanged = m_rtTransformsDirty || m_rtTest.motion != 0.0f;
    m_rtTransformsDirty = false;
    if (m_rtScene->Reserve(input.instanceCount, allowUpdate))
    {
        m_tlasState = {}; // 새 버퍼에는 내용이 없다
    }
    const RayTracing::TlasAction action = RayTracing::ChooseTlasAction(mode, m_features.rayTracing.rebuildInterval, m_tlasState, input);
    RayTracing::ApplyTlasAction(m_tlasState, action, mode, input);
    switch (action)
    {
    case RayTracing::TlasAction::Skip: ++stats.skips; break;
    case RayTracing::TlasAction::Build: ++stats.builds; break;
    case RayTracing::TlasAction::Update: ++stats.updates; break;
    }
    stats.maxInstances = std::max(stats.maxInstances, input.instanceCount);
    stats.maxDynamicInstances = std::max(stats.maxDynamicInstances, static_cast<uint32_t>(dynamic.blas != 0 ? dynamic.objects.size() : 0));
    stats.maxSkinnedInstances = std::max(stats.maxSkinnedInstances, static_cast<uint32_t>(dynamic.skinnedObjects.size()));
    in.tlas = m_tlasState.built;
    in.tlasDynamic = dynamic.blas != 0;
    in.tlasCubeInstances = dynamic.blas != 0 ? static_cast<uint32_t>(dynamic.objects.size()) : 0;
    in.tlasSkinnedInstances = static_cast<uint32_t>(dynamic.skinnedObjects.size());
    in.tlasAction = action;
    in.tlasAllowUpdate = allowUpdate;
    in.tlasInstanceCount = input.instanceCount;
    if (action == RayTracing::TlasAction::Skip)
    {
        return;
    }

    // 인스턴스 desc (프록시 트랜스폼 + BLAS 주소) → 업로드 링. 빌드가 업로드 힙에서 바로 읽는다 (D3D12 허용, 16바이트 정렬).
    const int64_t start = Clock::Now();
    uint32_t hidden = 0;
    RayTracingScene::GatherInstances(geometry, objects, m_proxies.SceneSlots(), m_rtTest, m_frameIndex, m_rtInstances, dynamic, &hidden);
    stats.hiddenInstances += hidden;
    if (m_rtInstances.size() != input.instanceCount)
    {
        Log::Fatal("Ray tracing: gathered {} TLAS instances, expected {}", m_rtInstances.size(), input.instanceCount);
    }
    const uint64_t bytes = m_rtInstances.size() * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
    if (bytes != 0)
    {
        const RHI::UploadRing::Allocation allocation = m_uploadRing->Allocate(bytes, D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT);
        std::memcpy(allocation.cpu, m_rtInstances.data(), bytes);
        in.tlasInstances = allocation.gpu;
    }
    stats.gatherTicks += Clock::Now() - start;
    stats.instanceDescBytes += bytes;
}

RG::ResourceHandle Renderer::DeclareTlasPass(const FrameGraphInputs& in, RG::ResourceHandle skinnedBlas)
{
    if (!in.tlas)
    {
        return {};
    }
    // 가속 구조는 RAYTRACING_ACCELERATION_STRUCTURE 고정 상태로 import한다 (결정 0044). scratch는 COMMON 버퍼라 UAV로 암묵 승격한다.
    const RG::ImportState asState = RG::ImportState::Keep(D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    RG::BufferDesc tlasDesc;
    tlasDesc.size = m_rtScene->TlasBytes();
    const RG::ResourceHandle tlas = m_graph.ImportBuffer("TLAS", m_rtScene->Tlas(), tlasDesc, asState);
    if (in.tlasAction == RayTracing::TlasAction::Skip)
    {
        return tlas; // 앞 프레임의 TLAS를 그대로 읽는다 (그래프 안의 첫 사용이라 배리어가 없다)
    }
    const RayTracingGeometry& geometry = m_scene->RtGeometry();
    RG::BufferDesc blasDesc;
    blasDesc.size = geometry.BlasBufferBytes();
    const RG::ResourceHandle blas = m_graph.ImportBuffer("BLAS", geometry.BlasBuffer(), blasDesc, asState);
    // 큐브 BLAS (M9-5): 동적 인스턴스가 있는 빌드·refit은 이것도 읽는다. 로드 때 빌드가 끝나 있어 배리어는 없다 (0044와 같다).
    RG::ResourceHandle dynamicBlas;
    if (in.tlasDynamic)
    {
        RG::BufferDesc dynamicDesc;
        dynamicDesc.size = m_rtDynamic.Geometry().BlasBufferBytes();
        dynamicBlas = m_graph.ImportBuffer("DynamicBLAS", m_rtDynamic.Geometry().BlasBuffer(), dynamicDesc, asState);
    }
    RG::BufferDesc scratchDesc;
    scratchDesc.size = m_rtScene->ScratchBytes();
    const RG::ResourceHandle scratch = m_graph.ImportBuffer("TLASScratch", m_rtScene->Scratch(), scratchDesc);
    const RayTracing::TlasAction action = in.tlasAction;
    const D3D12_GPU_VIRTUAL_ADDRESS instances = in.tlasInstances;
    const uint32_t count = in.tlasInstanceCount;
    const bool allowUpdate = in.tlasAllowUpdate;
    RG::PassBuilder pass = m_graph.AddPass("TlasBuild", RG::PassType::Compute);
    pass.Read(blas, RG::Access::AccelerationStructureRead);
    if (dynamicBlas.IsValid())
    {
        pass.Read(dynamicBlas, RG::Access::AccelerationStructureRead);
    }
    // 스킨드 BLAS (M10-3): 이 프레임 SkinnedBlasBuild가 썼으면 빌드 → 읽기 UAV 배리어를 그래프가 넣는다 (0044).
    if (skinnedBlas.IsValid())
    {
        pass.Read(skinnedBlas, RG::Access::AccelerationStructureRead);
    }
    pass.Write(scratch, RG::Access::Uav)
        .Write(tlas, RG::Access::AccelerationStructureBuild)
        .Execute([this, action, instances, count, allowUpdate](ID3D12GraphicsCommandList* commandList)
        {
            PIX_GPU_SCOPE(commandList, RHI::PixColor::Upload, "TLAS %s (%u instances)", RayTracing::TlasActionName(action), count);
            m_rtScene->Record(commandList, action, instances, count, allowUpdate);
        });
    return tlas;
}
