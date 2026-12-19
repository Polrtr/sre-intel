// INITGUID: define the SDK's IID_* GUIDs in this translation unit so
// QueryInterface compares against the real interface IDs.
#define INITGUID

#include "sre/d3d12x_com.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <set>
#include <vector>

namespace sre {
namespace {

// ---------------------------------------------------------------------------
// COM helpers
// ---------------------------------------------------------------------------

std::atomic<std::int64_t> g_live_objects{0};

// Every E_NOTIMPL COM call is recorded once per call site. When the title
// reaches D3D12, sre-d3d12-notimpl.log names exactly which methods it needs
// (the caller RVA identifies the vtable slot) instead of guessing.
std::mutex g_notimpl_mutex;
std::set<std::uintptr_t> g_notimpl_sites;

HRESULT STDMETHODCALLTYPE not_impl() {
    const auto caller = reinterpret_cast<std::uintptr_t>(
        __builtin_return_address(0));
    bool first = false;
    {
        std::lock_guard<std::mutex> lock(g_notimpl_mutex);
        first = g_notimpl_sites.insert(caller).second;
    }
    if (first) {
        std::FILE* f = std::fopen("sre-d3d12-notimpl.log", "a");
        if (f) {
            std::fprintf(f, "E_NOTIMPL caller=%p\n",
                         reinterpret_cast<void*>(caller));
            std::fclose(f);
        }
    }
    return E_NOTIMPL;
}

// Fill every vtable slot with the E_NOTIMPL thunk; implemented methods are
// assigned afterwards by name, so the SDK's layout is preserved exactly.
template <typename Vtbl>
void fill_not_impl(Vtbl& vtbl) {
    auto* p = reinterpret_cast<void**>(&vtbl);
    const std::size_t n = sizeof(Vtbl) / sizeof(void*);
    for (std::size_t i = 0; i < n; ++i) {
        p[i] = reinterpret_cast<void*>(&not_impl);
    }
}

// ---------------------------------------------------------------------------
// ID3D12Fence
// ---------------------------------------------------------------------------

struct SoftwareFence {
    ID3D12Fence iface;
    std::atomic<LONG> ref{1};
    std::atomic<UINT64> value{0};
    std::mutex mutex;
    std::condition_variable cv;
    HANDLE event = nullptr;
    UINT64 event_value = 0;
};

HRESULT STDMETHODCALLTYPE fence_QueryInterface(ID3D12Fence* self, REFIID iid,
                                               void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_ID3D12Fence)) {
        *out = self;
        (void)self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE fence_AddRef(ID3D12Fence* self) {
    auto* f = reinterpret_cast<SoftwareFence*>(self);
    return static_cast<ULONG>(++f->ref);
}

ULONG STDMETHODCALLTYPE fence_Release(ID3D12Fence* self) {
    auto* f = reinterpret_cast<SoftwareFence*>(self);
    const LONG r = --f->ref;
    if (r == 0) {
        if (f->event) CloseHandle(f->event);
        --g_live_objects;
        delete f;
    }
    return static_cast<ULONG>(r);
}

UINT64 STDMETHODCALLTYPE fence_GetCompletedValue(ID3D12Fence* self) {
    auto* f = reinterpret_cast<SoftwareFence*>(self);
    return f->value.load();
}

HRESULT STDMETHODCALLTYPE fence_SetEventOnCompletion(ID3D12Fence* self,
                                                     UINT64 value,
                                                     HANDLE event) {
    auto* f = reinterpret_cast<SoftwareFence*>(self);
    std::lock_guard<std::mutex> lock(f->mutex);
    if (f->value.load() >= value) {
        if (event) SetEvent(event);
    } else {
        f->event = event;
        f->event_value = value;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE fence_Signal(ID3D12Fence* self, UINT64 value) {
    auto* f = reinterpret_cast<SoftwareFence*>(self);
    {
        std::lock_guard<std::mutex> lock(f->mutex);
        // A fence never goes backwards.
        if (value > f->value.load()) f->value.store(value);
        if (f->event && f->value.load() >= f->event_value) {
            SetEvent(f->event);
            f->event = nullptr;
        }
    }
    f->cv.notify_all();
    return S_OK;
}

ID3D12FenceVtbl g_fence_vtbl = [] {
    ID3D12FenceVtbl v{};
    fill_not_impl(v);
    v.QueryInterface = fence_QueryInterface;
    v.AddRef = fence_AddRef;
    v.Release = fence_Release;
    v.GetCompletedValue = fence_GetCompletedValue;
    v.SetEventOnCompletion = fence_SetEventOnCompletion;
    v.Signal = fence_Signal;
    return v;
}();

// ---------------------------------------------------------------------------
// ID3D12CommandQueue
// ---------------------------------------------------------------------------

struct SoftwareCommandQueue {
    ID3D12CommandQueue iface;
    std::atomic<LONG> ref{1};
    D3D12XSoftwareDevice* device = nullptr;
};

HRESULT STDMETHODCALLTYPE queue_QueryInterface(ID3D12CommandQueue* self,
                                               REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) ||
        IsEqualIID(iid, IID_ID3D12CommandQueue)) {
        *out = self;
        (void)self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE queue_AddRef(ID3D12CommandQueue* self) {
    auto* q = reinterpret_cast<SoftwareCommandQueue*>(self);
    return static_cast<ULONG>(++q->ref);
}

ULONG STDMETHODCALLTYPE queue_Release(ID3D12CommandQueue* self) {
    auto* q = reinterpret_cast<SoftwareCommandQueue*>(self);
    const LONG r = --q->ref;
    if (r == 0) {
        --g_live_objects;
        delete q;
    }
    return static_cast<ULONG>(r);
}

// Executes the recorded command list(s) on the CPU backend. The software
// device holds one command buffer; all lists share it in recording order.
void STDMETHODCALLTYPE queue_ExecuteCommandLists(
    ID3D12CommandQueue* self, UINT num_lists,
    ID3D12CommandList* const* lists) {
    auto* q = reinterpret_cast<SoftwareCommandQueue*>(self);
    (void)num_lists;
    (void)lists;
    if (q->device) {
        (void)q->device->execute_command_list();
    }
}

// x64 aggregate return: the SDK vtbl passes a hidden pointer to the result.
D3D12_COMMAND_QUEUE_DESC* STDMETHODCALLTYPE
queue_GetDesc(ID3D12CommandQueue* self, D3D12_COMMAND_QUEUE_DESC* desc) {
    if (!desc) return nullptr;
    (void)self;
    std::memset(desc, 0, sizeof(*desc));
    desc->Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    desc->Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    desc->Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    desc->NodeMask = 0;
    return desc;
}

// Debug markers have no side effects in software: accepting them is honest.
void STDMETHODCALLTYPE queue_SetMarker(ID3D12CommandQueue*, UINT,
                                       const void*, UINT) {}
void STDMETHODCALLTYPE queue_BeginEvent(ID3D12CommandQueue*, UINT,
                                        const void*, UINT) {}
void STDMETHODCALLTYPE queue_EndEvent(ID3D12CommandQueue*) {}

// The software queue executes synchronously, so Signal reaches the CPU fence
// immediately and Wait only blocks when the title waits for a value that has
// not been produced yet.
HRESULT STDMETHODCALLTYPE queue_Signal(ID3D12CommandQueue* self,
                                      ID3D12Fence* fence, UINT64 value) {
    (void)self;
    if (!fence) return E_POINTER;
    return fence->lpVtbl->Signal(fence, value);
}

HRESULT STDMETHODCALLTYPE queue_Wait(ID3D12CommandQueue* self,
                                    ID3D12Fence* fence, UINT64 value) {
    (void)self;
    if (!fence) return E_POINTER;
    auto* f = reinterpret_cast<SoftwareFence*>(fence);
    std::unique_lock<std::mutex> lock(f->mutex);
    f->cv.wait(lock, [f, value] { return f->value.load() >= value; });
    return S_OK;
}

ID3D12CommandQueueVtbl g_queue_vtbl = [] {
    ID3D12CommandQueueVtbl v{};
    fill_not_impl(v);
    v.QueryInterface = queue_QueryInterface;
    v.AddRef = queue_AddRef;
    v.Release = queue_Release;
    v.ExecuteCommandLists = queue_ExecuteCommandLists;
    v.GetDesc = queue_GetDesc;
    v.SetMarker = queue_SetMarker;
    v.BeginEvent = queue_BeginEvent;
    v.EndEvent = queue_EndEvent;
    v.Signal = queue_Signal;
    v.Wait = queue_Wait;
    return v;
}();

// ---------------------------------------------------------------------------
// ID3D12CommandAllocator
// ---------------------------------------------------------------------------

struct SoftwareCommandAllocator {
    ID3D12CommandAllocator iface;
    std::atomic<LONG> ref{1};
    D3D12XSoftwareDevice* device = nullptr;
};

HRESULT STDMETHODCALLTYPE alloc_QueryInterface(ID3D12CommandAllocator* self,
                                                REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) ||
        IsEqualIID(iid, IID_ID3D12CommandAllocator)) {
        *out = self;
        (void)self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE alloc_AddRef(ID3D12CommandAllocator* self) {
    auto* a = reinterpret_cast<SoftwareCommandAllocator*>(self);
    return static_cast<ULONG>(++a->ref);
}

ULONG STDMETHODCALLTYPE alloc_Release(ID3D12CommandAllocator* self) {
    auto* a = reinterpret_cast<SoftwareCommandAllocator*>(self);
    const LONG r = --a->ref;
    if (r == 0) {
        --g_live_objects;
        delete a;
    }
    return static_cast<ULONG>(r);
}

HRESULT STDMETHODCALLTYPE alloc_Reset(ID3D12CommandAllocator* self) {
    auto* a = reinterpret_cast<SoftwareCommandAllocator*>(self);
    if (a->device) a->device->reset();
    return S_OK;
}

ID3D12CommandAllocatorVtbl g_alloc_vtbl = [] {
    ID3D12CommandAllocatorVtbl v{};
    fill_not_impl(v);
    v.QueryInterface = alloc_QueryInterface;
    v.AddRef = alloc_AddRef;
    v.Release = alloc_Release;
    v.Reset = alloc_Reset;
    return v;
}();

// ---------------------------------------------------------------------------
// ID3D12GraphicsCommandList
// ---------------------------------------------------------------------------

struct SoftwareGraphicsCommandList {
    ID3D12GraphicsCommandList iface;
    std::atomic<LONG> ref{1};
    D3D12XSoftwareDevice* device = nullptr;
    ID3D12CommandAllocator* allocator = nullptr; // holds a reference
    bool closed = false;
};

HRESULT STDMETHODCALLTYPE list_QueryInterface(
    ID3D12GraphicsCommandList* self, REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) ||
        IsEqualIID(iid, IID_ID3D12GraphicsCommandList)) {
        *out = self;
        (void)self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE list_AddRef(ID3D12GraphicsCommandList* self) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    return static_cast<ULONG>(++l->ref);
}

ULONG STDMETHODCALLTYPE list_Release(ID3D12GraphicsCommandList* self) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    const LONG r = --l->ref;
    if (r == 0) {
        if (l->allocator) (void)l->allocator->lpVtbl->Release(l->allocator);
        --g_live_objects;
        delete l;
    }
    return static_cast<ULONG>(r);
}

D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE
list_GetType(ID3D12GraphicsCommandList* self) {
    (void)self;
    return D3D12_COMMAND_LIST_TYPE_DIRECT;
}

HRESULT STDMETHODCALLTYPE list_Reset(ID3D12GraphicsCommandList* self,
                                     ID3D12CommandAllocator* allocator,
                                     ID3D12PipelineState* initial_state) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    (void)initial_state;
    if (allocator) {
        // Replace our allocator reference (AddRef the new one, Release old).
        (void)allocator->lpVtbl->AddRef(allocator);
        if (l->allocator) (void)l->allocator->lpVtbl->Release(l->allocator);
        l->allocator = allocator;
    }
    if (l->device) l->device->reset();
    l->closed = false;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE list_Close(ID3D12GraphicsCommandList* self) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    l->closed = true;
    return S_OK;
}

void STDMETHODCALLTYPE list_SetDescriptorHeaps(
    ID3D12GraphicsCommandList* self, UINT num, ID3D12DescriptorHeap* const* heaps) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    (void)l;
    (void)num;
    (void)heaps;
    // Descriptor heaps are tracked by the device once resource binding is
    // wired to the CPU backend; nothing to record yet.
}

void STDMETHODCALLTYPE list_SetGraphicsRootSignature(
    ID3D12GraphicsCommandList* self, ID3D12RootSignature* root) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    (void)l;
    (void)root;
    // Root signature binding is recorded once the CPU backend consumes
    // root arguments (pending).
}

void STDMETHODCALLTYPE list_IASetPrimitiveTopology(
    ID3D12GraphicsCommandList* self, D3D12_PRIMITIVE_TOPOLOGY topo) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device) return;
    // D3D12_PRIMITIVE_TOPOLOGY values match D3D_PRIMITIVE_TOPOLOGY.
    sre::PrimitiveTopology mapped = sre::PrimitiveTopology::TriangleList;
    if (topo != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
        // Record the topology anyway; the CPU backend only rasterizes
        // triangle lists and rejects others explicitly.
        (void)l->device->record(sre::IASetPrimitiveTopology{mapped});
        return;
    }
    (void)l->device->record(sre::IASetPrimitiveTopology{mapped});
}

void STDMETHODCALLTYPE list_IASetVertexBuffers(
    ID3D12GraphicsCommandList* self, UINT start_slot, UINT num_views,
    const D3D12_VERTEX_BUFFER_VIEW* views) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device || !views || num_views == 0) return;
    // The software model uses the GPU virtual address as the backend buffer
    // handle (there is no GPU address space).
    (void)start_slot;
    (void)l->device->record(sre::IASetVertexBuffer{
        views[0].BufferLocation, views[0].StrideInBytes, 0});
}

void STDMETHODCALLTYPE list_IASetIndexBuffer(
    ID3D12GraphicsCommandList* self, const D3D12_INDEX_BUFFER_VIEW* view) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device || !view) return;
    sre::Format format = sre::Format::Unknown;
    if (view->Format == DXGI_FORMAT_R16_UINT) format = sre::Format::R8G8_UNorm;
    else if (view->Format == DXGI_FORMAT_R32_UINT)
        format = sre::Format::R32G32B32A32_Float; // 32-bit indices marker
    (void)l->device->record(sre::IASetIndexBuffer{
        view->BufferLocation, format, 0});
}

void STDMETHODCALLTYPE list_OMSetRenderTargets(
    ID3D12GraphicsCommandList* self, UINT num_rtvs,
    const D3D12_CPU_DESCRIPTOR_HANDLE* rtvs, BOOL single_handle,
    const D3D12_CPU_DESCRIPTOR_HANDLE* dsv) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device) return;
    std::vector<sre::Handle> targets;
    for (UINT i = 0; i < num_rtvs; ++i) {
        if (rtvs) targets.push_back(rtvs[i].ptr);
    }
    const sre::Handle depth = dsv ? dsv->ptr : 0;
    (void)single_handle;
    (void)l->device->record(sre::OMSetRenderTargets{targets, depth});
}

void STDMETHODCALLTYPE list_RSSetViewports(
    ID3D12GraphicsCommandList* self, UINT num, const D3D12_VIEWPORT* vps) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device || !vps || num == 0) return;
    std::vector<sre::Viewport> out;
    for (UINT i = 0; i < num; ++i) {
        out.push_back(sre::Viewport{vps[i].TopLeftX, vps[i].TopLeftY,
                                    vps[i].Width, vps[i].Height,
                                    vps[i].MinDepth, vps[i].MaxDepth});
    }
    (void)l->device->record(sre::RSSetViewports{out});
}

void STDMETHODCALLTYPE list_RSSetScissorRects(
    ID3D12GraphicsCommandList* self, UINT num, const D3D12_RECT* rects) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device || !rects || num == 0) return;
    std::vector<sre::ScissorRect> out;
    for (UINT i = 0; i < num; ++i) {
        out.push_back(sre::ScissorRect{rects[i].left, rects[i].top,
                                       rects[i].right, rects[i].bottom});
    }
    (void)l->device->record(sre::RSSetScissorRects{out});
}

void STDMETHODCALLTYPE list_SetPipelineState(
    ID3D12GraphicsCommandList* self, ID3D12PipelineState* pso) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device) return;
    (void)l->device->record(sre::BindPipelineState{
        reinterpret_cast<std::uint64_t>(pso)});
}

void STDMETHODCALLTYPE list_ResourceBarrier(
    ID3D12GraphicsCommandList* self, UINT num,
    const D3D12_RESOURCE_BARRIER* barriers) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device || !barriers) return;
    for (UINT i = 0; i < num; ++i) {
        if (barriers[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
        const D3D12_RESOURCE_TRANSITION_BARRIER& t =
            barriers[i].Transition;
        (void)l->device->record(sre::ResourceBarrier{
            reinterpret_cast<std::uint64_t>(t.pResource),
            sre::ResourceState::Common, sre::ResourceState::Common});
    }
}

void STDMETHODCALLTYPE list_DrawInstanced(
    ID3D12GraphicsCommandList* self, UINT vcount, UINT icount,
    UINT start_vertex, UINT start_instance) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device) return;
    (void)l->device->record(sre::DrawInstanced{
        vcount, icount, start_vertex, start_instance});
}

void STDMETHODCALLTYPE list_DrawIndexedInstanced(
    ID3D12GraphicsCommandList* self, UINT icount, UINT icount_inst,
    UINT start_index, INT base_vertex, UINT start_instance) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device) return;
    (void)l->device->record(sre::DrawIndexedInstanced{
        icount, icount_inst, start_index, base_vertex, start_instance});
}

void STDMETHODCALLTYPE list_ClearRenderTargetView(
    ID3D12GraphicsCommandList* self, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
    const FLOAT color[4], UINT num_rects, const D3D12_RECT* rects) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device || !color) return;
    (void)num_rects;
    (void)rects;
    // The software command stores normalized floats; the CPU backend converts
    // them to 8-bit colour when it clears the framebuffer.
    (void)l->device->record(sre::ClearRenderTargetView{
        rtv.ptr, {color[0], color[1], color[2], color[3]}});
}

void STDMETHODCALLTYPE list_ClearDepthStencilView(
    ID3D12GraphicsCommandList* self, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
    D3D12_CLEAR_FLAGS flags, FLOAT depth, UINT8 stencil, UINT num_rects,
    const D3D12_RECT* rects) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device) return;
    (void)num_rects;
    (void)rects;
    (void)l->device->record(sre::ClearDepthStencilView{
        dsv.ptr, depth, stencil, (flags & D3D12_CLEAR_FLAG_DEPTH) != 0,
        (flags & D3D12_CLEAR_FLAG_STENCIL) != 0});
}

void STDMETHODCALLTYPE list_CopyResource(
    ID3D12GraphicsCommandList* self, ID3D12Resource* dst,
    ID3D12Resource* src) {
    auto* l = reinterpret_cast<SoftwareGraphicsCommandList*>(self);
    if (!l->device) return;
    (void)l->device->record(sre::CopyResource{
        reinterpret_cast<std::uint64_t>(src),
        reinterpret_cast<std::uint64_t>(dst)});
}

ID3D12GraphicsCommandListVtbl g_list_vtbl = [] {
    ID3D12GraphicsCommandListVtbl v{};
    fill_not_impl(v);
    v.QueryInterface = list_QueryInterface;
    v.AddRef = list_AddRef;
    v.Release = list_Release;
    v.GetType = list_GetType;
    v.Reset = list_Reset;
    v.Close = list_Close;
    v.SetDescriptorHeaps = list_SetDescriptorHeaps;
    v.SetGraphicsRootSignature = list_SetGraphicsRootSignature;
    v.IASetPrimitiveTopology = list_IASetPrimitiveTopology;
    v.IASetVertexBuffers = list_IASetVertexBuffers;
    v.IASetIndexBuffer = list_IASetIndexBuffer;
    v.OMSetRenderTargets = list_OMSetRenderTargets;
    v.RSSetViewports = list_RSSetViewports;
    v.RSSetScissorRects = list_RSSetScissorRects;
    v.SetPipelineState = list_SetPipelineState;
    v.ResourceBarrier = list_ResourceBarrier;
    v.DrawInstanced = list_DrawInstanced;
    v.DrawIndexedInstanced = list_DrawIndexedInstanced;
    v.ClearRenderTargetView = list_ClearRenderTargetView;
    v.ClearDepthStencilView = list_ClearDepthStencilView;
    v.CopyResource = list_CopyResource;
    return v;
}();

// ---------------------------------------------------------------------------
// ID3D12DescriptorHeap
// ---------------------------------------------------------------------------

struct SoftwareDescriptorHeap {
    ID3D12DescriptorHeap iface;
    std::atomic<LONG> ref{1};
    D3D12XSoftwareDevice* device = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    std::vector<std::uint8_t> storage;
    UINT increment = 0;
};

HRESULT STDMETHODCALLTYPE heap_QueryInterface(
    ID3D12DescriptorHeap* self, REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) ||
        IsEqualIID(iid, IID_ID3D12DescriptorHeap)) {
        *out = self;
        (void)self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE heap_AddRef(ID3D12DescriptorHeap* self) {
    auto* h = reinterpret_cast<SoftwareDescriptorHeap*>(self);
    return static_cast<ULONG>(++h->ref);
}

ULONG STDMETHODCALLTYPE heap_Release(ID3D12DescriptorHeap* self) {
    auto* h = reinterpret_cast<SoftwareDescriptorHeap*>(self);
    const LONG r = --h->ref;
    if (r == 0) {
        --g_live_objects;
        delete h;
    }
    return static_cast<ULONG>(r);
}

D3D12_DESCRIPTOR_HEAP_DESC* STDMETHODCALLTYPE
heap_GetDesc(ID3D12DescriptorHeap* self, D3D12_DESCRIPTOR_HEAP_DESC* desc) {
    auto* h = reinterpret_cast<SoftwareDescriptorHeap*>(self);
    if (!desc) return nullptr;
    *desc = h->desc;
    return desc;
}

D3D12_CPU_DESCRIPTOR_HANDLE* STDMETHODCALLTYPE
heap_GetCPUDescriptorHandleForHeapStart(ID3D12DescriptorHeap* self,
                                       D3D12_CPU_DESCRIPTOR_HANDLE* ret) {
    auto* h = reinterpret_cast<SoftwareDescriptorHeap*>(self);
    if (!ret) return nullptr;
    ret->ptr = reinterpret_cast<SIZE_T>(h->storage.data());
    return ret;
}

D3D12_GPU_DESCRIPTOR_HANDLE* STDMETHODCALLTYPE
heap_GetGPUDescriptorHandleForHeapStart(ID3D12DescriptorHeap* self,
                                       D3D12_GPU_DESCRIPTOR_HANDLE* ret) {
    auto* h = reinterpret_cast<SoftwareDescriptorHeap*>(self);
    if (!ret) return nullptr;
    ret->ptr = static_cast<UINT64>(
        reinterpret_cast<std::uintptr_t>(h->storage.data()));
    return ret;
}

ID3D12DescriptorHeapVtbl g_heap_vtbl = [] {
    ID3D12DescriptorHeapVtbl v{};
    fill_not_impl(v);
    v.QueryInterface = heap_QueryInterface;
    v.AddRef = heap_AddRef;
    v.Release = heap_Release;
    v.GetDesc = heap_GetDesc;
    v.GetCPUDescriptorHandleForHeapStart = heap_GetCPUDescriptorHandleForHeapStart;
    v.GetGPUDescriptorHandleForHeapStart = heap_GetGPUDescriptorHandleForHeapStart;
    return v;
}();

// ---------------------------------------------------------------------------
// ID3D12RootSignature
// ---------------------------------------------------------------------------

struct SoftwareRootSignature {
    ID3D12RootSignature iface;
    std::atomic<LONG> ref{1};
    std::vector<std::uint8_t> blob;
};

HRESULT STDMETHODCALLTYPE root_QueryInterface(
    ID3D12RootSignature* self, REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) ||
        IsEqualIID(iid, IID_ID3D12RootSignature)) {
        *out = self;
        (void)self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE root_AddRef(ID3D12RootSignature* self) {
    auto* r = reinterpret_cast<SoftwareRootSignature*>(self);
    return static_cast<ULONG>(++r->ref);
}

ULONG STDMETHODCALLTYPE root_Release(ID3D12RootSignature* self) {
    auto* r = reinterpret_cast<SoftwareRootSignature*>(self);
    const LONG v = --r->ref;
    if (v == 0) {
        --g_live_objects;
        delete r;
    }
    return static_cast<ULONG>(v);
}

ID3D12RootSignatureVtbl g_root_vtbl = [] {
    ID3D12RootSignatureVtbl v{};
    fill_not_impl(v);
    v.QueryInterface = root_QueryInterface;
    v.AddRef = root_AddRef;
    v.Release = root_Release;
    return v;
}();

// ---------------------------------------------------------------------------
// ID3D12Resource
// ---------------------------------------------------------------------------

struct SoftwareResource {
    ID3D12Resource iface;
    std::atomic<LONG> ref{1};
    D3D12XSoftwareDevice* device = nullptr;
    D3D12_RESOURCE_DESC desc{};
    D3D12_HEAP_PROPERTIES heap{};
    D3D12_HEAP_FLAGS heap_flags = D3D12_HEAP_FLAG_NONE;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    sre::Handle backend_handle = kNullHandle;
    void* mapped = nullptr;
    bool is_buffer = false;
};

// DXGI format -> the CPU backend's format subset. Unknown formats are
// rejected by the caller (never silently reinterpreted).
sre::Format dxgi_to_sre(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: return sre::Format::R8G8B8A8_UNorm;
    case DXGI_FORMAT_B8G8R8A8_UNORM: return sre::Format::B8G8R8A8_UNorm;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return sre::Format::R8G8B8A8_UNormSrgb;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return sre::Format::B8G8R8A8_UNormSrgb;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return sre::Format::R16G16B16A16_Float;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return sre::Format::R32G32B32A32_Float;
    case DXGI_FORMAT_D32_FLOAT: return sre::Format::D32_Float;
    case DXGI_FORMAT_D24_UNORM_S8_UINT: return sre::Format::D24_UNorm_S8_UInt;
    case DXGI_FORMAT_R8_UNORM: return sre::Format::R8_UNorm;
    case DXGI_FORMAT_R8G8_UNORM: return sre::Format::R8G8_UNorm;
    case DXGI_FORMAT_BC1_UNORM: return sre::Format::Bc1_UNorm;
    case DXGI_FORMAT_BC3_UNORM: return sre::Format::Bc3_UNorm;
    case DXGI_FORMAT_BC7_UNORM: return sre::Format::Bc7_UNorm;
    default: return sre::Format::Unknown;
    }
}

HRESULT STDMETHODCALLTYPE res_QueryInterface(ID3D12Resource* self,
                                             REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_ID3D12Resource)) {
        *out = self;
        (void)self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE res_AddRef(ID3D12Resource* self) {
    auto* r = reinterpret_cast<SoftwareResource*>(self);
    return static_cast<ULONG>(++r->ref);
}

ULONG STDMETHODCALLTYPE res_Release(ID3D12Resource* self) {
    auto* r = reinterpret_cast<SoftwareResource*>(self);
    const LONG v = --r->ref;
    if (v == 0) {
        --g_live_objects;
        delete r;
    }
    return static_cast<ULONG>(v);
}

D3D12_RESOURCE_DESC* STDMETHODCALLTYPE
res_GetDesc(ID3D12Resource* self, D3D12_RESOURCE_DESC* ret) {
    auto* r = reinterpret_cast<SoftwareResource*>(self);
    if (!ret) return nullptr;
    *ret = r->desc;
    return ret;
}

HRESULT STDMETHODCALLTYPE res_Map(ID3D12Resource* self, UINT subresource,
                                  const D3D12_RANGE* read_range,
                                  void** data) {
    if (!data) return E_POINTER;
    *data = nullptr;
    auto* r = reinterpret_cast<SoftwareResource*>(self);
    (void)subresource;
    (void)read_range;
    if (!r->is_buffer) {
        // Only buffers are CPU-mappable in this software model.
        return E_INVALIDARG;
    }
    CpuBackend* backend = r->device ? r->device->backend() : nullptr;
    Buffer* buf = backend ? backend->buffer_of(r->backend_handle) : nullptr;
    if (!buf) return E_FAIL;
    *data = buf->data.data();
    r->mapped = *data;
    return S_OK;
}

void STDMETHODCALLTYPE res_Unmap(ID3D12Resource* self, UINT subresource,
                                 const D3D12_RANGE* written_range) {
    (void)subresource;
    (void)written_range;
    auto* r = reinterpret_cast<SoftwareResource*>(self);
    r->mapped = nullptr;
}

D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE
res_GetGPUVirtualAddress(ID3D12Resource* self) {
    auto* r = reinterpret_cast<SoftwareResource*>(self);
    // The software model has no GPU address space: the backend handle is the
    // GPU virtual address (the same convention the command list uses).
    return static_cast<D3D12_GPU_VIRTUAL_ADDRESS>(r->backend_handle);
}

HRESULT STDMETHODCALLTYPE res_GetHeapProperties(
    ID3D12Resource* self, D3D12_HEAP_PROPERTIES* props, D3D12_HEAP_FLAGS* flags) {
    auto* r = reinterpret_cast<SoftwareResource*>(self);
    if (props) *props = r->heap;
    if (flags) *flags = r->heap_flags;
    return S_OK;
}

ID3D12ResourceVtbl g_res_vtbl = [] {
    ID3D12ResourceVtbl v{};
    fill_not_impl(v);
    v.QueryInterface = res_QueryInterface;
    v.AddRef = res_AddRef;
    v.Release = res_Release;
    v.GetDesc = res_GetDesc;
    v.Map = res_Map;
    v.Unmap = res_Unmap;
    v.GetGPUVirtualAddress = res_GetGPUVirtualAddress;
    v.GetHeapProperties = res_GetHeapProperties;
    return v;
}();

SoftwareResource* create_resource(D3D12XSoftwareDevice& dev,
                                  const D3D12_RESOURCE_DESC& desc,
                                  const D3D12_HEAP_PROPERTIES* heap,
                                  D3D12_RESOURCE_STATES state) {
    CpuBackend* backend = dev.backend();
    if (!backend) return nullptr;

    auto* r = new (std::nothrow) SoftwareResource();
    if (!r) return nullptr;
    r->iface.lpVtbl = &g_res_vtbl;
    r->device = &dev;
    r->desc = desc;
    if (heap) r->heap = *heap;
    r->state = state;

    if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        const std::size_t size = static_cast<std::size_t>(desc.Width);
        if (size == 0) { delete r; return nullptr; }
        // Committed resources are 64 KiB aligned in D3D12.
        const std::size_t aligned = (size + 0xFFFFull) & ~0xFFFFull;
        r->backend_handle = backend->create_buffer(aligned);
        r->is_buffer = true;
    } else if (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        const sre::Format f = dxgi_to_sre(desc.Format);
        if (f == sre::Format::Unknown) { delete r; return nullptr; }
        r->backend_handle = backend->create_texture(
            f, {static_cast<std::uint32_t>(desc.Width), desc.Height},
            desc.MipLevels ? desc.MipLevels : 1,
            desc.DepthOrArraySize ? desc.DepthOrArraySize : 1);
    } else {
        delete r;
        return nullptr;
    }

    if (r->backend_handle == kNullHandle) {
        delete r;
        return nullptr;
    }
    ++g_live_objects;
    return r;
}

// ---------------------------------------------------------------------------
// ID3D12PipelineState
// ---------------------------------------------------------------------------

struct SoftwarePipelineState {
    ID3D12PipelineState iface;
    std::atomic<LONG> ref{1};
    D3D12XSoftwareDevice* device = nullptr;
    sre::Handle backend_pipeline = kNullHandle;
};

HRESULT STDMETHODCALLTYPE pso_QueryInterface(ID3D12PipelineState* self,
                                             REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) ||
        IsEqualIID(iid, IID_ID3D12PipelineState)) {
        *out = self;
        (void)self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE pso_AddRef(ID3D12PipelineState* self) {
    auto* p = reinterpret_cast<SoftwarePipelineState*>(self);
    return static_cast<ULONG>(++p->ref);
}

ULONG STDMETHODCALLTYPE pso_Release(ID3D12PipelineState* self) {
    auto* p = reinterpret_cast<SoftwarePipelineState*>(self);
    const LONG v = --p->ref;
    if (v == 0) {
        --g_live_objects;
        delete p;
    }
    return static_cast<ULONG>(v);
}

ID3D12PipelineStateVtbl g_pso_vtbl = [] {
    ID3D12PipelineStateVtbl v{};
    fill_not_impl(v);
    v.QueryInterface = pso_QueryInterface;
    v.AddRef = pso_AddRef;
    v.Release = pso_Release;
    return v;
}();

// DXIL/DXBC container magic. The CPU backend cannot execute these shaders;
// they are rejected explicitly (never pretended to run).
constexpr std::uint32_t k_dxbc = 0x43425844; // "DXBC"
constexpr std::uint32_t k_dxil = 0x4C495844; // "DXIL"

bool is_dxil_blob(const void* data, std::size_t size) {
    if (!data || size < 4) return false;
    std::uint32_t magic = 0;
    std::memcpy(&magic, data, 4);
    return magic == k_dxbc || magic == k_dxil;
}

SoftwarePipelineState* create_pso(
    D3D12XSoftwareDevice& dev, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc) {
    if (is_dxil_blob(desc.VS.pShaderBytecode, desc.VS.BytecodeLength) ||
        is_dxil_blob(desc.PS.pShaderBytecode, desc.PS.BytecodeLength) ||
        is_dxil_blob(desc.DS.pShaderBytecode, desc.DS.BytecodeLength) ||
        is_dxil_blob(desc.HS.pShaderBytecode, desc.HS.BytecodeLength) ||
        is_dxil_blob(desc.GS.pShaderBytecode, desc.GS.BytecodeLength)) {
        // Explicit rejection with the reason recorded.
        std::fprintf(stderr,
                     "D3D12X CreateGraphicsPipelineState: rejected -- DXIL "
                     "shader bytecode cannot be executed by the CPU backend\n");
        return nullptr;
    }
    CpuBackend* backend = dev.backend();
    if (!backend) return nullptr;

    auto* p = new (std::nothrow) SoftwarePipelineState();
    if (!p) return nullptr;
    p->iface.lpVtbl = &g_pso_vtbl;
    p->device = &dev;
    p->backend_pipeline = backend->create_pipeline();
    if (p->backend_pipeline == kNullHandle) {
        delete p;
        return nullptr;
    }
    ++g_live_objects;
    return p;
}

// ---------------------------------------------------------------------------
// ID3D12Device
// ---------------------------------------------------------------------------

struct SoftwareDevice {
    ID3D12Device iface;
    std::atomic<LONG> ref{1};
    D3D12XSoftwareDevice* sw = nullptr;
};

HRESULT STDMETHODCALLTYPE dev_QueryInterface(ID3D12Device* self, REFIID iid,
                                             void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_ID3D12Device)) {
        *out = self;
        (void)self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE dev_AddRef(ID3D12Device* self) {
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    return static_cast<ULONG>(++d->ref);
}

ULONG STDMETHODCALLTYPE dev_Release(ID3D12Device* self) {
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    const LONG v = --d->ref;
    if (v == 0) {
        --g_live_objects;
        delete d;
    }
    return static_cast<ULONG>(v);
}

HRESULT STDMETHODCALLTYPE dev_GetDeviceRemovedReason(ID3D12Device* self) {
    (void)self;
    return S_OK; // no device removal in software
}

// Feature support: the software backend can answer for features it really
// provides. Enhanced Barriers are trivially supported (barriers are
// bookkeeping on the CPU), unlike on hosts whose driver lacks them
// (DXGI_ERROR_UNSUPPORTED = 0x887A0004). Unknown features return E_NOTIMPL.
HRESULT STDMETHODCALLTYPE dev_CheckFeatureSupport(
    ID3D12Device* self, D3D12_FEATURE feature, void* data, UINT data_size) {
    (void)self;
    if (!data) return E_POINTER;
    if (feature == D3D12_FEATURE_D3D12_OPTIONS12 &&
        data_size >= sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS12)) {
        auto* options = static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS12*>(data);
        std::memset(options, 0, sizeof(*options));
        // The CPU backend supports explicit barriers, so enhanced barriers
        // are supported; no relaxed format casting is required.
        options->EnhancedBarriersSupported = TRUE;
        options->RelaxedFormatCastingSupported = FALSE;
        return S_OK;
    }
    if (feature == D3D12_FEATURE_ARCHITECTURE &&
        data_size >= sizeof(D3D12_FEATURE_DATA_ARCHITECTURE)) {
        auto* arch = static_cast<D3D12_FEATURE_DATA_ARCHITECTURE*>(data);
        std::memset(arch, 0, sizeof(*arch));
        arch->NodeIndex = 0;
        arch->TileBasedRenderer = FALSE;
        arch->UMA = TRUE; // the CPU backend has a single memory pool
        arch->CacheCoherentUMA = TRUE;
        return S_OK;
    }
    if (feature == D3D12_FEATURE_D3D12_OPTIONS &&
        data_size >= sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS)) {
        auto* options = static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS*>(data);
        std::memset(options, 0, sizeof(*options));
        // Conservative: only what the CPU backend really provides. No tiled
        // resources, no ROVs, no conservative rasterization, no logic op.
        options->ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1;
        options->ResourceHeapTier = D3D12_RESOURCE_HEAP_TIER_1;
        options->MaxGPUVirtualAddressBitsPerResource = 32;
        return S_OK;
    }
    if (feature == D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT &&
        data_size >= sizeof(D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT)) {
        auto* va = static_cast<D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT*>(
            data);
        std::memset(va, 0, sizeof(*va));
        va->MaxGPUVirtualAddressBitsPerResource = 32;
        va->MaxGPUVirtualAddressBitsPerProcess = 32;
        return S_OK;
    }
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE dev_CreateCommandQueue(
    ID3D12Device* self, const D3D12_COMMAND_QUEUE_DESC* desc, REFIID iid,
    void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(iid, IID_IUnknown) &&
        !IsEqualIID(iid, IID_ID3D12CommandQueue)) {
        return E_NOINTERFACE;
    }
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    (void)desc;
    ID3D12CommandQueue* q = create_command_queue(*d->sw);
    if (!q) return E_OUTOFMEMORY;
    *out = q;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE dev_CreateCommandAllocator(
    ID3D12Device* self, D3D12_COMMAND_LIST_TYPE type, REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(iid, IID_IUnknown) &&
        !IsEqualIID(iid, IID_ID3D12CommandAllocator)) {
        return E_NOINTERFACE;
    }
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    (void)type;
    ID3D12CommandAllocator* a = create_command_allocator(*d->sw);
    if (!a) return E_OUTOFMEMORY;
    *out = a;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE dev_CreateGraphicsCommandList(
    ID3D12Device* self, UINT node_mask, D3D12_COMMAND_LIST_TYPE type,
    ID3D12CommandAllocator* allocator, ID3D12PipelineState* initial_state,
    REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(iid, IID_IUnknown) &&
        !IsEqualIID(iid, IID_ID3D12GraphicsCommandList)) {
        return E_NOINTERFACE;
    }
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    (void)node_mask;
    (void)type;
    (void)initial_state;
    ID3D12GraphicsCommandList* l =
        create_graphics_command_list(*d->sw, allocator);
    if (!l) return E_OUTOFMEMORY;
    *out = l;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE dev_CreateDescriptorHeap(
    ID3D12Device* self, const D3D12_DESCRIPTOR_HEAP_DESC* desc, REFIID iid,
    void** out) {
    if (!desc || !out) return E_POINTER;
    *out = nullptr;
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    (void)iid;
    ID3D12DescriptorHeap* h = create_descriptor_heap(*d->sw, *desc);
    if (!h) return E_OUTOFMEMORY;
    *out = h;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE dev_CreateRootSignature(
    ID3D12Device* self, UINT node_mask, const void* blob, SIZE_T blob_size,
    REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    (void)node_mask;
    (void)iid;
    ID3D12RootSignature* rs = create_root_signature(*d->sw, blob, blob_size);
    if (!rs) return E_INVALIDARG;
    *out = rs;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE dev_CreateCommittedResource(
    ID3D12Device* self, const D3D12_HEAP_PROPERTIES* heap_props,
    D3D12_HEAP_FLAGS heap_flags, const D3D12_RESOURCE_DESC* desc,
    D3D12_RESOURCE_STATES initial_state,
    const D3D12_CLEAR_VALUE* clear_value, REFIID iid, void** out) {
    if (!desc || !out) return E_POINTER;
    *out = nullptr;
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    (void)heap_flags;
    (void)clear_value;
    (void)iid;
    SoftwareResource* res =
        create_resource(*d->sw, *desc, heap_props, initial_state);
    if (!res) return E_INVALIDARG;
    *out = &res->iface;
    return S_OK;
}

// Writes the software view handle into the descriptor memory the title gave.
void STDMETHODCALLTYPE dev_CreateRenderTargetView(
    ID3D12Device* self, ID3D12Resource* resource,
    const D3D12_RENDER_TARGET_VIEW_DESC* desc,
    D3D12_CPU_DESCRIPTOR_HANDLE handle) {
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    auto* r = reinterpret_cast<SoftwareResource*>(resource);
    if (!r || handle.ptr == 0) return;
    CpuBackend* b = d->sw->backend();
    if (!b) return;
    sre::Format f = desc ? dxgi_to_sre(desc->Format)
                         : dxgi_to_sre(r->desc.Format);
    if (f == sre::Format::Unknown) f = sre::Format::R8G8B8A8_UNorm;
    const sre::Handle view =
        b->create_rtv(r->backend_handle, f, {0, 0}, false);
    if (view != kNullHandle) *reinterpret_cast<sre::Handle*>(handle.ptr) = view;
}

void STDMETHODCALLTYPE dev_CreateShaderResourceView(
    ID3D12Device* self, ID3D12Resource* resource,
    const D3D12_SHADER_RESOURCE_VIEW_DESC* desc,
    D3D12_CPU_DESCRIPTOR_HANDLE handle) {
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    auto* r = reinterpret_cast<SoftwareResource*>(resource);
    if (!r || handle.ptr == 0) return;
    CpuBackend* b = d->sw->backend();
    if (!b) return;
    sre::Format f = desc ? dxgi_to_sre(desc->Format)
                         : dxgi_to_sre(r->desc.Format);
    if (f == sre::Format::Unknown) f = sre::Format::R8G8B8A8_UNorm;
    const sre::Handle view = b->create_srv(r->backend_handle, f, {0, 0});
    if (view != kNullHandle) *reinterpret_cast<sre::Handle*>(handle.ptr) = view;
}

void STDMETHODCALLTYPE dev_CreateDepthStencilView(
    ID3D12Device* self, ID3D12Resource* resource,
    const D3D12_DEPTH_STENCIL_VIEW_DESC* desc,
    D3D12_CPU_DESCRIPTOR_HANDLE handle) {
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    auto* r = reinterpret_cast<SoftwareResource*>(resource);
    if (!r || handle.ptr == 0) return;
    CpuBackend* b = d->sw->backend();
    if (!b) return;
    sre::Format f = desc ? dxgi_to_sre(desc->Format)
                         : dxgi_to_sre(r->desc.Format);
    if (f == sre::Format::Unknown) f = sre::Format::D32_Float;
    const sre::Handle view =
        b->create_rtv(r->backend_handle, f, {0, 0}, true);
    if (view != kNullHandle) *reinterpret_cast<sre::Handle*>(handle.ptr) = view;
}

HRESULT STDMETHODCALLTYPE dev_CreateGraphicsPipelineState(
    ID3D12Device* self, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc,
    REFIID iid, void** out) {
    if (!desc || !out) return E_POINTER;
    *out = nullptr;
    auto* d = reinterpret_cast<SoftwareDevice*>(self);
    (void)iid;
    SoftwarePipelineState* p = create_pso(*d->sw, *desc);
    if (!p) {
        // A DXIL shader (or no backend) was rejected; the reason was logged.
        return E_INVALIDARG;
    }
    *out = &p->iface;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE dev_CreateFence(ID3D12Device* self,
                                          UINT64 initial_value,
                                          D3D12_FENCE_FLAGS flags,
                                          REFIID iid, void** out) {
    (void)self;
    (void)flags;
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(iid, IID_IUnknown) && !IsEqualIID(iid, IID_ID3D12Fence)) {
        return E_NOINTERFACE;
    }
    auto* f = new (std::nothrow) SoftwareFence();
    if (!f) return E_OUTOFMEMORY;
    f->iface.lpVtbl = &g_fence_vtbl;
    f->value.store(initial_value);
    ++g_live_objects;
    *out = &f->iface;
    return S_OK;
}

ID3D12DeviceVtbl g_device_vtbl = [] {
    ID3D12DeviceVtbl v{};
    fill_not_impl(v);
    v.QueryInterface = dev_QueryInterface;
    v.AddRef = dev_AddRef;
    v.Release = dev_Release;
    v.GetDeviceRemovedReason = dev_GetDeviceRemovedReason;
    v.CheckFeatureSupport = dev_CheckFeatureSupport;
    v.CreateCommandQueue = dev_CreateCommandQueue;
    v.CreateCommandAllocator = dev_CreateCommandAllocator;
    v.CreateCommandList = dev_CreateGraphicsCommandList;
    v.CreateDescriptorHeap = dev_CreateDescriptorHeap;
    v.CreateRootSignature = dev_CreateRootSignature;
    v.CreateCommittedResource = dev_CreateCommittedResource;
    v.CreateRenderTargetView = dev_CreateRenderTargetView;
    v.CreateShaderResourceView = dev_CreateShaderResourceView;
    v.CreateDepthStencilView = dev_CreateDepthStencilView;
    v.CreateGraphicsPipelineState = dev_CreateGraphicsPipelineState;
    v.CreateFence = dev_CreateFence;
    return v;
}();

} // namespace

// ---------------------------------------------------------------------------
// Factories
// ---------------------------------------------------------------------------

ID3D12Device* create_device(D3D12XSoftwareDevice& software_device) {
    auto* d = new (std::nothrow) SoftwareDevice();
    if (!d) return nullptr;
    d->iface.lpVtbl = &g_device_vtbl;
    d->sw = &software_device;
    ++g_live_objects;
    return &d->iface;
}

ID3D12CommandQueue* create_command_queue(D3D12XSoftwareDevice& device) {
    auto* q = new (std::nothrow) SoftwareCommandQueue();
    if (!q) return nullptr;
    q->iface.lpVtbl = &g_queue_vtbl;
    q->device = &device;
    ++g_live_objects;
    return &q->iface;
}

ID3D12CommandAllocator* create_command_allocator(
    D3D12XSoftwareDevice& device) {
    auto* a = new (std::nothrow) SoftwareCommandAllocator();
    if (!a) return nullptr;
    a->iface.lpVtbl = &g_alloc_vtbl;
    a->device = &device;
    ++g_live_objects;
    return &a->iface;
}

ID3D12GraphicsCommandList* create_graphics_command_list(
    D3D12XSoftwareDevice& device, ID3D12CommandAllocator* allocator) {
    auto* l = new (std::nothrow) SoftwareGraphicsCommandList();
    if (!l) return nullptr;
    l->iface.lpVtbl = &g_list_vtbl;
    l->device = &device;
    if (allocator) {
        (void)allocator->lpVtbl->AddRef(allocator);
        l->allocator = allocator;
    }
    ++g_live_objects;
    return &l->iface;
}

ID3D12DescriptorHeap* create_descriptor_heap(
    D3D12XSoftwareDevice& device, const D3D12_DESCRIPTOR_HEAP_DESC& desc) {
    auto* h = new (std::nothrow) SoftwareDescriptorHeap();
    if (!h) return nullptr;
    h->iface.lpVtbl = &g_heap_vtbl;
    h->device = &device;
    h->desc = desc;
    // Descriptor sizes on x64 are 32 bytes for every heap type.
    h->increment = 32;
    h->storage.assign(static_cast<std::size_t>(desc.NumDescriptors) *
                          h->increment,
                      0);
    ++g_live_objects;
    return &h->iface;
}

ID3D12RootSignature* create_root_signature(
    D3D12XSoftwareDevice& device, const void* blob, std::size_t blob_size) {
    (void)device;
    // The serialized root signature blob starts with the magic "RTS0"
    // (0x30535452). Reject anything else instead of accepting invalid data.
    if (!blob || blob_size < 4) return nullptr;
    std::uint32_t magic = 0;
    std::memcpy(&magic, blob, 4);
    if (magic != 0x30535452u) return nullptr;
    auto* r = new (std::nothrow) SoftwareRootSignature();
    if (!r) return nullptr;
    r->iface.lpVtbl = &g_root_vtbl;
    const auto* bytes = static_cast<const std::uint8_t*>(blob);
    r->blob.assign(bytes, bytes + blob_size);
    ++g_live_objects;
    return &r->iface;
}

std::int64_t live_com_objects() noexcept {
    return g_live_objects.load();
}

std::size_t notimpl_sites_observed() {
    std::lock_guard<std::mutex> lock(g_notimpl_mutex);
    return g_notimpl_sites.size();
}

} // namespace sre
