#include "drawing_blocks.hpp"
#include "best_effort_source.hpp"
#include "reading_document.hpp"
#include "retained_overlay.hpp"
#include <okuread/prototype/orientation.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numeric>
#include <set>
#include <source_location>
using namespace okuread::reading_fixture;
int main()
{
    unsigned checks{};
    const auto check = [&](bool okay, std::source_location at = std::source_location::current()) {
        ++checks;
        if (!okay)
        {
            std::fprintf(stderr, "native reading block check %u failed at line %u\n", checks, at.line());
            throw std::runtime_error("Native reading block contract failed.");
        }
    };
    const SourceBox monitor{-1920, -1080, 1920, 1080};
    const auto line = [&](int x, int y, int width, int height, const okuread::text_unit *text) {
        return SourceLine{monitor, {{{x, y, width, height}, text}}};
    };
    try
    {
        {
            // Shuffled fragments on a left monitor. Word centres rise or
            // fall by one ink height or more over a long line, even at 1°.
            const auto tilted_page=[&](int rise,int columns) {
                SourceLines page;
                for(int c=columns-1;c>=0;--c)for(int r=2;r>=0;--r) {
                    const int dy=std::abs(rise);
                    auto part=line(-1800+60*c,-850+(24+dy)*r+rise*c,54,16+dy,
                                   r==0?OKUREAD_TEXT("red"):r==1?OKUREAD_TEXT("green"):OKUREAD_TEXT("blue"));
                    auto& word=part.words.front();
                    word.text+=okuread::text_number(c);
                    if(r==1) {
                        word.drawing=SourceWord::Drawing::approximate;
                        word.reading_box=word.box;
                    } else {
                        word.has_quad=true;
                        if(dy>2)word.drawing=SourceWord::Drawing::tilted;
                        const float top=static_cast<float>(std::max(0,-rise)),end=top+static_cast<float>(rise);
                        word.quad={0,top,54,end,54,end+16,0,top+16};
                    }
                    page.lines.push_back(std::move(part));
                }
                return page;
            };
            for(const int rise:{1,-2,8,-20}) {
                const int columns=std::abs(rise)<=2?18:5;
                const auto page=decode_source_lines(encode_source_lines(tilted_page(rise,columns)));
                const auto rows=reading_blocks(page);
                check(rows.size()==3);
                const auto drawings=drawing_blocks(page,rows);
                // Drawing can pack several native rows in one allocation.
                std::set<std::size_t> drawn;
                for(const auto& drawing:drawings)for(auto i:drawing.lines) {
                    check(drawn.insert(i).second);
                    check(same_monitor(united(drawing.bounds,page.lines[i].bounds()),drawing.bounds));
                }
                check(drawn.size()==page.lines.size());
                okuread::text_string expected=OKUREAD_TEXT("Monitor 1\n");
                for(std::size_t r=0;r<rows.size();++r) {
                    const auto& row=rows[r];
                    check(row.lines.size()==static_cast<std::size_t>(columns) && row.targets.size()==row.lines.size());
                    for(std::size_t c=0;c<row.lines.size();++c) {
                        const auto index=page.lines.size()-1-3*c-r;
                        const auto& word=page.lines[index].words.front();
                        check(row.lines[c]==index && same_monitor(row.targets[c],word.box));
                        if(c)expected+=OKUREAD_TEXT(' ');
                        expected+=word.text;
                    }
                    expected+=OKUREAD_TEXT('\n');
                }
                check(block_reading_text(page,{{monitor,{}}})==expected+OKUREAD_TEXT('\n'));
            }
            // A backend without an ink-fit pass has only the detector's
            // direction. It gives the same rows and never a drawn quad.
            const auto unmeasured=[](SourceLines page) {
                for(auto& part:page.lines)for(auto& word:part.words) {
                    if(word.has_quad) {
                        const auto& q=word.quad;
                        word.reading_axis={q[2]-q[0],q[3]-q[1],std::hypot(q[6]-q[0],q[7]-q[1])};
                    }
                    word.has_quad=false;
                    word.quad={};
                    word.drawing=SourceWord::Drawing::approximate;
                    word.reading_box=word.box;
                }
                return page;
            };
            for(const int rise:{1,-2,8,-20}) {
                const auto measured=tilted_page(rise,std::abs(rise)<=2?18:5);
                const auto source=unmeasured(measured);
                const auto page=decode_source_lines(encode_source_lines(source));
                check(block_reading_text(page,{{monitor,{}}})==block_reading_text(measured,{{monitor,{}}}));
                for(std::size_t i=0;i<page.lines.size();++i) {
                    const auto& word=page.lines[i].words.front();
                    check(!word.has_quad && word.quad==std::array<float,8>{} && word.can_draw() &&
                          word.reading_axis==source.lines[i].words.front().reading_axis &&
                          same_monitor(word.reading_box,word.box));
                }
            }
            for(const auto& broken:std::array<std::array<float,3>,4>{{
                    {0,0,16},{70000,0,16},{54,std::numeric_limits<float>::quiet_NaN(),16},
                    {54,0,std::numeric_limits<float>::infinity()}}}) {
                auto page=unmeasured(tilted_page(8,1));
                page.lines[1].words.front().reading_axis=broken;
                bool refused=false;
                try {
                    (void)decode_source_lines(encode_source_lines(page));
                } catch(const std::runtime_error&) {
                    refused=true;
                }
                check(refused);
            }
            // Even unanimous two-degree quad noise is not a tilted page
            // when the boxes still line up horizontally.
            auto upright=tilted_page(2,12);
            for(auto& part:upright.lines) {
                auto& word=part.words.front();
                word.box.y-=2*((word.box.x+1800)/60);
                if(word.is_approximate())word.reading_box=word.box;
            }
            const auto noisy=block_reading_text(upright,{{monitor,{}}});
            for(auto& part:upright.lines) {
                auto& word=part.words.front();
                if(word.has_quad)word.quad={0,0,54,0,54,18,0,18};
            }
            check(block_reading_text(upright,{{monitor,{}}})==noisy);

            // A displaced fallback keeps its drawing and target, but
            // belongs at the original centre even when that box is covered.
            auto displaced=tilted_page(8,5);
            auto& moved=displaced.lines[7].words.front();
            const auto original=moved.box;
            moved.drawing=SourceWord::Drawing::approximate_separate;
            moved.box.y+=100;
            const auto drawn=moved.box;
            displaced.lines.push_back(line(original.x,original.y,original.width,original.height,OKUREAD_TEXT("other")));
            const auto groups=reading_blocks(displaced);
            const auto middle=std::find_if(groups.begin(),groups.end(),[](const auto& group) {
                return group.text==OKUREAD_TEXT("green0 green1 green2 green3 green4");
            });
            check(middle!=groups.end() && middle->lines.size()==5 && middle->lines[2]==7);
            check(same_monitor(middle->targets[2],drawn));
            check(same_monitor(united(middle->bounds,original),middle->bounds));

            // The same word on two lines of a 40-degree sign. The boxes share
            // most of their area, but the second word has its own ink. A box
            // on the first word's line is still a second reading of it.
            for(const bool below:{true,false}) {
                SourceLines sign;
                sign.lines.push_back(line(-1500,-800,108,96,OKUREAD_TEXT("Saturday")));
                auto& first=sign.lines.front().words.front();
                first.has_quad=true;
                first.drawing=SourceWord::Drawing::tilted;
                first.quad={0,77.5F,92,.4F,107.4F,18.8F,15.4F,95.9F};
                auto copy=line(-1500,-704,108,22,OKUREAD_TEXT("Saturday"));
                auto& second=copy.words.front();
                second.drawing=SourceWord::Drawing::approximate_separate;
                second.reading_box=below?SourceBox{-1481,-778,108,96}:SourceBox{-1497,-803,108,96};
                sign.lines.push_back(std::move(copy));
                const auto text=block_reading_text(sign,{{monitor,{}}});
                const okuread::text_string word=OKUREAD_TEXT("Saturday");
                const auto at=text.find(word);
                check(at!=text.npos && (text.find(word,at+1)!=text.npos)==below);
                check(word_is_drawn(sign,1,0)==below);
            }
            // The last word of an arc leans a little. A loose box around all
            // of it is another reading of that word, though centred below it.
            {
                SourceLines arc;
                arc.lines.push_back(line(-1500,-800,72,36,OKUREAD_TEXT("moon")));
                auto& moon=arc.lines.front().words.front();
                moon.has_quad=true;
                moon.drawing=SourceWord::Drawing::tilted;
                moon.quad={0,12.5F,68.6F,.5F,72,23.9F,1.2F,35.9F};
                arc.lines.push_back({});
                const auto reread=[&](okuread::text_view text,SourceBox box) {
                    arc.lines.back()=line(-1500,-700,81,40,text.data());
                    auto& loose=arc.lines.back().words.front();
                    loose.drawing=SourceWord::Drawing::approximate_separate;
                    loose.reading_box=box;
                    return block_reading_text(arc,{{monitor,{}}})==OKUREAD_TEXT("Monitor 1\nmoon\n\n");
                };
                check(reread(OKUREAD_TEXT("moo"),{-1499,-851,81,102}));
                // One letter too many, and a box that misses part of the word.
                check(reread(OKUREAD_TEXT("moonn"),{-1499,-834,81,70}));
                check(reread(OKUREAD_TEXT("moon"),{-1491,-836,81,72}));
                // Centred as far away as the next line, but nearly three times
                // as tall as a word of that line would be.
                check(reread(OKUREAD_TEXT("moon"),{-1505,-802,84,96}));
            }
            // A loose box around a steep word is not the next line either. It is
            // neither read nor drawn: with one letter too many, with a misread
            // letter, or around a long word. A box that reaches well past the
            // word can hold more text, so it is read, but not drawn either.
            for(const auto& [text,box]:{std::pair{okuread::text_view(OKUREAD_TEXT("Saturdayy")),SourceBox{-1500,-800,127,120}},
                                       std::pair{okuread::text_view(OKUREAD_TEXT("Satvrday")),SourceBox{-1500,-800,126,140}},
                                       std::pair{okuread::text_view(OKUREAD_TEXT("Saturd0y")),SourceBox{-1483,-787,140,128}},
                                       std::pair{okuread::text_view(OKUREAD_TEXT("www.guidedcitytours.info")),SourceBox{-1500,-800,280,224}}}) {
                const bool wide=box.width>200;
                SourceLines sign;
                sign.lines.push_back(line(-1500,-800,wide?252:108,96+(wide?100:0),wide?text.data():OKUREAD_TEXT("Saturday")));
                auto& word=sign.lines.front().words.front();
                word.has_quad=true;
                word.drawing=SourceWord::Drawing::tilted;
                word.quad={0,77.5F,92,.4F,107.4F,18.8F,15.4F,95.9F};
                if(wide)word.quad={0,180,240,0,252,16,12,196};
                sign.lines.push_back(line(-1500,-580,127,24,text.data()));
                auto& loose=sign.lines.back().words.front();
                loose.drawing=SourceWord::Drawing::approximate_separate;
                loose.reading_box=box;
                const auto read=block_reading_text(sign,{{monitor,{}}});
                if(box.x!=-1483)check(read==(wide?OKUREAD_TEXT("Monitor 1\nwww.guidedcitytours.info\n\n"):OKUREAD_TEXT("Monitor 1\nSaturday\n\n")));
                check(!word_is_drawn(sign,1,0));
            }
            // Nor is a flat strip right under the word.
            {
                SourceLines sign;
                sign.lines.push_back(line(-1500,-800,108,96,OKUREAD_TEXT("Saturday")));
                auto& word=sign.lines.front().words.front();
                word.has_quad=true;
                word.drawing=SourceWord::Drawing::tilted;
                word.quad={0,77.5F,92,.4F,107.4F,18.8F,15.4F,95.9F};
                sign.lines.push_back(line(-1493,-704,90,14,OKUREAD_TEXT("Saturday")));
                sign.lines.back().words.front().drawing=SourceWord::Drawing::approximate;
                check(!word_is_drawn(sign,1,0));
            }
            // A level label between two tilted rows is read between them.
            for(const int drift:{4,5,6}) {
                SourceLines mixed;
                const auto row=[&](int y,std::initializer_list<okuread::text_view> words) {
                    int x=-1900;
                    for(const auto text:words) {
                        mixed.lines.push_back(line(x,y,54,20,text.data()));
                        auto& word=mixed.lines.back().words.front();
                        word.has_quad=true;
                        word.drawing=SourceWord::Drawing::tilted;
                        word.quad={1,0,54,3.6F,53,20,0,16.4F};
                        x+=60;y+=drift;
                    }
                };
                row(-900,{OKUREAD_TEXT("The"),OKUREAD_TEXT("first"),OKUREAD_TEXT("tilted"),OKUREAD_TEXT("row")});
                row(-852,{OKUREAD_TEXT("The"),OKUREAD_TEXT("last"),OKUREAD_TEXT("tilted"),OKUREAD_TEXT("line")});
                mixed.lines.push_back({});
                // Also a label whose centre lies far to the right of both rows.
                for(const SourceBox label:{SourceBox{-1900,-872,110,11},SourceBox{-1760,-861,232,10}}) {
                    mixed.lines.back()=line(label.x,label.y,label.width,label.height,OKUREAD_TEXT("Between"));
                    const auto text=block_reading_text(mixed,{{monitor,{}}});
                    const auto above=text.find(OKUREAD_TEXT("first")),between=text.find(OKUREAD_TEXT("Between")),under=text.find(OKUREAD_TEXT("last"));
                    check(above<between && between<under && under!=text.npos);
                }
            }
            // Two rows of three words. The end of the first row is unsure and a
            // badge stands below, or both ends are in smaller type and a little
            // further away. Neither may tear the ends off their rows.
            for(const bool small:{false,true}) {
                SourceLines page;
                const okuread::text_view words[]{OKUREAD_TEXT("Meet"),OKUREAD_TEXT("your"),OKUREAD_TEXT("guide"),
                                                 OKUREAD_TEXT("Past"),OKUREAD_TEXT("gate"),OKUREAD_TEXT("five")};
                for(int r=0;r<2;++r)for(int c=0;c<3;++c) {
                    const bool end=small && c==2;
                    page.lines.push_back(line(-1500+60*c+(end?10:0),-800+(small?46:50)*r+14*c+(end?5:0),54,end?24:30,words[3*r+c].data()));
                    auto& word=page.lines.back().words.front();
                    if(!small && !r && c==2){word.drawing=SourceWord::Drawing::approximate;continue;}
                    word.has_quad=true;
                    word.drawing=SourceWord::Drawing::tilted;
                    word.quad={0,0,54,14,54,end?24.F:30.F,0,end?10.F:16.F};
                }
                if(!small) {
                    page.lines.push_back(line(-1320,-704,32,18,OKUREAD_TEXT("OK")));
                    page.lines.back().words.front().drawing=SourceWord::Drawing::approximate;
                }
                const auto text=block_reading_text(page,{{monitor,{}}});
                const auto end=text.find(OKUREAD_TEXT("guide")),next=text.find(OKUREAD_TEXT("Past"));
                check(end<next && next<text.find(OKUREAD_TEXT("five")) && next!=text.npos);
                check(small || text.find(OKUREAD_TEXT("Meet your guide\nPast gate five"))!=text.npos);
            }

            // A short word can measure level at the end of a tilted row, also of
            // one too steep to place it. It stays before the next row.
            for(const int drift:{9,16}) {
                SourceLines page;
                const okuread::text_view words[]{OKUREAD_TEXT("Doors"),OKUREAD_TEXT("open"),OKUREAD_TEXT("at"),
                                                 OKUREAD_TEXT("Seven"),OKUREAD_TEXT("sharp")};
                for(int k=0;k<5;++k) {
                    const int column=k%3,below=k/3;
                    if(k==2)page.lines.push_back(line(-1380,-800+(drift*5)/2-(drift>9?1:3),16,16,words[k].data()));
                    else page.lines.push_back(line(-1500+60*column,-800+48*below+drift*column,54,16+drift,words[k].data()));
                    auto& word=page.lines.back().words.front();
                    const float end=static_cast<float>(drift);
                    word.has_quad=true;
                    if(k==2){word.quad={0,0,16,0,16,16,0,16};continue;}
                    word.drawing=SourceWord::Drawing::tilted;
                    word.quad={0,0,54,end,54,end+16,0,16};
                }
                const auto text=block_reading_text(page,{{monitor,{}}});
                const auto open=text.find(OKUREAD_TEXT("open")),at=text.find(OKUREAD_TEXT("at"));
                check(open<at && at<text.find(OKUREAD_TEXT("Seven")) && at!=text.npos);
            }

            // Three measured rows stay in order next to other text.
            const auto card=[&](int rise,int x) {
                auto page=tilted_page(rise,5);
                for(auto& part:page.lines) {
                    auto& word=part.words.front();
                    const float top=static_cast<float>(std::max(0,-rise)),end=top+static_cast<float>(rise);
                    word.box.x+=x;
                    word.reading_box={};
                    word.has_quad=true;
                    word.drawing=SourceWord::Drawing::tilted;
                    word.quad={0,top,54,end,54,end+16,0,top+16};
                }
                return page;
            };
            const auto ordered=[&](const SourceLines& page) {
                const std::vector<bool> none(page.lines.size());
                const auto blocks=detail::tilted_blocks(page,none,none);
                return std::count_if(blocks.begin(),blocks.end(),[](const auto& b){return b.rows.size()==3;});
            };
            check(ordered(card(8,0))==1);
            {
                // The angle of a two-letter word is noise. It can measure level.
                auto page=card(8,0);
                for(const float turn:{4.F,0.F}) {
                    page=card(8,0);
                    for(auto& part:page.lines) {
                        auto& word=part.words.front();
                        if(word.text==OKUREAD_TEXT("red2")) {
                            word.text=OKUREAD_TEXT("in");
                            word.box.width=20;word.box.height=20;
                            word.quad={0,0,20,turn,20,20,0,20-turn};
                        } else if(word.text==OKUREAD_TEXT("red3") || word.text==OKUREAD_TEXT("red4")) {
                            word.box.x-=34;word.box.y-=5;
                        }
                    }
                    check(ordered(page)==1);
                }
                // Words in a script face stand 1.4 letter heights apart.
                page=card(14,0);
                for(auto& part:page.lines) {
                    auto& word=part.words.front();
                    const int column=word.text.back()-OKUREAD_TEXT('0');
                    word.box.x+=16*column;word.box.y+=6*column;
                }
                check(ordered(page)==1);
                // Another card, two letter heights away, leans the other way.
                page=card(8,0);
                auto other=card(-8,324);
                page.lines.insert(page.lines.end(),other.lines.begin(),other.lines.end());
                check(ordered(page)==2);
                // A level badge that fits no row does not break the block.
                page=card(8,0);
                auto badge=line(-1494,-840,20,18,OKUREAD_TEXT("OK"));
                badge.words.front().has_quad=true;
                badge.words.front().quad={0,0,20,0,20,18,0,18};
                page.lines.push_back(badge);
                check(ordered(page)==1);
            }

            // A single measured label cannot turn nearby fallback text.
            auto single=tilted_page(8,5);
            for(std::size_t i=0;i<single.lines.size();i+=3)single.lines[i].monitor={-2000,-1080,2000,1080};
            const std::vector<bool> clear(single.lines.size());
            check(detail::tilted_blocks(single,clear,clear).empty());
            // Neither can opposite slopes on the same monitor.
            for(std::size_t i=0;i<single.lines.size();i+=3) {
                single.lines[i].monitor=monitor;
                single.lines[i].words.front().quad={0,8,54,0,54,16,0,24};
            }
            check(detail::tilted_blocks(single,clear,clear).empty());
        }
        {
            SourceLines page{{line(-1700,-930,60,18,OKUREAD_TEXT("Last")),line(-1700,-875,60,18,OKUREAD_TEXT("Middle")),
                              line(-1700,-817,60,18,OKUREAD_TEXT("First"))}};
            for(auto& row:page.lines) {
                auto& word=row.words.front();
                word.has_quad=true;
                word.quad={60,18,0,18,0,0,60,0};
            }
            const auto scan=reading_blocks(decode_source_lines(encode_source_lines(page)));
            check(scan.size()==3 && scan.front().text==OKUREAD_TEXT("First") && scan.back().text==OKUREAD_TEXT("Last"));
            page.lines[1].words.front().quad={0,0,60,0,60,18,0,18};
            check(reading_blocks(page).front().text==OKUREAD_TEXT("Last"));
            auto left=page.lines[0].words.front();
            left.text=OKUREAD_TEXT("word");left.box.x-=68;
            page.lines[0].words.insert(page.lines[0].words.begin(),left);
            check(reading_blocks(page).front().text==OKUREAD_TEXT("Last word"));
        }
        {
            // The top word is last when a chart axis reads upwards.
            SourceLines axis{{line(-1750,-956,16,50,OKUREAD_TEXT("revenue")),line(-1750,-900,16,50,OKUREAD_TEXT("Net"))}};
            for(auto& item:axis.lines) {
                auto& word=item.words.front();
                word.has_quad=true;
                word.drawing=SourceWord::Drawing::tilted;
                word.quad={0,50,0,0,16,0,16,50};
            }
            const auto up=reading_blocks(decode_source_lines(encode_source_lines(axis)));
            check(up.size()==1 && up.front().text==OKUREAD_TEXT("Net revenue"));
            check(up.front().lines==std::vector<std::size_t>{1,0} && up.front().targets.size()==2);
            axis.lines[0].words.front().quad={16,0,16,50,0,50,0,0};
            check(reading_blocks(axis).size()==2);
            axis.lines[1].words.front().quad={16,0,16,50,0,50,0,0};
            const auto down=reading_blocks(axis);
            check(down.size()==1 && down.front().text==OKUREAD_TEXT("revenue Net"));
            axis.lines[1].monitor={-2000,-1080,2000,1080};
            check(reading_blocks(axis).size()==2);
        }
        {
            // Shared orientation predicates: exact slope boundaries (8, 12, .15F),
            // directed vs undirected horizontal checks, NaN semantics, and
            // reading-block vertical-label boundaries.
            namespace orient = okuread::orientation;
            const float below_vertical = std::nextafter(8.F, 0.F);
            const float below_stack = std::nextafter(12.F, 0.F);
            const float tilt_limit = orient::horizontal_tilt_slope * 100.F;
            const float above_tilt = std::nextafter(tilt_limit, 100.F);
            const float nan = std::numeric_limits<float>::quiet_NaN();

            // Near-vertical (ratio 8, inclusive, undirected, float and double).
            check(orient::near_vertical(1.F, 8.F) && orient::near_vertical(-1.F, -8.F));
            check(!orient::near_vertical(1.F, below_vertical) && !orient::near_vertical(-1.F, -below_vertical));
            check(orient::near_vertical(1.0, 8.0) && !orient::near_vertical(1.0, std::nextafter(8.0, 0.0)));
            check(orient::near_vertical(0.F, 10.F) && orient::near_vertical(0.F, -10.F));
            check(!orient::near_vertical(10.F, 0.F) && !orient::near_vertical(-10.F, 0.F));

            // Stack-vertical (stricter ratio 12, inclusive, undirected).
            check(orient::near_vertical(1.F, 10.F) && !orient::stack_vertical(1.F, 10.F));
            check(!orient::stack_vertical(1.F, below_stack) && orient::stack_vertical(1.F, 12.F));
            check(orient::stack_vertical(-1.F, -12.F) && orient::stack_vertical(0.F, 12.F));
            check(orient::stack_vertical(1.0, 12.0) && !orient::stack_vertical(1.0, std::nextafter(12.0, 0.0)));

            // Tilted (slope .15F, strict >, undirected).
            check(!orient::tilted(100.F, tilt_limit) && !orient::tilted(-100.F, -tilt_limit));
            check(orient::tilted(100.F, above_tilt) && orient::tilted(-100.F, -above_tilt));
            check(!orient::tilted(-100.F, 0.F) && orient::tilted(0.F, 10.F));

            // Directed left-to-right near-horizontal (slope .15F, inclusive <=, rejects dx < 0).
            check(orient::near_horizontal_right(100.F, 0.F));
            check(orient::near_horizontal_right(100.F, tilt_limit) && orient::near_horizontal_right(100.F, -tilt_limit));
            check(!orient::near_horizontal_right(100.F, above_tilt) && !orient::near_horizontal_right(100.F, -above_tilt));
            check(!orient::near_horizontal_right(-100.F, 0.F) && !orient::near_horizontal_right(-1.F, 0.F));
            check(!orient::near_horizontal_right(0.F, 10.F) && !orient::near_horizontal_right(0.F, -10.F));
            check(orient::near_horizontal_right(0.F, 0.F));

            // Quad overloads (both raw float[8] and std::array<float, 8>).
            const float vertical_raw[8]{10.F, 20.F, 11.F, 28.F, 3.F, 29.F, 2.F, 21.F};
            const std::array<float, 8> stack_quad{10.F, 20.F, 11.F, 32.F, 3.F, 33.F, 2.F, 21.F};
            const std::array<float, 8> right_flat{0.F, 0.F, 100.F, tilt_limit, 100.F, 20.F + tilt_limit, 0.F, 20.F};
            const std::array<float, 8> right_tilted{0.F, 0.F, 100.F, above_tilt, 100.F, 20.F + above_tilt, 0.F, 20.F};
            const std::array<float, 8> left_flat{100.F, 20.F, 0.F, 20.F, 0.F, 0.F, 100.F, 0.F};
            check(orient::near_vertical(vertical_raw) && !orient::stack_vertical(vertical_raw));
            check(orient::near_vertical(stack_quad) && orient::stack_vertical(stack_quad));
            check(!orient::tilted(right_flat) && orient::near_horizontal_right(right_flat));
            check(orient::tilted(right_tilted) && !orient::near_horizontal_right(right_tilted));
            check(!orient::tilted(left_flat) && !orient::near_horizontal_right(left_flat));

            // NaN semantics stay false across every predicate.
            check(!orient::near_vertical(nan, 10.F) && !orient::near_vertical(1.F, nan));
            check(!orient::stack_vertical(nan, 20.F) && !orient::stack_vertical(1.F, nan));
            check(!orient::tilted(nan, 10.F) && !orient::tilted(100.F, nan));
            check(!orient::near_horizontal_right(nan, 0.F) && !orient::near_horizontal_right(100.F, nan));

            // Curved vertical label boundary in reading_blocks (ratio 8 inclusive vs just under).
            SourceLines curved_axis{{line(-1750, -956, 22, 50, OKUREAD_TEXT("revenue")), line(-1750, -900, 22, 50, OKUREAD_TEXT("Net"))}};
            for (auto &item : curved_axis.lines) {
                auto &word = item.words.front();
                word.has_quad = true;
                word.drawing = SourceWord::Drawing::curved;
                word.quad = {0.F, 40.F, 5.F, 0.F, 21.F, 2.F, 16.F, 42.F}; // dx=5, dy=-40 (exact 8x)
            }
            const auto curved_up = reading_blocks(curved_axis);
            check(curved_up.size() == 1 && curved_up.front().text == OKUREAD_TEXT("Net revenue"));
            for (auto &item : curved_axis.lines)
                item.words.front().quad = {0.F, 39.F, 5.F, 0.F, 21.F, 2.F, 16.F, 41.F}; // dx=5, dy=-39 (< 8x)
            check(detail::label_axis(curved_axis.lines[0].words.front()).height == 0.0);
            const auto curved_not_vertical = reading_blocks(curved_axis);
            check(curved_not_vertical.size() == 1 && curved_not_vertical.front().text == OKUREAD_TEXT("revenue\nNet"));

            // Standalone near-vertical tilted label isolation boundary (ratio 8 vs just under).
            SourceLines isolated_vertical{{line(-1750, -900, 40, 30, OKUREAD_TEXT("First")), line(-1750, -860, 40, 30, OKUREAD_TEXT("Second"))}};
            auto &tilted_word = isolated_vertical.lines[0].words.front();
            tilted_word.has_quad = true;
            tilted_word.drawing = SourceWord::Drawing::tilted;
            tilted_word.quad = {0.F, 24.F, 3.F, 0.F, 11.F, 1.F, 8.F, 25.F}; // dx=3, dy=-24 (exact 8x -> isolated)
            check(reading_blocks(isolated_vertical).size() == 2);
            tilted_word.quad = {0.F, 23.F, 3.F, 0.F, 11.F, 1.F, 8.F, 24.F}; // dx=3, dy=-23 (< 8x -> not isolated)
            check(reading_blocks(isolated_vertical).size() == 1);
        }
        {
            // Two tall boxes can span separate panels even when their
            // horizontal gap passes the initial neighbour search.
            SourceLines pair{{line(-1770,-901,42,10,OKUREAD_TEXT("Cabin")), line(-1706,-902,44,10,OKUREAD_TEXT("Stop"))}};
            for(auto& entry:pair.lines)entry.words.front().has_colors=true;
            check(reading_blocks(pair).size()==1);
            pair.lines[1].words.front().background=0x14171a;
            check(reading_blocks(pair).size()==2);
            pair.lines[1].words.front().box.x=-1724;
            check(reading_blocks(pair).size()==1);
        }
        SourceLines text{{line(-1800, -900, 300, 20, OKUREAD_TEXT("First")), line(-1800, -870, 290, 20, OKUREAD_TEXT("Second")),
                          line(-1790, -840, 270, 20, OKUREAD_TEXT("Third"))}};
        auto blocks = reading_blocks(text);
        check(blocks.size() == 1 && blocks[0].lines == std::vector<std::size_t>({0, 1, 2}));
        check(blocks[0].text == OKUREAD_TEXT("First\nSecond\nThird"));
        text.lines.push_back(line(-1300, -900, 300, 20, OKUREAD_TEXT("Other")));
        text.lines.push_back(line(-1300, -870, 300, 20, OKUREAD_TEXT("Column")));
        blocks = reading_blocks(text);
        check(blocks.size() == 2 && blocks[0].text == OKUREAD_TEXT("First\nSecond\nThird") && blocks[1].text == OKUREAD_TEXT("Other\nColumn"));
        for (const auto delta : {SourceBox{0, 100, 0, 0}, SourceBox{400, 30, 0, 0}, SourceBox{0, 30, 0, 22}})
        {
            SourceLines separate{{line(-1800, -900, 300, 20, OKUREAD_TEXT("First")),
                                  line(-1800 + delta.x, -900 + delta.y, 300, 20 + delta.height, OKUREAD_TEXT("Separate"))}};
            check(reading_blocks(separate).size() == 2);
        }
        SourceLines displays{{line(-1800, -900, 300, 20, OKUREAD_TEXT("One")), line(-1800, -870, 300, 20, OKUREAD_TEXT("Two"))}};
        displays.lines[1].monitor = {-2000, -1080, 2000, 1080};
        check(reading_blocks(displays).size() == 2);
        // Ink tops and descenders vary across one line. Separate cells
        // keep their targets and read in x order, even on a left monitor.
        {
            SourceLines cells{{line(-1100, -903, 30, 22, OKUREAD_TEXT("Right")), line(-1800, -900, 30, 18, OKUREAD_TEXT("Left")),
                               line(-1450, -902, 30, 20, OKUREAD_TEXT("Middle")), line(-1800, -840, 30, 18, OKUREAD_TEXT("Next"))}};
            const auto ordered=reading_blocks(cells);
            check(ordered.size()==4 && ordered[0].text==OKUREAD_TEXT("Left") && ordered[1].text==OKUREAD_TEXT("Middle") &&
                  ordered[2].text==OKUREAD_TEXT("Right") && ordered[3].text==OKUREAD_TEXT("Next"));
            check(ordered[0].lines.front()==1 && ordered[0].targets.front().x==-1800);
            // Consecutive near matches cannot pull the bottom row into
            // the first band's sort. The third cell starts a new band.
            SourceLines stairs{{line(-1100,-900,30,20,OKUREAD_TEXT("A")),line(-1300,-892,30,20,OKUREAD_TEXT("B")),
                                line(-1500,-884,30,20,OKUREAD_TEXT("C"))}};
            const auto anchored=reading_blocks(stairs);
            check(anchored.size()==3 && anchored[0].text==OKUREAD_TEXT("B") && anchored[1].text==OKUREAD_TEXT("A") && anchored[2].text==OKUREAD_TEXT("C"));
            SourceLines badges{{line(-1100,-906,30,20,OKUREAD_TEXT("D")),line(-1700,-901,30,10,OKUREAD_TEXT("A")),
                                line(-1300,-902,30,10,OKUREAD_TEXT("C")),line(-1500,-900,30,10,OKUREAD_TEXT("B"))}};
            const auto aligned=reading_blocks(badges);
            check(aligned.size()==4 && aligned.front().text==OKUREAD_TEXT("A") && aligned.back().text==OKUREAD_TEXT("D"));
            // All four boxes share a three-pixel strip despite the mixed
            // sizes. A fifth box below the smallest has no common strip.
            SourceLines sizes{{line(-1100,-906,30,6,OKUREAD_TEXT("D")),line(-1700,-903,30,18,OKUREAD_TEXT("A")),
                               line(-1300,-904,30,13,OKUREAD_TEXT("C")),line(-1500,-905,30,9,OKUREAD_TEXT("B")),
                               line(-1810,-896,30,10,OKUREAD_TEXT("E"))}};
            const auto sizes_order=reading_blocks(sizes);
            check(sizes_order.size()==5);
            for(unsigned i=0;i<5;++i)check(sizes_order[i].text.front()==OKUREAD_TEXT('A')+i);
        }
        {
            // Repeated label/value lists with common baselines. Each list
            // is read from the top before moving across the next gutter.
            SourceLines board;
            for(int row=0;row<6;++row)for(int col=0;col<6;++col) {
                board.lines.push_back(line(-1830+col*300,-950+row*104,60,20,OKUREAD_TEXT("Name")));
                auto& w=board.lines.back().words.front();
                w.has_colors=true;
                w.background=(col/2)%2?0x203050:0xf4f4f4;
                w.foreground=(col/2)%2?0xffffff:0;
            }
            const auto grouped=reading_blocks(board);
            check(grouped.size()==36);
            for(unsigned i=0;i<36;++i)check(grouped[i].lines.front()==(i/12)*2+((i%12)/2)*6+i%2);
            // Badges of varying sizes share row centres across paper changes.
            auto badges=board;
            for(unsigned i=0;i<36;++i) {
                auto& box=badges.lines[i].words.front().box;
                box.height=(i/6+i%6)%2?12:26;
                box.y+=10-box.height/2;
            }
            const auto grid=reading_blocks(badges);
            check(grid.size()==36);
            for(unsigned i=0;i<36;++i)check(grid[i].lines.front()==i);
            // Side-by-side lists whose entries have a title above a smaller
            // caption, on shared or slightly offset baselines. Text sizes
            // differ only between rows, so every pane still reads down.
            for(int panes:{3,4})for(int caption:{20,16,14})for(int shift:{0,8}) {
                SourceLines lists;
                std::vector<int> pane;
                for(int entry=0;entry<5;++entry)for(int p=0;p<panes;++p)for(int part=0;part<2;++part)for(int col=0;col<2;++col) {
                    lists.lines.push_back(line(-1900+p*460+col*230,-950+entry*90+p*shift+(part?34:0),60,part?caption:24,OKUREAD_TEXT("Item")));
                    auto& w=lists.lines.back().words.front();
                    w.has_colors=true;
                    w.background=p%2?0x203050:0xf4f4f4;
                    w.foreground=p%2?0xffffff:0;
                    pane.push_back(p);
                }
                std::vector<int> order;
                for(const auto& block:reading_blocks(lists))for(const auto i:block.lines)order.push_back(pane[i]);
                check(order.size()==pane.size() && std::is_sorted(order.begin(),order.end()));
            }
            // A striped table and plain paper still read row by row.
            for(bool striped:{true,false}) {
                for(unsigned i=0;i<36;++i) {
                    auto& w=board.lines[i].words.front();
                    w.background=striped && i%2?0x203050:0xf4f4f4;
                    w.foreground=striped && i%2?0xffffff:0;
                }
                const auto across=reading_blocks(board);
                check(across.size()==36);
                for(unsigned i=0;i<36;++i)check(across[i].lines.front()==i);
            }
            // Row stripes give every column as many light as dark cells.
            // A pixel of difference in where the cells start is no reason
            // to call some columns light and others dark.
            SourceLines stripes;
            for(int row=0;row<8;++row)for(int col=0;col<6;++col) {
                const bool dark=row%2!=0;
                const int left=dark==((col/2)%2!=0)?0:1;
                stripes.lines.push_back(line(-1830+col*300+left,-950+row*104,60,20,OKUREAD_TEXT("A1")));
                auto& w=stripes.lines.back().words.front();
                w.has_colors=true;
                w.background=dark?0x203050:0xf4f4f4;
                w.foreground=dark?0xffffff:0;
            }
            const auto rows=reading_blocks(stripes);
            check(rows.size()==48);
            for(unsigned i=0;i<48;++i)check(rows[i].lines.front()==i);
        }
        {
            // Distinct panes have unlike baselines and measured backgrounds.
            // Alternating column colours alone must not split a table.
            SourceLines panes;
            for(int i=0;i<4;++i) {
                panes.lines.push_back(line(-1750,-950+i*80,60,20,OKUREAD_TEXT("Name")));
                panes.lines.push_back(line(-1400,-920+i*80,60,20,OKUREAD_TEXT("Value")));
                for(auto j:{2*i,2*i+1}) {
                    auto& w=panes.lines[j].words.front();
                    w.has_colors=true;
                    w.background=j%2?0x181818:0xf4f4f4;
                    w.foreground=j%2?0xffffff:0;
                }
            }
            const auto streams=reading_blocks(panes);
            check(streams.size()==8);
            for(unsigned i=0;i<8;++i)check(streams[i].lines.front()==2*(i%4)+i/4);
            auto grazing=panes;
            for(int i=1;i<8;i+=2)grazing.lines[i].words.front().box.x=-1640;
            grazing.lines[0].words.front().box.width=115;
            const auto apart=reading_blocks(grazing);
            check(apart.size()==8);
            for(unsigned i=0;i<8;++i)check(apart[i].lines.front()==2*(i%4)+i/4);
            grazing.lines[2].words.front().box.width=115;
            const auto joined=reading_blocks(grazing);
            check(joined.size()==8);
            for(unsigned i=0;i<8;++i)check(joined[i].lines.front()==i);
            auto marked=panes;
            for(int i=0;i<3;++i)marked.lines.push_back(line(-1500,-969+i*108,15,14,OKUREAD_TEXT("+")));
            const auto marked_order=reading_blocks(marked);
            size_t seen{};
            for(const auto& block:marked_order) {
                if(block.text==OKUREAD_TEXT("+"))continue;
                check(block.text==(seen<4?OKUREAD_TEXT("Name"):OKUREAD_TEXT("Value")));
                ++seen;
            }
            check(seen==8);
            for(int i=1;i<8;i+=2)panes.lines[i].words.front().box.y-=32;
            const auto table=reading_blocks(panes);
            check(table.size()==8);
            for(unsigned i=0;i<8;++i)check(table[i].lines.front()==i);
            // A spanning label closes the gutter. It cannot be cut
            // into two pieces or force the lower pane to read first.
            for(int i=1;i<8;i+=2)panes.lines[i].words.front().box.y+=32;
            panes.lines.push_back(line(-1750,-1040,500,20,OKUREAD_TEXT("Overview")));
            const auto spanning=reading_blocks(panes);
            check(spanning.size()==9 && spanning[0].text==OKUREAD_TEXT("Overview"));
            for(unsigned i=0;i<8;++i)check(spanning[i+1].lines.front()==i);
        }
        {
            // An aligned column is also a plausible continuation at this
            // pitch. Supported cells read across, individual paragraphs down.
            SourceLines table;
            for(int row=0;row<3;++row)
                for(int column=0;column<4;++column)
                    table.lines.push_back(line(-1850+column*210,-980+row*26,72,20,OKUREAD_TEXT("Entry")));
            const auto cells=reading_blocks(table);
            check(cells.size()==12);
            for(std::size_t j=0;j<cells.size();++j)
                check(cells[j].lines.size()==1 && cells[j].lines.front()==j);
            SourceLines paragraph{{table.lines[0],table.lines[4],table.lines[8]}};
            check(reading_blocks(paragraph).size()==1);
        }
        {
            // One long cell spans three columns. Its neighbours keep their
            // shared baselines even where the background changes colour.
            std::vector<detail::ReadingRow> labels;
            for(int row=0;row<8;++row) {
                labels.push_back({monitor,{-1830,-930+row*44,54,14},1,0x182040});
                labels.push_back({monitor,{-1630,-930+row*44,row==0?438:54,14},1,0x1b3355});
                if(row!=0) {
                    labels.push_back({monitor,{-1430,-930+row*44,52,14},1,0x1b3355});
                    labels.push_back({monitor,{-1230,-930+row*44,54,14},1,0x1b3355});
                }
                labels.push_back({monitor,{-1030,-930+row*44,54,14},1,0x1b3355});
            }
            std::vector<std::size_t> order(labels.size());
            std::iota(order.begin(),order.end(),std::size_t{});
            detail::PageOrder(labels).arrange(order);
            check(std::is_sorted(order.begin(),order.end()));
            check(!labels[0].cell && labels[3].cell);
            order.resize(4);
            detail::PageOrder(labels).arrange(order);
            check(!labels[3].cell);
        }
        {
            // One badge and three small characters on the same visual
            // row. A second row below the shared strip stays separate.
            std::vector<detail::ReadingRow> labels{
                {monitor,{-1410,-980,22,28},1}, {monitor,{-1750,-969,8,4},1},
                {monitor,{-1640,-968,8,4},1}, {monitor,{-1530,-968,8,4},1},
                {monitor,{-1820,-956,8,4},1}};
            std::array<std::size_t,5> order{0,1,2,3,4};
            detail::PageOrder(labels).arrange(order);
            check(order==std::array<std::size_t,5>{1,2,3,0,4});
            check(labels[0].cell && !labels.back().cell);
            labels[0].words=3;
            order={0,1,2,3,4};
            detail::PageOrder(labels).arrange(order);
            check(order.front()==0 && order.back()==4);
        }
        {
            // The icon in the third column has a short mark above its
            // caption. It belongs with that caption on both rows.
            SourceLines icons;
            for(int y:{-940,-790}) {
                icons.lines.push_back(line(-1560,y,24,16,OKUREAD_TEXT("HD")));
                for(int x:{-1800,-1680,-1560,-1440})
                    icons.lines.push_back(line(x,y+44,24,9,OKUREAD_TEXT("App")));
            }
            for(auto& item:icons.lines) {
                auto& word=item.words.front();
                word.has_colors=true;
                word.background=word.text==OKUREAD_TEXT("HD")?0x2162ab:0x18203c;
            }
            const auto ordered=reading_blocks(icons);
            check(ordered.size()==10);
            for(unsigned i=0;i<10;++i) {
                const unsigned sequence[]{1,2,0,3,4,6,7,5,8,9};
                check(ordered[i].lines.front()==sequence[i]);
                check(ordered[i].bounds.x==icons.lines[sequence[i]].words.front().box.x);
            }
            auto header=icons;
            header.lines[5].words.front().background=0x18203c;
            check(reading_blocks(header).front().lines.front()==0);
            header=icons;
            header.lines[5].words.front().box.x+=40;
            check(reading_blocks(header).front().lines.front()==0);
            icons.lines.resize(5);
            check(reading_blocks(icons).front().lines.front()==0);
        }
        {
            // Two centred headings over groups of three columns. The
            // headers can be read separately only while the gutter is clear.
            SourceLines grids;
            for(int x:{-1750,-1200})grids.lines.push_back(line(x+60,-980,100,20,OKUREAD_TEXT("Group")));
            for(int row=0;row<3;++row)for(int x:{-1750,-1200})
                for(int col=0;col<3;++col)
                    grids.lines.push_back(line(x+100*col,-900+row*80,20,14,OKUREAD_TEXT("4")));
            const auto grouped=reading_blocks(grids);
            check(grouped.size()==20 && grouped.front().lines.front()==0 && grouped[10].lines.front()==1);
            for(unsigned i=0;i<9;++i) {
                check(grouped[1+i].lines.front()==2+i+3*(i/3));
                check(grouped[11+i].lines.front()==5+i+3*(i/3));
            }
            grids.lines[4].words.front().box.width=280;
            const auto crossed=reading_blocks(grids);
            check(crossed[0].lines.front()==0 && crossed[1].lines.front()==1);
        }
        {
            // Two text columns can share both paper and baselines.
            SourceLines columns;
            for(int i=0;i<4;++i)for(int x:{-1750,-1200}) {
                const auto y=-940+i*75;
                columns.lines.push_back({monitor,{{{x,y,50,18},OKUREAD_TEXT("Read")},{{x+60,y,50,18},OKUREAD_TEXT("this")},
                                                   {{x+120,y,50,18},OKUREAD_TEXT("line")}}});
            }
            const auto prose=reading_blocks(columns);
            check(prose.size()==8);
            for(unsigned i=0;i<8;++i)check(prose[i].lines.front()==2*(i%4)+i/4);
            auto shorter=columns;
            shorter.lines.resize(6);
            const auto six=reading_blocks(shorter);
            check(six.size()==6 && six[1].lines.front()==2 && six[3].lines.front()==1);
            for(unsigned i=1;i<8;i+=2)columns.lines[i].monitor=displays.lines[1].monitor;
            const auto separate=reading_blocks(columns);
            check(separate.size()==8);
            for(unsigned i=0;i<8;++i)check(separate[i].lines.front()==i);
        }
        {
            // A second line can occupy the gap between two words on the
            // first. Touching edges are fine, even on negative coordinates.
            auto outer = line(-1800, -900, 60, 20, OKUREAD_TEXT("Left"));
            outer.words.push_back({{-1680, -900, 60, 20}, OKUREAD_TEXT("Right")});
            SourceLines nested{{outer, line(-1740, -900, 60, 20, OKUREAD_TEXT("Middle")),
                                line(-1800, -880, 180, 20, OKUREAD_TEXT("Below"))}};
            nested.validate();
            for (const auto offset : {-1, 1}) {
                auto collision = nested;
                collision.lines[1].words.front().box.x += offset;
                bool rejected{};
                try { collision.validate(); }
                catch (const std::runtime_error&) { rejected = true; }
                check(rejected);
            }
        }
        for(bool nearby:{false,true}) {
            SourceWord old{{100,100,100,20},OKUREAD_TEXT("Original")};old.origin=0;
            auto missing=old;missing.origin=1;missing.text=OKUREAD_TEXT("Additional");
            if(!nearby)missing.box.width=200;
            SourceLines before{{{{0,0,400,300},{old}}}};
            const auto candidate=*approximate_candidate(missing,{0,0,400,300});
            const auto completion=complete_approximate_drawing(before,{&candidate,1});
            check(completion.added.size()==1);
            // Transport is part of the contract: the app groups decoded OLS,
            // not export-local provenance or raw OCR flags.
            const auto restored=decode_source_lines(encode_source_lines(before));
            const auto grouped=reading_blocks(restored);
            const bool displaced=restored.lines[1].words[0].drawing==SourceWord::Drawing::approximate_separate;
            check(displaced==nearby); // Narrow occupied source must place it outside; wide source has room.
            // Round 7: a displaced drawing travels with its source box. Here
            // that box is the very ink "Original" already reads, so it is a
            // second recognition and keeps its own target (no word read twice).
            check(grouped.size()==(nearby?2U:1U));
            const auto original=std::find_if(grouped.begin(),grouped.end(),[](const auto& b){return b.lines==std::vector<std::size_t>{0};});
            check(displaced?(original!=grouped.end() && original->text==OKUREAD_TEXT("Original")):
                (grouped[0].text==OKUREAD_TEXT("Original Additional")));
            if(displaced){
                const auto at=restored.lines[1].words[0].reading_box;
                check(at.x==100 && at.y==100 && at.width==100 && at.height==20);
            }
            check(restored.lines[1].words[0].drawing==(nearby?SourceWord::Drawing::approximate_separate:SourceWord::Drawing::approximate));
        }
        // Round 7 grouping (owner targets): a post header, its text in two
        // rows around an emoji, and a sentence row between them that runs
        // across the matching gap. The gap is no column; the header row in
        // another colour and wider type stays apart from the post text.
        {
            const SourceBox page{0, 0, 667, 436};
            const auto word = [](int x, int y, int w, int h, const okuread::text_unit *text, std::uint32_t colour) {
                SourceWord value{{x, y, w, h}, text};
                value.has_colors = true;
                value.flat_paper = true; // a post on a plain page background
                value.foreground = colour;
                value.background = 0;
                return value;
            };
            const std::uint32_t white = 0xe7e9ea, grey = 0x71767b;
            SourceLines post{{SourceLine{page, {word(71, 25, 38, 16, OKUREAD_TEXT("Name"), white), word(113, 26, 22, 12, OKUREAD_TEXT("Oz"), white)}},
                              SourceLine{page, {word(163, 24, 102, 18, OKUREAD_TEXT("@handle-5h"), grey)}},
                              SourceLine{page, {word(69, 50, 17, 13, OKUREAD_TEXT("lol"), white), word(91, 50, 19, 13, OKUREAD_TEXT("he"), white),
                                                word(131, 50, 66, 16, OKUREAD_TEXT("blocking"), white), word(200, 54, 57, 12, OKUREAD_TEXT("anyone"), white),
                                                word(298, 50, 51, 16, OKUREAD_TEXT("replies"), white), word(423, 50, 37, 15, OKUREAD_TEXT("idea,"), white),
                                                word(520, 50, 65, 16, OKUREAD_TEXT("negative"), white), word(589, 54, 16, 9, OKUREAD_TEXT("or"), white)}},
                              SourceLine{page, {word(69, 72, 61, 16, OKUREAD_TEXT("positive"), white)}},
                              SourceLine{page, {word(162, 72, 38, 14, OKUREAD_TEXT("what"), white), word(203, 76, 10, 10, OKUREAD_TEXT("a"), white),
                                                word(216, 74, 28, 15, OKUREAD_TEXT("guy"), white)}}}};
            auto grouped = reading_blocks(post);
            check(grouped.size() == 2 && grouped[0].text == OKUREAD_TEXT("Name Oz @handle-5h") &&
                  grouped[1].text == OKUREAD_TEXT("lol he blocking anyone replies idea, negative or\npositive what a guy"));
            // Without the bridging row the matching gap is column evidence.
            auto columns = post;
            columns.lines.erase(columns.lines.begin() + 2);
            columns.lines[3].words[0].box.y = 47;columns.lines[3].words[1].box.y = 51;columns.lines[3].words[2].box.y = 49;
            columns.lines[2].words[0].box.y = 47;
            const auto cut = reading_blocks(columns);
            check(std::none_of(cut.begin(), cut.end(), [](const auto &b) { return b.text.find(OKUREAD_TEXT("Oz @handle")) != okuread::text_string::npos; }));
            // Same colour: the header is not a different style and continues.
            for (auto &w : post.lines[1].words)
                w.foreground = white;
            check(reading_blocks(post).size() == 1);
        }
        // Hand-lettered dialogue: a regular pitch carries the paragraph over a
        // row gap a little wider than 0.9 heights; a raised "!" box joins its row.
        {
            const auto row = [&](int y, int h, const okuread::text_unit *a, const okuread::text_unit *b, const okuread::text_unit *c) {
                return SourceLine{monitor, {{{-1800, y, 200, h}, a}, {{-1570, y, 200, h}, b}, {{-1340, y, 200, h}, c}}};
            };
            SourceLines bubble{{row(-950, 42, OKUREAD_TEXT("get"), OKUREAD_TEXT("that"), OKUREAD_TEXT("mixture")), row(-869, 49, OKUREAD_TEXT("asap"), OKUREAD_TEXT("and"), OKUREAD_TEXT("build")),
                                row(-783, 44, OKUREAD_TEXT("so"), OKUREAD_TEXT("big"), OKUREAD_TEXT("they")), row(-697, 41, OKUREAD_TEXT("start"), OKUREAD_TEXT("spinning"), OKUREAD_TEXT("in"))}};
            auto grouped = reading_blocks(bubble);
            check(grouped.size() == 1 && grouped[0].text == OKUREAD_TEXT("get that mixture\nasap and build\nso big they\nstart spinning in"));
            auto spaced = bubble;
            for (auto &w : spaced.lines[3].words)
                w.box.y += 40; // pitch no longer regular
            check(reading_blocks(spaced).size() == 2);
            bubble.lines.push_back({monitor, {{{-1115, -726, 220, 100}, OKUREAD_TEXT("GRAVE!")}}});
            grouped = reading_blocks(bubble);
            check(grouped.size() == 1 && grouped[0].text.ends_with(OKUREAD_TEXT("start spinning in GRAVE!")));
            bubble.lines.back().words[0].text = OKUREAD_TEXT("GRAVE");
            check(reading_blocks(bubble).size() == 2);
        }
        // Round 9 (corpus page h_overflow): two table columns of one-word
        // cells at a 25 px pitch. Cells with ascenders (14 px) sit close enough
        // to the next cell to set that pitch; it must not carry a whole column
        // into one group across the wider gaps under x-height cells.
        {
            SourceLines table;
            const int heights[] = {14, 10, 10, 14, 10, 10};
            for (const int x : {-1800, -1700})
                for (int i = 0; i < 6; ++i)
                    table.lines.push_back(line(x, -1000 + 25 * i, 30, heights[i], OKUREAD_TEXT("kl")));
            const auto cells = reading_blocks(table);
            check(cells.size() == 8 && std::all_of(cells.begin(), cells.end(), [](const auto &b) { return b.lines.size() <= 2; }));
            // Running text at that pitch (two words, nothing beside them, rows
            // of one size class) keeps the round 7 pitch: one paragraph.
            SourceLines prose;
            const int prose_heights[] = {14, 13, 13, 14, 13, 13};
            for (int i = 0; i < 6; ++i)
                prose.lines.push_back(SourceLine{monitor, {{{-1800, -1000 + 25 * i, 60, prose_heights[i]}, OKUREAD_TEXT("word")},
                                                           {{-1730, -1000 + 25 * i, 60, prose_heights[i]}, OKUREAD_TEXT("more")}}});
            check(reading_blocks(prose).size() == 1);
            // Round 9 (generated TUNE pages): at one pitch, a row of smaller
            // type (0.71 of the height) is another size class; a pitch alone
            // does not carry it. Round 10: a pitch alone carries one text
            // size (heights within 0.9): a row of 0.86 is another size there,
            // a row of 0.93 continues.
            const auto sized = [&](int height) {
                SourceLines rows;
                for (const auto &[top, h] : {std::pair{-1007, 14}, std::pair{-982, 14}, std::pair{-955, height}})
                    rows.lines.push_back(SourceLine{monitor, {{{-1800, top, 60, h}, OKUREAD_TEXT("word")}, {{-1730, top, 60, h}, OKUREAD_TEXT("more")},
                                                              {{-1660, top, 60, h}, OKUREAD_TEXT("text")}}});
                return reading_blocks(rows).size();
            };
            check(sized(10) == 2 && sized(12) == 2 && sized(13) == 1);
            // Round 10: a pitch alone carries a gap of at most one row height.
            // An ordinary pair (gap 0.9 heights) sets a 38 px pitch; the next
            // row 39 px on (gap 19 of 20) continues, 41 px on (gap 21) not.
            const auto spaced = [&](int third) {
                SourceLines rows;
                for (const int top : {-1000, -962, third})
                    rows.lines.push_back(SourceLine{monitor, {{{-1800, top, 60, 20}, OKUREAD_TEXT("word")}, {{-1730, top, 60, 20}, OKUREAD_TEXT("more")},
                                                              {{-1660, top, 60, 20}, OKUREAD_TEXT("text")}}});
                return reading_blocks(rows).size();
            };
            check(spaced(-923) == 1 && spaced(-921) == 2);
        }
        // Round 10: an unsure word drawn in place keeps the detector's box
        // (about twice its letters) for drawing; the box a screen reader and
        // the pointer get is its row's band, from two fitted words beside it.
        {
            const auto fitted = [&](int x, int y, int w, int h, const okuread::text_unit *text) {
                SourceWord word{{x, y, w, h}, text};
                word.has_quad = true;
                word.quad = {0, 0, float(w), 0, float(w), float(h), 0, float(h)};
                return word;
            };
            const auto unsure = [&](int x, int y, int w, int h, const okuread::text_unit *text) {
                SourceWord word{{x, y, w, h}, text};
                word.drawing = SourceWord::Drawing::approximate;
                word.approximate = true;
                return word;
            };
            SourceLines row{{SourceLine{monitor, {fitted(-1800, -900, 60, 14, OKUREAD_TEXT("Some")), fitted(-1730, -900, 50, 14, OKUREAD_TEXT("text"))}},
                             SourceLine{monitor, {unsure(-1670, -907, 70, 28, OKUREAD_TEXT("unsure"))}},
                             SourceLine{monitor, {fitted(-1590, -900, 40, 14, OKUREAD_TEXT("here"))}}}};
            const auto targets = reading_targets(row);
            const auto t = targets[1][0];
            check(t.x == -1670 && t.width == 70 && t.y == -901 && t.height == 16);
            check(targets[0][0].height == 14 && targets[2][0].y == -900);
            // Grouping keeps the word boxes; the group that reads the word
            // covers its target, not the detector's box.
            auto grouped = reading_blocks(row);
            const auto holder = std::find_if(grouped.begin(), grouped.end(), [](const auto &b) {
                return std::find(b.lines.begin(), b.lines.end(), std::size_t{1}) != b.lines.end();
            });
            check(holder != grouped.end() && holder->bounds.y == -901 && holder->bounds.y + holder->bounds.height == -885);
            std::size_t targets_in_blocks{};
            for (const auto &b : grouped)
                targets_in_blocks += b.targets.size();
            check(targets_in_blocks == 4 && std::any_of(holder->targets.begin(), holder->targets.end(), [](SourceBox b) {
                      return b.x == -1670 && b.y == -901 && b.height == 16;
                  }));
            // The transported batch keeps it (the app groups decoded lines).
            const auto restored = decode_source_lines(encode_source_lines(row));
            check(reading_targets(restored)[1][0].height == 16);
            // One fitted word is no band; the word keeps its box.
            auto lone = row;
            lone.lines.pop_back();
            lone.lines[0].words.pop_back();
            check(reading_targets(lone)[1][0].height == 28 && reading_blocks(lone)[0].bounds.height == 28);
            // A larger heading beside smaller text (wider type) keeps its box.
            auto heading = row;
            heading.lines[1].words[0].text = OKUREAD_TEXT("Hi");
            check(reading_targets(heading)[1][0].height == 28);
            // A word moved or clipped from where it was recognized keeps its box.
            auto clipped = row;
            clipped.lines[1].words[0].reading_box = {-1670, -910, 70, 34};
            check(reading_targets(clipped)[1][0].height == 28);
            // A reading target's shape follows its targets: the same text and
            // bounds with another target is another layout.
            auto other = *holder;
            for (auto &b : other.targets)
                if (b.x == -1670)
                    b.height = 15;
            check(same_block(row, *holder, row, *holder, false) && !same_block(row, *holder, row, other, false));
        }
        // Round 9 (corpus page caption_browser_frame): a caption's last row
        // lies over the edge of a picture, so its measured ink is the picture
        // (yellow) and its type looks narrower. A row measured over a picture
        // is no header evidence: it stays in the caption. On flat paper the
        // same rows are a header and its body, as before.
        {
            const auto coloured = [](int x, int y, int w, int h, const okuread::text_unit *text, std::uint32_t colour, bool flat) {
                SourceWord value{{x, y, w, h}, text};
                value.has_colors = true;
                value.flat_paper = flat;
                value.foreground = colour;
                value.background = 0;
                return value;
            };
            const std::uint32_t grey = 0x373737, yellow = 0xd4be3d;
            SourceLines caption{{SourceLine{monitor, {coloured(-1800, -900, 24, 20, OKUREAD_TEXT("is"), grey, true), coloured(-1770, -900, 96, 20, OKUREAD_TEXT("passes"), grey, true),
                                                      coloured(-1668, -900, 60, 20, OKUREAD_TEXT("after"), grey, true)}},
                                 SourceLine{monitor, {coloured(-1800, -867, 57, 20, OKUREAD_TEXT("ability"), yellow, false)}}}};
            const auto kept = reading_blocks(caption);
            check(kept.size() == 1 && kept[0].text == OKUREAD_TEXT("is passes after\nability"));
            caption.lines[1].words[0].flat_paper = true;
            check(reading_blocks(caption).size() == 2);
            // Thumbnail lettering on a picture: two words that measure the
            // same ink are evidence (a white title above a gold map label);
            // two words that disagree (a caption over a face) are not.
            const std::uint32_t white = 0xffffff;
            SourceLines thumbnail{{SourceLine{monitor, {coloured(-1800, -900, 38, 34, OKUREAD_TEXT("ON"), white, false),
                                                        coloured(-1755, -900, 122, 37, OKUREAD_TEXT("REQUEST"), white, false)}},
                                   SourceLine{monitor, {coloured(-1800, -852, 16, 34, OKUREAD_TEXT("SAN"), 0x98895a, false),
                                                        coloured(-1784, -855, 48, 49, OKUREAD_TEXT("FRANCISCO"), 0xad9c81, false)}}}};
            check(reading_blocks(thumbnail).size() == 2);
            thumbnail.lines[1].words[1].foreground = 0x221e1a;
            check(reading_blocks(thumbnail).size() == 1);
        }
        // A moved word whose source box is clipped short still reads in the
        // row whose band holds it (photo caption, first row).
        {
            const SourceBox page{0, 0, 717, 759};
            // Its source box lies over otherwise unread ink (between "one" and
            // "two"); its drawing was moved above the row.
            SourceWord moved{{285, 340, 40, 16}, OKUREAD_TEXT("moved")};
            moved.drawing = SourceWord::Drawing::approximate_separate;
            moved.reading_box = {285, 385, 40, 16};
            SourceLines caption{{SourceLine{page, {{{175, 385, 100, 31}, OKUREAD_TEXT("one")}, {{333, 375, 127, 51}, OKUREAD_TEXT("two")}, {{468, 384, 110, 43}, OKUREAD_TEXT("three")}}},
                                 SourceLine{page, {moved}}}};
            const auto restored = decode_source_lines(encode_source_lines(caption));
            check(restored.lines[1].words[0].reading_box.y == 385);
            const auto grouped = reading_blocks(restored);
            check(grouped.size() == 1 && grouped[0].text == OKUREAD_TEXT("one moved two three"));
            const auto drawn = restored.lines[1].words[0].box;
            check(grouped[0].bounds.y <= drawn.y && grouped[0].bounds.bottom() >= drawn.bottom());
            auto old = restored;
            old.lines[1].words[0].reading_box = {};
            check(reading_blocks(old).size() == 2); // no source box: isolated as before
            // A moved word whose source box another, unrelated reading covers
            // keeps its own target and text (round 7).
            auto covered = restored;
            covered.lines[1].words[0].reading_box = {190, 385, 60, 16};
            check(reading_blocks(covered).size() == 2);
            // Round 8: a repeated text nearby is a second recognition of that
            // word's ink. It joins the word's group silently: a hit target and
            // drawing of the group, not read again.
            auto repeated = restored;
            repeated.lines[1].words[0].text = OKUREAD_TEXT("One");
            repeated.lines[1].words[0].reading_box = {200, 385, 40, 16};
            const auto silent = reading_blocks(repeated);
            check(silent.size() == 1 && silent[0].text == OKUREAD_TEXT("one two three") && silent[0].silent == 1 &&
                  silent[0].lines.back() == 1 && silent[0].bounds.y <= drawn.y);
            // Round 9: the same text only BESIDE the word (a repeated word in
            // the next column of a grid, "OkuRead Read") is not that word's
            // ink: it keeps its own target and text, as in round 7.
            repeated.lines[1].words[0].reading_box = {278, 385, 40, 16};
            const auto beside_repeat = reading_blocks(repeated);
            check(beside_repeat.size() == 2 && beside_repeat[0].silent == 0 && beside_repeat[1].silent == 0 &&
                  beside_repeat[1].text == OKUREAD_TEXT("One"));
            // Contained text ("G" of "GRAVE!") and a covered box with the
            // same reading are silent too.
            auto letter = restored;
            letter.lines[1].words[0].text = OKUREAD_TEXT("T");
            letter.lines[1].words[0].reading_box = {340, 380, 30, 40};
            const auto contained = reading_blocks(letter);
            check(contained.size() == 1 && contained[0].text == OKUREAD_TEXT("one two three") && contained[0].silent == 1);
            // One or two letters only beside a word that contains them (not
            // on it) are not silent: they keep their own target and text.
            auto beside = restored;
            beside.lines[1].words[0].text = OKUREAD_TEXT("o");
            beside.lines[1].words[0].reading_box = {278, 385, 40, 16};
            const auto kept = reading_blocks(beside);
            check(kept.size() == 2 && kept[0].silent == 0 && kept[1].silent == 0);
            // The read document follows: the silent word is neither in its
            // group's paragraph nor appended as a word without a position.
            for (std::uint32_t n = 0; n < 4; ++n)
                (n < 3 ? letter.lines[0].words[n] : letter.lines[1].words[0]).origin = n;
            const std::vector<DocumentPage> letter_page{
                {page, {{0, 0, OKUREAD_TEXT("one")}, {1, 0, OKUREAD_TEXT("two")}, {2, 0, OKUREAD_TEXT("three")}, {3, 1, OKUREAD_TEXT("T")}}}};
            check(block_reading_text(letter, letter_page) == OKUREAD_TEXT("Monitor 1\none two three\n\n"));
            // A clipped word (drawn in a free strip of its own box, in place)
            // now carries that box, so its second reading of "two three" is
            // seen and kept silent; with unrelated text it reads in its row at
            // its drawn box, as before.
            SourceWord strip{{333, 364, 245, 11}, OKUREAD_TEXT("twothree")};
            strip.drawing = SourceWord::Drawing::approximate;
            strip.reading_box = {333, 364, 245, 60};
            SourceLines clipped{{caption.lines[0], SourceLine{page, {strip}}}};
            const auto clipped_back = decode_source_lines(encode_source_lines(clipped));
            check(clipped_back.lines[1].words[0].reading_box.height == 60 &&
                  clipped_back.lines[1].words[0].drawing == SourceWord::Drawing::approximate);
            const auto strip_groups = reading_blocks(clipped_back);
            check(strip_groups.size() == 1 && strip_groups[0].text == OKUREAD_TEXT("one two three") && strip_groups[0].silent == 1);
            auto unrelated = clipped_back;
            unrelated.lines[1].words[0].text = OKUREAD_TEXT("above");
            check(reading_blocks(unrelated).size() == 2);
            // Round 9 (corpus pages): a run-together reading over a word that
            // nobody else reads ("three" missing) is not silent; it is read.
            auto run_together = clipped_back;
            run_together.lines[0].words.pop_back();
            const auto run_groups = reading_blocks(run_together);
            check(std::none_of(run_groups.begin(), run_groups.end(), [](const auto &b) { return b.silent != 0; }) &&
                  std::any_of(run_groups.begin(), run_groups.end(), [](const auto &b) { return b.text == OKUREAD_TEXT("twothree"); }));
            // A fuller reading over an accepted fragment of the same word (the
            // fragment reads a third of it) is not silent: the row reads the
            // fragment and the whole word, as before round 8, never only the
            // fragment.
            {
                SourceWord full{{180, 385, 55, 16}, OKUREAD_TEXT("journal")};
                full.drawing = SourceWord::Drawing::approximate;
                full.reading_box = {150, 385, 85, 16};
                SourceLines fragment{{SourceLine{page, {{{100, 385, 40, 16}, OKUREAD_TEXT("the")}, {{150, 385, 30, 16}, OKUREAD_TEXT("jou")},
                                                        {{240, 385, 50, 16}, OKUREAD_TEXT("river")}}},
                                      SourceLine{page, {full}}}};
                const auto fragment_groups = reading_blocks(decode_source_lines(encode_source_lines(fragment)));
                check(fragment_groups.size() == 1 && fragment_groups[0].silent == 0 &&
                      fragment_groups[0].text == OKUREAD_TEXT("the jou journal river"));
                // Read across its width by the same word: silent, read once.
                fragment.lines[0].words[1] = {{150, 385, 85, 12}, OKUREAD_TEXT("journal")};
                fragment.lines[0].words[2].box.x = 245;
                fragment.lines[1].words[0].box = {150, 397, 85, 4};
                const auto whole = reading_blocks(fragment);
                check(whole.size() == 1 && whole[0].silent == 1 && whole[0].text == OKUREAD_TEXT("the journal river"));
            }
            // Round 8 merge check: an in-place unsure word may now also carry
            // letter bands without a quad (regular Astra; flags 2, or 6 from a
            // grown core). A clipped one carries its source box in the quad
            // slots beside them. Both survive one round trip, and it is still
            // a silent second recognition over the words that read its ink.
            auto banded = clipped;
            auto &bands = banded.lines[1].words[0];
            bands.letters.count = 8;
            for (unsigned n = 0; n < 8; ++n)
                bands.letters.values[n] = {static_cast<std::uint8_t>(30 * n), static_cast<std::uint8_t>(30 * n + 25), 10, 240};
            for (const bool seeded : {false, true})
            {
                bands.seeded_bands = seeded;
                const auto banded_back = decode_source_lines(encode_source_lines(banded));
                const auto &w = banded_back.lines[1].words[0];
                check(w.reading_box.x == 333 && w.reading_box.y == 364 && w.reading_box.width == 245 &&
                      w.reading_box.height == 60 && !w.has_quad && w.letters.count == 8 &&
                      w.letters.values[7].left == 210 && w.seeded_bands == seeded &&
                      w.drawing == SourceWord::Drawing::approximate);
                const auto banded_groups = reading_blocks(banded_back);
                check(banded_groups.size() == 1 && banded_groups[0].text == OKUREAD_TEXT("one two three") && banded_groups[0].silent == 1);
            }
            // The same word with one letter misread ("Jensen" read "lensen"),
            // its box inside the word: silent. Two letters in six keep their
            // own target (covered, round 7); a box the word barely touches
            // is a moved word over unread ink and reads in its row.
            auto misread = restored;
            misread.lines[0].words[0].text = OKUREAD_TEXT("Jensen");
            misread.lines[1].words[0].text = OKUREAD_TEXT("lensen");
            misread.lines[1].words[0].reading_box = {190, 385, 60, 16};
            const auto misread_groups = reading_blocks(misread);
            check(misread_groups.size() == 1 && misread_groups[0].text == OKUREAD_TEXT("Jensen two three") && misread_groups[0].silent == 1);
            misread.lines[1].words[0].text = OKUREAD_TEXT("lenson");
            check(reading_blocks(misread).size() == 2);
            misread.lines[1].words[0].text = OKUREAD_TEXT("lensen");
            misread.lines[1].words[0].reading_box = {270, 385, 60, 16}; // 5 of 60 columns covered
            const auto touching = reading_blocks(misread);
            check(touching.size() == 1 && touching[0].silent == 0 && touching[0].text == OKUREAD_TEXT("Jensen lensen two three"));
            // Round 7 merge: the styled wire (OLS6) carries Neon's weight and
            // outline and Astra's letter bands beside the moved word's source
            // box; all three survive one round trip and the word still reads
            // in its row.
            auto styled = caption;
            auto &bold = styled.lines[0].words[1];
            bold.weight_tier = 2;
            bold.has_colors = true;
            bold.foreground = 0xffffff;
            bold.background = 0x202020;
            bold.has_outline = true;
            bold.outline = 0x000000;
            bold.outline_width = 2;
            bold.has_quad = true;
            bold.quad = {0, 0, 127, 0, 127, 51, 0, 51};
            bold.letters.count = 3;
            bold.letters.values[0] = {0, 80, 20, 230};
            bold.letters.values[1] = {90, 170, 20, 230};
            bold.letters.values[2] = {180, 250, 20, 230};
            const auto wire = encode_source_lines(styled);
            std::uint32_t magic{};
            std::memcpy(&magic, wire.data(), sizeof magic);
            check(magic == styled_projected_source_lines_magic);
            const auto back = decode_source_lines(wire);
            const auto &moved_back = back.lines[1].words[0];
            const auto &bold_back = back.lines[0].words[1];
            check(moved_back.reading_box.x == 285 && moved_back.reading_box.y == 385 &&
                  moved_back.reading_box.width == 40 && moved_back.reading_box.height == 16);
            check(bold_back.weight_tier == 2 && bold_back.has_outline && bold_back.outline_width == 2 &&
                  bold_back.letters.count == 3 && bold_back.letters.values[1].left == 90);
            const auto styled_groups = reading_blocks(back);
            check(styled_groups.size() == 1 && styled_groups[0].text == OKUREAD_TEXT("one moved two three"));
        }
        // Round 8, video page: a red display title on a thumbnail ends 44 px
        // left of a small white recommendation title on the same row. Other
        // ink and taller type with a gap wider than the small text is tall:
        // another item. Same colour, or a word space, still continues.
        {
            const SourceBox page{0, 0, 2000, 1061};
            const auto word = [](int x, int y, int w, int h, const okuread::text_unit *text, std::uint32_t colour) {
                SourceWord value{{x, y, w, h}, text};
                value.has_colors = true;
                value.foreground = colour;
                value.background = 0x0f0f0f;
                return value;
            };
            const std::uint32_t red = 0xe02a1e, white = 0xf1f1f1;
            SourceLines card{{SourceLine{page, {word(1462, 264, 125, 22, OKUREAD_TEXT("CHEATING"), red), word(1601, 264, 115, 23, OKUREAD_TEXT("WEIRDOS"), red)}},
                              SourceLine{page, {word(1760, 267, 28, 14, OKUREAD_TEXT("The"), white), word(1793, 267, 63, 14, OKUREAD_TEXT("Endless"), white),
                                                word(1861, 267, 47, 14, OKUREAD_TEXT("Battle"), white)}},
                              SourceLine{page, {word(1757, 292, 62, 17, OKUREAD_TEXT("Against"), white), word(1824, 292, 72, 15, OKUREAD_TEXT("Cheaters"), white)}}}};
            auto grouped = reading_blocks(card);
            check(grouped.size() == 2 && std::any_of(grouped.begin(), grouped.end(), [](const auto &b) {
                      return b.text == OKUREAD_TEXT("The Endless Battle\nAgainst Cheaters");
                  }));
            auto same = card;
            for (auto &w : same.lines[0].words)
                w.foreground = white;
            check(reading_blocks(same)[0].text.starts_with(OKUREAD_TEXT("CHEATING WEIRDOS The Endless Battle")));
            auto close = card;
            for (auto &w : close.lines[1].words)
                w.box.x -= 40; // a word space after the display words
            check(reading_blocks(close)[0].text.starts_with(OKUREAD_TEXT("CHEATING WEIRDOS The")));
            // A selected chip (dark ink, narrow letters, same height) beside
            // the other chips still shares their row.
            SourceLines chips{{SourceLine{page, {word(1432, 225, 18, 14, OKUREAD_TEXT("All"), 0x0f0f0f)}},
                               SourceLine{page, {word(1487, 226, 36, 12, OKUREAD_TEXT("From"), white), word(1527, 225, 38, 13, OKUREAD_TEXT("Linus"), white),
                                                 word(1569, 225, 34, 13, OKUREAD_TEXT("Tech"), white), word(1607, 225, 30, 16, OKUREAD_TEXT("Tips"), white)}}}};
            const auto chip_row = reading_blocks(chips);
            check(chip_row.size() == 1 && chip_row[0].text == OKUREAD_TEXT("All From Linus Tech Tips"));
        }
        // At a clipped fitted edge, a suffix with ink on both sides is a
        // pointer alias. A separate mask must keep the letters read aloud.
        {
            const SourceBox page{0, 0, 400, 300};
            SourceWord peer{{100, 100, 40, 20}, OKUREAD_TEXT("the")};
            peer.has_quad=true;
            peer.quad={0,0,40,0,40,20,0,20};
            SourceWord suffix{{140, 100, 10, 20}, OKUREAD_TEXT("e")};
            suffix.drawing=SourceWord::Drawing::approximate;
            suffix.reading_box={134,100,16,20};
            const auto mask=[](unsigned char width,unsigned char word_width,short dx) {
                auto value=std::make_shared<okuread::InkCover>();
                value->width=width;value->height=20;value->kind=okuread::InkCover::grown;
                value->dx=dx;value->box_width=word_width;value->box_height=20;
                value->bits.assign(value->stride()*value->height,255);
                value->grid={255,255,255};
                return value;
            };
            peer.ink_cover=mask(40,40,0);
            suffix.ink_cover=mask(16,10,-6);
            SourceLines clipped_suffix{{{page,{peer}},{page,{suffix}}}};
            const auto together=reading_blocks(clipped_suffix);
            check(together.size()==1 && together[0].text==OKUREAD_TEXT("the") && together[0].silent==1);
            check(!word_is_drawn(clipped_suffix,1,0));
            auto separate=mask(16,10,-6);
            for(unsigned y=0;y<separate->height;++y)
                separate->bits[y*separate->stride()] &= static_cast<std::uint8_t>(~0x60U);
            clipped_suffix.lines[1].words[0].ink_cover=separate;
            const auto apart=reading_blocks(clipped_suffix);
            check(std::none_of(apart.begin(),apart.end(),[](const auto& block){return block.silent!=0;}));
            check(std::any_of(apart.begin(),apart.end(),[](const auto& block){return block.text.ends_with(OKUREAD_TEXT("e")) && block.text!=OKUREAD_TEXT("the");}));
            check(!clipped_suffix_alias(clipped_suffix.lines[1].words[0],peer));
        }

        // A silent second recognition that does not fit its host's block
        // (32 lines) keeps its own target and text.
        {
            SourceLines full;
            for (unsigned i = 0; i < 32; ++i)
                full.lines.push_back({monitor, {{{-1800, static_cast<int>(-1000 + i * 30), 100, 20}, OKUREAD_TEXT("Generated")}}});
            SourceWord again{{-1600, -1000, 100, 20}, OKUREAD_TEXT("Generated")};
            again.drawing = SourceWord::Drawing::approximate_separate;
            again.reading_box = {-1800, -1000, 100, 20};
            full.lines.push_back({monitor, {again}});
            const auto limited = reading_blocks(full);
            check(limited.size() == 2 && limited[0].lines.size() == 32 && limited[0].silent == 0 &&
                  limited[1].lines == std::vector<std::size_t>{32} && limited[1].text == OKUREAD_TEXT("Generated"));
        }
        // Read document: one paragraph per reading group, accepted words
        // without a native position after the groups of their monitor.
        {
            check(paragraph_text(OKUREAD_TEXT("These Al Game Mash-\nups are\nCURSED")) == OKUREAD_TEXT("These Al Game Mash-ups are CURSED"));
            check(paragraph_text(OKUREAD_TEXT("one -\nTwo")) == OKUREAD_TEXT("one - Two"));
            SourceLines batch{{line(-1800, -900, 300, 20, OKUREAD_TEXT("First")), line(-1800, -870, 290, 20, OKUREAD_TEXT("Second")),
                               line(-1000, -500, 200, 20, OKUREAD_TEXT("Elsewhere"))}};
            batch.lines[0].words[0].origin = 0;batch.lines[1].words[0].origin = 1;batch.lines[2].words[0].origin = 3;
            const std::vector<DocumentPage> pages{{monitor, {{0, 4, OKUREAD_TEXT("First")}, {1, 5, OKUREAD_TEXT("Second")}, {2, 7, OKUREAD_TEXT("Kept")}, {3, 8, OKUREAD_TEXT("Elsewhere")}}}};
            check(block_reading_text(batch, pages) == OKUREAD_TEXT("Monitor 1\nFirst Second\nElsewhere\nKept\n\n"));
            check(block_reading_text({}, pages) == OKUREAD_TEXT("Monitor 1\nFirst\nSecond\nKept\nElsewhere\n\n"));
            // A document-only word with a usable detection goes between the
            // paragraphs. It never splits, replaces or duplicates a group.
            auto located=pages;
            auto& q=located.front().words[2].quad;
            q={120,315,166,315,166,337,120,337};
            check(block_reading_text(batch,located)==OKUREAD_TEXT("Monitor 1\nFirst Second\nKept\nElsewhere\n\n"));
            check(batch.lines.size()==3 && reading_blocks(batch).size()==2);
            // Fully unplaced rows can still be ordered on their own
            // monitor. Keep same-line spaces, then the geometry-free tail.
            located.push_back({{0,0,1920,1080},{{4,7,OKUREAD_TEXT("right"),{620,60,680,60,680,80,620,80}},
                                               {5,7,OKUREAD_TEXT("left"),{200,62,240,62,240,80,200,80}},
                                               {6,8,OKUREAD_TEXT("tail")}}});
            check(block_reading_text(batch,located)==OKUREAD_TEXT("Monitor 1\nFirst Second\nKept\nElsewhere\n\n")
                                                       OKUREAD_TEXT("Monitor 2\nleft right\ntail\n\n"));
            located.resize(1);
            for(float invalid:{-1.F,1921.F,std::numeric_limits<float>::quiet_NaN(),
                              std::numeric_limits<float>::infinity()}) {
                q[0]=invalid;
                check(block_reading_text(batch,located)==block_reading_text(batch,pages));
            }
            q.fill(15.5F);
            check(block_reading_text(batch,located)==block_reading_text(batch,pages));
        }
        SourceLines many;
        for (unsigned i = 0; i < 512; ++i)
        {
            SourceLine item{{0, 0, 2000, 20000}, {{{10, static_cast<int>(10 + i * 30), 100, 20}, OKUREAD_TEXT("Generated")}}};
            many.lines.push_back(std::move(item));
        }
        blocks = reading_blocks(many);
        check(blocks.size() == 16);
        std::set<std::size_t> unique;
        for (const auto &block : blocks)
        {
            check(block.lines.size() == 32);
            for (const auto index : block.lines)
                check(unique.insert(index).second);
        }
        check(unique.size() == 512);
        auto extra = many;
        extra.lines.push_back({{0, 0, 2000, 20000}, {{{10, 18000, 100, 20}, OKUREAD_TEXT("Extra")}}});
        bool refused{};
        try
        {
            (void)reading_blocks(extra);
        }
        catch (const std::exception &)
        {
            refused = true;
        }
        check(refused);
        std::printf("{\"event\":\"native_reading_blocks\",\"passed\":true,\"checks\":%u,\"maximum_lines\":512,"
                    "\"columns_preserved\":true,\"windows_created\":false}\n",
                    checks);
        return 0;
    }
    catch (const std::exception &error)
    {
        std::fprintf(stderr, "native reading blocks: %s (after check %u)\n", error.what(), checks);
        return 1;
    }
    catch (...)
    {
        return 1;
    }
}
