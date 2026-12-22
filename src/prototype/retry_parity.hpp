#pragma once
// Private retry parity (OKUREAD_TEST_RETRY_PARITY): compare each batched
// Medium retry with its batch-one reference and report the differences.
// Diagnostics only. A disabled tracker records, compares and prints nothing.
#include "ocr_word.hpp"
#include <okuread/prototype/ocr_types.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <format>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace okuread::prototype::retry_parity {
// A word or token confidence that moves by more than this counts as a failure.
inline constexpr double confidence_tolerance=1e-3;
// Every parity reference is read by one W1024 Medium call.
inline constexpr int reference_width=gpu::pack_width;

struct Comparison {
    bool text_equal{true};
    bool tokens_aligned{true};
    double word_delta{};
    // Measured only over the aligned token prefix.
    double token_delta{};
    double confidence_delta() const noexcept { return std::max(word_delta,token_delta); }
    bool confidence_failure() const noexcept { return confidence_delta()>confidence_tolerance; }
    bool differs() const noexcept { return !text_equal || confidence_failure(); }
    // The private GPU probe historically triggers on word changes in float.
    // A token-only difference is still reported, without spending a probe.
    bool needs_tensor_diagnosis() const noexcept {
        return !text_equal || static_cast<float>(word_delta)>static_cast<float>(confidence_tolerance);
    }
};

inline Comparison compare(std::span<const Word> reference_words,std::span<const Word> batched_words,
                          std::span<const gpu::Token> reference_tokens,std::span<const gpu::Token> batched_tokens) {
    Comparison result;
    result.text_equal=reference_words.size()==batched_words.size();
    for(size_t j=0;j<std::min(reference_words.size(),batched_words.size());++j) {
        result.text_equal=result.text_equal && reference_words[j].text==batched_words[j].text;
        result.word_delta=std::max(result.word_delta,
            std::abs(double(reference_words[j].confidence)-batched_words[j].confidence));
    }
    result.tokens_aligned=reference_tokens.size()==batched_tokens.size();
    for(size_t j=0;j<std::min(reference_tokens.size(),batched_tokens.size());++j) {
        result.tokens_aligned=result.tokens_aligned && reference_tokens[j].id==batched_tokens[j].id;
        if(result.tokens_aligned)result.token_delta=std::max(result.token_delta,
            std::abs(double(reference_tokens[j].confidence)-batched_tokens[j].confidence));
    }
    return result;
}

// The words joined by spaces as one JSON string literal.
inline std::string quoted(std::span<const Word> words) {
    std::string text(1,'"');
    bool first=true;
    for(const auto& word:words) {
        if(!first)text+=' ';
        first=false;
        for(unsigned char c:word.text) {
            if(c=='"' || c=='\\')text+='\\';
            if(c<32)text+=std::format("\\u{:04x}",unsigned(c));
            else text+=char(c);
        }
    }
    return text+'"';
}

struct Totals {
    size_t text_differences{};
    size_t confidence_failures{};
    double maximum_confidence_delta{};
    double maximum_word_delta{};
    double maximum_token_delta{};
    void add(const Comparison& c) noexcept {
        maximum_word_delta=std::max(maximum_word_delta,c.word_delta);
        maximum_token_delta=std::max(maximum_token_delta,c.token_delta);
        maximum_confidence_delta=std::max(maximum_confidence_delta,c.confidence_delta());
        text_differences+=!c.text_equal;
        confidence_failures+=c.confidence_failure();
    }
};

class Tracker {
public:
    explicit Tracker(bool enabled) noexcept : enabled_(enabled) {}
    bool enabled() const noexcept { return enabled_; }
    const Totals& totals() const noexcept { return totals_; }

    // The batch-one Medium tokens for a source crop.
    void record_reference(size_t index,std::span<const gpu::Token> tokens) {
        if(enabled_)references_[index].assign(tokens.begin(),tokens.end());
    }

    // Compare a batched retry of crop index with its serial words and recorded
    // reference tokens. Throws std::out_of_range when no reference exists.
    Comparison compare(std::FILE* out,size_t index,bool fallback,const gpu::Quad& crop,
                 std::span<const Word> serial_words,std::span<const Word> batched_words,
                 std::span<const gpu::Token> batched_tokens) {
        if(!enabled_)return {};
        const auto c=retry_parity::compare(serial_words,batched_words,references_.at(index),batched_tokens);
        totals_.add(c);
        if(!c.differs())return c;
        std::fprintf(out,"{\"event\":\"retry_parity_difference\",\"crop\":%zu,\"fallback\":%s,\"text_equal\":%s,"
            "\"confidence_delta\":%.9f,\"word_confidence_delta\":%.9f,\"token_confidence_delta\":%.9f,\"tokens_aligned\":%s,\"box\":[",
            index,fallback?"true":"false",c.text_equal?"true":"false",c.confidence_delta(),c.word_delta,c.token_delta,
            c.tokens_aligned?"true":"false");
        for(unsigned k=0;k<8;++k)std::fprintf(out,"%s%.6f",k?",":"",double(crop.xy[k]));
        if(!c.text_equal)std::fprintf(out,"],\"batch_one_text\":%s,\"batched_text\":%s}\n",
            quoted(serial_words).c_str(),quoted(batched_words).c_str());
        else std::fprintf(out,"]}\n");
        return c;
    }

    // One summary per recognition stage. retried is the number of crops that
    // entered the retry pass; with none, the maxima print as a bare 0.
    void report(std::FILE* out,size_t crops,size_t retried,int batch) const {
        if(!enabled_)return;
        // printf formatting, as in the difference events.
        const auto maximum=[&](double value){
            if(!retried)return std::string("0");
            char text[64];
            std::snprintf(text,sizeof(text),"%.9f",value);
            return std::string(text);
        };
        std::fprintf(out,"{\"event\":\"retry_batch_parity\",\"crops\":%zu,\"retried\":%zu,\"text_differences\":%zu,"
            "\"confidence_failures\":%zu,\"maximum_confidence_delta\":%s,\"maximum_word_delta\":%s,\"maximum_token_delta\":%s,"
            "\"batch\":%d,\"width\":%d}\n",
            crops,retried,totals_.text_differences,totals_.confidence_failures,
            maximum(totals_.maximum_confidence_delta).c_str(),maximum(totals_.maximum_word_delta).c_str(),
            maximum(totals_.maximum_token_delta).c_str(),batch,reference_width);
    }

private:
    bool enabled_{};
    Totals totals_;
    std::map<size_t,std::vector<gpu::Token>> references_;
};
}
