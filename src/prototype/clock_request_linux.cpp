// No NVAPI/D3D clock requests on Linux. Leave power management to the driver.
#include "clock_request.hpp"
namespace okuread::prototype {
struct ClockRequest::Impl {};
ClockRequest::ClockRequest(int,bool) {}
ClockRequest::~ClockRequest()=default;
void ClockRequest::prepare() noexcept {}
bool ClockRequest::begin() noexcept { return false; }
void ClockRequest::end() noexcept {}
ClockRequestState ClockRequest::state() const noexcept { return {-1}; }
}
