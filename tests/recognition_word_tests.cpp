#include "recognition_words.hpp"
#include "recognition_trials.hpp"
#include "recognition_schedule.hpp"
#include "recognition_results.hpp"
#include "candidate_merge.hpp"
#include "retry_parity.hpp"
#include "compact_retries.hpp"
#include "detection_merge.hpp"
#include "verified_region.hpp"
#include "large_type.hpp"
#include "verified_proposals.hpp"
#include "verified_recognition.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <deque>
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
void display_lettering_contract() {
    gpu::Quad label{{0,0,320,0,320,22,0,22}};
    for(bool left:{false,true})for(bool right:{false,true}) {
        gpu::SetCutEdges(label,left,right);
        check(gpu::CanNormalizeLabel(label) && !gpu::StackCells(label) &&
              gpu::WholeWindow(label)==(!left && !right),"cuts do not change contrast eligibility");
    }
    gpu::SetStackCells(label,5);
    check(!gpu::CanNormalizeLabel(label) && !gpu::CutEdges(label) && gpu::StackCells(label)==5,
          "stack sampling never inherits cuts or label contrast");
    gpu::ClearStageEncoding(label);
    label.ribbon.valid=true;
    check(!gpu::CanNormalizeLabel(label),"curved labels keep RGB");
    label.ribbon={};
    label.xy[7]+=1;
    check(!gpu::CanNormalizeLabel(label),"tall windows keep RGB");
    gpu::Quad column{};
    const float corners[]{10,100,10,0,30,0,30,100};
    std::copy(std::begin(corners),std::end(corners),column.xy);
    auto frame=stack_frame(column);
    check(frame && frame->xy[0]==30 && frame->xy[1]==0 && frame->xy[3]==100,
          "stack samples read an upright column from the top");
    // A 5:1 column proposes 5, 6 and 7 cells. A hint can only choose
    // between two actual, independently qualified readings.
    const auto resolve=[&](std::initializer_list<std::string> alternatives) {
        std::vector<std::vector<Word>> primary(1);
        auto plan=RecognitionTrials::prepare(std::span(&column,1),primary,{{0,"LETTERS"}},4,
                                             [](size_t){return true;});
        check(plan.samples().size()==4,"a hint adds at most one sample");
        size_t index{};
        for(const auto& text:alternatives) {
            Word w;w.confidence=.99F;w.text=text;
            plan.record(index++,{w});
        }
        plan.apply(primary,[](const Word&){return false;},[](size_t,const gpu::Quad&){});
        return primary.front().empty()?std::string{}:primary.front().front().text;
    };
    check(resolve({}).empty() && resolve({"APPLE","ORANGE"}).empty(),"a hint cannot supply a missing reading");
    check(resolve({"APPLE","","LETTERS"})=="LETTERS","a matching hint breaks a two-way tie");
    check(resolve({"APPLE","ORANGE","LETTERS"}).empty(),"three conflicting readings stay unresolved");
    if(!frame)return;
    gpu::SetStackCells(*frame,5);
    std::array<Word,2> pieces{};
    pieces[0].text="NO";pieces[1].text="TES";
    for(auto& word:pieces){word.confidence=.99F;word.line=42;}
    const auto title=stack_reading(*frame,pieces);
    check(title && title->text=="NOTES" && title->line==42 && !title->geometry_valid &&
          !title->independently_qualified_rectangle && title->quad==title->search_quad &&
          std::equal(title->quad.begin(),title->quad.end(),frame->xy),
          "a stacked title keeps its full privacy and reading box without rotating its ink");
    pieces[1].text="TE";
    check(!stack_reading(*frame,pieces),"the cell count must agree with the reading");
    pieces[1].text="123";
    check(!stack_reading(*frame,pieces),"separate numbers are not a stacked title");
    pieces[1].text="TES";pieces[1].confidence=.78F;
    check(!stack_reading(*frame,pieces),"weak stacked letters cannot replace a reading");
    gpu::SetCutEdges(column,true,false);
    check(!stack_frame(column) && !stack_frame(quad()),"exclude splits and horizontal labels");
    gpu::ClearStageEncoding(column);column.ribbon.unsupported=true;
    check(!stack_frame(column),"never flatten an unsupported curve");

    const auto heading=[](float width) {
        gpu::Quad q{};
        const float xy[]{0,10,width,10,width,50,0,50};
        std::copy(std::begin(xy),std::end(xy),q.xy);
        q.validWidth=int(width*1.2F);
        return q;
    };
    auto line=heading(300);
    const auto letters=[](float pitch) {
        std::vector<Word> words;
        float x=10;
        for(const char c:std::string("LOADSAVE")) {
            Word w;w.text=c;w.confidence=.98F;
            w.quad={x,10,x+14,10,x+14,50,x,50};
            w.search_quad=w.quad;
            words.push_back(w);
            x+=pitch+(c=='D'?40.F:0.F);
        }
        return words;
    };
    auto menu=letters(32);
    const auto original=menu;
    check(tracked_style(line,original,{}),"sustained isolated capitals support tracking");
    const auto few=std::span(original).first(3);
    const auto short_line=heading(105);
    check(!tracked_style(short_line,few,{}),"isolated short initials keep their spaces");
    auto nearby=line;
    nearby.xy[1]+=70;nearby.xy[3]+=70;nearby.xy[5]+=70;nearby.xy[7]+=70;
    check(tracked_style(short_line,few,std::span(&nearby,1)),"another nearby tracked label confirms the style");
    auto ordinary=letters(32);ordinary.resize(2);
    ordinary[0].text="A";ordinary[1].text="NEW";
    check(!tracked_style(short_line,ordinary,std::span(&nearby,1)),"preserve an ordinary word after a short article");
    group_tracked_letters(line,menu);
    check(menu.size()==2 && menu.front().tracked_letters && menu.front().text=="LOAD" && menu.back().text=="SAVE" &&
          menu.front().quad[2]==original[3].quad[2] && menu.back().search_quad[4]==original.back().search_quad[4],
          "letter spacing within a word preserves real gaps and the full search span");
    check(confirm_tracking(original,menu),"matching compact read confirms separators");
    for(size_t i:{0U,2U,3U}) {
        auto uncertain=original;
        uncertain[i].needs_verification=true;
        if(i!=2)uncertain[i].confidence=.55F;
        group_tracked_letters(line,uncertain);
        check(uncertain.size()==5 && uncertain[i].needs_verification && uncertain.back().text=="SAVE" &&
              tracking_evidence(line,uncertain) && confirm_tracking(uncertain,menu),
              "an uncertain letter keeps its whole run separate until a matching compact read");
    }
    auto weak=original;
    weak[1].confidence=.55F;
    group_tracked_letters(line,weak);
    check(weak.size()==5 && weak[1].text=="O","an average cannot promote a weak letter even without a flag");
    menu.front().text="ROAD";
    check(!confirm_tracking(original,menu),"a compact retry cannot change a letter");
    auto cells=letters(70);
    group_tracked_letters(line,cells);
    check(cells.size()==8,"spaced-out table cells remain separate");
    gpu::SetCutEdges(line,false,true);
    auto fragments=original;
    group_tracked_letters(line,fragments);
    check(fragments.size()==8 && !tracking_evidence(line,fragments),"skip cuts before considering letter spacing");
}
void fragmented_column_contract() {
    std::vector<gpu::Quad> boxes;
    std::vector<std::vector<Word>> words;
    const auto column=[&](float x) {
        float y=20;
        for(char c:std::string_view("PARK")) {
            gpu::Quad q{{x,y,x+18,y,x+18,y+20,x,y+20}};
            Word w;w.text=c;w.confidence=.99F;
            boxes.push_back(q);words.push_back({w});
            y+=28;
        }
    };
    column(40);
    const auto groups=fragmented_stacks(boxes,words);
    check(groups.size()==1 && groups.front().confirms("PARK") && !groups.front().confirms("PACK") &&
          !groups.front().confirms("ARK") && groups.front().frame.xy[3]==124,
          "a whole-column trial must match independent letters in the full source box");
    const auto plan=[&](size_t limit,bool clipped=false) {
        return RecognitionTrials::prepare(boxes,words,{},limit,[&](size_t i){return !clipped || i!=2;});
    };
    check(plan(0).samples().empty() && plan(2).samples().size()==2 && plan(4,true).samples().empty(),
          "column proposals respect spare batch capacity and all source cuts");
    for(int scenario=0;scenario<3;++scenario) {
        auto batch=plan(3);
        check(batch.samples().size()==3,"three pitches share a single column proposal");
        for(size_t i=0;i<batch.samples().size();++i) {
            Word read;
            read.text=(scenario==1 && i==1)?"PACK":"PARK";
            read.confidence=.99F;
            batch.record(i,{read});
        }
        auto result=words;
        batch.apply(result,[&](const Word&){return scenario==0;},
                    [](size_t,const gpu::Quad&){check(false,"a column never reverses its parent");});
        if(scenario<2) {
            for(size_t i=0;i<words.size();++i)check(same(words[i],result[i]),"masked or ambiguous trials retain every source");
        } else {
            check(result[0].size()==1 && result[0][0].text=="PARK" && !result[0][0].geometry_valid &&
                result[1].empty() && result[2].empty() && result[3].empty(),"a verified column replaces exactly its parts");
        }
    }
    words[1][0].text="4";
    check(fragmented_stacks(boxes,words).empty(),"a digit blocks a column trial");
    words[1][0].text="A";
    gpu::SetCutEdges(boxes[1],true,false);
    check(fragmented_stacks(boxes,words).empty(),"a split crop cannot fill a letter cell");
    gpu::ClearStageEncoding(boxes[1]);
    column(360);
    check(fragmented_stacks(boxes,words).empty(),"widely separated columns with aligned rows are a table");
    Word full;
    full.confidence=.81F;full.text="MＩＮＵＴＥＳ";
    check(stack_hint(std::span(&full,1))=="MINUTES","full-width letters corroborate a column length");
    full.text="X９";
    check(stack_hint(std::span(&full,1)).empty(),"numbers never break a tie between candidate words");
}
void caption_spacing_contract() {
    auto q=quad();q.validWidth=740;
    std::array<Word,2> first;
    first[0].text="Find";first[1].text="thehiddenpassage";
    std::array<Word,4> second;
    second[0].text="Find";second[1].text="the";second[2].text="hidden";second[3].text="passage";
    for(auto& w:second)w.confidence=.99F;
    check(try_caption_spacing(q,first) && confirm_caption_spacing(first,second),
          "high confidence word boundaries with identical letters");
    second[2].text="ridden";
    check(!confirm_caption_spacing(first,second),"letters cannot change to recover a space");
    second[2].text="hidden";second[2].confidence=.82F;
    check(!confirm_caption_spacing(first,second),"weak retries cannot split a word");
    first[1].text="the_hidden_passage";
    check(!try_caption_spacing(q,first),"file identifiers stay literal");
}
void vertical_label_contract() {
    gpu::Quad up{};
    const float corners[]{10,90,10,0,26,0,26,90};
    std::copy(std::begin(corners),std::end(corners),up.xy);
    const auto other=opposite_vertical(up);
    check(other && other->xy[0]==26 && other->xy[1]==0 && other->xy[3]==90,
          "vertical retry rotates around the same pixels");
    if(!other)return;
    const auto restored=opposite_vertical(*other);
    check(restored && std::equal(std::begin(corners),std::end(corners),restored->xy),"reverse twice restores the frame");
    auto curved=up;
    auto& r=curved.ribbon;
    r.valid=true;r.ox=40;r.oy=100;r.uy=-90;r.vx=1;r.h0=9;r.h1=-2;
    r.a=1;r.b=-9;r.c=8;r.start=.05;r.end=.92;
    const auto turned=opposite_vertical(curved);
    check(turned && turned->ribbon.Inside(128,128),"reversed ribbon retains a valid sample envelope");
    if(turned)for(double u:{0.,.25,.7,1.})for(double v:{0.,.25,1.}) {
        const auto a=r.At(1-u,1-v),b=turned->ribbon.At(u,v);
        check(std::hypot(a.x-b.x,a.y-b.y)<1e-9,"reverse both curved coordinates without changing pixels");
    }
    auto down=*other;
    for(int i=1;i<8;i+=2)down.xy[i]+=55;
    check(compatible_detection_frames(up,true,down,true,true,true) && compatible_detection_frames(down,true,up,true,true,true),
          "vertical halves with opposite principal axes join across a tile cut");
    check(!compatible_detection_frames(up,true,down,false,true,true) && !compatible_detection_frames(up,true,down,true),
          "reversed halves require two seam observations");
    for(int i=1;i<8;i+=2)down.xy[i]+=34;
    check(!compatible_detection_frames(up,true,down,true,true,true),"unrelated titles with a tiny overlap stay separate");
    auto excluded=up;gpu::SetCutEdges(excluded,false,true);
    check(!opposite_vertical(quad()) && !opposite_vertical(excluded),"horizontal and split words keep their orientation");
    excluded=up;excluded.ribbon.unsupported=true;
    check(!opposite_vertical(excluded),"unsupported geometry stays excluded");

    std::array<Word,1> first{},second{};
    first[0].text="Xyz";first[0].confidence=.85F;
    second[0].text="Load";second[0].confidence=.99F;
    check(prefer_opposite_vertical(first,second) && prefer_opposite_vertical({},second),"confident vertical reading wins");
    check(!prefer_opposite_vertical(second,second),"preserve the original direction on ties");
    second[0].text="MW";
    check(!prefer_opposite_vertical(first,second),"a short fragment cannot replace a complete reading");
    second[0].needs_verification=true;
    check(!prefer_opposite_vertical({},second),"uncertain alternate provides no evidence");
    // An upright digit, read along the long axis of its box.
    gpu::Quad digit{};
    const float glyph[]{40,57,41,41,53,42,52,58};
    std::copy(std::begin(glyph),std::end(glyph),digit.xy);
    const auto upright=lone_glyph_frame(digit);
    const float level[]{40,41,53,41,53,58,40,58};
    check(upright && std::equal(std::begin(level),std::end(level),upright->xy) && upright->validWidth==37 &&
          !opposite_vertical(*upright),"a lone tall glyph is read upright");
    auto label=digit;
    for(int i:{3,5})label.xy[i]-=20;
    check(!lone_glyph_frame(label) && !lone_glyph_frame(*upright) && !lone_glyph_frame(up),
          "long turned labels and level text keep their frame");
    label=digit;gpu::SetCutEdges(label,false,true);
    check(!lone_glyph_frame(label),"a cut piece keeps its direction");
    label=digit;label.ribbon.valid=true;
    check(!lone_glyph_frame(label),"a curved line keeps its direction");
    std::array<Word,1> six{},turned_label{};
    six[0].text="6";six[0].confidence=.86F;
    turned_label[0].text="9";turned_label[0].confidence=.99F;
    check(!prefer_turned(six,turned_label) && !prefer_turned({},turned_label),"one letter on its side is no evidence");
    turned_label[0].text="kg";turned_label[0].confidence=.95F;
    check(prefer_turned(six,turned_label) && prefer_turned({},turned_label),"a turned label of two letters is evidence");
    six[0].text="G";six[0].confidence=.99F;
    check(prefer_turned(six,turned_label),"part of a turned label never outranks the whole");
    six[0].text="11";
    check(!prefer_turned(six,turned_label),"a better upright pair stays");
    turned_label[0].confidence=.93F;six[0].text="G";
    check(!prefer_turned(six,turned_label),"weak turned readings are no evidence");
    auto horizontal=quad();horizontal.validWidth=480;
    check(try_inverted(horizontal,first,false) && !try_inverted(horizontal,first,true),
          "weak labels can retry without doubling recognition on upright pages");
    const auto reverse=reversed_crop(horizontal);
    check(reverse && reverse->xy[0]==horizontal.xy[4] && !reversed_crop(excluded),
          "inverted label sampling stays on the supported footprint");
    second[0].needs_verification=false;
    second[0].text="2026";
    check(!prefer_inverted(first,second),"a numeric counter has no independent directional evidence");
    second[0].text="Revenue";
    check(prefer_inverted(first,second),"strong complete label replaces an uncertain fragment");
    std::vector<gpu::Quad> frames(40,horizontal);
    std::vector<std::vector<Word>> readings(frames.size(),{first[0]});
    auto trials=RecognitionTrials::prepare(frames,readings,{},100,[](size_t){return true;});
    check(trials.samples().size()==RecognitionTrials::max_proposals,"one page cannot schedule unlimited retries");
    if(!trials.samples().empty()) {
        trials.record(0,{second[0]});
        auto masked=second[0];masked.line=9;
        trials.record(1,{masked});
        check(readings.front().front().text==first[0].text,"inference cannot update a primary read");
        size_t changes{};
        trials.apply(readings,[](const Word& w){return w.line==9;},[&](size_t source,const gpu::Quad& q) {
            ++changes;
            check(source==0 && q.xy[0]==horizontal.xy[4],"the winning frame belongs to the original source");
        });
        check(changes==1 && readings.front().front().text=="Revenue" && readings[1].front().text==first[0].text,
              "only successful trials change the reading and sampling direction");
    }
    auto symmetric=std::array<Word,2>{first[0],second[0]};
    auto reversed=symmetric;
    std::reverse(reversed.begin(),reversed.end());
    for(auto& w:reversed)w.confidence=1;
    check(!prefer_inverted(symmetric,reversed),"reading the same words backwards cannot authorize a reversal");
}
void cut_word_contract() {
    // Forty symbols in each H12, W240 window. Neighbours read the same
    // sixteen symbols in the overlap. No separator at either artificial cut.
    const std::string text=R"({"source":{"scale":3},"title":"reader.show","requestId":"dialog-1234567890-abcdefghijk"})";
    std::vector<std::string> dict(128);
    for(size_t i=1;i<dict.size();++i)dict[i]=static_cast<char>(i);
    std::array<gpu::Quad,3> windows{};
    std::array<WindowCuts,3> cuts{};
    std::array<std::vector<gpu::Token>,3> samples;
    for(size_t i=0;i<windows.size();++i) {
        const float x=10+144.F*i;
        auto& q=windows[i];
        const float xy[]{x,10,x+240,10,x+240,22,x,22};
        std::copy(std::begin(xy),std::end(xy),q.xy);
        gpu::SetCutEdges(q,i>0,i<2);
        for(int k=0;k<40;++k)samples[i].push_back({text.at(i*24+k),3*k+1,3*k+1,.96F});
        check(decode_recognition_words(q,samples[i],120,dict,5,&cuts[i]).empty(),
              "a cut JSON fragment alone cannot reach the reading document");
    }
    std::array<unsigned,3> parents{5,5,5};
    const auto recover=[&]{return recover_cut_word(windows,cuts,parents,dict);};
    const auto join_pair=[&]{return recover_cut_word(std::span(windows).first(2),std::span(cuts).first(2),
                                                    std::span(parents).first(2),dict);};
    const auto whole=recover();
    check(whole && whole->text==text && whole->line==5 && !whole->needs_verification &&
          whole->confidence==.96F && whole->quad[0]==11 && whole->quad[2]==537 &&
          whole->search_quad[0]==10 && whole->search_quad[2]==538,
          "three windows preserve punctuation once, confidence and both outer source edges");
    check(!join_pair(),"a word cannot be published before the final cut");
    parents[0]=4;
    check(!recover(),"a detector line change cannot supply a missing prefix");
    parents[0]=5;
    const auto middle=cuts[1];
    cuts[1].left.tokens[8].id='?';
    check(!recover(),"disagreement inside an overlap rejects the whole chain");
    cuts[1]=middle;
    auto weak=samples[1];
    for(auto& t:weak)t.confidence=.65F;
    decode_recognition_words(windows[1],weak,120,dict,5,&cuts[1]);
    check(cuts[1].weak && !recover(),"a weak cut requests a retry and cannot supply strong evidence");
    cuts[1]=middle;
    decode_recognition_words(windows[1],{},120,dict,5,&cuts[1]);
    check(!cuts[1].weak && !recover(),"an empty retry cannot leave stale evidence");
    auto spaced=samples[1];spaced[21].id=' ';
    decode_recognition_words(windows[1],spaced,120,dict,5,&cuts[1]);
    const auto before=join_pair(),after=recover();
    check(before && after && before->text==text.substr(0,45) && after->text==text.substr(46) &&
          before->quad[2]<after->quad[0],"a middle window can finish one word and begin another");
    cuts[1]=middle;
    windows[1].ribbon.unsupported=true;
    check(!recover(),"an unsupported curve cannot gain rectangle authority");
    windows[1].ribbon.unsupported=false;
    gpu::SetCutEdges(windows[1],true,false);
    decode_recognition_words(windows[1],samples[1],120,dict,5,&cuts[1]);
    const auto pair=join_pair();
    check(pair && pair->text==text.substr(0,64),"two windows keep one copy of their shared text");
    check(!recover(),"a missing internal edge breaks the chain");
    auto right=samples[1];right[13].id=' ';
    const auto tail=decode_recognition_words(windows[1],right,120,dict,5,&cuts[1]);
    const auto prefix=join_pair();
    check(prefix && prefix->text==text.substr(0,37) && tail.size()==1 &&
          tail.front().text==text.substr(38,26) && prefix->quad[2]<tail.front().quad[0],
          "a space near the far edge of overlap preserves the prefix and a separate suffix");
    auto tight=right;
    tight[12].last=tight[13].first-1;
    tight[14].first=tight[13].last+1;
    const auto neighbor=decode_recognition_words(windows[1],tight,120,dict,5,&cuts[1]);
    const auto snug=join_pair();
    check(snug && neighbor.size()==1 && snug->search_quad[2]==neighbor.front().search_quad[0],
          "a one-step space bounds both ink searches at the shared midpoint");
    gpu::SetCutEdges(windows[1],true,true);
    decode_recognition_words(windows[1],right,120,dict,5,&cuts[1]);
    const auto partial=join_pair();
    const auto remaining=recover();
    check(partial && partial->text==text.substr(0,37) && remaining && remaining->text==text.substr(38),
          "a space near the cut separates two overlapping chains");

    gpu::SetCutEdges(windows[1],true,false);
    decode_recognition_words(windows[1],samples[1],120,dict,5,&cuts[1]);
    auto left=samples[0];left[26].id=' ';
    const auto head=decode_recognition_words(windows[0],left,120,dict,5,&cuts[0]);
    const auto suffix=join_pair();
    check(suffix && suffix->text==text.substr(27,37) && head.size()==1 &&
          head.front().text==text.substr(0,26) && head.front().quad[2]<suffix->quad[0],
          "the mirror cut keeps the separate prefix and recovers the suffix");
    decode_recognition_words(windows[0],samples[0],120,dict,5,&cuts[0]);
    decode_recognition_words(windows[1],samples[1],121,dict,5,&cuts[1]);
    const auto shifted=join_pair();
    check(shifted && shifted->text==text.substr(0,64),"independent timestep grids preserve the junction");
    for(int k=1;k<8;k+=2)windows[1].xy[k]+=24;
    check(!join_pair(),"matching letters on separate rows are not evidence of one word");
    for(int k=1;k<8;k+=2)windows[1].xy[k]-=24;
    std::vector<gpu::Token> repeated;
    for(int i=0;i<120;i+=2)repeated.push_back({'0',i,i,.99F});
    for(size_t i=0;i<2;++i)decode_recognition_words(windows[i],repeated,120,dict,5,&cuts[i]);
    check(!join_pair(),"ambiguous offsets in a repeated run never claim an exact count");

    // Wider shared span. The left reading owns positions far before
    // the join even when a right-edge observation disagrees there.
    for(int k=0;k<8;k+=2)windows[1].xy[k]-=48;
    decode_recognition_words(windows[0],samples[0],120,dict,5,&cuts[0]);
    auto overlapping=samples[1];
    for(size_t i=0;i<overlapping.size();++i)overlapping[i].id=text.at(16+i);
    auto early_space=overlapping;early_space[10].id=' ';
    const auto rest=decode_recognition_words(windows[1],early_space,120,dict,5,&cuts[1]);
    const auto short_overlap=join_pair();
    check(short_overlap && short_overlap->text==text.substr(0,26) && rest.size()==1 &&
          rest[0].text==text.substr(27,29),"matching evidence can end before the geometric midpoint");
    overlapping[5].id='?';
    decode_recognition_words(windows[1],overlapping,120,dict,5,&cuts[1]);
    const auto distant=join_pair();
    check(distant && distant->text==text.substr(0,56),"one distant substitution cannot erase a long matching run");
    overlapping[6].id='?';
    decode_recognition_words(windows[1],overlapping,120,dict,5,&cuts[1]);
    check(!join_pair(),"multiple substitutions invalidate the alignment");
    overlapping[5].id=text[21];overlapping[6].id=text[22];overlapping[12].id='?';
    decode_recognition_words(windows[1],overlapping,120,dict,5,&cuts[1]);
    const auto splice=word_splice(windows[0],cuts[0].right,windows[1],cuts[1].left);
    check(splice && splice->right_begin<12 && splice->left_end==16+splice->right_begin,
          "a central substitution moves the join into an exact run without shifting the text");
}

void medium_tail_contract() {
    const std::array<size_t,10> order{5,1,4,6,3,8,2,7,0,9};
    RecognizerCall call{};
    call.count=gpu::recognition_batch;
    check(medium_tail(call,order).empty(),"full direct batches stay separate");
    call.count=2;
    check(medium_tail(call,order).empty(),"an intermediate batch cannot skip later crops");
    call.first=8;
    const auto tail=medium_tail(call,order);
    check(tail.size()==2 && tail[0]==0 && tail[1]==9,"direct tail carries original crop indices");
    std::vector<size_t> retries{5,1,4,6,3,8,2,7};
    const auto compact=compact_retries::take_short(retries,[](size_t i){return i==3?500:60;});
    retries.push_back(compact.front()); // an uncertain crop being rechecked
    retries.insert(retries.end(),tail.begin(),tail.end());
    check(retries==std::vector<size_t>{3,5,0,9},"direct rows follow full-width retries and rechecks");
    call.packed=true;
    check(medium_tail(call,order).empty(),"a packed crop cannot join independent retries");
    call.packed=false;
    call.width=512;
    check(medium_tail(call,order).empty(),"a different binding cannot share the full-width call");
    call.first=2;
    call.count=gpu::recognition_batch;
    call.width=gpu::pack_width;
    check(medium_tail(call,order).empty(),"a full final call has no spare slots");
}

void compact_retry_contract() {
    using namespace compact_retries;
    constexpr size_t cache_limit=(1536ULL-128)*1024*1024;
    check(verified::State::fits_budget(cache_limit-1) && !verified::State::fits_budget(cache_limit) &&
          !verified::State::fits_budget(std::numeric_limits<size_t>::max()),
          "later accelerators preserve cache headroom even at the memory limit");
    const auto verify=[]<class Map>(Map) {
        constexpr auto indices=Map::indices();
        bool valid=true;
        for(size_t i=0;i<indices.size();++i) {
            const int source=indices[i];
            valid=valid && source>=0 && source<Map::columns;
            if(int(i)<Map::plateau)valid=valid && source==int(i);
            else if(int(i)>=int(indices.size())-Map::edge)
                valid=valid && int(indices.size()-i)==Map::columns-source;
            else valid=valid && source==Map::plateau;
        }
        check(valid,"padding preserves the entire prefix, constant interior and right edge");
        check(Map::max_valid>=valid_limit,"every expanded column samples only padding");
    };
    verify(ChannelGate{});
    verify(Attention{});
    check(!eligible(0) && eligible(1) && eligible(valid_limit) && !eligible(valid_limit+1),
          "only short positive widths have a complete padding halo");
    bool same_steps=true;
    for(int w=1;w<=valid_limit;++w) {
        const auto steps=[](int width,int columns) {return int(std::ceil(float(columns/8*width)/columns));};
        same_steps=same_steps && steps(w,readout_width)==steps(w,full_width);
    }
    check(same_steps,"short readout and full CTC decode have the same valid length");
    std::vector<size_t> order{2,1,4,0,3};
    constexpr int widths[]{full_width,valid_limit,1,valid_limit+1,valid_limit-1};
    const auto narrow=take_short(order,[&](size_t i){return widths[i];});
    check(narrow==std::vector<size_t>{2,1,4} && order==std::vector<size_t>{0,3},
          "retry partition preserves crop identities and order in both plans");
    order={1};
    const auto isolated=take_short(order,[&](size_t i){return widths[i];});
    check(isolated==std::vector<size_t>{1} && order.empty(),"retry routing is independent of neighbouring misses");
    check(borderline(.8F) && borderline(.79F) && borderline(.81F) && !borderline(.6F) && !borderline(.98F),
          "uncertainty on either side of the acceptance threshold requests full-width verification");
    std::vector<Word> words;
    check(needs_full_width(words),"an empty short prediction must be checked at full width");
    words.resize(2);
    words[0].confidence=.98F;
    words[1].confidence=.79F;
    check(needs_full_width(words),"a borderline second word also requires a wide retry");
    words[1].confidence=.99F;
    check(!needs_full_width(words),"a confident short result completes without a second pass");
}

void label_retry_contract() {
    {
        const std::array<int,4> widths{70,82,94,48};
        auto calls=plan_recognizer_calls(widths,1,widths.size(),true,48);
        auto& last=calls.back();
        const auto original=last;
        check(append_independent_row(last,103) && last.rows()==original.rows()+1 &&
              last.count==original.count+1 && last.slot_of[original.count]==original.layout.slots,
              "a spare row carries an independent crop after the packed tail");
        const auto& slot=last.layout.slot[original.layout.slots];
        check(slot.crop==4 && slot.row==original.rows() && slot.offset==0 && slot.width==103 &&
              last.layout.rowFirst[last.rows()]==last.layout.slots,
              "appended row has absolute geometry, its own blank prefix and a valid end");
        for(int k=0;k<original.layout.slots;++k) {
            const auto& before=original.layout.slot[k];const auto& after=last.layout.slot[k];
            check(before.crop==after.crop && before.row==after.row && before.offset==after.offset &&
                  before.width==after.width && last.slot_of[k]==original.slot_of[k],
                  "existing packed cells stay in the same rows and columns");
        }
        check(!append_independent_row(last,0) && !append_independent_row(last,gpu::pack_width+1),
              "invalid widths do not consume spare rows");
        for(int j=last.rows();j<gpu::recognition_batch;++j)check(append_independent_row(last,64),"fill last partly used batch");
        check(!append_independent_row(last,64) && last.rows()==gpu::recognition_batch,"never overflow a binding");
        auto direct=plan_recognizer_calls(widths,0,widths.size(),false,0).front();
        check(!append_independent_row(direct,96),"unpacked rows keep the standalone path");
        auto q=quad();q.validWidth=180;
        FlatReading reading{q,{},false};
        check(!reading.matches(q),"pending fallback may not cancel a real retry");
        reading.ready=true;check(reading.matches(q),"a verified blank can complete the same flat crop");
        auto other=q;other.xy[0]+=.001F;check(!reading.matches(other),"merged or displaced windows require a new read");
        other=q;other.validWidth++;check(!reading.matches(other),"the valid CTC length must match");
        other=q;gpu::SetCutEdges(other,false,true);check(!reading.matches(other),"exclude cut windows");
        other=q;other.ribbon.valid=true;check(!reading.matches(other),"exclude curves");
        other=q;other.ribbon.unsupported=true;check(!reading.matches(other),"exclude unsupported curves");
    }
    {
        auto box=quad();
        box.validWidth=48;box.score=.79F;
        std::vector<gpu::Quad> group(64,box);
        for(size_t i=16;i<group.size();++i)group[i].score=.8F;
        check(square_label_group(group),"sixteen weak square crops can occupy a quarter of the group");
        check(!square_label_group(std::span(group).first(15)),"short groups retain the ordinary view");
        group[15].score=.8F;
        check(!square_label_group(group),"strong calendar entries do not trigger a closer view");
        group[15].score=.79F;group.emplace_back();
        check(!square_label_group(group),"a few weak labels on a larger page stay at the normal scale");
        const auto small=sample_square_label(box,false),medium=sample_square_label(box,true);
        const auto almost=[](float x,float y){return std::abs(x-y)<.001F;};
        check(box.validWidth==48 && box.xy[0]==10 && small.validWidth==60 && medium.validWidth==55 &&
              almost(small.xy[0],106) && almost(small.xy[1],31.6F) && almost(small.xy[4],314) &&
              almost(medium.xy[0],90) && almost(medium.xy[1],30) && almost(medium.xy[4],330),
              "each model sees a fresh inset of the tilted source crop");
        for(int w:{43,44,60,61}) {
            box.validWidth=w;
            check(square_label(box)==(w==44 || w==60),"square labels respect both width limits");
        }
        box.validWidth=48;
        for(float h:{13.F,14.F,48.F,49.F}) {
            box.xy[7]=box.xy[1]+h;
            check(square_label(box)==(h==14 || h==48),"square labels respect both height limits");
        }
        box.xy[7]=60;
        gpu::SetCutEdges(box,true,false);check(!square_label(box),"split text preserves its context");
        gpu::ClearStageEncoding(box);box.ribbon.valid=true;check(!square_label(box),"curved text retains its geometry");
        box.ribbon.valid=false;box.ribbon.unsupported=true;check(!square_label(box),"declined curves stay flat");
        std::vector<Word> retry(1);
        retry[0].text="B";retry[0].confidence=.8F;
        check(conflicting_glyph('A',retry) && !conflicting_glyph('B',retry) && !conflicting_glyph(0,retry),
              "require an uncertain single character and disagreement");
        retry[0].confidence=.9F;
        check(!conflicting_glyph('A',retry),"independent confident retry is accepted");
        retry[0].confidence=.81F;retry[0].text="AB";
        check(!conflicting_glyph('A',retry),"never veto longer text");
        retry[0].text="B";retry.emplace_back();
        check(!conflicting_glyph('A',retry) && !conflicting_glyph('A',{}),"multi-word and empty results bypass the veto");
    }
    {
        const auto original=quad();
        auto sample=original;sample.validWidth=96;
        sample_short_label(sample);
        check(sample.validWidth==130 && sample.xy[1]==24 && sample.xy[3]==34 &&
              sample.xy[5]==66 && sample.xy[7]==56 && sample.xy[0]==10 && sample.xy[4]==410,
              "short-label resampling follows both side edges of the tilted quad");
        auto tiny=original;
        tiny.xy[7]=tiny.xy[1]+9;tiny.xy[5]=tiny.xy[3]+9;tiny.validWidth=80;
        const auto unscaled=tiny;
        sample_short_label(tiny);
        check(tiny.validWidth==96 && std::equal(std::begin(tiny.xy),std::end(tiny.xy),std::begin(unscaled.xy)),
              "tiny labels retain their full vertical crop");
        tiny.validWidth=81;sample_short_label(tiny);
        check(tiny.validWidth==81,"tiny captions stay at their original width");
        tiny.validWidth=64;tiny.xy[7]=tiny.xy[1];sample_short_label(tiny);
        check(tiny.validWidth==64,"a degenerate quad cannot trigger resampling");
        for(int mode=0;mode<6;++mode) {
            auto skipped=original;skipped.validWidth=80;
            if(mode==0)skipped.validWidth=97;
            if(mode==1)gpu::SetCutEdges(skipped,true,false);
            if(mode==2)skipped.ribbon.valid=true;
            if(mode==3)skipped.ribbon.unsupported=true;
            if(mode==4)skipped.xy[7]+=9;
            if(mode==5)skipped.validWidth=0;
            const auto before=skipped;
            sample_short_label(skipped);
            check(before.validWidth==skipped.validWidth &&
                  std::equal(std::begin(before.xy),std::end(before.xy),std::begin(skipped.xy)),
                  "long, split, curved, unsupported and tall samples retain the full field");
        }
    }
    // The source order, retry order and model order differ. Check all
    // three mappings and the short direct sample in the last batch.
    std::vector<gpu::Quad> crops(27,quad());
    for(auto& q:crops)q.validWidth=80;
    crops[4].validWidth=16;
    crops[7].validWidth=320;
    crops[8].validWidth=321;
    crops[9].ribbon.valid=true;
    gpu::SetCutEdges(crops[10],true,false);
    crops[11].ribbon.unsupported=true;
    crops[12].validWidth=2048;
    const std::array<size_t,12> retry{0,6,3,4,5,7,8,9,10,11,12,2};
    const std::array<size_t,1> direct{1};
    const auto plan=plan_label_retries(retry,direct,crops);
    check(plan.calls.size()==1 && plan.order==std::vector<size_t>{4,0,6,3,5,2,7,8,9,10,11,12,1},
          "width order is stable and the direct row follows independent retries");
    if(!plan.calls.empty()){
        const auto& call=plan.calls.front();
        check(call.layout.rows==7 && call.layout.slots==13 && call.layout.rowFirst[1]==7,
              "one shared label row leaves separate rows for long, curved, split and direct samples");
        for(size_t i=0;i<plan.order.size();++i) {
            const auto& slot=call.layout.slot[call.slot_of[i]];
            check(slot.crop==int(i) && slot.width==packed_crop_width(crops[plan.order[i]].validWidth),
                  "each slot decodes from the uploaded geometry of its original crop");
            if(i>=7)check(!slot.offset && slot.row==int(i)-6,"standalone rows use the original left edge");
        }
    }
    check(plan_label_retries(std::span(retry).first(7),direct,crops).order.empty(),
          "a single Medium batch stays unchanged");
    crops[7].validWidth=321;
    for(const auto i:{0,6,3,5,2})crops[i].validWidth=500;
    check(plan_label_retries(retry,direct,crops).order.empty(),"one short retry cannot benefit from packing");
    crops[3].validWidth=90;
    check(plan_label_retries(retry,direct,crops).order.empty(),"two sharing crops without a launch saving stay apart");

    // Cover many tail lengths and both sides of the slot and row limits.
    std::vector<size_t> pending;
    crops.clear();
    for(unsigned i=0;i<301;++i) {
        auto q=quad();q.validWidth=i%7?int(i*107%320)+1:900;
        crops.push_back(q);pending.push_back(i);
        const auto mixed=plan_label_retries(pending,{},crops);
        if(mixed.calls.empty())continue;
        auto restored=mixed.order;
        std::sort(restored.begin(),restored.end());
        check(restored==pending && mixed.calls.size()<(pending.size()+7)/8,
              "the mixed plan keeps every retry exactly once and saves a batch");
        size_t seen{};
        for(const auto& call:mixed.calls) {
            check(call.first==seen && call.count && call.count<=gpu::pack_capacity &&
                  call.rows()<=gpu::recognition_batch,"bounded contiguous retry layout");
            for(size_t j=0;j<call.count;++j){
                const auto& s=call.layout.slot[call.slot_of[j]];
                check(s.crop==int(seen+j) && s.offset+s.width<=gpu::pack_width &&
                      (s.width<=320 || (!s.offset && call.layout.rowFirst[s.row+1]-call.layout.rowFirst[s.row]==1)),
                      "whole-row reservations survive later batches");
            }
            seen+=call.count;
        }
        check(seen==pending.size(),"all planned slots were emitted");
    }
}

void packed_row_cache_contract() {
    using namespace verified;
    constexpr int steps=gpu::pack_width/8;
    // Two complete calls, two crops per row. The first slot of each row
    // carries a blank's weakest confidence, which also controls retries.
    std::vector<int> widths(32,472);
    const auto calls=plan_recognizer_calls(widths,0,widths.size(),true,32);
    check(calls.size()==2 && calls[1].rows()==8,"two packed Small calls");
    Cache cache(64,1024*1024,true);
    constexpr size_t batch_size=gpu::recognition_batch*steps;
    std::vector<int> counts(gpu::queued_batches*gpu::pack_capacity);
    std::vector<gpu::Token> tokens(gpu::queued_batches*batch_size);
    struct Sent { gpu::PackLayout plan;TokenPacket packet;size_t slot; };
    unsigned submitted{},closed{};
    size_t most{}; // Batches on their way at the same time.
    std::vector<int> processed;
    std::deque<Sent> pending;
    gpu::PackLayout last;
    const auto submit=[&](const gpu::PackLayout& plan,size_t slot) {
        ++submitted;last=plan;
        check(slot<gpu::queued_batches && std::ranges::none_of(pending,[&](const Sent& sent) {return sent.slot==slot;}),
              "every batch on its way has its own host buffers");
        const TokenPacket packet{std::span(counts).subspan(slot*gpu::pack_capacity,plan.slots),
                                 std::span(tokens).subspan(slot*batch_size,plan.rows*steps)};
        // Simulate an asynchronous copy. Reading a packet before its wait
        // would expose these values.
        std::ranges::fill(packet.counts,-1);
        pending.push_back({plan,packet,slot});
        most=std::max(most,pending.size());
        return packet;
    };
    const auto close=[&] { ++closed; };
    const auto wait=[&](size_t slot) {
        check(!pending.empty() && pending.front().slot==slot,"results are taken in the order in which they were queued");
        const auto [plan,packet,used]=pending.front();
        for(int k=0;k<plan.slots;++k) {
            const auto& label=plan.slot[k];processed.push_back(label.crop);
            packet.counts[k]=label.crop%2;
            packet.tokens[label.row*steps+label.offset/8]={label.crop+1,0,0,.25F+label.crop/128.F};
        }
        pending.pop_front();
    };
    const PackedModel model{submit,close,wait};
    bool changed=false;
    const auto prove=[&](const gpu::PackSlot& slot,Digest& key) {
        key.back()=static_cast<unsigned char>(slot.crop);
        if(changed && slot.crop==4)key[9]=1;
        return !changed || slot.crop!=28;
    };
    const auto verify=[&](PackedRows& rows,std::span<const RecognizerCall> plan) {
        for(size_t i=0;i<plan.size();++i) {
            const auto& call=plan[i];
            check(rows.gather(cache,plan,i,steps,prove,model,[]{return false;}),"packed cache schedule");
            const auto packet=rows.packet(i);
            for(int j=0;j<int(call.count);++j) {
                const auto* item=call_tokens(call,j,packet.tokens.data(),steps);
                const int crop=int(call.first)+j;
                check(packet.counts[call.slot_of[j]]==crop%2 && item->id==crop+1 &&
                      item->confidence==.25F+crop/128.F,"packed scatter preserves sample and blank score");
            }
        }
    };
    PackedRows fresh;verify(fresh,calls);
    check(submitted==2 && most==2 && closed==1 && !fresh.hits && cache.size()==32,
          "a page read for the first time queues all its planned rows before the first wait");
    submitted=0;processed.clear();changed=true;
    PackedRows partial;verify(partial,calls);
    check(submitted==1 && partial.hits==30 && processed==std::vector<int>{4,28},
          "changed labels from different calls run together without their known neighbours");
    submitted=0;processed.clear();
    PackedRows unproved;verify(unproved,calls);
    check(submitted==1 && unproved.hits==31 && processed==std::vector<int>{28},
          "an unproved label never enters the cache");
    changed=false;submitted=0;
    PackedRows restored;verify(restored,calls);
    check(!submitted && restored.hits==32,"return to the original labels does no inference");
    // One label more or less moves every later one to another place in its row.
    const auto moved=plan_recognizer_calls(widths,0,widths.size(),true,64);
    check(moved[0].layout.slot[1].offset!=calls[0].layout.slot[1].offset,"the second plan moves labels");
    PackedRows elsewhere;verify(elsewhere,moved);
    check(!submitted && elsewhere.hits==32,"a known reading fits any place in a row");
    cache.clear();
    PackedRows cancelled;
    check(!cancelled.gather(cache,calls,0,steps,prove,model,[]{return true;}) && !submitted && !cache.size() &&
          !cancelled.outstanding(),"cancel before row planning leaves no partial hits");
    PackedRows interrupted;
    check(!interrupted.gather(cache,calls,0,steps,prove,model,[&]{return submitted!=0;}) &&
          submitted==1 && !cache.size() && interrupted.outstanding()==1,
          "cancel after enqueue reports the outstanding download and caches nothing");
    pending.clear();submitted=0;
    {
        PackedRows rows;
        check(rows.gather(cache,calls,0,steps,prove,model,[]{return false;}) && rows.outstanding()==1 && pending.size()==1,
              "the first call is complete while the GPU reads the second one");
        const auto first=rows.packet(0);
        const std::vector<int> early(first.counts.begin(),first.counts.end());
        check(rows.gather(cache,calls,1,steps,prove,model,[]{return false;}) && !rows.outstanding() &&
              std::ranges::equal(rows.packet(0).counts,early),"a later batch leaves the earlier result alone");
        cache.clear();submitted=0;
    }
    const auto unkeyed=[](auto,auto&){return false;};
    for(const auto width:{1,480,1024}){
        const std::vector<int> many(641,width);
        const auto plan=plan_recognizer_calls(many,0,many.size(),true,32);
        PackedRows burst;
        most=0;
        for(size_t i=0;i<plan.size();++i){
            check(burst.gather(cache,plan,i,steps,unkeyed,model,[]{return false;}),"bounded grouped calls");
            auto result=burst.packet(i);
            for(size_t n=0;n<plan[i].count;++n)
                check(call_tokens(plan[i],int(n),result.tokens.data(),steps)->id==int(plan[i].first+n+1),
                      "token scatter survives count, call and scheduling boundaries");
        }
        check(most==std::min<size_t>(plan.size(),gpu::queued_batches) && pending.empty(),
              "the queue is full while enough batches follow, and empty at the end");
    }
    {
        // Crops that must not share a row keep one each, also when a refresh
        // reads only some of them again.
        const std::vector<int> labels(32,100);
        const auto apart=plan_recognizer_calls(labels,0,labels.size(),true,0,gpu::recognition_batch,gpu::pack_width,0,gpu::pack_width,0);
        check(apart.size()==4 && std::ranges::all_of(apart,[](const RecognizerCall& call) {
            return call.alone && call.packed && call.rows()==call.layout.slots && call.count==size_t(call.rows());}),"one crop per row in the packed form");
        cache.clear();submitted=0;
        PackedRows first;verify(first,apart);
        check(submitted==4 && !first.hits && last.rows==8 && last.slots==8,"a first read keeps the planned rows");
        submitted=0;processed.clear();changed=true;
        PackedRows again;verify(again,apart);
        check(submitted==1 && again.hits==30 && processed==std::vector<int>{4,28} && last.rows==2 && last.slots==2,
              "a refresh reads the changed crops again, each in its own row");
        changed=false;cache.clear();
        check(!calls[0].alone,"shared rows are not marked as separate");
    }
    Digest key{};
    cache.put(key,Bytes{0});
    bool rejected=false;
    try {
        PackedRows truncated;
        (void)truncated.gather(cache,calls,0,steps,prove,model,[]{return false;});
    } catch(const std::runtime_error&){rejected=true;}
    check(rejected,"truncated packed token packet rejected");

    auto a=quad(),b=a;
    b.ribbon.start=.25;
    Bytes left,right;
    describe_crop(left,a);describe_crop(right,b);
    check(left!=right,"ribbon subwindows are bound to distinct crop identities");
}

void settled_frame_contract() {
    const auto shifted=[](float by) {
        auto q=quad();
        for(int k=0;k<4;++k)q.xy[2*k]+=by;
        q.validWidth+=by!=0;
        return q;
    };
    const auto same=[](const gpu::Quad& a,const gpu::Quad& b) {
        return std::equal(std::begin(a.xy),std::end(a.xy),b.xy) && a.validWidth==b.validWidth;
    };
    SettledFrames frames;
    const auto first=shifted(0);
    auto q=first;frames.settle(q);
    check(same(q,first),"a new frame is kept as detected");
    q=shifted(.4F);frames.settle(q);
    check(same(q,first),"a slightly moved label keeps its known frame");
    q=shifted(.8F);frames.settle(q);
    check(same(q,shifted(.8F)),"small steps never add up to a stale frame");
    q=shifted(.7F);frames.settle(q);
    check(same(q,shifted(.8F)),"the nearest known frame wins");
    q=shifted(.4F);q.ribbon.valid=1;
    const auto curve=q;frames.settle(q);
    check(same(q,curve),"a curved line keeps its own fit");
    frames.clear();
    q=shifted(.4F);frames.settle(q);
    check(same(q,shifted(.4F)),"nothing survives a new cache epoch");
}

void proposal_cache_contract() {
    using namespace verified;
    Cache cache(3,4096,true); // Identical fast hints must still compare the entire digest.
    Digest a{},b{},empty{};
    b.back()=1;empty.back()=2;
    constexpr int limit=4;
    std::array<int,6> boundaries{2,1,3,2,3,2};
    std::array<gpu::Region,limit> cells{{{1,1,4,4},{2,1,4,4},{3,1,4,4}}};
    std::array<gpu::Region,limit> tall{{{11,1,4,4},{12,1,4,4}}};
    int count=3,guards=2;
    ProposalLevel first(true,3,limit,boundaries);
    check(!first.lookup(cache,&a,true) && !first.lookup(cache,&b,true) &&
          !first.lookup(cache,&empty,true),"first read plans all Tiny tiles");
    first.combine(cache,cells.data(),count,tall.data(),guards);
    check(cache.size()==3 && count==3 && guards==2,"per-tile cell, guard and empty lists are retained");

    // The middle tile changes without a usable proof. Its fresh metadata
    // must not be attributed to a neighbour or admitted under a default key.
    ProposalLevel mixed(true,3,limit,boundaries);
    check(mixed.lookup(cache,&a,true) && !mixed.lookup(cache,nullptr,true) &&
          mixed.lookup(cache,&empty,true),"unproved Tiny tiles always run");
    boundaries={1,1};
    cells={};tall={};cells[0].x=7;tall[0].x=17;count=guards=1;
    mixed.combine(cache,cells.data(),count,tall.data(),guards);
    check(count==3 && guards==2 && cells[0].x==7 && cells[1].x==1 && cells[2].x==2 &&
          tall[0].x==17 && tall[1].x==11 && cache.size()==3,"fresh and cached Tiny metadata form the complete union");

    ProposalLevel hits(true,3,limit,boundaries);
    check(hits.lookup(cache,&b,true) && hits.lookup(cache,&empty,true) &&
          hits.lookup(cache,&a,true),"all Tiny tiles can be restored in any order");
    count=guards=0;
    hits.combine(cache,cells.data(),count,tall.data(),guards);
    check(count==3 && guards==2 && cells[0].x==3 && tall[0].x==12,"all-hit level needs no fresh cells");

    const auto refused=[](auto fn){try{fn();}catch(const std::runtime_error&){return true;}return false;};
    ProposalLevel crowded(true,3,limit,boundaries);
    check(crowded.lookup(cache,&a,true) && crowded.lookup(cache,&a,true) &&
          !crowded.lookup(cache,&b,true),"a full proposal buffer leaves overflow for normal recovery");
    count=guards=1;
    check(refused([&]{crowded.combine(cache,cells.data(),count,tall.data(),guards);}),
          "combined bounds checked before copying Tiny metadata");
    ProposalLevel bad(true,3,limit,boundaries);
    check(!bad.lookup(cache,nullptr,false) && !bad.lookup(cache,nullptr,false),"invalid boundaries setup");
    boundaries={2,0,1,0};count=2;guards=0;
    check(refused([&]{bad.combine(cache,cells.data(),count,nullptr,guards);}),
          "decreasing per-tile cell counts rejected");
    check(refused([&]{(void)bad.lookup(cache,&b,false);}),"lower levels cannot restore tall guards");
    cache.clear();cache.put(a,Bytes{1});
    check(refused([&]{(void)bad.lookup(cache,&a,true);}),"truncated Tiny hit rejected");
    for(const auto n:std::array<size_t,3>{1,4,ProposalLevel::max_tiles+1}) {
        ProposalLevel skip(true,n,limit,boundaries);
        check(!skip.lookup(cache,&a,true),"single tiles or inadequate scratch use the original path");
    }
    ProposalLevel off(false,2,limit,boundaries);
    check(!off.lookup(cache,&a,true),"unverified path cannot consult Tiny entries");
}
void recognition_region_contract() {
    // More than eight crops share a packed batch. Include a repeated tile,
    // a bitset word boundary and the last column of a partial edge tile.
    std::vector<gpu::Region> regions(gpu::pack_capacity,{0,0,1,1});
    regions[8]={2016,0,64,1};
    regions.back()={2080,32,1,1};
    std::vector<size_t> leaves;
    check(regionalproof::leaves(2081,33,4,regions,leaves) &&
          leaves==std::vector<size_t>{0,63,64,131},"all packed crops contribute distinct spatial tiles");
    regions.back().width=2;
    check(!regionalproof::leaves(2081,33,4,regions,leaves),"an invalid final crop refuses the entire batch");
    regions.back().width=1;
    regions.push_back(regions.front());
    check(!regionalproof::leaves(2081,33,4,regions,leaves),"regional proof has a fixed slot bound");
    auto q=quad();q.validWidth=480;
    gpu::Region area{};
    check(regionalproof::recognizer(q,512,128,area) && area.x==8 && area.y==18 && area.width==404 && area.height==54,
          "straight sampling includes bilinear neighbours and rounding margin");
    q.ribbon.valid=true;
    check(!regionalproof::recognizer(q,512,128,area),"a degenerate curve requires fresh sampling");
    auto& g=q.ribbon;
    g.ox=16;g.oy=16;g.ux=192;g.vy=1;g.b=248;g.c=-248;g.h0=4;g.h1=2;
    // The centre of this line lies two 32px rows away from the endpoints.
    check(regionalproof::recognizer(q,512,128,area) &&
          regionalproof::leaves(512,128,4,std::span(&area,1),leaves) &&
          std::find(leaves.begin(),leaves.end(),35)!=leaves.end(),
          "curved sampling covers the vertex outside the corner bounds");
    g.start=.25;g.end=.625;
    bool bounded=regionalproof::recognizer(q,512,128,area);
    for(int u=0;u<q.validWidth;++u)for(int v=0;v<48;++v){
        const auto p=g.At((u+.5F)/q.validWidth,(v+.5F)/48);
        const int x=int(float(p.x)-.5F),y=int(float(p.y)-.5F);
        bounded=bounded && x>=area.x && x+1<area.x+area.width && y>=area.y && y+1<area.y+area.height;
    }
    check(bounded,"a curved subwindow includes all four bilinear neighbours");
    g.end=g.start;
    check(!regionalproof::recognizer(q,512,128,area),"empty curved windows cannot reuse a row");
    g.end=1;g.c=std::numeric_limits<double>::infinity();
    check(!regionalproof::recognizer(q,512,128,area),"nonfinite curve cannot reuse a row");
    q.ribbon.valid=false;q.xy[2]=std::numeric_limits<float>::quiet_NaN();
    check(!regionalproof::recognizer(q,512,128,area),"invalid geometry never authorizes recognition reuse");
}
void type_scale_contract() {
    using large_type::native_grid;
    using large_type::clear_axis;
    const okuread::Size size{2560,1440};
    std::vector<gpu::Region> text;
    for(int i=0;i<48;++i)text.push_back({30+500*(i%4),35+96*(i/4),90,12});
    check(native_grid(text,size).has_value(),"consistent large labels allow native coverage");
    check(!native_grid(std::span(text).first(23),size),"sparse evidence remains at double scale");
    const auto reject=[&](gpu::Region box) {
        auto other=text;other.front()=box;
        return !native_grid(other,size);
    };
    check(reject({10,30,30,6}) && reject({10,0,22,5}),"a small label on a sparse screen keeps full resolution");
    check(reject({10,30,30,72}),"unusual tall components veto native scale");
    check(reject({-1,20,40,10}) && reject({2560,2,1,10}) &&
        reject({0,0,1,std::numeric_limits<int>::max()}) && !native_grid(text,{2560,0}),
        "invalid proposal bounds cannot authorize a new scale");
    auto edges=text;
    edges.front()={10,okuread::tile_axis(size.height).back().origin,29,6};
    check(native_grid(edges,size).has_value(),"Tiny overlap can cut a proposal vertically");
    for(int i=0;i<5;++i)edges[i]={30,30+40*i,7,4};
    check(!native_grid(edges,size),"many short marks keep the larger scale");
    auto thin=text;
    for(auto& r:thin)r.width=22;
    check(!native_grid(thin,size),"narrow grid values remain at double scale");
    std::vector<gpu::Region> dense;
    for(int i=0;i<128;++i)dense.push_back({10+310*(i%8),20+80*(i/8),80,12});
    auto single=dense;
    single.front()={0,0,40,6};
    check(!native_grid(std::span(single).first(63),size) && native_grid(std::span(single).first(64),size),
          "a local detail pass requires at least 64 text proposals");
    const auto grid=native_grid(single,size);
    check(grid && grid->count==1 && grid->labels[0].width==40,"one exceptional label receives local detail");
    if(grid) {
        const auto patch=grid->patch(size,0);
        check(!patch.x && !patch.y && patch.width==256 && patch.height==128,"context clamps at the origin");
        large_type::NativeGrid::Detections hits{};
        check(grid->accepts(0,4,2,hits) && !grid->accepts(0,64,10,hits) &&
              grid->accepts(-1,4,2,hits),"a failed close-up preserves native coverage");
        hits[0]=true;
        check(!grid->accepts(-1,4,2,hits) && grid->accepts(-1,64,10,hits),
              "a successful close-up replaces only the matching native region");
    }
    single.back()={2520,1434,40,6};
    auto cluster=single;
    cluster[1]={48,1,40,9};
    const auto group=native_grid(cluster,size);
    check(group && group->count==3,"include slightly taller glyphs when several labels require detail");
    if(group) {
        auto shuffled=cluster;
        std::reverse(shuffled.begin(),shuffled.end());
        const auto cached=native_grid(shuffled,size);
        check(cached && cached->count==3 && cached->owner(43,4)==group->owner(43,4) &&
              cached->labels[0].x==0 && cached->labels[1].x==48 && cached->labels[2].x==2520,
              "partial reuse cannot change overlapping ownership or detail order");
        auto right=group->patch(size,2);
        check(right.width==192 && right.height==96 && right.x+right.width==size.width &&
              right.y+right.height==size.height,"smaller contexts clamp at the final source pixel");
        large_type::NativeGrid::Detections hits{};
        hits[0]=true;
        check(group->accepts(0,43,4,hits) && !group->accepts(1,43,4,hits) &&
              !group->accepts(-1,43,4,hits) && group->accepts(-1,55,4,hits) &&
              group->accepts(1,55,4,hits),"overlapping guards have one owner, with independent fallback");
    }
    for(int i=2;i<9;++i)cluster[i].height=9;
    check(native_grid(cluster,size).has_value(),"ten small boxes in 128 qualify");
    cluster[9].height=9;
    check(!native_grid(cluster,size),"apply the density ceiling to the entire enlarged set");
    auto crowded=dense;
    crowded.insert(crowded.end(),dense.begin(),dense.end());
    for(int i=0;i<16;++i) {crowded[i].height=7;crowded[i].width=48;}
    check(native_grid(crowded,size).has_value(),"bounded group at the patch limit");
    crowded[16]={80,180,26,6};
    check(!native_grid(crowded,size),"one too many detail patches requires a full pass");
    single.front()=dense.front();
    const auto last=native_grid(single,size);
    check(last && last->patch(size,0).x==size.width-256 && last->patch(size,0).y==size.height-128,
          "detail does not read past the right or bottom edge");
    const auto covers=[](const auto& tiles,int n) {
        if(tiles.empty() || tiles.front().origin!=0 || tiles.back().origin+tiles.back().valid!=n)return false;
        int previous=-1,previous_end=0;
        for(const auto& t:tiles) {
            if(t.origin<=previous || (previous>=0 && t.origin>previous_end-48) ||
               t.valid<=0 || t.padded!=tiles.front().padded || t.valid>t.padded ||
               t.padded>960 || t.padded%32 || t.origin>n-t.valid)return false;
            previous=t.origin;
            previous_end=t.origin+t.valid;
        }
        return true;
    };
    const std::array<gpu::Region,1> cut{{{886,0,23,12}}};
    const auto moved=clear_axis(cut,2560,true);
    check(covers(moved,2560) && moved.front().valid>912,
          "a wider profile can keep a word off both adjacent tile edges");
    const std::array<gpu::Region,1> label{{{889,0,140,12}}};
    const auto cropped=clear_axis(label,2560,true);
    check(covers(cropped,2560) && cropped.front().valid<886 && cropped.front().valid<cropped.front().padded,
          "shortening the valid region avoids a label across both allowed tensor boundaries");
    // Odd lengths, portrait, small panels, wide spans and solid rows.
    bool covered=true;
    for(int n=1;n<=16384;n+=17) {
        const std::array<gpu::Region,3> boxes{{{n/2,n/4,1,1},{0,0,1,1},{n-1,n-1,1,1}}};
        const std::array<gpu::Region,1> solid{{{0,0,n,n}}};
        covered=covered && covers(clear_axis(boxes,n,true),n) && covers(clear_axis(boxes,n,false),n) &&
            covers(clear_axis(solid,n,true),n);
        for(int least=2;least<=4 && n>=least*96;++least)
            covered=covered && covers(clear_axis(boxes,n,true,least),n) && int(clear_axis(solid,n,false,least).size())>=least;
    }
    check(covered,"native tile adjustment leaves full coverage, uniform shapes and at least 48 pixels of overlap");
}

void native_trial_contract() {
    using large_type::native_grid;
    using large_type::trial_grid;
    using large_type::NativeTrial;
    const okuread::Size size{2560,1440};
    // Interface text whose Tiny components stay under the strict height.
    std::vector<gpu::Region> text;
    for(int i=0;i<100;++i)text.push_back({20+250*(i%10),20+140*(i/10),60,8});
    check(!native_grid(text,size) && trial_grid(text,size),"ordinary interface text is worth a native attempt");
    check(!trial_grid(std::span(text).first(23),size),"too little evidence to judge a native attempt");
    auto broken=text;
    broken.back()={2550,20,60,8};
    check(!trial_grid(broken,size) && !trial_grid(text,{0,1440}),"invalid proposals cannot start a native attempt");
    std::vector<gpu::Region> large;
    for(int i=0;i<128;++i)large.push_back({10+310*(i%8),20+80*(i/8),80,12});
    large.front()={0,0,40,6};
    const auto strict=trial_grid(large,size);
    check(strict && strict->count==1,"a qualified native page keeps its close-ups");

    const auto detect=[](NativeTrial& trial,gpu::Region r) {
        trial.detected(float(r.x)-1,float(r.y)-1,float(r.x+r.width)+1,float(r.y+r.height)+1);
    };
    const auto read=[&](int missing) {
        NativeTrial trial(text);
        for(size_t i=size_t(missing);i<text.size();++i)detect(trial,text[i]);
        return trial.holds();
    };
    check(read(0) && read(9) && !read(10),"native scale holds until one label in eleven is missing");

    // Every label in the first tile is missing, which already decides it.
    const gpu::Region first{0,0,900,800};
    NativeTrial early(text);
    check(!early.holds_after(first,size),"a page of missing labels stops after its first tile");
    NativeTrial fine(text);
    for(const auto& r:text)if(r.x<900 && r.y<800)detect(fine,r);
    check(fine.holds_after(first,size) && !fine.holds(),"labels in later tiles are not missing yet");

    // A smaller first tile can also be bad enough, even though the page has
    // plenty of other labels. A few misses there prove nothing.
    const auto start=[&](int missing) {
        NativeTrial trial(text);
        for(const auto& r:text)if(r.x<900 && r.y<800 && missing--<=0)detect(trial,r);
        return trial.holds_after(first,size);
    };
    check(start(7) && !start(8),"a clearly unreadable start ends the attempt");
    // On a full page the start has to be well over the limit, because the
    // rest of the page may still be fine. 14 of 100 is, 13 is not.
    std::vector<gpu::Region> dense;
    for(int i=0;i<300;++i)dense.push_back({20+250*(i%10),20+40*(i/10),60,8});
    const auto dense_start=[&](int missing) {
        NativeTrial trial(dense);
        for(size_t i=size_t(missing);i<100;++i)detect(trial,dense[i]);
        return trial.holds_after({0,0,2560,444},{2560,1240});
    };
    check(dense_start(13) && !dense_start(14),"a start well over the limit ends the attempt");

    // A tile too dense for one detector pass gets smaller tiles instead.
    using large_type::native_tiles;
    const auto field=[](int count) {
        std::vector<gpu::Region> cells;
        for(int i=0;i<count;++i)cells.push_back({10+44*(i%20),10+40*(i/20),20,8});
        return cells;
    };
    const auto one=native_tiles(field(169),{900,800}),two=native_tiles(field(170),{900,800});
    check(one.columns.size()==1 && one.rows.size()==1,"a tile the detector can hold stays whole");
    check(two.columns.size()==2 && two.rows.size()==1 && two.columns[0].padded==two.columns[1].padded &&
          two.columns[1].origin+two.columns[1].valid==900,"a crowded tile is split along its longer side");
    const auto many=native_tiles(std::vector<gpu::Region>(8192,gpu::Region{400,400,20,8}),{900,800});
    check(many.columns.size()*many.rows.size()<=6,"one crowded spot cannot split the page without end");

    // A label cut by an inner tile edge waits for the neighbouring tile.
    std::vector<gpu::Region> seam(30,gpu::Region{880,100,60,8});
    NativeTrial shared(seam);
    check(shared.holds_after(first,size),"a label across an inner edge is judged last");
    detect(shared,seam.front());
    check(shared.holds(),"the neighbouring tile can still supply it");
    std::vector<gpu::Region> outer(30,gpu::Region{2,2,60,8});
    NativeTrial corner(outer);
    check(!corner.holds_after(first,size),"the edge of the screen has no neighbouring tile");

    NativeTrial partial(outer);
    partial.detected(2,2,20,10);
    partial.detected(44,2,62,10);
    check(!partial.holds(),"fragments of a label do not add up to a detection");
    partial=NativeTrial(outer);
    partial.detected(0,0,1200,12);
    check(partial.holds(),"one long line can cover several labels");
    // Icons and marks smaller than a glyph are no evidence either way.
    std::vector<gpu::Region> specks(40,gpu::Region{5,5,4,3});
    check(NativeTrial(specks).holds() && NativeTrial({}).holds(),"specks cannot fail a native page");
    std::vector<gpu::Region> ones(40,gpu::Region{5,5,3,8});
    check(!NativeTrial(ones).holds(),"a thin digit counts as a label");
}
void shrunk_scale_contract() {
    using namespace large_type;
    const okuread::Size desktop{5120,1440},small{1920,1080};
    const auto page=[](int height,int count=100) {
        std::vector<gpu::Region> text;
        for(int i=0;i<count;++i)text.push_back({20+180*(i%10),20+100*(i/10),60,height});
        return text;
    };
    check(trial_grid(page(10),desktop)->shrunk && !trial_grid(page(9),desktop)->shrunk,"only large type is read below native scale");
    check(!trial_grid(page(10),small)->shrunk && !trial_grid(page(15),small)->shrunk && trial_grid(page(16),small)->shrunk,
          "a small screen needs clearly larger type");
    check(!trial_grid(page(12),desktop,false)->shrunk,"a page that failed at two thirds continues at native scale");
    auto mixed=page(12);
    for(int i=0;i<20;++i)mixed[i].height=6;
    check(trial_grid(mixed,desktop)->shrunk,"a few small captions do not decide the scale");
    mixed[20].height=6;
    check(!trial_grid(mixed,desktop)->shrunk,"many small labels keep native scale");

    // Detector pixels cover every source pixel, whatever the remainder.
    const gpu::DetectorRegion third{{},2,3},whole{{},1},twice{{},2};
    check(third.extent(5120)==3414 && third.extent(1440)==960 && third.extent(1)==1 && whole.extent(77)==77 && twice.extent(77)==154,
          "the detector grid reaches the last source pixel");
    const std::vector<gpu::Region> boxes{{10,20,31,11},{0,0,3,3}};
    const auto scaled=detector_boxes(boxes,third);
    check(scaled[0].x==6 && scaled[0].y==13 && scaled[0].width==22 && scaled[0].height==8 && scaled[1].width==2,"scaled boxes keep their edges");
    check(detector_boxes(boxes,whole)[0].width==31,"native boxes are unchanged");
    const auto source=source_box({{600,300,900,660},2,3});
    check(source.x==900 && source.y==450 && source.width==1350 && source.height==990,"a tile maps back to source pixels");

    // The proof of a tile's source pixels includes the bilinear border.
    gpu::Region sampled{};
    check(regionalproof::detector({{600,300,928,660},2,3},5120,1440,sampled) &&
          sampled.x<=900 && sampled.y<=450 && sampled.x+sampled.width>=2292 && sampled.y+sampled.height>=1440,"a cached tile covers its source");
    check(!regionalproof::detector({{2600,300,928,660},2,3},5120,1440,sampled) && !regionalproof::detector({{0,0,64,64},1,3},640,480,sampled) &&
          !regionalproof::detector({{0,0,64,64},2,2},640,480,sampled),"unsupported scales have no proof");

    // Close-ups of the labels a pass missed.
    std::vector<gpu::Region> line{{100,100,20,10},{126,101,30,9},{400,100,20,10},{100,300,8,12}};
    NativeTrial trial(line);
    trial.detected(395,95,425,115);
    const auto missing=trial.missing();
    check(missing.size()==2 && missing[0].x==100 && missing[0].y==100 && missing[0].width==56 && missing[0].height==10 && missing[1].y==300,
          "neighbours on one line are read together");
    const auto sheets=recheck_sheets(missing,desktop,896,768);
    check(sheets.size()==1 && sheets[0].size()==2,"a few labels share one pass");
    for(const auto& patch:sheets[0]) {
        const auto& a=patch.source;const auto& c=patch.core;
        check(a.x<=c.x && a.y<=c.y && a.x+a.width>=c.x+c.width && a.y+a.height>=c.y+c.height,"a close-up includes its surroundings");
        check(patch.sheet.width>=2*a.width && patch.sheet.height>=2*a.height && patch.sheet.x+patch.sheet.width<=896 &&
              patch.sheet.y+patch.sheet.height<=768 && patch.sheet.x%32==0 && patch.sheet.y%32==0,"a close-up fits the page's tile shape");
    }
    std::vector<gpu::Region> many;
    for(int i=0;i<500;++i)many.push_back({(i%50)*100,(i/50)*140,12,12});
    size_t placed{};
    for(const auto& sheet:recheck_sheets(many,desktop,896,768)) {
        placed+=sheet.size();
        for(size_t i=0;i<sheet.size();++i)for(size_t j=0;j<i;++j) {
            const auto a=sheet[i].sheet,b=sheet[j].sheet;
            check(a.x>=b.x+b.width || b.x>=a.x+a.width || a.y>=b.y+b.height || b.y>=a.y+a.height,"close-ups never overlap");
        }
    }
    check(placed==many.size(),"every missed label gets a close-up");
    check(recheck_sheets({},desktop,896,768).empty() && recheck_sheets(std::vector<gpu::Region>{{0,0,600,10}},desktop,896,768).empty(),
          "a label too wide for a pass keeps its native reading");
}

void detection_region_contract() {
    gpu::Region area{};
    {
        // Odd portrait geometry, a partial last cell and the bilinear
        // border of a tile that starts exactly on a cell boundary.
        constexpr gpu::DetectorRegion tile{{64,64,64,62},2};
        std::array<std::uint8_t,12> edges{};
        const auto uniform=[&]{return regionalproof::uniform_detector_tile(tile,65,101,edges);};
        check(uniform(),"complete constant detector input can be skipped");
        for(size_t i=0;i<edges.size();++i) {
            edges[i]=1;
            check(uniform()==(i>=9),"any edge in a touched cell including halo keeps detection");
            edges[i]=0;
        }
        check(!regionalproof::uniform_detector_tile(tile,65,101,std::span(edges).first(11)) &&
              !regionalproof::uniform_detector_tile({{0,0,900,100},2},65,101,edges),
              "unknown map extents and invalid tiles cannot be skipped");
    }
    check(regionalproof::detector({{63,65,67,63},2},65,64,area) &&
          area.x==29 && area.y==30 && area.x+area.width==65 && area.y+area.height==64,
          "odd scaled tiles cover the left halo and clamp the right and bottom edge");
    check(regionalproof::detector({{0,0,31,33},1},400,200,area) &&
          area.x==0 && area.y==0 && area.width==33 && area.height==35,
          "native scale tiles keep neighbours across a leaf boundary");
    check(!regionalproof::detector({{1,0,130,128},2},65,64,area) &&
          !regionalproof::detector({{0,0,1,1},3},65,64,area) &&
          !regionalproof::detector({{0,0,1,1},2},std::numeric_limits<int>::max(),64,area),
          "refuse unsupported scale, dimensions and out-of-image tiles");
    for(int d:{1,2,4}){
        const int width=33+20*d+1,height=65+12*d+1;
        gpu::WindowSlot slot{33,65,0,0,21,13,d};
        check(regionalproof::window(slot,width,height,area) &&
              area.x==31 && area.y==63 && area.x+area.width==width && area.y+area.height==height,
              "seam bounds contain the final clamped sample for each divisor");
        ++slot.source_x;
        check(!regionalproof::window(slot,width,height,area),"refuse a seam starting past its final legal origin");
    }
    check(!regionalproof::window({0,0,0,0,10,10,3},128,128,area) &&
          !regionalproof::window({0,0,0,0,0,10,1},128,128,area),
          "invalid seam divisor or empty slot must force a miss");
    std::array<gpu::Region,2> sources{{{31,31,3,3},{64,64,1,1}}};
    std::vector<size_t> leaves;
    check(regionalproof::leaves(65,65,8,sources,leaves) && leaves==std::vector<size_t>{0,1,3,4,8},
          "both atlas sources and their halo pixels participate on an HDR surface");
}
// Packed recognizer planning: every crop exactly once, in order, inside one
// row with its unchanged columns, 8-pixel offsets and at least `gap` blank
// columns to the next crop; bounded rows/slots; partial final calls.
void recognition_modes_contract() {
    const auto compact_spec=compact_retries::retry_spec(true);
    const auto full_spec=compact_retries::retry_spec(false,4);
    check(full_spec.shape(2)[0]==2 && full_spec.readout_width==gpu::pack_width &&
          compact_spec.readout_width<compact_spec.input_width,"partial full-width and fixed compact retry shapes");
    bool rejected=false;
    try{(void)compact_spec.shape(1);}catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"compact retry always binds all rows");
    AnalyzeOptions opts;
    opts.pack.gap=32;
    opts.pack.compact_labels=true;
    const RecognitionPass main{.routed=true,.regional_reuse=true};
    auto diagnostic=opts;
    diagnostic.retry_parity=true;
    diagnostic.pack.medium=true;
    const auto baseline=diagnostic.cache_fields();
    check(recognition_modes(diagnostic,main).packed_retries,"parity permits a packed retry comparison");
    diagnostic.diagnosis_limit=1;
    const auto probe=recognition_modes(diagnostic,main);
    check(diagnostic.cache_fields()!=baseline && !probe.pad_retry && !probe.packed_retries,
          "tensor diagnosis requires a distinct cache identity and unpacked retries");
    diagnostic.test_bad_count=true;
    diagnostic.diagnosis_limit=0;
    check(diagnostic.cache_fields()==baseline,"fault injection must preserve warm cache identity");
    diagnostic.fast_detector_post=false;
    check(diagnostic.cache_fields()!=baseline,"legacy detector results are independent");
    const auto normal=recognition_modes(opts,main);
    check(normal.pack_labels && normal.reuse_regions && normal.share_medium,"normal fixed rows can share layout");
    for(auto field:{&AnalyzeOptions::retry_parity,&AnalyzeOptions::audit_blanks,&AnalyzeOptions::probability_evidence,
                    &AnalyzeOptions::rec_unpadded,&AnalyzeOptions::diagnostic_trace}) {
        auto experiment=opts;
        experiment.*field=true;
        const auto mode=recognition_modes(experiment,main);
        check(!mode.reuse_regions && !mode.share_medium,"evidence and unpadded runs keep independent calls");
        check(mode.pack_labels==(field==&AnalyzeOptions::diagnostic_trace),"only a trace preserves label sampling");
    }
    const auto direct=recognition_modes(opts,{.regional_reuse=true});
    check(!direct.pack_labels && !direct.reuse_regions && !direct.share_medium,"supplemental reads are Medium only");
    auto pass=main;
    pass.compact_medium=true;
    check(recognition_modes(opts,pass).compact_retries && !recognition_modes(opts,pass).pack_labels,
          "compact model owns short retries");
    opts.retry_batch=1;
    const auto serial=recognition_modes(opts,pass);
    check(!serial.retry_batched && !serial.compact_retries && serial.retry_batch_limit==gpu::recognition_batch,
          "serial reference keeps a full comparison batch");
    opts.retry_batch=4;
    const auto partial=recognition_modes(opts,pass);
    check(partial.retry_batched && !partial.pad_retry && partial.reuse_regions && !partial.share_medium,
          "partial retry batches still permit fixed primary cache rows");
    opts.buckets=true;
    pass.testing=true;
    check(!recognition_modes(opts,pass).fixed_batch && !recognition_modes(opts,pass).packed,"bucket calls keep their width");
    pass.ahead=true;
    bool refused=false;
    try{(void)recognition_modes(opts,pass);}catch(const std::runtime_error&){refused=true;}
    check(refused,"bucket runs require serial inference");
    for(int width:{compact_retries::readout_width,256,512,gpu::pack_width})
        for(int valid:{0,1,8,9,width-1,width,width+1})
            check(recognition_steps(width/8,width,valid)==(std::min(width,valid)+7)/8,"projection rounds the valid prefix up");
}

void recognition_cache_identity_contract() {
    using namespace verified;
    const std::string plan="plan";
    RecognitionIdentity id{plan,{8,3,48,1024},128,32,1024,false};
    RecognizerCall call{};
    call.count=1;
    auto q=quad();
    const auto key=[&]{return batch_descriptor({},id,call,std::span(&q,1));};
    const auto reference=key();
    id.normalize_labels=true;
    check(reference!=key(),"same crop with different label sampling cannot hit");
    id.normalize_labels=false;
    id.readout=192;
    check(reference!=key(),"CTC readout is part of recognition identity");
    id.readout=1024;
    const std::string other="different";
    check(reference!=batch_descriptor({},{other,id.shape,id.steps,id.classes,id.readout,false},call,std::span(&q,1)),
          "recognition cache binds the engine");
    q.validWidth++;
    check(reference!=key(),"cache key binds the actual sampled crop");
    std::array<int,2> counts{1,2};
    std::array<gpu::Token,4> tokens{};
    TokenPacket packet{counts,tokens};
    check(packet.sample(1,2).size()==2 && packet.sample(1,2).data()==tokens.data()+2,"retry reads its own bounded row");
    for(int n:{-1,3}) {
        counts[1]=n;
        bool refused=false;
        try{(void)packet.sample(1,2);}catch(const std::runtime_error&){refused=true;}
        check(refused,"invalid cached and fresh retry lengths fail closed");
    }
}

void retry_parity_contract() {
    std::array<Word,1> words{};
    words[0].text="a\"b\\c\n";
    check(retry_parity::quoted(words)==R"("a\"b\\c\u000a")","parity diagnostics escape text");
    auto changed=words;
    changed[0].confidence=.0009F;
    check(!retry_parity::compare(words,changed,{},{}).differs(),"small confidence differences pass");
    changed[0].confidence=.0011F;
    check(retry_parity::compare(words,changed,{},{}).confidence_failure(),"large confidence differences fail");
    changed[0].text="other";
    const std::array<gpu::Token,2> a{{{1,0,0,.9F},{2,1,1,.9F}}},b{{{1,0,0,.8F},{3,1,1,.2F}}};
    const auto token_only=retry_parity::compare(words,words,a,b);
    check(token_only.differs() && !token_only.needs_tensor_diagnosis(),"token reports do not spend a tensor probe");
    const auto result=retry_parity::compare(words,changed,a,b);
    check(result.needs_tensor_diagnosis(),"word changes trigger tensor diagnosis");
    changed=words;
    changed[0].confidence=.001F;
    const auto boundary=retry_parity::compare(words,changed,{},{});
    check(boundary.confidence_failure() && !boundary.needs_tensor_diagnosis(),"probe preserves its float threshold");
    check(!result.text_equal && !result.tokens_aligned && std::abs(result.token_delta-.1)<1e-6,
          "parity compares confidence only along the aligned prefix");
    retry_parity::Tracker off(false);
    off.compare(nullptr,1,false,quad(),words,changed,b);
    off.report(nullptr,1,1,8);
    check(!off.totals().text_differences,"disabled diagnostics never look up a reference or print");
}

void flat_retry_contract() {
    Candidate flat{};
    flat.quad={{0,0,100,0,100,20,0,20}};
    const std::array<Box,1> end{{{80,0,100,20}}};
    std::array<Word,2> words{};
    auto& line=words.front();
    line.text="test";
    line.quad={0,0,55,0,55,20,0,20};
    line.geometry_valid=true;
    line.confidence=.95F;
    check(!flat_retry::needed(flat,{},{}),"flat retry requires detector authorization");
    flat.recognition_retry=true;
    check(!flat_retry::needed(flat,words,{}),"coverage at 55 percent qualifies ordinary band");
    check(flat_retry::needed(flat,words,end),"unread source at the end still needs a retry");
    auto& part=words.back();
    part=line;
    part.geometry_valid=false;
    part.quad={80,0,85,0,85,20,80,20};
    check(!flat_retry::needed(flat,words,end),"a quarter of the source with readable text is sufficient");
    part.needs_verification=true;
    check(flat_retry::needed(flat,words,end),"uncertain words cannot account for a missing piece");
    flat.fragment_retry=true;
    check(flat_retry::needed(flat,words,{}),"fragments can recover a missing whole-word span");
    flat.fragment_retry=false;
    line.quad={0,0,100,0,100,41,0,41};
    check(flat_retry::needed(flat,words,{}),"a title cannot account for small covered text");
    line.quad={0,0,100,0,100,20,0,20};
    const std::vector<std::array<float,8>> end_frame{{80,0,100,0,100,20,80,20}};
    veto_unsupported_geometry(words,end_frame);
    check(!line.geometry_valid && line.confidence==.95F && line.text=="test" && flat_retry::needed(flat,words,{}),
          "unsupported painting preserves reading but no longer proves coverage");
    const auto opposite=reversed_crop(flat.quad);
    check(opposite && flat_retry::same_reversed_line(flat.quad,*opposite) &&
          !flat_retry::same_reversed_line(flat.quad,flat.quad),"inverted flat retry requires matching reversed line");
    flat.clipped=true;
    flat.seam_group=1;
    flat.cut=seam_cut_top;
    auto split=flat;
    split.cut=seam_cut_bottom;
    check(opposing_tile_cuts(flat,split) && !opposing_tile_cuts(flat,flat),"seam witnesses need opposite cut edges");
    split.seam_window=true;
    check(!opposing_tile_cuts(flat,split),"a verified window cannot serve as a clipped tile witness");
    split.seam_window=false;
    split.seam_group=2;
    check(!opposing_tile_cuts(flat,split),"an unrelated seam cannot suppress a reading");
    const std::vector<std::vector<gpu::Quad>> choices{{flat.quad}};
    const Box unrelated{5,0,30,10};
    const std::array<float,8> unrelated_frame{5,0,30,0,30,10,5,10};
    std::vector<std::array<float,8>> blocks{end_frame.front(),unrelated_frame};
    std::vector<Candidate> fallback;
    Index index;
    index.add(unrelated,42);
    prune_replaced_fallbacks(fallback,index,blocks,end_frame,choices,{false});
    check(blocks.size()==2 && index.nearby(unrelated).empty(),"tile choice retains vetoes and rebuilds spatial index");
    prune_replaced_fallbacks(fallback,index,blocks,end_frame,choices,{true});
    check(blocks.size()==1 && blocks.front()==unrelated_frame,"window choice removes only a covered cut veto");

    // Tilted multi-line overlap contracts: share_text_band, collect, collect_word,
    // split_stylized_line, flat_retry, veto/prune, seam_windows, seam_window_overlaps_curve.
    const auto rotated=[](float cx,float cy,float w,float h,float degrees) {
        const float r=degrees*3.14159265F/180.F;
        const float ux=std::cos(r),uy=std::sin(r),vx=-uy,vy=ux;
        const float hw=w*.5F,hh=h*.5F;
        gpu::Quad q{};
        const float pts[8]{
            cx-hw*ux-hh*vx,cy-hw*uy-hh*vy,
            cx+hw*ux-hh*vx,cy+hw*uy-hh*vy,
            cx+hw*ux+hh*vx,cy+hw*uy+hh*vy,
            cx-hw*ux+hh*vx,cy-hw*uy+hh*vy,
        };
        std::copy(std::begin(pts),std::end(pts),q.xy);
        q.score=.95F;
        q.validWidth=std::max(1,static_cast<int>(std::ceil(48.F*w/std::max(1.F,h))));
        return q;
    };
    const auto as_array=[](const gpu::Quad& q) {
        std::array<float,8> out{};
        std::copy(std::begin(q.xy),std::end(q.xy),out.begin());
        return out;
    };
    // 1. share_text_band and collect on tilted lines, duplicates, level text, half-height cuts, disjoint 45-deg baseline.
    const float r8=8.F*3.14159265F/180.F,r45=45.F*3.14159265F/180.F,r3=3.F*3.14159265F/180.F;
    const auto tilt_a=rotated(300,200,360,20,8.F);
    const auto tilt_b=rotated(300-24.F*std::sin(r8),200+24.F*std::cos(r8),360,20,8.F);
    check(!share_text_band(tilt_a,tilt_b) && !share_text_band(tilt_b,tilt_a),
          "neighbouring tilted lines do not share a text band");
    for(bool rev:{false,true}) {
        std::vector<Candidate> list;Index idx;
        Candidate ca{},cb{};
        ca.quad=rev?tilt_b:tilt_a;cb.quad=rev?tilt_a:tilt_b;
        collect(list,idx,ca,true);collect(list,idx,cb,true);
        check(list.size()==2,"collect keeps neighbouring tilted lines apart in both arrival orders");
    }
    const auto dup_a=rotated(300,300,160,20,45.F);
    const auto dup_b=rotated(300+50.F*std::cos(r45),300+50.F*std::sin(r45),160,20,45.F);
    check(share_text_band(dup_a,dup_b) && compatible_detection_frames(dup_a,true,dup_b,true) &&
          compatible_detection_frames(dup_b,true,dup_a,true),
          "overlapping tile duplicates of one tilted line still join");
    for(bool rev:{false,true}) {
        std::vector<Candidate> list;Index idx;
        Candidate ca{},cb{};
        ca.quad=rev?dup_b:dup_a;ca.edge=true;
        cb.quad=rev?dup_a:dup_b;cb.edge=true;
        collect(list,idx,ca,true);collect(list,idx,cb,true);
        check(list.size()==1,"collect joins overlapping tile duplicates of one tilted line in both orders");
    }
    const gpu::Quad lvl_a{{100,100,300,100,300,124,100,124}},lvl_b{{120,102,320,102,320,126,120,126}};
    const gpu::Quad lvl_c{{100,128,300,128,300,152,100,152}};
    check(share_text_band(lvl_a,lvl_b) && compatible_detection_frames(lvl_a,false,lvl_b,false) &&
          !share_text_band(lvl_a,lvl_c) && !compatible_detection_frames(lvl_a,false,lvl_c,false),
          "level text merge behavior is unchanged");
    const gpu::Quad half_t{{100,344,500,344,500,384,100,384}},half_b{{100,360,500,360,500,400,100,400}};
    const auto tilted_ht=rotated(300,364,400,34,3.F);
    const auto tilted_hb=rotated(300-12.F*std::sin(r3),364+12.F*std::cos(r3),400,34,3.F);
    check(share_text_band(half_t,half_b) && compatible_detection_frames(half_t,true,half_b,true) &&
          share_text_band(tilted_ht,tilted_hb) && compatible_detection_frames(tilted_ht,true,tilted_hb,true),
          "half-height pieces cut along length still join for level and small-tilt text");
    const auto same45_big=rotated(200,200,100,48,45.F);
    const auto same45_small=rotated(200+60.F*std::cos(r45),200+60.F*std::sin(r45),15,25,45.F);
    check(share_text_band(same45_big,same45_small) &&
          !compatible_detection_frames(same45_big,false,same45_small,false) &&
          !compatible_detection_frames(same45_small,false,same45_big,false),
          "disjoint 45-deg interior detections on one baseline do not falsely merge");
    auto nan_quad=lvl_a;nan_quad.xy[4]=std::numeric_limits<float>::quiet_NaN();
    check(!share_text_band(lvl_a,nan_quad) && !compatible_detection_frames(lvl_a,false,nan_quad,false),
          "non-finite corners fail closed in share_text_band and compatible_detection_frames");

    // 2. collect_word keeps neighbouring tilted words (identical, different long, fallback) apart.
    const float r40=40.F*3.14159265F/180.F,r15=15.F*3.14159265F/180.F;
    const auto wq_a=rotated(300,300,180,20,40.F);
    const auto wq_b=rotated(300-24.F*std::sin(r40),300+24.F*std::cos(r40),180,20,40.F);
    std::vector<Word> steep_words;Index steep_idx;
    Word wa{},wb{};
    wa.text="Administration";wa.quad=as_array(wq_a);wa.confidence=.98F;wa.line=1;
    wb.text="Implementation";wb.quad=as_array(wq_b);wb.confidence=.97F;wb.line=2;
    collect_word(steep_words,steep_idx,wa);collect_word(steep_words,steep_idx,wb);
    check(steep_words.size()==2 && !steep_words[0].needs_verification && !steep_words[1].needs_verification,
          "collect_word preserves neighbouring 40-deg long words without conflict");
    std::vector<Word> same_words;Index same_idx;
    Word sw1{},sw2{};
    sw1.text="Saturday";sw1.quad=as_array(rotated(200,200,140,20,15.F));sw1.confidence=.98F;
    sw2.text="Saturday";sw2.quad=as_array(rotated(200-24.F*std::sin(r15),200+24.F*std::cos(r15),140,20,15.F));sw2.confidence=.97F;
    collect_word(same_words,same_idx,sw1);collect_word(same_words,same_idx,sw2);
    check(same_words.size()==2,"collect_word preserves identical words on neighbouring 15-deg lines");

    // 3. split_stylized_line rejects vertically separated tilted lines while keeping chevron labels.
    Candidate st_a{},st_b{},ch_a{},ch_b{};
    st_a.quad=rotated(100,100,150,20,15.F);st_b.quad=rotated(230,100,150,20,25.F);
    ch_a.quad=rotated(100,100,120,24,-7.F);ch_b.quad=rotated(210,100,120,24,7.F);
    check(!split_stylized_line(st_a,st_b) && split_stylized_line(ch_a,ch_b),
          "split_stylized_line separates tilted neighbouring lines while keeping split stylized labels");

    // 4. flat_retry::same_reversed_line, veto/prune, seam_window_overlaps_curve, seam_windows on tilted lines.
    const float r35=35.F*3.14159265F/180.F;
    const auto fl_a=rotated(400,400,400,20,35.F);
    const auto fl_b=rotated(400-24.F*std::sin(r35),400+24.F*std::cos(r35),400,20,35.F);
    const auto fl_a_rev=reversed_crop(fl_a),fl_b_rev=reversed_crop(fl_b);
    check(fl_a_rev && fl_b_rev && flat_retry::same_reversed_line(fl_a,*fl_a_rev) &&
          !flat_retry::same_reversed_line(fl_a,*fl_b_rev),
          "same_reversed_line distinguishes neighbouring tilted lines");
    Word own1{};
    own1.text="Administration";own1.confidence=.99F;own1.geometry_valid=true;
    own1.quad=as_array(rotated(400-95.F*std::cos(r35),400-95.F*std::sin(r35),185,20,35.F));
    std::vector<Word> vw{own1};
    const std::array<std::array<float,8>,1> nbr_unsup{as_array(fl_b)};
    veto_unsupported_geometry(vw,nbr_unsup);
    check(vw[0].geometry_valid,"veto_unsupported_geometry preserves neighbouring tilted word geometry");
    // A refused curve across the left and top display edges. Its corners were
    // pulled back one by one, which leaves visible ink outside the frame.
    const gpu::Quad at_edge{{60,0,260,140,180,220,0,20}};
    Word covered{};covered.text="Edge";covered.confidence=.99F;covered.geometry_valid=true;
    covered.quad={123,29,147,29,147,40,123,40};
    for(const bool cut:{false,true}) {
        std::vector<Word> edge_words{covered};
        const std::array<std::array<float,8>,1> frame{protected_frame(at_edge,cut)};
        veto_unsupported_geometry(edge_words,frame);
        check(edge_words[0].geometry_valid!=cut,"a tilted frame cut by the display edge protects its upright box");
    }
    std::vector<std::array<float,8>> q_unsup{as_array(fl_b),as_array(fl_a)};
    const std::array<std::array<float,8>,2> q_cut{as_array(fl_b),as_array(fl_a)};
    const std::vector<std::vector<gpu::Quad>> q_choices{{fl_a}};
    std::vector<Candidate> q_fb;Index q_idx;
    prune_replaced_fallbacks(q_fb,q_idx,q_unsup,q_cut,q_choices,{true});
    check(q_unsup.size()==1 && q_unsup[0]==as_array(fl_b),
          "prune_replaced_fallbacks retains neighbouring tilted unsupported veto");
    check(!seam_window_overlaps_curve(fl_b,fl_a) && seam_window_overlaps_curve(fl_a,fl_a),
          "seam_window_overlaps_curve ignores disjoint neighbouring tilted curve");
    std::vector<SeamCut> tilted_cuts;
    for(int i=0;i<6;++i) {
        const auto q=rotated(280.F+i*240.F,366.F,280.F,42.F,20.F);
        const auto b=bounds(q.xy);
        tilted_cuts.push_back({b.left,b.top,b.right,b.bottom,42.F,true,as_array(q)});
    }
    const auto sw=seam_windows(tilted_cuts,1920,1080,832,768);
    check(sw.size()==6 && std::all_of(sw.begin(),sw.end(),[](const SeamWindow& w){return w.divisor==1;}),
          "seam_windows keeps well-separated tilted lines in separate divisor-1 windows");
    // Pieces of one line form one group in any order, also when the piece
    // that connects the others comes last.
    std::vector<SeamCut> chain;
    for(const int i:{0,2,3,1}) {
        const auto q=rotated(300.F+i*120.F,400.F+i*120.F*std::tan(20.F*3.14159265F/180.F),140.F,42.F,20.F);
        const auto b=bounds(q.xy);
        chain.push_back({b.left,b.top,b.right,b.bottom,42.F,true,as_array(q)});
    }
    check(seam_windows(chain,1920,1080,832,768).size()==1,"seam_windows joins a chain of touching tilted pieces");
}

void recognition_schedule_contract() {
    std::vector<gpu::Quad> crops(5);
    const auto set=[&](size_t i,int width_px,float h) {
        crops[i]={{0,0,100,0,100,h,0,h}};
        crops[i].validWidth=width_px;
    };
    set(0,40,20); set(1,40,49); set(2,120,48); set(3,95,25); set(4,400,48);
    auto sampled=crops;
    sampled[2].validWidth=100;
    AnalyzeOptions opts;
    opts.pack.gap=32;
    opts.pack.small_runs=true;
    const RecognitionPass pass{.routed=true,.testing=true};
    auto plan=plan_recognition(crops,sampled,1,recognition_modes(opts,pass),opts.pack);
    check(plan.order==std::vector<size_t>{0,2,3,4,1} && plan.calls.size()==2 &&
          plan.calls[0].first==1 && plan.calls[0].packed && plan.calls[1].first==4,
          "fallback keeps prefix and orders Small before a direct tail");
    check(plan.append_speculative(5,65) && plan.order==std::vector<size_t>{0,2,3,4,5,1} &&
          plan.calls.size()==2 && plan.calls[1].first==5 && plan.calls[0].count==4,
          "speculation shifts the direct tail without an extra call");
    check(!plan.append_speculative(5,30),"a speculative source cannot be inserted twice");
    opts.pack.medium=true;
    auto all_packed=plan_recognition(crops,sampled,1,recognition_modes(opts,pass),opts.pack);
    check(all_packed.calls.back().packed && !all_packed.append_speculative(5,65) && all_packed.order.size()==5,
          "a packed Medium tail can never accept a speculative Small row");
    opts.pack.medium=false;
    opts.buckets=true;
    const auto bucketed=plan_recognition(crops,sampled,1,recognition_modes(opts,pass),opts.pack);
    check(bucketed.order==std::vector<size_t>{0,2,3,1,4} && bucketed.calls.size()==3 &&
          bucketed.calls.back().width==512,"bucket routing keeps equal-width model runs stable");
    opts.buckets=false;
    auto direct=plan_recognition(crops,crops,0,recognition_modes(opts,{}),opts.pack);
    check(direct.order.empty() && !direct.append_speculative(5,40),"unrouted calls use source order directly");
    // A Small run that must not share rows uses the packed form with a row per
    // crop, so that a refresh can keep single readings.
    opts.pack.small_runs=false;
    auto apart=plan_recognition(crops,sampled,1,recognition_modes(opts,{.routed=true,.regional_reuse=true}),opts.pack);
    check(apart.order==std::vector<size_t>{0,2,3,4,1} && apart.calls.size()==2 && apart.calls[0].alone &&
          apart.calls[0].packed && apart.calls[0].count==3 && apart.calls[0].rows()==3 &&
          !apart.calls[1].packed && !apart.append_speculative(5,65),"one row per Small crop, ordinary Medium calls");
    const auto whole=plan_recognition(crops,sampled,1,recognition_modes(opts,{.routed=true}),opts.pack);
    check(whole.order==apart.order && whole.calls.size()==2 && !whole.calls[0].packed && !whole.calls[0].alone &&
          whole.calls[0].count==3,"without saved readings the run keeps its ordinary calls");
}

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
    // Check the exact run boundaries and guard against a rounded-down mean.
    std::vector<int> labels(96,64);
    const auto tiny_labels=label_packing(labels);
    check(!label_packing(std::span(labels).first(63)).columns && label_packing(std::span(labels).first(64)).gap==40 &&
          label_packing(std::span(labels).first(95)).gap==40 && tiny_labels.columns==1024 && tiny_labels.gap==16,
          "very short runs must meet both the count and width requirements");
    const auto tiny_calls=plan_recognizer_calls(labels,0,labels.size(),true,tiny_labels.gap);
    check(valid(tiny_calls,labels,0,labels.size(),tiny_labels.gap,8) && tiny_calls.size()<labels.size()/8,
          "narrow label rows preserve source geometry and order");
    ++labels.back();
    check(label_packing(labels).gap==40,"expanded codes qualify for the larger separator");
    labels.assign(94,96);
    const auto codes=label_packing(labels);
    const auto code_calls=plan_recognizer_calls(labels,0,labels.size(),true,codes.gap);
    check(codes.columns==1024 && codes.gap==40 && valid(code_calls,labels,0,labels.size(),codes.gap,8) &&
          code_calls.size()==2,"expanded codes keep five steps of context and a partial last call");
    ++labels.back();
    check(label_packing(labels).gap==48,"one column over the code budget uses compact-label spacing");
    labels.assign(94,80);
    labels[1]=128;
    check(label_packing(labels).gap==40,"one label can fill an eighth of the row");
    ++labels[1];
    check(!label_packing(labels).columns,"a single wide outlier prevents short-run packing");
    labels.assign(128,96);
    check(label_packing(std::span(labels).first(127)).gap==40 && label_packing(labels).columns==1024 &&
          label_packing(labels).gap==64,"mid-sized groups need 128 labels and space for eight CTC steps");
    --labels.front();
    check(label_packing(labels).gap==48,"one shorter label does not prevent compact-label packing");
    labels.assign(100,256);
    std::fill_n(labels.begin(),10,80);
    auto compact=label_packing(labels);
    auto compact_calls=plan_recognizer_calls(labels,0,labels.size(),true,compact.gap);
    check(compact.gap==48 && compact.columns==1024 && valid(compact_calls,labels,0,labels.size(),compact.gap,8)
          && compact_calls.size()<5,"compact widths qualify at exactly nine in ten and keep all the outliers");
    ++labels.back();
    check(!label_packing(labels).columns,"a mixed page lacks enough medium-width labels");
    labels.assign(128,80);
    check(!label_packing(labels).columns,"mid-sized groups of isolated glyphs remain independent");
    labels.assign(191,192);
    check(label_packing(labels).columns==1024,"four compact labels and their separators can fill one row");
    ++labels.back();
    check(label_packing(labels).gap==48,"compact groups can exceed the mixed-run average");
    labels.assign(192,288);
    check(!label_packing(std::span(labels).first(191)).columns && label_packing(labels).columns==768,
          "mixed label packing begins at 192 Small crops");
    ++labels.back();
    check(!label_packing(labels).columns,"one column over the mixed budget stays unpacked");
    --labels.front();
    check(label_packing(labels).columns,"label qualification uses the entire run");
    labels.assign(255,208);
    check(label_packing(labels).columns==1024,"short labels can fill a row");
    ++labels.back();
    const auto mixed=label_packing(labels);
    check(mixed.columns==768 && mixed.gap==48,"wider labels receive a lower per-row budget");
    const auto label_calls=plan_recognizer_calls(labels,0,labels.size(),true,mixed.gap,
                                                 gpu::recognition_batch,gpu::pack_width,0,mixed.columns);
    check(valid(label_calls,labels,0,labels.size(),mixed.gap,8) && label_calls.size()<labels.size()/8 &&
          std::all_of(label_calls.begin(),label_calls.end(),[](const auto& call){return call.packed && call.gap==48;}),
          "mixed labels preserve crop order and record the effective gap");
    labels.push_back(128);
    check(!label_packing(labels).columns,"existing 256-crop packing is separate");
    check(!label_packing(std::vector<int>(220,360)).columns,"long phrases keep their independent rows");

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
    display_lettering_contract();
    fragmented_column_contract();
    caption_spacing_contract();
    vertical_label_contract();
    cut_word_contract();
    compact_retry_contract();
    label_retry_contract();
    type_scale_contract();
    native_trial_contract();
    shrunk_scale_contract();
    medium_tail_contract();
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
    {
        gpu::Quad full{},first{},last{};
        const auto set_box=[](gpu::Quad& q,float left,float right) {
            const float pts[]{left,20,right,20,right,40,left,40};
            std::copy_n(pts,8,q.xy);
        };
        set_box(full,10,54);set_box(first,11,19);set_box(last,45,53);
        auto short_word=fragment,long_word=whole;
        short_word.text="8";long_word.text="808";
        short_word.quad={11,20,19,20,19,40,11,40};
        long_word.quad={16,20,48,20,48,40,16,40};
        const auto clipped=[&](unsigned cut){
            return clipped_fragment_of_word(short_word,first,true,long_word,full,false,cut);
        };
        check(clipped(seam_cut_right),"a cut prefix overlaps the first character even when CTC begins inside the glyph");
        check(!clipped(seam_cut_left) && !clipped(seam_cut_top) && !clipped(seam_cut_bottom) &&
              !clipped(seam_cut_right|seam_cut_top) && !clipped(0),"the known cut must face the rest of the word");
        long_word.quad[4]=std::numeric_limits<float>::quiet_NaN();
        check(!clipped(seam_cut_right),"missing decoded corner cannot demonstrate an overlapping prefix");
        long_word.quad[4]=48;
        full.xy[4]=9;
        check(!clipped(seam_cut_right),"folded detector window cannot prove a prefix");
        full.xy[4]=54;
        first.xy[4]=first.xy[6];
        check(!clipped(seam_cut_right),"zero length detector edge cannot prove a prefix");
        first.xy[4]=19;
        short_word.quad[4]=10;
        check(!clipped(seam_cut_right),"self-intersecting glyph cannot authorize deletion");
        short_word.quad[4]=19;
        long_word.text="088";check(!clipped(seam_cut_right),"a repeated number elsewhere cannot erase a preceding digit");
        long_word.text="808";short_word.reading_fallback=true;
        check(!clipped(seam_cut_right),"a text-only fallback cannot prove a glyph overlap");
        short_word.reading_fallback=false;short_word.confidence=1;
        check(!clipped(seam_cut_right),"a weaker whole reading cannot remove a glyph");
        short_word.confidence=fragment.confidence;
        set_box(first,5,13);
        check(!clipped(seam_cut_right),"an adjacent shortcut survives even if its decoded box touches the word");
        set_box(first,11,19);
        short_word.quad={5,20,13,20,13,40,5,40};
        check(!clipped(seam_cut_right),"both the detector region and decoded glyph must overlap");
        short_word.quad={45,20,53,20,53,40,45,40};
        check(clipped_fragment_of_word(short_word,last,true,long_word,full,false,seam_cut_left),
              "a duplicate suffix uses the opposite cut");
    }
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
        auto q=quad();gpu::SetCutEdges(q,edge&gpu::window_cut_left,edge&gpu::window_cut_right);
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
    recognition_modes_contract();
    recognition_cache_identity_contract();
    retry_parity_contract();
    flat_retry_contract();
    recognition_schedule_contract();
    packing_plan_contract();
    recognition_region_contract();
    detection_region_contract();
    proposal_cache_contract();
    packed_row_cache_contract();
    settled_frame_contract();
    std::printf("{\"event\":\"recognition_word_contract\",\"passed\":%s,\"assertions\":%d,\"failures\":%d}\n",failures?"false":"true",assertions,failures);
    return failures?1:0;
}
