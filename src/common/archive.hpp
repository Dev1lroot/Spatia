#pragma once
// Zip archives: what .avatar and .world files are (any zip tool can open and make them; spatia-pack makes them and
// checks them). They come from other players as often as from disk: read with limits (how many files, how big all
// told, names only within the archive: no absolute paths, no ".."), never trusted.
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace spatia {

using Files = std::map<std::string, std::vector<uint8_t>>;   // a path within the archive ("textures/body.png") -> its bytes

bool isZip(const std::vector<uint8_t>& bytes);
bool readZip(const std::vector<uint8_t>& bytes, Files& out, std::string& error, size_t maxTotal = 256u << 20, size_t maxFiles = 2048);
std::vector<uint8_t> writeZip(const Files& files);   // (deflated; pictures, already packed, stored as they are)
// a file by its path, else (a model naming its textures as it was made: "C:\\Art\\body.png") by its name alone,
// ignoring case; null if none
const std::vector<uint8_t>* findIn(const Files& files, const std::string& wanted);
std::string cleanPath(const std::string& path);   // "a/./b\\c" -> "a/b/c"; "" if it climbs out ("..", "/", "C:")

} // namespace spatia
