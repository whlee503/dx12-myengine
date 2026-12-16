// Renderer의 패스 상수 업로드: 캐스케이드 섀도우, RT 섀도우, RT 반사, 반사 디노이즈 상수를 업로드 링에 쓴다 (결정 0048).

#include "Renderer/Renderer.h"

#include "Core/Log.h"
#include "Renderer/CascadeShadows.h"
#include "Renderer/DenoiseMath.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <iterator>
#include <string>

namespace
{
    // RT 섀도우 광선 (M6-3, 결정 0045). 원점 노멀 오프셋의 하한(m, 가까운 픽셀에서 깊이 복원 오차를 넘는 값)과 광선 길이(m, 방향광).
    constexpr float kRtShadowMinOffset = 0.001f;
    constexpr float kRtShadowRayMax = 1000.0f;
    // RT 반사 광선 (M6-4, 결정 0046). 오프셋 하한과 광선 길이는 섀도우와 같은 값 (miss = 하늘 kBackgroundColor).
    constexpr float kRtReflectionMinOffset = kRtShadowMinOffset;
    constexpr float kRtReflectionRayMax = kRtShadowRayMax;
    // RT 반사 디노이즈 (M6-5, 결정 0047). 같은 면 판정: 평면 거리 < 카메라 거리 × 2 %, 기하 노멀 cos > 0.9.
    // history 상자 γ 1.25, spatial 평면 무게 폭 = 화면 픽셀 크기 × 간격, 셰이딩 노멀 무게 cos^8.
    constexpr float kDenoisePlaneThreshold = 0.02f;
    constexpr float kDenoiseNormalThreshold = 0.9f;
    constexpr float kDenoiseClampGamma = 1.25f;
    constexpr float kDenoiseSpatialPlaneSigma = 1.0f;
    constexpr float kDenoiseSpatialNormalPower = 8.0f;
}

void Renderer::UploadRtShadowConstants(const SceneView& view, uint32_t height, ShadowFrame& out)
{
    const RtShadowSettings& rt = m_features.shadows.rt;
    const RayTracingGeometry& geometry = m_scene->RtGeometry();
    DeferredPasses::ShadowConstants constants;
    constants.reversedZ = m_deferred->ReversedZ() ? 1u : 0u;
    constants.tlas = m_rtScene->Srv();
    constants.geometryTable = geometry.GeometryTableSrv();
    constants.vertexBuffer = geometry.VertexBufferSrv();
    constants.indexBuffer = geometry.IndexBufferSrv();
    constants.materialBuffer = m_scene->MaterialBufferIndex();
    uint32_t flags = 0;
    if (rt.cull == RtShadowCull::Back)
    {
        flags |= D3D12_RAY_FLAG_CULL_BACK_FACING_TRIANGLES;
    }
    else if (rt.cull == RtShadowCull::Front)
    {
        flags |= D3D12_RAY_FLAG_CULL_FRONT_FACING_TRIANGLES;
    }
    if (!rt.alphaTest)
    {
        flags |= D3D12_RAY_FLAG_FORCE_OPAQUE;
    }
    constants.rayFlags = flags;
    constants.frameIndex = static_cast<uint32_t>(m_frameIndex);
    constants.coneTan = std::tan(rt.coneAngleDegrees * (3.14159265358979f / 180.0f));
    // 거리 1 m에서 화면 픽셀 하나의 월드 크기 = 2 tan(fovY / 2) / 높이. 원점 오프셋은 그 배수 (CSM 노멀 오프셋의 텍셀 배수와 같은 생각).
    constants.offsetPerMeter = rt.normalOffsetPixels * 2.0f * std::tan(view.cameraFovY * 0.5f) / static_cast<float>(std::max(height, 1u));
    constants.offsetMin = kRtShadowMinOffset;
    constants.rayMax = kRtShadowRayMax;
    const RHI::UploadRing::Allocation allocation = m_uploadRing->Allocate(sizeof(constants), RHI::UploadRing::kConstantBufferAlignment);
    std::memcpy(allocation.cpu, &constants, sizeof(constants));
    out.constants = allocation.gpu;
    out.cascades = 0;
}

D3D12_GPU_VIRTUAL_ADDRESS Renderer::UploadRtReflectionConstants(const SceneView& view, const DeferredPasses::Constants& deferredConstants,
    uint32_t height, const MeshPass::ObjectBuffer& dynamicObjects, const MeshPass::ObjectBuffer& skinnedObjects,
    const FrameGraphInputs& tlasFrame)
{
    const ReflectionSettings& r = m_features.reflections;
    const RayTracingGeometry& geometry = m_scene->RtGeometry();
    RayTracingPasses::ReflectionConstants constants;
    constants.inverseViewProjection = deferredConstants.inverseViewProjection;
    constants.cameraPosition = deferredConstants.cameraPosition;
    constants.frameIndex = static_cast<uint32_t>(m_frameIndex) + r.seedOffset;
    constants.lightDirection = deferredConstants.lightDirection;
    constants.normalEncoding = deferredConstants.normalEncoding;
    constants.lightColor = deferredConstants.lightColor;
    uint32_t flags = 0;
    if (r.sampling == RtReflectionSampling::Ggx)
    {
        flags |= RayTracingPasses::kFlagGgx;
    }
    if (r.mip == RtReflectionMip::RayCone)
    {
        flags |= RayTracingPasses::kFlagRayCone;
    }
    if (r.hitShadows)
    {
        flags |= RayTracingPasses::kFlagHitShadows;
    }
    constants.flags = flags;
    constants.ambientColor = deferredConstants.ambientColor;
    constants.maxRoughness = r.maxRoughness;
    constants.backgroundColor = deferredConstants.backgroundColor;
    constants.roughnessFade = r.roughnessFade;
    constants.tlas = m_rtScene->Srv();
    constants.geometryTable = geometry.GeometryTableSrv();
    constants.vertexBuffer = geometry.VertexBufferSrv();
    constants.indexBuffer = geometry.IndexBufferSrv();
    constants.materialBuffer = m_scene->MaterialBufferIndex();
    constants.rayFlags = r.alphaTest ? 0u : static_cast<uint32_t>(D3D12_RAY_FLAG_FORCE_OPAQUE);
    // 거리 1 m의 화면 픽셀 크기 = 픽셀 각 (작은 각 근사). 원점 오프셋은 그 배수 (0045), ray cone은 그 각으로 퍼진다.
    const float pixelAngle = 2.0f * std::tan(view.cameraFovY * 0.5f) / static_cast<float>(std::max(height, 1u));
    constants.offsetPerMeter = r.normalOffsetPixels * pixelAngle;
    constants.offsetMin = kRtReflectionMinOffset;
    constants.rayMax = kRtReflectionRayMax;
    constants.pixelSpreadAngle = pixelAngle;
    constants.overrideMode = static_cast<uint32_t>(r.materialOverride);
    constants.overrideRoughness = r.overrideRoughness;
    constants.overrideMetallic = r.overrideMetallic;
    constants.debugView = deferredConstants.debugView;
    constants.resolutionShift = r.resolution == RtReflectionResolution::Half ? 1u : 0u;
    constants.reversedZ = m_deferred->ReversedZ() ? 1u : 0u;
    const uint32_t cubeCount = tlasFrame.tlasCubeInstances;
    const uint32_t skinnedCount = tlasFrame.tlasSkinnedInstances;
    if (m_rtDynamic.Built() && cubeCount + skinnedCount > 0)
    {
        // 동적 인스턴스 표 (M9-5 결정 0064, M10-3 결정 0075): 동적 번호(TLAS InstanceID 하위 23비트) 순서로 큐브, 스킨드.
        // 오브젝트 배열과 표가 같은 업로드 링에 있어 SRV 하나(링 전체 raw SRV)로 읽는다.
        const RHI::UploadRing::Allocation table =
            m_uploadRing->Allocate(sizeof(RayTracing::DynamicInstanceRecord) * (cubeCount + skinnedCount), 16);
        auto* records = reinterpret_cast<RayTracing::DynamicInstanceRecord*>(table.cpu);
        const RayTracingGeometry& cube = m_rtDynamic.Geometry();
        for (uint32_t i = 0; i < cubeCount; ++i)
        {
            RayTracing::DynamicInstanceRecord record;
            record.geometryTable = cube.GeometryTableSrv();
            record.vertexBuffer = cube.VertexBufferSrv();
            record.indexBuffer = cube.IndexBufferSrv();
            record.materialBuffer = UINT32_MAX;
            record.objectOffset = dynamicObjects.byteOffset + i * static_cast<uint32_t>(sizeof(SceneObject));
            record.flags = RayTracing::kDynamicInstanceFlagObjectColor;
            records[i] = record;
        }
        const uint32_t pool = m_skinning ? m_skinning->CurrentPool() : 0;
        for (uint32_t j = 0; j < skinnedCount; ++j)
        {
            // 인스턴스가 없는 프록시는 TLAS 마스크가 0이라 맞지 않는다. 칸만 채운다 (큐브 표를 가리킨다).
            RayTracing::DynamicInstanceRecord record;
            record.geometryTable = cube.GeometryTableSrv();
            record.vertexBuffer = cube.VertexBufferSrv();
            record.indexBuffer = cube.IndexBufferSrv();
            record.materialBuffer = UINT32_MAX;
            record.objectOffset = skinnedObjects.byteOffset + j * static_cast<uint32_t>(sizeof(SceneObject));
            record.flags = RayTracing::kDynamicInstanceFlagObjectColor;
            const GpuSkinning::FrameInstanceView instance = m_skinning->FrameInstance(j);
            GpuSkinning::RtMesh mesh;
            if (instance.mesh != kInvalidSkinnedMesh && m_skinning->GetRtMesh(instance.mesh, mesh))
            {
                record.geometryTable = mesh.geometryTableSrv;
                record.vertexBuffer = m_skinning->PoolSrv(pool);
                record.indexBuffer = mesh.indexSrv;
                record.materialBuffer = mesh.materialSrv;
                record.vertexBase = instance.offset;
                record.flags = 0;
            }
            records[cubeCount + j] = record;
        }
        constants.dynamicInstanceBuffer = m_uploadRingSrv;
        constants.dynamicInstanceOffset = static_cast<uint32_t>(table.offset);
    }
    const RHI::UploadRing::Allocation allocation = m_uploadRing->Allocate(sizeof(constants), RHI::UploadRing::kConstantBufferAlignment);
    std::memcpy(allocation.cpu, &constants, sizeof(constants));
    return allocation.gpu;
}

D3D12_GPU_VIRTUAL_ADDRESS Renderer::UploadDenoiseConstants(const SceneView& view, const DeferredPasses::Constants& deferredConstants,
    uint32_t width, uint32_t height, bool historyValid)
{
    const ReflectionSettings& r = m_features.reflections;
    const RtDenoiseSettings& d = r.denoise;
    DenoisePasses::Constants constants;
    constants.inverseViewProjection = deferredConstants.inverseViewProjection;
    constants.previousViewProjection = view.previousViewProjection;
    constants.previousInverseViewProjection = view.previousViewProjection.Inverse();
    constants.cameraPosition = view.cameraPosition;
    constants.historyValid = historyValid ? 1u : 0u;
    // SceneView에는 앞 카메라 위치가 없다. 앞 행렬에서 얻는다 (cameraCut이면 지금 행렬과 같고 history도 읽지 않는다).
    constants.previousCameraPosition = DenoiseMath::CameraPositionFromViewProjection(view.previousViewProjection);
    uint32_t flags = 0;
    if (d.reprojection == RtDenoiseReprojection::HitDistance)
    {
        flags |= DenoisePasses::kFlagHitReprojection;
    }
    if (d.clamp)
    {
        flags |= DenoisePasses::kFlagClamp;
    }
    constants.flags = flags;
    constants.normalEncoding = deferredConstants.normalEncoding;
    constants.reversedZ = m_deferred->ReversedZ() ? 1u : 0u;
    constants.resolutionShift = r.resolution == RtReflectionResolution::Half ? 1u : 0u;
    constants.maxHistoryFrames = d.maxHistoryFrames;
    constants.maxRoughness = r.maxRoughness;
    constants.overrideMode = static_cast<uint32_t>(r.materialOverride);
    constants.overrideRoughness = r.overrideRoughness;
    constants.pixelAngle = 2.0f * std::tan(view.cameraFovY * 0.5f) / static_cast<float>(std::max(height, 1u));
    constants.planeThreshold = kDenoisePlaneThreshold;
    constants.normalThreshold = kDenoiseNormalThreshold;
    constants.clampGamma = kDenoiseClampGamma;
    constants.spatialPlaneSigma = kDenoiseSpatialPlaneSigma;
    constants.spatialNormalPower = kDenoiseSpatialNormalPower;
    constants.width = width;
    constants.height = height;
    const RHI::UploadRing::Allocation allocation = m_uploadRing->Allocate(sizeof(constants), RHI::UploadRing::kConstantBufferAlignment);
    std::memcpy(allocation.cpu, &constants, sizeof(constants));
    return allocation.gpu;
}

void Renderer::UploadShadowConstants(const SceneView& view, const MeshPass::FrameConstants& sceneConstants, ShadowFrame& out)
{
    const ShadowSettings& shadows = m_features.shadows;
    CascadeShadows::Settings settings;
    settings.cascadeCount = shadows.cascadeCount;
    settings.mapSize = shadows.mapSize;
    settings.maxDistance = shadows.distance;
    settings.splitLambda = shadows.splitLambda;
    settings.stabilize = shadows.stabilize;
    CascadeShadows::Camera camera;
    camera.view = view.cameraView;
    camera.fovY = view.cameraFovY;
    camera.aspect = view.cameraAspect;
    camera.nearZ = view.cameraNearZ;
    camera.farZ = view.cameraFarZ;
    const CascadeShadows::Result result = CascadeShadows::Compute(settings, camera, sceneConstants.lightDirection);

    DeferredPasses::ShadowConstants constants;
    for (uint32_t i = 0; i < result.count; ++i)
    {
        const CascadeShadows::Cascade& cascade = result.cascades[i];
        constants.cascadeViewProjection[i] = cascade.viewProjection;
        constants.splitFar[i] = cascade.splitFar;
        constants.normalOffset[i] = cascade.texelWorldSize * m_features.shadows.normalOffsetTexels;

        MeshPass::FrameConstants cascadeConstants = sceneConstants;
        cascadeConstants.viewProjection = cascade.viewProjection;
        const RHI::UploadRing::Allocation allocation =
            m_uploadRing->Allocate(sizeof(cascadeConstants), RHI::UploadRing::kConstantBufferAlignment);
        std::memcpy(allocation.cpu, &cascadeConstants, sizeof(cascadeConstants));
        out.cascadeFrameConstants[i] = allocation.gpu;
    }
    constants.cameraForward = result.cameraForward;
    constants.cascadeCount = result.count;
    constants.texelSize = 1.0f / static_cast<float>(shadows.mapSize);
    constants.blendFraction = settings.blendFraction;
    constants.reversedZ = m_deferred->ReversedZ() ? 1u : 0u;
    const RHI::UploadRing::Allocation allocation = m_uploadRing->Allocate(sizeof(constants), RHI::UploadRing::kConstantBufferAlignment);
    std::memcpy(allocation.cpu, &constants, sizeof(constants));
    out.constants = allocation.gpu;
    out.cascades = result.count;

    if (result.cascades[0].radius != m_loggedCascadeRadius)
    {
        // 분할과 텍셀 크기는 시야각, 화면 비율, 분할 설정으로만 정해진다 (카메라 위치·회전과 상관없다). 바뀔 때만 남긴다.
        m_loggedCascadeRadius = result.cascades[0].radius;
        std::string text;
        for (uint32_t i = 0; i < result.count; ++i)
        {
            const CascadeShadows::Cascade& cascade = result.cascades[i];
            std::format_to(std::back_inserter(text), "{}[{}] {:.2f}..{:.2f} m, radius {:.2f} m, texel {:.2f} mm, origin texel ({:.3f}, {:.3f})",
                text.empty() ? "" : " | ", i, cascade.splitNear, cascade.splitFar, cascade.radius, cascade.texelWorldSize * 1000.0f,
                cascade.originTexelX, cascade.originTexelY);
        }
        Log::Info("Shadow cascades (frame {}, aspect {:.3f}): {}", m_frameIndex, camera.aspect, text);
    }
}
