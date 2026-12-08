#pragma once
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <unistd.h>
inline void perf_command(const char* command) {
    const char* out=std::getenv("LLCPP_PERF_COMMAND_FD");
    const char* ack=std::getenv("LLCPP_PERF_ACK_FD");
    if (!out || !ack) throw std::runtime_error("missing perf control pipes");
    const auto n=std::strlen(command);
    if (::write(std::atoi(out),command,n)!=static_cast<ssize_t>(n))
        throw std::runtime_error("perf control write failed");
    char response[16]{};
    ssize_t count;
    do {count=::read(std::atoi(ack),response,sizeof(response));} while(count<0 && errno==EINTR);
    if (count<4 || std::memcmp(response,"ack\n",4)) throw std::runtime_error("perf acknowledgement failed");
}
