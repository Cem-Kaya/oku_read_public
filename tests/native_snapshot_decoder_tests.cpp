// Oracle-independent unit invariants for the native decoder, derived from
// the baseline sources (snapshot.hpp, text_policy.hpp, source_export.hpp,
// snapshot_wire.hpp). Byte equality against the qualified Qt oracle itself
// is proven separately by tests/differential.py; these checks pin the rules
// so a table or port regression fails even without the oracle binary.
#include "snapshot_native.hpp"
#include "unicode_tables.hpp"
#include "source_overlap.hpp"
#include "best_effort_source.hpp"
#include "reading_document.hpp"
#include "worker_word_wire.hpp"
#include <cmath>
#include <cstdio>
#include <limits>

// Pin the independent ORP3 byte layout, including all reserved low bits.
namespace okuread::prototype::worker_word_flags {
static_assert([] {
    for (std::uint32_t flags = 0; flags < 256U; ++flags) {
        const bool expected_valid = (flags & ~111U) == 0U && !((flags & 64U) != 0U && (flags & 32U) == 0U);
        if (valid(flags) != expected_valid)
            return false;
        if (valid_letter_bands_geometry(flags) != ((flags & 14U) == 8U))
            return false;
    }
    for (unsigned mask = 0; mask < 64U; ++mask) {
        const Fields f{
            .needs_verification = (mask & 1U) != 0U,
            .geometry_valid = (mask & 2U) != 0U,
            .from_curve = (mask & 4U) != 0U,
            .ink_fitted = (mask & 8U) != 0U,
            .letter_bands = (mask & 16U) != 0U,
            .seeded_bands = (mask & 32U) != 0U,
        };
        const std::uint32_t bits = encode(f);
        const bool letters = f.letter_bands && f.geometry_valid && f.ink_fitted && !f.from_curve;
        const std::uint32_t expected =
            (letters ? 32U : 0U) | (letters && f.seeded_bands ? 64U : 0U) |
            (f.needs_verification ? 1U : 0U) | (f.geometry_valid ? 0U : 2U) |
            (f.from_curve ? 4U : 0U) | (f.ink_fitted ? 8U : 0U);
        if (bits != expected || !valid(bits))
            return false;
        if (has(bits, letter_bands) && !valid_letter_bands_geometry(bits))
            return false;
        if (has(bits, seeded_bands) && !has(bits, letter_bands))
            return false;
    }
    return true;
}());
}

namespace {
using namespace okuread::native_decode;
using namespace okuread::prototype;
int failures{};

void check(bool condition, const char* name) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}
bool encoding_rejected(const std::string& utf8) {
    try {
        (void)decode_utf8_strict(utf8);
        return false;
    } catch (const std::runtime_error& error) {
        return std::string_view(error.what()) == "Invalid recognized text encoding.";
    }
}
bool risk(const okuread::text_string& text) { return high_risk_token(text); }

struct WordSpec {
    std::string utf8{"Token"};
    std::array<float, 8> quad{10.F, 10.F, 120.F, 10.F, 120.F, 40.F, 10.F, 40.F};
    float confidence{.99F};
    std::uint32_t flags{8};
    unsigned line{};
    std::uint32_t foreground{}, background{0xffffff}, has_colors{1};
    float curve{0.F};
};
ipc::Writer payload(std::vector<WordSpec> words, std::array<int, 4> page = {0, 0, 640, 480},
                    double elapsed = 1.0, unsigned masked = 0) {
    ipc::Writer w;
    w.token({5, 7});
    w.value(1U);
    for (const int n : page) w.value(n);
    w.value(static_cast<std::uint32_t>(words.size()));
    for (const auto& word : words) {
        w.text(word.utf8);
        for (const float n : word.quad) w.value(n);
        w.value(word.confidence);
        w.value(word.flags);
        w.value(word.line);
        w.value(word.foreground);
        w.value(word.background);
        w.value(word.has_colors);
        w.value(word.curve);
    }
    w.value(elapsed);
    w.value(std::uint64_t{});
    w.value(0.);
    w.value(0.);
    w.value(1U);
    w.value(masked);
    return w;
}
unsigned decode_code(const ipc::Writer& w) {
    ipc::Reader reader{w.bytes};
    try {
        (void)decode_snapshot(reader);
        return 0;
    } catch (const std::exception& error) {
        return snapshot_error_code(error.what());
    }
}
Snapshot decode_ok(const ipc::Writer& w) {
    ipc::Reader reader{w.bytes};
    return decode_snapshot(reader);
}
} // namespace

int main() {
    {
        const std::array<float,8> outside{-4,-18,250,-18,250,80,-4,80};
        const auto clipped=bounded_reading_geometry(outside,200,100);
        check(clipped && clipped->approximate && clipped->quad==std::array<float,8>{0,0,200,0,200,80,0,80},"Finite visual overshoot retains bounded reading coordinates");
        auto invalid=outside;invalid[0]=std::numeric_limits<float>::quiet_NaN();
        check(!bounded_reading_geometry(invalid,200,100),"Malformed coordinates are not converted to a guessed box");
        check(!bounded_reading_geometry({-20,0,-10,0,-10,20,-20,20},200,100),"Wholly off-screen geometry has no guessed anchor");
        check(!bounded_reading_geometry({110,95,95,110,195,210,210,195},100,100),"A polygon-disjoint corner has no guessed anchor despite AABB overlap");
        const auto diagonal=bounded_reading_geometry({90,95,95,90,115,110,110,115},100,100);
        check(diagonal && diagonal->approximate && diagonal->quad[0]>=90 && diagonal->quad[2]<=100,"A genuinely intersecting diagonal keeps bounded reading");
        // An oblique intersection used to land at -5.55e-17. The worker must
        // send an exact boundary without relaxing the decoder's input checks.
        const std::array<float,8> crossing{401.4888F,-.490410417F,460.944F,.465219319F,
                                           457.972015F,185.368439F,398.516846F,184.412811F};
        const auto top_edge=bounded_reading_geometry(crossing,832,236);
        check(top_edge && top_edge->approximate && top_edge->quad[1]==0 && top_edge->quad[3]==0,"Exact top edge after clipping");
        auto transposed=crossing;
        for(unsigned i=0;i<8;i+=2)std::swap(transposed[i],transposed[i+1]);
        const auto left_edge=bounded_reading_geometry(transposed,236,832);
        check(left_edge && left_edge->approximate && left_edge->quad[0]==0 && left_edge->quad[6]==0,"Exact left edge after clipping");
        struct ProducerWord {
            okuread::LetterBands letters;
            std::string text{"Complete"};std::array<float,8> quad{-4,-18,250,-18,250,80,-4,80};float confidence{.99F},curve_error{};
            bool needs_verification{},geometry_valid{true},from_curve{},ink_fitted{true},seeded_core{true};unsigned line{};
            struct{int foreground[3]{},background[3]{255,255,255};int valid{1};}colors;
            std::uint8_t paper_spread{2};
        } first;
        auto second=first;second.text="Other";second.quad={10,85,90,85,90,99,10,99};second.line=1;
        second.letters={5,{{0,45,3,250},{55,95,4,250},{106,144,3,250},{155,193,2,250},{201,255,3,250}}};
        ipc::Writer transport;transport.token({5,7});transport.value(1U);for(const auto v:{0,0,200,100})transport.value(v);transport.value(2U);
        append_worker_word(transport,first,200,100);append_worker_word(transport,second,200,100);
        transport.value(1.);transport.value(std::uint64_t{});transport.value(0.);transport.value(0.);transport.value(1U);transport.value(0U);
        const auto snapshot=decode_ok(transport);
        check(snapshot.pages[0].words.size()==2 && !snapshot.pages[0].words[0].geometry_valid && !snapshot.pages[0].words[0].ink_fitted,"Wire repair never promotes an approximate precise fit");
        check(snapshot.pages[0].words[0].flat_paper && snapshot.pages[0].words[1].flat_paper,"The worker's paper spread reaches the decoder");
        check(reading_text(snapshot,false).find(OKUREAD_TEXT("Complete\nOther"))!=okuread::text_string::npos,"One bad visual fit does not reject the complete document");
        check(snapshot.pages[0].words[1].seeded_bands && snapshot.pages[0].words[1].letters.count==5 && snapshot.pages[0].words[1].letters.values[3].left==155,"Worker letter geometry round trip");
        const auto exported=export_source_lines(snapshot,true);
        const auto roundtrip=okuread::reading_fixture::decode_source_lines(okuread::reading_fixture::encode_source_lines(exported.batch));
        bool found_bands=false;
        for(const auto& line:roundtrip.lines)for(const auto& word:line.words)
            found_bands |= word.seeded_bands && word.letters.count==5;
        check(found_bands,"Seeded letter bands reach the retained renderer");
        check(encode_app_stdout(snapshot).code==0,"Repaired worker packet reaches the app protocol");
    }
    {
        // Decision 0026: the colour field also carries how flat the paper is. Earlier
        // producers wrote 0 or 1 there, which still means "paper not measured".
        using okuread::prototype::encode_color_flags;using okuread::prototype::decode_color_flags;
        static_assert(encode_color_flags(1,255)==1U && encode_color_flags(0,255)==0U && encode_color_flags(1,0)==0x101U);
        static_assert(decode_color_flags(1U) && decode_color_flags(1U)->has_colors && !decode_color_flags(1U)->flat_paper);
        static_assert(decode_color_flags(encode_color_flags(1,6))->flat_paper && !decode_color_flags(encode_color_flags(1,7))->flat_paper);
        static_assert(!decode_color_flags(encode_color_flags(0,0))->flat_paper && decode_color_flags(encode_color_flags(1,254))->spread==254);
        static_assert(!decode_color_flags(2U) && !decode_color_flags(0x10001U));
        WordSpec flat;flat.utf8="Flat";flat.has_colors=encode_color_flags(1,3);
        auto grainy=flat;grainy.utf8="Grainy";grainy.line=1;grainy.quad={10,60,120,60,120,90,10,90};grainy.has_colors=encode_color_flags(1,40);
        auto unmeasured=grainy;unmeasured.utf8="Unmeasured";unmeasured.line=2;unmeasured.quad={10,110,160,110,160,140,10,140};unmeasured.has_colors=1;
        const auto snapshot=decode_ok(payload({flat,grainy,unmeasured}));
        const auto& words=snapshot.pages[0].words;
        check(words[0].has_colors && words[0].flat_paper && words[1].has_colors && !words[1].flat_paper && words[2].has_colors && !words[2].flat_paper,
              "Paper flatness follows the measured spread");
        const auto exported=export_source_lines(snapshot,true,true);
        unsigned flat_words{},drawn{};
        for(const auto& line:exported.batch.lines)for(const auto& word:line.words){++drawn;flat_words+=word.flat_paper;check(word.flat_paper==(word.text==OKUREAD_TEXT("Flat")),"Only the flat word is exported as flat");}
        check(drawn==3 && flat_words==1,"Flat paper reaches the drawing source");
        const auto restored=okuread::reading_fixture::decode_source_lines(okuread::reading_fixture::encode_source_lines(exported.batch));
        unsigned restored_flat{};for(const auto& line:restored.lines)for(const auto& word:line.words)restored_flat+=word.flat_paper;
        check(restored_flat==1,"Flat paper survives the source-lines packet");
        WordSpec invalid;invalid.has_colors=2;check(decode_code(payload({invalid}))!=0,"An unknown colour flag is refused");
    }
    {
        WordSpec first;first.utf8="Visible";first.flags=2;first.quad={20,20,140,20,140,50,20,50};
        auto second=first;second.utf8="Overlap";second.line=1;
        const auto snapshot=decode_ok(payload({first,second}));
        const auto strict=export_source_lines(snapshot,true);
        const auto approximate=export_source_lines(snapshot,true,true);
        check(strict.coverage.displayed_words==1 && strict.coverage.reading_only_words==1,"Strict diagnostic preserves its no-fit policy");
        check(approximate.coverage.displayed_words==2 && approximate.coverage.reading_only_words==0,"Default approximation retains both full literals");
        check(approximate.batch.lines[0].words[0].box.x==strict.batch.lines[0].words[0].box.x &&
              approximate.batch.lines[0].words[0].box.y==strict.batch.lines[0].words[0].box.y,"Approximation preserves the old positioned target");
        for(const auto& line:approximate.batch.lines)for(const auto& word:line.words)
            check(word.can_draw() && !word.has_quad && word.approximate,"An unfitted literal gets flat drawing without source-fit authority");
        check(!snapshot.pages[0].words[0].geometry_valid && !snapshot.pages[0].words[0].ink_fitted,"Approximate export leaves raw OCR authority unchanged");
        const auto encoded=encode_app_stdout(snapshot);check(encoded.code==0,"Approximate source keeps complete OAN1 output");
        // The detector's direction orders text only when no pass fitted ink.
        auto rising=first;rising.utf8="Rising";rising.line=2;rising.quad={20,140,140,100,150,130,30,170};
        const auto axes=[&](const Snapshot& page,bool retain,bool keep_quad) {
            unsigned count{};
            for(const auto& line:export_source_lines(page,true,retain,keep_quad).batch.lines)for(const auto& word:line.words)
                if(word.reading_axis[2]>0) {
                    ++count;
                    check(!word.has_quad && word.is_approximate(),"A detector direction never carries drawing geometry");
                    if(word.text==OKUREAD_TEXT("Rising"))
                        check(word.reading_axis[0]==120 && word.reading_axis[1]==-40 && std::abs(word.reading_axis[2]-std::hypot(10.F,30.F))<1e-3F,
                              "A detector direction follows the top edge and the height of the word");
                }
            return count;
        };
        const auto loose=decode_ok(payload({first,rising}));
        check(axes(loose,true,false)==2,"A page without fitted ink exports every detector direction");
        check(axes(loose,false,false)==0 && axes(loose,true,true)==0,"Strict and quad-preserving exports carry no detector direction");
        auto fitted=first;fitted.utf8="Fitted";fitted.flags=8;fitted.line=3;fitted.quad={20,200,140,200,140,230,20,230};
        check(axes(decode_ok(payload({first,rising,fitted})),true,false)==0,"One fitted word keeps the measured reading order");
        // Origins include uncertain words that never enter the overlap scan.
        auto uncertain=first;uncertain.confidence=.1F;uncertain.line=2;
        auto distant=first;distant.utf8="Distant";distant.line=3;distant.quad={20,120,140,120,140,150,20,150};
        const auto sparse=export_source_lines(decode_ok(payload({uncertain,distant,first,second})),true);
        check(sparse.coverage.recognized_words==4 && sparse.coverage.uncertain_words==1 &&
              sparse.coverage.displayed_words==2 && sparse.coverage.reading_only_words==2 &&
              sparse.coverage.overlap_words==1 && sparse.batch.lines.size()==2 &&
              sparse.batch.lines[0].words.front().origin==1 && sparse.batch.lines[1].words.front().origin==2,
              "Overlapping targets retain their original indices after filtering");
    }
    // --- measured classification tables: spot rules from text_policy.hpp ---
    check(unit_accepted(u'a') && unit_accepted(u'Z') && unit_accepted(u'0'), "ascii letter/digit accepted");
    check(!unit_accepted(u'|'), "bare vertical stroke rejected despite Sm category");
    check(!risk(OKUREAD_TEXT("src/**/tests/{io,ui}/[A-Z]*_fixture.?(spec|test).ts")) && !risk(OKUREAD_TEXT("(png|jpeg)")),
          "read printed alternatives without changing punctuation");
    check(risk(OKUREAD_TEXT("|")) && risk(OKUREAD_TEXT("foo|bar")) && risk(OKUREAD_TEXT("(I|l)")) && risk(OKUREAD_TEXT("(aa||bb)")) &&
          risk(OKUREAD_TEXT("(aa|bb")) && risk(OKUREAD_TEXT("(aa|bb)|")), "ambiguous strokes stay restricted");
    check(!unit_accepted(u'`'), "grave accent not in punctuation set");
    check(unit_accepted(u'~') && unit_accepted(u'<') && unit_accepted(u'>'), "math symbols accepted");
    check(unit_accepted(u'\u00B0') && unit_accepted(u'\u25B3'), "degree and triangle special cases");
    check(unit_accepted(u'\u00BD') && unit_accepted(u'\u00B2'), "Number_Other accepted");
    check(!unit_accepted(u'\u0660') && !unit_accepted(u'\u0966'), "non-ASCII decimal digits rejected");
    check(!unit_accepted(u'\u02B0'), "Letter_Modifier rejected");
    for(const auto mark:{0x3005,0x3035,0x309d,0x309e,0x30fc,0x30fd,0x30fe,0xff9e,0xff9f})
        check(unit_accepted(static_cast<std::uint16_t>(mark)),"Japanese spelling mark accepted");
    check(!unit_accepted(0x207f) && !unit_accepted(0x2092),"superscript and subscript letters retain restriction");
    check(unit_accepted(0x00a5) && unit_accepted(0x20ba) && unit_accepted(0x20b9),"currency symbols preserve prices");
    for(const auto symbol:{0x00a9,0x00ae,0x2122,0x2103,0x2109})
        check(unit_accepted(static_cast<std::uint16_t>(symbol)),"common legal and temperature symbols retain text");
    for(unsigned digit=0xff10;digit<=0xff19;++digit)
        check(unit_accepted(static_cast<std::uint16_t>(digit)),"full-width decimal digits accepted literally");
    check(unit_accepted(u'\u20AC') && unit_accepted(u'\u00A3'), "currency signs from literal set");
    check(unit_accepted(u'\u00B7') && unit_accepted(u'\u2022'), "ordinary heading separators accepted");
    check(unit_accepted(u'\u30FB') && unit_accepted(u'\uFF65') && unit_accepted(u'\u060C') &&
          unit_accepted(u'\u061F') && unit_accepted(u'\u3001') && unit_accepted(u'\u3002'),
          "language-specific punctuation is ordinary printed text");
    check(unit_accepted(u'_') && !unit_accepted(u'\\'), "literal underscore accepted; backslash still needs file token");
    check(!unit_accepted(0xD800) && !unit_accepted(0xDFFF), "surrogate units rejected");
    check(!unit_accepted(0xFEFF) && !unit_is_space(0xFEFF), "FEFF measured non-space, non-accepted");
    unsigned accept_count{}, space_count{};
    std::vector<std::uint16_t> spaces;
    for (unsigned u = 0; u < 65536; ++u) {
        accept_count += unit_accepted(static_cast<std::uint16_t>(u)) ? 1 : 0;
        if (unit_is_space(static_cast<std::uint16_t>(u))) { ++space_count; spaces.push_back(static_cast<std::uint16_t>(u)); }
    }
    // Measured after accepting ordinary punctuation, currencies and nine
    // Japanese spelling marks, preserving the backslash file-token gate. Probes
    // started at 0x20, so units below are 0.
    check(accept_count == 50691, "accept population matches measured sweep");
    // QChar::isSpace population: 20 units in the probed range plus the five
    // unreachable C0 whitespace units gen_tables marks for fidelity.
    const std::vector<std::uint16_t> expected_spaces{0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x20, 0x85, 0xA0, 0x1680,
        0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006, 0x2007, 0x2008, 0x2009, 0x200A,
        0x2028, 0x2029, 0x202F, 0x205F, 0x3000};
    check(spaces == expected_spaces && space_count == expected_spaces.size(), "space set matches measured sweep");

    // --- strict UTF-8 acceptance (oracle round-trip set) ---
    check(!encoding_rejected("Hello"), "ascii accepted");
    check(!encoding_rejected("a\xC3\xA9" "b"), "two-byte accepted");
    check(!encoding_rejected("a\xE2\x82\xAC" "b"), "three-byte accepted");
    check(decode_utf8_strict("a\xF0\x9F\x98\x80" "b").size() == 4, "supplementary becomes surrogate pair");
    check(!encoding_rejected("a\xEF\xBF\xBD" "b"), "FFFD itself accepted");
    check(!encoding_rejected("a\xEF\xB7\x90" "b") && !encoding_rejected("a\xEF\xBF\xBE" "b") &&
          !encoding_rejected("a\xEF\xBF\xBF" "b"), "noncharacters accepted");
    check(!encoding_rejected("a\xC2\x80" "b") && !encoding_rejected("a\xC2\x9F" "b"), "C1 controls accepted");
    check(encoding_rejected(std::string("a\0b", 3)), "NUL rejected");
    check(encoding_rejected("a\x7F" "b") && encoding_rejected("a\tb") && encoding_rejected("a\nb"), "C0/DEL rejected");
    check(encoding_rejected("a\xC0\xAF" "b") && encoding_rejected("a\xC0\x80" "b") &&
          encoding_rejected("a\xE0\x80\xAF" "b") && encoding_rejected("a\xF0\x80\x80\xAF" "b"), "overlongs rejected");
    check(encoding_rejected("a\xED\xA0\x80" "b") && encoding_rejected("a\xED\xB0\x80" "b") &&
          encoding_rejected("a\xED\xA0\x80\xED\xB0\x80" "b"), "CESU-8 rejected even as pair");
    check(encoding_rejected("a\xF4\x90\x80\x80" "b") && encoding_rejected("a\xF5\x80\x80\x80" "b"), "above U+10FFFF rejected");
    check(encoding_rejected("a\xFE" "b") && encoding_rejected("a\xFF" "b") && encoding_rejected("a\x80" "b"), "bad leads rejected");
    check(encoding_rejected("a\xC3") && encoding_rejected("ab\xE2\x82") && encoding_rejected("ab\xF0\x9F\x98"), "truncations rejected");
    check(encoding_rejected("a\xE2" "Ab"), "bad continuation rejected");
    check(encoding_rejected("\xEF\xBB\xBF" "ab") && encoding_rejected("\xEF\xBB\xBF\xEF\xBB\xBF" "ab") &&
          encoding_rejected("\xEF\xBB\xBF"), "word-initial BOM rejected");
    check(!encoding_rejected("a\xEF\xBB\xBF" "b") && !encoding_rejected("ab\xEF\xBB\xBF"), "inner/trailing BOM kept");
    check(encoding_rejected(""), "empty word rejected");

    // --- high_risk_token behavior ---
    check(!risk(OKUREAD_TEXT("Token")) && !risk(OKUREAD_TEXT("don't")) && !risk(OKUREAD_TEXT("(test)")) && !risk(OKUREAD_TEXT("100%")), "ordinary tokens pass");
    check(!risk(OKUREAD_TEXT("GRADING\u00B7BY")) && !risk(OKUREAD_TEXT("LEGAL\u2022CHAKRA\u202220")),
          "heading punctuation cannot suppress neighbouring words");
    check(!risk(OKUREAD_TEXT("Alpha\u30FBBeta")) && !risk(OKUREAD_TEXT("Alpha\uFF65Beta")) &&
          !risk(OKUREAD_TEXT("\u300cToken\u300d")) && !risk(OKUREAD_TEXT("Word\u060cWord")),
          "other ordinary punctuation cannot suppress neighbouring words");
    check(risk(OKUREAD_TEXT("x|y")), "pipe is high risk");
    check(!risk(OKUREAD_TEXT("x_2")) && !risk(OKUREAD_TEXT("a_b")) && !risk(OKUREAD_TEXT("(io_uring,")) && !risk(OKUREAD_TEXT("__init__")),
          "printed underscore identifiers remain literal, without inferred subscript layout");
    check(!risk(OKUREAD_TEXT("file_name01.txt")) && !risk(OKUREAD_TEXT("C:\\path\\to.exe")), "file tokens allow underscore/backslash");
    check(!risk(OKUREAD_TEXT(".txt")), "dot plus letters needs no file-token exception");
    check(!risk(OKUREAD_TEXT("_.txt")), "one-char stem still forms a file token");
    check(!risk(OKUREAD_TEXT(".tx_")) && risk(OKUREAD_TEXT("C:\\path\\no_extension")), "underscore needs no extension; backslash keeps its gate");
    check(!risk(OKUREAD_TEXT("  pad  ")), "trimmed padding passes");
    check(risk(OKUREAD_TEXT("   ")), "all-space token is high risk");
    check(!risk(OKUREAD_TEXT("\u00A0pad\u3000")), "unicode space trim passes");
    check(risk(OKUREAD_TEXT("a\u0301b")), "combining mark is high risk");
    check(risk(OKUREAD_TEXT("a\U0001F600b")), "supplementary emoji stays high risk");
    check(!risk(OKUREAD_TEXT("a\U00020000b")) && !risk(OKUREAD_TEXT("a\U0002a6d6b")),"supplementary CJK letters retain their literal spelling");
    check(risk(OKUREAD_TEXT("a\U0003ffffb")) && risk(OKUREAD_TEXT("a\U0010ffffb")),"unassigned supplementary scalars stay high risk");
    check(risk(okuread::text_string{OKUREAD_TEXT('a'),okuread::text_unit(0xd800),OKUREAD_TEXT('b')}) && risk(okuread::text_string{OKUREAD_TEXT('a'),okuread::text_unit(0xdc00),OKUREAD_TEXT('b')}),
          "lone surrogates are never accepted as letters");
    check(!risk(OKUREAD_TEXT("\u30b2\u30fc\u30e0")) && !risk(OKUREAD_TEXT("\u6642\u3005")) && !risk(OKUREAD_TEXT("\uff76\uff9e")),"Japanese word marks cannot erase the word");
    check(!risk(OKUREAD_TEXT("\u00a5123")) && !risk(OKUREAD_TEXT("123\u20ba")) && !risk(OKUREAD_TEXT("\u20b9123")),"literal currencies cannot erase amounts");

    // --- decode bounds and error codes (snapshot.hpp order) ---
    check(decode_code(payload({WordSpec{}})) == 0, "baseline word decodes");
    for(const auto& text: {std::string("GRADING\xC2\xB7" "BY"),
                          std::string("LEGAL\xE2\x80\xA2" "CHAKRA\xE2\x80\xA2" "20"),
                          std::string("\xC2\xA5" "123"),std::string("123\xE2\x82\xBA"),
                          std::string("\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0"),
                          std::string("a\xF0\xA0\x80\x80" "b"),
                          std::string("A\xC2\xAE"),std::string("20\xE2\x84\x83"),
                          std::string("\xEF\xBC\x91\xEF\xBC\x92\xEF\xBC\x93"),
                          std::string("(io_uring,"),std::string("__init__"),std::string("x_2"),std::string("81")}) {
        auto word=WordSpec{};word.utf8=text;
        const auto snapshot=decode_ok(payload({word}));
        check(snapshot.pages.size()==1 && snapshot.pages[0].words.size()==1 &&
              snapshot.pages[0].words[0].can_read(), "dotted heading remains readable after snapshot decode");
        const auto exported=export_source_lines(snapshot,true);
        check(exported.coverage.displayed_words==1 && exported.coverage.uncertain_words==0 &&
              exported.batch.lines.size()==1 && exported.batch.lines[0].words.size()==1 &&
              exported.batch.lines[0].words[0].text==decode_utf8_strict(text),
              "source-positioned heading preserves its literal separator");
        word.confidence=.79F;
        check(!decode_ok(payload({word})).pages[0].words[0].can_read(),
              "heading punctuation never bypasses the confidence gate");
        word.confidence=.99F;word.flags|=1;
        check(!decode_ok(payload({word})).pages[0].words[0].can_read(),
              "heading punctuation never bypasses explicit verification");
    }
    { auto w = WordSpec{}; w.quad[0] = -.25F; check(decode_code(payload({w})) == 5, "negative coordinate code 5"); }
    { auto w = WordSpec{}; w.quad[2] = 641.F; check(decode_code(payload({w})) == 5, "coordinate past width code 5"); }
    { auto w = WordSpec{}; w.quad[1] = std::numeric_limits<float>::quiet_NaN();
      check(decode_code(payload({w})) == 5, "NaN coordinate code 5"); }
    { auto w = WordSpec{}; w.quad[3] = std::numeric_limits<float>::infinity();
      check(decode_code(payload({w})) == 5, "infinite coordinate code 5"); }
    { auto w = WordSpec{}; w.quad = {10.F, 10.F, 10.F, 10.F, 10.F, 40.F, 10.F, 40.F};
      check(decode_code(payload({w})) == 6, "empty bounds is metadata code 6"); }
    { auto w = WordSpec{}; w.confidence = 1.0F; check(decode_code(payload({w})) == 0, "confidence 1 accepted"); }
    { auto w = WordSpec{}; w.confidence = 1.0001F; check(decode_code(payload({w})) == 6, "confidence above 1 code 6"); }
    { auto w = WordSpec{}; w.confidence = std::numeric_limits<float>::quiet_NaN();
      check(decode_code(payload({w})) == 6, "NaN confidence code 6"); }
    { auto w = WordSpec{}; w.flags = 16; check(decode_code(payload({w})) == 6, "flags above 15 code 6"); }
    { auto w = WordSpec{}; w.line = 32769; check(decode_code(payload({w})) == 6, "line above bound code 6"); }
    { auto w = WordSpec{}; w.foreground = 0x1000000; check(decode_code(payload({w})) == 6, "color above 24-bit code 6"); }
    { auto w = WordSpec{}; w.has_colors = 2; check(decode_code(payload({w})) == 6, "has_colors above 1 code 6"); }
    { auto w = WordSpec{}; w.curve = -1.5F; check(decode_code(payload({w})) == 6, "curve error below -1 code 6"); }
    { auto w = WordSpec{}; w.flags = 12; w.curve = 1.5F;
      check(decode_code(payload({w})) == 7, "unqualified curve code 7"); }
    { auto w = WordSpec{}; w.flags = 14; w.curve = 1.5F;
      check(decode_code(payload({w})) == 0, "curve error tolerated when geometry invalid"); }
    check(decode_code(payload({WordSpec{}}, {0, 0, 0, 480})) == 2, "zero width page code 2");
    check(decode_code(payload({WordSpec{}}, {0, 0, 30721, 480})) == 2, "oversize page code 2");
    check(decode_code(payload({WordSpec{}}, {-2000, -100, 640, 480})) == 0, "negative origin accepted");
    check(decode_code(payload({WordSpec{}}, {0, 0, 640, 480}, -1.0)) == 8, "negative elapsed code 8");
    check(decode_code(payload({WordSpec{}}, {0, 0, 640, 480},
                               std::numeric_limits<double>::infinity())) == 8, "infinite elapsed code 8");
    check(decode_code(payload({WordSpec{}}, {0, 0, 640, 480}, 1.0, 2)) == 8, "masked above count code 8");
    { auto w = payload({WordSpec{}}); w.bytes.pop_back(); check(decode_code(w) == 9, "truncated payload code 9"); }
    { auto w = payload({WordSpec{}}); w.bytes.push_back(std::byte{});
      check(decode_code(w) == 11, "trailing byte code 11"); }
    { // monitor count 0 / 33 and word-count bounds need hand-built payloads
        ipc::Writer w; w.token({5, 7}); w.value(0U);
        check(decode_code(w) == 1, "monitor count 0 code 1");
        ipc::Writer w2; w2.token({5, 7}); w2.value(33U);
        check(decode_code(w2) == 1, "monitor count 33 code 1");
        ipc::Writer w3; w3.token({5, 7}); w3.value(1U);
        for (const int n : {0, 0, 640, 480}) w3.value(n);
        w3.value(32769U);
        check(decode_code(w3) == 3, "page word count above bound code 3");
    }
    { // verification flag from token risk, confidence gate at exactly 0.8
        auto risky = WordSpec{}; risky.utf8 = "x|y";
        check(decode_ok(payload({risky})).pages[0].words[0].verification, "risky token needs verification");
        auto edge = WordSpec{}; edge.confidence = .8F;
        check(decode_ok(payload({edge})).pages[0].words[0].can_read(), "confidence 0.8 reads");
        auto under = WordSpec{}; under.confidence = .799F;
        check(!decode_ok(payload({under})).pages[0].words[0].can_read(), "confidence 0.799 does not read");
    }

    // --- export rounding, colors and OAN1 authority ---
    {
        auto w = WordSpec{};
        w.quad = {10.4F, 10.6F, 60.5F, 10.6F, 60.5F, 30.4F, 10.4F, 30.4F};
        w.foreground = 0x112233; w.background = 0x445566;
        const auto snapshot = decode_ok(payload({w}, {100, 200, 640, 480}));
        const auto exported = export_source_lines(snapshot, true);
        check(exported.batch.lines.size() == 1 && exported.batch.lines[0].words.size() == 1, "export keeps one word");
        if (!exported.batch.lines.empty() && !exported.batch.lines[0].words.empty()) {
            const auto& box = exported.batch.lines[0].words[0].box;
            // ceil(10.4-.5)=10, ceil(10.6-.5)=11, ceil(60.5-.5)=60, ceil(30.4-.5)=30
            check(box.x == 110 && box.y == 211 && box.width == 50 && box.height == 19, "half-pixel rounding");
            const auto& native = exported.batch.lines[0].words[0];
            check(native.foreground == 0x112233 && native.background == 0x445566 && native.has_colors, "colors retained");
        }
        const auto packet = encode_app_stdout(snapshot);
        check(packet.code == 0 && packet.bytes.size() >= sizeof(Oan1Header), "OAN1 packet encoded");
        if (packet.bytes.size() >= sizeof(Oan1Header)) {
            Oan1Header header{};
            std::memcpy(&header, packet.bytes.data(), sizeof(header));
            check(header.magic == oan1_magic && header.session == 5 && header.request == 7 &&
                  header.recognized == 1 && header.words == 1 && header.lines == 1 && header.uncertain == 0 &&
                  header.reserved == 0, "OAN1 header authority and counts");
            check(packet.bytes.size() == sizeof(header) + header.source_bytes + 2u * header.document_characters,
                  "OAN1 packet size accounting");
        }
    }
    { // uncertain-only snapshot: empty source and empty document, still a packet
        auto w = WordSpec{}; w.confidence = .5F;
        const auto packet = encode_app_stdout(decode_ok(payload({w})));
        check(packet.code == 0 && packet.bytes.size() == sizeof(Oan1Header), "uncertain-only packet is header only");
    }
    { // word budget: 2100 confident words in full 32-word lines; the batch
      // word cap (2048) must bite before the 512-line cap does
        std::vector<WordSpec> words;
        for (unsigned i = 0; i < 2100; ++i) {
            auto w = WordSpec{};
            w.utf8 = "T" + std::to_string(i);
            const auto x = 10.F + static_cast<float>(i % 32) * 60.F;
            const auto y = 10.F + static_cast<float>(i / 32) * 30.F;
            w.quad = {x, y, x + 40.F, y, x + 40.F, y + 20.F, x, y + 20.F};
            w.line = i / 32;
            words.push_back(w);
        }
        const auto exported = export_source_lines(decode_ok(payload(words, {0, 0, 2000, 2100})), true);
        check(exported.coverage.displayed_words == 2048 && exported.coverage.budget_words == 52,
              "batch word budget accounting");
        check(exported.coverage.recognized_words == 2100, "budget keeps recognized count");
    }

    { // Rounding a shared sloping edge must not discard a whole token.
        auto a=WordSpec{},b=WordSpec{};
        a.utf8="Alpha";b.utf8="Beta";
        a.quad={233.48349F,62.13409F,319.55771F,62.43665F,319.44171F,95.43645F,233.36748F,95.13389F};
        b.quad={319.55771F,62.43665F,421.55707F,62.7952F,421.41293F,103.79494F,319.41357F,103.4364F};
        const auto snapshot=decode_ok(payload({a,b}));
        const auto reading=export_source_lines(snapshot,true);
        check(reading.coverage.displayed_words==2 && reading.coverage.overlap_words==0,
              "shared oblique edge retains both reading targets");
        check(reading.batch.lines.size()==2,"conflicting rounded source boxes remain bounded lines");
        if(reading.batch.lines.size()==2) {
            const auto& trimmed=reading.batch.lines[1].words[0];
            check(trimmed.box.x==320 && trimmed.box.width==102 && trimmed.text==OKUREAD_TEXT("Beta"),
                  "reading target trims only the rounded fringe");
            check(trimmed.can_draw() && trimmed.has_quad,"qualified horizontal fringe retains bounded drawing");
        }
        const auto strict=export_source_lines(snapshot,false);
        check(strict.coverage.displayed_words==1 && strict.coverage.overlap_words==1,
              "strict drawing export keeps its original refusal policy");
        auto below=WordSpec{};below.utf8="Gamma";below.line=1;
        below.quad={229,100,385,100,385,148,229,148};
        const auto neighbour=export_source_lines(decode_ok(payload({a,b,below})),true);
        check(neighbour.coverage.displayed_words==3 && neighbour.coverage.overlap_words==0,
              "rescued sloping word cannot displace the next-row original");
        if(neighbour.batch.lines.size()==3) {
            check(neighbour.batch.lines[1].words[0].box.bottom()==100,
                  "reading-only descender clips before the next-row target");
            check(neighbour.batch.lines[2].words[0].text==OKUREAD_TEXT("Gamma") && neighbour.batch.lines[2].words[0].can_draw(),
                  "next-row original keeps its drawing authority");
        }else check(false,"three source lines retained after look-ahead trim");
        const auto duplicate=export_source_lines(decode_ok(payload({a,a})),true);
        check(duplicate.coverage.displayed_words==1 && duplicate.coverage.overlap_words==1,
              "duplicate words are not rescued by the fringe rule");
    }
    { // All four fringes, multiple neighbours, and minimum target size.
        using namespace okuread::reading_fixture;
        const SourceWord word{{10,10,10,10},OKUREAD_TEXT("Token")};
        const auto fallback=[&](std::vector<SourceBox> boxes) {return reading_overlap_fallback(word,boxes);};
        for(const auto box:{SourceBox{0,10,11,10},SourceBox{19,10,11,10},SourceBox{10,0,10,11},SourceBox{10,19,10,11}}) {
            const auto value=fallback({box});
            check(value && !source_boxes_overlap(value->box,box) && !value->can_draw(),"one-pixel fringe is readable only");
            check(value && value->box.x<=15 && value->box.right()>15 && value->box.y<=15 && value->box.bottom()>15,
                  "fringe trim retains the original word centre");
        }
        const std::vector<SourceBox> neighbours{{0,10,11,10},{19,10,11,10},{10,0,10,11},{10,19,10,11}};
        const auto all=fallback(neighbours);
        check(all && all->box.x==11 && all->box.y==11 && all->box.width==8 && all->box.height==8,
              "fringes from multiple accepted neighbours are removed monotonically");
        check(!fallback({{0,10,12,10}}) && !fallback({{10,10,10,10}}) && !fallback({{0,0,100,100}}),
              "two-pixel overlap, duplicate and containment stay refused");
        SourceWord narrow{{10,10,4,10},OKUREAD_TEXT("Tiny")};const std::array<SourceBox,1> edge{{{0,10,11,10}}};
        check(!reading_overlap_fallback(narrow,edge),"trim cannot make an unusably narrow target");
        SourceWord negative{{-20,-30,10,10},OKUREAD_TEXT("Left")};const std::array<SourceBox,1> negative_edge{{{-30,-30,11,10}}};
        const auto n=reading_overlap_fallback(negative,negative_edge);
        check(n && n->box.x==-19 && n->box.width==9,"negative desktop coordinates retain the same fringe rule");
    }
    { // A vertical trim must protect the shared band, including future words.
        using namespace okuread::reading_fixture;
        const SourceWord word{{30,6,10,10},OKUREAD_TEXT("Lower")};const std::array<SourceBox,1> edge{{{30,0,10,7}}};
        check(reading_overlap_fallback(word,edge).has_value(),"standalone vertical fringe can be trimmed");
        check(!reading_overlap_fallback(word,edge,6,10),"four-pixel line band cannot be reduced to three");
        const auto trimmed=reading_overlap_fallback(word,edge,6,11);
        check(trimmed && trimmed->box.y==7,"five-pixel line band permits one-pixel trim");
        const SourceWord upper{{30,0,10,10},OKUREAD_TEXT("Upper")};const std::array<SourceBox,1> lower_edge{{{30,9,10,8}}};
        check(!reading_overlap_fallback(upper,lower_edge,6,10),"bottom trim also protects a four-pixel band");
        auto first=WordSpec{},left=WordSpec{},lower=WordSpec{};
        first.utf8="Block";first.quad={30,0,40,0,40,7,30,7};first.line=0;
        left.utf8="Left";left.quad={10,0,20,0,20,10,10,10};left.line=1;
        lower.utf8="Lower";lower.quad={30,6,40,6,40,16,30,16};lower.line=1;
        const auto exported=export_source_lines(decode_ok(payload({first,left,lower})),true);
        check(exported.coverage.displayed_words==2 && exported.coverage.overlap_words==1,
              "narrow-band fallback omits only the conflicting word instead of failing the snapshot");
        exported.batch.validate();
    }

    { // An unfitted duplicate letter cannot block the fitted complete word.
        auto fragment=WordSpec{},whole=WordSpec{};
        fragment.utf8="A";fragment.flags=0;fragment.quad={90,30,100,30,100,40,90,40};
        whole.utf8="ANTALYA";whole.line=1;whole.quad={10,10,110,10,110,60,10,60};
        const auto snapshot=decode_ok(payload({fragment,whole}));
        // Round 7: the document is built from the reading groups (the fitted
        // whole word); the covered fragment keeps its own line after them.
        const okuread::text_string document=OKUREAD_TEXT("Monitor 1\nANTALYA\nA\n\n");
        check(reading_text(snapshot,false)==OKUREAD_TEXT("Monitor 1\nA\nANTALYA\n\n"),"detector-line reading text is unchanged");
        const auto exported=export_source_lines(snapshot,true);
        check(exported.coverage.recognized_words==2 && exported.coverage.displayed_words==1 && exported.coverage.overlap_words==1,
              "covered reading fragment yields its target to a fitted whole word");
        check(exported.batch.lines.size()==1 && exported.batch.lines[0].words[0].text==OKUREAD_TEXT("ANTALYA") &&
              exported.batch.lines[0].words[0].can_draw(),"complete word retains its drawing and original source position");
        const auto packet=encode_app_stdout(snapshot);Oan1Header header{};
        check(packet.code==0 && packet.bytes.size()>=sizeof(header),"covered fragment packet encodes");
        if(packet.bytes.size()>=sizeof(header)) {
            std::memcpy(&header,packet.bytes.data(),sizeof(header));
            check(header.recognized==2 && header.words==2 && header.document_characters==document.size() &&
                  packet.bytes.size()==sizeof(header)+header.source_bytes+document.size()*sizeof(okuread::text_unit) &&
                  std::memcmp(packet.bytes.data()+sizeof(header)+header.source_bytes,document.data(),document.size()*sizeof(okuread::text_unit))==0,
                  "reading document keeps both original readings independently of target deduplication");
        }
        using namespace okuread::reading_fixture;
        SourceWord small{{90,30,10,10},OKUREAD_TEXT("a")},full{{10,10,100,50},OKUREAD_TEXT("ANTALYA")};
        small.drawing=SourceWord::Drawing::unfitted_ink;full.has_quad=true;full.quad={0,0,100,0,100,50,0,50};
        check(fitted_word_covers_reading_fragment(small,full),"covered fragment comparison folds literal ASCII case");
        const std::array<const SourceWord*,2> pair{{&small,&full}};
        check(isolated_fitted_word_covers_reading_fragment(small,pair),"unambiguous one-for-one fitted replacement is eligible");
        SourceWord blocker{{50,30,10,10},OKUREAD_TEXT("Z")};
        const std::array<const SourceWord*,3> blocked{{&small,&full,&blocker}};
        check(!isolated_fitted_word_covers_reading_fragment(small,blocked),"a separate blocker cannot suppress the fragment without a viable replacement");
        auto duplicate=small;duplicate.box.x=80;
        const std::array<const SourceWord*,3> multiple{{&small,&full,&duplicate}};
        check(!isolated_fitted_word_covers_reading_fragment(small,multiple),"multiple fragments do not silently reduce positioned coverage");
        for(unsigned mode=0;mode<9;++mode) {
            auto a=small,b=full;
            if(mode==0)a.drawing=SourceWord::Drawing::replace;
            if(mode==1)b.has_quad=false;
            if(mode==2)b.drawing=SourceWord::Drawing::unfitted_ink;
            if(mode==3)b.drawing=SourceWord::Drawing::curved;
            if(mode==4)a.text=OKUREAD_TEXT("Z");
            if(mode==5)a.text=OKUREAD_TEXT("A!");
            if(mode==6)a.box.height=26;
            if(mode==7)a.box.width=34;
            if(mode==8)a.box.x=107;
            check(!fitted_word_covers_reading_fragment(a,b),"independent text or unqualified geometry cannot be pruned as a covered fragment");
        }
    }
    // --- Stroke weight classification, row smoothing, OST1 & OLS6 wire round-trips ---
    {
        check(std::abs(word_vertical_zone_factor("TECH") - 1.00) < 1e-9, "caps zone factor is 1.0");
        check(std::abs(word_vertical_zone_factor("even") - 0.72) < 1e-9, "x-height zone factor is 0.72");
        check(std::abs(word_vertical_zone_factor("playing") - 1.30) < 1e-9, "asc+desc zone factor is 1.30");
        check(std::abs(word_vertical_zone_factor("@levelsio") - 1.30) < 1e-9 &&
                  std::abs(word_vertical_zone_factor("(even)") - 1.30) < 1e-9,
              "an at sign or bracket spans cap height and the descender");
        check(std::abs(word_vertical_zone_factor("even,") - 0.72) < 1e-9, "ordinary punctuation keeps the zone");
        check(weight_tier_from_stroke_ratio(0.075) == 0, "regular stroke ratio maps to tier 0");
        check(weight_tier_from_stroke_ratio(0.094) == 0, "ordinary regular fonts stay tier 0");
        check(weight_tier_from_stroke_ratio(0.110) == 1, "semibold stroke ratio maps to tier 1");
        check(weight_tier_from_stroke_ratio(0.148) == 2, "bold stroke ratio maps to tier 2");
        check(weight_tier_from_stroke_ratio(0.117) == 1 && weight_tier_from_stroke_ratio(0.124) == 2,
              "medium faces stay Semibold and a bold face at text size (0.124) is Bold");
        check(weight_tier_from_stroke_ratio(0.195) == 3, "black stroke ratio maps to tier 3");
        struct MockFit {
            double u0{}, u1{}, v0{}, v1{};
            int fitted{1}, propagationComplete{1}, inkArea{}, inkEdges{}, sampleStep{1};
        };
        struct MockWord {
            std::string text;
            std::array<float, 8> quad{10, 10, 110, 10, 110, 50, 10, 50};
            unsigned line{0};
            struct {
                int foreground[3]{20, 20, 20}, background[3]{240, 240, 240};
                int valid{1};
                int outline[3]{};
                int has_outline{};
                int outline_width{};
            } colors;
            std::uint8_t weight_tier{};
        };
        // Bold row: two strong Bold words + one tiny single-char "I" + one unfitted word -> all adopt Bold (2).
        std::vector<MockWord> row{{"LINUS"}, {"TECH"}, {"I"}, {"TIPS"}};
        std::vector<StrokeVote> votes{
            measure_word_stroke_vote("LINUS", MockFit{0, 120, 0, 40, 1, 1, 1500, 500, 1}), // stroke=6, cap=40, ratio=0.15 -> Bold
            measure_word_stroke_vote("TECH", MockFit{0, 100, 0, 40, 1, 1, 1450, 500, 1}),  // stroke=5.8, cap=40, ratio=0.145 -> Bold
            measure_word_stroke_vote("I", MockFit{0, 10, 0, 40, 1, 1, 30, 20, 1}),         // tiny single-char defers
            StrokeVote{},                                                                   // approximate/unfitted defers
        };
        smooth_line_weights<MockWord>(row, votes);
        check(row[0].weight_tier == 2 && row[1].weight_tier == 2 && row[2].weight_tier == 2 && row[3].weight_tier == 2,
              "row smoothing carries Bold weight to short and unfitted line-mates");
        // Inline bold label ("Note:") inside a Regular sentence preserves its Bold tier.
        std::vector<MockWord> mixed{{"Note:"}, {"plain"}, {"regular"}, {"more"}};
        std::vector<StrokeVote> mvotes{
            measure_word_stroke_vote("Note:", MockFit{0, 60, 0, 30, 1, 1, 900, 400, 1}),   // stroke=4.5, cap=30, ratio=0.15 -> Bold
            measure_word_stroke_vote("plain", MockFit{0, 60, 0, 39, 1, 1, 450, 400, 1}),   // stroke=2.25, cap=30, ratio=0.075 -> Reg
            measure_word_stroke_vote("regular", MockFit{0, 80, 0, 39, 1, 1, 450, 400, 1}), // ratio=0.075 -> Reg
            measure_word_stroke_vote("more", MockFit{0, 90, 0, 22, 1, 1, 450, 400, 1}),    // x-height zone=0.72, cap=30.5, ratio=0.074 -> Reg
        };
        smooth_line_weights<MockWord>(mixed, mvotes);
        check(mixed[0].weight_tier == 2 && mixed[1].weight_tier == 0 && mixed[2].weight_tier == 0 && mixed[3].weight_tier == 0,
              "inline bold emphasis inside a regular sentence keeps its own weight");
        // Light-on-dark sRGB gamma dilation guard keeps small Regular dark-mode UI text Regular,
        // while unfitted words on a separate detector line adopt same-row Bold peers.
        struct LightOnDark { int foreground[3]{240, 240, 240}, background[3]{20, 20, 20}; int valid{1}; };
        const auto dark_ui = measure_word_stroke_vote("blocking", MockFit{0, 66, 0, 17, 1, 1, 160, 200, 1}, LightOnDark{});
        check(dark_ui.has_vote && dark_ui.tier == 0, "small dark-mode regular text stays tier 0 after sRGB bias correction");
        std::vector<MockWord> split_row{{"Never"}, {"give"}};
        split_row[1].line = 7; // separate detector line, same visual row y=10..50
        std::vector<StrokeVote> svotes{
            measure_word_stroke_vote("Never", MockFit{0, 120, 0, 40, 1, 1, 1500, 500, 1}),
            StrokeVote{},
        };
        smooth_line_weights<MockWord>(split_row, svotes);
        check(split_row[0].weight_tier == 2 && split_row[1].weight_tier == 2,
              "unfitted word on split detector line inherits same-row fitted weight");
        // OST1 optional trailer round-trips and rejects malformed style bits while keeping default payloads unchanged.
        auto w_styled = payload({WordSpec{}, WordSpec{}});
        const auto legacy_size = w_styled.bytes.size();
        std::vector<MockWord> default_words(2);
        append_worker_words_style_trailer(w_styled, default_words);
        check(w_styled.bytes.size() == legacy_size, "all-Regular snapshot emits zero OST1 trailer bytes");
        w_styled.value(worker_style_magic);
        w_styled.value(pack_word_style({2, false, 0, 0}));
        w_styled.value(pack_word_style({3, false, 0, 0}));
        const auto snap = decode_ok(w_styled);
        check(snap.pages[0].words[0].weight_tier == 2 && snap.pages[0].words[1].weight_tier == 3,
              "OST1 worker style trailer decodes weight tiers");
        const auto exported = export_source_lines(snap, true);
        const auto ols = okuread::reading_fixture::encode_source_lines(exported.batch);
        std::uint32_t ols_magic{};
        std::memcpy(&ols_magic, ols.data(), 4);
        check(ols_magic == okuread::reading_fixture::styled_projected_source_lines_magic,
              "styled words emit OLS6 batch magic");
        const auto roundtrip = okuread::reading_fixture::decode_source_lines(ols);
        check(roundtrip.lines[0].words[0].weight_tier == 2, "OLS6 preserves weight_tier through decode");
        auto bad_ost = payload({WordSpec{}});
        bad_ost.value(worker_style_magic);
        bad_ost.value(0x40U); // reserved bit set
        check(decode_code(bad_ost) == 6, "OST1 rejects reserved style bits with code 6");
        auto bad_ols = ols;
        const std::uint32_t bad_style = 0x80U;
        std::memcpy(bad_ols.data() + bad_ols.size() - 4, &bad_style, 4);
        bool ols_rejected{};
        try { (void)okuread::reading_fixture::decode_source_lines(bad_ols); } catch (...) { ols_rejected = true; }
        check(ols_rejected, "OLS6 rejects invalid style bits");
        // Outline propagation and OST1/OLS6 outline wire round-trips.
        MockWord donor{"Never"}, dark_sibling{"give"}, plain_other{"Title"};
        donor.quad = {40, 100, 120, 100, 120, 140, 40, 140};
        donor.colors.foreground[0] = donor.colors.foreground[1] = donor.colors.foreground[2] = 248;
        donor.colors.background[0] = donor.colors.background[1] = donor.colors.background[2] = 175;
        donor.colors.has_outline = 1;
        donor.colors.outline_width = 2;
        donor.colors.outline[0] = donor.colors.outline[1] = donor.colors.outline[2] = 18;
        dark_sibling.quad = {130, 100, 210, 100, 210, 140, 130, 140};
        dark_sibling.colors.foreground[0] = dark_sibling.colors.foreground[1] = dark_sibling.colors.foreground[2] = 245;
        dark_sibling.colors.background[0] = dark_sibling.colors.background[1] = dark_sibling.colors.background[2] = 18;
        plain_other.line = 5;
        plain_other.quad = {40, 260, 140, 260, 140, 280, 40, 280};
        plain_other.colors.foreground[0] = plain_other.colors.foreground[1] = plain_other.colors.foreground[2] = 240;
        plain_other.colors.background[0] = plain_other.colors.background[1] = plain_other.colors.background[2] = 22;
        std::vector<MockWord> cap{donor, dark_sibling, plain_other};
        propagate_line_outlines<MockWord>(cap);
        check(cap[0].colors.has_outline == 1 && cap[1].colors.has_outline == 1 && cap[1].colors.outline_width == 2 &&
              cap[1].colors.outline[0] == 18 && cap[2].colors.has_outline == 0,
              "outline propagation carries GPU outline only to matching caption siblings");
        std::vector<MockWord> no_donor{dark_sibling, plain_other};
        propagate_line_outlines<MockWord>(no_donor);
        check(no_donor[0].colors.has_outline == 0 && no_donor[1].colors.has_outline == 0,
              "outline propagation never invents an outline without a GPU donor");
        // Council round 8: the row colour vote. An outlined caption word measured
        // inside out (rim as ink, core as paper) takes its row's colours; a word
        // that really is dark on a light box around it does not.
        {
            struct VoteWord {
                std::array<float, 8> quad{};
                unsigned line{0};
                struct {
                    int foreground[3]{248, 248, 248}, background[3]{120, 110, 100};
                    int valid{1};
                    int outline[3]{18, 18, 18};
                    int has_outline{1};
                    int outline_width{2};
                } colors;
                std::uint8_t paper_spread{255};
                okuread::SharedInkCover ink_cover;
            };
            const auto at = [](float x, float y, float w = 80.F, float h = 40.F) {
                return std::array<float, 8>{x, y, x + w, y, x + w, y + h, x, y + h};
            };
            const auto inside_out = [&](float x, float y, std::uint8_t ring) {
                VoteWord word;
                word.quad = at(x, y);
                for (int c = 0; c < 3; ++c) {
                    word.colors.foreground[c] = 22;
                    word.colors.background[c] = 244;
                    word.colors.outline[c] = 0;
                }
                word.colors.has_outline = 0;
                word.colors.outline_width = 0;
                word.paper_spread = ring;
                return word;
            };
            VoteWord rim_first, rim_second;
            rim_first.quad = at(40, 100);
            rim_second.quad = at(130, 100);
            rim_second.colors.outline_width = 1;
            std::vector<VoteWord> vote_caption{rim_first, rim_second, inside_out(220, 100, 130), inside_out(310, 100, 2), inside_out(400, 100, 255),
                                          inside_out(220, 400, 130)};
            vote_caption[5].line = 7; // another line, far below
            // Every word arrives with the ink mask measured on its box (decision 0026).
            for (auto& word : vote_caption)
                word.ink_cover = std::make_shared<const okuread::InkCover>();
            const auto vote_changed = vote_row_colours<VoteWord>(vote_caption);
            check(vote_changed == std::vector<std::size_t>({2}), "row colour vote recolours only the inverted word with ring evidence");
            check(vote_caption[2].colors.foreground[0] == 248 && vote_caption[2].colors.background[0] == 120 && vote_caption[2].colors.has_outline == 1 &&
                  vote_caption[2].colors.outline[0] == 18 && vote_caption[2].colors.outline_width == 1 && vote_caption[2].paper_spread == 255,
                  "row colour vote takes the nearest agreeing donor's ink, paper and rim");
            // Its mask was grown from the swapped colours (the rim): the cover must not use it.
            check(!vote_caption[2].ink_cover && vote_caption[0].ink_cover && vote_caption[1].ink_cover && vote_caption[3].ink_cover &&
                  vote_caption[4].ink_cover && vote_caption[5].ink_cover,
                  "row colour vote drops the recoloured word's ink mask and no other");
            check(vote_caption[3].colors.foreground[0] == 22 && vote_caption[3].colors.has_outline == 0 && vote_caption[3].paper_spread == 2,
                  "row colour vote leaves a dark word on a light box (highlight, selection)");
            check(vote_caption[4].colors.foreground[0] == 22 && vote_caption[5].colors.foreground[0] == 22,
                  "row colour vote needs a measured ring and a word of the same caption");
            // One confirmed outline is not a row; disagreeing outlines are not a vote.
            std::vector<VoteWord> vote_lonely{rim_first, inside_out(130, 100, 130), inside_out(220, 100, 130)};
            check(vote_row_colours<VoteWord>(vote_lonely).empty() && vote_lonely[1].colors.foreground[0] == 22, "row colour vote needs two confirmed outlines");
            auto vote_yellow = rim_second;
            vote_yellow.colors.foreground[2] = 40;
            std::vector<VoteWord> vote_mixed{rim_first, vote_yellow, inside_out(220, 100, 130)};
            check(vote_row_colours<VoteWord>(vote_mixed).empty(), "row colour vote needs the outlined words to agree");
            // A dark word whose paper is not the row's ink colour is another style, not an inversion.
            auto vote_grey = inside_out(220, 100, 130);
            for (auto& channel : vote_grey.colors.background)
                channel = 120;
            std::vector<VoteWord> vote_other{rim_first, rim_second, vote_grey};
            check(vote_row_colours<VoteWord>(vote_other).empty(), "row colour vote needs the paper to be the row's ink colour");
            // Two inverted words are both taken from confirmed donors, never from each other.
            std::vector<VoteWord> vote_pair{rim_first, rim_second, inside_out(220, 100, 130), inside_out(310, 100, 90)};
            check(vote_row_colours<VoteWord>(vote_pair) == std::vector<std::size_t>({2, 3}) && vote_pair[3].colors.outline_width == 1,
                  "row colour vote stages its changes");
        }
        WordSpec out_w1{}, out_w2{};
        out_w2.quad = {150.F, 10.F, 240.F, 10.F, 240.F, 40.F, 150.F, 40.F};
        auto w_out = payload({out_w1, out_w2});
        w_out.value(worker_style_magic);
        w_out.value(pack_word_style({2, true, 2, 0x101820U}));
        w_out.value(pack_word_style({0, false, 0, 0U}));
        const auto snap_out = decode_ok(w_out);
        check(snap_out.pages[0].words[0].has_outline && snap_out.pages[0].words[0].outline_width == 2 &&
              snap_out.pages[0].words[0].outline == 0x101820U && !snap_out.pages[0].words[1].has_outline,
              "OST1 decodes matched outline metadata");
        const auto exp_out = export_source_lines(snap_out, true);
        const auto rt_out = okuread::reading_fixture::decode_source_lines(
            okuread::reading_fixture::encode_source_lines(exp_out.batch));
        check(rt_out.lines.size() == 1 && rt_out.lines[0].words.size() == 2 &&
              rt_out.lines[0].words[0].has_outline && rt_out.lines[0].words[0].outline_width == 2 &&
              rt_out.lines[0].words[0].outline == 0x101820U && !rt_out.lines[0].words[1].has_outline,
              "OLS6 round-trips matched outline metadata");
        for (const std::uint32_t bad_packed : {0x04U, 0x2CU, 0x00101000U}) {
            auto bad_o = payload({WordSpec{}});
            bad_o.value(worker_style_magic);
            bad_o.value(bad_packed);
            check(decode_code(bad_o) == 6, "OST1 rejects malformed outline width or colour with code 6");
        }
        // Merge-fix check: approximate_drawing clears letter bands when dropping has_quad,
        // so OLS6 round-trips cleanly and never carries orphaned letter bands without a quad.
        {
            using okuread::reading_fixture::SourceWord;
            using okuread::reading_fixture::SourceLines;
            SourceWord fitted{{20, 20, 120, 40}, OKUREAD_TEXT("HELLO"), 0x101010, 0xffffff, true};
            fitted.has_quad = true;
            fitted.quad = {0, 0, 120, 0, 120, 40, 0, 40};
            fitted.weight_tier = 2;
            fitted.letters = {5, {{0, 45, 2, 250}, {55, 95, 2, 250}, {105, 145, 2, 250}, {155, 195, 2, 250}, {205, 255, 2, 250}}};
            const auto approx = okuread::reading_fixture::approximate_drawing(fitted);
            check(!approx.has_quad && approx.letters.count == 0 && approx.weight_tier == 2,
                  "approximate_drawing drops letter bands alongside quad while keeping weight");
            SourceLines batch{{{{0, 0, 400, 200}, {approx}}}};
            const auto decoded = okuread::reading_fixture::decode_source_lines(
                okuread::reading_fixture::encode_source_lines(batch));
            check(decoded.lines.size() == 1 && decoded.lines[0].words[0].letters.count == 0 &&
                  decoded.lines[0].words[0].weight_tier == 2,
                  "OLS6 round-trips approximate word cleared of letter bands");
        }
        // Round 10 (Neon's line, built by Opus): one weight per run of same-style words.
        {
            const auto mk = [](const char* text, float x, float y, float w, float h, unsigned line, int luma,
                               bool outlined = false) {
                MockWord word{text};
                word.quad = {x, y, x + w, y, x + w, y + h, x, y + h};
                word.line = line;
                for (int c = 0; c < 3; ++c) {
                    word.colors.foreground[c] = luma;
                    word.colors.background[c] = luma > 128 ? 12 : 240;
                }
                if (outlined) {
                    word.colors.has_outline = 1;
                    word.colors.outline_width = 2;
                }
                return word;
            };
            const auto vote = [](double ratio, double cap) {
                return StrokeVote{ratio, cap, ratio * cap, weight_tier_from_stroke_ratio(ratio), true};
            };
            // A bold outlined caption over a photo, six rows (boxes and votes as measured on
            // the owner's image 3): every word was drawn Bold or Semibold by its own vote.
            std::vector<MockWord> caption{
                mk("Jensen", 174, 384, 145, 31, 4, 251, true), mk("Huang", 332, 385, 127, 38, 4, 247, true),
                mk("went", 472, 386, 102, 28, 4, 246, true),
                mk("from", 134, 430, 97, 34, 6, 252, true), mk("bein", 244, 430, 119, 42, 6, 251, true),
                mk("gunemployed", 363, 430, 251, 43, 6, 247, true),
                mk("at", 155, 481, 40, 30, 7, 251, true), mk("63", 207, 481, 45, 28, 7, 250, true),
                mk("to", 265, 483, 40, 26, 7, 251, true), mk("becoming", 325, 472, 187, 52, 7, 251, true),
                mk("the", 526, 479, 67, 31, 7, 247, true),
                mk("CEO", 162, 527, 82, 32, 8, 251, true), mk("ofa", 260, 520, 69, 47, 8, 249, true),
                mk("multi", 344, 520, 100, 47, 8, 252, true), mk("trillion", 453, 527, 132, 31, 8, 251, true),
                mk("dollar company. Never", 154, 564, 453, 56, 9, 250, true),
                mk("give up.", 296, 622, 156, 44, 10, 246, true)};
            std::vector<StrokeVote> caption_votes{
                vote(0.163, 30.4), vote(0.135, 29.5), vote(0.136, 27.5),
                vote(0.156, 33.3), vote(0.108, 31.5), vote(0.123, 30.6),
                vote(0.153, 30.4), vote(0.110, 28.4), vote(0.130, 26.4), {}, vote(0.118, 31.4),
                vote(0.165, 31.5), {}, {}, vote(0.102, 30.5),
                {},
                vote(0.117, 31.5)};
            smooth_line_weights<MockWord>(caption, caption_votes);
            check(std::all_of(caption.begin(), caption.end(), [](const auto& w) { return w.weight_tier == 2; }),
                  "a caption of one style is drawn in one weight, its median's (Bold)");
            // The same title row split over two detector lines: one weight for all.
            std::vector<MockWord> title{
                mk("I", 293, 984, 13, 17, 94, 241), mk("am", 306, 988, 29, 13, 95, 241),
                mk("One", 344, 984, 39, 18, 94, 241), mk("Failure", 388, 983, 69, 19, 95, 241),
                mk("Away", 463, 984, 55, 22, 94, 241), mk("From", 524, 984, 49, 18, 95, 241),
                mk("Data", 582, 984, 45, 18, 94, 241), mk("Loss", 634, 984, 47, 18, 95, 241)};
            std::vector<StrokeVote> title_votes{vote(0.110, 17.4), vote(0.121, 18.7), vote(0.128, 17.5), vote(0.117, 18.5),
                                                vote(0.141, 16.5), vote(0.138, 17.5), vote(0.126, 17.5), vote(0.106, 17.5)};
            smooth_line_weights<MockWord>(title, title_votes);
            check(std::all_of(title.begin(), title.end(), [&](const auto& w) { return w.weight_tier == title[0].weight_tier; }),
                  "a title row split over two detector lines is drawn in one weight");
            // Real emphasis stays: a bold word inside a regular sentence, with real geometry.
            std::vector<MockWord> sentence{mk("plain", 40, 100, 60, 22, 1, 30), mk("Note:", 108, 100, 62, 22, 1, 30),
                                           mk("regular", 178, 100, 80, 26, 1, 30), mk("more", 266, 104, 52, 18, 1, 30),
                                           mk("words", 326, 100, 66, 22, 1, 30)};
            std::vector<StrokeVote> sentence_votes{vote(0.075, 22), vote(0.150, 22), vote(0.080, 22), vote(0.072, 22),
                                                   vote(0.085, 22)};
            smooth_line_weights<MockWord>(sentence, sentence_votes);
            check(sentence[1].weight_tier == 2 && sentence[0].weight_tier == 0 && sentence[2].weight_tier == 0 &&
                      sentence[3].weight_tier == 0 && sentence[4].weight_tier == 0,
                  "a bold word inside a regular sentence stays bold and its neighbours regular");
            // A bold name and its grey handle are two runs; the name's two words agree.
            std::vector<MockWord> header{mk("Ayda", 70, 24, 39, 16, 2, 232), mk("Oz", 113, 25, 22, 12, 2, 232),
                                         mk("@aydaoz", 162, 24, 70, 17, 1, 117), mk("5h", 244, 24, 21, 17, 1, 117)};
            std::vector<StrokeVote> header_votes{vote(0.147, 12.6), vote(0.126, 12.4), vote(0.076, 12.5), vote(0.081, 12.5)};
            smooth_line_weights<MockWord>(header, header_votes);
            check(header[0].weight_tier == 2 && header[1].weight_tier == 2 && header[2].weight_tier == 0 &&
                      header[3].weight_tier == 0,
                  "a bold name keeps Bold on both words and its grey handle stays Regular");
            // A bold heading line over regular body text of the same colour and size keeps its weight.
            std::vector<MockWord> page{mk("Results", 40, 100, 90, 24, 1, 20), mk("today", 138, 100, 70, 24, 1, 20),
                                       mk("Most", 40, 132, 60, 24, 2, 20), mk("people", 108, 132, 80, 28, 2, 20),
                                       mk("agree", 196, 136, 64, 24, 2, 20), mk("that", 40, 164, 50, 24, 3, 20),
                                       mk("weights", 98, 164, 92, 28, 3, 20)};
            std::vector<StrokeVote> page_votes{vote(0.150, 24), vote(0.146, 24), vote(0.076, 24), vote(0.082, 24),
                                               vote(0.090, 24), vote(0.072, 24), vote(0.104, 24)};
            smooth_line_weights<MockWord>(page, page_votes);
            check(page[0].weight_tier == 2 && page[1].weight_tier == 2 &&
                      std::all_of(page.begin() + 2, page.end(), [](const auto& w) { return w.weight_tier == 0; }),
                  "a bold heading keeps Bold and the paragraph below it is one Regular weight");
            // Two columns on one row are two runs: a column gap is not a word space.
            std::vector<MockWord> columns{mk("left", 40, 100, 50, 20, 1, 200), mk("side", 98, 100, 50, 20, 1, 200),
                                          mk("right", 400, 100, 56, 20, 2, 200), mk("hand", 464, 100, 52, 20, 2, 200)};
            std::vector<StrokeVote> column_votes{vote(0.108, 20), vote(0.112, 20), vote(0.088, 20), vote(0.090, 20)};
            smooth_line_weights<MockWord>(columns, column_votes);
            check(columns[0].weight_tier == 1 && columns[1].weight_tier == 1 && columns[2].weight_tier == 0 &&
                      columns[3].weight_tier == 0,
                  "two columns on one row keep their own weights");
            // A label chip: the second word's box was taken 27 px tall beside the first at 19,
            // with the same 1.8 px strokes; one same-line neighbour is enough to measure it
            // against the true letter height.
            std::vector<MockWord> chip{mk("Unpaid/Self", 106, 984, 89, 19, 94, 0), mk("Promotion", 200, 980, 86, 27, 94, 0)};
            std::vector<StrokeVote> chip_votes{{0.131, 14.1, 1.85, 2, true}, {0.068, 26.6, 1.79, 0, true}};
            smooth_line_weights<MockWord>(chip, chip_votes);
            check(chip[0].weight_tier == 2 && chip[1].weight_tier == 2,
                  "an inflated box beside one same-stroke neighbour takes the neighbour's letter height");
            // Negative control: a larger word with clearly thicker strokes keeps its own vote.
            std::vector<MockWord> pair{mk("small", 106, 984, 60, 19, 94, 0), mk("LARGE", 172, 960, 120, 40, 94, 0)};
            std::vector<StrokeVote> pair_votes{{0.131, 14.1, 1.85, 2, true}, {0.075, 40.0, 3.0, 0, true}};
            smooth_line_weights<MockWord>(pair, pair_votes);
            check(pair[0].weight_tier == 2 && pair[1].weight_tier == 0,
                  "a larger word with thicker strokes beside one small word keeps its own weight");
        }
        // Round 8 (Neon): inflated-box stroke normalization, split-line approximate
        // weight inheritance, and genuine larger-heading protection.
        {
            MockWord peer_a{"SO"}, peer_b{"BIG"}, tall_same{"DEVELOPMENT"}, end_mark{"WORLD!"};
            peer_a.line = 1; peer_a.quad = {160, 297, 230, 297, 230, 339, 160, 339};
            peer_b.line = 1; peer_b.quad = {260, 297, 360, 297, 360, 339, 260, 339};
            tall_same.line = 2; tall_same.quad = {386, 275, 784, 275, 784, 345, 386, 345};
            end_mark.line = 1; end_mark.quad = {790, 250, 990, 250, 990, 350, 790, 350};
            std::vector<MockWord> r8_row{peer_a, peer_b, tall_same, end_mark};
            // Peers have cap=42, stroke_px=8.0 (ratio 0.190 -> Black). Tall-box words
            // share stroke_px=8.0 inside inflated boxes (h=70 -> ratio 0.114 Semibold;
            // h=100 -> ratio 0.080 Regular) and must normalize back to Black.
            std::vector<StrokeVote> r8_votes{
                {8.0 / 42.0, 42.0, 8.0, 3, true},
                {8.0 / 42.0, 42.0, 8.0, 3, true},
                {8.0 / 70.0, 70.0, 8.0, 1, true},
                {8.0 / 100.0, 100.0, 8.0, 0, true},
            };
            smooth_line_weights<MockWord>(r8_row, r8_votes);
            check(r8_row[2].weight_tier == 3 && r8_row[3].weight_tier == 3,
                  "inflated-box words with row-matching stroke_px normalize to row weight");
            // Negative control: a genuinely larger heading with proportionally thicker
            // stroke_px (ratio=0.085 Regular at cap=90, stroke_px=7.65 vs body cap=20,
            // stroke_px=3.6 Bold) must keep its own Regular vote.
            MockWord body_a{"small"}, body_b{"body"}, heading{"TITLE"};
            body_a.line = 1; body_a.quad = {40, 100, 110, 100, 110, 120, 40, 120};
            body_b.line = 1; body_b.quad = {120, 100, 190, 100, 190, 120, 120, 120};
            heading.line = 1; heading.quad = {200, 50, 460, 50, 460, 140, 200, 140};
            std::vector<MockWord> r8_mixed{body_a, body_b, heading};
            std::vector<StrokeVote> mixed_votes{
                {0.180, 20.0, 3.6, 3, true},
                {0.180, 20.0, 3.6, 3, true},
                {0.085, 90.0, 7.65, 0, true},
            };
            smooth_line_weights<MockWord>(r8_mixed, mixed_votes);
            check(r8_mixed[2].weight_tier == 0,
                  "genuinely larger heading with thicker stroke_px keeps its own weight");
            // Unvoted split-line approximate word & whole-row outlined approximate word
            // adopt compatible peers' Bold tier.
            MockWord c1{"ONE"}, c2{"multi"}, c3{"thousand"}, c4{"samplecompany"};
            c1.line = 1; c1.quad = {163, 528, 245, 528, 245, 559, 163, 559};
            c2.line = 2; c2.quad = {345, 524, 444, 524, 444, 565, 345, 565};
            c3.line = 1; c3.quad = {454, 528, 586, 528, 586, 559, 454, 559};
            c4.line = 3; c4.quad = {154, 565, 607, 565, 607, 621, 154, 621};
            for (auto* w : {&c1, &c2, &c3, &c4}) {
                w->colors.foreground[0] = w->colors.foreground[1] = w->colors.foreground[2] = 245;
                w->colors.background[0] = w->colors.background[1] = w->colors.background[2] = 160;
                w->colors.has_outline = 1; w->colors.outline_width = 2;
            }
            std::vector<MockWord> caption{c1, c2, c3, c4};
            std::vector<StrokeVote> cap_votes{
                {0.150, 31.0, 4.65, 2, true},
                {}, // unvoted split-line approximate word
                {0.148, 31.0, 4.59, 2, true},
                {}, // unvoted whole-row outlined approximate word
            };
            smooth_line_weights<MockWord>(caption, cap_votes);
            check(caption[1].weight_tier == 2 && caption[3].weight_tier == 2,
                  "unvoted split-line and whole-row outlined approximate words adopt row Bold weight");
            // best_effort_source approximate_weight fallback copies same-row fitted weight.
            using okuread::reading_fixture::SourceWord;
            using okuread::reading_fixture::SourceLines;
            using okuread::reading_fixture::ApproximateCandidate;
            SourceWord f1{{20, 40, 80, 30}, OKUREAD_TEXT("Hello"), 0x101010, 0xffffff, true};
            f1.has_quad = true; f1.quad = {0, 0, 80, 0, 80, 30, 0, 30}; f1.weight_tier = 2; f1.origin = 1;
            SourceWord f2{{220, 40, 80, 30}, OKUREAD_TEXT("world"), 0x101010, 0xffffff, true};
            f2.has_quad = true; f2.quad = {0, 0, 80, 0, 80, 30, 0, 30}; f2.weight_tier = 2; f2.origin = 2;
            SourceWord unfitted{{110, 35, 95, 42}, OKUREAD_TEXT("brave"), 0x101010, 0xffffff, true};
            unfitted.drawing = SourceWord::Drawing::unfitted_ink; unfitted.weight_tier = 0; unfitted.origin = 3;
            SourceLines batch{{{{0, 0, 400, 200}, {f1, unfitted, f2}}}};
            std::vector<ApproximateCandidate> cands;
            (void)okuread::reading_fixture::complete_approximate_drawing(batch, cands, false);
            check(batch.lines[0].words[1].is_approximate() && batch.lines[0].words[1].weight_tier == 2,
                  "complete_approximate_drawing copies row weight onto unstyled approximate word");
        }
        // Round 8 (Neon, 2/3): isolated false words on pictures stay reading-only
        // unfitted_ink (preserving UIA/Read document) instead of drawing, while real
        // words on rows or flat UI still draw.
        {
            using okuread::prototype::encode_color_flags;
            WordSpec face_mark{};
            face_mark.utf8 = "O"; face_mark.flags = 2; face_mark.line = 1;
            face_mark.quad = {1350, 190, 1453, 190, 1453, 349, 1350, 349};
            face_mark.has_colors = encode_color_flags(1, 200); // non-flat picture
            face_mark.foreground = 0x202020; face_mark.background = 0xe0e0e0;
            WordSpec dim_sign{};
            dim_sign.utf8 = "SIGN"; dim_sign.flags = 2 | 4; dim_sign.line = 2; // !geo + from_curve
            dim_sign.confidence = 0.82F;
            dim_sign.quad = {220, 860, 378, 860, 378, 987, 220, 987};
            dim_sign.has_colors = encode_color_flags(1, 43);
            dim_sign.foreground = 0x555555; dim_sign.background = 0x777777;
            WordSpec faint_dot{};
            faint_dot.utf8 = "o"; faint_dot.flags = 2; faint_dot.line = 3;
            faint_dot.quad = {415, 974, 432, 974, 432, 980, 415, 980};
            faint_dot.has_colors = encode_color_flags(1, 14);
            faint_dot.foreground = 0x606060; faint_dot.background = 0x6e6e6e; // channel diff 14 <= 32
            WordSpec flat_icon{};
            flat_icon.utf8 = "X"; flat_icon.flags = 2; flat_icon.line = 4;
            flat_icon.quad = {1800, 12, 1816, 12, 1816, 32, 1800, 32};
            flat_icon.has_colors = encode_color_flags(1, 0); // flat UI paper
            flat_icon.foreground = 0xffffff; flat_icon.background = 0x101010;
            WordSpec row_peer{};
            row_peer.utf8 = "Hello"; row_peer.flags = 8; row_peer.line = 5;
            row_peer.quad = {100, 500, 220, 500, 220, 530, 100, 530};
            row_peer.has_colors = encode_color_flags(1, 80);
            WordSpec row_single{};
            row_single.utf8 = "I"; row_single.flags = 2; row_single.line = 5;
            row_single.quad = {230, 500, 240, 500, 240, 530, 230, 530};
            row_single.has_colors = encode_color_flags(1, 80); // non-flat, but on row with fitted peer
            const auto snap_pic = decode_ok(payload({face_mark, dim_sign, faint_dot, flat_icon, row_peer, row_single}, {0, 0, 1920, 1080}));
            const auto exp_pic = export_source_lines(snap_pic, true, true);
            check(exp_pic.coverage.displayed_words == 6 && exp_pic.coverage.reading_only_words == 3,
                  "isolated picture marks stay in reading tree as reading-only unfitted_ink");
            auto find_word = [&](const okuread::text_unit* text) -> const okuread::reading_fixture::SourceWord* {
                for (const auto& l : exp_pic.batch.lines)
                    for (const auto& w : l.words)
                        if (w.text == text) return &w;
                return nullptr;
            };
            const auto* w_face = find_word(OKUREAD_TEXT("O"));
            const auto* w_sign = find_word(OKUREAD_TEXT("SIGN"));
            const auto* w_dot = find_word(OKUREAD_TEXT("o"));
            const auto* w_icon = find_word(OKUREAD_TEXT("X"));
            const auto* w_row_i = find_word(OKUREAD_TEXT("I"));
            check(w_face && !w_face->can_draw() && w_sign && !w_sign->can_draw() && w_dot && !w_dot->can_draw(),
                  "isolated forehead mark, dim curved sign, and faint dot do not draw");
            check(w_icon && w_icon->can_draw() && w_row_i && w_row_i->can_draw(),
                  "flat-paper standalone icon and row-supported single char still draw");
        }
    }

    {
        // Round 8 (decision 0026 amended): the OIC1 ink-cover trailer, alone and
        // after OST1, into the native export and through the source-line batch.
        okuread::InkCover cover;
        cover.width = 110;
        cover.height = 30;
        cover.box_width = 110;
        cover.box_height = 30;
        cover.kind = okuread::InkCover::grown;
        cover.bits.assign(static_cast<std::size_t>(cover.stride()) * cover.height, 0);
        for (unsigned y = 5; y < 25; ++y)
            for (unsigned x = 10; x < 100; ++x)
                cover.bits[y * cover.stride() + (x >> 3)] |= static_cast<std::uint8_t>(1U << (x & 7U));
        cover.grid = {200, 210, 220};
        struct CoverWord { okuread::SharedInkCover ink_cover; };
        const std::vector<CoverWord> covers{{std::make_shared<const okuread::InkCover>(cover)}, {}};
        WordSpec second{};
        second.quad = {150.F, 10.F, 240.F, 10.F, 240.F, 40.F, 150.F, 40.F};
        auto alone = payload({WordSpec{}, second});
        append_worker_words_cover_trailer(alone, covers);
        const auto snap_cover = decode_ok(alone);
        check(snap_cover.pages[0].words[0].ink_cover && *snap_cover.pages[0].words[0].ink_cover == cover &&
                  !snap_cover.pages[0].words[1].ink_cover,
              "OIC1 decodes the worker's ink cover");
        const auto exported_cover = export_source_lines(snap_cover, true);
        const auto& placed = exported_cover.batch.lines.at(0).words;
        check(placed.size() == 2 && placed[0].ink_cover && placed[0].box.width == 110 && placed[0].box.height == 30 && !placed[1].ink_cover,
              "The export keeps a cover measured on the word's own box");
        const auto cover_batch = okuread::reading_fixture::decode_source_lines(okuread::reading_fixture::encode_source_lines(exported_cover.batch));
        check(cover_batch.lines[0].words[0].ink_cover && *cover_batch.lines[0].words[0].ink_cover == cover && !cover_batch.lines[0].words[1].ink_cover,
              "The source-line batch carries the ink cover");
        auto both = payload({WordSpec{}, second});
        both.value(worker_style_magic);
        both.value(pack_word_style({2, false, 0, 0}));
        both.value(pack_word_style({0, false, 0, 0}));
        append_worker_words_cover_trailer(both, covers);
        const auto snap_both = decode_ok(both);
        check(snap_both.pages[0].words[0].weight_tier == 2 && snap_both.pages[0].words[0].ink_cover, "OST1 then OIC1 both decode");
        auto reversed = payload({WordSpec{}, second});
        append_worker_words_cover_trailer(reversed, covers);
        reversed.value(worker_style_magic);
        reversed.value(0U);
        reversed.value(0U);
        check(decode_code(reversed) == 11, "OST1 after OIC1 is an unexpected payload");
        auto twice = payload({WordSpec{}, second});
        append_worker_words_cover_trailer(twice, covers);
        append_worker_words_cover_trailer(twice, covers);
        check(decode_code(twice) == 11, "A second OIC1 trailer is an unexpected payload");
        auto bad = payload({WordSpec{}, second});
        append_worker_words_cover_trailer(bad, covers);
        bad.bytes[bad.bytes.size() - 4 - cover.grid.size() - 1] |= std::byte{0x80}; // a spare bit past the width
        check(decode_code(bad) == 6, "OIC1 rejects a malformed record with code 6");
        auto cut = payload({WordSpec{}, second});
        append_worker_words_cover_trailer(cut, covers);
        cut.bytes.resize(cut.bytes.size() - 10);
        check(decode_code(cut) == 6, "OIC1 rejects a truncated trailer with code 6");
        // A record measured on a box of another size is not attached.
        auto other = cover;
        other.box_width = 100;
        const std::vector<CoverWord> mismatched{{std::make_shared<const okuread::InkCover>(other)}, {}};
        auto sized = payload({WordSpec{}, second});
        append_worker_words_cover_trailer(sized, mismatched);
        const auto snap_sized = decode_ok(sized);
        check(snap_sized.pages[0].words[0].ink_cover && !export_source_lines(snap_sized, true).batch.lines.at(0).words[0].ink_cover,
              "A cover of another size than the drawn box is dropped");
        // Round 9: a padded rectangle travels with its offset and is placed around the box.
        auto padded = cover;
        padded.width = 116;
        padded.height = 36;
        padded.dx = -3;
        padded.dy = -3;
        padded.bits.assign(static_cast<std::size_t>(padded.stride()) * padded.height, 0);
        padded.bits[0] = 1;
        padded.fill = {1, 2, 3};
        const std::vector<CoverWord> pads{{std::make_shared<const okuread::InkCover>(padded)}, {}};
        auto with_pad = payload({WordSpec{}, second});
        append_worker_words_cover_trailer(with_pad, pads);
        const auto snap_pad = decode_ok(with_pad);
        const auto exported_pad = export_source_lines(snap_pad, true);
        const auto& pad_word = exported_pad.batch.lines.at(0).words[0];
        const auto pad_rect = okuread::reading_fixture::cover_rectangle(pad_word);
        check(pad_word.ink_cover && *pad_word.ink_cover == padded && pad_rect.x == pad_word.box.x - 3 && pad_rect.y == pad_word.box.y - 3 &&
                  pad_rect.width == 116,
              "A padded cover is placed around its box");
        auto distant = padded;
        distant.dx = -40;
        const std::vector<CoverWord> fars{{std::make_shared<const okuread::InkCover>(distant)}, {}};
        auto with_far = payload({WordSpec{}, second});
        append_worker_words_cover_trailer(with_far, fars);
        check(decode_code(with_far) == 6, "OIC2 rejects an offset past the padding with code 6");
        // Without any cover the message is byte-identical to round 7's.
        auto plain = payload({WordSpec{}, second});
        const auto plain_size = plain.bytes.size();
        append_worker_words_cover_trailer(plain, std::vector<CoverWord>(2));
        check(plain.bytes.size() == plain_size, "No cover, no OIC1 bytes");
    }

    if (failures) std::fprintf(stderr, "%d unit failures\n", failures);
    std::printf("{\"event\":\"native_decoder_unit\",\"passed\":%s,\"failures\":%d}\n",
                failures ? "false" : "true", failures);
    return failures ? 1 : 0;
}
