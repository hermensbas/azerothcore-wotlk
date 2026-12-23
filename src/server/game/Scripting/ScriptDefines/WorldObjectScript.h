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

#ifndef SCRIPT_OBJECT_WORLD_OBJECT_SCRIPT_H_
#define SCRIPT_OBJECT_WORLD_OBJECT_SCRIPT_H_

#include "ScriptObject.h"
#include <vector>

enum WorldObjectHook
{
    WORLDOBJECTHOOK_ON_WORLD_OBJECT_DESTROY,
    WORLDOBJECTHOOK_ON_WORLD_OBJECT_CREATE,
    WORLDOBJECTHOOK_ON_WORLD_OBJECT_SET_MAP,
    WORLDOBJECTHOOK_ON_WORLD_OBJECT_RESET_MAP,
    WORLDOBJECTHOOK_ON_WORLD_OBJECT_UPDATE,
    WORLDOBJECTHOOK_CAN_CALCULATE_PATH,
    WORLDOBJECTHOOK_END
};

class PathGenerator;

class WorldObjectScript : public ScriptObject
{
protected:
    WorldObjectScript(char const* name, std::vector<uint16> enabledHooks = std::vector<uint16>());

public:
    [[nodiscard]] bool IsDatabaseBound() const override { return false; }

    /**
     * @brief This hook called before destroy world object
     *
     * @param object Contains information about the WorldObject
     */
    virtual void OnWorldObjectDestroy(WorldObject* /*object*/) { }

    /**
     * @brief This hook called after create world object
     *
     * @param object Contains information about the WorldObject
     */
    virtual void OnWorldObjectCreate(WorldObject* /*object*/) { }

    /**
     * @brief This hook called after world object set to map
     *
     * @param object Contains information about the WorldObject
     */
    virtual void OnWorldObjectSetMap(WorldObject* /*object*/, Map* /*map*/ ) { }

    /**
     * @brief This hook called after world object reset
     *
     * @param object Contains information about the WorldObject
     */
    virtual void OnWorldObjectResetMap(WorldObject* /*object*/) { }

    /**
     * @brief This hook called after world object update
     *
     * @param object Contains information about the WorldObject
     * @param diff Contains information about the diff time
     */
    virtual void OnWorldObjectUpdate(WorldObject* /*object*/, uint32 /*diff*/) { }

    /**
     * @brief This hook called before the core calculates a path for a world object. A script that
     *        calculates the path itself sets it with PathGenerator::SetPath and returns false.
     *        It runs on the thread of the map of the object, for every path of every object.
     *
     * @param object Contains information about the WorldObject that the path is for
     * @param path The path generator. Its start and end position are set, its path is not
     * @param forceDest The path must end at the end position
     *
     * @return False when the script has set the path, true when the core must calculate it
     */
    [[nodiscard]] virtual bool CanCalculatePath(WorldObject const* /*object*/, PathGenerator& /*path*/, bool /*forceDest*/) { return true; }
};

#endif
