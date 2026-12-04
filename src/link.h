// Non-blocking line-delimited IPC socket between panel and scene.
#pragma once

#include <string>
#include <vector>

struct Link {
    int fd = -1;
    std::string buf;
    void send(const std::string &s) const;
    bool poll(std::vector<std::string> &out); // appends complete lines; false on EOF
};
extern Link g_link;
