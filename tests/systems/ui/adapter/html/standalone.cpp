#include <html/standalone.h>
#include <html/html_host.h>
#include <html/dynamic_bridge.h>
#include <host/single_process.h>
#include <concurrency/thread_pool.h>
#include <cstdlib>

namespace Corona::Html {

std::optional<int> initialize_for_process(int argc, char* argv[]) {
    if (!Host::enforce_single_process()) return EXIT_FAILURE;
    configure_script_executor([](void (*task)()) {
        return Concurrency::ThreadPool::instance().submit_void(Concurrency::TaskClass::Background, [task] { task(); });
    });
    return prepare_browser_for_host(argc, argv);
}

}  // namespace Corona::Html
