#pragma once

// COM interfaces of D3D12.X implemented over D3D12XSoftwareDevice.
//
// The objects use the REAL SDK interface structs from <d3d12.h> (their Vtbl
// layout is the SDK's, not invented). Only a documented subset of methods is
// implemented; every other method returns E_NOTIMPL -- never S_OK.
// No ID3D12Device or physical adapter is created.
//
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/d3d12x_software.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// Use the C COM interface form (ID3D12* with lpVtbl) even in C++, so the
// objects use the SDK's real Vtbl structs instead of C++ abstract classes.
#ifndef CINTERFACE
#define CINTERFACE
#endif
#include <windows.h>
#include <d3d12.h>

#include <cstdint>

namespace sre {

// Factory functions (the full ID3D12Device vtable is still pending; these are
// the software device's C++ API).
ID3D12Device* create_device(D3D12XSoftwareDevice& software_device);
ID3D12CommandQueue* create_command_queue(D3D12XSoftwareDevice& device);
ID3D12CommandAllocator* create_command_allocator(D3D12XSoftwareDevice& device);
ID3D12GraphicsCommandList* create_graphics_command_list(
    D3D12XSoftwareDevice& device, ID3D12CommandAllocator* allocator);
ID3D12DescriptorHeap* create_descriptor_heap(
    D3D12XSoftwareDevice& device, const D3D12_DESCRIPTOR_HEAP_DESC& desc);
ID3D12RootSignature* create_root_signature(
    D3D12XSoftwareDevice& device, const void* blob, std::size_t blob_size);

// Query the number of live COM objects created by this module (for leak
// checks in tests). Decremented when an object's refcount reaches zero.
std::int64_t live_com_objects() noexcept;

// Number of distinct call sites that have hit an unimplemented COM method.
// Each site is logged once to sre-d3d12-notimpl.log with its caller address.
std::size_t notimpl_sites_observed();

} // namespace sre
