#pragma once
#include "recognition_words.hpp"

namespace okuread::prototype {
// Build a sampling proposal only. Never concatenate the initial readings
// of separate boxes into a word. The recognizer must read the full strip.
struct StackFragments {
    gpu::Quad frame{};
    std::vector<size_t> parts;
    std::string witnesses;

    bool confirms(std::string_view text) const {
        if(text.size()!=witnesses.size())return false;
        size_t matches{};
        for(size_t k=0;k<text.size();++k)if(witnesses[k]) {
            if(witnesses[k]!=text[k])return false;
            ++matches;
        }
        return matches*2>=text.size();
    }
};

inline std::vector<StackFragments> fragmented_stacks(std::span<const gpu::Quad> crops,
                                                    std::span<const std::vector<Word>> words) {
    if(crops.size()!=words.size() || crops.size()<3)return {};
    struct Part {
        size_t index;
        float x,top,bottom,width;
        int cells;
        float pitch() const {return (bottom-top)/cells;}
    };
    // Bound column matching independently of the number of words on a page.
    std::vector<Part> pieces;
    for(size_t i=0;i<crops.size();++i) {
        const auto& q=crops[i];
        if(!gpu::WholeWindow(q) || q.ribbon.valid || q.ribbon.unsupported || words[i].empty() || words[i].size()>2)continue;
        float l=q.xy[0],r=l,t=q.xy[1],b=t;
        for(int j=2;j<8;j+=2) {
            l=std::min(l,q.xy[j]);r=std::max(r,q.xy[j]);
            t=std::min(t,q.xy[j+1]);b=std::max(b,q.xy[j+1]);
        }
        const int cells=static_cast<int>(words[i].size());
        const auto pitch=(b-t)/cells;
        if(pitch<14 || r-l<.48F*pitch || r-l>1.45F*pitch ||
           std::any_of(words[i].begin(),words[i].end(),[](const Word& w) {
               return w.text.empty() || (w.text.size()>1 && w.confidence>=.9F);
           }))continue;
        if(pieces.size()==256)return {};
        pieces.push_back({i,(l+r)*.5F,t,b,r-l,cells});
    }
    std::sort(pieces.begin(),pieces.end(),[](auto a,auto b){return a.top<b.top;});
    std::vector<bool> used(pieces.size());
    std::vector<StackFragments> result;
    for(size_t j=0;j<pieces.size() && result.size()<8;++j) {
        if(used[j])continue;
        const auto& first=pieces[j];
        std::vector<size_t> chain{j};
        float l=first.x-first.width*.5F,r=first.x+first.width*.5F;
        int cells=first.cells;
        for(size_t k=j+1;k<pieces.size();++k) {
            const auto& next=pieces[k];
            const auto gap=next.top-pieces[chain.back()].bottom;
            if(gap>first.pitch()*.7F)break;
            if(used[k] || std::abs(next.x-first.x)>first.pitch()*.25F ||
               gap<-.2F*first.pitch() || next.pitch()<first.pitch()*.7F || next.pitch()>first.pitch()*1.4F)continue;
            chain.push_back(k);
            l=std::min(l,next.x-next.width*.5F);
            r=std::max(r,next.x+next.width*.5F);
            cells+=next.cells;
        }
        if(chain.size()<3)continue;
        for(auto k:chain)used[k]=true;
        if(cells>trial_policy::maximum_cells)continue;
        const auto bottom=pieces[chain.back()].bottom;
        const auto pitch=(bottom-first.top)/cells;
        if(pitch>1.65F*first.pitch())continue;
        StackFragments group;
        group.frame={{r,first.top,r,bottom,l,bottom,l,first.top}};
        group.frame.validWidth=32*cells;
        gpu::SetStackCells(group.frame,cells);
        int offset{};
        bool aligned=true;
        int row_peers{};
        bool same_start=false,same_end=false;
        for(auto k:chain) {
            const auto& p=pieces[k];
            const float centre=(p.top+p.bottom)*.5F;
            if(std::abs(centre-first.top-(offset+p.cells*.5F)*pitch)>.24F*pitch)aligned=false;
            // A nearby peer on the same baseline suggests a tile grid.
            for(const auto& other:pieces) {
                if(other.index!=p.index && std::abs(other.x-p.x)<3*pitch &&
                   std::abs((other.top+other.bottom)*.5F-centre)<.32F*pitch)aligned=false;
            }
            // Table columns can be far apart. A parallel series of cells
            // sharing this pitch and baseline is enough to veto a join.
            if(std::any_of(pieces.begin(),pieces.end(),[&](const Part& peer) {
                if(peer.index==p.index || std::abs(peer.x-p.x)<=pitch ||
                   std::abs((peer.top+peer.bottom)*.5F-centre)>=.18F*pitch ||
                   std::abs(peer.pitch()-p.pitch())>=.25F*pitch)return false;
                if(k!=chain.front() && k!=chain.back())return true;
                // A taller adjacent sign may share the middle rows. Check
                // for continuation above or below the proposed endpoints.
                const float beyond=centre+(k==chain.front()?-pitch:pitch);
                return std::none_of(pieces.begin(),pieces.end(),[&](const Part& more) {
                    return std::abs(more.x-peer.x)<.25F*pitch &&
                           std::abs((more.top+more.bottom)*.5F-beyond)<.25F*pitch;
                });
            })) {
                ++row_peers;
                if(k==chain.front())same_start=true;
                if(k==chain.back())same_end=true;
            }
            group.parts.push_back(p.index);
            const auto& q=crops[p.index];
            for(int n=0;n<p.cells;++n) {
                const auto& w=words[p.index][q.xy[3]<q.xy[1]?p.cells-1-n:n];
                if(w.confidence>=trial_policy::stack_witness && !capital_letters(w.text))aligned=false;
                group.witnesses+=w.confidence>=trial_policy::stack_witness?w.text.front():'\0';
            }
            offset+=p.cells;
        }
        if(aligned && !(row_peers>=3 && same_start && same_end))result.push_back(std::move(group));
    }
    return result;
}
}
