#include "Renderer/RayTracingPlan.h"

#include <algorithm>
#include <cmath>

namespace RayTracing
{
    namespace
    {
        // D3D12_RAYTRACING_INSTANCE_DESC::InstanceID는 24비트다. 가장 높은 비트는 동적 인스턴스 표시라(M9-5, kDynamicInstanceIdBit)
        // 씬 표 번호는 23비트까지 쓴다.
        constexpr uint32_t kMaxInstanceId = kDynamicInstanceIdBit - 1;

        GeometryRecord MakeRecord(const PrimitiveInput& primitive)
        {
            GeometryRecord record;
            record.firstIndex = primitive.firstIndex;
            record.baseVertex = primitive.baseVertex;
            record.materialIndex = primitive.materialIndex;
            record.flags = (primitive.alphaTested ? kGeometryFlagAlphaTested : 0u) | (primitive.doubleSided ? kGeometryFlagDoubleSided : 0u);
            return record;
        }
    }

    const char* BlasGranularityName(BlasGranularity granularity)
    {
        switch (granularity)
        {
        case BlasGranularity::Mesh: return "mesh";
        case BlasGranularity::Draw: return "draw";
        }
        return "?";
    }

    bool ParseBlasGranularity(std::wstring_view name, BlasGranularity& out)
    {
        if (name == L"mesh") { out = BlasGranularity::Mesh; return true; }
        if (name == L"draw") { out = BlasGranularity::Draw; return true; }
        return false;
    }

    ScenePlan PlanScene(const std::vector<PrimitiveInput>& primitives, const std::vector<MeshInput>& meshes,
        const std::vector<uint32_t>& objectMeshes, BlasGranularity granularity)
    {
        ScenePlan plan;
        const auto validPrimitive = [&](uint32_t p) { return p < primitives.size() && primitives[p].indexCount != 0; };

        if (granularity == BlasGranularity::Mesh)
        {
            // 메시마다 BLAS 하나. 오브젝트가 쓰는 메시만, 메시 번호 순서로 만든다.
            std::vector<uint32_t> meshBlas(meshes.size(), UINT32_MAX);
            std::vector<bool> used(meshes.size(), false);
            for (const uint32_t mesh : objectMeshes)
            {
                if (mesh < meshes.size())
                {
                    used[mesh] = true;
                }
            }
            for (uint32_t m = 0; m < meshes.size(); ++m)
            {
                if (!used[m])
                {
                    continue;
                }
                BlasPlan blas;
                blas.firstGeometry = static_cast<uint32_t>(plan.geometries.size());
                blas.mesh = m;
                for (uint32_t i = 0; i < meshes[m].primitiveCount; ++i)
                {
                    const uint32_t p = meshes[m].firstPrimitive + i;
                    if (!validPrimitive(p))
                    {
                        continue;
                    }
                    plan.geometries.push_back(MakeRecord(primitives[p]));
                    plan.geometryPrimitive.push_back(p);
                    ++blas.geometryCount;
                }
                if (blas.geometryCount == 0)
                {
                    continue;
                }
                meshBlas[m] = static_cast<uint32_t>(plan.blases.size());
                plan.blases.push_back(blas);
            }
            for (uint32_t o = 0; o < objectMeshes.size(); ++o)
            {
                const uint32_t mesh = objectMeshes[o];
                if (mesh >= meshes.size() || meshBlas[mesh] == UINT32_MAX)
                {
                    continue;
                }
                const uint32_t blas = meshBlas[mesh];
                plan.instances.push_back({ o, blas, plan.blases[blas].firstGeometry });
            }
        }
        else
        {
            // primitive마다 BLAS 하나. 오브젝트가 같은 메시를 쓰면 같은 BLAS를 나눠 쓴다.
            std::vector<uint32_t> primitiveBlas(primitives.size(), UINT32_MAX);
            for (uint32_t o = 0; o < objectMeshes.size(); ++o)
            {
                const uint32_t mesh = objectMeshes[o];
                if (mesh >= meshes.size())
                {
                    continue;
                }
                for (uint32_t i = 0; i < meshes[mesh].primitiveCount; ++i)
                {
                    const uint32_t p = meshes[mesh].firstPrimitive + i;
                    if (!validPrimitive(p))
                    {
                        continue;
                    }
                    if (primitiveBlas[p] == UINT32_MAX)
                    {
                        BlasPlan blas;
                        blas.firstGeometry = static_cast<uint32_t>(plan.geometries.size());
                        blas.geometryCount = 1;
                        blas.mesh = mesh;
                        plan.geometries.push_back(MakeRecord(primitives[p]));
                        plan.geometryPrimitive.push_back(p);
                        primitiveBlas[p] = static_cast<uint32_t>(plan.blases.size());
                        plan.blases.push_back(blas);
                    }
                    const uint32_t blas = primitiveBlas[p];
                    plan.instances.push_back({ o, blas, plan.blases[blas].firstGeometry });
                }
            }
        }

        if (!plan.geometries.empty() && plan.geometries.size() - 1 > kMaxInstanceId)
        {
            return {};
        }
        return plan;
    }

    ScratchPlan PlanScratch(const std::vector<uint64_t>& scratchSizes, uint64_t budget, uint64_t alignment)
    {
        ScratchPlan plan;
        plan.offsets.resize(scratchSizes.size(), 0);
        ScratchBatch current;
        for (uint32_t i = 0; i < scratchSizes.size(); ++i)
        {
            const uint64_t size = AlignUp(std::max<uint64_t>(scratchSizes[i], 1), alignment);
            plan.totalBytes += size;
            plan.largestBytes = std::max(plan.largestBytes, size);
            const bool fits = budget == 0 || current.buildCount == 0 || current.bytes + size <= budget;
            if (!fits)
            {
                plan.batches.push_back(current);
                current = {};
                current.firstBuild = i;
            }
            if (current.buildCount == 0)
            {
                current.firstBuild = i;
            }
            plan.offsets[i] = current.bytes;
            current.bytes += size;
            ++current.buildCount;
        }
        if (current.buildCount != 0)
        {
            plan.batches.push_back(current);
        }
        for (const ScratchBatch& batch : plan.batches)
        {
            plan.bufferBytes = std::max(plan.bufferBytes, batch.bytes);
        }
        return plan;
    }

    PackedLayout PackBuffers(const std::vector<uint64_t>& sizes, uint64_t alignment)
    {
        PackedLayout layout;
        layout.offsets.reserve(sizes.size());
        for (const uint64_t size : sizes)
        {
            layout.totalBytes = AlignUp(layout.totalBytes, alignment);
            layout.offsets.push_back(layout.totalBytes);
            layout.totalBytes += size;
        }
        layout.totalBytes = AlignUp(layout.totalBytes, alignment);
        return layout;
    }

    const char* TlasUpdateModeName(TlasUpdateMode mode)
    {
        switch (mode)
        {
        case TlasUpdateMode::Auto: return "auto";
        case TlasUpdateMode::Rebuild: return "rebuild";
        case TlasUpdateMode::Refit: return "refit";
        }
        return "?";
    }

    bool ParseTlasUpdateMode(std::wstring_view name, TlasUpdateMode& out)
    {
        if (name == L"auto") { out = TlasUpdateMode::Auto; return true; }
        if (name == L"rebuild") { out = TlasUpdateMode::Rebuild; return true; }
        if (name == L"refit") { out = TlasUpdateMode::Refit; return true; }
        return false;
    }

    const char* TlasActionName(TlasAction action)
    {
        switch (action)
        {
        case TlasAction::Skip: return "skip";
        case TlasAction::Build: return "build";
        case TlasAction::Update: return "update";
        }
        return "?";
    }

    TlasAction ChooseTlasAction(TlasUpdateMode mode, uint32_t rebuildInterval, const TlasState& state, const TlasFrameInput& input)
    {
        if (!state.built)
        {
            // 인스턴스가 하나도 없으면 아직 만들 것이 없다 (읽는 쪽은 TLAS가 없다고 본다).
            return input.instanceCount == 0 ? TlasAction::Skip : TlasAction::Build;
        }
        // 구성이 바뀌면 refit할 수 없다 (인스턴스 수, BLAS가 같아야 한다). 빌드 플래그가 달라도 다시 빌드한다.
        if (input.instanceCount != state.instanceCount || input.structureVersion != state.structureVersion
            || state.allowUpdate != TlasModeAllowsUpdate(mode))
        {
            return TlasAction::Build;
        }
        switch (mode)
        {
        case TlasUpdateMode::Rebuild:
            return TlasAction::Build;
        case TlasUpdateMode::Refit:
            return TlasAction::Update;
        case TlasUpdateMode::Auto:
            if (!input.transformsChanged)
            {
                return TlasAction::Skip;
            }
            if (rebuildInterval != 0 && state.updatesSinceBuild >= rebuildInterval)
            {
                return TlasAction::Build;
            }
            return TlasAction::Update;
        }
        return TlasAction::Build;
    }

    void ApplyTlasAction(TlasState& state, TlasAction action, TlasUpdateMode mode, const TlasFrameInput& input)
    {
        switch (action)
        {
        case TlasAction::Skip:
            break;
        case TlasAction::Build:
            state.built = true;
            state.allowUpdate = TlasModeAllowsUpdate(mode);
            state.instanceCount = input.instanceCount;
            state.structureVersion = input.structureVersion;
            state.updatesSinceBuild = 0;
            break;
        case TlasAction::Update:
            ++state.updatesSinceBuild;
            break;
        }
    }

    void ToInstanceTransform(const float (&rowVector)[4][4], const float (&offset)[3], float (&out)[3][4])
    {
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
            {
                out[r][c] = rowVector[c][r];
            }
            out[r][3] = rowVector[3][r] + offset[r];
        }
    }

    void TestCopyOffset(uint32_t copy, uint32_t copies, float spacing, float (&out)[3])
    {
        uint32_t side = 1;
        while (side * side < copies)
        {
            ++side;
        }
        out[0] = static_cast<float>(copy % side) * spacing;
        out[1] = 0.0f;
        out[2] = static_cast<float>(copy / side) * spacing;
    }

    void TestMotionOffset(uint32_t instance, uint64_t frame, float amplitude, float (&out)[3])
    {
        if (amplitude == 0.0f)
        {
            out[0] = out[1] = out[2] = 0.0f;
            return;
        }
        // 한 바퀴 120프레임, 인스턴스마다 위상을 황금각만큼 민다.
        constexpr double kTwoPi = 6.283185307179586;
        constexpr double kGoldenAngle = 2.399963229728653;
        const double angle = static_cast<double>(frame % 120) * (kTwoPi / 120.0) + static_cast<double>(instance) * kGoldenAngle;
        out[0] = amplitude * static_cast<float>(std::cos(angle));
        out[1] = 0.0f;
        out[2] = amplitude * static_cast<float>(std::sin(angle));
    }

    bool IsDegenerateTransform(const float (&rowVector)[4][4], float minAxisLength)
    {
        const float minSquared = minAxisLength * minAxisLength;
        for (int axis = 0; axis < 3; ++axis)
        {
            const float x = rowVector[axis][0];
            const float y = rowVector[axis][1];
            const float z = rowVector[axis][2];
            if (!(x * x + y * y + z * z >= minSquared)) // NaN도 크기 없음으로
            {
                return true;
            }
        }
        return false;
    }

    uint8_t DynamicInstanceMask(const float (&rowVector)[4][4])
    {
        return IsDegenerateTransform(rowVector) ? kInstanceMaskHidden : kInstanceMaskVisible;
    }

    uint32_t TlasCapacityFor(uint32_t instanceCount)
    {
        uint32_t capacity = 64;
        while (capacity < instanceCount && capacity < (1u << 31))
        {
            capacity <<= 1;
        }
        return capacity;
    }

    const char* DeformingBlasUpdateName(DeformingBlasUpdate mode)
    {
        switch (mode)
        {
        case DeformingBlasUpdate::Auto: return "auto";
        case DeformingBlasUpdate::Rebuild: return "rebuild";
        case DeformingBlasUpdate::Refit: return "refit";
        }
        return "?";
    }

    bool ParseDeformingBlasUpdate(std::wstring_view name, DeformingBlasUpdate& out)
    {
        if (name == L"auto") { out = DeformingBlasUpdate::Auto; return true; }
        if (name == L"rebuild") { out = DeformingBlasUpdate::Rebuild; return true; }
        if (name == L"refit") { out = DeformingBlasUpdate::Refit; return true; }
        return false;
    }

    const char* BlasBuildPreferenceName(BlasBuildPreference preference)
    {
        switch (preference)
        {
        case BlasBuildPreference::FastTrace: return "trace";
        case BlasBuildPreference::FastBuild: return "build";
        }
        return "?";
    }

    bool ParseBlasBuildPreference(std::wstring_view name, BlasBuildPreference& out)
    {
        if (name == L"trace") { out = BlasBuildPreference::FastTrace; return true; }
        if (name == L"build") { out = BlasBuildPreference::FastBuild; return true; }
        return false;
    }

    TlasAction ChooseDeformingBlasAction(DeformingBlasUpdate mode, uint32_t rebuildInterval, const DeformingBlasState& state, uint64_t poseRevision)
    {
        if (!state.built || state.allowUpdate != DeformingBlasAllowsUpdate(mode))
        {
            return TlasAction::Build;
        }
        if (poseRevision == state.poseRevision)
        {
            return TlasAction::Skip;
        }
        switch (mode)
        {
        case DeformingBlasUpdate::Rebuild:
            return TlasAction::Build;
        case DeformingBlasUpdate::Refit:
            return TlasAction::Update;
        case DeformingBlasUpdate::Auto:
            return rebuildInterval != 0 && state.updatesSinceBuild >= rebuildInterval ? TlasAction::Build : TlasAction::Update;
        }
        return TlasAction::Build;
    }

    void ApplyDeformingBlasAction(DeformingBlasState& state, TlasAction action, DeformingBlasUpdate mode, uint64_t poseRevision)
    {
        switch (action)
        {
        case TlasAction::Skip:
            break;
        case TlasAction::Build:
            state.built = true;
            state.allowUpdate = DeformingBlasAllowsUpdate(mode);
            state.updatesSinceBuild = 0;
            state.poseRevision = poseRevision;
            break;
        case TlasAction::Update:
            ++state.updatesSinceBuild;
            state.poseRevision = poseRevision;
            break;
        }
    }
}
