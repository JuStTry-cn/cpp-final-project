#pragma once
#include <filesystem>
#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <algorithm>
#include <vector>
#endif
namespace {
namespace fs = std::filesystem;
#ifdef _WIN32
struct TestJunction {
    fs::path path;bool created=false;
    TestJunction(const fs::path& link,const fs::path& target):path(link) {
        if(!CreateDirectoryW(path.c_str(),nullptr))return;
        const HANDLE handle=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr);
        if(handle==INVALID_HANDLE_VALUE){RemoveDirectoryW(path.c_str());return;}
        const auto print=fs::absolute(target).native(),substitute=L"\\??\\"+print;
        struct Header {DWORD tag;WORD length,reserved,substitute_offset,substitute_length,print_offset,print_length;};
        std::vector<unsigned char> bytes(sizeof(Header)+(substitute.size()+print.size()+2)*sizeof(wchar_t),0);
        auto* header=reinterpret_cast<Header*>(bytes.data());header->tag=IO_REPARSE_TAG_MOUNT_POINT;header->length=static_cast<WORD>(bytes.size()-8);
        header->substitute_length=static_cast<WORD>(substitute.size()*sizeof(wchar_t));header->print_offset=header->substitute_length+sizeof(wchar_t);header->print_length=static_cast<WORD>(print.size()*sizeof(wchar_t));
        auto* buffer=reinterpret_cast<wchar_t*>(bytes.data()+sizeof(Header));std::copy(substitute.begin(),substitute.end(),buffer);std::copy(print.begin(),print.end(),buffer+substitute.size()+1);
        DWORD returned=0;created=DeviceIoControl(handle,FSCTL_SET_REPARSE_POINT,bytes.data(),static_cast<DWORD>(bytes.size()),nullptr,0,&returned,nullptr)!=0;CloseHandle(handle);
        if(!created)RemoveDirectoryW(path.c_str());
    }
    ~TestJunction(){if(created)RemoveDirectoryW(path.c_str());}
};
#else
struct TestJunction {
    fs::path path;
    bool created = false;
    TestJunction(const fs::path& link, const fs::path& target) : path(link) {
        fs::create_directory_symlink(target, path); created = true;
    }
    ~TestJunction() { std::error_code ec; fs::remove(path, ec); }
};
#endif
}
