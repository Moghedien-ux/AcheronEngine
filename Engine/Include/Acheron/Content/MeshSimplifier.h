#pragma once

#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron::content
{
    struct SimplifyResult
    {
        std::vector<u32> indices;  // triangle list referencing the ORIGINAL vertices
        f32 error{ 0.0f };         // geometric error in mesh units (RMS distance to the source surface)
    };

    // ---------------------------------------------------------------------------------
    // Quadric-error-metric mesh simplifier (Garland & Heckbert), written from scratch.
    //
    //  * Half-edge collapses onto existing vertices, so every LOD reuses the source vertex
    //    buffer: an LOD costs only its index buffer and meshlets.
    //  * Works in "position space": vertices that share a position but differ in
    //    attributes (UV / normal seams) move together; each attribute wedge of the moving
    //    vertex is remapped to the wedge of the target it already shares a triangle with,
    //    which keeps seams intact. Open borders only collapse along themselves.
    //  * Border and seam edges add constraint planes to the quadrics, collapses that flip
    //    or degenerate a triangle are rejected, and the error is tracked so the renderer
    //    can pick LODs by projected screen-space error.
    //  * `locked` (optional, one byte per vertex): non-zero vertices never move, and neither
    //    does any vertex at the same position. The cluster hierarchy builder (T10.2) locks
    //    the borders between cluster groups so neighbouring groups stay watertight.
    //  * `manifold`: also reject collapses that break the link condition (the two ends share
    //    a neighbour that no dying triangle explains), which would fold two triangles onto
    //    one edge (Dey, Edelsbrunner et al., "Topology preserving edge contraction", 1999).
    // ---------------------------------------------------------------------------------
    SimplifyResult simplifyMesh(const std::vector<Vec3>& positions, const std::vector<u32>& indices, usize targetIndexCount,
                                f32 maxError, const std::vector<u8>* locked = nullptr, bool manifold = false);
}
