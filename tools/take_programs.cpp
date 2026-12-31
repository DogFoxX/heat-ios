// take_programs <folder> <pkg>...
//
// Takes the game's programs (what tools/translate.py translates) out of its packages, a later one's
// over an earlier one's. Prints the version they are of.
#include "../src/runtime/content/package.h"
#include "../src/runtime/host/host.h"

#include <cstdio>
#include <filesystem>
#include <map>

int main(int argc, char **argv) {
    std::string version;
    std::vector<std::unique_ptr<content::Package>> packages;
    std::map<std::string, std::pair<const content::Package *, content::Package::Entry>> programs;
    for (int i = 2; i < argc; i++) {
        std::string why;
        auto package = content::Package::Open(argv[i], &why);
        if (!package || !package->OpenImage(&why)) return printf("%s: %s\n", argv[i], why.c_str()), 1;
        for (const auto &[name, entry] : package->files())
            if (name == "eboot.bin" || (name.ends_with(".prx") && name.find('/') == name.npos) || name.starts_with("sce_module/"))
                if (!entry.folder) programs[name] = {package.get(), entry};
        version = package->version();
        packages.push_back(std::move(package));
    }
    if (programs.empty()) return printf("take_programs <folder> <pkg>...\n"), 2;
    std::filesystem::create_directories(std::string(argv[1]) + "/sce_module");
    for (const auto &[name, place] : programs) {
        std::vector<uint8_t> bytes(place.second.bytes);
        const auto file = host::File::Open(std::string(argv[1]) + "/" + name, host::File::kCreate);
        if (!file || place.first->Read(place.second, 0, bytes.data(), bytes.size()) != bytes.size() || !file->SetSize(int64_t(bytes.size())) ||
            file->WriteAt(0, bytes.data(), bytes.size()) != int64_t(bytes.size()))
            return printf("%s can't be copied\n", name.c_str()), 1;
    }
    printf("%s\n", version.c_str());
}
