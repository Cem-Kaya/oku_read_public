#pragma once
#include <cstddef>

namespace okuread::prototype {
// A bare vertical stroke is ambiguous with I/l/1. Inside a bounded pair
// of names in a printed pattern, as in "(png|jpeg)", keep it literally.
// Share this contextual exception between the native and Qt decoders.
template<class UnitAt>
bool printed_alternation(std::size_t size,std::size_t bar,UnitAt at) {
    const auto name=[](unsigned c) {
        return (c>='a' && c<='z') || (c>='A' && c<='Z') || c=='_';
    };
    auto left=bar,right=bar+1;
    while(left && bar-left<=32 && name(at(left-1)))--left;
    while(right<size && right-bar<=33 && name(at(right)))++right;
    return left && right<size && bar-left>=2 && bar-left<=32 && right-bar>=3 && right-bar<=33 &&
           at(left-1)=='(' && at(right)==')';
}
}
