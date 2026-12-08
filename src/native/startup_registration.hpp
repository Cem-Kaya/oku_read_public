#pragma once
#include <windows.h>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace okuread::native_app {
inline constexpr wchar_t startup_run_key[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
inline constexpr wchar_t startup_value_name[]=L"OkuRead";

[[nodiscard]] inline std::wstring startup_command(const std::filesystem::path& executable) {
    const auto path=executable.wstring();
    if(!executable.is_absolute() || !executable.has_filename() || path.size()>30000 ||
       path.find_first_of(L"\"\r\n")!=path.npos || path.find(L'\0')!=path.npos)
        throw std::invalid_argument("Invalid startup executable path.");
    const auto command=L"\""+path+L"\" --startup";
    if(command.size()>260)throw std::invalid_argument("Windows startup command exceeds its supported length.");
    return command;
}

// Only our named per-user Run value is touched. Tests inject an isolated,
// volatile registry key; they never register a real Windows startup entry.
class StartupRegistration final {
    HKEY hive_;
    std::wstring key_;
    struct Key {
        HKEY value{};
        ~Key(){if(value)RegCloseKey(value);}
    };
    [[nodiscard]] std::optional<std::wstring> value() const {
        Key key;
        if(RegOpenKeyExW(hive_,key_.c_str(),0,KEY_QUERY_VALUE,&key.value)!=ERROR_SUCCESS)return {};
        DWORD type{},bytes{};
        if(RegQueryValueExW(key.value,startup_value_name,nullptr,&type,nullptr,&bytes)!=ERROR_SUCCESS ||
           type!=REG_SZ || bytes<sizeof(wchar_t) || bytes>65536 || bytes%sizeof(wchar_t))return {};
        std::vector<wchar_t> text(bytes/sizeof(wchar_t));
        const auto capacity=bytes;
        if(RegQueryValueExW(key.value,startup_value_name,nullptr,&type,reinterpret_cast<BYTE*>(text.data()),&bytes)!=ERROR_SUCCESS ||
           type!=REG_SZ || bytes!=capacity || text.back()!=L'\0')return {};
        std::wstring result(text.data(),text.size()-1);
        if(result.find(L'\0')!=result.npos)return {};
        return result;
    }
public:
    explicit StartupRegistration(HKEY hive=HKEY_CURRENT_USER,std::wstring key=startup_run_key):hive_(hive),key_(std::move(key)){}
    [[nodiscard]] bool enabled(const std::filesystem::path& executable) const {
        try{const auto stored=value();return stored && *stored==startup_command(executable);}
        catch(const std::invalid_argument&){return false;}
    }
    [[nodiscard]] bool set(const std::filesystem::path& executable,bool enabled) const {
        std::wstring command;
        try{command=startup_command(executable);}catch(const std::invalid_argument&){return false;}
        Key key;
        if(enabled){
            if(RegCreateKeyExW(hive_,key_.c_str(),0,nullptr,REG_OPTION_NON_VOLATILE,KEY_SET_VALUE,nullptr,&key.value,nullptr)!=ERROR_SUCCESS)return false;
            return RegSetValueExW(key.value,startup_value_name,0,REG_SZ,reinterpret_cast<const BYTE*>(command.c_str()),
                static_cast<DWORD>((command.size()+1)*sizeof(wchar_t)))==ERROR_SUCCESS;
        }
        const auto opened=RegOpenKeyExW(hive_,key_.c_str(),0,KEY_QUERY_VALUE|KEY_SET_VALUE,&key.value);
        if(opened==ERROR_FILE_NOT_FOUND)return true;
        if(opened!=ERROR_SUCCESS)return false;
        const auto stored=value();
        if(!stored){
            // A malformed or unreadable value is not proof of ownership.
            // Only absence is an already-disabled success.
            return RegQueryValueExW(key.value,startup_value_name,nullptr,nullptr,nullptr,nullptr)==ERROR_FILE_NOT_FOUND;
        }
        if(*stored!=command)return false;
        const auto removed=RegDeleteValueW(key.value,startup_value_name);
        return removed==ERROR_SUCCESS || removed==ERROR_FILE_NOT_FOUND;
    }
};
} // namespace okuread::native_app
