/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "TileRepairs.h"
#include "Log.h"
#include "MapDefines.h"
#include "TerrainBuilder.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numeric>
#include <utility>
#include <vector>

namespace
{
    // A player walks up to 50 degrees, creatures up to the slope of the configuration.
    constexpr float PLAYER_SLOPE_ANGLE = 50.0f;

    // Two blocks touch where their edges lie next to each other for this far, at about the same height. In yards.
    constexpr float MIN_BORDER_WIDTH = 1.0f;
    constexpr float MAX_BORDER_STEP = 1.0f;
    // How far the ends of a connection lie from the border, and how far Detour looks for the poly around them.
    constexpr float BORDER_LINK_LENGTH = 0.5f;

    // Each attempt halves the allowed contour error.
    constexpr int MAX_CONTOUR_ATTEMPTS = 3;

    // Recast keeps the highest area id when it merges two spans that are within walkableClimb of each
    // other. The NavTerrain values would make steep ground win over water, and water over ground: a
    // spot with normal ground next to a steep face becomes steep, and shallow water over ground
    // becomes water. These ids give the order ground > steep ground > water > slime > magma for the
    // build, so a spot that has normal ground stays ground. The poly areas go back to NavTerrain
    // values when the build is done. The ids are different from each NavTerrain value.
    enum BuildArea : unsigned char
    {
        BUILD_AREA_MAGMA        = 20,
        BUILD_AREA_SLIME        = 21,
        BUILD_AREA_WATER        = 22,
        BUILD_AREA_GROUND_STEEP = 23,
        BUILD_AREA_GROUND       = 24
    };

    unsigned char ToBuildArea(unsigned char navTerrain)
    {
        switch (navTerrain)
        {
            case NAV_GROUND:
                return BUILD_AREA_GROUND;
            case NAV_GROUND_STEEP:
                return BUILD_AREA_GROUND_STEEP;
            case NAV_WATER:
                return BUILD_AREA_WATER;
            case NAV_SLIME:
                return BUILD_AREA_SLIME;
            case NAV_MAGMA:
                return BUILD_AREA_MAGMA;
            default:
                return navTerrain;
        }
    }

    unsigned char ToNavTerrain(unsigned char buildArea)
    {
        switch (buildArea)
        {
            case BUILD_AREA_GROUND:
                return NAV_GROUND;
            case BUILD_AREA_GROUND_STEEP:
                return NAV_GROUND_STEEP;
            case BUILD_AREA_WATER:
                return NAV_WATER;
            case BUILD_AREA_SLIME:
                return NAV_SLIME;
            case BUILD_AREA_MAGMA:
                return NAV_MAGMA;
            default:
                return buildArea;
        }
    }

    // A watershed region can lie above itself on a narrow spiral ramp or stair. Its contour crosses itself,
    // so the ramp becomes loose polys without links.
    bool HasRegionAboveItself(rcCompactHeightfield const& chf)
    {
        for (int i = 0, cells = chf.width * chf.height; i < cells; ++i)
        {
            rcCompactCell const& cell = chf.cells[i];
            int const end = static_cast<int>(cell.index + cell.count);
            for (int a = static_cast<int>(cell.index); a < end; ++a)
            {
                unsigned short const region = chf.spans[a].reg;
                if (!region || (region & RC_BORDER_REG))
                    continue;

                for (int b = a + 1; b < end; ++b)
                    if (chf.spans[b].reg == region)
                        return true;
            }
        }

        return false;
    }

    // An edge of a poly on the border of two blocks, in cells. `from` is lower than `to`.
    struct BorderEdge
    {
        int poly;
        int from;
        int to;
        float fromHeight;
        float toHeight;

        [[nodiscard]] float GetHeight(float place) const
        {
            return fromHeight + (toHeight - fromHeight) * (place - from) / (to - from);
        }
    };

    // Two edges that touch, one on each side of the border, and where.
    struct BorderGap
    {
        BorderEdge low;
        BorderEdge high;
        int axis;  // 0 = the border has one x, 2 = one z
        int line;
        int from;
        int to;
    };

    using Point = std::array<float, 3>;

    // The number of vertices of a poly.
    int CountVertices(rcPolyMesh const& mesh, unsigned short const* poly)
    {
        return static_cast<int>(std::find(poly, poly + mesh.nvp, RC_MESH_NULL_IDX) - poly);
    }

    // The middle of a poly, in cells.
    Point GetCenter(rcPolyMesh const& mesh, int index)
    {
        unsigned short const* poly = &mesh.polys[index * mesh.nvp * 2];
        int const count = CountVertices(mesh, poly);
        Point center{};
        for (int i = 0; i < count; ++i)
            for (int k = 0; k < 3; ++k)
                center[k] += static_cast<float>(mesh.verts[poly[i] * 3 + k]) / static_cast<float>(count);

        return center;
    }

    // All places where polys of two blocks touch and are not linked. Only ground and water that players walk on.
    std::vector<BorderGap> FindBorderGaps(rcPolyMesh const& mesh, int blockSize)
    {
        // For each border the edges of the block before it, and of the block behind it.
        std::map<std::pair<int, int>, std::array<std::vector<BorderEdge>, 2>> borders;
        for (int i = 0; i < mesh.npolys; ++i)
        {
            if (mesh.areas[i] != NAV_GROUND && mesh.areas[i] != NAV_WATER)
                continue;

            unsigned short const* poly = &mesh.polys[i * mesh.nvp * 2];
            int const count = CountVertices(mesh, poly);
            Point const center = GetCenter(mesh, i);
            for (int j = 0; j < count; ++j)
            {
                if (poly[mesh.nvp + j] != RC_MESH_NULL_IDX)
                    continue;

                unsigned short const* a = &mesh.verts[poly[j] * 3];
                unsigned short const* b = &mesh.verts[poly[(j + 1) % count] * 3];
                for (int const axis : { 0, 2 })
                {
                    int const along = 2 - axis;
                    if (a[axis] != b[axis] || a[along] == b[along] || a[axis] % blockSize)
                        continue;

                    if (a[along] > b[along])
                        std::swap(a, b);

                    bool const isBehind = center[axis] > static_cast<float>(a[axis]);
                    borders[{ axis, a[axis] }][isBehind].push_back(
                        { i, a[along], b[along], static_cast<float>(a[1]), static_cast<float>(b[1]) });
                }
            }
        }

        std::vector<BorderGap> gaps;
        for (auto const& [border, sides] : borders)
            for (BorderEdge const& low : sides[0])
                for (BorderEdge const& high : sides[1])
                {
                    int const from = std::max(low.from, high.from);
                    int const to = std::min(low.to, high.to);
                    float const middle = static_cast<float>(from + to) / 2.0f;
                    if (static_cast<float>(to - from) * mesh.cs >= MIN_BORDER_WIDTH &&
                        std::fabs(low.GetHeight(middle) - high.GetHeight(middle)) * mesh.ch <= MAX_BORDER_STEP)
                        gaps.push_back({ low, high, border.first, border.second, from, to });
                }

        // The widest ones first: they get the connection.
        std::stable_sort(gaps.begin(), gaps.end(),
            [](BorderGap const& a, BorderGap const& b) { return a.to - a.from > b.to - b.from; });
        return gaps;
    }
}

namespace MMAP
{
    void MarkSteepGround(float const* verts, int const* tris, int triCount, unsigned char* areas)
    {
        float const walkableThreshold = std::cos(PLAYER_SLOPE_ANGLE / 180.0f * static_cast<float>(M_PI));

        for (int i = 0; i < triCount; ++i)
        {
            if (areas[i] == RC_NULL_AREA)
                continue;

            int const* tri = &tris[i * 3];

            float e0[3], e1[3], normal[3];
            rcVsub(e0, &verts[tri[1] * 3], &verts[tri[0] * 3]);
            rcVsub(e1, &verts[tri[2] * 3], &verts[tri[0] * 3]);
            rcVcross(normal, e0, e1);
            rcVnormalize(normal);

            if (normal[1] <= walkableThreshold)
                areas[i] = NAV_GROUND_STEEP;
        }
    }

    void ToBuildAreas(unsigned char* areas, int count)
    {
        for (int i = 0; i < count; ++i)
            areas[i] = ToBuildArea(areas[i]);
    }

    void FinishPolyAreas(rcPolyMesh& mesh)
    {
        for (int i = 0; i < mesh.npolys; ++i)
        {
            mesh.areas[i] = ToNavTerrain(mesh.areas[i]);
            if (!(mesh.areas[i] & RC_WALKABLE_AREA))
                continue;

            mesh.flags[i] = mesh.areas[i];

            // A filter that does not know steep ground walks there as on other ground, one that excludes it keeps off.
            if (mesh.areas[i] == NAV_GROUND_STEEP)
                mesh.flags[i] |= NAV_GROUND;
        }
    }

    void LinkBlockBorders(rcPolyMesh const& mesh, int blockSize, MeshData& meshData)
    {
        std::vector<BorderGap> const gaps = FindBorderGaps(mesh, blockSize);
        if (gaps.empty())
            return;

        // Which polys hang together, for somebody who does not walk on steep ground.
        std::vector<int> parts(mesh.npolys);
        std::iota(parts.begin(), parts.end(), 0);
        auto const getPart = [&parts](int poly)
        {
            while (parts[poly] != poly)
                poly = parts[poly] = parts[parts[poly]];

            return poly;
        };
        auto const isWalkable = [&mesh](int poly)
        {
            return mesh.areas[poly] == NAV_GROUND || mesh.areas[poly] == NAV_WATER;
        };
        for (int i = 0; i < mesh.npolys; ++i)
        {
            unsigned short const* poly = &mesh.polys[i * mesh.nvp * 2];
            for (int j = 0, count = CountVertices(mesh, poly); j < count; ++j)
            {
                unsigned short const neighbor = poly[mesh.nvp + j];
                // The highest bit is an edge on the border of the tile.
                if (!(neighbor & 0x8000) && isWalkable(i) && isWalkable(neighbor))
                    parts[getPart(i)] = getPart(neighbor);
            }
        }

        for (BorderGap const& gap : gaps)
        {
            int const low = getPart(gap.low.poly);
            int const high = getPart(gap.high.poly);
            if (low == high)
                continue;

            parts[low] = high;
            for (BorderEdge const* edge : { &gap.low, &gap.high })
            {
                // From the middle of the gap a little into the poly.
                float const middle = static_cast<float>(gap.from + gap.to) / 2.0f;
                Point end{};
                end[gap.axis] = static_cast<float>(gap.line);
                end[2 - gap.axis] = middle;
                end[1] = edge->GetHeight(middle);
                Point const center = GetCenter(mesh, edge->poly);
                float const way = std::hypot(center[0] - end[0], center[2] - end[2]) * mesh.cs;
                float const part = std::min(0.5f, BORDER_LINK_LENGTH / std::max(way, 0.01f));
                for (int k = 0; k < 3; ++k)
                {
                    float const place = end[k] + (center[k] - end[k]) * part;
                    meshData.offMeshConnections.append(mesh.bmin[k] + place * (k == 1 ? mesh.ch : mesh.cs));
                }
            }

            meshData.offMeshConnectionDirs.append(1);  // both ways
            meshData.offMeshConnectionRads.append(BORDER_LINK_LENGTH);
            meshData.offMeshConnectionsAreas.append(static_cast<unsigned char>(NAV_GROUND));
            meshData.offMeshConnectionsFlags.append(static_cast<unsigned short>(NAV_GROUND));
        }
    }

    bool BuildTilePolyMesh(TileBuildContext& context, std::string const& tileName, rcConfig const& tileCfg,
        rcCompactHeightfield& chf, rcContourSet*& contours, rcPolyMesh*& mesh)
    {
        // Monotone regions never lie above themselves, so they replace the watershed regions of this tile when one
        // does. Their polys are longer and thinner, so they are not the default.
        if (HasRegionAboveItself(chf) &&
            !rcBuildRegionsMonotone(&context, chf, tileCfg.borderSize, tileCfg.minRegionArea, tileCfg.mergeRegionArea))
        {
            LOG_ERROR("maps.mmapgen", "{}: Failed building monotone regions!", tileName);
            return false;
        }

        // A simplified contour can cross itself on complex ground; Recast then leaves out a part of the region. Such a
        // tile gets more exact contours.
        float maxSimplificationError = tileCfg.maxSimplificationError;
        for (int attempt = 0; attempt < MAX_CONTOUR_ATTEMPTS; ++attempt)
        {
            context.TakeFaultCount();

            rcFreeContourSet(contours);
            contours = rcAllocContourSet();
            if (!contours || !rcBuildContours(&context, chf, maxSimplificationError, tileCfg.maxEdgeLen, *contours))
            {
                LOG_ERROR("maps.mmapgen", "{}: Failed building contours!", tileName);
                return false;
            }

            rcFreePolyMesh(mesh);
            mesh = rcAllocPolyMesh();
            if (!mesh || !rcBuildPolyMesh(&context, *contours, tileCfg.maxVertsPerPoly, *mesh))
            {
                LOG_ERROR("maps.mmapgen", "{}: Failed building polymesh!", tileName);
                return false;
            }

            if (!context.TakeFaultCount())
                return true;

            maxSimplificationError /= 2.0f;
        }

        LOG_WARN("maps.mmapgen", "{}: Tile has faulty polys.", tileName);
        return true;
    }
}
