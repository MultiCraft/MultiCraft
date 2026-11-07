/*
Minetest
Copyright (C) 2010-2013 celeron55, Perttu Ahola <celeron55@gmail.com>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU Lesser General Public License as published by
the Free Software Foundation; either version 3.0 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU Lesser General Public License for more details.

You should have received a copy of the GNU Lesser General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

#pragma once

#include "irrlichttypes_extrabloated.h"
#include "map.h"
#include "camera.h"
#include <algorithm>
#include <set>
#include <map>
#include <memory>
#include <unordered_map>

struct MapDrawControl
{
	bool extended_range = false;
	// Wanted drawing range
	float wanted_range = 0.0f;
	// Overrides limits by drawing everything
	bool range_all = false;
	// Allow rendering out of bounds
	bool allow_noclip = false;
	// show a wire frame for debugging
	bool show_wireframe = false;
};

class IShaderSource;

struct MeshBufList
{
	//! Not an item of the draw list: the buffer is drawn whatever is in view
	static constexpr u32 NO_ITEM = ~0u;

	video::SMaterial m;
	bool discards_by_alpha = false;
	std::vector<std::pair<v3s16,scene::IMeshBuffer*>> bufs;
	//! The draw list item of each buffer, to skip the blocks out of view
	std::vector<u32> items;

	void reverse()
	{
		std::reverse(bufs.begin(), bufs.end());
		std::reverse(items.begin(), items.end());
	}
};

struct MeshBufListList
{
	/*!
	 * Stores the mesh buffers of the world.
	 * The array index is the material's layer.
	 * The vector part groups vertices by material.
	 */
	std::vector<MeshBufList *> lists[MAX_TILE_LAYERS];

	void clear();
	//! With a shader source, a new list notes whether its material discards by alpha
	void add(scene::IMeshBuffer *buf, v3s16 position, u8 layer, IShaderSource *shdrsrc = nullptr,
		u32 item = MeshBufList::NO_ITEM);

private:
	//! The lists by the first layer's texture; one left empty for a frame goes at clear()
	std::unordered_map<video::ITexture *, std::vector<std::unique_ptr<MeshBufList>>>
			kept[MAX_TILE_LAYERS];
};

struct DrawListItem {
	MapBlock *block;
	float distance;
	bool visible; // in this frame
};

class Client;
class ITextureSource;

/*
	ClientMap

	This is the only map class that is able to render itself on screen.
*/

class ClientMap : public Map, public scene::ISceneNode
{
public:
	ClientMap(
			Client *client,
			RenderingEngine *rendering_engine,
			MapDrawControl &control,
			s32 id
	);

	virtual ~ClientMap() = default;

	bool maySaveBlocks() override
	{
		return false;
	}

	void drop() override
	{
		ISceneNode::drop(); // calls destructor
	}

	void updateCamera(const v3f &pos, const v3f &dir, f32 fov, const v3s16 &offset)
	{
		m_camera_position = pos;
		m_camera_direction = dir;
		m_camera_fov = fov;
		m_camera_offset = offset;
	}

	/*
		Forcefully get a sector from somewhere
	*/
	MapSector * emergeSector(v2s16 p) override;

	/*
		ISceneNode methods
	*/

	virtual void OnRegisterSceneNode() override;

	virtual void render() override
	{
		video::IVideoDriver* driver = SceneManager->getVideoDriver();
		driver->setTransform(video::ETS_WORLD, AbsoluteTransformation);
		renderMap(driver, SceneManager->getSceneNodeRenderPass());
	}

	virtual const aabb3f &getBoundingBox() const override
	{
		return m_box;
	}

	void getBlocksInViewRange(v3s16 cam_pos_nodes,
		v3s16 *p_blocks_min, v3s16 *p_blocks_max, float range=-1.0f);
	void updateDrawList();
	// Sorts the buffers of the draw list when it or the wireframe flag changed; without sort_only
	// also marks the blocks in view and collects the animated and replaced meshes, every frame
	void updateDrawBufs(video::IVideoDriver *driver, bool sort_only = false);
	//! A block's mesh is about to change: its sorted buffers, if any, are going
	void onMeshDeleted(MapBlock *block);
	void updateDrawListShadow(v3f shadow_light_pos, v3f shadow_light_dir, float radius, float length);
	void renderMap(video::IVideoDriver* driver, s32 pass);

	void renderMapShadows(video::IVideoDriver *driver,
			const video::SMaterial &material, s32 pass, int frame, int total_frames);

	int getBackgroundBrightness(float max_d, u32 daylight_factor,
			int oldvalue, bool *sunlight_seen_result);

	void renderPostFx(CameraMode cam_mode);

	// For debug printing
	void PrintInfo(std::ostream &out) override;

	const MapDrawControl & getControl() const { return m_control; }
	f32 getWantedRange() const { return m_control.wanted_range; }
	f32 getCameraFov() const { return m_camera_fov; }

private:
	Client *m_client;
	RenderingEngine *m_rendering_engine;

	aabb3f m_box = aabb3f(-BS * 1000000, -BS * 1000000, -BS * 1000000,
		BS * 1000000, BS * 1000000, BS * 1000000);

	MapDrawControl &m_control;

	v3f m_camera_position = v3f(0,0,0);
	v3f m_camera_direction = v3f(0,0,1);
	f32 m_camera_fov = M_PI;
	v3s16 m_camera_offset;

	std::vector<DrawListItem> m_drawlist;

	// Mesh buffers of the draw list split by transparency, sorted again only when the draw list
	// or a mesh changes. Those whose material animates (cracks, animated tiles) every frame.
	MeshBufListList m_drawbufs_solid;
	MeshBufListList m_drawbufs_transparent;
	MeshBufListList m_animated_solid;
	MeshBufListList m_animated_transparent;
	std::vector<u32> m_animated_items;
	//! The items whose mesh was replaced since the sort: their new ones are sorted every frame
	std::vector<u32> m_replaced_items;
	bool m_drawbufs_dirty = true;
	bool m_drawbufs_wireframe = false;
	//! The lists of one layer from both sets, while renderMap draws them
	std::vector<MeshBufList *> m_layer_lists;
	std::map<v3s16, MapBlock*> m_drawlist_shadow;

	std::set<v2s16> m_last_drawn_sectors;

	bool m_cache_trilinear_filter;
	bool m_cache_bilinear_filter;
	bool m_cache_anistropic_filter;
	bool m_added_to_shadow_renderer{false};
};
