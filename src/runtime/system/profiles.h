// Who plays: profiles, as the PS4's users are. Each has a folder of its own with its saves, its settings
// and what it has played (docs/SAVES.md):
//
//   <root>/active.txt           the name of the one that plays
//   <root>/<name>/profile       "user=10000000", "played=<seconds since 1970> <seconds in all>"
//   <root>/<name>/settings.json the launcher's
//   <root>/<name>/saves/...     what the game writes (saves.cpp)
//
// The folder's name is the profile's. Folders with a point in front are only there while something is
// done; PrepareProfiles() ends or takes back what was cut short, so that no save is lost by it.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace console {

inline constexpr size_t kProfileName = 16; // letters at most, as on a PS4

struct Profile {
    std::string name, folder = {};
    int32_t user = 0;                          // the number the game knows it by
    int64_t last_played = 0, play_seconds = 0; // seconds since 1970, 0: never; and in all
    std::string saves() const { return folder + "/saves"; }
};

// What is wrong with a name, or empty. Letters A-Z, digits, - and _.
std::string NameProblem(const std::string &name);

void PrepareProfiles(const std::string &root);              // before anything else
std::vector<Profile> ListProfiles(const std::string &root); // by name
Profile ActiveProfile(const std::string &root);             // the first if none was chosen; without a name if there is none
bool SetActiveProfile(const std::string &root, const std::string &name);

// The new one takes the saves in the folder `saves`, if there are any: they are moved.
bool CreateProfile(const std::string &root, const Profile &wanted, const std::string &saves, Profile *made, std::string *why);
bool DeleteProfile(const std::string &root, const std::string &name, std::string *why);
// It was played just now, for so many seconds more.
bool AddPlayTime(const std::string &folder, int64_t seconds);

bool ExportProfiles(const std::vector<Profile> &which, const std::string &zip, std::string *why);
// Unpacks those in a .zip beside the others. Then each can be taken, and what is left is dropped.
std::vector<Profile> UnpackProfiles(const std::string &root, const std::string &zip, std::string *why);
// `replace`: in place of the one with its name; otherwise it gets a name that is free.
bool TakeProfile(const std::string &root, const Profile &unpacked, bool replace, Profile *taken, std::string *why);
void DropUnpacked(const std::string &root);

} // namespace console
