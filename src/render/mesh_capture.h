#pragma once

#include "addresses.h"
#include "render/scene.h"

#include <functional>
#include <memory>

class PS2Runtime;

namespace gh2
{
    // The geometry a mesh object last synced, or null. Game thread only.
    std::shared_ptr<const MeshData> capturedMesh(uint8_t *rdram, uint32_t mesh);

    // `change` applied to each vert of the geometry a mesh last synced, for a
    // mesh whose verts the game no longer holds. False if none was captured.
    // Game thread only.
    bool changeCapturedVerts(uint32_t mesh, const std::function<void(Vertex &)> &change);

    // From here on guest memory is another run's (dev/transplant.h), whose
    // syncs were never seen: a mesh's geometry is read out of its packet.
    void readMeshesFromPackets();

    void installMeshCapture(PS2Runtime &runtime, const Addresses &addresses);
}
