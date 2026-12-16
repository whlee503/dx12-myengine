#pragma once

#include <cstdint>
#include <memory>
#include <vector>

struct ImDrawData;
struct ImDrawList;

// ImGui 그리기 데이터의 복사본 (M3-2, 결정 0023).
//
// ImGui::GetDrawData()가 돌려주는 ImDrawData와 그 ImDrawList들은 ImGui 컨텍스트가 갖고, 다음 ImGui::NewFrame에서 다시 쓴다.
// 렌더 스레드가 프레임 N을 기록하는 동안 게임 스레드가 N+1의 NewFrame을 부르면 그 데이터가 바뀐다. 그래서 게임 쪽이
// ImGui::Render 직후 이 객체에 복사하고, 프레임 명령은 이 복사본을 가리킨다.
//
// - 정점, 인덱스, 그리기 명령을 복사한다. 텍스처 참조는 복사할 때 ImTextureID(GPU 디스크립터 핸들)로 풀어 둔다. 렌더 스레드는
//   ImGui 컨텍스트의 ImTextureData를 읽지 않는다. 그러려면 복사 전에 텍스처가 올라가 있어야 한다 (RenderThread::CaptureUi가
//   필요하면 텍스처 갱신 명령을 넣고 flush한다).
// - Textures는 비운다. 백엔드의 RenderDrawData가 텍스처를 갱신하지 않는다.
// - 버퍼는 다음 Capture에서 다시 쓴다 (ImVector는 줄어들지 않는다). 한 번 커진 뒤로는 할당이 없다.
// - Capture와 소멸은 게임 스레드, Data는 렌더 스레드에서 부른다. 같은 복사본을 두 스레드가 동시에 쓰지 않는 것은
//   RenderThread가 지킨다 (복사본은 명령 큐마다 하나이고, 그 큐가 다 실행된 뒤에만 다시 채운다).
class UiDrawSnapshot
{
public:
    UiDrawSnapshot();
    ~UiDrawSnapshot();

    UiDrawSnapshot(const UiDrawSnapshot&) = delete;
    UiDrawSnapshot& operator=(const UiDrawSnapshot&) = delete;

    // source의 모든 텍스처가 올라가 있어야 한다 (ImTextureData::Status == OK).
    void Capture(const ImDrawData& source);

    // 렌더 스레드가 백엔드에 넘길 그리기 데이터. 그릴 것이 없으면 nullptr.
    ImDrawData* Data() const;

    uint64_t CopiedBytes() const { return m_copiedBytes; }

private:
    std::unique_ptr<ImDrawData> m_data;
    std::vector<ImDrawList*> m_lists;
    uint64_t m_copiedBytes = 0;
};
