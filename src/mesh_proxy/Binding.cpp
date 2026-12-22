#include "Proxy.h"
#include <algorithm>
#include <atomic>
#include <numeric>
#include <stdexcept>
#include <thread>

namespace mesh_proxy {
namespace {
struct Node {
    vec3 lo,hi;
    int begin,end,left=-1,right=-1;
};

class Tree {
    const Mesh& mesh;
    std::vector<unsigned> order;
    std::vector<Node> nodes;

    int build(int begin,int end) {
        int id = int(nodes.size());
        Node node{vec3(1e30f),vec3(-1e30f),begin,end};
        for (int i=begin;i<end;++i) {
            uvec3 f=mesh.faces[order[i]];
            for (int j=0;j<3;++j) {
                vec3 p=mesh.vertices[f[j]];
                node.lo=glm::min(node.lo,p);
                node.hi=glm::max(node.hi,p);
            }
        }
        nodes.push_back(node);
        if (end-begin>6) {
            vec3 d=node.hi-node.lo;
            int axis=d.x>d.y?0:1;
            if (d.z>d[axis]) axis=2;
            auto centroid = [&](unsigned t) {
                uvec3 f=mesh.faces[t];
                return mesh.vertices[f.x][axis]+mesh.vertices[f.y][axis]+mesh.vertices[f.z][axis];
            };
            int mid=(begin+end)/2;
            std::nth_element(order.begin()+begin,order.begin()+mid,order.begin()+end,
                             [&](unsigned a,unsigned b){return centroid(a)<centroid(b);});
            int left=build(begin,mid), right=build(mid,end);
            nodes[id].left=left;
            nodes[id].right=right;
        }
        return id;
    }

    void nearest(int id, vec3 p, Link* best) const {
        auto& node=nodes[id];
        if (node.left<0) {
            for (int i=node.begin;i<node.end;++i) {
                unsigned face=order[i];
                Triangle t=triangle(mesh.vertices.data(),mesh.faces[face]);
                float dist=norm2(at(t,closest(t,p))-p);
                if (dist>=best[neighbors-1].weight) continue;
                int k=neighbors-1;
                while (k>0 && dist<best[k-1].weight) {
                    best[k]=best[k-1];
                    --k;
                }
                best[k]={face,dist};
            }
            return;
        }
        auto distance=[&](int index) {
            return norm2(p-glm::clamp(p,nodes[index].lo,nodes[index].hi));
        };
        int a=node.left, b=node.right;
        float da=distance(a), db=distance(b);
        if (da>db) {std::swap(a,b); std::swap(da,db);}
        if (da<best[neighbors-1].weight) nearest(a,p,best);
        if (db<best[neighbors-1].weight) nearest(b,p,best);
    }

public:
    explicit Tree(const Mesh& m) : mesh(m),order(m.faces.size()) {
        if (order.empty()) throw std::invalid_argument("Cannot bind an empty proxy");
        std::iota(order.begin(),order.end(),0u);
        build(0,int(order.size()));
    }
    void link(const Splat& s, Binding& result) const {
        mat3 axes=basis(s.rotation);
        float r=contour(s);
        for (int i=0;i<4;++i) {
            auto& best=result.links[i];
            for (auto& link : best) link={0,1e35f};
            nearest(0,s.mean+controlOffset(s,axes,r,i),best);
            float total=0;
            for (auto& link : best) {
                link.weight=link.weight==1e35f?0:1/std::max(std::sqrt(link.weight),mesh.span*1e-7f);
                total+=link.weight;
            }
            for (auto& link : best) link.weight/=total;
        }
    }
};
} // namespace

std::vector<Binding> bindControls(const std::vector<Splat>& input, const Mesh& mesh) {
    Tree tree(mesh);
    std::vector<Binding> result(input.size());
    std::atomic<size_t> next{0};
    {
        std::vector<std::jthread> threads;
        unsigned count = std::clamp(std::thread::hardware_concurrency(),1u,16u);
        for (unsigned i=0;i<count && i*512<input.size();++i) threads.emplace_back([&] {
            for (;;) {
                size_t start=next.fetch_add(512);
                if (start>=input.size()) return;
                for (size_t j=start;j<std::min(start+512,input.size());++j) tree.link(input[j],result[j]);
            }
        });
    }
    return result;
}
} // namespace mesh_proxy
