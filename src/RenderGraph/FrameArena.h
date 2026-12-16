#pragma once

// 그래프 한 프레임 동안의 선형 할당기. 패스 이름, 리소스 이름, 실행 클로저를 여기에 둔다.
// Reset은 블록을 놓지 않고 처음부터 다시 쓴다. 그래서 같은 모양의 그래프를 프레임마다 다시 만들면
// 두 번째 프레임부터는 힙 할당이 없다 (std::vector들도 capacity를 유지한다).
// 렌더 스레드 하나에서만 쓴다 (결정 0023, 0025).

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace RG
{
    class FrameArena
    {
    public:
        static constexpr size_t kDefaultBlockSize = 64 * 1024;

        explicit FrameArena(size_t blockSize = kDefaultBlockSize) : m_blockSize(blockSize) {}

        FrameArena(const FrameArena&) = delete;
        FrameArena& operator=(const FrameArena&) = delete;

        void* Allocate(size_t size, size_t alignment);

        // 문자열을 복사해 둔다. 돌려준 view는 Reset까지 유효하다.
        std::string_view CopyString(std::string_view text);

        // 모든 블록을 다시 쓸 수 있게 한다. 메모리는 놓지 않는다.
        void Reset();

        size_t BlockCount() const { return m_blocks.size(); }
        size_t ReservedBytes() const;

    private:
        struct Block
        {
            std::unique_ptr<std::byte[]> memory;
            size_t size = 0;
        };

        size_t m_blockSize;
        std::vector<Block> m_blocks;
        size_t m_current = 0; // 지금 쓰는 블록
        size_t m_offset = 0;  // 그 블록 안의 위치
    };
}
