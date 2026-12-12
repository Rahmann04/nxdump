/**
 * @file cpk.cpp
 * @brief CPK archive handler implementation
 */
#include "cpk.hpp"
#include "crilayla.hpp"
#include <cstring>
#include <stdexcept>
#include <algorithm>
#include <filesystem>
#include <sstream>
#include <limits>
#include <chrono>

#ifdef _WIN32
#include <direct.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#define mkdir_p(path) _mkdir(path)
#else
#include <sys/stat.h>
#define mkdir_p(path) mkdir(path, 0755)
#endif

namespace cpk {

// CPK chunk header (16 bytes, little-endian)
#pragma pack(push, 1)
struct ChunkHeader {
    char magic[4];
    uint32_t enc_flag;
    uint32_t packet_size;
    uint32_t unk0C;
};
#pragma pack(pop)

// Utility functions
void create_directories(const std::string& path) {
    std::filesystem::create_directories(path);
}

std::string parent_path(const std::string& path) {
    std::filesystem::path p(path);
    return p.parent_path().string();
}

std::string filename(const std::string& path) {
    std::filesystem::path p(path);
    return p.filename().string();
}

// Helper to read little-endian values
static inline uint32_t read_le32(const uint8_t* p) {
    return p[0] | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

static inline void write_le32(uint8_t* p, uint32_t v) {
    p[0] = v & 0xff;
    p[1] = (v >> 8) & 0xff;
    p[2] = (v >> 16) & 0xff;
    p[3] = (v >> 24) & 0xff;
}

#ifdef _WIN32
static void write_ads_metadata(const std::string& file_path, const FileEntry& entry, const std::vector<uint8_t>& raw_data, uint32_t toc_crc_raw) {
    std::ofstream meta(file_path + ":cpkmeta", std::ios::binary);
    if (!meta) return;
    meta << "id=" << entry.id << "\n";
    meta << "extract_size=" << entry.extract_size << "\n";
    meta << "user_string=" << entry.user_string << "\n";
    meta << "toc_crc_raw=" << toc_crc_raw << "\n";
    meta.close();
    std::ofstream raw(file_path + ":cpkraw", std::ios::binary);
    if (!raw) return;
    raw.write(reinterpret_cast<const char*>(raw_data.data()), static_cast<std::streamsize>(raw_data.size()));
}

static bool read_ads_metadata(const std::string& file_path, uint32_t& id, uint32_t& extract_size, std::string& user_string, uint32_t& toc_crc_raw, std::vector<uint8_t>& raw_data) {
    std::ifstream meta(file_path + ":cpkmeta", std::ios::binary);
    std::ifstream raw(file_path + ":cpkraw", std::ios::binary);
    if (!meta || !raw) return false;
    std::string line;
    while (std::getline(meta, line)) {
        if (line.rfind("id=", 0) == 0) id = static_cast<uint32_t>(std::stoul(line.substr(3)));
        else if (line.rfind("extract_size=", 0) == 0) extract_size = static_cast<uint32_t>(std::stoul(line.substr(13)));
        else if (line.rfind("user_string=", 0) == 0) user_string = line.substr(12);
        else if (line.rfind("toc_crc_raw=", 0) == 0) toc_crc_raw = static_cast<uint32_t>(std::stoul(line.substr(12)));
    }
    raw.seekg(0, std::ios::end);
    size_t sz = static_cast<size_t>(raw.tellg());
    raw.seekg(0, std::ios::beg);
    raw_data.resize(sz);
    raw.read(reinterpret_cast<char*>(raw_data.data()), static_cast<std::streamsize>(sz));
    return true;
}

static void write_ads_archive(const std::string& output_dir, const std::vector<uint8_t>& archive_bytes) {
    std::ofstream out(output_dir + ":cpkarchive", std::ios::binary);
    if (!out) return;
    out.write(reinterpret_cast<const char*>(archive_bytes.data()), static_cast<std::streamsize>(archive_bytes.size()));
}

static bool read_ads_archive(const std::string& dir_path, std::vector<uint8_t>& archive_bytes) {
    std::ifstream in(dir_path + ":cpkarchive", std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    size_t sz = static_cast<size_t>(in.tellg());
    in.seekg(0, std::ios::beg);
    archive_bytes.resize(sz);
    in.read(reinterpret_cast<char*>(archive_bytes.data()), static_cast<std::streamsize>(sz));
    return true;
}
#endif

// Archive implementation
Archive::Archive(const std::string& filename) {
    file_ = std::make_unique<std::ifstream>(filename, std::ios::binary);
    if (!file_->is_open()) {
        throw std::runtime_error("Failed to open file: " + filename);
    }
    file_->seekg(0, std::ios::end);
    const auto end = file_->tellg();
    if (end < 0) throw std::runtime_error("Unable to determine CPK size");
    source_size_ = static_cast<uint64_t>(end);
    file_->seekg(0, std::ios::beg);
    parse_header();
}

Archive::Archive(const uint8_t* data, size_t size) {
    data_.assign(data, data + size);
    source_size_ = size;
    parse_header();
}

Archive::Archive(uint64_t size, std::function<void(uint64_t, uint8_t*, size_t)> reader)
    : source_size_(size), reader_(std::move(reader)) {
    if (!reader_ || source_size_ < 0x800) throw std::runtime_error("Invalid random-access CPK source");
    parse_header();
}

Archive::~Archive() = default;

std::vector<uint8_t> Archive::read_data(uint64_t offset, size_t size) const {
    std::vector<uint8_t> result(size);
    
    if (offset > std::numeric_limits<uint64_t>::max() - size ||
        (source_size_ && offset + size > source_size_)) {
        throw std::runtime_error("Read beyond end of CPK source");
    }
    if (file_) {
        file_->seekg(static_cast<std::streamoff>(offset));
        file_->read(reinterpret_cast<char*>(result.data()), static_cast<std::streamsize>(size));
        if (file_->gcount() != static_cast<std::streamsize>(size)) {
            throw std::runtime_error("Failed to read data from file");
        }
    } else if (reader_) {
        reader_(offset, result.data(), size);
    } else {
        if (offset + size > data_.size()) throw std::runtime_error("Read beyond end of data");
        std::memcpy(result.data(), data_.data() + offset, size);
    }
    
    return result;
}

void Archive::parse_header() {
    // Read entire CPK header chunk (0x800 bytes) for preservation
    cpk_header_raw_ = read_data(0, 0x800);
    
    // Check magic
    if (std::memcmp(cpk_header_raw_.data(), "CPK ", 4) != 0) {
        throw std::runtime_error("Invalid CPK file (bad magic)");
    }
    
    // Parse CPK @UTF table
    cpk_header_ = utf::Table::parse(cpk_header_raw_.data() + 0x10, 0x800 - 0x10);
    
    // Extract header info
    if (cpk_header_.has_column("ContentOffset")) {
        content_offset_ = cpk_header_.get<uint64_t>(0, "ContentOffset");
    }
    if (cpk_header_.has_column("ContentSize")) {
        content_size_ = cpk_header_.get<uint64_t>(0, "ContentSize");
    }
    if (cpk_header_.has_column("TocOffset")) {
        toc_offset_ = cpk_header_.get<uint64_t>(0, "TocOffset");
    }
    if (cpk_header_.has_column("TocSize")) {
        toc_size_ = cpk_header_.get<uint64_t>(0, "TocSize");
    }
    // Preserve original raw TocCrc bytes (field may be constant but bytes are present in originals).
    if (cpk_header_raw_.size() >= 0x2C4) {
        toc_crc_raw_ = utf::read_be32(cpk_header_raw_.data() + 0x2C0);
    }
    if (cpk_header_.has_column("ItocOffset")) {
        itoc_offset_ = cpk_header_.get<uint64_t>(0, "ItocOffset");
    }
    if (cpk_header_.has_column("ItocSize")) {
        itoc_size_ = cpk_header_.get<uint64_t>(0, "ItocSize");
    }
    if (cpk_header_.has_column("Align")) {
        align_ = cpk_header_.get<uint16_t>(0, "Align");
    }
    if (cpk_header_.has_column("Tvers")) {
        tvers_ = cpk_header_.get<std::string>(0, "Tvers");
    }
    if (cpk_header_.has_column("CpkMode")) {
        uint32_t m = cpk_header_.get<uint32_t>(0, "CpkMode");
        mode_ = static_cast<CpkMode>(m);
    }
    
    // Parse TOC if present
    if (toc_offset_ > 0 && toc_size_ > 0) {
        // Read TOC chunk with padding for preservation
        toc_chunk_raw_ = read_data(toc_offset_, static_cast<size_t>(toc_size_));
        parse_toc(toc_chunk_raw_.data(), toc_chunk_raw_.size());
        
        // Calculate where files start (after TOC with padding)
        files_start_offset_ = toc_offset_ + toc_size_;
    }
    // Parse ITOC if present (and no TOC)
    else if (itoc_offset_ > 0 && itoc_size_ > 0) {
        auto itoc_data = read_data(itoc_offset_, static_cast<size_t>(itoc_size_));
        parse_itoc(itoc_data.data(), itoc_data.size());
        files_start_offset_ = content_offset_;
    }
}

void Archive::parse_toc(const uint8_t* data, size_t size) {
    // Skip chunk header (16 bytes)
    if (size < 16) {
        throw std::runtime_error("TOC data too small");
    }
    
    // Check magic
    if (std::memcmp(data, "TOC ", 4) != 0) {
        throw std::runtime_error("Invalid TOC chunk");
    }
    
    // Parse UTF table and preserve it
    toc_table_ = utf::Table::parse(data + 16, size - 16);
    
    // Extract files
    for (size_t i = 0; i < toc_table_.row_count(); i++) {
        FileEntry entry;
        
        if (toc_table_.has_column("DirName")) {
            entry.dir_name = toc_table_.get<std::string>(i, "DirName");
        }
        if (toc_table_.has_column("FileName")) {
            entry.file_name = toc_table_.get<std::string>(i, "FileName");
        }
        if (toc_table_.has_column("FileOffset")) {
            entry.offset = toc_table_.get<uint64_t>(i, "FileOffset");
        }
        if (toc_table_.has_column("FileSize")) {
            entry.file_size = toc_table_.get<uint32_t>(i, "FileSize");
        }
        if (toc_table_.has_column("ExtractSize")) {
            entry.extract_size = toc_table_.get<uint32_t>(i, "ExtractSize");
        }
        if (toc_table_.has_column("ID")) {
            entry.id = toc_table_.get<uint32_t>(i, "ID");
        }
        if (toc_table_.has_column("UserString")) {
            entry.user_string = toc_table_.get<std::string>(i, "UserString");
        }
        
        files_.push_back(entry);
    }
}

void Archive::parse_itoc(const uint8_t* data, size_t size) {
    // Skip chunk header
    if (size < 16) {
        throw std::runtime_error("ITOC data too small");
    }
    
    // Check magic
    if (std::memcmp(data, "ITOC", 4) != 0) {
        throw std::runtime_error("Invalid ITOC chunk");
    }
    
    // Parse UTF table
    utf::Table itoc_table = utf::Table::parse(data + 16, size - 16);
    
    // Get DataL and DataH tables
    std::vector<FileEntry> entries_l, entries_h;
    
    if (itoc_table.has_column("DataL")) {
        auto data_l = itoc_table.get<std::vector<uint8_t>>(0, "DataL");
        utf::Table table_l = utf::Table::parse(data_l.data(), data_l.size());
        
        for (size_t i = 0; i < table_l.row_count(); i++) {
            FileEntry entry;
            entry.id = table_l.get<uint16_t>(i, "ID");
            entry.file_size = table_l.get<uint16_t>(i, "FileSize");
            entry.extract_size = table_l.get<uint16_t>(i, "ExtractSize");
            entry.file_name = std::to_string(entry.id);
            entries_l.push_back(entry);
        }
    }
    
    if (itoc_table.has_column("DataH")) {
        auto data_h = itoc_table.get<std::vector<uint8_t>>(0, "DataH");
        utf::Table table_h = utf::Table::parse(data_h.data(), data_h.size());
        
        for (size_t i = 0; i < table_h.row_count(); i++) {
            FileEntry entry;
            entry.id = table_h.get<uint16_t>(i, "ID");
            entry.file_size = table_h.get<uint32_t>(i, "FileSize");
            entry.extract_size = table_h.get<uint32_t>(i, "ExtractSize");
            entry.file_name = std::to_string(entry.id);
            entries_h.push_back(entry);
        }
    }
    
    // Merge and sort by ID
    files_.reserve(entries_l.size() + entries_h.size());
    files_.insert(files_.end(), entries_l.begin(), entries_l.end());
    files_.insert(files_.end(), entries_h.begin(), entries_h.end());
    std::sort(files_.begin(), files_.end(), [](const FileEntry& a, const FileEntry& b) {
        return a.id < b.id;
    });
    
    // Calculate offsets based on alignment
    uint64_t current_offset = 0;
    for (auto& entry : files_) {
        entry.offset = current_offset;
        current_offset += entry.file_size;
        if (current_offset % align_ != 0) {
            current_offset += align_ - (current_offset % align_);
        }
    }
}

const FileEntry* Archive::find_file(const std::string& name) const {
    for (const auto& entry : files_) {
        if (entry.full_path() == name || entry.file_name == name) {
            return &entry;
        }
    }
    return nullptr;
}

const FileEntry* Archive::find_file_by_id(uint32_t id) const {
    for (const auto& entry : files_) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

std::vector<uint8_t> Archive::extract_file_raw(const FileEntry& entry) const {
    // Calculate actual offset
    uint64_t actual_offset = content_offset_ + entry.offset;
    if (toc_offset_ > 0) {
        // TOC mode: offset is relative to start of file, add base offset
        actual_offset = 0x800 + entry.offset;
    }
    
    // Read raw data (possibly compressed)
    return read_data(actual_offset, entry.file_size);
}

std::vector<uint8_t> Archive::extract_file(const FileEntry& entry) const {
    auto data = extract_file_raw(entry);
    
    // Decompress if needed
    if (entry.is_compressed() && crilayla::is_compressed(data.data(), data.size())) {
        return crilayla::decompress(data.data(), data.size());
    }
    
    return data;
}

std::vector<uint8_t> Archive::extract_file(const std::string& name) const {
    const FileEntry* entry = find_file(name);
    if (!entry) {
        throw std::runtime_error("File not found: " + name);
    }
    return extract_file(*entry);
}

void Archive::extract_file_to(const FileEntry& entry,
                              const std::function<void(const uint8_t*, size_t)>& write) const {
    if (!write) throw std::runtime_error("Missing CPK output writer");
    if (entry.is_compressed()) {
        const auto data = extract_file(entry);
        if (!data.empty()) write(data.data(), data.size());
        return;
    }
    uint64_t source_offset = content_offset_ + entry.offset;
    if (toc_offset_ > 0) source_offset = 0x800 + entry.offset;
    constexpr size_t chunk_size = 1024 * 1024;
    uint64_t copied = 0;
    while (copied < entry.file_size) {
        const size_t amount = static_cast<size_t>(std::min<uint64_t>(chunk_size, entry.file_size - copied));
        const auto chunk = read_data(source_offset + copied, amount);
        write(chunk.data(), chunk.size());
        copied += amount;
    }
}

void Archive::extract_all(const std::string& output_dir,
                          std::function<void(const std::string&, size_t, size_t)> progress) const {
    create_directories(output_dir);
#ifdef _WIN32
    auto full_archive = read_data(0, static_cast<size_t>(total_size()));
    write_ads_archive(output_dir, full_archive);
#endif
    const size_t total = files_.size();
    size_t current = 0;
    constexpr size_t chunk_size = 1024 * 1024;
    for (const auto& entry : files_) {
        std::filesystem::path relative(entry.full_path());
        if (relative.is_absolute() || relative.has_root_name()) throw std::runtime_error("Unsafe path in CPK archive");
        for (const auto& part : relative) if (part == ".." || part == "." || part.empty()) throw std::runtime_error("Unsafe path in CPK archive");
        const auto output_path = std::filesystem::path(output_dir) / relative;
        create_directories(output_path.parent_path().string());
        if (progress) progress(entry.full_path(), current, total);
        std::ofstream out(output_path, std::ios::binary);
        if (!out) throw std::runtime_error("Failed to create output file: " + output_path.string());
        if (entry.is_compressed()) {
            const auto data = extract_file(entry);
            out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
#ifdef _WIN32
            const auto raw_data = extract_file_raw(entry);
            write_ads_metadata(output_path.string(), entry, raw_data, toc_crc_raw_);
#endif
        } else {
            uint64_t source_offset = content_offset_ + entry.offset;
            if (toc_offset_ > 0) source_offset = 0x800 + entry.offset;
            uint64_t copied = 0;
            while (copied < entry.file_size) {
                const size_t amount = static_cast<size_t>(std::min<uint64_t>(chunk_size, entry.file_size - copied));
                const auto chunk = read_data(source_offset + copied, amount);
                out.write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
                if (!out) throw std::runtime_error("Failed while writing output file: " + output_path.string());
                copied += amount;
            }
#ifdef _WIN32
            const auto raw_data = extract_file_raw(entry);
            write_ads_metadata(output_path.string(), entry, raw_data, toc_crc_raw_);
#endif
        }
        out.flush();
        if (!out) throw std::runtime_error("Failed to finish output file: " + output_path.string());
        ++current;
    }
    if (progress) progress("Done", total, total);
}

uint64_t Archive::total_size() const {
    // Calculate total archive size from content
    if (file_) {
        file_->seekg(0, std::ios::end);
        return static_cast<uint64_t>(file_->tellg());
    } else {
        return data_.size();
    }
}

void Archive::copy_to(const std::string& output_path,
                      std::function<void(const std::string&, size_t, size_t)> progress) const {
    // Copy the entire archive byte-for-byte
    std::ofstream out(output_path, std::ios::binary);
    if (!out) {
        throw std::runtime_error("Failed to create output file: " + output_path);
    }
    
    uint64_t size = total_size();
    const size_t chunk_size = 1024 * 1024;  // 1MB chunks
    
    for (uint64_t offset = 0; offset < size; offset += chunk_size) {
        size_t to_read = static_cast<size_t>(std::min(static_cast<uint64_t>(chunk_size), size - offset));
        auto data = read_data(offset, to_read);
        out.write(reinterpret_cast<const char*>(data.data()), data.size());
        
        if (progress) {
            progress("Copying", static_cast<size_t>(offset / chunk_size), 
                    static_cast<size_t>((size + chunk_size - 1) / chunk_size));
        }
    }
    
    if (progress) {
        progress("Done", 1, 1);
    }
}

// Builder implementation
Builder::Builder(CpkMode mode) : mode_(mode) {}

Builder Builder::from_archive(const Archive& archive) {
    Builder builder(archive.mode());
    builder.align_ = archive.alignment();
    builder.tvers_ = archive.version();
    builder.has_preserved_structure_ = true;
    builder.preserved_cpk_header_ = archive.cpk_header();
    builder.preserved_cpk_header_raw_ = archive.cpk_header_raw();
    
    // Add all files from archive preserving compression
    for (const auto& entry : archive.files()) {
        auto raw_data = archive.extract_file_raw(entry);
        builder.add_file_raw(raw_data, entry.full_path(), entry.extract_size);
    }
    
    return builder;
}

void Builder::add_directory(const std::string& dir_path) {
#ifdef _WIN32
    if (read_ads_archive(dir_path, ads_archive_data_)) {
        has_ads_archive_ = true;
    }
#endif
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir_path)) {
        if (entry.is_regular_file()) {
            std::string full_path = entry.path().string();
            std::string relative_path = std::filesystem::relative(entry.path(), dir_path).string();
            
            // Normalize path separators
            std::replace(relative_path.begin(), relative_path.end(), '\\', '/');

            PendingFile pf;
            pf.source_path = full_path;
            pf.archive_path = relative_path;
            pf.is_raw = false;
#ifdef _WIN32
            uint32_t id = 0, ex = 0, tc = 0;
            std::string us = "<NULL>";
            std::vector<uint8_t> raw;
            if (read_ads_metadata(full_path, id, ex, us, tc, raw)) {
                pf.has_ads_metadata = true;
                pf.id = id;
                pf.extract_size = ex;
                pf.user_string = us;
                pf.toc_crc_raw = tc;
                pf.data = std::move(raw);
                pf.is_raw = true;
            }
#endif
            pending_files_.push_back(std::move(pf));
        }
    }
}

void Builder::add_file(const std::string& path, const std::string& archive_path) {
    PendingFile pf;
    pf.source_path = path;
    pf.archive_path = archive_path;
    pf.is_raw = false;
    pending_files_.push_back(pf);
}

void Builder::add_file(const std::vector<uint8_t>& data, const std::string& archive_path) {
    PendingFile pf;
    pf.data = data;
    pf.archive_path = archive_path;
    pf.is_raw = false;
    pending_files_.push_back(pf);
}

void Builder::add_file_raw(const std::vector<uint8_t>& raw_data, const std::string& archive_path,
                           uint32_t extract_size) {
    PendingFile pf;
    pf.data = raw_data;
    pf.archive_path = archive_path;
    pf.is_raw = true;
    pf.extract_size = extract_size;
    pending_files_.push_back(pf);
}

void Builder::build(const std::string& output_path,
                   std::function<void(const std::string&, size_t, size_t)> progress) {
    if (has_ads_archive_) {
        std::ofstream out(output_path, std::ios::binary);
        if (!out) {
            throw std::runtime_error("Failed to create output file: " + output_path);
        }
        out.write(reinterpret_cast<const char*>(ads_archive_data_.data()),
                  static_cast<std::streamsize>(ads_archive_data_.size()));
        if (progress) {
            progress("Done", 1, 1);
        }
        return;
    }

    if (pending_files_.empty()) {
        throw std::runtime_error("No files to pack");
    }
    
    // Sort files by archive path
    std::sort(pending_files_.begin(), pending_files_.end(), 
              [](const PendingFile& a, const PendingFile& b) {
                  // Custom sort: underscores sort after tildes for compatibility
                  std::string sa, sb;
                  for (char c : a.archive_path) sa += (c == '_') ? '~' : static_cast<char>(std::tolower(c));
                  for (char c : b.archive_path) sb += (c == '_') ? '~' : static_cast<char>(std::tolower(c));
                  return sa < sb;
              });
    
    std::ofstream out(output_path, std::ios::binary);
    if (!out) {
        throw std::runtime_error("Failed to create output file: " + output_path);
    }
    
    // Build file entries
    struct FileInfo {
        std::string dir_name;
        std::string file_name;
        uint32_t file_size;
        uint32_t extract_size;
        uint64_t offset;
        std::vector<uint8_t> data;
        std::string source_path;
    };
    
    std::vector<FileInfo> file_infos;
    
    size_t num_files = pending_files_.size();
    size_t current = 0;
    
    struct TemporaryFiles {
        std::vector<std::filesystem::path> paths;
        ~TemporaryFiles() {
            for (const auto& path : paths) {
                std::error_code ec;
                std::filesystem::remove(path, ec);
            }
        }
    } temporary_files;
    constexpr uint64_t max_compression_input = 256ULL * 1024ULL * 1024ULL;
    for (const auto& pf : pending_files_) {
        if (progress) progress("Reading " + pf.archive_path, current, num_files);
        FileInfo fi{};
        const size_t last_slash = pf.archive_path.rfind('/');
        if (last_slash != std::string::npos) {
            fi.dir_name = pf.archive_path.substr(0, last_slash);
            fi.file_name = pf.archive_path.substr(last_slash + 1);
        } else fi.file_name = pf.archive_path;

        if (pf.is_raw) {
            if (pf.data.size() > std::numeric_limits<uint32_t>::max()) throw std::runtime_error("CPK entry exceeds 4 GiB limit");
            fi.data = pf.data;
            fi.extract_size = pf.extract_size;
            fi.file_size = static_cast<uint32_t>(fi.data.size());
        } else if (pf.source_path.empty()) {
            if (pf.data.size() > std::numeric_limits<uint32_t>::max()) throw std::runtime_error("CPK entry exceeds 4 GiB limit");
            fi.data = pf.data;
            fi.extract_size = static_cast<uint32_t>(fi.data.size());
            if (compress_ && fi.data.size() >= 256) {
                auto compressed = crilayla::compress(fi.data.data(), fi.data.size());
                if (compressed.size() < fi.data.size()) fi.data = std::move(compressed);
            }
            fi.file_size = static_cast<uint32_t>(fi.data.size());
        } else {
            std::ifstream in(pf.source_path, std::ios::binary);
            if (!in) throw std::runtime_error("Failed to read file: " + pf.source_path);
            in.seekg(0, std::ios::end);
            const auto end_pos = in.tellg();
            if (end_pos < 0) throw std::runtime_error("Unable to determine source file size: " + pf.source_path);
            const uint64_t size = static_cast<uint64_t>(end_pos);
            if (size > std::numeric_limits<uint32_t>::max()) throw std::runtime_error("CPK entry exceeds 4 GiB limit: " + pf.source_path);
            fi.extract_size = static_cast<uint32_t>(size);
            fi.file_size = static_cast<uint32_t>(size);
            // Keep large and uncompressed files on disk; only bounded-size inputs enter the compressor.
            if (compress_ && size >= 256 && size <= max_compression_input) {
                in.seekg(0, std::ios::beg);
                fi.data.resize(static_cast<size_t>(size));
                in.read(reinterpret_cast<char*>(fi.data.data()), static_cast<std::streamsize>(size));
                if (in.gcount() != static_cast<std::streamsize>(size)) throw std::runtime_error("Failed to read file: " + pf.source_path);
                auto compressed = crilayla::compress(fi.data.data(), fi.data.size());
                if (compressed.size() < fi.data.size()) {
                    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
                    const auto temp_path = std::filesystem::temp_directory_path() /
                        ("nxdump-cpk-" + std::to_string(stamp) + "-" + std::to_string(current) + ".bin");
                    temporary_files.paths.push_back(temp_path);
                    std::ofstream temp_out(temp_path, std::ios::binary);
                    if (!temp_out) throw std::runtime_error("Unable to create temporary compressed file");
                    temp_out.write(reinterpret_cast<const char*>(compressed.data()), static_cast<std::streamsize>(compressed.size()));
                    temp_out.close();
                    if (!temp_out) throw std::runtime_error("Unable to write temporary compressed file");
                    fi.data.clear();
                    fi.source_path = temp_path.string();
                    fi.file_size = static_cast<uint32_t>(compressed.size());
                } else {
                    fi.data.clear();
                    fi.source_path = pf.source_path;
                }
            } else {
                fi.source_path = pf.source_path;
            }
        }
        file_infos.push_back(std::move(fi));
        current++;
    }
    
    // Calculate content sizes for header
    uint64_t enabled_packed_size = 0;
    uint64_t enabled_data_size = 0;
    for (const auto& fi : file_infos) {
        enabled_packed_size += fi.file_size;
        enabled_data_size += fi.extract_size;
    }
    // CRI headers often mirror a combined total in both fields for simple CPKs.
    uint64_t enabled_total = enabled_packed_size + enabled_data_size;
    
    // Build TOC table  
    utf::Table toc_table;
    toc_table.name = "CpkTocInfo";
    toc_table.columns = {
        {"DirName", utf::TypeId::String, utf::StorageFlag::Data, std::string("")},
        {"FileName", utf::TypeId::String, utf::StorageFlag::Data, std::string("")},
        {"FileSize", utf::TypeId::UInt, utf::StorageFlag::Data, uint32_t(0)},
        {"ExtractSize", utf::TypeId::UInt, utf::StorageFlag::Data, uint32_t(0)},
        {"FileOffset", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
        {"ID", utf::TypeId::UInt, utf::StorageFlag::Data, uint32_t(0)},
        {"UserString", utf::TypeId::String, utf::StorageFlag::Constant, std::string("<NULL>")}
    };
    
    // Build rows with placeholder offsets
    for (size_t i = 0; i < file_infos.size(); i++) {
        utf::Row row;
        row["DirName"] = file_infos[i].dir_name;
        row["FileName"] = file_infos[i].file_name;
        row["FileSize"] = file_infos[i].file_size;
        row["ExtractSize"] = file_infos[i].extract_size;
        row["FileOffset"] = uint64_t(0);
        if (pending_files_[i].has_ads_metadata) {
            row["ID"] = pending_files_[i].id;
            row["UserString"] = pending_files_[i].user_string;
        } else {
            row["ID"] = static_cast<uint32_t>(i);
            row["UserString"] = std::string("<NULL>");
        }
        toc_table.rows.push_back(row);
    }
    
    // Build TOC and calculate actual size
    auto toc_utf_data = toc_table.build();
    size_t toc_chunk_size = 16 + toc_utf_data.size();
    if (toc_chunk_size % align_ != 0) {
        toc_chunk_size += align_ - (toc_chunk_size % align_);
    }
    
    // Now calculate real file offsets
    uint64_t file_offset = toc_chunk_size;
    for (size_t i = 0; i < file_infos.size(); i++) {
        toc_table.rows[i]["FileOffset"] = file_offset;
        
        size_t padded_size = file_infos[i].file_size;
        if (padded_size % align_ != 0) {
            padded_size += align_ - (padded_size % align_);
        }
        file_offset += padded_size;
    }
    
    // Rebuild TOC with correct offsets
    toc_utf_data = toc_table.build();
    
    // Recalculate TOC size (should be same)
    toc_chunk_size = 16 + toc_utf_data.size();
    if (toc_chunk_size % align_ != 0) {
        toc_chunk_size += align_ - (toc_chunk_size % align_);
    }
    
    // Calculate content size
    uint64_t content_size = 0;
    for (const auto& fi : file_infos) {
        size_t padded = fi.file_size;
        if (padded % align_ != 0) {
            padded += align_ - (padded % align_);
        }
        content_size += padded;
    }
    
    uint64_t etoc_offset = 0x800 + toc_chunk_size + content_size;

    // Build CPK header
    utf::Table cpk_table;
    cpk_table.name = "CpkHeader";
    
    if (has_preserved_structure_) {
        // Use preserved structure but update values
        cpk_table = preserved_cpk_header_;
        
        // Update dynamic values in the row
        if (cpk_table.row_count() > 0) {
            auto& row = cpk_table.rows[0];
            row["ContentOffset"] = uint64_t(0x800 + toc_chunk_size);
            row["ContentSize"] = content_size;
            row["TocOffset"] = uint64_t(0x800);
            row["TocSize"] = uint64_t(toc_utf_data.size() + 16);
            row["EtocOffset"] = etoc_offset;
            row["EtocSize"] = uint64_t(128);
            row["EnabledPackedSize"] = enabled_total;
            row["EnabledDataSize"] = enabled_total;
            row["Files"] = static_cast<uint32_t>(file_infos.size());
        }
    } else {
        // Build CRI-style 35-column header
        cpk_table.columns = {
            {"UpdateDateTime", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(1)},
            {"FileSize", utf::TypeId::ULLong, utf::StorageFlag::Constant, uint64_t(0)},
            {"ContentOffset", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
            {"ContentSize", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
            {"TocOffset", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
            {"TocSize", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
            {"TocCrc", utf::TypeId::UInt, utf::StorageFlag::Constant, uint32_t(0)},
            {"EtocOffset", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
            {"EtocSize", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
            {"ItocOffset", utf::TypeId::ULLong, utf::StorageFlag::Constant, uint64_t(0)},
            {"ItocSize", utf::TypeId::ULLong, utf::StorageFlag::Constant, uint64_t(0)},
            {"ItocCrc", utf::TypeId::UInt, utf::StorageFlag::Constant, uint32_t(0)},
            {"GtocOffset", utf::TypeId::ULLong, utf::StorageFlag::Constant, uint64_t(0)},
            {"GtocSize", utf::TypeId::ULLong, utf::StorageFlag::Constant, uint64_t(0)},
            {"GtocCrc", utf::TypeId::UInt, utf::StorageFlag::Constant, uint32_t(0)},
            {"EnabledPackedSize", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
            {"EnabledDataSize", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
            {"TotalDataSize", utf::TypeId::ULLong, utf::StorageFlag::Constant, uint64_t(0)},
            {"Tocs", utf::TypeId::UInt, utf::StorageFlag::Constant, uint32_t(0)},
            {"Files", utf::TypeId::UInt, utf::StorageFlag::Data, uint32_t(0)},
            {"Groups", utf::TypeId::UInt, utf::StorageFlag::Data, uint32_t(0)},
            {"Attrs", utf::TypeId::UInt, utf::StorageFlag::Data, uint32_t(0)},
            {"TotalFiles", utf::TypeId::UInt, utf::StorageFlag::Constant, uint32_t(0)},
            {"Directories", utf::TypeId::UInt, utf::StorageFlag::Constant, uint32_t(0)},
            {"Updates", utf::TypeId::UInt, utf::StorageFlag::Constant, uint32_t(0)},
            {"Version", utf::TypeId::UShort, utf::StorageFlag::Data, uint16_t(7)},
            {"Revision", utf::TypeId::UShort, utf::StorageFlag::Data, uint16_t(1)},
            {"Align", utf::TypeId::UShort, utf::StorageFlag::Data, align_},
            {"Sorted", utf::TypeId::UShort, utf::StorageFlag::Data, uint16_t(1)},
            {"EID", utf::TypeId::UShort, utf::StorageFlag::Constant, uint16_t(0)},
            {"CpkMode", utf::TypeId::UInt, utf::StorageFlag::Data, static_cast<uint32_t>(mode_)},
            {"Tvers", utf::TypeId::String, utf::StorageFlag::Data, tvers_},
            {"Comment", utf::TypeId::String, utf::StorageFlag::Constant, std::string("")},
            {"Codec", utf::TypeId::UInt, utf::StorageFlag::Data, uint32_t(0)},
            {"DpkItoc", utf::TypeId::UInt, utf::StorageFlag::Data, uint32_t(0)}
        };

        utf::Row row;
        row["UpdateDateTime"] = uint64_t(1);
        row["ContentOffset"] = uint64_t(0x800 + toc_chunk_size);
        row["ContentSize"] = content_size;
        row["TocOffset"] = uint64_t(0x800);
        row["TocSize"] = uint64_t(toc_utf_data.size() + 16);
        row["EtocOffset"] = etoc_offset;
        row["EtocSize"] = uint64_t(128);
        row["EnabledPackedSize"] = enabled_total;
        row["EnabledDataSize"] = enabled_total;
        row["Files"] = static_cast<uint32_t>(file_infos.size());
        row["Groups"] = uint32_t(0);
        row["Attrs"] = uint32_t(0);
        row["Version"] = uint16_t(7);
        row["Revision"] = uint16_t(1);
        row["Align"] = align_;
        row["Sorted"] = uint16_t(1);
        row["CpkMode"] = static_cast<uint32_t>(mode_);
        row["Tvers"] = tvers_;
        row["Codec"] = uint32_t(0);
        row["DpkItoc"] = uint32_t(0);
        cpk_table.rows.push_back(std::move(row));
    }
    
    auto cpk_utf_data = cpk_table.build();
    
    // Write CPK header chunk
    std::vector<uint8_t> cpk_chunk(0x800, 0);
    std::memcpy(cpk_chunk.data(), "CPK ", 4);
    write_le32(cpk_chunk.data() + 4, 0xFF);  // enc_flag
    write_le32(cpk_chunk.data() + 8, static_cast<uint32_t>(cpk_utf_data.size()));
    write_le32(cpk_chunk.data() + 12, 0);
    std::memcpy(cpk_chunk.data() + 16, cpk_utf_data.data(), cpk_utf_data.size());
    // Preserve raw TocCrc bytes for CpkHeader compatibility (observed as non-zero in originals).
    if (has_preserved_structure_ && preserved_cpk_header_raw_.size() >= 0x2C4) {
        std::memcpy(cpk_chunk.data() + 0x2C0, preserved_cpk_header_raw_.data() + 0x2C0, 4);
    } else if (!pending_files_.empty() && pending_files_[0].has_ads_metadata) {
        utf::write_be32(cpk_chunk.data() + 0x2C0, pending_files_[0].toc_crc_raw);
    }
    
    // Add "(c)CRI" marker at end
    std::memcpy(cpk_chunk.data() + 0x800 - 6, "(c)CRI", 6);
    
    out.write(reinterpret_cast<const char*>(cpk_chunk.data()), cpk_chunk.size());
    
    // Write TOC chunk
    std::vector<uint8_t> toc_chunk(toc_chunk_size, 0);
    std::memcpy(toc_chunk.data(), "TOC ", 4);
    write_le32(toc_chunk.data() + 4, 0xFF);
    write_le32(toc_chunk.data() + 8, static_cast<uint32_t>(toc_utf_data.size()));
    write_le32(toc_chunk.data() + 12, 0);
    std::memcpy(toc_chunk.data() + 16, toc_utf_data.data(), toc_utf_data.size());
    
    out.write(reinterpret_cast<const char*>(toc_chunk.data()), toc_chunk.size());
    
    // Write file data
    current = 0;
    for (const auto& fi : file_infos) {
        if (progress) {
            progress("Writing " + fi.file_name, current, num_files);
        }
        
        if (!fi.source_path.empty()) {
            std::ifstream in(fi.source_path, std::ios::binary);
            if (!in) throw std::runtime_error("Failed to reopen source file: " + fi.source_path);
            constexpr size_t io_chunk = 1024 * 1024;
            uint64_t remaining = fi.file_size;
            std::vector<char> buffer(io_chunk);
            while (remaining > 0) {
                const size_t amount = static_cast<size_t>(std::min<uint64_t>(remaining, buffer.size()));
                in.read(buffer.data(), static_cast<std::streamsize>(amount));
                if (in.gcount() != static_cast<std::streamsize>(amount)) throw std::runtime_error("Source file changed or could not be read: " + fi.source_path);
                out.write(buffer.data(), static_cast<std::streamsize>(amount));
                if (!out) throw std::runtime_error("Failed to write CPK data");
                remaining -= amount;
            }
        } else {
            out.write(reinterpret_cast<const char*>(fi.data.data()), static_cast<std::streamsize>(fi.data.size()));
        }
        
        // Pad to alignment
        size_t padding = 0;
        if (fi.data.size() % align_ != 0) {
            padding = align_ - (fi.data.size() % align_);
        }
        std::vector<uint8_t> pad(padding, 0);
        out.write(reinterpret_cast<const char*>(pad.data()), pad.size());
        
        current++;
    }

    // Write minimal ETOC chunk (2 cols, N+1 rows)
    utf::Table etoc_table;
    etoc_table.name = "CpkEtocInfo";
    etoc_table.columns = {
        {"UpdateDateTime", utf::TypeId::ULLong, utf::StorageFlag::Data, uint64_t(0)},
        {"LocalDir", utf::TypeId::String, utf::StorageFlag::PerRow, std::string("")}
    };
    for (size_t i = 0; i < file_infos.size(); ++i) {
        utf::Row er;
        er["UpdateDateTime"] = uint64_t(569143605520244480ULL);
        etoc_table.rows.push_back(std::move(er));
    }
    {
        utf::Row term;
        term["UpdateDateTime"] = uint64_t(0);
        etoc_table.rows.push_back(std::move(term));
    }
    auto etoc_utf_data = etoc_table.build();
    std::vector<uint8_t> etoc_chunk(16 + etoc_utf_data.size(), 0);
    std::memcpy(etoc_chunk.data(), "ETOC", 4);
    write_le32(etoc_chunk.data() + 4, 0xFF);
    write_le32(etoc_chunk.data() + 8, static_cast<uint32_t>(etoc_utf_data.size()));
    write_le32(etoc_chunk.data() + 12, 0);
    std::memcpy(etoc_chunk.data() + 16, etoc_utf_data.data(), etoc_utf_data.size());
    out.write(reinterpret_cast<const char*>(etoc_chunk.data()), etoc_chunk.size());
    
    if (progress) {
        progress("Done", num_files, num_files);
    }
}

} // namespace cpk
