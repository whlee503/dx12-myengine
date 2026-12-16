#include "Asset/SceneData.h"

#include <algorithm>

namespace Asset
{
    void Bounds::Add(const Math::Vec3& p)
    {
        min = {std::min(min.x, p.x), std::min(min.y, p.y), std::min(min.z, p.z)};
        max = {std::max(max.x, p.x), std::max(max.y, p.y), std::max(max.z, p.z)};
    }

    void Bounds::Add(const Bounds& b)
    {
        if (!b.IsValid())
            return;
        Add(b.min);
        Add(b.max);
    }
}
