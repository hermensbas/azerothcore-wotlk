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

namespace
{
    // Each attempt halves the allowed contour error.
    constexpr int MAX_CONTOUR_ATTEMPTS = 3;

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
