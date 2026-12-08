// Window-free contract for choosing an upright ink fit over a near-flat
// tilted one (pipeline.hpp). No GPU, capture or window.
#include "pipeline.hpp"
#include <cstdio>
#include <stdexcept>
using namespace okuread::prototype;
namespace {
void demand(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
gpu::OrientedFit fit(double u0,double u1,double v0,double v1){
    gpu::OrientedFit f{};f.u0=u0;f.u1=u1;f.v0=v0;f.v1=v1;f.fitted=1;f.propagationComplete=1;f.reason=gpu::OrientedFitReason::Fitted;return f;}
}
int main() {
    try {
        // A 300 px word in a frame rising 6 px: candidate. Steep or flat: not.
        const std::array<float,8> tilted_search{100,106,400,100,400,140,100,146};
        const auto tilted_fit=fit(0,300,8,38);
        const auto tq=fitted_quad(tilted_search,tilted_fit);
        demand(upright_refit_candidate(tq),"A near-flat tilted fit was not a refit candidate.");
        demand(!upright_refit_candidate(fitted_quad({100,100,400,100,400,140,100,140},tilted_fit)),"An upright fit was a refit candidate.");
        demand(!upright_refit_candidate(fitted_quad({100,160,400,100,400,140,100,200},tilted_fit)),"A steep fit was a refit candidate.");
        const std::array<float,8> upright_search{100,103,400,103,400,143,100,143};
        // Straight text: the upright fit is shorter and centred, so it wins.
        const auto straight=fit(0,300,11,35);
        demand(prefer_upright_fit(tilted_fit,tq,straight,fitted_quad(upright_search,straight),40),"A shorter upright fit was refused.");
        // Rotated text: the upright fit is taller than the tilted one.
        const auto rotated=fit(0,300,4,40);
        demand(!prefer_upright_fit(tilted_fit,tq,rotated,fitted_quad(upright_search,rotated),40),"A taller upright fit was adopted.");
        // Width must agree, the fit must be complete, and the centre must stay.
        const auto clipped=fit(40,250,11,35);
        demand(!prefer_upright_fit(tilted_fit,tq,clipped,fitted_quad(upright_search,clipped),40),"A clipped upright fit was adopted.");
        auto incomplete=straight;incomplete.propagationComplete=0;
        demand(!prefer_upright_fit(tilted_fit,tq,incomplete,fitted_quad(upright_search,incomplete),40),"An incomplete upright fit was adopted.");
        const std::array<float,8> moved{100,140,400,140,400,180,100,180};
        demand(!prefer_upright_fit(tilted_fit,tq,straight,fitted_quad(moved,straight),40),"A displaced upright fit was adopted.");
        // Ink touching the search top is clipped; a fit that lost a dot shrinks
        // by more than the tilt and is refused too.
        const auto touching=fit(0,300,0,26);
        demand(!prefer_upright_fit(tilted_fit,tq,touching,fitted_quad(upright_search,touching),40),"A clipped upright band was adopted.");
        const auto dotless=fit(0,300,15,33);
        demand(!prefer_upright_fit(tilted_fit,tq,dotless,fitted_quad(upright_search,dotless),40),"An upright fit that lost a mark was adopted.");
        std::puts("upright refit: 10 checks passed");
        return 0;
    } catch(const std::exception& e) { std::fprintf(stderr,"%s\n",e.what());return 1; }
}
