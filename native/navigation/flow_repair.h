#pragma once
#include "packed_min_heap.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace coastal::navigation::detail {

inline constexpr std::int32_t flow_cardinal_cost=1000,flow_diagonal_cost=1414;

struct RepairWork {
    std::uint64_t invalidated = 0;
    std::uint64_t relaxed = 0;
};

inline bool flow_edge_open(int width, const std::vector<unsigned char>& edges, int from, int to) {
    if (edges.empty()) return true;
    const int raw = (to/width-from/width+1)*3 + to%width-from%width+1;
    const int bit = raw < 4 ? raw : raw-1;
    return (edges[from] & (1U << bit)) && (edges[to] & (1U << (7-bit)));
}

// An edge is undirected. Diagonals require both cardinal side cells, exactly
// as the original full-field Dijkstra; no corner cutting is introduced.
template<class Visit>
inline void for_flow_neighbour(int width, int height,
                               const std::vector<unsigned char>& grid,
                               int cell, Visit&& visit,
                               const std::vector<unsigned char>& edges = {}) {
    if (grid[cell]) return;
    const int x=cell%width,z=cell/width;
    for (int dz=-1;dz<=1;++dz) for (int dx=-1;dx<=1;++dx) {
        if ((!dx&&!dz)||x+dx<0||x+dx>=width||z+dz<0||z+dz>=height) continue;
        const int next=(z+dz)*width+x+dx;
        if (grid[next]||(dx&&dz&&(grid[z*width+x+dx]||grid[(z+dz)*width+x]))) continue;
        if (!flow_edge_open(width,edges,cell,next)) continue;
        if (dx&&dz && (!flow_edge_open(width,edges,cell,z*width+x+dx) ||
                      !flow_edge_open(width,edges,cell,(z+dz)*width+x) ||
                      !flow_edge_open(width,edges,next,z*width+x+dx) ||
                      !flow_edge_open(width,edges,next,(z+dz)*width+x))) continue;
        visit(next,(dx&&dz)?flow_diagonal_cost:flow_cardinal_cost);
    }
}

// Topology-only derived data shared by every goal field. Building it through
// the direct enumerator retains reciprocal edges and all diagonal side tests.
// Bits use the same dz/dx order: NW,N,NE,W,E,SW,S,SE.
inline std::vector<unsigned char> flow_neighbour_masks(int width,int height,
    const std::vector<unsigned char>& grid,const std::vector<unsigned char>& edges = {}) {
    std::vector<unsigned char> masks(grid.size(),0);
    for(int cell=0;cell<width*height;++cell) {
        const int x=cell%width,y=cell/width;
        for_flow_neighbour(width,height,grid,cell,[&](int next,std::int32_t) {
            const int raw=(next/width-y+1)*3+next%width-x+1;
            const int bit=raw<4?raw:raw-1;
            masks[cell]|=static_cast<unsigned char>(1U<<bit);
        },edges);
    }
    return masks;
}

template<class Visit>
inline void for_masked_flow_neighbour(int width,const std::vector<unsigned char>& masks,
    int cell,Visit&& visit) {
    const unsigned mask=masks[cell];
    const std::array<int,8> offset{-width-1,-width,-width+1,-1,1,width-1,width,width+1};
    constexpr std::array cost{flow_diagonal_cost,flow_cardinal_cost,flow_diagonal_cost,flow_cardinal_cost,
        flow_cardinal_cost,flow_diagonal_cost,flow_cardinal_cost,flow_diagonal_cost};
    // Constant indices let the distance builder select the cardinal or
    // diagonal queue at compile time. Keep the original NW-to-SE order.
    const auto visit_bit=[&](unsigned bit) {
        if(mask&(1U<<bit))visit(cell+offset[bit],cost[bit]);
    };
    visit_bit(0); visit_bit(1); visit_bit(2);
    visit_bit(3);               visit_bit(4);
    visit_bit(5); visit_bit(6); visit_bit(7);
}

// Repair an already exact distance field after a small batch of topology
// changes. All affected edge endpoints lie within one cell of a changed cell.
//
// First remove distances whose old shortest-path DAG no longer reaches the
// goal. A finite distance is supported only by a strictly smaller distance,
// so disconnected cycles cannot keep each other alive or count to infinity.
// Alternate unchanged shortest paths remain valid and need no recomputation.
// Then run ordinary Dijkstra from valid boundary distances and newly opened
// edges. The result is the complete exact field, not a local approximation.
// The caller owns a private candidate; allocations cannot mutate live fields.
inline RepairWork repair_flow_field(int width,int height,
                                    const std::vector<unsigned char>& grid,
                                    const std::vector<int>& endpoints,
                                    int goal,std::vector<std::int32_t>& distance) {
    RepairWork work;
    if (grid[goal]) {
        for (auto& value:distance) if (value>=0) {value=-1;++work.invalidated;}
        return work;
    }
    std::vector<unsigned char> queued(grid.size(),0);
    std::vector<int> pending,invalidated;
    pending.reserve(endpoints.size());
    const auto enqueue=[&](int cell) {
        if (distance[cell]>=0 && cell!=goal && !queued[cell]) {
            pending.push_back(cell); queued[cell]=1;
        }
    };
    for (int cell:endpoints) enqueue(cell);
    while (!pending.empty()) {
        const int cell=pending.back();pending.pop_back();queued[cell]=0;
        if (distance[cell]<0) continue;
        bool supported=false;
        for_flow_neighbour(width,height,grid,cell,[&](int next,std::int32_t cost) {
            if (distance[next]>=0 && distance[next]+cost==distance[cell]) supported=true;
        });
        if (supported) continue;
        distance[cell]=-1;invalidated.push_back(cell);++work.invalidated;
        const int x=cell%width,z=cell/width;
        for (int dz=-1;dz<=1;++dz) for (int dx=-1;dx<=1;++dx) {
            if ((!dx&&!dz)||x+dx<0||x+dx>=width||z+dz<0||z+dz>=height) continue;
            enqueue((z+dz)*width+x+dx);
        }
    }

    PackedMinHeap4 frontier;
    if (distance[goal]!=0) {distance[goal]=0;frontier.emplace(0,goal);++work.relaxed;}
    const auto lower=[&](int cell) {
        if (grid[cell]||cell==goal) return;
        std::int32_t best=distance[cell];
        for_flow_neighbour(width,height,grid,cell,[&](int next,std::int32_t cost) {
            if (distance[next]>=0 && (best<0||distance[next]+cost<best)) best=distance[next]+cost;
        });
        if (best>=0 && (distance[cell]<0||best<distance[cell])) {
            distance[cell]=best;frontier.emplace(best,cell);++work.relaxed;
        }
    };
    for (int cell:invalidated) lower(cell);
    for (int cell:endpoints) lower(cell);
    while (!frontier.empty()) {
        const auto item=frontier.top();frontier.pop();
        const auto cost=item.first;const auto cell=item.second;
        if (cost!=distance[cell]) continue;
        for_flow_neighbour(width,height,grid,cell,[&](int next,std::int32_t edge_cost) {
            const std::int32_t candidate=cost+edge_cost;
            if (distance[next]<0||candidate<distance[next]) {
                distance[next]=candidate;frontier.emplace(candidate,next);++work.relaxed;
            }
        });
    }
    return work;
}
}
