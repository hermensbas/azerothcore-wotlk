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
#include <cmath>

namespace
{
    // A player walks up to 50 degrees, creatures up to the slope of the configuration.
    constexpr float PLAYER_SLOPE_ANGLE = 50.0f;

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
