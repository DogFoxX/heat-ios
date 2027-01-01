#include "profiles.h"

#include "../content/zip.h"
#include "../core/log.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace console {
namespace {

namespace fs = std::filesystem;
using Clock = fs::file_time_type::clock;

constexpr const char *kNew = ".new", *kUnpacked = ".import", *kReplaced = ".replaced", *kDeleted = ".deleted";
constexpr int32_t kFirstUser = 0x10000000;
constexpr uint64_t kMostUnpacked = 1ull << 30; // of all files in a .zip; a profile has about 9 MB

fs::path Path(const std::string &text) { return fs::path(reinterpret_cast<const char8_t *>(text.c_str())); }
std::string Text(const fs::path &path) {
    const std::u8string text = path.generic_u8string();
    return {reinterpret_cast<const char *>(text.c_str()), text.size()};
}

int64_t Now() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
int64_t Changed(const fs::path &file) {
    std::error_code error;
    const auto time = fs::last_write_time(file, error);
    return error ? 0 : Now() - std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - time).count();
}

std::string Low(std::string text) {
    for (char &c : text) c = char(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return text;
}

std::string Read(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
// All of it or nothing.
bool Write(const fs::path &file, const std::string &text) {
    const fs::path fresh = fs::path(file) += ".new";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out << text;
        out.flush();
        if (!out) return false;
    }
    std::error_code error;
    fs::rename(fresh, file, error);
    return !error;
}

bool WriteInfo(const Profile &p) {
    char text[128];
    snprintf(text, sizeof text, "user=%08x\nplayed=%lld %lld\n", unsigned(p.user), (long long)p.last_played, (long long)p.play_seconds);
    return Write(Path(p.folder) / "profile", text);
}

Profile ReadInfo(const fs::path &folder) {
    Profile p;
    p.name = Text(folder.filename()), p.folder = Text(folder);
    std::istringstream lines(Read(folder / "profile"));
    for (std::string line; std::getline(lines, line);) {
        unsigned user;
        long long last, seconds;
        if (sscanf(line.c_str(), "user=%x", &user) == 1 && user < 0x7FFFFFFF) p.user = int32_t(user);
        if (sscanf(line.c_str(), "played=%lld %lld", &last, &seconds) == 2 && last >= 0 && seconds >= 0) p.last_played = last, p.play_seconds = seconds;
    }
    return p;
}

const Profile *Find(const std::vector<Profile> &all, const std::string &name) {
    for (const Profile &p : all)
        if (Low(p.name) == Low(name)) return &p;
    return nullptr;
}

int32_t FreeUser(const std::vector<Profile> &all) {
    int32_t user = kFirstUser;
    while (std::any_of(all.begin(), all.end(), [&](const Profile &p) { return p.user == user; })) user++;
    return user;
}

bool Fail(std::string *why, const char *what, const std::error_code &error = {}) {
    *why = what;
    if (error) HeatLog("profiles", "%s: %s", what, error.message().c_str());
    return false;
}

// Out of the way first, in one step: what is left of it if the app ends now is no profile any more.
bool Remove(const fs::path &root, const fs::path &folder, std::error_code &error) {
    fs::remove_all(root / kDeleted, error);
    fs::rename(folder, root / kDeleted, error);
    if (error) return false;
    std::error_code ignored;
    fs::remove_all(root / kDeleted, ignored);
    return true;
}

} // namespace

std::string NameProblem(const std::string &name) {
    if (name.empty()) return "Enter a name";
    if (name.size() > kProfileName) return "The name is too long";
    for (const char c : name)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return "Use only A-Z, 0-9, - and _";
    return "";
}

void PrepareProfiles(const std::string &root_text) {
    const fs::path root = Path(root_text);
    std::error_code error;
    fs::create_directories(root, error);
    // One was being replaced: the old one goes back if the new one had not taken its place yet.
    std::vector<fs::path> old;
    for (const auto &entry : fs::directory_iterator(root / kReplaced, error)) old.push_back(entry.path());
    bool good = true;
    for (const fs::path &folder : old) {
        if (fs::exists(root / folder.filename(), error)) continue;
        fs::rename(folder, root / folder.filename(), error);
        good &= !error;
        HeatLog("profiles", "%s was being replaced when the app ended: %s", Text(folder.filename()).c_str(), error ? "it could not be put back" : "put back");
    }
    if (good) fs::remove_all(root / kReplaced, error);
    for (const char *name : {kNew, kUnpacked, kDeleted}) fs::remove_all(root / name, error);
}

std::vector<Profile> ListProfiles(const std::string &root) {
    std::vector<Profile> all;
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(Path(root), error))
        if (std::error_code other; entry.is_directory(other) && NameProblem(Text(entry.path().filename())).empty()) all.push_back(ReadInfo(entry.path()));
    std::sort(all.begin(), all.end(), [](const Profile &a, const Profile &b) { return std::pair(Low(a.name), a.name) < std::pair(Low(b.name), b.name); });
    // Each has a number of its own, also if a folder was copied by hand.
    std::set<int32_t> seen;
    for (Profile &p : all) {
        if (p.user >= kFirstUser && seen.insert(p.user).second) continue;
        p.user = FreeUser(all);
        seen.insert(p.user);
        WriteInfo(p);
    }
    return all;
}

Profile ActiveProfile(const std::string &root) {
    const std::vector<Profile> all = ListProfiles(root);
    const Profile *active = Find(all, Read(Path(root) / "active.txt"));
    return active ? *active : all.empty() ? Profile{} : all.front();
}

bool SetActiveProfile(const std::string &root, const std::string &name) { return Write(Path(root) / "active.txt", name); }

bool CreateProfile(const std::string &root_text, const Profile &wanted, const std::string &saves, Profile *made, std::string *why) {
    if (*why = NameProblem(wanted.name); !why->empty()) return false;
    const std::vector<Profile> all = ListProfiles(root_text);
    if (Find(all, wanted.name)) return *why = "A profile with this name exists already", false;
    const fs::path root = Path(root_text), folder = root / wanted.name;
    std::error_code error;
    fs::remove_all(root / kNew, error);
    fs::create_directories(root / kNew, error);
    Profile p = wanted;
    p.folder = Text(root / kNew), p.user = FreeUser(all);
    if (!WriteInfo(p)) return Fail(why, "The profile couldn't be saved");
    fs::rename(root / kNew, folder, error);
    if (error) return Fail(why, "The profile couldn't be saved", error);
    p.folder = Text(folder);
    if (!saves.empty() && fs::exists(Path(saves), error)) {
        fs::rename(Path(saves), folder / "saves", error); // the saves stay where they are until this very step
        if (error) {
            std::error_code ignored;
            fs::remove_all(folder, ignored);
            return Fail(why, "Your save couldn't be moved into the profile", error);
        }
    }
    *made = p;
    return true;
}

bool DeleteProfile(const std::string &root, const std::string &name, std::string *why) {
    const std::vector<Profile> all = ListProfiles(root);
    const Profile *const p = Find(all, name);
    std::error_code error;
    if (!p) return Fail(why, "The profile isn't there any more");
    return Remove(Path(root), Path(p->folder), error) || Fail(why, "The profile couldn't be deleted", error);
}

bool AddPlayTime(const std::string &folder, int64_t seconds) {
    std::error_code error;
    if (!fs::is_directory(Path(folder), error)) return false;
    Profile p = ReadInfo(Path(folder));
    p.last_played = Now(), p.play_seconds += seconds;
    return WriteInfo(p);
}

// --- .zip ---------------------------------------------------------------------------------------

bool ExportProfiles(const std::vector<Profile> &which, const std::string &zip, std::string *why) {
    std::vector<content::ZipFile> files;
    for (const Profile &p : which) {
        std::error_code error;
        const fs::path folder = Path(p.folder);
        for (fs::recursive_directory_iterator at(folder, error), end; !error && at != end; at.increment(error))
            if (std::error_code other; at->is_regular_file(other))
                files.push_back({p.name + "/" + Text(at->path().lexically_relative(folder)), Text(at->path()), Changed(at->path())});
        if (error) return Fail(why, "A profile can't be read", error);
    }
    std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) { return a.path < b.path; });
    return content::WriteZip(zip, files, why);
}

// A profile is a folder with the file "profile" in it, wherever it is in the .zip.
std::vector<Profile> UnpackProfiles(const std::string &root_text, const std::string &zip_path, std::string *why) {
    const fs::path root = Path(root_text), into = root / kUnpacked;
    std::error_code error;
    fs::remove_all(into, error);
    const auto zip = content::Zip::Open(zip_path, why);
    if (!zip) return *why = "The file can't be used: " + *why, std::vector<Profile>{};
    std::map<std::string, std::string> folders; // in the .zip, with a slash at the end -> name
    std::set<std::string> names;
    for (const auto &e : zip->entries()) {
        if (e.name() != "profile" || e.path.size() < 9) continue;
        const std::string folder = e.path.substr(0, e.path.size() - 7), name = folder.substr(folder.rfind('/', folder.size() - 2) + 1);
        const std::string plain = name.substr(0, name.size() - 1);
        if (NameProblem(plain).empty() && names.insert(Low(plain)).second) folders[folder] = plain;
    }
    if (folders.empty()) return *why = "There are no profiles of Heat in it", std::vector<Profile>{};
    uint64_t bytes = 0;
    std::vector<Profile> all;
    for (const auto &[folder, name] : folders) {
        for (const auto &e : zip->entries()) {
            if (!e.path.starts_with(folder)) continue;
            const std::string place = e.path.substr(folder.size());
            std::istringstream parts(place);
            bool safe = !place.empty() && place.find(':') == std::string::npos && place.find('\0') == std::string::npos;
            for (std::string part; std::getline(parts, part, '/');) safe &= !part.empty() && part != "." && part != "..";
            bytes += e.bytes;
            const fs::path to = into / name / Path(place);
            if (safe) fs::create_directories(to.parent_path(), error);
            std::string problem = safe ? "" : "it is damaged";
            if (safe && bytes > kMostUnpacked) problem = "it is too large";
            if (!problem.empty() || !zip->Extract(e, Text(to), &problem)) {
                fs::remove_all(into, error);
                *why = name + " can't be unpacked: " + problem;
                return {};
            }
            if (e.changed) fs::last_write_time(to, Clock::now() + std::chrono::seconds(e.changed - Now()), error);
        }
        all.push_back(ReadInfo(into / name));
    }
    return all;
}

bool TakeProfile(const std::string &root_text, const Profile &unpacked, bool replace, Profile *taken, std::string *why) {
    const fs::path root = Path(root_text);
    const std::vector<Profile> all = ListProfiles(root_text);
    const Profile *const there = Find(all, unpacked.name);
    std::error_code error;
    Profile p = unpacked;
    if (there && replace) {
        p.name = there->name, p.user = there->user; // the one it was, with another content
    } else {
        for (int n = 2; Find(all, p.name); n++) {
            const std::string number = std::to_string(n);
            p.name = unpacked.name.substr(0, kProfileName - number.size() - 1) + "-" + number;
        }
        if (p.user < kFirstUser || std::any_of(all.begin(), all.end(), [&](const Profile &q) { return q.user == p.user; })) p.user = FreeUser(all);
    }
    if (!WriteInfo(p)) return Fail(why, "It couldn't be saved");
    const fs::path folder = root / p.name;
    if (there && replace) {
        fs::remove_all(root / kReplaced, error);
        fs::create_directories(root / kReplaced, error);
        fs::rename(folder, root / kReplaced / p.name, error);
        if (error) return Fail(why, "The profile that is there couldn't be replaced", error);
    }
    fs::rename(Path(unpacked.folder), folder, error);
    if (error) {
        std::error_code other;
        if (there && replace) fs::rename(root / kReplaced / p.name, folder, other);
        return Fail(why, "It couldn't be saved", error);
    }
    fs::remove_all(root / kReplaced, error);
    p.folder = Text(folder);
    *taken = p;
    return true;
}

void DropUnpacked(const std::string &root) {
    std::error_code error;
    fs::remove_all(Path(root) / kUnpacked, error);
}

} // namespace console
