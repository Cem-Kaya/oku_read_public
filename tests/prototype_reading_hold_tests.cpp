#include "reading_hold.hpp"
#include <cstdio>

int main() {
    using okuread::prototype::ReadingHold;
    ReadingHold hold;
    if(hold.elapsed(90000,60000))return 1;
    hold.observe({1,1},3000);
    if(hold.elapsed(62999,60000) || !hold.elapsed(63000,60000))return 1;
    hold.observe({1,1},40000); // Ordinary polling/focus does not restart it.
    if(!hold.elapsed(63000,60000))return 1;
    hold.observe({1,2},33000); // Reproduces the observed mid-check Refresh.
    if(hold.elapsed(63000,60000) || hold.elapsed(92999,60000) || !hold.elapsed(93000,60000))return 1;
    hold.observe({2,1},95000);
    if(hold.elapsed(94000,60000) || hold.elapsed(154999,60000) || !hold.elapsed(155000,60000))return 1;
    std::puts("{\"event\":\"reading_hold_contract\",\"passed\":true,\"refresh_restarts_hold\":true,\"unchanged_document_continues\":true,\"windows_created\":false}");return 0;
}
