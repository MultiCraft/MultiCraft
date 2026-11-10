/*
Minetest
Copyright (C) 2013, 2017 celeron55, Perttu Ahola <celeron55@gmail.com>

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

#include "mesh_generator_thread.h"
#include "settings.h"
#include "profiler.h"
#include "client.h"
#include "mapblock.h"
#include "map.h"
#include "util/directiontables.h"

/*
	QueuedMeshUpdate
*/

QueuedMeshUpdate::~QueuedMeshUpdate()
{
	delete data;
}

/*
	MeshUpdateQueue
*/

MeshUpdateQueue::MeshUpdateQueue(Client *client):
	m_client(client)
{
	m_cache_smooth_lighting = g_settings->getBool("smooth_lighting");
	m_cache_settings.read();
	m_meshgen_block_cache_size = g_settings->getS32("meshgen_block_cache_size");
}

MeshUpdateQueue::~MeshUpdateQueue()
{
	MutexAutoLock lock(m_mutex);

	for (QueuedMeshUpdate *q : m_queue) {
		for (auto block : q->map_blocks)
			if (block)
				block->refDrop();
		delete q;
	}
}

// Of the nodes of the block that each neighbour's mesh reads
static void hashMeshSides(MapBlock *block)
{
	const MapNode *nodes = block->getData();
	for (s16 bz = -1; bz <= 1; bz++)
	for (s16 by = -1; by <= 1; by++)
	for (s16 bx = -1; bx <= 1; bx++) {
		if (bx == 0 && by == 0 && bz == 0)
			continue;
		v3s16 from, size;
		MeshMakeData::neighborArea(v3s16(bx, by, bz), from, size);
		u64 hash = 14695981039346656037ULL;
		for (s16 z = from.Z; z < from.Z + size.Z; z++)
		for (s16 y = from.Y; y < from.Y + size.Y; y++)
		for (s16 x = from.X; x < from.X + size.X; x++) {
			const MapNode &n = nodes[z * MAP_BLOCKSIZE * MAP_BLOCKSIZE + y * MAP_BLOCKSIZE + x];
			hash = (hash ^ ((u32)n.param0 | (u32)n.param1 << 16 | (u32)n.param2 << 24)) *
					1099511628211ULL;
		}
		block->mesh_side_hashes[(bz + 1) * 9 + (by + 1) * 3 + bx + 1] = hash;
	}
	block->mesh_sides_changed = false;
}

// Of everything around the block at p what its mesh reads
static u64 hashMeshNeighbors(Map *map, v3s16 p)
{
	u64 hash = 14695981039346656037ULL;
	for (s16 z = -1; z <= 1; z++)
	for (s16 x = -1; x <= 1; x++)
	for (s16 y = -1; y <= 1; y++) {
		if (x == 0 && y == 0 && z == 0)
			continue;
		MapBlock *neighbor = map->getBlockNoCreateNoEx(p + v3s16(x, y, z));
		if (neighbor && neighbor->mesh_sides_changed)
			hashMeshSides(neighbor);
		const size_t i = (z + 1) * 9 + (y + 1) * 3 + x + 1;
		hash = (hash ^ (neighbor ? neighbor->mesh_side_hashes[i] : 0)) * 1099511628211ULL;
	}
	return hash;
}

bool MeshUpdateQueue::addBlock(Map *map, v3s16 p, bool ack_block_to_server, bool urgent)
{
	MapBlock *main_block = map->getBlockNoCreateNoEx(p);
	if (!main_block)
		return false;

	MutexAutoLock lock(m_mutex);

	/*
		Mark the block as urgent if requested
	*/
	if (urgent)
		m_urgents.insert(p);

	/*
		Find if block is already in queue.
		If it is, update the data and quit.
	*/
	for (QueuedMeshUpdate *q : m_queue) {
		if (q->p == p) {
			// NOTE: We are not adding a new position to the queue, thus
			//       refcount_from_queue stays the same.
			if(ack_block_to_server)
				q->ack_block_to_server = true;
			q->crack_level = m_client->getCrackLevel();
			q->crack_pos = m_client->getCrackPos();
			for (std::size_t i = 1; i < q->map_blocks.size(); i++) {
				if (!q->map_blocks[i]) {
					MapBlock *block = map->getBlockNoCreateNoEx(q->p + g_26dirs[i - 1]);
					if (block) {
						block->refGrab();
						q->map_blocks[i] = block;
					}
				}
			}
			q->urgent |= urgent;
			return true;
		}
	}

	/*
		Cache the block data (force-update the center block, don't update the
		neighbors but get them if they aren't already cached)
	*/
	std::vector<MapBlock *> cached_blocks;
	cached_blocks.reserve(3*3*3);
	cached_blocks.push_back(main_block);
	main_block->refGrab();
	for (v3s16 dp : g_26dirs) {
		MapBlock *block = map->getBlockNoCreateNoEx(p + dp);
		cached_blocks.push_back(block);
		if (block)
			block->refGrab();
	}

	/*
		Add the block
	*/
	QueuedMeshUpdate *q = new QueuedMeshUpdate;
	q->p = p;
	q->ack_block_to_server = ack_block_to_server;
	q->crack_level = m_client->getCrackLevel();
	q->crack_pos = m_client->getCrackPos();
	q->map_blocks = std::move(cached_blocks);
	q->urgent = urgent;
	m_queue.push_back(q);

	return true;
}

// Returned pointer must be deleted
// Returns NULL if queue is empty
QueuedMeshUpdate *MeshUpdateQueue::pop()
{
	QueuedMeshUpdate *result = NULL;
	{
		MutexAutoLock lock(m_mutex);

		bool must_be_urgent = !m_urgents.empty();
		for (std::vector<QueuedMeshUpdate*>::iterator i = m_queue.begin();
				i != m_queue.end(); ++i) {
			QueuedMeshUpdate *q = *i;
			if (must_be_urgent && m_urgents.count(q->p) == 0)
				continue;
			m_queue.erase(i);
			m_urgents.erase(q->p);
			result = q;
			break;
		}
	}

	if (result)
		fillDataFromMapBlocks(result);

	return result;
}

void MeshUpdateQueue::fillDataFromMapBlocks(QueuedMeshUpdate *q)
{
	MeshMakeData *data = new MeshMakeData(m_client);
	q->data = data;

	data->fillBlockDataBegin(q->p);

	for (MapBlock *block : q->map_blocks)
		if (block)
			data->fillBlockData(block->getPos() - q->p, block->getData());

	data->setCrack(q->crack_level, q->crack_pos);
	data->setSmoothLighting(m_cache_smooth_lighting);
	data->m_settings = m_cache_settings;
}

/*
	MeshUpdateThread
*/

MeshUpdateThread::MeshUpdateThread(Client *client):
	UpdateThread("Mesh"),
	m_queue_in(client)
{
	m_generation_interval = g_settings->getU16("mesh_generation_interval");
	m_generation_interval = rangelim(m_generation_interval, 0, 50);
}

void MeshUpdateThread::updateBlock(Map *map, v3s16 p, bool ack_block_to_server,
		bool urgent, bool update_neighbors)
{
	static thread_local const bool many_neighbors =
			g_settings->getBool("smooth_lighting")
			&& !g_settings->getFlag("performance_tradeoffs");
	if (!m_queue_in.addBlock(map, p, ack_block_to_server, urgent)) {
		warningstream << "Update requested for non-existent block at ("
				<< p.X << ", " << p.Y << ", " << p.Z << ")" << std::endl;
		return;
	}
	map->getBlockNoCreateNoEx(p)->mesh_neighbors_hash = hashMeshNeighbors(map, p);
	if (update_neighbors) {
		// The first 6 directions are the faces
		const size_t count = many_neighbors ? 26 : 6;
		for (size_t i = 0; i < count; i++) {
			const v3s16 neighbor_p = p + g_26dirs[i];
			MapBlock *neighbor = map->getBlockNoCreateNoEx(neighbor_p);
			if (!neighbor)
				continue;
			// A mesh that would read the same around itself stays as it is
			const u64 hash = hashMeshNeighbors(map, neighbor_p);
			if (neighbor->mesh_neighbors_hash == hash)
				continue;
			neighbor->mesh_neighbors_hash = hash;
			m_queue_in.addBlock(map, neighbor_p, false, urgent);
		}
	}
	deferUpdate();
}

void MeshUpdateThread::doUpdate()
{
	QueuedMeshUpdate *q;
	while ((q = m_queue_in.pop())) {
		if (m_generation_interval)
			sleep_ms(m_generation_interval);
		ScopeProfiler sp(g_profiler, "Client: Mesh making (sum)");

#if defined(__ANDROID__) || defined(__APPLE__)
		MapBlockMesh *mesh_new;
		try {
			mesh_new = new MapBlockMesh(q->data, m_camera_offset);
		} catch (const std::bad_alloc &) {
			// OOM: signal Client::step to abort to the main menu.
			m_out_of_memory = true;
			delete q;
			return;
		}
#else
		MapBlockMesh *mesh_new = new MapBlockMesh(q->data, m_camera_offset);
#endif

		MeshUpdateResult r;
		r.p = q->p;
		r.mesh = mesh_new;
		r.ack_block_to_server = q->ack_block_to_server;
		r.map_blocks = q->map_blocks;
		r.urgent = q->urgent;

		m_queue_out.push_back(r);

		delete q;
	}
}

/*
	DiscardThread
*/

void DiscardThread::discard(MapBlockMesh *mesh)
{
	if (!mesh)
		return;
	mesh->removeHardwareBuffers();
	m_meshes.push_back(mesh);
}

void DiscardThread::discard(MapBlock *block)
{
	if (block->mesh)
		block->mesh->removeHardwareBuffers();
	m_blocks.push_back(block);
}

void DiscardThread::deleteDiscarded()
{
	while (!m_meshes.empty())
		delete m_meshes.pop_frontNoEx();
	while (!m_blocks.empty())
		delete m_blocks.pop_frontNoEx();
}
