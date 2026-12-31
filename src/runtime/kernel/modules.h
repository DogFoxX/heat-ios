// The game's modules (its executable and .prx files), all of them in the image from the start.
#pragma once
#include "game.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace kernel {

class Modules {
  public:
    static Modules &Get();

    // The image is at this address.
    void Begin(uint64_t image) { image_ = image, started_.assign(started_.size(), false); } // none runs yet
    uint64_t At(uint64_t place) const { return image_ + place; }

    // The number of a module by its file's name, with or without folder and ending; -1 if there is none.
    int32_t Find(const std::string &file) const;
    int32_t Holding(uint64_t address) const;
    // Runs what the module does when it is loaded, the first time. On a guest thread.
    void Start(int32_t number);
    // The address of a function by name or ID: in one module, or with number 0 anywhere. 0 if not there.
    uint64_t Symbol(int32_t number, const char *name) const;

    static std::string Id(const char *name);

  private:
    uint64_t image_ = 0;
    std::mutex lock_;
    std::vector<bool> started_ = std::vector<bool>(game.modules.size());
};

} // namespace kernel
