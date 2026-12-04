#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct Job {
    std::atomic<bool> done{false};
    bool ok = false; // read only after done
    std::string out;
};

// Fork/exec argv (no shell); captures stdout into out (stderr discarded), returns exit code or -1.
int run_cmd(std::vector<std::string> argv, std::string &out);

template <class F> std::shared_ptr<Job> in_background(F work) {
    auto job = std::make_shared<Job>();
    std::thread([job, work = std::move(work)] {
        work(*job);
        job->done.store(true, std::memory_order_release);
    }).detach();
    return job;
}
