#include "prebuild.h"

#include "pipeline_list.h"
#include "pipelines.h"

#include <string>
#include <sys/stat.h>

void HeatPrebuild(const char *own, const char *shipped, void (^step)(uint32_t, uint32_t)) {
    @autoreleasepool {
        gpu::PipelineCache::Shared().Build(MTLCreateSystemDefaultDevice(), own, shipped ? shipped : "",
                                           [step](uint32_t done, uint32_t all) { step(done, all); });
    }
}

void HeatCancelPrebuild(bool on) { gpu::PipelineCache::Shared().Cancel(on); }

uint32_t HeatCountPipelines(const char *path) {
    static std::string last;
    static uint64_t bytes;
    static uint32_t count;
    struct stat status;
    if (stat(path, &status)) return 0;
    if (last != path || bytes != uint64_t(status.st_size)) {
        gpu::PipelineList list;
        list.Read(path, HEAT_TRANSLATOR);
        last = path, bytes = uint64_t(status.st_size), count = uint32_t(list.size());
    }
    return count;
}
