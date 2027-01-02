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

#ifndef ACORE_MMAP_TILE_REPAIRS_H
#define ACORE_MMAP_TILE_REPAIRS_H

#include "Define.h"
#include "Recast.h"
#include <cstring>
#include <string>
#include <utility>

// Repairs of the movement maps that TileBuilder uses, in a file of their own: steep ground, ground over water, spiral
// ramps and the borders between the blocks of a tile.
namespace MMAP
{
    struct MeshData;

    // Counts the errors that leave holes or loose polys in a tile. Recast only logs them.
    class AC_COMMON_API TileBuildContext : public rcContext
    {
    public:
        TileBuildContext() : rcContext(true) { enableTimer(false); }

        int TakeFaultCount() { return std::exchange(_faultCount, 0); }

    protected:
        void doLog(rcLogCategory const /*category*/, char const* msg, int const /*len*/) override
        {
            if (std::strstr(msg, "Bad triangulation") || std::strstr(msg, "Bad outline"))
                ++_faultCount;
        }

    private:
        int _faultCount = 0;
    };

    // Ground of 50 to 60 degrees becomes NAV_GROUND_STEEP.
    AC_COMMON_API void MarkSteepGround(float const* verts, int const* tris, int triCount, unsigned char* areas);

    // NavTerrain values to the ids for the build, with the order ground > steep ground > water > slime > magma.
    AC_COMMON_API void ToBuildAreas(unsigned char* areas, int count);

    // The ids of the build back to NavTerrain values, and the flags of the polys.
    AC_COMMON_API void FinishPolyAreas(rcPolyMesh& mesh);

    // A tile is built in blocks. Two polys that touch at the border of two blocks are only linked when they share the
    // whole edge, and the edges of both sides can end at different places. So open ground can be cut in two there.
    // Adds a connection where the two sides have no other way to each other inside of the tile.
    AC_COMMON_API void LinkBlockBorders(rcPolyMesh const& mesh, int blockSize, MeshData& meshData);

    // Regions, contours and polys of a tile. Repairs regions that lie above themselves and contours with faults.
    AC_COMMON_API bool BuildTilePolyMesh(TileBuildContext& context, std::string const& tileName,
        rcConfig const& tileCfg, rcCompactHeightfield& chf, rcContourSet*& contours, rcPolyMesh*& mesh);
}

#endif // ACORE_MMAP_TILE_REPAIRS_H
