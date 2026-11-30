#include "common/archive.hpp"
#include <miniz.h>
#include <algorithm>
#include <cctype>
#include <cstring>

namespace spatia {

bool isZip(const std::vector<uint8_t>& b) { return b.size() >= 4 && b[0] == 'P' && b[1] == 'K' && b[2] == 3 && b[3] == 4; }

std::string cleanPath(const std::string& in) {
    std::string p = in;
    std::replace(p.begin(), p.end(), '\\', '/');
    if (p.empty() || p[0] == '/' || (p.size() > 1 && p[1] == ':')) return "";
    std::vector<std::string> parts;
    size_t a = 0;
    while (a <= p.size()) {
        size_t b = p.find('/', a);
        if (b == std::string::npos) b = p.size();
        const std::string s = p.substr(a, b - a);
        if (s == "..") return "";
        if (!s.empty() && s != ".") parts.push_back(s);
        a = b + 1;
    }
    std::string out;
    for (const std::string& s : parts) out += (out.empty() ? "" : "/") + s;
    return out;
}

bool readZip(const std::vector<uint8_t>& bytes, Files& out, std::string& error, size_t maxTotal, size_t maxFiles) {
    out.clear();
    mz_zip_archive z{};
    if (!mz_zip_reader_init_mem(&z, bytes.data(), bytes.size(), 0)) return error = "not a zip archive", false;
    struct Close {
        mz_zip_archive* z;
        ~Close() { mz_zip_reader_end(z); }
    } closer{&z};
    const mz_uint n = mz_zip_reader_get_num_files(&z);
    if (n > maxFiles) return error = "too many files in the archive", false;
    size_t total = 0;
    for (mz_uint i = 0; i < n; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st)) return error = "a broken archive", false;
        if (st.m_is_directory) continue;
        const std::string name = cleanPath(st.m_filename);
        if (name.empty()) return error = std::string("a path out of the archive: ") + st.m_filename, false;
        if (st.m_uncomp_size > maxTotal || (total += size_t(st.m_uncomp_size)) > maxTotal) return error = "the archive unpacks too big", false;
        std::vector<uint8_t> data(size_t(st.m_uncomp_size));
        if (!data.empty() && !mz_zip_reader_extract_to_mem(&z, i, data.data(), data.size(), 0))
            return error = "can't unpack " + name + " (broken, or packed in a way not known)", false;
        out[name] = std::move(data);
    }
    return true;
}

std::vector<uint8_t> writeZip(const Files& files) {
    mz_zip_archive z{};
    std::vector<uint8_t> out;
    if (!mz_zip_writer_init_heap(&z, 0, 1 << 20)) return out;
    for (const auto& [name, data] : files) {
        std::string lower = name;
        for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
        const bool packed = lower.ends_with(".png") || lower.ends_with(".jpg") || lower.ends_with(".jpeg") || lower.ends_with(".glb");
        mz_zip_writer_add_mem(&z, name.c_str(), data.data(), data.size(), packed ? MZ_NO_COMPRESSION : MZ_DEFAULT_COMPRESSION);
    }
    void* buf = nullptr;
    size_t size = 0;
    if (mz_zip_writer_finalize_heap_archive(&z, &buf, &size)) {
        out.assign(static_cast<uint8_t*>(buf), static_cast<uint8_t*>(buf) + size);
        mz_free(buf);   // (the archive is handed over by finalizing: ours to free)
    }
    mz_zip_writer_end(&z);
    return out;
}

const std::vector<uint8_t>* findIn(const Files& files, const std::string& wanted) {
    if (wanted.empty()) return nullptr;
    const std::string w = cleanPath(wanted);
    if (auto it = files.find(w); it != files.end()) return &it->second;
    std::string base = wanted;
    std::replace(base.begin(), base.end(), '\\', '/');
    base = base.substr(base.find_last_of('/') == std::string::npos ? 0 : base.find_last_of('/') + 1);
    auto low = [](std::string s) {
        for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    const std::string lb = low(base);
    for (const auto& [name, data] : files) {
        const std::string nb = name.substr(name.find_last_of('/') == std::string::npos ? 0 : name.find_last_of('/') + 1);
        if (low(nb) == lb) return &data;
    }
    return nullptr;
}

} // namespace spatia
