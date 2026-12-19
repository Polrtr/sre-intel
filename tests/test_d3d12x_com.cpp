#include "sre/cpu_backend.hpp"
#include "sre/cpu_device.hpp"
#include "sre/d3d12x_com.hpp"
#include "sre/d3d12x_software.hpp"
#include "sre/larp_hle.hpp"

// Tests for the COM interfaces (real SDK vtables) over the software device:
// lifecycle (AddRef/Release/QueryInterface), command ordering and execution
// on the CPU backend, descriptor heaps and root signatures.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include <cstring>
#include <iostream>
#include <vector>

using namespace sre;

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

// Owns a CPU backend bound to the software D3D12.X device for the duration
// of a test.
struct BackendFixture {
    Config config;
    CpuDevice device;
    Framebuffer fb;
    CpuBackend backend;

    BackendFixture() : fb(64, 64), backend(device, fb, config) {
        config.cpu_only = true;
        config.width = 64;
        config.height = 64;
        config.memory_budget_bytes = 64ull * 1024 * 1024;
        device.init(true, config);
        backend.init();
        D3D12XSoftwareDevice::instance().bind(&backend);
    }
    ~BackendFixture() { D3D12XSoftwareDevice::instance().unbind(); }
};

void test_com_lifecycle() {
    D3D12XSoftwareDevice& dev = D3D12XSoftwareDevice::instance();

    ID3D12CommandAllocator* a = create_command_allocator(dev);
    expect(a != nullptr, "allocator created");
    if (!a) return;

    void* unk = nullptr;
    expect(a->lpVtbl->QueryInterface(a, IID_IUnknown, &unk) == S_OK,
           "QI(IUnknown) returns S_OK");
    expect(unk == a, "QI(IUnknown) returns the same object");
    // QI took a reference: refcount is now 2.
    expect(a->lpVtbl->Release(a) == 1, "release of the QI reference");

    void* other = nullptr;
    expect(a->lpVtbl->QueryInterface(a, IID_ID3D12Device, &other) ==
               E_NOINTERFACE,
           "QI(unsupported IID) returns E_NOINTERFACE (not S_OK)");
    expect(other == nullptr, "QI failure leaves out pointer null");

    expect(a->lpVtbl->AddRef(a) == 2, "AddRef increments");
    expect(a->lpVtbl->Release(a) == 1, "Release decrements");
    expect(a->lpVtbl->Release(a) == 0, "Release to zero destroys");
}

void test_unimplemented_returns_notimpl() {
    D3D12XSoftwareDevice& dev = D3D12XSoftwareDevice::instance();
    ID3D12CommandQueue* q = create_command_queue(dev);
    expect(q != nullptr, "queue created");
    if (!q) return;

    // GetDevice is not implemented in this phase: it must return E_NOTIMPL,
    // never S_OK.
    void* device = nullptr;
    expect(q->lpVtbl->GetDevice(q, IID_ID3D12Device, &device) == E_NOTIMPL,
           "unimplemented GetDevice returns E_NOTIMPL");

    // GetDesc IS implemented and returns a real description (x64 aggregate
    // return: hidden result pointer).
    D3D12_COMMAND_QUEUE_DESC desc{};
    expect(q->lpVtbl->GetDesc(q, &desc) == &desc, "GetDesc fills the desc");
    expect(desc.Type == D3D12_COMMAND_LIST_TYPE_DIRECT,
           "GetDesc reports DIRECT queue");
    expect(q->lpVtbl->Release(q) == 0, "queue released");
}

void test_descriptor_heap() {
    D3D12XSoftwareDevice& dev = D3D12XSoftwareDevice::instance();

    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    desc.NumDescriptors = 4;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12DescriptorHeap* h = create_descriptor_heap(dev, desc);
    expect(h != nullptr, "descriptor heap created");
    if (!h) return;

    D3D12_DESCRIPTOR_HEAP_DESC got{};
    h->lpVtbl->GetDesc(h, &got);
    expect(got.NumDescriptors == 4, "heap desc NumDescriptors matches");
    expect(got.Type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
           "heap desc type matches");

    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    h->lpVtbl->GetCPUDescriptorHandleForHeapStart(h, &cpu);
    expect(cpu.ptr != 0, "CPU descriptor handle is non-null");

    expect(h->lpVtbl->Release(h) == 0, "heap released");
}

void test_root_signature() {
    D3D12XSoftwareDevice& dev = D3D12XSoftwareDevice::instance();

    // Invalid blob (wrong magic) is rejected, not accepted.
    const std::uint32_t bad = 0x12345678u;
    expect(create_root_signature(dev, &bad, sizeof(bad)) == nullptr,
           "root signature with invalid magic is rejected");

    // A blob starting with "RTS0" is accepted.
    const std::uint32_t good = 0x30535452u;
    ID3D12RootSignature* rs =
        create_root_signature(dev, &good, sizeof(good));
    expect(rs != nullptr, "root signature with RTS0 magic is accepted");
    if (rs) {
        void* unk = nullptr;
        expect(rs->lpVtbl->QueryInterface(rs, IID_IUnknown, &unk) == S_OK,
               "root signature QI(IUnknown)");
        (void)rs->lpVtbl->Release(rs); // QI reference
        expect(rs->lpVtbl->Release(rs) == 0, "root signature released");
    }
}

void test_command_ordering_and_execution() {
    Config config;
    config.cpu_only = true;
    config.width = 64;
    config.height = 64;
    config.memory_budget_bytes = 16ull * 1024 * 1024;

    CpuDevice device;
    device.init(true, config);
    Framebuffer fb(64, 64);
    CpuBackend backend(device, fb, config);
    backend.init();

    D3D12XSoftwareDevice& dev = D3D12XSoftwareDevice::instance();
    dev.bind(&backend);

    ID3D12CommandAllocator* alloc = create_command_allocator(dev);
    ID3D12GraphicsCommandList* list = create_graphics_command_list(dev, alloc);
    ID3D12CommandQueue* queue = create_command_queue(dev);
    expect(alloc && list && queue, "COM objects created");
    if (!(alloc && list && queue)) return;

    // Vertex buffer: red triangle.
    const CpuVertex verts[3] = {
        {{4, 4, 0.5f}, {1, 0, 0, 1}, {0, 0}},
        {{60, 4, 0.5f}, {1, 0, 0, 1}, {1, 0}},
        {{4, 60, 0.5f}, {1, 0, 0, 1}, {0, 1}},
    };
    const Handle vb = backend.create_buffer(sizeof(verts));
    backend.upload_buffer(vb, 0, reinterpret_cast<const std::uint8_t*>(verts),
                          sizeof(verts));
    D3D12_VERTEX_BUFFER_VIEW view{};
    view.BufferLocation = vb;
    view.SizeInBytes = sizeof(verts);
    view.StrideInBytes = sizeof(CpuVertex);

    // ---- Order test A: clear (blue) THEN draw (red) => red wins ----
    expect(list->lpVtbl->Reset(list, alloc, nullptr) == S_OK, "list reset");
    const FLOAT blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    D3D12_CPU_DESCRIPTOR_HANDLE no_view{};
    list->lpVtbl->ClearRenderTargetView(list, no_view, blue, 0, nullptr);
    list->lpVtbl->IASetPrimitiveTopology(
        list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->lpVtbl->IASetVertexBuffers(list, 0, 1, &view);
    list->lpVtbl->DrawInstanced(list, 3, 1, 0, 0);
    expect(list->lpVtbl->Close(list) == S_OK, "list closed");
    ID3D12CommandList* lists[] = {reinterpret_cast<ID3D12CommandList*>(list)};
    queue->lpVtbl->ExecuteCommandLists(queue, 1, lists);

    Color c{};
    fb.read_pixel(10, 10, c);
    expect(c.r == 255 && c.g == 0 && c.b == 0,
           "draw recorded after clear is applied last (red triangle)");

    // ---- Order test B: draw THEN clear (blue) => blue wins ----
    expect(list->lpVtbl->Reset(list, alloc, nullptr) == S_OK, "list reset 2");
    list->lpVtbl->IASetPrimitiveTopology(
        list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->lpVtbl->IASetVertexBuffers(list, 0, 1, &view);
    list->lpVtbl->DrawInstanced(list, 3, 1, 0, 0);
    list->lpVtbl->ClearRenderTargetView(list, no_view, blue, 0, nullptr);
    list->lpVtbl->Close(list);
    queue->lpVtbl->ExecuteCommandLists(queue, 1, lists);

    fb.read_pixel(10, 10, c);
    expect(c.r == 0 && c.g == 0 && c.b == 255,
           "clear recorded after draw is applied last (blue) -- order kept");

    // ---- Release order: list holds a reference to the allocator ----
    expect(queue->lpVtbl->Release(queue) == 0, "queue released");
    expect(list->lpVtbl->Release(list) == 0, "list released");
    expect(alloc->lpVtbl->Release(alloc) == 0, "allocator released");
    dev.unbind();
}

void test_device_lifecycle() {
    D3D12XSoftwareDevice& sw = D3D12XSoftwareDevice::instance();
    ID3D12Device* dev = create_device(sw);
    expect(dev != nullptr, "device created");
    if (!dev) return;

    void* unk = nullptr;
    expect(dev->lpVtbl->QueryInterface(dev, IID_IUnknown, &unk) == S_OK,
           "device QI(IUnknown) returns S_OK");
    expect(dev->lpVtbl->GetDeviceRemovedReason(dev) == S_OK,
           "device removed reason is S_OK in software");
    expect(dev->lpVtbl->Release(dev) == 1, "release of QI reference");
    expect(dev->lpVtbl->Release(dev) == 0, "device released");
}

void test_resource_buffer() {
    BackendFixture f;
    ID3D12Device* dev = create_device(D3D12XSoftwareDevice::instance());
    expect(dev != nullptr, "device created (buffer)");
    if (!dev) return;

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 4096;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ID3D12Resource* res = nullptr;
    expect(dev->lpVtbl->CreateCommittedResource(
               dev, &heap, D3D12_HEAP_FLAG_NONE, &desc,
               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_ID3D12Resource,
               reinterpret_cast<void**>(&res)) == S_OK,
           "buffer resource created");
    expect(res != nullptr, "buffer resource pointer returned");
    if (!res) { dev->lpVtbl->Release(dev); return; }

    D3D12_RESOURCE_DESC got{};
    res->lpVtbl->GetDesc(res, &got);
    expect(got.Width == 4096 &&
               got.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER,
           "resource GetDesc matches the requested description");

    void* data = nullptr;
    expect(res->lpVtbl->Map(res, 0, nullptr, &data) == S_OK && data != nullptr,
           "Map succeeds for a buffer");
    if (data) {
        std::memset(data, 0x5A, 4096);
        res->lpVtbl->Unmap(res, 0, nullptr);
    }
    // Data persists in the backend buffer.
    void* data2 = nullptr;
    res->lpVtbl->Map(res, 0, nullptr, &data2);
    expect(data2 && static_cast<const std::uint8_t*>(data2)[123] == 0x5A,
           "written bytes persist after Unmap");
    res->lpVtbl->Unmap(res, 0, nullptr);

    expect(res->lpVtbl->GetGPUVirtualAddress(res) != 0,
           "GPU virtual address is non-zero");

    D3D12_HEAP_PROPERTIES hp{};
    D3D12_HEAP_FLAGS hf{};
    expect(res->lpVtbl->GetHeapProperties(res, &hp, &hf) == S_OK &&
               hp.Type == D3D12_HEAP_TYPE_UPLOAD,
           "GetHeapProperties returns the creation heap");

    expect(res->lpVtbl->Release(res) == 0, "buffer resource released");
    dev->lpVtbl->Release(dev);
}

void test_resource_texture() {
    BackendFixture f;
    ID3D12Device* dev = create_device(D3D12XSoftwareDevice::instance());
    if (!dev) { expect(false, "device created (texture)"); return; }

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 16;
    desc.Height = 16;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    ID3D12Resource* res = nullptr;
    expect(dev->lpVtbl->CreateCommittedResource(
               dev, &heap, D3D12_HEAP_FLAG_NONE, &desc,
               D3D12_RESOURCE_STATE_COMMON, nullptr, IID_ID3D12Resource,
               reinterpret_cast<void**>(&res)) == S_OK,
           "texture resource created");
    if (res) {
        void* data = nullptr;
        // Textures are not CPU-mappable in this software model.
        expect(res->lpVtbl->Map(res, 0, nullptr, &data) == E_INVALIDARG,
               "texture Map returns E_INVALIDARG (not faked)");
        expect(res->lpVtbl->Release(res) == 0, "texture resource released");
    }

    // Unsupported format is rejected, not reinterpreted.
    desc.Format = DXGI_FORMAT_R32G32B32_FLOAT;
    ID3D12Resource* bad = nullptr;
    expect(dev->lpVtbl->CreateCommittedResource(
               dev, &heap, D3D12_HEAP_FLAG_NONE, &desc,
               D3D12_RESOURCE_STATE_COMMON, nullptr, IID_ID3D12Resource,
               reinterpret_cast<void**>(&bad)) == E_INVALIDARG,
           "unsupported texture format rejected with E_INVALIDARG");
    expect(bad == nullptr, "no resource returned for unsupported format");
    dev->lpVtbl->Release(dev);
}

void test_pipeline_state_and_dxil_rejection() {
    BackendFixture f;
    ID3D12Device* dev = create_device(D3D12XSoftwareDevice::instance());
    if (!dev) { expect(false, "device created (pso)"); return; }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    ID3D12PipelineState* pso = nullptr;
    expect(dev->lpVtbl->CreateGraphicsPipelineState(
               dev, &desc, IID_ID3D12PipelineState,
               reinterpret_cast<void**>(&pso)) == S_OK,
           "PSO without shaders created");
    expect(pso != nullptr, "PSO object returned");
    if (pso) expect(pso->lpVtbl->Release(pso) == 0, "PSO released");

    // DXIL/DXBC shader bytecode cannot run on the CPU backend: explicit
    // rejection with E_INVALIDARG and no object.
    const std::uint32_t dxbc = 0x43425844; // "DXBC"
    desc.VS.pShaderBytecode = &dxbc;
    desc.VS.BytecodeLength = sizeof(dxbc);
    ID3D12PipelineState* rejected = nullptr;
    expect(dev->lpVtbl->CreateGraphicsPipelineState(
               dev, &desc, IID_ID3D12PipelineState,
               reinterpret_cast<void**>(&rejected)) == E_INVALIDARG,
           "DXIL PSO rejected with E_INVALIDARG");
    expect(rejected == nullptr, "rejected DXIL PSO returns no object");
    dev->lpVtbl->Release(dev);
}

void test_integration_device_resource_list_cpu() {
    BackendFixture f;
    D3D12XSoftwareDevice& sw = D3D12XSoftwareDevice::instance();
    ID3D12Device* dev = create_device(sw);
    expect(dev != nullptr, "device created (integration)");
    if (!dev) return;

    ID3D12CommandQueue* queue = nullptr;
    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    expect(dev->lpVtbl->CreateCommandQueue(
               dev, nullptr, IID_ID3D12CommandQueue,
               reinterpret_cast<void**>(&queue)) == S_OK,
           "device creates a command queue");
    expect(dev->lpVtbl->CreateCommandAllocator(
               dev, D3D12_COMMAND_LIST_TYPE_DIRECT, IID_ID3D12CommandAllocator,
               reinterpret_cast<void**>(&alloc)) == S_OK,
           "device creates a command allocator");
    expect(dev->lpVtbl->CreateCommandList(
               dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr,
               IID_ID3D12GraphicsCommandList,
               reinterpret_cast<void**>(&list)) == S_OK,
           "device creates a graphics command list");
    if (!(queue && alloc && list)) {
        dev->lpVtbl->Release(dev);
        return;
    }

    // Vertex buffer resource created through the device.
    const CpuVertex verts[3] = {
        {{4, 4, 0.5f}, {1, 0, 0, 1}, {0, 0}},
        {{60, 4, 0.5f}, {1, 0, 0, 1}, {1, 0}},
        {{4, 60, 0.5f}, {1, 0, 0, 1}, {0, 1}},
    };
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = sizeof(verts);
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* vb = nullptr;
    expect(dev->lpVtbl->CreateCommittedResource(
               dev, &heap, D3D12_HEAP_FLAG_NONE, &rd,
               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_ID3D12Resource,
               reinterpret_cast<void**>(&vb)) == S_OK,
           "device creates the vertex resource");

    if (vb) {
        void* mapped = nullptr;
        vb->lpVtbl->Map(vb, 0, nullptr, &mapped);
        expect(mapped != nullptr, "vertex resource maps");
        if (mapped) std::memcpy(mapped, verts, sizeof(verts));
        vb->lpVtbl->Unmap(vb, 0, nullptr);

        expect(list->lpVtbl->Reset(list, alloc, nullptr) == S_OK,
               "list reset (integration)");
        list->lpVtbl->IASetPrimitiveTopology(
            list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        D3D12_VERTEX_BUFFER_VIEW view{};
        view.BufferLocation = vb->lpVtbl->GetGPUVirtualAddress(vb);
        view.SizeInBytes = sizeof(verts);
        view.StrideInBytes = sizeof(CpuVertex);
        list->lpVtbl->IASetVertexBuffers(list, 0, 1, &view);
        list->lpVtbl->DrawInstanced(list, 3, 1, 0, 0);
        list->lpVtbl->Close(list);
        ID3D12CommandList* lists[] = {
            reinterpret_cast<ID3D12CommandList*>(list)};
        queue->lpVtbl->ExecuteCommandLists(queue, 1, lists);

        Color c{};
        f.fb.read_pixel(10, 10, c);
        expect(c.r == 255 && c.g == 0 && c.b == 0,
               "Device->Resource->CommandList->CPU produced the red triangle");

        vb->lpVtbl->Release(vb);
    }
    list->lpVtbl->Release(list);
    alloc->lpVtbl->Release(alloc);
    queue->lpVtbl->Release(queue);
    dev->lpVtbl->Release(dev);
}

void test_d3d12xs_hle_connects_com_device() {
    SoftwareD3D12Device* out = nullptr;
    const std::uint64_t hr = d3d12xs_create_device(nullptr, nullptr, 0, &out);
    expect(hr == 0, "D3D12XboxCreateDevice returns S_OK");
    expect(out != nullptr, "software device returned");
    if (!out || !out->com_device) {
        expect(false, "COM device created by the HLE stub");
        return;
    }
    auto* dev = static_cast<ID3D12Device*>(out->com_device);
    void* unk = nullptr;
    expect(dev->lpVtbl->QueryInterface(dev, IID_IUnknown, &unk) == S_OK,
           "QI(IUnknown) on the HLE-created device");
    dev->lpVtbl->Release(dev); // QI reference
    dev->lpVtbl->Release(dev); // creation reference
}

void test_check_feature_support_enhanced_barriers() {
    ID3D12Device* dev = create_device(D3D12XSoftwareDevice::instance());
    expect(dev != nullptr, "device created (feature support)");
    if (!dev) return;

    // Enhanced Barriers: supported by the software backend (the host GPU in
    // the VODKA log returned 0x887A0004 = unsupported).
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
    expect(dev->lpVtbl->CheckFeatureSupport(
               dev, D3D12_FEATURE_D3D12_OPTIONS12, &options,
               sizeof(options)) == S_OK,
           "CheckFeatureSupport(OPTIONS12) returns S_OK");
    expect(options.EnhancedBarriersSupported == TRUE,
           "Enhanced Barriers reported supported");

    // Unknown feature: E_NOTIMPL, never a fake S_OK.
    expect(dev->lpVtbl->CheckFeatureSupport(
               dev, D3D12_FEATURE_ARCHITECTURE, nullptr, 0) == E_POINTER,
           "CheckFeatureSupport(null data) returns E_POINTER");
    std::uint32_t dummy = 0;
    expect(dev->lpVtbl->CheckFeatureSupport(
               dev, D3D12_FEATURE_ARCHITECTURE, &dummy, sizeof(dummy)) ==
               E_NOTIMPL,
           "CheckFeatureSupport(unknown feature) returns E_NOTIMPL");

    dev->lpVtbl->Release(dev);
}

void test_fence() {
    ID3D12Device* dev = create_device(D3D12XSoftwareDevice::instance());
    expect(dev != nullptr, "device created (fence)");
    if (!dev) return;

    ID3D12Fence* fence = nullptr;
    expect(dev->lpVtbl->CreateFence(dev, 5, D3D12_FENCE_FLAG_NONE,
                                   IID_ID3D12Fence,
                                   reinterpret_cast<void**>(&fence)) == S_OK &&
               fence != nullptr,
           "CreateFence returns an ID3D12Fence");
    if (fence) {
        expect(fence->lpVtbl->GetCompletedValue(fence) == 5,
               "fence starts at the requested value");
        expect(fence->lpVtbl->Signal(fence, 7) == S_OK &&
                   fence->lpVtbl->GetCompletedValue(fence) == 7,
               "Signal advances the fence value");
        expect(fence->lpVtbl->Signal(fence, 3) == S_OK &&
                   fence->lpVtbl->GetCompletedValue(fence) == 7,
               "Signal never lowers the completed value");

        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        expect(fence->lpVtbl->SetEventOnCompletion(fence, 7, event) == S_OK &&
                   WaitForSingleObject(event, 0) == WAIT_OBJECT_0,
               "SetEventOnCompletion signals an already reached value");
        ResetEvent(event);
        expect(fence->lpVtbl->SetEventOnCompletion(fence, 9, event) == S_OK &&
                   WaitForSingleObject(event, 0) == WAIT_TIMEOUT,
               "SetEventOnCompletion waits for a future value");
        expect(fence->lpVtbl->Signal(fence, 9) == S_OK &&
                   WaitForSingleObject(event, 0) == WAIT_OBJECT_0,
               "Signal completes the pending event");
        CloseHandle(event);

        void* unk = nullptr;
        expect(fence->lpVtbl->QueryInterface(fence, IID_IUnknown, &unk) ==
                       S_OK &&
                   unk == fence,
               "fence QI(IUnknown) returns the same object");
        if (unk) fence->lpVtbl->Release(fence); // QI reference
        expect(fence->lpVtbl->AddRef(fence) == 2, "fence AddRef");
        expect(fence->lpVtbl->Release(fence) == 1, "fence Release");
        expect(fence->lpVtbl->Release(fence) == 0, "fence last Release is 0");
    }

    // CreateFence refuses an unrelated interface instead of faking it.
    void* bad = reinterpret_cast<void*>(1);
    expect(dev->lpVtbl->CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE,
                                   IID_ID3D12Resource, &bad) == E_NOINTERFACE &&
               bad == nullptr,
           "CreateFence refuses an unrelated IID");

    // Queue Signal/Wait operate on the CPU fence.
    ID3D12CommandQueue* queue = nullptr;
    expect(dev->lpVtbl->CreateCommandQueue(
               dev, nullptr, IID_ID3D12CommandQueue,
               reinterpret_cast<void**>(&queue)) == S_OK &&
               queue != nullptr,
           "queue created (fence test)");
    ID3D12Fence* fence2 = nullptr;
    if (queue) {
        dev->lpVtbl->CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE,
                                IID_ID3D12Fence,
                                reinterpret_cast<void**>(&fence2));
    }
    if (queue && fence2) {
        expect(queue->lpVtbl->Signal(queue, fence2, 3) == S_OK &&
                   fence2->lpVtbl->GetCompletedValue(fence2) == 3,
               "queue Signal advances the fence");
        expect(queue->lpVtbl->Wait(queue, fence2, 3) == S_OK,
               "queue Wait on a reached value returns immediately");
    }
    if (fence2) fence2->lpVtbl->Release(fence2);
    if (queue) queue->lpVtbl->Release(queue);
    dev->lpVtbl->Release(dev);
}

void test_feature_support_core() {
    ID3D12Device* dev = create_device(D3D12XSoftwareDevice::instance());
    expect(dev != nullptr, "device created (core feature support)");
    if (!dev) return;

    D3D12_FEATURE_DATA_ARCHITECTURE arch{};
    expect(dev->lpVtbl->CheckFeatureSupport(
               dev, D3D12_FEATURE_ARCHITECTURE, &arch, sizeof(arch)) == S_OK,
           "CheckFeatureSupport(ARCHITECTURE) returns S_OK");
    expect(arch.UMA == TRUE, "architecture reports UMA memory");

    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    expect(dev->lpVtbl->CheckFeatureSupport(
               dev, D3D12_FEATURE_D3D12_OPTIONS, &options,
               sizeof(options)) == S_OK,
           "CheckFeatureSupport(OPTIONS) returns S_OK");
    expect(options.ResourceBindingTier == D3D12_RESOURCE_BINDING_TIER_1,
           "resource binding tier is the conservative tier 1");

    D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT va{};
    expect(dev->lpVtbl->CheckFeatureSupport(
               dev, D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT, &va,
               sizeof(va)) == S_OK,
           "CheckFeatureSupport(GPU_VIRTUAL_ADDRESS_SUPPORT) returns S_OK");
    expect(va.MaxGPUVirtualAddressBitsPerResource == 32,
           "GPU virtual address bits are reported");

    dev->lpVtbl->Release(dev);
}

void test_notimpl_caller_tracking() {
    ID3D12CommandQueue* q =
        create_command_queue(D3D12XSoftwareDevice::instance());
    expect(q != nullptr, "queue created (notimpl tracking)");
    if (!q) return;
    const std::size_t before = notimpl_sites_observed();
    for (int i = 0; i < 3; ++i) {
        ID3D12Device* device = nullptr;
        (void)q->lpVtbl->GetDevice(q, IID_ID3D12Device,
                                  reinterpret_cast<void**>(&device));
    }
    expect(notimpl_sites_observed() == before + 1,
           "a repeated E_NOTIMPL call site is recorded exactly once");
    q->lpVtbl->Release(q);
}

} // namespace

int main() {
    test_com_lifecycle();
    test_unimplemented_returns_notimpl();
    test_descriptor_heap();
    test_root_signature();
    test_command_ordering_and_execution();

    test_device_lifecycle();
    test_resource_buffer();
    test_resource_texture();
    test_pipeline_state_and_dxil_rejection();
    test_integration_device_resource_list_cpu();
    test_d3d12xs_hle_connects_com_device();
    test_check_feature_support_enhanced_barriers();
    test_fence();
    test_feature_support_core();
    test_notimpl_caller_tracking();

    if (failures != 0) {
        std::cerr << failures << " d3d12x-com test(s) failed\n";
        return 1;
    }
    std::cout << "All D3D12X COM interface tests passed\n";
    return 0;
}
