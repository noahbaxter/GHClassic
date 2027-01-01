#include "render/frame.h"

#include <cstring>

namespace gh2
{
    FrameQueue &frames()
    {
        static FrameQueue queue;
        return queue;
    }

    Frame &building()
    {
        static Frame frame;
        return frame;
    }

    Frame &previous()
    {
        static Frame frame;
        return frame;
    }

    std::shared_ptr<const std::vector<DrawCall>> &ahead()
    {
        static std::shared_ptr<const std::vector<DrawCall>> draws;
        return draws;
    }

    namespace
    {
        std::mutex s_aheadMutex;
        const std::vector<DrawCall> *s_aheadSeen = nullptr;
        size_t s_aheadLeft = 0u;
    }

    void aheadSeen(const std::vector<DrawCall> *list, size_t left)
    {
        const std::lock_guard lock(s_aheadMutex);
        s_aheadSeen = list;
        s_aheadLeft = left;
    }

    size_t aheadLeft(const std::vector<DrawCall> *list)
    {
        const std::lock_guard lock(s_aheadMutex);
        return list == s_aheadSeen ? s_aheadLeft : SIZE_MAX;
    }

    std::atomic<uint32_t> &mostMade()
    {
        static std::atomic<uint32_t> most{0u};
        return most;
    }

    uint32_t internCamera(const Camera &camera)
    {
        std::vector<Camera> &cameras = building().cameras;
        if (cameras.empty() || std::memcmp(&cameras.back(), &camera, sizeof(Camera)) != 0)
            cameras.push_back(camera);
        return static_cast<uint32_t>(cameras.size() - 1u);
    }
}
