#include "recognition_words.hpp"
#include "detection_merge.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>
#include <limits>

namespace {
using namespace okuread::prototype;
int failures{}, assertions{};
void check(bool value, const char* name) {
    ++assertions;
    if (!value) { ++failures; std::fprintf(stderr,"FAIL %s\n",name); }
}
gpu::Quad quad() {
    gpu::Quad q{};
    const float points[]{10,20,410,30,410,70,10,60};
    std::copy(std::begin(points),std::end(points),q.xy);
    return q;
}
bool same(const std::vector<Word>& a,const std::vector<Word>& b) {
    if(a.size()!=b.size())return false;
    for(size_t i=0;i<a.size();++i) {
        const auto& x=a[i];const auto& y=b[i];
        if(x.text!=y.text || x.confidence!=y.confidence || x.quad!=y.quad || x.search_quad!=y.search_quad ||
           x.line!=y.line || x.needs_verification!=y.needs_verification || x.geometry_valid!=y.geometry_valid ||
           x.from_curve!=y.from_curve || x.curve_error!=y.curve_error ||
           x.independently_qualified_rectangle!=y.independently_qualified_rectangle)return false;
    }
    return true;
}
// Packed recognizer planning: every crop exactly once, in order, inside one
// row with its unchanged columns, 8-pixel offsets and at least `gap` blank
// columns to the next crop; bounded rows/slots; partial final calls.
void packing_plan_contract() {
    const auto valid=[](const std::vector<RecognizerCall>& calls,const std::vector<int>& widths,size_t first,size_t last,int gap,int max_rows) {
        size_t next=first;bool ok=true;
        for(const auto& call:calls) {
            ok=ok && call.packed && call.first==next && call.count>=1 && call.layout.rows>=1 && call.layout.rows<=max_rows &&
                call.layout.slots==static_cast<int>(call.count) && call.count<=static_cast<size_t>(gpu::pack_capacity) && call.layout.rowFirst[0]==0 &&
                call.layout.rowFirst[call.layout.rows]==call.layout.slots;
            std::vector<int> seen(call.count);
            for(int r=0;r<call.layout.rows && ok;++r) {
                ok=call.layout.rowFirst[r+1]>call.layout.rowFirst[r];int end=-gap;
                for(int k=call.layout.rowFirst[r];k<call.layout.rowFirst[r+1] && ok;++k) {
                    const auto& s=call.layout.slot[k];const size_t crop=static_cast<size_t>(s.crop);
                    ok=s.row==r && crop>=call.first && crop<call.first+call.count && s.offset%8==0 && s.offset>=end+gap &&
                        s.width==std::clamp(widths[crop],1,1024) && s.offset+s.width<=1024 && call.slot_of[crop-call.first]==k;
                    if(ok)++seen[crop-call.first];
                    end=s.offset+(s.width+7)/8*8;
                }
            }
            ok=ok && std::all_of(seen.begin(),seen.end(),[](int n){return n==1;});
            next+=call.count;
        }
        return ok && next==last;
    };
    std::vector<int> widths;
    for(int i=0;i<200;++i)widths.push_back(1+(i*97)%700);
    widths.push_back(5000);widths.push_back(1024);widths.push_back(1017);
    for(const int gap:{0,16,32,64}) {
        const auto calls=plan_recognizer_calls(widths,3,widths.size(),true,gap);
        check(valid(calls,widths,3,widths.size(),gap,8),"packed plan covers every crop once in order with valid row geometry");
        check(calls.size()<widths.size()/8,"packing reduces recognizer calls for short crops");
    }
    const auto r4=plan_recognizer_calls(widths,0,widths.size(),true,32,4);
    // Row bounds: at most two crops, at most 600 crop columns after the first.
    const auto bounded=plan_recognizer_calls(widths,0,widths.size(),true,32,8,1024,2,600);
    bool within=valid(bounded,widths,0,widths.size(),32,8);
    for(const auto& call:bounded)for(int r=0;r<call.layout.rows;++r){
        const int n=call.layout.rowFirst[r+1]-call.layout.rowFirst[r];int columns=0;
        for(int k=call.layout.rowFirst[r];k<call.layout.rowFirst[r+1];++k)columns+=call.layout.slot[k].width;
        within=within && n<=2 && (n==1 || columns<=600);
    }
    check(within,"packed rows honour crop-count and column bounds");
    check(valid(r4,widths,0,widths.size(),32,4),"packed retry plan honours a four-row bound");
    // Full-width crops each need a row: nine give one full call and one N=1 tail.
    const std::vector<int> wide(9,1024);const auto tail=plan_recognizer_calls(wide,0,9,true,32);
    check(tail.size()==2 && tail[0].layout.rows==8 && tail[1].layout.rows==1 && tail[1].first==8,"partial final packed call binds only its used rows");
    // Tiny crops reach the per-call slot capacity before the row bound.
    const std::vector<int> tiny(300,1);const auto capped=plan_recognizer_calls(tiny,0,300,true,32);
    check(valid(capped,tiny,0,300,32,8) && capped[0].count==static_cast<size_t>(gpu::pack_capacity),"packed calls respect the slot capacity");
    // The unpacked control keeps one crop per row in chunks of the batch bound.
    const auto control=plan_recognizer_calls(widths,0,20,false,0);
    bool chunks=control.size()==3;for(size_t c=0;c<control.size() && chunks;++c)chunks=!control[c].packed && control[c].first==c*8 && control[c].rows()==static_cast<int>(control[c].count) && control[c].count==(c<2?8u:4u);
    check(chunks,"unpacked control keeps eight-crop rows");
    std::array<gpu::Token,256> tokens{};const std::vector<int> pair{100,100};const auto two=plan_recognizer_calls(pair,0,2,true,32);
    check(two.size()==1 && two[0].layout.rows==1 && two[0].layout.slot[1].offset==136 && call_tokens(two[0],1,tokens.data(),128)==tokens.data()+17 &&
        call_tokens(two[0],0,tokens.data(),128)==tokens.data() && call_tokens(control[0],3,tokens.data(),128)==tokens.data()+3*128,"packed token prefix starts at the slot's first timestep");
    for(const int gap:{-8,4,1032}){bool refused=false;try{(void)plan_recognizer_calls(widths,0,4,true,gap);}catch(const std::invalid_argument&){refused=true;}check(refused,"invalid pack gap is refused");}
    bool refused=false;try{(void)plan_recognizer_calls(widths,5,4,true,32);}catch(const std::invalid_argument&){refused=true;}check(refused,"inverted crop range is refused");
}
}

int main() {
    // Supplied table: one tile clips 81 to a tilted 8, while an interior
    // observation reads the complete number. Neither fragment nor complete
    // word depends on detection order; all words are already recognized.
    gpu::Quad clipped_number{},complete_number{};
    const float clipped_points[]{1607.60388F,762.40497F,1608.F,797.96008F,1580.54456F,804.37708F,1573.7959F,768.82196F};
    const float complete_points[]{1577.55347F,765.62195F,1618.7572F,767.20233F,1617.42297F,801.99219F,1576.21924F,800.41187F};
    std::copy(std::begin(clipped_points),std::end(clipped_points),clipped_number.xy);
    std::copy(std::begin(complete_points),std::end(complete_points),complete_number.xy);
    Word fragment,whole;fragment.text="8";whole.text="81";fragment.confidence=.999825F;whole.confidence=.999997F;
    fragment.quad={1607.802F,780.1825F,1607.91516F,790.34113F,1579.09839F,796.75812F,1577.17017F,786.59949F};
    whole.quad={1585.27917F,765.91827F,1611.03149F,766.90601F,1609.69727F,801.69586F,1583.94495F,800.70819F};
    check(clipped_fragment_of_word(fragment,clipped_number,true,whole,complete_number,false),"clipped digit duplicate yields to its independently read complete number");
    check(!clipped_fragment_of_word(fragment,clipped_number,false,whole,complete_number,false),"ordinary isolated digits are never removed without actual clipping provenance");
    check(!clipped_fragment_of_word(fragment,clipped_number,true,whole,complete_number,true),"another tile-edge observation is not a complete-word authority");
    check(!clipped_fragment_of_word(whole,complete_number,true,fragment,clipped_number,false),"a partial reading never supersedes its complete word");
    auto punctuated=whole;punctuated.text="(81%)";
    check(clipped_fragment_of_word(fragment,clipped_number,true,punctuated,complete_number,false),"ordinary printed punctuation does not invalidate a complete-number authority");
    for(unsigned kind=0;kind<17;++kind) {
        auto f=fragment,w=whole;auto fc=clipped_number,wc=complete_number;
        switch(kind) {
        case 0:f.text="9";break;
        case 1:f.text="123";w.text="1234";break;
        case 2:f.text="_";w.text="x_y";break;
        case 3:w.confidence=.79F;break;
        case 4:f.confidence=.79F;break;
        case 5:w.needs_verification=true;break;
        case 6:f.from_curve=true;break;
        case 7:wc.ribbon.unsupported=true;break;
        case 8:for(unsigned k=0;k<4;++k)f.quad[2*k]+=100;break;
        case 9:for(unsigned k=0;k<4;++k)fc.xy[2*k+1]+=100;break;
        case 10:w.quad={};break;
        case 11:w.confidence=std::numeric_limits<float>::quiet_NaN();break;
        case 12:fc.xy[0]=std::numeric_limits<float>::infinity();break;
        case 13:w.text="x|81";break;
        case 14:w.text="x`81";break;
        case 15:w.text="C:\\81";break;
        default:w.text="x\xE2\x80\x8B" "81";break;
        }
        check(!clipped_fragment_of_word(f,fc,true,w,wc,false),"unrelated, weak, malformed, moved or curved text is not suppressed");
    }
    // Numeric reproduction: a noisy short fragment at a tile edge precedes a
    // long heading on the same baseline. Check both detection arrival orders.
    gpu::Quad seam{},continuation{};
    const float left[]{1238.44592F,1010.58502F,1296.F,1017.32904F,1296.F,1076.87158F,1232.39111F,1070.12756F};
    const float right[]{1272.08398F,1014.63397F,2144.479F,1023.38855F,2143.91919F,1079.16357F,1271.52429F,1070.40894F};
    std::copy(std::begin(left),std::end(left),seam.xy);std::copy(std::begin(right),std::end(right),continuation.xy);
    for(const bool reversed:{false,true}){
        const auto& a=reversed?continuation:seam;const auto& b=reversed?seam:continuation;
        check(compatible_detection_frames(a,true,b,true),"short angled seam joins using the complete continuation baseline");
        check(provisional_edge_fragment(a,true,b,true),"short clipped fragment has a dominant continuation");
        check(!provisional_edge_fragment(a,false,b,false),"interior detections keep their original corner geometry");
        const auto merged=union_continuation_frames(a,b),opposite=union_continuation_frames(b,a);
        const auto merged_height=std::hypot(merged.xy[6]-merged.xy[0],merged.xy[7]-merged.xy[1]);
        const auto old_height=std::max(std::hypot(a.xy[6]-a.xy[0],a.xy[7]-a.xy[1]),std::hypot(b.xy[6]-b.xy[0],b.xy[7]-b.xy[1]));
        check(merged_height<=old_height+1,"seam fragment tilt does not inflate the recognition band");
        check(std::hypot(merged.xy[2]-merged.xy[0],merged.xy[3]-merged.xy[1])>900,"seam union retains the first heading glyphs");
        for(unsigned k=0;k<8;++k)check(std::abs(merged.xy[k]-opposite.xy[k])<.001F,"seam union is independent of fragment arrival order");
        auto other=b;for(unsigned k=0;k<4;++k)other.xy[k*2+1]+=80;
        check(!compatible_detection_frames(a,true,other,true),"adjacent heading rows do not join");
        check(!compatible_detection_frames(a,false,b,false),"non-edge fragments are not forced together");
        other=b;other.ribbon.unsupported=true;
        check(!compatible_detection_frames(a,true,other,true),"unsupported curve never becomes a flat continuation");
    }
    // Actual caption seam: these comparable halves have useful geometry.
    // Re-framing the left half joined words and distorted the final glyph.
    gpu::Quad caption_left{},caption_right{};
    const float caption_a[]{78.49461F,94.17608F,320.F,95.58668F,320.F,140.13165F,78.23582F,138.72105F};
    const float caption_b[]{284.F,96.411F,548.21753F,94.57438F,548.51514F,137.70656F,284.F,139.54318F};
    std::copy(std::begin(caption_a),std::end(caption_a),caption_left.xy);std::copy(std::begin(caption_b),std::end(caption_b),caption_right.xy);
    check(!provisional_edge_fragment(caption_left,true,caption_right,true) && !provisional_edge_fragment(caption_right,true,caption_left,true),"comparable stylized tile halves retain their source corners");
    {
        // Owner screenshot 2026-12-03, a 110 px meme caption across three
        // scale-2 tiles (seams at x=302..336 and 604..638): the cut first and
        // last letters came back turned by about 50 degrees, a short caption's
        // seam slivers by 90 degrees. Detector numbers, source pixels.
        const auto make=[](std::array<float,8> p){gpu::Quad q{};std::copy(p.begin(),p.end(),q.xy);q.score=.9F;return q;};
        const auto middle=make({302.F,788.71301F,638.F,787.92224F,638.F,899.85907F,302.F,900.6499F});
        const auto first=make({269.29187F,746.07501F,336.F,830.73779F,305.36032F,938.3175F,190.20129F,853.65466F});
        const auto last=make({618.24054F,747.89722F,753.47656F,812.63757F,691.276F,942.56812F,604.F,877.82782F});
        const auto short_line=make({302.F,214.52858F,638.F,216.61465F,638.F,332.97458F,302.F,330.88849F});
        const auto sliver_left=make({272.68069F,325.27722F,272.75327F,218.17496F,336.F,218.22142F,336.F,325.3237F});
        const auto sliver_right=make({604.F,328.26718F,604.F,216.67757F,670.27515F,218.05676F,668.10547F,329.64639F});
        check(!compatible_detection_frames(middle,true,first,true) && !compatible_detection_frames(middle,true,last,true),"turned caption seam letters fail the angle rule");
        check(seam_piece_continues_line(middle,true,first,true) && seam_piece_continues_line(middle,true,last,true),"turned caption seam letters continue the middle of the caption");
        check(seam_piece_continues_line(short_line,true,sliver_left,true) && seam_piece_continues_line(short_line,true,sliver_right,true),"upright seam slivers continue the caption");
        check(!seam_piece_continues_line(first,true,middle,true) && !seam_piece_continues_line(last,true,middle,true),"a seam letter is never the line");
        check(!seam_piece_continues_line(middle,false,first,true) && !seam_piece_continues_line(middle,true,first,false),"only seam observations join this way");
        const auto band=[](const gpu::Quad& q){return std::hypot(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]);};
        const auto left_x=[](const gpu::Quad& q){return std::min({q.xy[0],q.xy[2],q.xy[4],q.xy[6]});};
        const auto right_x=[](const gpu::Quad& q){return std::max({q.xy[0],q.xy[2],q.xy[4],q.xy[6]});};
        const auto joined=union_seam_piece(union_seam_piece(middle,first),last),reversed=union_seam_piece(union_seam_piece(middle,last),first);
        check(std::abs(band(joined)-band(middle))<1,"the caption band keeps its height");
        check(left_x(joined)>210 && left_x(joined)<250 && right_x(joined)>705 && right_x(joined)<740,"the caption reaches its first and last letters but not the turned corners");
        for(unsigned k=0;k<8;++k)check(std::abs(joined.xy[k]-reversed.xy[k])<.01F,"seam pieces join in either order");
        check(seam_piece_continues_line(union_seam_piece(middle,first),true,last,true),"the joined caption still takes its other seam letter");
        const auto shifted=[&](gpu::Quad q,float dx,float dy){for(unsigned k=0;k<4;++k){q.xy[2*k]+=dx;q.xy[2*k+1]+=dy;}return q;};
        check(!seam_piece_continues_line(middle,true,shifted(first,0,110),true),"a letter on the next row does not join");
        check(!seam_piece_continues_line(middle,true,shifted(first,0,-45),true),"a letter half a row off does not join");
        check(!seam_piece_continues_line(middle,true,shifted(first,-120,0),true),"a letter beyond a gap does not join");
        check(!seam_piece_continues_line(middle,true,shifted(first,150,0),true),"a mark inside the line is not a seam continuation");
        auto small_line=middle,small_piece=first;
        for(unsigned k=0;k<8;++k){small_line.xy[k]*=.2F;small_piece.xy[k]*=.2F;}
        check(!seam_piece_continues_line(small_line,true,small_piece,true),"text under 24 px keeps the existing seam rules");
        // A whole tilted word at the seam is a separate reading, not a piece.
        const auto tilted_word=make({30.F,760.F,322.F,838.F,296.F,935.F,4.F,857.F});
        check(!seam_piece_continues_line(middle,true,tilted_word,true),"a long tilted neighbour does not join");
        const auto heading=make({1698.1F,126.9F,2142.1F,119.5F,2143.8F,217.0F,1699.8F,224.5F});
        const auto aligned=make({2120.F,128.1F,2316.7F,128.4F,2316.6F,175.3F,2120.F,175.0F});
        check(!seam_piece_continues_line(heading,true,aligned,true),"an aligned thumbnail label keeps the ordinary tile continuation");
        auto curved=first;curved.ribbon.unsupported=true;
        check(!seam_piece_continues_line(middle,true,curved,true),"an unsupported curve never joins");

        // The two halves of a generated chat message cross both cuts. Its
        // remaining edge bit let the independent reply extend the crop.
        const auto message=make({242.91589F,420.71219F,474.55838F,421.06183F,
                                 474.51102F,452.43317F,242.86855F,452.08353F});
        const auto reply=make({499.99487F,422.80606F,567.52228F,423.94153F,
                               567.03601F,452.85815F,499.50861F,451.72269F});
        const DetectionTileEnds chat_ends{352,384};
        const bool closed_gap=closed_tile_gap(message,chat_ends,reply);
        check(closed_gap,"both tile cuts are inside the message and the reply is separate");
        check(compatible_detection_frames(message,true,reply,false) && compatible_detection_frames(reply,false,message,true),
              "the old edge bit extends the chat message in either order");
        check(!compatible_detection_frames(message,true,reply,false,!closed_gap) &&
              !compatible_detection_frames(reply,false,message,true,!closed_gap),"a closed tile gap rejects the reply in either order");
        check(!closed_tile_gap(message,{352,480},reply),"an open end can still extend");
        const auto stitched=make({200,100,733,100,733,124,200,124});
        const auto later=make({745,100,850,100,850,124,745,124});
        check(closed_tile_gap(stitched,chat_ends,later) &&
              !closed_tile_gap(stitched,{352,736},later) &&
              compatible_detection_frames(stitched,true,later,false),
              "the next near edge keeps a three-tile continuation open");
        check(!closed_tile_gap(message,chat_ends,shifted(reply,-20,0)),"close glyphs can still join");
        check(!closed_tile_gap(message,chat_ends,shifted(reply,-40,0)),"overlapping frames can still join");
    }
    {
        // Seam council r1: large text cut by a tile seam is detected again,
        // whole, in a window. Generated numbers; 1920x1080 at scale 2 has its
        // horizontal seams at y=348..384 and 696..732.
        const auto box=[](float l,float t,float r,float b){gpu::Quad q{};const float p[]{l,t,r,t,r,b,l,b};std::copy(std::begin(p),std::end(p),q.xy);q.score=.9F;return q;};
        const auto turned=[](gpu::Quad q,float degrees,float cx,float cy){
            const float a=degrees*3.14159265F/180,c=std::cos(a),s=std::sin(a);
            for(unsigned k=0;k<4;++k){const float x=q.xy[2*k]-cx,y=q.xy[2*k+1]-cy;q.xy[2*k]=cx+x*c-y*s;q.xy[2*k+1]=cy+x*s+y*c;}
            return q;
        };
        // Which pieces ask for a window.
        check(seam_cut_needs_window(600,55,55,seam_cut_bottom) && seam_cut_needs_window(600,55,55,seam_cut_top|seam_cut_left),"a line cut along its length asks for a window");
        check(seam_cut_needs_window(55,600,55,seam_cut_right),"vertical text cut along its length asks for a window");
        check(!seam_cut_needs_window(34,46,34,seam_cut_right) && !seam_cut_needs_window(46,34,34,seam_cut_top),
              "a near-square cut does not establish the direction of a line");
        check(!seam_cut_needs_window(600,20,20,seam_cut_bottom),"text under 24 px is whole inside the tile overlap and asks for none");
        check(!seam_cut_needs_window(600,55,55,seam_cut_left|seam_cut_right),"body text cut across its length keeps the join rules");
        check(seam_cut_needs_window(600,100,100,seam_cut_left|seam_cut_right) && seam_cut_needs_window(100,600,100,seam_cut_top|seam_cut_bottom),"display text cut across its length asks for a window");
        check(seam_cut_along(600,55,seam_cut_bottom) && seam_cut_along(55,600,seam_cut_left) && !seam_cut_along(600,55,seam_cut_left|seam_cut_right) && !seam_cut_along(55,600,seam_cut_top) && !seam_cut_along(600,55,0),"a piece is cut along its length at a side its long edge lies on");
        check(!seam_cut_needs_window(600,100,100,0) && !seam_cut_needs_window(std::numeric_limits<float>::quiet_NaN(),100,100,seam_cut_top),"uncut or invalid pieces ask for none");
        // Where the windows go.
        const auto inside=[](const SeamWindow& w,int iw,int ih){
            return w.x>=0 && w.y>=0 && w.width>0 && w.height>0 && w.x+w.width<=iw && w.y+w.height<=ih && w.x%w.divisor==0 && w.y%w.divisor==0 &&
                w.columns()<=seam_window_side && w.rows()<=seam_window_side;};
        const std::vector<SeamCut> halves{{600,310,1100,384,74},{600,348,1100,420,72}};
        auto windows=seam_windows(halves,1920,1080);
        check(windows.size()==1 && windows[0].divisor==1 && inside(windows[0],1920,1080),"the two halves of a cut caption share one window at full size");
        check(windows.size()==1 && windows[0].x<=600-48 && windows[0].y<=310-48 && windows[0].x+windows[0].width>=1100+48 && windows[0].y+windows[0].height>=420+48,"the window leaves the detector room around the line");
        check(windows.size()==1 && windows[0].columns()%32==0 && windows[0].rows()%32==0 && windows[0].rows()<=256,"the window fills whole detector cells and stays near the line");
        windows=seam_windows(std::vector<SeamCut>{{400,310,1500,384,74},{400,348,1500,420,72}},1920,1080);
        check(windows.size()==1 && windows[0].divisor==2 && inside(windows[0],1920,1080),"a line too wide for one tensor is read at half size");
        windows=seam_windows(std::vector<SeamCut>{{300,200,1200,384,184},{300,348,1200,560,212}},1920,1080);
        check(windows.size()==1 && windows[0].divisor==2,"text up to 256 px thick is read at half size");
        // A line cut only across its length is read at full size or not at all.
        windows=seam_windows(std::vector<SeamCut>{{600,300,860,400,100,false},{840,300,1100,400,100,false}},1920,1080);
        check(windows.size()==1 && windows[0].divisor==1,"a caption cut across its length gets a window at full size");
        check(seam_windows(std::vector<SeamCut>{{300,200,800,400,200,false},{760,200,1200,400,200,false}},1920,1080).empty(),"a title over 128 px cut only across its length gets none");
        check(seam_windows(std::vector<SeamCut>{{100,300,1000,400,100,false},{960,300,1800,400,100,false}},1920,1080).empty(),"a line cut only across its length and too long for full size gets none");
        windows=seam_windows(std::vector<SeamCut>{{300,200,800,400,200,false},{760,200,1200,384,184,true}},1920,1080);
        check(windows.size()==1 && windows[0].divisor==2,"one piece cut along its length is enough for a smaller scale");
        // The pipeline reads a window in the tile pass's own tensor (832x768 on this screen).
        windows=seam_windows(halves,1920,1080,832,768);
        check(windows.size()==1 && windows[0].divisor==1 && windows[0].columns()<=832 && windows[0].rows()<=768,"a caption fits the tile tensor at full size");
        windows=seam_windows(halves,1920,1080,416,384);
        check(windows.size()==1 && windows[0].divisor==2 && windows[0].columns()<=416 && windows[0].rows()<=384,"a window never exceeds the tensor it is read in");
        windows=seam_windows(halves,1920,1080,96,96);
        check(windows.size()==1 && windows[0].divisor==1 && windows[0].columns()>96 && windows[0].columns()<=seam_window_side,"a line too long for the tile tensor is planned for a tensor of its own");
        check(seam_windows(halves,1920,1080,0,0).empty(),"without a tile tensor nothing is planned");
        windows=seam_windows(std::vector<SeamCut>{{40,900,3800,1040,140},{40,1000,3800,1150,150}},3840,2160,928,896);
        check(windows.size()==1 && windows[0].divisor==4 && windows[0].columns()>928 && windows[0].columns()<=seam_window_side,"a line as wide as a 4K screen keeps a tensor of its own");
        // Packing: the windows of one read share detector tensors.
        const auto window=[](int x,int y,int width,int height,int divisor){SeamWindow w;w.x=x;w.y=y;w.width=width;w.height=height;w.divisor=divisor;return w;};
        const auto packed=[](std::span<const SeamWindow> list,const std::vector<SeamSheet>& sheets,int columns,int rows) {
            std::vector<int> seen(list.size());
            for(const auto& sheet:sheets) {
                if(sheet.columns%32 || sheet.rows%32 || sheet.columns<32 || sheet.rows<32 || sheet.columns>seam_window_side || sheet.rows>seam_window_side || sheet.places.empty())return false;
                if(sheet.places.size()>1 && (sheet.columns!=columns || sheet.rows!=rows))return false;
                for(size_t i=0;i<sheet.places.size();++i) {
                    const auto& a=sheet.places[i];
                    if(a.window<0 || static_cast<size_t>(a.window)>=list.size())return false;
                    const auto& wa=list[static_cast<size_t>(a.window)];++seen[static_cast<size_t>(a.window)];
                    if(a.x<0 || a.y<0 || a.x%32 || a.y%32 || a.x+wa.columns()>sheet.columns || a.y+wa.rows()>sheet.rows)return false;
                    for(size_t j=0;j<i;++j) {
                        const auto& b=sheet.places[j];const auto& wb=list[static_cast<size_t>(b.window)];
                        // A white gutter separates any two windows of a tensor.
                        if(!(a.x>=b.x+wb.columns()+seam_sheet_gutter || b.x>=a.x+wa.columns()+seam_sheet_gutter ||
                             a.y>=b.y+wb.rows()+seam_sheet_gutter || b.y>=a.y+wa.rows()+seam_sheet_gutter))return false;
                    }
                }
            }
            return std::all_of(seen.begin(),seen.end(),[](int n){return n==1;});
        };
        // Four caption windows of a 1920x1080 page (H-dark-48 of the sweep) fit one 832x768 tile tensor.
        const std::vector<SeamWindow> captions{window(1214,637,416,192,1),window(273,625,448,192,1),window(1215,268,416,192,1),window(304,257,384,192,1)};
        auto sheets=seam_sheets(captions,832,768);
        check(sheets.size()==1 && sheets[0].places.size()==4 && packed(captions,sheets,832,768),"four caption windows share one detector tensor");
        sheets=seam_sheets(captions,832,768,false);
        check(sheets.size()==4 && packed(captions,sheets,832,768),"measurement switch: every window alone");
        // The six windows of a game frame (three scales) share one 864x768 tensor.
        const std::vector<SeamWindow> frame_windows{window(656,436,768,640,4),window(1424,580,576,448,2),window(1552,114,448,384,2),
            window(1076,50,576,448,2),window(0,0,1152,576,2),window(631,916,256,160,1)};
        sheets=seam_sheets(frame_windows,864,768);
        check(sheets.size()==1 && packed(frame_windows,sheets,864,768),"windows of different scales share one tensor");
        // Windows that do not fit together spill into a second tensor; nothing is dropped.
        const std::vector<SeamWindow> large{window(0,0,832,512,1),window(0,520,832,512,1),window(100,100,640,256,1)};
        sheets=seam_sheets(large,832,768);
        check(sheets.size()==3 && packed(large,sheets,832,768),"windows too large to share get further tensors");
        // A window larger than the tile tensor keeps its own shape, alone.
        const std::vector<SeamWindow> wide_windows{window(0,0,3840,2160,4),window(300,300,416,192,1),window(900,300,300,190,1)};
        sheets=seam_sheets(wide_windows,928,896);
        check(sheets.size()==2 && packed(wide_windows,sheets,928,896) &&
              std::any_of(sheets.begin(),sheets.end(),[](const SeamSheet& s){return s.columns==960 && s.rows==544 && s.places.size()==1 && s.places[0].window==0;}) &&
              std::any_of(sheets.begin(),sheets.end(),[](const SeamSheet& s){return s.columns==928 && s.rows==896 && s.places.size()==2;}),"a window larger than the tile tensor has a tensor of its own");
        check(seam_sheets(std::vector<SeamWindow>{},832,768).empty() && seam_sheets(std::vector<SeamWindow>{window(0,0,0,0,1),window(0,0,4000,100,1)},832,768).empty(),"no window, an empty one and one beyond any tensor give no detector call");
        std::vector<SeamWindow> eight;for(int i=0;i<seam_window_limit;++i)eight.push_back(window(0,i*200,800,160,1));
        sheets=seam_sheets(eight,832,768);
        check(sheets.size()==2 && packed(eight,sheets,832,768),"eight full-width windows need two tensors");
        windows=seam_windows(std::vector<SeamCut>{{300,84,1500,384,300},{300,348,1500,700,352}},1920,1080);
        check(windows.size()==1 && windows[0].divisor==4 && inside(windows[0],1920,1080),"thicker text is read at quarter size");
        windows=seam_windows(std::vector<SeamCut>{{100,330,500,384,54},{100,348,500,400,52},{900,650,1500,732,82},{900,696,1500,790,94}},1920,1080);
        check(windows.size()==2 && windows[0].top==650 && windows[1].top==330,"separate lines get separate windows, the thickest first");
        windows=seam_windows(std::vector<SeamCut>{{0,0,300,60,60},{1300,720,1366,768,48}},1366,768);
        check(windows.size()==2 && inside(windows[0],1366,768) && inside(windows[1],1366,768),"windows at the screen's corners stay inside it");
        windows=seam_windows(std::vector<SeamCut>{{100,2000,6100,2100,100}},7680,4320);
        check(windows.empty(),"a line that fits no tensor keeps its pieces");
        windows=seam_windows(std::vector<SeamCut>{{10,10,20,14,4},{50,50,40,90,30},{std::numeric_limits<float>::quiet_NaN(),0,100,100,50}},1920,1080);
        check(windows.empty() && seam_windows(halves,0,1080).empty() && seam_windows({},1920,1080).empty(),"invalid pieces and screens plan nothing");
        std::vector<SeamCut> many;for(int i=0;i<12;++i)many.push_back({100.F,200.F*i+100,400.F,200.F*i+160,60.F});
        windows=seam_windows(many,1920,2560);
        check(windows.size()==static_cast<size_t>(seam_window_limit),"one read plans a bounded number of windows");
        // Which window detections are used, and what they replace.
        const auto line_whole=box(600,300,1100,400),top_half=box(602,302,1098,384),bottom_half=box(601,348,1099,399);
        const std::vector<gpu::Quad> only_whole{line_whole};
        // A piece with the tile sides that cut it.
        const auto cut=[](const gpu::Quad& q,unsigned sides){return SeamPiece{q,static_cast<unsigned char>(sides)};};
        constexpr unsigned cut_b=seam_cut_bottom,cut_t=seam_cut_top,cut_l=seam_cut_left,cut_r=seam_cut_right;
        const std::vector<SeamPiece> two_halves{cut(top_half,cut_b),cut(bottom_half,cut_t)};
        check(seam_window_agrees(line_whole,two_halves),"the whole line agrees with its two halves");
        check(seam_piece_fits(line_whole,top_half,cut_b) && seam_piece_fits(line_whole,bottom_half,cut_t) && seam_piece_fits(line_whole,box(700,301,900,399),0),"a half cut where it stops short and a piece spanning the band fit");
        check(!seam_piece_fits(line_whole,top_half,0) && !seam_piece_fits(line_whole,top_half,cut_t|cut_l|cut_r) && !seam_piece_fits(line_whole,bottom_half,cut_b) && !seam_piece_fits(line_whole,box(700,330,900,370),cut_t),"a thinner piece not cut where it stops short does not");
        check(!seam_window_agrees(line_whole,std::vector<SeamPiece>{cut(top_half,cut_l|cut_r),cut(bottom_half,cut_t)}) && !seam_window_agrees(line_whole,std::vector<SeamPiece>{cut(top_half,cut_b),cut(bottom_half,cut_l)}),"a thinner piece cut only across its length is another line");
        check(seam_window_agrees(line_whole,two_halves,{},1) && seam_window_agrees(box(600,300,1100,348),std::vector<SeamPiece>{cut(box(600,300,1100,340),cut_b),cut(box(600,310,1100,348),cut_t)},{},2) &&
              !seam_window_agrees(box(600,300,1100,347),std::vector<SeamPiece>{cut(box(600,300,1100,340),cut_b),cut(box(600,310,1100,347),cut_t)},{},2) && !seam_window_agrees(line_whole,two_halves,{},8) && !seam_window_agrees(line_whole,two_halves,{},0),
              "a detection under 24 detector pixels thick is refused");
        // Sweep case H-dark-200: part of one letter at a seam across the line. A speck neither refuses the line nor counts for it, and goes with it.
        const auto speck=box(1040,330,1070,380);
        check(seam_piece_speck(line_whole,speck) && !seam_piece_fits(line_whole,speck,cut_l) && !seam_piece_speck(line_whole,top_half),"a speck is shorter along the line than the band is thick");
        check(seam_window_agrees(line_whole,std::vector<SeamPiece>{cut(top_half,cut_b),cut(bottom_half,cut_t),cut(speck,cut_l)}) && !seam_window_agrees(line_whole,std::vector<SeamPiece>{cut(speck,cut_l|cut_b)}),"a speck neither refuses a line nor is evidence for one");
        check(seam_window_replaced(speck,cut_l,only_whole) && !seam_window_replaced(box(1080,330,1130,380),cut_l,only_whole) && !seam_window_replaced(box(650,330,1050,370),cut_l,only_whole) && !seam_window_replaced(speck,0,only_whole),
              "a cut speck inside the line goes with it; one that sticks out, a longer misfit and a whole dot stay");
        // A detection needs a piece that asked for the window.
        const std::vector<SeamPiece> across{cut(box(600,300,860,400),cut_r),cut(box(840,300,1100,400),cut_l)};
        check(seam_window_agrees(line_whole,across) && !seam_window_agrees(line_whole,across,{},2) &&
              seam_window_agrees(line_whole,std::vector<SeamPiece>{cut(box(600,300,860,400),cut_r),cut(box(840,300,1100,400),cut_l|cut_b)},{},2),"a line cut only across its length is re-framed at full size only");
        const auto horizontal_with_stub=std::vector<SeamPiece>{cut(box(600,300,900,400),cut_r),
            cut(box(900,300,1100,400),cut_l),cut(box(873,302,925,400),cut_l)};
        check(seam_window_agrees(line_whole,horizontal_with_stub) &&
              !seam_window_agrees(line_whole,horizontal_with_stub,{},2),
              "a sideways sliver cannot authorize a reduced-scale reframe of a horizontal line");
        check(!seam_window_agrees(box(600,300,1100,355),std::vector<SeamPiece>{cut(box(600,300,860,355),cut_r),cut(box(840,300,1100,355),cut_l)}),"body text cut across its length is left to the join rules");
        // Accuracy page caption_browser_frame: a band a third thinner than the stitched frame lost the word spaces.
        check(seam_window_agrees(box(600,305,1100,395),across) && seam_window_judge(box(600,315,1100,385),across).verdict==SeamVerdict::thickness &&
              seam_window_judge(box(600,285,1100,415),across).verdict==SeamVerdict::thickness,"a line cut only across its length keeps its band within a fifth");
        check(seam_window_agrees(box(600,315,1100,385),std::vector<SeamPiece>{cut(box(600,300,860,400),cut_r|cut_b),cut(box(840,300,1100,400),cut_l)}),"a piece cut along its length allows the wider band range");
        // Accuracy page tune-17: at quarter size a row of 27 px words and the row of 68 px words under it came back as one frame.
        const auto small_row=box(29,281,1293,309),large_row=box(845,314,2032,389),both_rows=box(14,287,2302,395);
        check(!seam_window_agrees(both_rows,std::vector<SeamPiece>{cut(small_row,cut_l|cut_r),cut(large_row,cut_l|cut_r|cut_t|cut_b)},{},4) &&
              !seam_window_agrees(both_rows,std::vector<SeamPiece>{cut(large_row,cut_l|cut_r|cut_t|cut_b)},std::vector<gpu::Quad>{small_row},4),"a smaller row above a cut row is never taken into its frame");
        check(seam_window_agrees(box(840,312,2040,392),std::vector<SeamPiece>{cut(large_row,cut_l|cut_r|cut_t|cut_b)},std::vector<gpu::Quad>{small_row},1),"the cut row alone still agrees");
        const auto label_window=box(200,300,900,440);
        const std::vector<SeamPiece> caption_halves{cut(box(200,300,900,384),cut_b),cut(box(200,348,900,424),cut_t)};
        check(seam_window_agrees(label_window,caption_halves) &&
              seam_window_judge(label_window,caption_halves,std::vector<gpu::Quad>{box(205,422,295,440)}).verdict==SeamVerdict::second_line,
              "an uncut short label vetoes a caption window that would absorb it");
        // The same page: a row whose words grow from 27 px to 43 px, framed 73 px thick at quarter size.
        check(!seam_window_agrees(box(18,715,2350,788),std::vector<SeamPiece>{cut(box(29,739,448,766),cut_l|cut_r),cut(box(1689,736,2343,779),cut_l|cut_r|cut_b)},{},1),"a row of growing words keeps its pieces");
        check(seam_window_replaced(top_half,cut_b,only_whole) && seam_window_replaced(bottom_half,cut_t,only_whole),"the whole line replaces its two halves");
        check(!seam_window_replaced(box(601,520,1099,600),cut_b,only_whole) && !seam_window_replaced(box(601,520,1099,600),0,only_whole),"a line elsewhere is left alone");
        const std::vector<gpu::Quad> turned_halves{turned(top_half,8,850,350),turned(bottom_half,8,850,350)},turned_whole{turned(line_whole,8,850,350)};
        check(seam_window_agrees(turned_whole[0],std::vector<SeamPiece>{cut(turned_halves[0],cut_b),cut(turned_halves[1],cut_t)}) && seam_window_replaced(turned_halves[0],cut_b,turned_whole) && seam_window_replaced(turned_halves[1],cut_t,turned_whole),"a tilted line replaces its halves");
        const std::vector<gpu::Quad> upright_halves{box(302,102,360,698),box(340,101,399,699)},upright_whole{box(300,100,400,700)};
        check(seam_window_agrees(upright_whole[0],std::vector<SeamPiece>{cut(upright_halves[0],cut_r),cut(upright_halves[1],cut_l)}) && seam_window_replaced(upright_halves[0],cut_r,upright_whole) && seam_window_replaced(upright_halves[1],cut_l,upright_whole),"vertical text replaces its halves");
        check(!seam_window_agrees(upright_whole[0],std::vector<SeamPiece>{cut(upright_halves[0],cut_l),cut(upright_halves[1],cut_l)}),"vertical text: a half must be cut on the side facing the rest");
        // Two lines read as one at the window's scale: thicker than twice a piece.
        check(!seam_window_agrees(box(600,300,1100,520),std::vector<SeamPiece>{cut(box(600,300,850,400),cut_r|cut_b),cut(box(820,300,1100,400),cut_l|cut_b),cut(box(600,420,1100,520),cut_t)}),"two stacked lines are never merged");
        check(!seam_window_agrees(box(600,330,1100,370),std::vector<SeamPiece>{cut(box(600,300,1100,400),cut_b)}),"a detection much thinner than the piece is refused");
        // Labels the tile pass kept apart stay apart; a word space does not.
        check(!seam_window_agrees(box(600,300,1500,400),std::vector<SeamPiece>{cut(box(600,300,950,400),cut_b),cut(box(1150,300,1500,400),cut_b)}),"labels with a wide gap between them are not bridged");
        check(seam_window_agrees(box(600,300,1500,400),std::vector<SeamPiece>{cut(box(600,300,1030,400),cut_b),cut(box(1070,300,1500,400),cut_b)}),"pieces a word space apart are one line");
        check(!seam_window_agrees(box(600,300,1500,400),std::vector<SeamPiece>{cut(box(600,300,1100,400),cut_b)}),"a detection reaching past the pieces to a neighbour is refused");
        check(!seam_window_agrees(box(300,300,1100,400),std::vector<SeamPiece>{cut(box(600,300,1100,400),cut_b)}),"a detection starting before the pieces is refused");
        check(!seam_window_agrees(line_whole,std::vector<SeamPiece>{cut(box(900,300,1500,400),cut_b)}) && !seam_window_agrees(line_whole,{}),"a detection needs cut pieces of its own line");
        auto curve=top_half;curve.ribbon.valid=true;
        check(!seam_window_agrees(line_whole,std::vector<SeamPiece>{cut(curve,cut_b)}) && !seam_window_replaced(curve,cut_b,only_whole),"a curved piece is never replaced");
        // The flat frame of a cut curve is no evidence, but it must fit the detection like any piece.
        check(!seam_window_agrees(line_whole,std::vector<SeamPiece>{SeamPiece{top_half,static_cast<unsigned char>(cut_b),false},SeamPiece{bottom_half,static_cast<unsigned char>(cut_t),false}}) &&
              seam_window_agrees(line_whole,std::vector<SeamPiece>{cut(top_half,cut_b),SeamPiece{bottom_half,static_cast<unsigned char>(cut_t),false}}) &&
              !seam_window_agrees(line_whole,std::vector<SeamPiece>{cut(top_half,cut_b),cut(bottom_half,cut_t),SeamPiece{box(650,330,1050,370),static_cast<unsigned char>(cut_l),false}}),"the frame of a cut curve is no evidence and must still fit");
        auto curved_whole=line_whole;curved_whole.ribbon.valid=true;
        check(!seam_window_agrees(curved_whole,two_halves) && !seam_window_replaced(top_half,cut_b,std::vector<gpu::Quad>{curved_whole}),"a curved window detection is never used");
        // A piece that reaches past the detection may hold a word it lacks.
        check(!seam_window_replaced(box(602,302,1300,384),cut_b,only_whole) && seam_window_replaced(box(560,302,1140,384),cut_b,only_whole),"a cut piece longer than the detection stays");
        // Sweep case H-dark-140: two captions side by side, 42 px apart in
        // height. The tile pass stitched their upper halves into one piece.
        const auto stitched=box(85,212,1859,384),lower_left=box(376,348,927,428),lower_right=box(1128,348,1843,470);
        const std::vector<SeamPiece> side_pieces{cut(stitched,cut_b),cut(lower_left,cut_t),cut(lower_right,cut_t)};
        const std::vector<gpu::Quad> both{box(95,235,905,413),box(987,277,1859,449)},right_only{both[1]};
        check(seam_window_agrees(both[0],side_pieces) && seam_window_agrees(both[1],side_pieces),"each caption agrees with its part of a stitched piece");
        check(seam_window_replaced(stitched,cut_b,both) && seam_window_replaced(lower_left,cut_t,both) && seam_window_replaced(lower_right,cut_t,both),"two detections together replace a piece stitched across their lines");
        check(!seam_window_replaced(stitched,cut_b,right_only) && seam_window_supports(right_only[0],stitched),"a stitched piece stays while one of its lines has no detection");
        // Sweep case F-title-subtitle: a 30 px subtitle 12 px under a 110 px title.
        const auto title=box(529,535,1613,732),subtitle=box(854,712,1292,786);
        check(!seam_window_supports(title,subtitle) && !seam_window_replaced(subtitle,cut_t,std::vector<gpu::Quad>{title}) && !seam_window_replaced(subtitle,0,std::vector<gpu::Quad>{title}),"a smaller line just under a title is left alone");
        check(seam_window_replaced(box(700,300,1000,398),0,only_whole) && !seam_window_replaced(box(700,330,1000,360),0,only_whole) && !seam_window_replaced(box(900,300,1300,400),0,only_whole),"only an uncut duplicate inside the detection goes");
        check(seam_window_cover(line_whole,top_half)>.99F && seam_window_cover(line_whole,box(900,300,1500,400))<.5F && seam_window_cover(line_whole,box(600,500,1100,600))==0 && seam_window_cover(line_whole,box(600,380,1100,440),0)<.4F,"cover is the share of the piece inside the frame");
    }
    {
        // Seam council round 1 (Opus's sliver removal). A 60 px line ending at
        // x=1151 inside the column overlap x=1128..1168: the next tile kept the
        // last letter's tail, turned by 90 degrees, and read it as a stray
        // letter. Primary and flat-retry slivers. Detector numbers, source px.
        const auto make=[](std::array<float,8> p){gpu::Quad q{};std::copy(p.begin(),p.end(),q.xy);q.score=.9F;return q;};
        const auto shifted=[&](gpu::Quad q,float dx,float dy){for(unsigned k=0;k<4;++k){q.xy[2*k]+=dx;q.xy[2*k+1]+=dy;}return q;};
        const auto line=make({447.F,690.F,1168.F,694.F,1168.F,762.F,447.F,757.F});
        const auto sliver=make({1152.F,696.F,1154.F,732.F,1128.F,732.F,1128.F,697.F});
        const auto flat_sliver=make({1128.F,750.F,1128.F,696.F,1157.F,696.F,1157.F,750.F});
        check(!compatible_detection_frames(line,true,sliver,true) && !seam_piece_continues_line(line,true,sliver,true),"a turned sliver inside the line fails the existing rules");
        check(seam_sliver_inside_line(line,sliver,seam_cut_left|seam_cut_top) && seam_sliver_inside_line(line,flat_sliver,seam_cut_left),"a cut sliver inside a line is read by the line");
        check(!seam_sliver_inside_line(line,sliver,0),"an uncut mark inside a line is kept");
        check(!seam_sliver_inside_line(line,shifted(sliver,40,0),seam_cut_left|seam_cut_top),"a sliver past the line's end is the seam piece rule's");
        check(!seam_sliver_inside_line(line,shifted(sliver,0,70),seam_cut_left|seam_cut_top),"a sliver on the next row is kept");
        check(!seam_sliver_inside_line(line,make({752.F,696.F,1100.F,696.F,1100.F,756.F,752.F,756.F}),seam_cut_left),"a piece wider than a letter or two is kept");
        check(!seam_sliver_inside_line(sliver,line,seam_cut_left|seam_cut_top),"a line is never a sliver of a sliver");
        // An upright sliver is thin; a piece cut on the line's outer end has
        // nothing of the line beyond its cut.
        const auto thin_sliver=make({1150.F,694.F,1166.F,694.F,1166.F,760.F,1150.F,760.F});
        check(seam_sliver_inside_line(line,thin_sliver,seam_cut_left),"an upright thin sliver cut toward the line is read by the line");
        check(!seam_sliver_inside_line(line,thin_sliver,seam_cut_right),"a sliver cut at the line's outer end is kept");
        // Owner screenshot: the first 17 px of a 21 px menu label in the tile
        // that ends at x=432, read as a turned stray letter.
        const auto label=make({416.F,192.F,472.F,192.F,472.F,213.F,416.F,213.F});
        const auto label_sliver=make({432.F,191.F,432.F,213.F,415.F,213.F,415.F,191.F});
        check(seam_sliver_inside_line(label,label_sliver,seam_cut_right),"a turned sliver at the start of a label is read by the label");
        check(!seam_sliver_inside_line(label,label_sliver,seam_cut_left),"a turned piece whose cut faces away from the label is kept");
        // Accuracy corpus h_overflow2: a whole two-letter word that a proposal
        // tile's border clips, inside the row's wider line. Its own reading
        // keeps the word gap the line's crop loses.
        const auto row=make({170.F,282.F,228.F,282.F,228.F,301.F,170.F,301.F});
        const auto small_word=make({172.F,282.F,193.F,282.F,193.F,301.F,172.F,301.F});
        check(!seam_sliver_inside_line(row,small_word,seam_cut_left) && !seam_sliver_inside_line(row,small_word,seam_cut_right),"an upright whole word inside a row is kept");
        // Corpus tune-18: an upright word piece cut by the x=752..792 seam.
        const auto text_row=make({241.F,80.F,1168.F,80.F,1168.F,107.F,241.F,107.F});
        check(!seam_sliver_inside_line(text_row,make({767.F,82.F,792.F,82.F,792.F,104.F,767.F,104.F}),seam_cut_right),"an upright word piece as wide as the line is tall is kept");
    }
    {
        const auto word=[](const char* text,float left,float right,float y=.0F) {
            Word w{};w.text=text;w.confidence=1;w.quad={left,y,right,y,right,y+24,left,y+24};return w;
        };
        const auto first=word("Stay",10,50),second=word("ready",62,117);
        const auto joined=word("Stayready",10,112),misspelled=word("Stayrady",10,112),elsewhere=word("Stayready",10,112,48);
        const std::vector<const Word*> split{&first,&second},collapsed{&joined},other_row{&elsewhere};
        check(!seam_window_keeps_reading(split,collapsed),"a window cannot fuse two separately located readable words");
        const std::vector<const Word*> mistaken{&misspelled};
        check(!seam_window_keeps_reading(split,mistaken),"a missing letter does not hide a lost physical word gap");
        check(seam_window_keeps_reading({&split[0],1},collapsed),"one partial reading may grow into a complete word");
        check(seam_window_keeps_reading(split,other_row),"a match on another line is not a lost space");
        const auto journal=word("journal",10,112),changed=word("journai",10,112);
        const std::vector<const Word*> stable_word{&journal},changed_word{&changed};
        check(!seam_window_keeps_reading(stable_word,changed_word),"the same word span cannot trade a credible reading for a near-tie");
        check(!seam_window_keeps_reading(split,{}) && seam_window_keeps_reading({},collapsed),"a blank replacement cannot erase a readable tile");
        const auto lower_first=word("Stay",10,50,14),lower_second=word("ready",62,117,14);
        check(joined_seam_duplicate(joined,lower_first,lower_second),"opposing cut tiles keep the independently read word gap");
        check(!joined_seam_duplicate(misspelled,lower_first,lower_second),"a partial literal does not erase a joined reading");
        check(!joined_seam_duplicate(joined,word("Stay",10,50,25),word("ready",62,117,25)),"a separate row cannot erase a joined reading");
        check(!joined_seam_duplicate(joined,lower_first,word("ready",62,150,14)),"unmatched word spans keep the earlier reading");
    }
    {
        gpu::Quad display{};
        const float points[]{100.F,0.F,580.F,0.F,580.F,96.F,100.F,96.F};
        std::copy(std::begin(points),std::end(points),display.xy);
        const std::vector<std::string> letters{"","A","B"," "};
        const std::vector<gpu::Token> one{{1,10,13,1.F},{2,25,35,1.F}};
        const auto single=decode_recognition_words(display,one,60,letters,0);
        const auto expanded=single.size()==1?outline_edge_search(single[0],display):std::nullopt;
        check(expanded && single[0].text=="AB" && single[0].quad[0]==176.F &&
              single[0].search_quad[0]==168.F && (*expanded)[0]<155.F && (*expanded)[0]>=100.F,
              "the display word keeps recognized geometry and can fit ink before its first token");
        const std::vector<gpu::Token> two{{1,10,13,1.F},{3,17,18,1.F},{2,25,35,1.F}};
        const auto separate=decode_recognition_words(display,two,60,letters,0);
        check(separate.size()==2 && separate[0].search_quad[0]==168.F &&
              separate[0].search_quad[2]<separate[1].search_quad[0],
              "a line of separate words retains the original bounded searches");
    }
    const std::vector<std::string> dictionary{"","A","B"," ","\xE3\x80\x80","\xE4\xB8\x80","\xE4\xBA\x8C","\xC2\xB7"};
    // Every possible boundary placement is checked against the established
    // ASCII-space behavior, including leading/trailing/repeated boundaries.
    for(unsigned mask=0;mask<256;++mask) {
        std::vector<gpu::Token> a,b;
        for(int i=0;i<8;++i) {
            const bool boundary=(mask&(1U<<i))!=0;
            a.push_back({boundary?3:1+i%2,i*3,i*3+1,boundary?.05F:(i%2?.99F:.55F)});
            b.push_back(a.back());
            if(boundary)b.back().id=(i%2)?3:4;
        }
        check(same(decode_recognition_words(quad(),a,32,dictionary,7),
                   decode_recognition_words(quad(),b,32,dictionary,7)),"full-width and mixed boundaries preserve ASCII word semantics");
    }
    const std::vector<gpu::Token> tokens{{5,2,4,.99F},{4,6,6,.01F},{6,9,11,.55F}};
    const auto words=decode_recognition_words(quad(),tokens,32,dictionary,19);
    check(words.size()==2,"ideographic space emits two words");
    if(words.size()==2) {
        check(words[0].text==dictionary[5] && words[1].text==dictionary[6],"Japanese literal text is preserved");
        check(words[0].confidence==.99F && !words[0].needs_verification,"separator confidence does not lower its neighbour");
        check(words[1].confidence==.55F && words[1].needs_verification,"strong neighbour cannot promote a weak word");
        check(words[0].line==19 && words[1].line==19 && words[0].quad[2]<words[1].quad[0],"line and separate source spans survive");
    }
    const std::vector<gpu::Token> dotted{{1,2,3,.99F},{7,4,4,.99F},{2,5,6,.99F}};
    const auto joined=decode_recognition_words(quad(),dotted,32,dictionary,0);
    check(joined.size()==1 && joined[0].text=="A\xC2\xB7" "B","punctuation remains literal within a CTC word");
    bool invalid_steps=false;
    try{(void)decode_recognition_words(quad(),{},0,dictionary,0);}catch(const std::runtime_error&){invalid_steps=true;}
    check(invalid_steps,"invalid sequence length is refused before projection");
    for(unsigned edge:{1U,2U,3U}) {
        auto q=quad();q.internalEdges=static_cast<int>(edge);
        auto ascii=tokens;ascii[1].id=3;
        check(same(decode_recognition_words(q,tokens,32,dictionary,0),decode_recognition_words(q,ascii,32,dictionary,0)),
              "existing internal tile-edge decisions are unchanged");
    }
    for(unsigned kind=0;kind<8;++kind) {
        auto invalid=tokens;
        switch(kind) {
        case 0:invalid[1].id=0;break;
        case 1:invalid[1].id=100;break;
        case 2:invalid[1].first=-1;break;
        case 3:invalid[1].last=invalid[1].first-1;break;
        case 4:invalid[1].last=32;break;
        case 5:invalid[1].confidence=std::numeric_limits<float>::quiet_NaN();break;
        case 6:invalid[1].confidence=-.1F;break;
        default:invalid[1].confidence=1.1F;break;
        }
        bool refused=false;
        try{(void)decode_recognition_words(quad(),invalid,32,dictionary,0);}catch(const std::runtime_error&){refused=true;}
        check(refused,"invalid separator metadata remains refused");
    }
    packing_plan_contract();
    std::printf("{\"event\":\"recognition_word_contract\",\"passed\":%s,\"assertions\":%d,\"failures\":%d}\n",failures?"false":"true",assertions,failures);
    return failures?1:0;
}
