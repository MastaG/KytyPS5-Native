#pragma once
#include "common/file.h"
#include <array>
#include <memory>
#include <filesystem>
#include <cstdint>
namespace Common {
// Owned by one host APR worker. No shared cursor or unbounded file handles.
class AprArchiveCache {
    struct Entry {
        uint32_t id=0;
        std::filesystem::path path;
        std::unique_ptr<File> file;
        uint64_t stamp=0;
    };
    std::array<Entry,8> entries {};
    uint64_t stamp=0;
public:
    File* Get(uint32_t id,const std::filesystem::path& path) {
        for(auto& e:entries) if(e.file && e.id==id && e.path==path) {
            e.stamp=++stamp; return e.file.get();
        }
        auto file=std::make_unique<File>();
        if(!file->Open(path,File::Mode::Read)) return nullptr;
        auto* slot=&entries[0];
        for(auto& e:entries) if(!e.file || e.stamp<slot->stamp) slot=&e;
        *slot=Entry{id,path,std::move(file),++stamp};
        return slot->file.get();
    }
};
}
