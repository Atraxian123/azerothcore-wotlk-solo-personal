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

#include "TileAssembler.h"
#include "BoundingIntervalHierarchy.h"
#include "MapDefines.h"
#include "MapTree.h"
#include "VMapDefinitions.h"
#include <algorithm>
#include <atomic>
#include <boost/filesystem.hpp>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_set>

using G3D::Vector3;
using G3D::AABox;
using G3D::inf;
using std::pair;

template<> struct BoundsTrait<VMAP::ModelSpawn*>
{
    static void GetBounds(const VMAP::ModelSpawn* const& obj, G3D::AABox& out) { out = obj->GetBounds(); }
};

namespace
{
    // Runs fn(i) for every i in [0, count) on up to 'threads' threads (the calling thread included).
    // Indexes are handed out in chunks. The first exception thrown by fn is rethrown on the caller
    // once all the threads have stopped.
    template<typename F>
    void ParallelFor(std::size_t count, uint32 threads, std::size_t chunk, F&& fn)
    {
        if (!count)
        {
            return;
        }

        chunk = std::max<std::size_t>(1, chunk);
        std::size_t const chunks = (count + chunk - 1) / chunk;
        std::size_t const workers = std::min<std::size_t>(std::max(1u, threads), chunks);
        if (workers <= 1)
        {
            for (std::size_t i = 0; i < count; ++i)
            {
                fn(i);
            }
            return;
        }

        std::atomic<std::size_t> next{0};
        std::exception_ptr error;
        std::mutex errorMutex;

        auto worker = [&]()
        {
            try
            {
                for (;;)
                {
                    std::size_t const begin = next.fetch_add(chunk);
                    if (begin >= count)
                    {
                        break;
                    }

                    std::size_t const end = std::min(begin + chunk, count);
                    for (std::size_t i = begin; i < end; ++i)
                    {
                        fn(i);
                    }
                }
            }
            catch (...)
            {
                std::lock_guard<std::mutex> lock(errorMutex);
                if (!error)
                {
                    error = std::current_exception();
                }
                next = count;
            }
        };

        std::vector<std::thread> pool;
        pool.reserve(workers - 1);
        for (std::size_t t = 1; t < workers; ++t)
        {
            pool.emplace_back(worker);
        }
        worker();
        for (std::thread& t : pool)
        {
            t.join();
        }

        if (error)
        {
            std::rethrow_exception(error);
        }
    }
}

namespace
{
    bool SameFileContent(std::filesystem::path const& a, std::filesystem::path const& b)
    {
        std::error_code ec;
        if (std::filesystem::file_size(a, ec) != std::filesystem::file_size(b, ec) || ec)
            return false;

        std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
        if (!fa || !fb)
            return false;

        constexpr std::size_t BlockSize = 1 << 16;
        std::vector<char> blockA(BlockSize), blockB(BlockSize);
        while (fa && fb)
        {
            fa.read(blockA.data(), BlockSize);
            fb.read(blockB.data(), BlockSize);
            if (fa.gcount() != fb.gcount() || memcmp(blockA.data(), blockB.data(), std::size_t(fa.gcount())) != 0)
                return false;
        }
        return true;
    }

    // Every output is written under a temporary name first. When the destination already holds exactly
    // the same bytes it is left alone, so its modification time only changes when its content does:
    // that is what tells the other tools (mmaps_generator) which data is really new.
    // Returns false on failure, 'changed' tells if the destination was created or replaced.
    bool FinalizeOutput(std::string const& tempPath, std::string const& finalPath, bool& changed)
    {
        std::error_code ec;
        changed = false;
        if (std::filesystem::exists(finalPath, ec) && SameFileContent(tempPath, finalPath))
        {
            std::filesystem::remove(tempPath, ec);
            return true;
        }

        std::filesystem::rename(tempPath, finalPath, ec);
        if (ec)
        {
            printf("Cannot move %s to %s: %s\n", tempPath.c_str(), finalPath.c_str(), ec.message().c_str());
            std::filesystem::remove(tempPath, ec);
            return false;
        }

        changed = true;
        return true;
    }
}

namespace VMAP
{
    bool readChunk(FILE* rf, char* dest, const char* compare, uint32 len)
    {
        if (fread(dest, sizeof(char), len, rf) != len) { return false; }
        return memcmp(dest, compare, len) == 0;
    }

    Vector3 ModelPosition::transform(const Vector3& pIn) const
    {
        Vector3 out = pIn * iScale;
        out = iRotation * out;
        return (out);
    }

    //=================================================================

    TileAssembler::TileAssembler(const std::string& pSrcDirName, const std::string& pDestDirName)
        : iDestDir(pDestDirName), iSrcDir(pSrcDirName)
    {
        boost::filesystem::create_directory(iDestDir);
        //init();
    }

    TileAssembler::~TileAssembler()
    {
        //delete iCoordModelMapping;
    }

    bool TileAssembler::convertWorld2()
    {
        bool success = readMapSpawns();
        if (!success)
        {
            return false;
        }

        uint32 const threads = std::max(1u, iThreads);
        printf("Assembling with %u thread%s\n", threads, threads == 1 ? "" : "s");
        fflush(stdout);

        // 1. every unique M2 model is read exactly once (in parallel), after that the cache is only read
        std::vector<ModelSpawn*> m2Spawns;
        {
            std::set<std::string> m2Names;
            for (auto& mapEntry : mapData)
            {
                for (auto& entry : mapEntry.second->UniqueEntries)
                {
                    if (entry.second.flags & MOD_M2)
                    {
                        m2Spawns.push_back(&entry.second);
                        m2Names.insert(entry.second.name);
                    }
                }
            }

            std::vector<std::string> names(m2Names.begin(), m2Names.end());
            printf("Reading %u unique M2 models used by %u spawns...\n", uint32(names.size()), uint32(m2Spawns.size()));
            fflush(stdout);
            ParallelFor(names.size(), threads, 1, [&](std::size_t i) { GetM2Vertices(names[i]); });
        }

        // 2. transformed bounds of all M2 spawns of all maps
        std::vector<char> boundOk(m2Spawns.size(), 1);
        {
            std::atomic<std::size_t> processed{0};
            std::mutex progressMutex;
            auto const boundsStart = std::chrono::steady_clock::now();
            auto lastReport = boundsStart;
            printf("Calculating model bounds for %u M2 spawns...\n", uint32(m2Spawns.size()));
            fflush(stdout);

            ParallelFor(m2Spawns.size(), threads, 256, [&](std::size_t i)
            {
                boundOk[i] = calculateTransformedBound(*m2Spawns[i]) ? 1 : 0;

                std::size_t done = ++processed;
                if ((done & 0xFFF) == 0)
                {
                    std::unique_lock<std::mutex> lock(progressMutex, std::try_to_lock);
                    auto const now = std::chrono::steady_clock::now();
                    if (lock && now - lastReport >= std::chrono::seconds(5))
                    {
                        lastReport = now;
                        printf("  bounds: %u / %u spawns (%.1f%%), %lld s elapsed\n", uint32(done), uint32(m2Spawns.size()),
                            100.0 * done / m2Spawns.size(),
                            (long long)std::chrono::duration_cast<std::chrono::seconds>(now - boundsStart).count());
                        fflush(stdout);
                    }
                }
            });

            printf("Bounds done: %u spawns in %lld s\n", uint32(m2Spawns.size()),
                (long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - boundsStart).count());
            fflush(stdout);
        }

        std::unordered_set<ModelSpawn const*> failedSpawns;
        for (std::size_t i = 0; i < m2Spawns.size(); ++i)
        {
            if (!boundOk[i])
            {
                // leave this placement out instead of aborting and leaving the rest without bounds
                printf("  error: cannot read model '%s', skipping spawn %u\n", m2Spawns[i]->name.c_str(), m2Spawns[i]->ID);
                failedSpawns.insert(m2Spawns[i]);
            }
        }

        // the vertices are not needed anymore, free the memory for the next steps
        {
            std::unique_lock<std::shared_mutex> lock(iM2VertexCacheMutex);
            iM2VertexCache.clear();
        }

        // 3. per map list of spawns, in the same order as the serial version used (keeps the output identical)
        std::vector<std::pair<uint32, std::vector<ModelSpawn*>>> mapSpawnLists;
        for (auto& mapEntry : mapData)
        {
            std::vector<ModelSpawn*> mapSpawns;
            for (auto& entry : mapEntry.second->UniqueEntries)
            {
                if (entry.second.flags & MOD_M2)
                {
                    // M2 models don't have a bound set in WDT/ADT placement data, i still think they're not used for LoS at all on retail
                    if (failedSpawns.count(&entry.second))
                    {
                        continue;
                    }
                }
                else if (entry.second.flags & MOD_WORLDSPAWN) // WMO maps and terrain maps use different origin, so we need to adapt :/
                {
                    /// @todo remove extractor hack and uncomment below line:
                    //entry.second.iPos += Vector3(533.33333f*32, 533.33333f*32, 0.f);
                    entry.second.iBound = entry.second.iBound + Vector3(533.33333f * 32, 533.33333f * 32, 0.f);
                }
                mapSpawns.push_back(&entry.second);
                spawnedModelFiles.insert(entry.second.name);
            }
            mapSpawnLists.emplace_back(mapEntry.first, std::move(mapSpawns));
        }

        // 4. build and write every map (biggest first, so the longest ones do not start last)
        std::vector<std::size_t> order(mapSpawnLists.size());
        for (std::size_t i = 0; i < order.size(); ++i)
        {
            order[i] = i;
        }
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b)
        {
            return mapSpawnLists[a].second.size() > mapSpawnLists[b].second.size();
        });

        std::atomic<bool> mapsOk{true};
        ParallelFor(order.size(), threads, 1, [&](std::size_t i)
        {
            if (!mapsOk)
            {
                return;
            }

            auto& list = mapSpawnLists[order[i]];
            if (!ExportMap(list.first, mapData.at(list.first), list.second))
            {
                mapsOk = false;
            }
        });
        success = mapsOk;

        if (!success)
        {
            for (auto& mapEntry : mapData)
            {
                delete mapEntry.second;
            }
            mapData.clear();
            return false;
        }

        // add an object models, listed in temp_gameobject_models file
        exportGameobjectModels();

        // export objects
        printf("\nConverting Model Files (%u)\n", uint32(spawnedModelFiles.size()));
        fflush(stdout);
        {
            std::vector<std::string> modelFiles(spawnedModelFiles.begin(), spawnedModelFiles.end());
            std::atomic<bool> modelsOk{true};
            ParallelFor(modelFiles.size(), threads, 1, [&](std::size_t i)
            {
                if (!modelsOk)
                {
                    return;
                }

                if (!convertRawFile(modelFiles[i]))
                {
                    printf("error converting %s\n", modelFiles[i].c_str());
                    modelsOk = false;
                }
            });
            success = modelsOk;
            printf("Models: %u converted, %u skipped (already up to date)\n",
                uint32(modelFiles.size()) - iModelsSkipped.load(), iModelsSkipped.load());
        }

        //cleanup:
        for (MapData::iterator map_iter = mapData.begin(); map_iter != mapData.end(); ++map_iter)
        {
            delete map_iter->second;
        }
        mapData.clear();
        return success;
    }

    bool TileAssembler::ExportMap(uint32 mapId, MapSpawns* spawns, std::vector<ModelSpawn*> const& mapSpawnsIn)
    {
        bool success = true;
        auto const start = std::chrono::steady_clock::now();

        // the tree build reorders its input, work on a copy
        std::vector<ModelSpawn*> mapSpawns(mapSpawnsIn);
        printf("Creating map tree for map %u (%u models)...\n", mapId, uint32(mapSpawns.size()));
        fflush(stdout);
        BIH pTree;

        try
        {
            pTree.build(mapSpawns, BoundsTrait<ModelSpawn*>::GetBounds);
        }
        catch (std::exception& e)
        {
            printf("Exception \"%s\" when calling pTree.build for map %u\n", e.what(), mapId);
            return false;
        }

        // ===> possibly move this code to StaticMapTree class
        std::map<uint32, uint32> modelNodeIdx;
        for (uint32 i = 0; i < mapSpawns.size(); ++i)
        {
            modelNodeIdx.insert(pair<uint32, uint32>(mapSpawns[i]->ID, i));
        }

        printf("Map tree %03u built, writing %03u.vmtree and tile files...\n", mapId, mapId);
        fflush(stdout);

        // write map tree file
        std::stringstream mapfilename;
        mapfilename << iDestDir << '/' << std::setfill('0') << std::setw(3) << mapId << ".vmtree";
        std::string const mapFinalPath = mapfilename.str();
        std::string const mapTempPath = mapFinalPath + ".tmp";
        uint32 filesChanged = 0;
        bool changed = false;
        FILE* mapfile = fopen(mapTempPath.c_str(), "wb");
        if (!mapfile)
        {
            printf("Cannot open %s\n", mapTempPath.c_str());
            return false;
        }

        //general info
        if (success && fwrite(VMAP_MAGIC, 1, 8, mapfile) != 8) { success = false; }
        uint32 globalTileID = StaticMapTree::packTileID(65, 65);
        pair<TileMap::iterator, TileMap::iterator> globalRange = spawns->TileEntries.equal_range(globalTileID);
        char isTiled = globalRange.first == globalRange.second; // only maps without terrain (tiles) have global WMO
        if (success && fwrite(&isTiled, sizeof(char), 1, mapfile) != 1) { success = false; }
        // Nodes
        if (success && fwrite("NODE", 4, 1, mapfile) != 1) { success = false; }
        if (success) { success = pTree.writeToFile(mapfile); }
        // global map spawns (WDT), if any (most instances)
        if (success && fwrite("GOBJ", 4, 1, mapfile) != 1) { success = false; }

        for (TileMap::iterator glob = globalRange.first; glob != globalRange.second && success; ++glob)
        {
            success = ModelSpawn::writeToFile(mapfile, spawns->UniqueEntries[glob->second]);
        }

        fclose(mapfile);
        if (success)
        {
            success = FinalizeOutput(mapTempPath, mapFinalPath, changed);
            filesChanged += changed ? 1 : 0;
        }
        else
        {
            std::error_code ec;
            std::filesystem::remove(mapTempPath, ec);
        }

        // <====

        // write map tile files, similar to ADT files, only with extra BSP tree node info
        TileMap& tileEntries = spawns->TileEntries;
        TileMap::iterator tile;
        uint32 tilesWritten = 0;
        for (tile = tileEntries.begin(); tile != tileEntries.end(); ++tile)
        {
            const ModelSpawn& spawn = spawns->UniqueEntries[tile->second];
            if (spawn.flags & MOD_WORLDSPAWN) // WDT spawn, saved as tile 65/65 currently...
            {
                continue;
            }
            uint32 nSpawns = tileEntries.count(tile->first);
            std::stringstream tilefilename;
            tilefilename.fill('0');
            tilefilename << iDestDir << '/' << std::setw(3) << mapId << '_';
            uint32 x, y;
            StaticMapTree::unpackTileID(tile->first, x, y);
            tilefilename << std::setw(2) << x << '_' << std::setw(2) << y << ".vmtile";
            std::string const tileFinalPath = tilefilename.str();
            std::string const tileTempPath = tileFinalPath + ".tmp";
            if (FILE* tilefile = fopen(tileTempPath.c_str(), "wb"))
            {
                // file header
                if (success && fwrite(VMAP_MAGIC, 1, 8, tilefile) != 8) { success = false; }
                // write number of tile spawns
                if (success && fwrite(&nSpawns, sizeof(uint32), 1, tilefile) != 1) { success = false; }
                // write tile spawns
                for (uint32 s = 0; s < nSpawns; ++s)
                {
                    if (s)
                    {
                        ++tile;
                    }
                    const ModelSpawn& spawn2 = spawns->UniqueEntries[tile->second];
                    success = success && ModelSpawn::writeToFile(tilefile, spawn2);
                    // MapTree nodes to update when loading tile:
                    std::map<uint32, uint32>::iterator nIdx = modelNodeIdx.find(spawn2.ID);
                    if (success && fwrite(&nIdx->second, sizeof(uint32), 1, tilefile) != 1) { success = false; }
                }
                fclose(tilefile);
                if (success)
                {
                    success = FinalizeOutput(tileTempPath, tileFinalPath, changed);
                    filesChanged += changed ? 1 : 0;
                }
                else
                {
                    std::error_code ec;
                    std::filesystem::remove(tileTempPath, ec);
                }
                ++tilesWritten;
            }
        }
        printf("Map %u finished: %u tile files written (%u files new or changed) in %lld s\n", mapId, tilesWritten, filesChanged,
            (long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count());
        fflush(stdout);
        return success;
    }

    bool TileAssembler::readMapSpawns()
    {
        std::string fname = iSrcDir + "/dir_bin";
        FILE* dirf = fopen(fname.c_str(), "rb");
        if (!dirf)
        {
            printf("Could not read dir_bin file!\n");
            return false;
        }
        printf("Read coordinate mapping...\n");
        uint32 mapID, tileX, tileY, check = 0;
        uint32 readSpawns = 0;
        G3D::Vector3 v1, v2;
        ModelSpawn spawn;
        while (!feof(dirf))
        {
            // read mapID, tileX, tileY, Flags, NameSet, UniqueId, Pos, Rot, Scale, Bound_lo, Bound_hi, name
            check = fread(&mapID, sizeof(uint32), 1, dirf);
            if (check == 0) // EoF...
            {
                break;
            }
            check += fread(&tileX, sizeof(uint32), 1, dirf);
            check += fread(&tileY, sizeof(uint32), 1, dirf);
            if (!ModelSpawn::readFromFile(dirf, spawn))
            {
                break;
            }

            MapSpawns* current;
            MapData::iterator map_iter = mapData.find(mapID);
            if (map_iter == mapData.end())
            {
                printf("spawning Map %d\n", mapID);
                mapData[mapID] = current = new MapSpawns();
            }
            else
            {
                current = map_iter->second;
            }

            current->UniqueEntries.emplace(spawn.ID, spawn);
            current->TileEntries.insert(pair<uint32, uint32>(StaticMapTree::packTileID(tileX, tileY), spawn.ID));

            if (++readSpawns % 200000 == 0)
            {
                printf("  read %u spawn entries...\n", readSpawns);
                fflush(stdout);
            }
        }
        printf("Read %u spawn entries from dir_bin\n", readSpawns);
        bool success = (ferror(dirf) == 0);
        fclose(dirf);
        return success;
    }

    std::shared_ptr<std::vector<G3D::Vector3> const> TileAssembler::GetM2Vertices(std::string const& name)
    {
        {
            std::shared_lock<std::shared_mutex> lock(iM2VertexCacheMutex);
            auto cached = iM2VertexCache.find(name);
            if (cached != iM2VertexCache.end())
            {
                return cached->second;
            }
        }

        // every placement of the same model shares its vertices, the model file is read outside of the lock
        std::shared_ptr<std::vector<Vector3> const> result;

        std::string modelFilename(iSrcDir);
        modelFilename.push_back('/');
        modelFilename.append(name);

        WorldModel_Raw raw_model;
        if (raw_model.Read(modelFilename.c_str()))
        {
            uint32 groups = raw_model.groupsArray.size();
            if (groups != 1)
            {
                printf("Warning: '%s' does not seem to be a M2 model!\n", modelFilename.c_str());
            }

            auto vertices = std::make_shared<std::vector<Vector3>>(); // should be only one group for M2 files...
            for (uint32 g = 0; g < groups; ++g)
            {
                std::vector<Vector3>& groupVertices = raw_model.groupsArray[g].vertexArray;
                if (groupVertices.empty())
                {
                    printf("error: model '%s' has no geometry!\n", name.c_str());
                    continue;
                }

                vertices->insert(vertices->end(), groupVertices.begin(), groupVertices.end());
            }

            result = vertices;
        }

        std::unique_lock<std::shared_mutex> lock(iM2VertexCacheMutex);
        return iM2VertexCache.emplace(name, result).first->second;
    }

    bool TileAssembler::calculateTransformedBound(ModelSpawn& spawn)
    {
        std::shared_ptr<std::vector<Vector3> const> vertices = GetM2Vertices(spawn.name);
        if (!vertices)
        {
            return false;
        }

        ModelPosition modelPosition;
        modelPosition.iDir = spawn.iRot;
        modelPosition.iScale = spawn.iScale;
        modelPosition.init();

        AABox modelBound;
        bool boundEmpty = true;

        for (Vector3 const& vertex : *vertices)
        {
            Vector3 v = modelPosition.transform(vertex);

            if (boundEmpty)
            {
                modelBound = AABox(v, v), boundEmpty = false;
            }
            else
            {
                modelBound.merge(v);
            }
        }

        spawn.iBound = modelBound + spawn.iPos;
        spawn.flags |= MOD_HAS_BOUND;
        return true;
    }

#pragma pack(push, 1)
    struct WMOLiquidHeader
    {
        int xverts, yverts, xtiles, ytiles;
        float pos_x;
        float pos_y;
        float pos_z;
        short material;
    };
#pragma pack(pop)
    //=================================================================
    bool TileAssembler::convertRawFile(const std::string& pModelFilename)
    {
        bool success = true;
        std::string filename = iSrcDir;
        if (filename.length() > 0)
        {
            filename.push_back('/');
        }
        filename.append(pModelFilename);

        std::string const outputPath = iDestDir + "/" + pModelFilename + ".vmo";

        // the converted model only depends on the raw model: keep it when it is newer
        if (!iForce)
        {
            std::error_code ec;
            auto const rawTime = std::filesystem::last_write_time(filename, ec);
            if (!ec)
            {
                auto const outputTime = std::filesystem::last_write_time(outputPath, ec);
                if (!ec && outputTime >= rawTime)
                {
                    ++iModelsSkipped;
                    return true;
                }
            }
        }

        printf("Converting %s\n", pModelFilename.c_str());

        WorldModel_Raw raw_model;
        if (!raw_model.Read(filename.c_str()))
        {
            return false;
        }

        // write WorldModel
        WorldModel model;
        model.setRootWmoID(raw_model.RootWMOID);
        if (!raw_model.groupsArray.empty())
        {
            std::vector<GroupModel> groupsArray;

            uint32 groups = raw_model.groupsArray.size();
            for (uint32 g = 0; g < groups; ++g)
            {
                GroupModel_Raw& raw_group = raw_model.groupsArray[g];
                groupsArray.push_back(GroupModel(raw_group.mogpflags, raw_group.GroupWMOID, raw_group.bounds ));
                groupsArray.back().setMeshData(raw_group.vertexArray, raw_group.triangles);
                groupsArray.back().setLiquidData(raw_group.liquid);
            }

            model.setGroupModels(groupsArray);
        }

        std::string const tempPath = outputPath + ".tmp";
        success = model.writeFile(tempPath);
        if (success)
        {
            bool changed = false;
            success = FinalizeOutput(tempPath, outputPath, changed);
        }
        else
        {
            std::error_code ec;
            std::filesystem::remove(tempPath, ec);
        }
        //std::cout << "readRawFile2: '" << pModelFilename << "' tris: " << nElements << " nodes: " << nNodes << std::endl;
        return success;
    }

    void TileAssembler::exportGameobjectModels()
    {
        FILE* model_list = fopen((iSrcDir + "/" + "temp_gameobject_models").c_str(), "rb");
        if (!model_list)
        {
            return;
        }

        char ident[8];
        if (fread(ident, 1, 8, model_list) != 8 || memcmp(ident, VMAP::RAW_VMAP_MAGIC, 8) != 0)
        {
            fclose(model_list);
            return;
        }

        FILE* model_list_copy = fopen((iDestDir + "/" + GAMEOBJECT_MODELS).c_str(), "wb");
        if (!model_list_copy)
        {
            fclose(model_list);
            return;
        }

        fwrite(VMAP::VMAP_MAGIC, 1, 8, model_list_copy);

        uint32 name_length, displayId;
        uint8 isWmo;
        char buff[500];
        while (!feof(model_list))
        {
            if (fread(&displayId, sizeof(uint32), 1, model_list) != 1)
                if (feof(model_list))   // EOF flag is only set after failed reading attempt
                {
                    break;
                }

            if (fread(&isWmo, sizeof(uint8), 1, model_list) != 1
                    || fread(&name_length, sizeof(uint32), 1, model_list) != 1
                    || name_length >= sizeof(buff)
                    || fread(&buff, sizeof(char), name_length, model_list) != name_length)
            {
                std::cout << "\nFile 'temp_gameobject_models' seems to be corrupted" << std::endl;
                break;
            }

            std::string model_name(buff, name_length);

            WorldModel_Raw raw_model;
            if (!raw_model.Read((iSrcDir + "/" + model_name).c_str()))
            {
                continue;
            }

            spawnedModelFiles.insert(model_name);
            AABox bounds;
            bool boundEmpty = true;
            for (uint32 g = 0; g < raw_model.groupsArray.size(); ++g)
            {
                std::vector<Vector3>& vertices = raw_model.groupsArray[g].vertexArray;

                uint32 nvectors = vertices.size();
                for (uint32 i = 0; i < nvectors; ++i)
                {
                    Vector3& v = vertices[i];
                    if (boundEmpty)
                    {
                        bounds = AABox(v, v), boundEmpty = false;
                    }
                    else
                    {
                        bounds.merge(v);
                    }
                }
            }

            fwrite(&displayId, sizeof(uint32), 1, model_list_copy);
            fwrite(&isWmo, sizeof(uint8), 1, model_list_copy);
            fwrite(&name_length, sizeof(uint32), 1, model_list_copy);
            fwrite(&buff, sizeof(char), name_length, model_list_copy);
            fwrite(&bounds.low(), sizeof(Vector3), 1, model_list_copy);
            fwrite(&bounds.high(), sizeof(Vector3), 1, model_list_copy);
        }

        fclose(model_list);
        fclose(model_list_copy);
    }
    // temporary use defines to simplify read/check code (close file and return at fail)
#define READ_OR_RETURN(V, S) if (fread((V), (S), 1, rf) != 1) { \
                                        fclose(rf); printf("readfail, op = %i\n", readOperation); return(false); }
#define READ_OR_RETURN_WITH_DELETE(V, S) if (fread((V), (S), 1, rf) != 1) { \
                                        fclose(rf); printf("readfail, op = %i\n", readOperation); delete[] V; return(false); };
#define CMP_OR_RETURN(V, S)  if (strcmp((V), (S)) != 0)        { \
                                        fclose(rf); printf("cmpfail, %s!=%s\n", V, S);return(false); }

    bool GroupModel_Raw::Read(FILE* rf)
    {
        char blockId[5];
        blockId[4] = 0;
        int blocksize;
        int readOperation = 0;

        READ_OR_RETURN(&mogpflags, sizeof(uint32));
        READ_OR_RETURN(&GroupWMOID, sizeof(uint32));

        Vector3 vec1, vec2;
        READ_OR_RETURN(&vec1, sizeof(Vector3));

        READ_OR_RETURN(&vec2, sizeof(Vector3));
        bounds.set(vec1, vec2);

        READ_OR_RETURN(&liquidflags, sizeof(uint32));

        // will this ever be used? what is it good for anyway??
        uint32 branches;
        READ_OR_RETURN(&blockId, 4);
        CMP_OR_RETURN(blockId, "GRP ");
        READ_OR_RETURN(&blocksize, sizeof(int));
        READ_OR_RETURN(&branches, sizeof(uint32));
        for (uint32 b = 0; b < branches; ++b)
        {
            uint32 indexes;
            // indexes for each branch (not used jet)
            READ_OR_RETURN(&indexes, sizeof(uint32));
        }

        // ---- indexes
        READ_OR_RETURN(&blockId, 4);
        CMP_OR_RETURN(blockId, "INDX");
        READ_OR_RETURN(&blocksize, sizeof(int));
        uint32 nindexes;
        READ_OR_RETURN(&nindexes, sizeof(uint32));
        if (nindexes > 0)
        {
            uint16* indexarray = new uint16[nindexes];
            READ_OR_RETURN_WITH_DELETE(indexarray, nindexes * sizeof(uint16));
            triangles.reserve(nindexes / 3);
            for (uint32 i = 0; i < nindexes; i += 3)
            {
                triangles.push_back(MeshTriangle(indexarray[i], indexarray[i + 1], indexarray[i + 2]));
            }

            delete[] indexarray;
        }

        // ---- vectors
        READ_OR_RETURN(&blockId, 4);
        CMP_OR_RETURN(blockId, "VERT");
        READ_OR_RETURN(&blocksize, sizeof(int));
        uint32 nvectors;
        READ_OR_RETURN(&nvectors, sizeof(uint32));

        if (nvectors > 0)
        {
            float* vectorarray = new float[nvectors * 3];
            READ_OR_RETURN_WITH_DELETE(vectorarray, nvectors * sizeof(float) * 3);
            for (uint32 i = 0; i < nvectors; ++i)
            {
                vertexArray.push_back( Vector3(vectorarray + 3 * i));
            }

            delete[] vectorarray;
        }
        // ----- liquid
        liquid = nullptr;
        if (liquidflags & 3)
        {
            READ_OR_RETURN(&blockId, 4);
            CMP_OR_RETURN(blockId, "LIQU");
            READ_OR_RETURN(&blocksize, sizeof(int));
            uint32 liquidType;
            READ_OR_RETURN(&liquidType, sizeof(uint32));
            if (liquidflags & 1)
            {
                WMOLiquidHeader hlq;
                READ_OR_RETURN(&hlq, sizeof(WMOLiquidHeader));
                liquid = new WmoLiquid(hlq.xtiles, hlq.ytiles, Vector3(hlq.pos_x, hlq.pos_y, hlq.pos_z), liquidType);
                uint32 size = hlq.xverts * hlq.yverts;
                READ_OR_RETURN(liquid->GetHeightStorage(), size * sizeof(float));
                size = hlq.xtiles * hlq.ytiles;
                READ_OR_RETURN(liquid->GetFlagsStorage(), size);
            }
            else
            {
                liquid = new WmoLiquid(0, 0, Vector3::zero(), liquidType);
                liquid->GetHeightStorage()[0] = bounds.high().z;
            }
        }

        return true;
    }

    GroupModel_Raw::~GroupModel_Raw()
    {
        delete liquid;
    }

    bool WorldModel_Raw::Read(const char* path)
    {
        FILE* rf = fopen(path, "rb");
        if (!rf)
        {
            printf("ERROR: Can't open raw model file: %s\n", path);
            return false;
        }

        char ident[9];
        ident[8] = '\0';
        int readOperation = 0;

        READ_OR_RETURN(&ident, 8);
        CMP_OR_RETURN(ident, RAW_VMAP_MAGIC);

        // we have to read one int. This is needed during the export and we have to skip it here
        uint32 tempNVectors;
        READ_OR_RETURN(&tempNVectors, sizeof(tempNVectors));

        uint32 groups;
        READ_OR_RETURN(&groups, sizeof(uint32));
        READ_OR_RETURN(&RootWMOID, sizeof(uint32));

        groupsArray.resize(groups);
        bool succeed = true;
        for (uint32 g = 0; g < groups && succeed; ++g)
        {
            succeed = groupsArray[g].Read(rf);
        }

        if (succeed) /// rf will be freed inside Read if the function had any errors.
        {
            fclose(rf);
        }
        return succeed;
    }

    // drop of temporary use defines
#undef READ_OR_RETURN
#undef CMP_OR_RETURN
}
