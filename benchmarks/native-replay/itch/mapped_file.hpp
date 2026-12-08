#pragma once

#include <cerrno>
#include <cstddef>
#include <fcntl.h>
#include <span>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace itch::fast {

// 只有离线输入端依赖 Linux 文件映射。视图借用映射，使用期间数据文件必须保持原样。
class MappedFile {
    void* address_;
    std::size_t size_;

public:
    explicit MappedFile(const char* path) {
        const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) throw std::system_error(errno, std::generic_category(), "open ITCH");
        struct stat info{};
        if (::fstat(fd, &info) == -1) {
            const int err = errno;
            ::close(fd);
            throw std::system_error(err, std::generic_category(), "fstat ITCH");
        }
        if (!S_ISREG(info.st_mode) || info.st_size <= 0) {
            ::close(fd);
            throw std::invalid_argument("expected a nonempty regular ITCH file");
        }
        size_ = static_cast<std::size_t>(info.st_size);
        address_ = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
        const int err = errno;
        ::close(fd);
        if (address_ == MAP_FAILED) throw std::system_error(err, std::generic_category(), "mmap ITCH");
    }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    ~MappedFile() { ::munmap(address_, size_); }

    std::span<const std::byte> bytes() const noexcept {
        return {static_cast<const std::byte*>(address_), size_};
    }
};

} // namespace itch::fast
