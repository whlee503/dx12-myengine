#include "Renderer/UiDrawSnapshot.h"

#include <imgui.h>

#include <cstring>

namespace
{
    // ImVector의 operator=는 먼저 메모리를 놓는다. 용량을 다시 쓰려고 resize + memcpy로 복사한다.
    template <class T>
    uint64_t CopyVector(ImVector<T>& dst, const ImVector<T>& src)
    {
        dst.resize(src.Size);
        if (src.Size > 0)
        {
            std::memcpy(dst.Data, src.Data, static_cast<size_t>(src.Size) * sizeof(T));
        }
        return static_cast<uint64_t>(src.Size) * sizeof(T);
    }
}

UiDrawSnapshot::UiDrawSnapshot()
    : m_data(std::make_unique<ImDrawData>())
{
}

UiDrawSnapshot::~UiDrawSnapshot()
{
    for (ImDrawList* list : m_lists)
    {
        IM_DELETE(list);
    }
}

void UiDrawSnapshot::Capture(const ImDrawData& source)
{
    ImDrawData& data = *m_data;
    data.Valid = source.Valid;
    data.FrameCount = source.FrameCount;
    data.TotalIdxCount = source.TotalIdxCount;
    data.TotalVtxCount = source.TotalVtxCount;
    data.DisplayPos = source.DisplayPos;
    data.DisplaySize = source.DisplaySize;
    data.FramebufferScale = source.FramebufferScale;
    data.OwnerViewport = nullptr;
    // 텍스처 갱신은 RenderThread::CaptureUi가 따로 한다. 백엔드가 컨텍스트의 텍스처 목록을 보지 않게 비운다.
    data.Textures = nullptr;
    data.CmdLists.resize(0);

    uint64_t bytes = 0;
    for (int i = 0; i < source.CmdLists.Size; ++i)
    {
        const ImDrawList* src = source.CmdLists[i];
        if (static_cast<size_t>(i) >= m_lists.size())
        {
            // 공유 데이터 없이 만든다. 그리기 데이터를 담기만 하고 이 리스트에 그리지 않는다 (ImDrawList::CloneOutput과 같다).
            m_lists.push_back(IM_NEW(ImDrawList)(nullptr));
        }
        ImDrawList* dst = m_lists[static_cast<size_t>(i)];
        bytes += CopyVector(dst->CmdBuffer, src->CmdBuffer);
        bytes += CopyVector(dst->IdxBuffer, src->IdxBuffer);
        bytes += CopyVector(dst->VtxBuffer, src->VtxBuffer);
        dst->Flags = src->Flags;
        // 텍스처 참조를 ImTextureID로 푼다. 렌더 스레드가 컨텍스트의 ImTextureData를 따라가지 않게 한다.
        for (ImDrawCmd& cmd : dst->CmdBuffer)
        {
            if (cmd.UserCallback == nullptr)
            {
                cmd.TexRef = ImTextureRef(cmd.GetTexID());
            }
        }
        data.CmdLists.push_back(dst);
    }
    m_copiedBytes = bytes;
}

ImDrawData* UiDrawSnapshot::Data() const
{
    if (!m_data->Valid || m_data->CmdLists.Size == 0)
    {
        return nullptr;
    }
    return m_data.get();
}
