#include "sre/d3d12x_software.hpp"

#include <mutex>
#include <utility>

namespace sre {

namespace {

// The software device is process-wide and may be reached from the title's
// threads once execution advances; guard its state.
std::mutex g_device_mutex;

} // namespace

D3D12XSoftwareDevice& D3D12XSoftwareDevice::instance() {
    static D3D12XSoftwareDevice device;
    return device;
}

void D3D12XSoftwareDevice::bind(CpuBackend* backend) {
    std::lock_guard<std::mutex> lock(g_device_mutex);
    backend_ = backend;
}

void D3D12XSoftwareDevice::unbind() {
    std::lock_guard<std::mutex> lock(g_device_mutex);
    backend_ = nullptr;
    buffer_ = CommandBuffer{};
}

std::uint64_t D3D12XSoftwareDevice::create_handle() {
    std::lock_guard<std::mutex> lock(g_device_mutex);
    return next_handle_++;
}

Result D3D12XSoftwareDevice::record(const Command& command) {
    std::lock_guard<std::mutex> lock(g_device_mutex);
    buffer_.commands.push_back(command);
    return Result::ok_result("recorded");
}

void D3D12XSoftwareDevice::reset() {
    std::lock_guard<std::mutex> lock(g_device_mutex);
    buffer_.commands.clear();
}

Result D3D12XSoftwareDevice::execute_command_list() {
    std::lock_guard<std::mutex> lock(g_device_mutex);
    if (!backend_) {
        return Result::fail(
            "D3D12X software device: no CPU backend bound");
    }
    CommandBuffer to_run = std::move(buffer_);
    buffer_ = CommandBuffer{};
    const Result result = backend_->execute_command_buffer(to_run);
    ++executed_lists_;
    return result;
}

} // namespace sre
