#include "Renderer/RenderCommands.h"

#include "Asset/SceneData.h"
#include "Renderer/Renderer.h"

#include <cassert>

// 람다는 이 클래스(Renderer의 friend) 멤버 함수 안의 지역 클래스라 Renderer의 렌더 쪽(private) 함수를 부를 수 있다.
// 렌더 쪽 함수는 Renderer::ExecuteCommands 안에서만 불린다.

ProxyId RenderCommands::AllocateId()
{
    if (!m_freeIds.empty())
    {
        const ProxyId id = m_freeIds.back();
        m_freeIds.pop_back();
        return id;
    }
    return m_nextId++;
}

void RenderCommands::CreateProxies(ProxyMesh mesh, std::span<const SceneObject> data, std::span<ProxyId> outIds, uint32_t firstSceneObject)
{
    assert(outIds.size() == data.size());
    if (data.empty())
    {
        return;
    }
    const std::span<ProxyId> ids = m_queue->AllocateArray<ProxyId>(data.size());
    for (size_t i = 0; i < ids.size(); ++i)
    {
        ids[i] = AllocateId();
        outIds[i] = ids[i];
    }
    m_liveProxies += static_cast<uint32_t>(ids.size());
    const std::span<const SceneObject> copy = m_queue->CopyArray(data);
    m_queue->Enqueue([mesh, ids, copy, firstSceneObject](Renderer& renderer)
    {
        renderer.CreateProxies(mesh, ids, copy, firstSceneObject);
    });
}

void RenderCommands::UpdateProxies(std::span<const ProxyId> ids, std::span<const SceneObject> data, bool cut)
{
    assert(ids.size() == data.size());
    if (ids.empty())
    {
        return;
    }
    const std::span<const ProxyId> idCopy = m_queue->CopyArray(ids);
    const std::span<const SceneObject> dataCopy = m_queue->CopyArray(data);
    m_queue->Enqueue([idCopy, dataCopy, cut](Renderer& renderer)
    {
        renderer.UpdateProxies(idCopy, dataCopy, cut);
    });
}

void RenderCommands::DestroyProxies(std::span<const ProxyId> ids)
{
    if (ids.empty())
    {
        return;
    }
    const std::span<const ProxyId> copy = m_queue->CopyArray(ids);
    for (const ProxyId id : ids)
    {
        m_freeIds.push_back(id);
    }
    assert(m_liveProxies >= ids.size());
    m_liveProxies -= static_cast<uint32_t>(ids.size());
    m_queue->Enqueue([copy](Renderer& renderer)
    {
        renderer.DestroyProxies(copy);
    });
}

void RenderCommands::LoadSkinnedMesh(std::shared_ptr<const Asset::Scene> scene, SkinnedMeshLoadResult* result)
{
    assert(scene && result);
    m_queue->Enqueue([scene = std::move(scene), result](Renderer& renderer) mutable
    {
        renderer.LoadSkinnedMesh(std::move(scene), *result);
    });
}

void RenderCommands::UnloadSkinnedMesh(SkinnedMeshId mesh)
{
    m_queue->Enqueue([mesh](Renderer& renderer)
    {
        renderer.UnloadSkinnedMesh(mesh);
    });
}

void RenderCommands::CreateSkinnedProxies(SkinnedMeshId mesh, std::span<const SceneObject> data, std::span<ProxyId> outIds)
{
    assert(outIds.size() == data.size());
    if (data.empty())
    {
        return;
    }
    const std::span<ProxyId> ids = m_queue->AllocateArray<ProxyId>(data.size());
    for (size_t i = 0; i < ids.size(); ++i)
    {
        ids[i] = AllocateId();
        outIds[i] = ids[i];
    }
    m_liveProxies += static_cast<uint32_t>(ids.size());
    const std::span<const SceneObject> copy = m_queue->CopyArray(data);
    m_queue->Enqueue([mesh, ids, copy](Renderer& renderer)
    {
        renderer.CreateSkinnedProxies(mesh, ids, copy);
    });
}

void RenderCommands::UpdateSkinnedPoses(std::span<const ProxyId> ids, std::span<const Math::Mat4> palettes, uint32_t jointsPerProxy)
{
    assert(palettes.size() == ids.size() * jointsPerProxy);
    if (ids.empty() || jointsPerProxy == 0)
    {
        return;
    }
    const std::span<const ProxyId> idCopy = m_queue->CopyArray(ids);
    const std::span<const Math::Mat4> paletteCopy = m_queue->CopyArray(palettes);
    m_queue->Enqueue([idCopy, paletteCopy, jointsPerProxy](Renderer& renderer)
    {
        renderer.UpdateSkinnedPoses(idCopy, paletteCopy, jointsPerProxy);
    });
}

void RenderCommands::LoadScene(std::shared_ptr<const Asset::Scene> scene, const SceneUploadOptions& options, SceneLoadResult* result)
{
    assert(scene && result);
    m_queue->Enqueue([scene = std::move(scene), options, result](Renderer& renderer)
    {
        result->loaded = renderer.LoadScene(*scene, options, result->stats);
    });
}

void RenderCommands::UnloadScene()
{
    m_queue->Enqueue([](Renderer& renderer)
    {
        renderer.UnloadScene();
    });
}

void RenderCommands::RequestCapture(const std::filesystem::path& path)
{
    m_queue->Enqueue([path](Renderer& renderer)
    {
        renderer.m_capturePath = path;
    });
}

void RenderCommands::RenderFrame(const FrameDesc& frame)
{
    m_queue->Enqueue([frame](Renderer& renderer)
    {
        renderer.RenderFrame(frame);
    });
}

void RenderCommands::Resize(uint32_t width, uint32_t height)
{
    m_queue->Enqueue([width, height](Renderer& renderer)
    {
        renderer.Resize(width, height);
    });
}

void RenderCommands::SetFramesInFlight(uint32_t count)
{
    m_queue->Enqueue([count](Renderer& renderer)
    {
        renderer.SetFramesInFlight(count);
    });
}

void RenderCommands::SetRenderFeatures(const RenderFeatures& features)
{
    m_queue->Enqueue([features](Renderer& renderer)
    {
        renderer.SetRenderFeatures(features);
    });
}

void RenderCommands::UpdateUiTextures(ImVector<ImTextureData*>* textures)
{
    m_queue->Enqueue([textures](Renderer& renderer)
    {
        renderer.UpdateUiTextures(textures);
    });
}

void RenderCommands::CaptureResourceState(std::string reason, ResourceSnapshot* out)
{
    assert(out);
    m_queue->Enqueue([reason = std::move(reason), out](Renderer& renderer)
    {
        renderer.LogReleaseStats(reason.c_str());
        *out = renderer.GetResourceSnapshot();
    });
}

void RenderCommands::Shutdown(RendererShutdownResult* out)
{
    assert(out);
    m_queue->Enqueue([out](Renderer& renderer)
    {
        *out = renderer.Shutdown();
    });
}
