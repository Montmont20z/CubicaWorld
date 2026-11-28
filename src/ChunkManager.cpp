#include "ChunkManager.hpp"
#include "BlockType.hpp"
#include "Chunk.hpp"
#include "Constants.hpp"
#include "Logger.hpp"
#include "OcclusionCuller.hpp"
#include "PerformanceMetrics.hpp"

#include <glad/glad.h>
#include <chrono>
#include <exception>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
inline double ElapsedMs(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

int FloorDiv(int value, int divisor) {
    int quotient = value / divisor;
    int remainder = value % divisor;

    if (remainder < 0)
        --quotient;

    return quotient;
}
} // namespace


ChunkManager::ChunkManager(int viewDistance, bool isSingleThreaded)
    : viewDistance_(viewDistance)
    , isSingleThreaded_(isSingleThreaded)
{
    // Spawn threads on initialize
    // Spawn N-1 worker threads (leave one core for main thread)
    if (!isSingleThreaded_){ // skip thread initialize if single thread
        const unsigned int hc = std::thread::hardware_concurrency();
        const unsigned int numWorkers = hc > 2 ? hc - 2 : 1;
        for (unsigned int i = 0; i < numWorkers; ++i){
           workers_.emplace_back(&ChunkManager::WorkerLoop, this);
        }
    }
}

void ChunkManager::SetViewDistance(int distance) noexcept {
    viewDistance_ = std::clamp(distance, 2, 64);
}

std::size_t ChunkManager::PendingWorkCount() {
    std::lock_guard<std::mutex> lock(workMutex_);
    return workQueue_.size();
}

std::size_t ChunkManager::PendingUploadCount() {
    std::lock_guard<std::mutex> lock(uploadMutex_);
    return uploadQueue_.size();
}

BlockQueryResult ChunkManager::QueryBlock(const glm::ivec3& worldPosition) const {
    const int worldX = worldPosition.x;
    const int worldY = worldPosition.y;
    const int worldZ = worldPosition.z;

    // World vertical boundaries.
    // Treat the bottom of the world as solid.
    if (worldY < 0)
        return BlockQueryResult::Solid;

    // Above the world is empty.
    if (worldY >= CHUNK_HEIGHT)
        return BlockQueryResult::Air;
    
    // Convert world coordinates into chunk coordinates.
    const int chunkX = FloorDiv(worldX, CHUNK_SIZE);
    const int chunkZ = FloorDiv(worldZ, CHUNK_SIZE);
    
    // Convert world coordinates into local chunk coordinates
    const int localX = worldX - chunkX * CHUNK_SIZE;
    const int localZ = worldZ - chunkZ * CHUNK_SIZE;
    
    // Obtain a shared reference so the chunk cannot be destroyed
    // while we're reading it.
    auto chunk = GetChunkUnlocked({chunkX, chunkZ});
    
    if (!chunk) return BlockQueryResult::Unknown;
    
    // Generation hasn't finished.
    // Acquire observes the Generate() release store.
    if (chunk->GetChunkState() == ChunkState::Empty) return BlockQueryResult::Unknown;
    
    const BlockType block = chunk->GetBlock(localX, worldY, localZ);

    return block == BlockType::Air ? BlockQueryResult::Air : BlockQueryResult::Solid;
}


ChunkManager::~ChunkManager()
{
    // Signal worker thread to stop, then join
    {
        std::lock_guard lock(workMutex_);
        stopping_ = true;
    }
    workCV_.notify_all(); // wake all worker thread
    for (auto& t: workers_) t.join(); // join individual thread
    chunks_.clear();  // drop all refs; deleter just queues pointers now, no GL calls yet
    DrainPendingDeletes(); // actually delete them here, on the main thread
}

// ---------------------------------------------------------
// Main Thread

void ChunkManager::Update(const glm::vec3 &cameraPos, const Shader &shader, const Camera &camera)
{
    auto& metrics = PerformanceMetrics::Instance();
    metrics.BeginFrame();
    metrics.SetWorldAndSettings(
        viewDistance_, isSingleThreaded_, static_cast<std::uint32_t>(workers_.size()),
        frustumCullingEnabled_, horizonCullingEnabled_,
        glIsEnabled(GL_CULL_FACE) == GL_TRUE);

    const auto updateStart = Clock::now();
    if (isSingleThreaded_) UpdateSingleThreaded(cameraPos, shader, camera);
    else                 UpdateMultiThreaded(cameraPos, shader, camera);
    metrics.SetChunkUpdateTime(ElapsedMs(updateStart));
    metrics.SetQueueDepths(PendingWorkCount(), PendingUploadCount());
    metrics.SetWorldAndSettings(
        viewDistance_, isSingleThreaded_, static_cast<std::uint32_t>(workers_.size()),
        frustumCullingEnabled_, horizonCullingEnabled_,
        glIsEnabled(GL_CULL_FACE) == GL_TRUE);
}

void ChunkManager::WorkerLoop()
{
    while (true){
        WorkItem item;
        {
            std::unique_lock lock(workMutex_);
            workCV_.wait(lock, [&]{ return stopping_ || !workQueue_.empty(); });
            if (stopping_ && workQueue_.empty()) return;
            item = std::move(workQueue_.front());
            workQueue_.pop();
        }

        auto& metrics = PerformanceMetrics::Instance();
        metrics.RecordWorkerStarted(ElapsedMs(item.enqueuedAt));
        try {
            item.fn(); // execute the work
        } catch (const std::exception& e) {
            LOG_ERROR(std::string("Chunk worker exception: ") + e.what());
        } catch (...) {
            LOG_ERROR("Unknown exception in chunk worker");
        }
        metrics.RecordWorkerFinished();
    }
}

void ChunkManager::EnqueueWork(std::function<void()> fn){
    {
        std::lock_guard lock(workMutex_);
        workQueue_.push(WorkItem{std::move(fn), Clock::now()});
    }
    PerformanceMetrics::Instance().RecordJobQueued();
    workCV_.notify_one();
}

std::shared_ptr<const Chunk> ChunkManager::GetChunk(ChunkCoord coord) const {
    return GetMutableChunk(coord);
}

std::shared_ptr<Chunk> ChunkManager::GetMutableChunk(
    ChunkCoord coord
) const {
    std::lock_guard lock(chunksMutex_);
    return GetMutableChunkUnlocked(coord);
}

std::shared_ptr<Chunk> ChunkManager::GetMutableChunkUnlocked(
    ChunkCoord coord
) const {
    auto it = chunks_.find(coord);

    return it != chunks_.end()
        ? it->second
        : nullptr;
}

std::shared_ptr<const Chunk> ChunkManager::GetChunkUnlocked(ChunkCoord coord) const {
    auto it = chunks_.find(coord);
    return it != chunks_.end() ? it->second : nullptr; // get the chunk pointer, if not found nullptr
}

bool ChunkManager::SetBlock(
    const glm::ivec3& worldPosition,
    BlockType type
) {
    if (worldPosition.y < 0 ||
        worldPosition.y >= CHUNK_HEIGHT) {
        return false;
    }

    const int chunkX = FloorDiv(
        worldPosition.x, CHUNK_SIZE
    );

    const int chunkZ = FloorDiv(
        worldPosition.z, CHUNK_SIZE
    );

    const int localX =
        worldPosition.x - chunkX * CHUNK_SIZE;

    const int localZ =
        worldPosition.z - chunkZ * CHUNK_SIZE;

    auto chunk = GetMutableChunk({chunkX, chunkZ});

    if (!chunk)
        return false;

    if (!chunk->TrySetBlock(
        localX,
        worldPosition.y,
        localZ,
        type
    )) {
        return false;
    }

    // A border block affects the mesh of its adjacent chunk.
    auto dirtyNeighbor = [&](ChunkCoord coord) {
        auto neighbor = GetMutableChunk(coord);

        if (neighbor &&
            neighbor->GetChunkState() != ChunkState::Empty) {
            neighbor->MarkDirty();
        }
    };

    if (localX == 0)
        dirtyNeighbor({chunkX - 1, chunkZ});

    if (localX == CHUNK_SIZE - 1)
        dirtyNeighbor({chunkX + 1, chunkZ});

    if (localZ == 0)
        dirtyNeighbor({chunkX, chunkZ - 1});

    if (localZ == CHUNK_SIZE - 1)
        dirtyNeighbor({chunkX, chunkZ + 1});

    return true;
}

ChunkNeighbors ChunkManager::GatherNeighbors(ChunkCoord coord) const
{
    {
        std::lock_guard lock(chunksMutex_);
        return {
        GetMutableChunkUnlocked({coord.x + 1, coord.z}),
        GetMutableChunkUnlocked({coord.x - 1, coord.z}),
        GetMutableChunkUnlocked({coord.x, coord.z + 1}),
        GetMutableChunkUnlocked({coord.x, coord.z - 1})
        };
    }
}


std::shared_ptr<Chunk> ChunkManager::MakeChunk(ChunkCoord coord)
{
    return std::shared_ptr<Chunk>(new Chunk(coord), [this](Chunk* c){
        std::lock_guard lock(deleteMutex_);
        pendingDeletes_.push_back(c);
    });
}

void ChunkManager::DrainPendingDeletes()
{
    std::vector<Chunk*> toDelete;
    {
        std::lock_guard lock(deleteMutex_);
        toDelete.swap(pendingDeletes_);
    }
    for (Chunk* c: toDelete) delete c;  // ~Chunk() -> ~ChunkMesh() GL deletes: main thread only, safe here
}

bool ChunkManager::CanMesh(ChunkCoord c) const {
    auto ok = [&](ChunkCoord n) {
        auto ch = GetChunkUnlocked(n);
        return ch && ch->GetChunkState() != ChunkState::Empty; // Empty == Generate not finished
    };
    return ok({c.x+1, c.z}) && ok({c.x-1, c.z}) &&
           ok({c.x, c.z+1}) && ok({c.x, c.z-1});
}

bool ChunkManager::TryGatherReadyNeighbors(ChunkCoord c, ChunkNeighbors& out) const {
    auto ready = [](const std::shared_ptr<const Chunk>& n) {
        return n && n->GetChunkState() != ChunkState::Empty;
    };
    ChunkNeighbors n = GatherNeighbors(c);          // takes chunksMutex_
    if (!ready(n.px) || !ready(n.nx) || !ready(n.pz) || !ready(n.nz)) return false;
    out = std::move(n);
    return true;
}

void ChunkManager::UpdateSingleThreaded(const glm::vec3& cameraPos,const Shader& shader, const Camera& camera){
    
    const int camChunkX = static_cast<int>(std::floor(cameraPos.x / CHUNK_SIZE));
    const int camChunkZ = static_cast<int>(std::floor(cameraPos.z / CHUNK_SIZE));

    // 1. Load Chunk that should exist but dont
    // // 1a. Ensure chunks exist out to vd+1, GENERATE ONLY
    const int genDist = viewDistance_ + 1;
    for (int dx = -genDist; dx <= genDist; ++dx){
       for (int dz = -genDist; dz <= genDist; ++dz) {
           ChunkCoord coord{ camChunkX + dx, camChunkZ + dz  };
            if (chunks_.count(coord)) continue; // return 1 if key is found, return 0 if key is not found

            std::shared_ptr<Chunk> rawChunk = MakeChunk(coord);
            chunks_[coord] = rawChunk;

            auto stageStart = Clock::now();
            rawChunk->Generate(terrainGenerator_);
            PerformanceMetrics::Instance().RecordTerrainGeneration(ElapsedMs(stageStart));
       }
    }
    // // 1b. Mesh chunks within vd whose 4 neighbors are ready (also handles Dirty)
    for (int dx = -viewDistance_; dx <= viewDistance_; ++dx){
       for (int dz = -viewDistance_; dz <= viewDistance_; ++dz) {
           ChunkCoord coord{ camChunkX + dx, camChunkZ + dz  };
           /* Implement Spiral Outward Chunk loading order
           std::vector<ChunkCoord> loadQueue;

            for (int dx = -viewDistance_; dx <= viewDistance_; ++dx) {
                for (int dz = -viewDistance_; dz <= viewDistance_; ++dz) {
                    loadQueue.push_back({ camChunkX + dx, camChunkZ + dz });
                }
            }

            // Sort so chunks closest to the camera are at the FRONT of the vector
            std::sort(loadQueue.begin(), loadQueue.end(), [camChunkX, camChunkZ](const ChunkCoord& a, const ChunkCoord& b) {
                int distA = (a.x - camChunkX) * (a.x - camChunkX) + (a.z - camChunkZ) * (a.z - camChunkZ);
                int distB = (b.x - camChunkX) * (b.x - camChunkX) + (b.z - camChunkZ) * (b.z - camChunkZ);
                return distA < distB; 
            });

            // Now loop through your sorted queue to insert and EnqueueWork!
            for (const auto& coord : loadQueue) {
                if (chunks_.count(coord)) continue;
                // ... allocate chunk and EnqueueWork here ...
            }
           */
            // Allocate Chunk (no GL yet - happens on Upload if Ready)
            auto it = chunks_.find(coord);
            if (it == chunks_.end()) continue;
            
            std::shared_ptr<Chunk> chunk = it->second;

            if (!CanMesh(coord)) continue;
            if (!chunk->TryBeginMesh()) continue;

            // Single-threaded terrain generation, meshing and main-thread upload.
            auto stageStart = Clock::now();
            chunk->BuildMesh(GatherNeighbors(coord));
            PerformanceMetrics::Instance().RecordMeshBuild(ElapsedMs(stageStart));

            stageStart = Clock::now();
            chunk->UploadIfReady();
            PerformanceMetrics::Instance().AddUpload(ElapsedMs(stageStart));
            PerformanceMetrics::Instance().RecordSynchronousJobCompleted();
       }
    }

    // Single thread remesh & render
    // 2. Unload Chunk outside view distance + a small buffer
    // iterate through all chunks
    const int unloadDist = viewDistance_ + 2;
    for (auto it = chunks_.begin(); it != chunks_.end(); ){
       if (
        std::abs(it->first.x - camChunkX) >= unloadDist ||
        std::abs(it->first.z - camChunkZ) >= unloadDist
       ){
        it = chunks_.erase(it);
       } else {
        ++it;
       } 
    }
    DrainPendingDeletes(); // destructor of Chunk 

    // 3. Remesh Dirty chunks
    for (auto& [coord, chunk ]: chunks_){
       if (chunk->GetChunkState() == ChunkState::Dirty && chunk->TryBeginMesh()){
           auto stageStart = Clock::now();
           chunk->BuildMesh(GatherNeighbors(coord));
           PerformanceMetrics::Instance().RecordMeshBuild(ElapsedMs(stageStart));

           stageStart = Clock::now();
           chunk->UploadIfReady();
           PerformanceMetrics::Instance().AddUpload(ElapsedMs(stageStart));
           PerformanceMetrics::Instance().RecordSynchronousJobCompleted();
       } 
    }
    
    // 4. Filter all chunk that does not pass the optimization filter & Sort for rendering order
    Frustum frustum = camera.GetFrustum(); // build once per frame, outside the loop

    std::vector<RenderCandidate> candidates;
    candidates.reserve(chunks_.size());

    std::uint64_t uploadedChunksForCull = 0;
    std::uint64_t uploadedChunksInView = 0;
    std::uint64_t frustumTested = 0;
    std::uint64_t frustumRejected = 0;
    const auto frustumStageStart = Clock::now();

    // Push uploaded chunks through the runtime-selectable frustum filter.
    for (auto& [coord, chunk]: chunks_){
        if (chunk->GetChunkState() != ChunkState::Uploaded)
            continue;
        ++uploadedChunksForCull;
        
        // Count only chunks inside the actual view distance.
        if (std::abs(coord.x - camChunkX) <= viewDistance_ &&
            std::abs(coord.z - camChunkZ) <= viewDistance_) {
            ++uploadedChunksInView;
        }

        if (frustumCullingEnabled_) {
            ++frustumTested;
            if (!frustum.IsVisible(chunk->GetBoundingBox())) {
                ++frustumRejected;
                continue;
            }
        }
       
        const AABB bounds = chunk->GetBoundingBox(); 

        // find the closest point between camera and chunk footprint
        const float closestX = std::clamp(
            cameraPos.x,
            bounds.min.x,
            bounds.max.x
        );
        const float closestZ = std::clamp(
            cameraPos.z,
            bounds.min.z,
            bounds.max.z
        );
        const float dx = closestX - cameraPos.x;
        const float dz = closestZ - cameraPos.z;

        const float nearestDistanceSq = dx * dx + dz * dz;

        candidates.push_back({
            coord,
            chunk,
            nearestDistanceSq,
            !horizonCullingEnabled_ 
        }); 
    }
    PerformanceMetrics::Instance().SetViewUploadedChunks(
        uploadedChunksInView
    );
    const double frustumStageMs = ElapsedMs(frustumStageStart);
    PerformanceMetrics::Instance().SetFrustumStageTime(frustumStageMs);
    PerformanceMetrics::Instance().SetVisibilityCounts(
        chunks_.size(), uploadedChunksForCull, frustumTested, frustumRejected,
        0, 0, 0, 0, 0);

    const auto horizonStageStart = Clock::now();
    std::uint64_t horizonSamplesGenerated = 0;
    std::uint64_t horizonSamplesEvaluated = 0;
    
    if (horizonCullingEnabled_){
        // Sort chunks from nearest to farthest.
        std::sort(
            candidates.begin(),
            candidates.end(),
            [](const RenderCandidate& a, const RenderCandidate& b){
                return a.nearestDistanceSq < b.nearestDistanceSq; // sort by distanceSq ascending
            }
        );

        // Generate Terrain sample 
        std::vector<HorizonSample> samples;

        for (std::size_t i = 0; i < candidates.size(); ++i){
            const RenderCandidate& candidate = candidates[i];
            for (int x = 0; x < CHUNK_SIZE; ++x){
                for (int z = 0; z < CHUNK_SIZE; ++z){
                    ++horizonSamplesGenerated;
                    
                    const float sampleWorldX = candidate.coord.x * CHUNK_SIZE + x ;
                    const float sampleWorldZ = candidate.coord.z * CHUNK_SIZE + z ;

                    // Center of the block, used for distance calculations.
                    const float worldX = sampleWorldX + 0.5f;
                    const float worldZ = sampleWorldZ + 0.5f;

                    const float worldY = static_cast<float>(candidate.chunk->GetSurfaceHeight(sampleWorldX, sampleWorldZ));
                    
                    const float dx = worldX - cameraPos.x;
                    const float dz = worldZ - cameraPos.z;
                    
                    const float distanceSq = dx * dx + dz * dz;
                    
                    // Avoid unstable elevation calculations near the camera.
                    if (distanceSq < 1.0f){
                        candidates[i].visible = true;
                        continue;
                    }
                    
                    const float distance = std::sqrt(distanceSq);

                    // Elevation relative to the camera's horizontal plane.
                    const float elevation = std::atan2(worldY - cameraPos.y, distance);

                    const int bin = GetAzimuthBin(dx, dz);

                    samples.push_back({
                        distanceSq,
                        elevation,
                        bin,
                        i
                    });
                }
            }
        }
        
        // Sort terrain samples by distance
        std::sort(
            samples.begin(),
            samples.end(),
            [](const HorizonSample& a,
               const HorizonSample& b)
            {
                return a.distanceSq < b.distanceSq;
            }
        );

        
        // Horizontal culling 
        Horizon horizon;
        horizon.fill(-PI * 0.5f);
        
        for (const HorizonSample& sample: samples){
            ++horizonSamplesEvaluated;
            const float previousHorizon = horizon[sample.bin];

            // Is this terrain sample potentially visible?
            if (sample.elevation >= previousHorizon - HORIZON_MARGIN){
                candidates[sample.candidateIndex].visible = true;
            }
            
            // Update the skyline if this sample extends it.
            if (sample.elevation > previousHorizon){
                horizon[sample.bin] = sample.elevation;
            }
        }
    }

    std::uint64_t horizonRejectedChunks = 0;
    if (horizonCullingEnabled_) {
        for (const RenderCandidate& candidate : candidates) {
            if (!candidate.visible) ++horizonRejectedChunks;
        }
    }
    const double horizonStageMs = ElapsedMs(horizonStageStart);
    PerformanceMetrics::Instance().SetHorizonStageTime(horizonStageMs);
    
    // 5. Draw all chunk
    const auto renderStart = Clock::now();
    drawnChunks_ = 0;
    for (RenderCandidate candidate: candidates){
        if (!candidate.visible) // skip render if not visible
            continue;

        candidate.chunk->Render(shader, camera);
        ++drawnChunks_;
    }
    const double renderCpuMs = ElapsedMs(renderStart);
    PerformanceMetrics::Instance().SetRenderCpuTime(renderCpuMs);
    PerformanceMetrics::Instance().SetVisibilityCounts(
        chunks_.size(), uploadedChunksForCull, frustumTested, frustumRejected,
        horizonCullingEnabled_ ? candidates.size() : 0, horizonRejectedChunks,
        horizonSamplesGenerated, horizonSamplesEvaluated, drawnChunks_);
}

void ChunkManager::UpdateMultiThreaded(const glm::vec3& cameraPos,const Shader& shader, const Camera& camera){
    
    const int camChunkX = static_cast<int>(std::floor(cameraPos.x / CHUNK_SIZE));
    const int camChunkZ = static_cast<int>(std::floor(cameraPos.z / CHUNK_SIZE));
    
    // 1. Load Chunk that should exist but dont
    // // 1a. Ensure chunks exist out to vd+1, GENERATE ONLY
    const int genDist = viewDistance_ + 1;
    for (int dx = -genDist; dx <= genDist; ++dx){
        for (int dz = -genDist; dz <= genDist; ++dz){
           ChunkCoord coord{ camChunkX + dx, camChunkZ + dz  };
           std::shared_ptr<Chunk> rawChunk;
           {
                std::lock_guard lock(chunksMutex_);
                if (chunks_.count(coord)) continue; // return 1 if key is found, return 0 if key is not found
                // Allocate Chunk (no GL yet - happens on Upload if Ready)
                rawChunk = MakeChunk(coord);
                chunks_[coord] = rawChunk;
           }
           EnqueueWork([this, rawChunk](){
                auto t = Clock::now();
                rawChunk->Generate(terrainGenerator_);
                PerformanceMetrics::Instance().RecordTerrainGeneration(ElapsedMs(t));
           });
        }
    }
    // // 1b. Mesh chunks within vd whose 4 neighbors are ready (also handles Dirty)
    for (int dx = -viewDistance_; dx <= viewDistance_; ++dx){
       for (int dz = -viewDistance_; dz <= viewDistance_; ++dz) {
            ChunkCoord coord{camChunkX + dx, camChunkZ + dz};
            auto it = chunks_.find(coord);
            if (it == chunks_.end()) continue;
            // if (!CanMesh(coord)) continue;
            ChunkNeighbors nb;
            if (!TryGatherReadyNeighbors(coord, nb)) continue; 
            if(!it->second->TryBeginMesh()) continue; // claims it, so no duplicate jobs // turn the ChunkState into meshing
            EnqueueWork([this, c = it->second, coord, nb = std::move(nb)]{
                auto t = Clock::now();
                c->BuildMesh(nb);
                PerformanceMetrics::Instance().RecordMeshBuild(ElapsedMs(t));
                std::lock_guard ul(uploadMutex_);
                uploadQueue_.push(coord);
            });
       }
    }

    // 2. Unload Chunk outside view distance + a small buffer
    const int unloadDist = viewDistance_ + 2; // add 2 chunk buffer
    {
        std::lock_guard lock(chunksMutex_);
        for (auto it = chunks_.begin(); it != chunks_.end(); ){
            if (
                std::abs(it->first.x - camChunkX) >= unloadDist || 
                std::abs(it->first.z - camChunkZ) >= unloadDist 
            ){
                it = chunks_.erase(it);
            } else {
                ++it;
            }
        }
    }
    DrainPendingDeletes(); // safe destructor of Chunk 

    // 3. Drain upload queue on the main thread (GL calls here)
    int uploads = 0;
    while (uploads < maxUploadsPerFrame_) {
        ChunkCoord coord;
        {
            std::lock_guard lock(uploadMutex_);
            if (uploadQueue_.empty()) break; 
            coord = uploadQueue_.front();
            uploadQueue_.pop();
        }
        {
            std::lock_guard lock(chunksMutex_);
            auto it = chunks_.find(coord);
            if (it != chunks_.end()) {
                const auto uploadStart = Clock::now();
                it->second->UploadIfReady();
                PerformanceMetrics::Instance().AddUpload(ElapsedMs(uploadStart));
            }
        }
        ++uploads; 
    }

    // 4. Filter all chunk that does not pass the optimization filter & Sort for rendering order
    Frustum frustum = camera.GetFrustum(); // build once per frame, outside the loop

    std::vector<RenderCandidate> candidates;
    candidates.reserve(chunks_.size());

    std::uint64_t uploadedChunksForCull = 0;
    std::uint64_t uploadedChunksInView = 0;
    std::uint64_t frustumTested = 0;
    std::uint64_t frustumRejected = 0;
    const auto frustumStageStart = Clock::now();

    // Push uploaded chunks through the runtime-selectable frustum filter.
    for (auto& [coord, chunk]: chunks_){
        if (chunk->GetChunkState() != ChunkState::Uploaded)
            continue;
        ++uploadedChunksForCull;
        // Count only chunks inside the actual view distance.
        if (std::abs(coord.x - camChunkX) <= viewDistance_ &&
            std::abs(coord.z - camChunkZ) <= viewDistance_) {
            ++uploadedChunksInView;
        }

        if (frustumCullingEnabled_) {
            ++frustumTested;
            if (!frustum.IsVisible(chunk->GetBoundingBox())) {
                ++frustumRejected;
                continue;
            }
        }
       
        const AABB bounds = chunk->GetBoundingBox(); 

        // find the closest point between camera and chunk footprint
        const float closestX = std::clamp(
            cameraPos.x,
            bounds.min.x,
            bounds.max.x
        );
        const float closestZ = std::clamp(
            cameraPos.z,
            bounds.min.z,
            bounds.max.z
        );
        const float dx = closestX - cameraPos.x;
        const float dz = closestZ - cameraPos.z;

        const float nearestDistanceSq = dx * dx + dz * dz;

        candidates.push_back({
            coord,
            chunk,
            nearestDistanceSq,
            !horizonCullingEnabled_ 
        }); 
    }
    PerformanceMetrics::Instance().SetViewUploadedChunks(
        uploadedChunksInView
    );
    const double frustumStageMs = ElapsedMs(frustumStageStart);
    PerformanceMetrics::Instance().SetFrustumStageTime(frustumStageMs);
    PerformanceMetrics::Instance().SetVisibilityCounts(
        chunks_.size(), uploadedChunksForCull, frustumTested, frustumRejected,
        0, 0, 0, 0, 0);

    const auto horizonStageStart = Clock::now();
    std::uint64_t horizonSamplesGenerated = 0;
    std::uint64_t horizonSamplesEvaluated = 0;
    
    if (horizonCullingEnabled_){
        // Sort chunks from nearest to farthest.
        std::sort(
            candidates.begin(),
            candidates.end(),
            [](const RenderCandidate& a, const RenderCandidate& b){
                return a.nearestDistanceSq < b.nearestDistanceSq; // sort by distanceSq ascending
            }
        );

        // Generate Terrain sample 
        std::vector<HorizonSample> samples;

        for (std::size_t i = 0; i < candidates.size(); ++i){
            const RenderCandidate& candidate = candidates[i];
            for (int x = 0; x < CHUNK_SIZE; ++x){
                for (int z = 0; z < CHUNK_SIZE; ++z){
                    ++horizonSamplesGenerated;
                    
                    const float sampleWorldX = candidate.coord.x * CHUNK_SIZE + x ;
                    const float sampleWorldZ = candidate.coord.z * CHUNK_SIZE + z ;

                    // Center of the block, used for distance calculations.
                    const float worldX = sampleWorldX + 0.5f;
                    const float worldZ = sampleWorldZ + 0.5f;

                    const float worldY = static_cast<float>(candidate.chunk->GetSurfaceHeight(sampleWorldX, sampleWorldZ));
                    
                    const float dx = worldX - cameraPos.x;
                    const float dz = worldZ - cameraPos.z;
                    
                    const float distanceSq = dx * dx + dz * dz;
                    
                    // Avoid unstable elevation calculations near the camera.
                    if (distanceSq < 1.0f){
                        candidates[i].visible = true;
                        continue;
                    }
                    
                    const float distance = std::sqrt(distanceSq);

                    // Elevation relative to the camera's horizontal plane.
                    const float elevation = std::atan2(worldY - cameraPos.y, distance);

                    const int bin = GetAzimuthBin(dx, dz);

                    samples.push_back({
                        distanceSq,
                        elevation,
                        bin,
                        i
                    });
                }
            }
        }
        
        // Sort terrain samples by distance
        std::sort(
            samples.begin(),
            samples.end(),
            [](const HorizonSample& a,
               const HorizonSample& b)
            {
                return a.distanceSq < b.distanceSq;
            }
        );

        
        // Horizontal culling 
        Horizon horizon;
        horizon.fill(-PI * 0.5f);
        
        for (const HorizonSample& sample: samples){
            ++horizonSamplesEvaluated;
            const float previousHorizon = horizon[sample.bin];

            // Is this terrain sample potentially visible?
            if (sample.elevation >= previousHorizon - HORIZON_MARGIN){
                candidates[sample.candidateIndex].visible = true;
            }
            
            // Update the skyline if this sample extends it.
            if (sample.elevation > previousHorizon){
                horizon[sample.bin] = sample.elevation;
            }
        }
    }

    std::uint64_t horizonRejectedChunks = 0;
    if (horizonCullingEnabled_) {
        for (const RenderCandidate& candidate : candidates) {
            if (!candidate.visible) ++horizonRejectedChunks;
        }
    }
    const double horizonStageMs = ElapsedMs(horizonStageStart);
    PerformanceMetrics::Instance().SetHorizonStageTime(horizonStageMs);

    // 5. Draw all uploaded chunk
    // Shader is already Activate()'d by the caller
    {
        std::lock_guard lock(chunksMutex_);
        const auto renderStart = Clock::now();
        drawnChunks_ = 0;
        for (RenderCandidate candidate: candidates){
            if (!candidate.visible) // skip render if not visible
                continue;

            candidate.chunk->Render(shader, camera);
            ++drawnChunks_;
        }
        const double renderCpuMs = ElapsedMs(renderStart);
        PerformanceMetrics::Instance().SetRenderCpuTime(renderCpuMs);
        PerformanceMetrics::Instance().SetVisibilityCounts(
            chunks_.size(), uploadedChunksForCull, frustumTested, frustumRejected,
            horizonCullingEnabled_ ? candidates.size() : 0, horizonRejectedChunks,
            horizonSamplesGenerated, horizonSamplesEvaluated, drawnChunks_);
    }
}

