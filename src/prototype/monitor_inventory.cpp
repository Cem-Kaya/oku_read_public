#include "monitor_inventory.hpp"
#include "read_failure.hpp"
#include <okuread/prototype/snapshot_limits.hpp>
#include <winrt/base.h>

namespace okuread::prototype {
std::uint64_t adapter_key(LUID id) noexcept { return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(id.HighPart))<<32)|id.LowPart; }
namespace {
BOOL CALLBACK collect(HMONITOR monitor,HDC,LPRECT,LPARAM argument) {
    auto& handles=*reinterpret_cast<std::vector<HMONITOR>*>(argument);
    if(handles.size()>=snapshot_limits::monitors)return FALSE;
    handles.push_back(monitor);return TRUE;
}
// Take one snapshot for the whole inventory, even with several outputs.
std::vector<DISPLAYCONFIG_PATH_INFO> active_paths() {
    UINT32 np{},nm{};
    if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&np,&nm)!=ERROR_SUCCESS || np>256 || nm>1024)
        throw std::runtime_error("Current display color metadata is unavailable.");
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&np,paths.data(),&nm,modes.data(),nullptr)!=ERROR_SUCCESS)
        throw std::runtime_error(worker_message::display_configuration_changed);
    paths.resize(np);
    return paths;
}
void display_metadata(Monitor& monitor,std::span<const DISPLAYCONFIG_PATH_INFO> paths) {
    for(const auto& path:paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(source),path.sourceInfo.adapterId,path.sourceInfo.id};
        if(DisplayConfigGetDeviceInfo(&source.header)!=ERROR_SUCCESS || monitor.name!=source.viewGdiDeviceName)continue;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color{};
        color.header={DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO,sizeof(color),path.targetInfo.adapterId,path.targetInfo.id};
        if(DisplayConfigGetDeviceInfo(&color.header)!=ERROR_SUCCESS)throw std::runtime_error("Display color state is unavailable.");
        const bool hdr=color.advancedColorEnabled!=0;
        float white=80;
        if(hdr) {
            DISPLAYCONFIG_SDR_WHITE_LEVEL level{};
            level.header={DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL,sizeof(level),path.targetInfo.adapterId,path.targetInfo.id};
            if(DisplayConfigGetDeviceInfo(&level.header)!=ERROR_SUCCESS || !level.SDRWhiteLevel || level.SDRWhiteLevel>125000)
                throw std::runtime_error("The HDR desktop white level is unavailable.");
            white=static_cast<float>(level.SDRWhiteLevel)*.08F;
        }
        if(!monitor.paths.empty() && (monitor.hdr!=hdr || monitor.white_nits!=white || monitor.rotation!=static_cast<unsigned>(path.targetInfo.rotation)))throw std::runtime_error("Cloned displays have incompatible color or rotation settings.");
        monitor.hdr=hdr;monitor.white_nits=white;monitor.rotation=static_cast<unsigned>(path.targetInfo.rotation);
        monitor.paths.push_back({adapter_key(path.sourceInfo.adapterId),adapter_key(path.targetInfo.adapterId),path.sourceInfo.id,path.targetInfo.id});
    }
    if(monitor.paths.empty())throw std::runtime_error(worker_message::adapter_disappeared);
    std::sort(monitor.paths.begin(),monitor.paths.end());
}
}

std::vector<Monitor> monitor_inventory() {
    std::vector<HMONITOR> handles;handles.reserve(snapshot_limits::monitors);
    winrt::check_bool(EnumDisplayMonitors(nullptr,nullptr,collect,reinterpret_cast<LPARAM>(&handles)));
    if(handles.empty() || handles.size()>snapshot_limits::monitors)throw std::runtime_error("The enabled monitor inventory is unavailable or exceeds this prototype's bound.");
    const auto paths=active_paths();
    std::vector<Monitor> monitors;
    for(const auto handle:handles) {
        MONITORINFOEXW info{};info.cbSize=sizeof(info);winrt::check_bool(GetMonitorInfoW(handle,&info));
        Monitor monitor;monitor.handle=handle;monitor.desktop={info.rcMonitor.left,info.rcMonitor.top,info.rcMonitor.right-info.rcMonitor.left,info.rcMonitor.bottom-info.rcMonitor.top};
        monitor.name=info.szDevice;
        if(!monitor.desktop.valid() || monitor.desktop.width>snapshot_limits::display_extent || monitor.desktop.height>snapshot_limits::display_extent)throw std::runtime_error("An enabled display exceeds the qualified coordinate bounds.");
        // QueryDisplayConfig identifies the active source independently of the
        // GPU that can own capture textures. Never substitute a different panel.
        display_metadata(monitor,paths);
        monitors.push_back(std::move(monitor));
    }
    std::sort(monitors.begin(),monitors.end(),[](const Monitor& a,const Monitor& b) {
        return a.desktop.y!=b.desktop.y?a.desktop.y<b.desktop.y:a.desktop.x<b.desktop.x;
    });
    return monitors;
}
}
