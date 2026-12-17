#include "drawing_blocks.hpp"
#include "best_effort_source.hpp"
#include "reading_document.hpp"
#include "retained_overlay.hpp"
#include <cstdio>
#include <cstring>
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
    const auto line = [&](int x, int y, int width, int height, const wchar_t *text) {
        return SourceLine{monitor, {{{x, y, width, height}, text}}};
    };
    try
    {
        {
            SourceLines page{{line(-1700,-930,60,18,L"Last"),line(-1700,-875,60,18,L"Middle"),
                              line(-1700,-817,60,18,L"First")}};
            for(auto& row:page.lines) {
                auto& word=row.words.front();
                word.has_quad=true;
                word.quad={60,18,0,18,0,0,60,0};
            }
            const auto scan=reading_blocks(decode_source_lines(encode_source_lines(page)));
            check(scan.size()==3 && scan.front().text==L"First" && scan.back().text==L"Last");
            page.lines[1].words.front().quad={0,0,60,0,60,18,0,18};
            check(reading_blocks(page).front().text==L"Last");
            auto left=page.lines[0].words.front();
            left.text=L"word";left.box.x-=68;
            page.lines[0].words.insert(page.lines[0].words.begin(),left);
            check(reading_blocks(page).front().text==L"Last word");
        }
        {
            // The top word is last when a chart axis reads upwards.
            SourceLines axis{{line(-1750,-956,16,50,L"revenue"),line(-1750,-900,16,50,L"Net")}};
            for(auto& item:axis.lines) {
                auto& word=item.words.front();
                word.has_quad=true;
                word.drawing=SourceWord::Drawing::tilted;
                word.quad={0,50,0,0,16,0,16,50};
            }
            const auto up=reading_blocks(decode_source_lines(encode_source_lines(axis)));
            check(up.size()==1 && up.front().text==L"Net revenue");
            check(up.front().lines==std::vector<std::size_t>{1,0} && up.front().targets.size()==2);
            axis.lines[0].words.front().quad={16,0,16,50,0,50,0,0};
            check(reading_blocks(axis).size()==2);
            axis.lines[1].words.front().quad={16,0,16,50,0,50,0,0};
            const auto down=reading_blocks(axis);
            check(down.size()==1 && down.front().text==L"revenue Net");
            axis.lines[1].monitor={-2000,-1080,2000,1080};
            check(reading_blocks(axis).size()==2);
        }
        {
            // Two tall boxes can span separate panels even when their
            // horizontal gap passes the initial neighbour search.
            SourceLines pair{{line(-1770,-901,42,10,L"Cabin"), line(-1706,-902,44,10,L"Stop")}};
            for(auto& entry:pair.lines)entry.words.front().has_colors=true;
            check(reading_blocks(pair).size()==1);
            pair.lines[1].words.front().background=0x14171a;
            check(reading_blocks(pair).size()==2);
            pair.lines[1].words.front().box.x=-1724;
            check(reading_blocks(pair).size()==1);
        }
        SourceLines text{{line(-1800, -900, 300, 20, L"First"), line(-1800, -870, 290, 20, L"Second"),
                          line(-1790, -840, 270, 20, L"Third")}};
        auto blocks = reading_blocks(text);
        check(blocks.size() == 1 && blocks[0].lines == std::vector<std::size_t>({0, 1, 2}));
        check(blocks[0].text == L"First\nSecond\nThird");
        text.lines.push_back(line(-1300, -900, 300, 20, L"Other"));
        text.lines.push_back(line(-1300, -870, 300, 20, L"Column"));
        blocks = reading_blocks(text);
        check(blocks.size() == 2 && blocks[0].text == L"First\nSecond\nThird" && blocks[1].text == L"Other\nColumn");
        for (const auto delta : {SourceBox{0, 100, 0, 0}, SourceBox{400, 30, 0, 0}, SourceBox{0, 30, 0, 22}})
        {
            SourceLines separate{{line(-1800, -900, 300, 20, L"First"),
                                  line(-1800 + delta.x, -900 + delta.y, 300, 20 + delta.height, L"Separate")}};
            check(reading_blocks(separate).size() == 2);
        }
        SourceLines displays{{line(-1800, -900, 300, 20, L"One"), line(-1800, -870, 300, 20, L"Two")}};
        displays.lines[1].monitor = {-2000, -1080, 2000, 1080};
        check(reading_blocks(displays).size() == 2);
        // Ink tops and descenders vary across one line. Separate cells
        // keep their targets and read in x order, even on a left monitor.
        {
            SourceLines cells{{line(-1100, -903, 30, 22, L"Right"), line(-1800, -900, 30, 18, L"Left"),
                               line(-1450, -902, 30, 20, L"Middle"), line(-1800, -840, 30, 18, L"Next")}};
            const auto ordered=reading_blocks(cells);
            check(ordered.size()==4 && ordered[0].text==L"Left" && ordered[1].text==L"Middle" &&
                  ordered[2].text==L"Right" && ordered[3].text==L"Next");
            check(ordered[0].lines.front()==1 && ordered[0].targets.front().x==-1800);
            // Consecutive near matches cannot pull the bottom row into
            // the first band's sort. The third cell starts a new band.
            SourceLines stairs{{line(-1100,-900,30,20,L"A"),line(-1300,-892,30,20,L"B"),
                                line(-1500,-884,30,20,L"C")}};
            const auto anchored=reading_blocks(stairs);
            check(anchored.size()==3 && anchored[0].text==L"B" && anchored[1].text==L"A" && anchored[2].text==L"C");
            SourceLines badges{{line(-1100,-906,30,20,L"D"),line(-1700,-901,30,10,L"A"),
                                line(-1300,-902,30,10,L"C"),line(-1500,-900,30,10,L"B")}};
            const auto aligned=reading_blocks(badges);
            check(aligned.size()==4 && aligned.front().text==L"A" && aligned.back().text==L"D");
            // All four boxes share a three-pixel strip despite the mixed
            // sizes. A fifth box below the smallest has no common strip.
            SourceLines sizes{{line(-1100,-906,30,6,L"D"),line(-1700,-903,30,18,L"A"),
                               line(-1300,-904,30,13,L"C"),line(-1500,-905,30,9,L"B"),
                               line(-1810,-896,30,10,L"E")}};
            const auto sizes_order=reading_blocks(sizes);
            check(sizes_order.size()==5);
            for(unsigned i=0;i<5;++i)check(sizes_order[i].text.front()==L'A'+i);
        }
        {
            // Repeated label/value lists with common baselines. Each list
            // is read from the top before moving across the next gutter.
            SourceLines board;
            for(int row=0;row<6;++row)for(int col=0;col<6;++col) {
                board.lines.push_back(line(-1830+col*300,-950+row*104,60,20,L"Name"));
                auto& w=board.lines.back().words.front();
                w.has_colors=true;
                w.background=(col/2)%2?0x203050:0xf4f4f4;
                w.foreground=(col/2)%2?0xffffff:0;
            }
            const auto grouped=reading_blocks(board);
            check(grouped.size()==36);
            for(unsigned i=0;i<36;++i)check(grouped[i].lines.front()==(i/12)*2+((i%12)/2)*6+i%2);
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
        }
        {
            // Distinct panes have unlike baselines and measured backgrounds.
            // Alternating column colours alone must not split a table.
            SourceLines panes;
            for(int i=0;i<4;++i) {
                panes.lines.push_back(line(-1750,-950+i*80,60,20,L"Name"));
                panes.lines.push_back(line(-1400,-920+i*80,60,20,L"Value"));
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
            for(int i=0;i<3;++i)marked.lines.push_back(line(-1500,-969+i*108,15,14,L"+"));
            const auto marked_order=reading_blocks(marked);
            size_t seen{};
            for(const auto& block:marked_order) {
                if(block.text==L"+")continue;
                check(block.text==(seen<4?L"Name":L"Value"));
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
            panes.lines.push_back(line(-1750,-1040,500,20,L"Overview"));
            const auto spanning=reading_blocks(panes);
            check(spanning.size()==9 && spanning[0].text==L"Overview");
            for(unsigned i=0;i<8;++i)check(spanning[i+1].lines.front()==i);
        }
        {
            // An aligned column is also a plausible continuation at this
            // pitch. Supported cells read across, individual paragraphs down.
            SourceLines table;
            for(int row=0;row<3;++row)
                for(int column=0;column<4;++column)
                    table.lines.push_back(line(-1850+column*210,-980+row*26,72,20,L"Entry"));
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
                icons.lines.push_back(line(-1560,y,24,16,L"HD"));
                for(int x:{-1800,-1680,-1560,-1440})
                    icons.lines.push_back(line(x,y+44,24,9,L"App"));
            }
            for(auto& item:icons.lines) {
                auto& word=item.words.front();
                word.has_colors=true;
                word.background=word.text==L"HD"?0x2162ab:0x18203c;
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
            for(int x:{-1750,-1200})grids.lines.push_back(line(x+60,-980,100,20,L"Group"));
            for(int row=0;row<3;++row)for(int x:{-1750,-1200})
                for(int col=0;col<3;++col)
                    grids.lines.push_back(line(x+100*col,-900+row*80,20,14,L"4"));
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
                columns.lines.push_back({monitor,{{{x,y,50,18},L"Read"},{{x+60,y,50,18},L"this"},
                                                   {{x+120,y,50,18},L"line"}}});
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
            auto outer = line(-1800, -900, 60, 20, L"Left");
            outer.words.push_back({{-1680, -900, 60, 20}, L"Right"});
            SourceLines nested{{outer, line(-1740, -900, 60, 20, L"Middle"),
                                line(-1800, -880, 180, 20, L"Below")}};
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
            SourceWord old{{100,100,100,20},L"Original"};old.origin=0;
            auto missing=old;missing.origin=1;missing.text=L"Additional";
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
            check(displaced?(original!=grouped.end() && original->text==L"Original"):
                (grouped[0].text==L"Original Additional"));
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
            const auto word = [](int x, int y, int w, int h, const wchar_t *text, std::uint32_t colour) {
                SourceWord value{{x, y, w, h}, text};
                value.has_colors = true;
                value.flat_paper = true; // a post on a plain page background
                value.foreground = colour;
                value.background = 0;
                return value;
            };
            const std::uint32_t white = 0xe7e9ea, grey = 0x71767b;
            SourceLines post{{SourceLine{page, {word(71, 25, 38, 16, L"Name", white), word(113, 26, 22, 12, L"Oz", white)}},
                              SourceLine{page, {word(163, 24, 102, 18, L"@handle-5h", grey)}},
                              SourceLine{page, {word(69, 50, 17, 13, L"lol", white), word(91, 50, 19, 13, L"he", white),
                                                word(131, 50, 66, 16, L"blocking", white), word(200, 54, 57, 12, L"anyone", white),
                                                word(298, 50, 51, 16, L"replies", white), word(423, 50, 37, 15, L"idea,", white),
                                                word(520, 50, 65, 16, L"negative", white), word(589, 54, 16, 9, L"or", white)}},
                              SourceLine{page, {word(69, 72, 61, 16, L"positive", white)}},
                              SourceLine{page, {word(162, 72, 38, 14, L"what", white), word(203, 76, 10, 10, L"a", white),
                                                word(216, 74, 28, 15, L"guy", white)}}}};
            auto grouped = reading_blocks(post);
            check(grouped.size() == 2 && grouped[0].text == L"Name Oz @handle-5h" &&
                  grouped[1].text == L"lol he blocking anyone replies idea, negative or\npositive what a guy");
            // Without the bridging row the matching gap is column evidence.
            auto columns = post;
            columns.lines.erase(columns.lines.begin() + 2);
            columns.lines[3].words[0].box.y = 47;columns.lines[3].words[1].box.y = 51;columns.lines[3].words[2].box.y = 49;
            columns.lines[2].words[0].box.y = 47;
            const auto cut = reading_blocks(columns);
            check(std::none_of(cut.begin(), cut.end(), [](const auto &b) { return b.text.find(L"Oz @handle") != std::wstring::npos; }));
            // Same colour: the header is not a different style and continues.
            for (auto &w : post.lines[1].words)
                w.foreground = white;
            check(reading_blocks(post).size() == 1);
        }
        // Hand-lettered dialogue: a regular pitch carries the paragraph over a
        // row gap a little wider than 0.9 heights; a raised "!" box joins its row.
        {
            const auto row = [&](int y, int h, const wchar_t *a, const wchar_t *b, const wchar_t *c) {
                return SourceLine{monitor, {{{-1800, y, 200, h}, a}, {{-1570, y, 200, h}, b}, {{-1340, y, 200, h}, c}}};
            };
            SourceLines bubble{{row(-950, 42, L"get", L"that", L"mixture"), row(-869, 49, L"asap", L"and", L"build"),
                                row(-783, 44, L"so", L"big", L"they"), row(-697, 41, L"start", L"spinning", L"in")}};
            auto grouped = reading_blocks(bubble);
            check(grouped.size() == 1 && grouped[0].text == L"get that mixture\nasap and build\nso big they\nstart spinning in");
            auto spaced = bubble;
            for (auto &w : spaced.lines[3].words)
                w.box.y += 40; // pitch no longer regular
            check(reading_blocks(spaced).size() == 2);
            bubble.lines.push_back({monitor, {{{-1115, -726, 220, 100}, L"GRAVE!"}}});
            grouped = reading_blocks(bubble);
            check(grouped.size() == 1 && grouped[0].text.ends_with(L"start spinning in GRAVE!"));
            bubble.lines.back().words[0].text = L"GRAVE";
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
                    table.lines.push_back(line(x, -1000 + 25 * i, 30, heights[i], L"kl"));
            const auto cells = reading_blocks(table);
            check(cells.size() == 8 && std::all_of(cells.begin(), cells.end(), [](const auto &b) { return b.lines.size() <= 2; }));
            // Running text at that pitch (two words, nothing beside them, rows
            // of one size class) keeps the round 7 pitch: one paragraph.
            SourceLines prose;
            const int prose_heights[] = {14, 13, 13, 14, 13, 13};
            for (int i = 0; i < 6; ++i)
                prose.lines.push_back(SourceLine{monitor, {{{-1800, -1000 + 25 * i, 60, prose_heights[i]}, L"word"},
                                                           {{-1730, -1000 + 25 * i, 60, prose_heights[i]}, L"more"}}});
            check(reading_blocks(prose).size() == 1);
            // Round 9 (generated TUNE pages): at one pitch, a row of smaller
            // type (0.71 of the height) is another size class; a pitch alone
            // does not carry it. Round 10: a pitch alone carries one text
            // size (heights within 0.9): a row of 0.86 is another size there,
            // a row of 0.93 continues.
            const auto sized = [&](int height) {
                SourceLines rows;
                for (const auto [top, h] : {std::pair{-1007, 14}, std::pair{-982, 14}, std::pair{-955, height}})
                    rows.lines.push_back(SourceLine{monitor, {{{-1800, top, 60, h}, L"word"}, {{-1730, top, 60, h}, L"more"},
                                                              {{-1660, top, 60, h}, L"text"}}});
                return reading_blocks(rows).size();
            };
            check(sized(10) == 2 && sized(12) == 2 && sized(13) == 1);
            // Round 10: a pitch alone carries a gap of at most one row height.
            // An ordinary pair (gap 0.9 heights) sets a 38 px pitch; the next
            // row 39 px on (gap 19 of 20) continues, 41 px on (gap 21) not.
            const auto spaced = [&](int third) {
                SourceLines rows;
                for (const int top : {-1000, -962, third})
                    rows.lines.push_back(SourceLine{monitor, {{{-1800, top, 60, 20}, L"word"}, {{-1730, top, 60, 20}, L"more"},
                                                              {{-1660, top, 60, 20}, L"text"}}});
                return reading_blocks(rows).size();
            };
            check(spaced(-923) == 1 && spaced(-921) == 2);
        }
        // Round 10: an unsure word drawn in place keeps the detector's box
        // (about twice its letters) for drawing; the box a screen reader and
        // the pointer get is its row's band, from two fitted words beside it.
        {
            const auto fitted = [&](int x, int y, int w, int h, const wchar_t *text) {
                SourceWord word{{x, y, w, h}, text};
                word.has_quad = true;
                word.quad = {0, 0, float(w), 0, float(w), float(h), 0, float(h)};
                return word;
            };
            const auto unsure = [&](int x, int y, int w, int h, const wchar_t *text) {
                SourceWord word{{x, y, w, h}, text};
                word.drawing = SourceWord::Drawing::approximate;
                word.approximate = true;
                return word;
            };
            SourceLines row{{SourceLine{monitor, {fitted(-1800, -900, 60, 14, L"Some"), fitted(-1730, -900, 50, 14, L"text")}},
                             SourceLine{monitor, {unsure(-1670, -907, 70, 28, L"unsure")}},
                             SourceLine{monitor, {fitted(-1590, -900, 40, 14, L"here")}}}};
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
            heading.lines[1].words[0].text = L"Hi";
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
            const auto coloured = [](int x, int y, int w, int h, const wchar_t *text, std::uint32_t colour, bool flat) {
                SourceWord value{{x, y, w, h}, text};
                value.has_colors = true;
                value.flat_paper = flat;
                value.foreground = colour;
                value.background = 0;
                return value;
            };
            const std::uint32_t grey = 0x373737, yellow = 0xd4be3d;
            SourceLines caption{{SourceLine{monitor, {coloured(-1800, -900, 24, 20, L"is", grey, true), coloured(-1770, -900, 96, 20, L"passes", grey, true),
                                                      coloured(-1668, -900, 60, 20, L"after", grey, true)}},
                                 SourceLine{monitor, {coloured(-1800, -867, 57, 20, L"ability", yellow, false)}}}};
            const auto kept = reading_blocks(caption);
            check(kept.size() == 1 && kept[0].text == L"is passes after\nability");
            caption.lines[1].words[0].flat_paper = true;
            check(reading_blocks(caption).size() == 2);
            // Thumbnail lettering on a picture: two words that measure the
            // same ink are evidence (a white title above a gold map label);
            // two words that disagree (a caption over a face) are not.
            const std::uint32_t white = 0xffffff;
            SourceLines thumbnail{{SourceLine{monitor, {coloured(-1800, -900, 38, 34, L"ON", white, false),
                                                        coloured(-1755, -900, 122, 37, L"REQUEST", white, false)}},
                                   SourceLine{monitor, {coloured(-1800, -852, 16, 34, L"SAN", 0x98895a, false),
                                                        coloured(-1784, -855, 48, 49, L"FRANCISCO", 0xad9c81, false)}}}};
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
            SourceWord moved{{285, 340, 40, 16}, L"moved"};
            moved.drawing = SourceWord::Drawing::approximate_separate;
            moved.reading_box = {285, 385, 40, 16};
            SourceLines caption{{SourceLine{page, {{{175, 385, 100, 31}, L"one"}, {{333, 375, 127, 51}, L"two"}, {{468, 384, 110, 43}, L"three"}}},
                                 SourceLine{page, {moved}}}};
            const auto restored = decode_source_lines(encode_source_lines(caption));
            check(restored.lines[1].words[0].reading_box.y == 385);
            const auto grouped = reading_blocks(restored);
            check(grouped.size() == 1 && grouped[0].text == L"one moved two three");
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
            repeated.lines[1].words[0].text = L"One";
            repeated.lines[1].words[0].reading_box = {200, 385, 40, 16};
            const auto silent = reading_blocks(repeated);
            check(silent.size() == 1 && silent[0].text == L"one two three" && silent[0].silent == 1 &&
                  silent[0].lines.back() == 1 && silent[0].bounds.y <= drawn.y);
            // Round 9: the same text only BESIDE the word (a repeated word in
            // the next column of a grid, "OkuRead Read") is not that word's
            // ink: it keeps its own target and text, as in round 7.
            repeated.lines[1].words[0].reading_box = {278, 385, 40, 16};
            const auto beside_repeat = reading_blocks(repeated);
            check(beside_repeat.size() == 2 && beside_repeat[0].silent == 0 && beside_repeat[1].silent == 0 &&
                  beside_repeat[1].text == L"One");
            // Contained text ("G" of "GRAVE!") and a covered box with the
            // same reading are silent too.
            auto letter = restored;
            letter.lines[1].words[0].text = L"T";
            letter.lines[1].words[0].reading_box = {340, 380, 30, 40};
            const auto contained = reading_blocks(letter);
            check(contained.size() == 1 && contained[0].text == L"one two three" && contained[0].silent == 1);
            // One or two letters only beside a word that contains them (not
            // on it) are not silent: they keep their own target and text.
            auto beside = restored;
            beside.lines[1].words[0].text = L"o";
            beside.lines[1].words[0].reading_box = {278, 385, 40, 16};
            const auto kept = reading_blocks(beside);
            check(kept.size() == 2 && kept[0].silent == 0 && kept[1].silent == 0);
            // The read document follows: the silent word is neither in its
            // group's paragraph nor appended as a word without a position.
            for (std::uint32_t n = 0; n < 4; ++n)
                (n < 3 ? letter.lines[0].words[n] : letter.lines[1].words[0]).origin = n;
            const std::vector<DocumentPage> letter_page{
                {page, {{0, 0, L"one"}, {1, 0, L"two"}, {2, 0, L"three"}, {3, 1, L"T"}}}};
            check(block_reading_text(letter, letter_page) == L"Monitor 1\none two three\n\n");
            // A clipped word (drawn in a free strip of its own box, in place)
            // now carries that box, so its second reading of "two three" is
            // seen and kept silent; with unrelated text it reads in its row at
            // its drawn box, as before.
            SourceWord strip{{333, 364, 245, 11}, L"twothree"};
            strip.drawing = SourceWord::Drawing::approximate;
            strip.reading_box = {333, 364, 245, 60};
            SourceLines clipped{{caption.lines[0], SourceLine{page, {strip}}}};
            const auto clipped_back = decode_source_lines(encode_source_lines(clipped));
            check(clipped_back.lines[1].words[0].reading_box.height == 60 &&
                  clipped_back.lines[1].words[0].drawing == SourceWord::Drawing::approximate);
            const auto strip_groups = reading_blocks(clipped_back);
            check(strip_groups.size() == 1 && strip_groups[0].text == L"one two three" && strip_groups[0].silent == 1);
            auto unrelated = clipped_back;
            unrelated.lines[1].words[0].text = L"above";
            check(reading_blocks(unrelated).size() == 2);
            // Round 9 (corpus pages): a run-together reading over a word that
            // nobody else reads ("three" missing) is not silent; it is read.
            auto run_together = clipped_back;
            run_together.lines[0].words.pop_back();
            const auto run_groups = reading_blocks(run_together);
            check(std::none_of(run_groups.begin(), run_groups.end(), [](const auto &b) { return b.silent != 0; }) &&
                  std::any_of(run_groups.begin(), run_groups.end(), [](const auto &b) { return b.text == L"twothree"; }));
            // A fuller reading over an accepted fragment of the same word (the
            // fragment reads a third of it) is not silent: the row reads the
            // fragment and the whole word, as before round 8, never only the
            // fragment.
            {
                SourceWord full{{180, 385, 55, 16}, L"journal"};
                full.drawing = SourceWord::Drawing::approximate;
                full.reading_box = {150, 385, 85, 16};
                SourceLines fragment{{SourceLine{page, {{{100, 385, 40, 16}, L"the"}, {{150, 385, 30, 16}, L"jou"},
                                                        {{240, 385, 50, 16}, L"river"}}},
                                      SourceLine{page, {full}}}};
                const auto fragment_groups = reading_blocks(decode_source_lines(encode_source_lines(fragment)));
                check(fragment_groups.size() == 1 && fragment_groups[0].silent == 0 &&
                      fragment_groups[0].text == L"the jou journal river");
                // Read across its width by the same word: silent, read once.
                fragment.lines[0].words[1] = {{150, 385, 85, 12}, L"journal"};
                fragment.lines[0].words[2].box.x = 245;
                fragment.lines[1].words[0].box = {150, 397, 85, 4};
                const auto whole = reading_blocks(fragment);
                check(whole.size() == 1 && whole[0].silent == 1 && whole[0].text == L"the journal river");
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
                check(banded_groups.size() == 1 && banded_groups[0].text == L"one two three" && banded_groups[0].silent == 1);
            }
            // The same word with one letter misread ("Jensen" read "lensen"),
            // its box inside the word: silent. Two letters in six keep their
            // own target (covered, round 7); a box the word barely touches
            // is a moved word over unread ink and reads in its row.
            auto misread = restored;
            misread.lines[0].words[0].text = L"Jensen";
            misread.lines[1].words[0].text = L"lensen";
            misread.lines[1].words[0].reading_box = {190, 385, 60, 16};
            const auto misread_groups = reading_blocks(misread);
            check(misread_groups.size() == 1 && misread_groups[0].text == L"Jensen two three" && misread_groups[0].silent == 1);
            misread.lines[1].words[0].text = L"lenson";
            check(reading_blocks(misread).size() == 2);
            misread.lines[1].words[0].text = L"lensen";
            misread.lines[1].words[0].reading_box = {270, 385, 60, 16}; // 5 of 60 columns covered
            const auto touching = reading_blocks(misread);
            check(touching.size() == 1 && touching[0].silent == 0 && touching[0].text == L"Jensen lensen two three");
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
            check(styled_groups.size() == 1 && styled_groups[0].text == L"one moved two three");
        }
        // Round 8, video page: a red display title on a thumbnail ends 44 px
        // left of a small white recommendation title on the same row. Other
        // ink and taller type with a gap wider than the small text is tall:
        // another item. Same colour, or a word space, still continues.
        {
            const SourceBox page{0, 0, 2000, 1061};
            const auto word = [](int x, int y, int w, int h, const wchar_t *text, std::uint32_t colour) {
                SourceWord value{{x, y, w, h}, text};
                value.has_colors = true;
                value.foreground = colour;
                value.background = 0x0f0f0f;
                return value;
            };
            const std::uint32_t red = 0xe02a1e, white = 0xf1f1f1;
            SourceLines card{{SourceLine{page, {word(1462, 264, 125, 22, L"CHEATING", red), word(1601, 264, 115, 23, L"WEIRDOS", red)}},
                              SourceLine{page, {word(1760, 267, 28, 14, L"The", white), word(1793, 267, 63, 14, L"Endless", white),
                                                word(1861, 267, 47, 14, L"Battle", white)}},
                              SourceLine{page, {word(1757, 292, 62, 17, L"Against", white), word(1824, 292, 72, 15, L"Cheaters", white)}}}};
            auto grouped = reading_blocks(card);
            check(grouped.size() == 2 && std::any_of(grouped.begin(), grouped.end(), [](const auto &b) {
                      return b.text == L"The Endless Battle\nAgainst Cheaters";
                  }));
            auto same = card;
            for (auto &w : same.lines[0].words)
                w.foreground = white;
            check(reading_blocks(same)[0].text.starts_with(L"CHEATING WEIRDOS The Endless Battle"));
            auto close = card;
            for (auto &w : close.lines[1].words)
                w.box.x -= 40; // a word space after the display words
            check(reading_blocks(close)[0].text.starts_with(L"CHEATING WEIRDOS The"));
            // A selected chip (dark ink, narrow letters, same height) beside
            // the other chips still shares their row.
            SourceLines chips{{SourceLine{page, {word(1432, 225, 18, 14, L"All", 0x0f0f0f)}},
                               SourceLine{page, {word(1487, 226, 36, 12, L"From", white), word(1527, 225, 38, 13, L"Linus", white),
                                                 word(1569, 225, 34, 13, L"Tech", white), word(1607, 225, 30, 16, L"Tips", white)}}}};
            const auto chip_row = reading_blocks(chips);
            check(chip_row.size() == 1 && chip_row[0].text == L"All From Linus Tech Tips");
        }
        // At a clipped fitted edge, a suffix with ink on both sides is a
        // pointer alias. A separate mask must keep the letters read aloud.
        {
            const SourceBox page{0, 0, 400, 300};
            SourceWord peer{{100, 100, 40, 20}, L"the"};
            peer.has_quad=true;
            peer.quad={0,0,40,0,40,20,0,20};
            SourceWord suffix{{140, 100, 10, 20}, L"e"};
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
            check(together.size()==1 && together[0].text==L"the" && together[0].silent==1);
            check(!word_is_drawn(clipped_suffix,1,0));
            auto separate=mask(16,10,-6);
            for(unsigned y=0;y<separate->height;++y)
                separate->bits[y*separate->stride()] &= static_cast<std::uint8_t>(~0x60U);
            clipped_suffix.lines[1].words[0].ink_cover=separate;
            const auto apart=reading_blocks(clipped_suffix);
            check(std::none_of(apart.begin(),apart.end(),[](const auto& block){return block.silent!=0;}));
            check(std::any_of(apart.begin(),apart.end(),[](const auto& block){return block.text.ends_with(L"e") && block.text!=L"the";}));
            check(!clipped_suffix_alias(clipped_suffix.lines[1].words[0],peer));
        }

        // A silent second recognition that does not fit its host's block
        // (32 lines) keeps its own target and text.
        {
            SourceLines full;
            for (unsigned i = 0; i < 32; ++i)
                full.lines.push_back({monitor, {{{-1800, static_cast<int>(-1000 + i * 30), 100, 20}, L"Generated"}}});
            SourceWord again{{-1600, -1000, 100, 20}, L"Generated"};
            again.drawing = SourceWord::Drawing::approximate_separate;
            again.reading_box = {-1800, -1000, 100, 20};
            full.lines.push_back({monitor, {again}});
            const auto limited = reading_blocks(full);
            check(limited.size() == 2 && limited[0].lines.size() == 32 && limited[0].silent == 0 &&
                  limited[1].lines == std::vector<std::size_t>{32} && limited[1].text == L"Generated");
        }
        // Read document: one paragraph per reading group, accepted words
        // without a native position after the groups of their monitor.
        {
            check(paragraph_text(L"These Al Game Mash-\nups are\nCURSED") == L"These Al Game Mash-ups are CURSED");
            check(paragraph_text(L"one -\nTwo") == L"one - Two");
            SourceLines batch{{line(-1800, -900, 300, 20, L"First"), line(-1800, -870, 290, 20, L"Second"),
                               line(-1000, -500, 200, 20, L"Elsewhere")}};
            batch.lines[0].words[0].origin = 0;batch.lines[1].words[0].origin = 1;batch.lines[2].words[0].origin = 3;
            const std::vector<DocumentPage> pages{{monitor, {{0, 4, L"First"}, {1, 5, L"Second"}, {2, 7, L"Kept"}, {3, 8, L"Elsewhere"}}}};
            check(block_reading_text(batch, pages) == L"Monitor 1\nFirst Second\nElsewhere\nKept\n\n");
            check(block_reading_text({}, pages) == L"Monitor 1\nFirst\nSecond\nKept\nElsewhere\n\n");
            // A document-only word with a usable detection goes between the
            // paragraphs. It never splits, replaces or duplicates a group.
            auto located=pages;
            auto& q=located.front().words[2].quad;
            q={120,315,166,315,166,337,120,337};
            check(block_reading_text(batch,located)==L"Monitor 1\nFirst Second\nKept\nElsewhere\n\n");
            check(batch.lines.size()==3 && reading_blocks(batch).size()==2);
            // Fully unplaced rows can still be ordered on their own
            // monitor. Keep same-line spaces, then the geometry-free tail.
            located.push_back({{0,0,1920,1080},{{4,7,L"right",{620,60,680,60,680,80,620,80}},
                                               {5,7,L"left",{200,62,240,62,240,80,200,80}},
                                               {6,8,L"tail"}}});
            check(block_reading_text(batch,located)==L"Monitor 1\nFirst Second\nKept\nElsewhere\n\n"
                                                       L"Monitor 2\nleft right\ntail\n\n");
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
            SourceLine item{{0, 0, 2000, 20000}, {{{10, static_cast<int>(10 + i * 30), 100, 20}, L"Generated"}}};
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
        extra.lines.push_back({{0, 0, 2000, 20000}, {{{10, 18000, 100, 20}, L"Extra"}}});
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
