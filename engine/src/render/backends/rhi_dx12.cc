// Native D3D12 bring-up pass: one fullscreen triangle to the Win32 DXGI swapchain.
// The rest of the game's RHI is intentionally unsupported until its pipelines/resources are ported.

#include "render/rhi_device.hh"
#include "rhi_backends.h"

#include <cstdio>
#include <cstring>

extern "C" {
#include "core/diag.h"
}

#if defined(_WIN32) && defined(__has_include)
#  if __has_include(<d3d12.h>) && __has_include(<dxgi1_6.h>)
#    define MARE_DX12_HEADERS 1
#  endif
#endif

#ifdef MARE_DX12_HEADERS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#if defined(MARE_DX12_NATIVE_PASS)
#include "dx12_vs.h"
#include "dx12_ps.h"
#endif
#endif

namespace mare::engine::rhi {

#ifdef MARE_DX12_HEADERS

class Dx12Device final : public UnsupportedDevice {
public:
    const char *backend_name() override { return "dx12"; }

    void init() override {
        if (!attempted_) bring_up();
    }

    const char *info() override {
        if (!attempted_) bring_up();
        static char buf[640];
        if (native_ready_)
            snprintf(buf, sizeof buf, "D3D12 %s, feature level %u.%u, native Win32 swapchain triangle pass (%ux%u); other game RHI operations unsupported",
                     adapter_, fl_major_, fl_minor_, width_, height_);
        else
            snprintf(buf, sizeof buf, "D3D12 native pass unavailable (%s); no GL fallback", why_);
        return buf;
    }

    int check_errors(const char *) override { return 0; }
    int sky_offscreen(const float *, int, int, unsigned char *) override {
        unsupported("Vulkan offscreen sky pass");
        return 0;
    }

    void shutdown() override {
        native_ready_ = false;
        if (queue_ && fence_) wait_gpu();
        for (unsigned i = 0; i < 2; ++i) {
            if (targets_[i]) { targets_[i]->Release(); targets_[i] = nullptr; }
            if (allocators_[i]) { allocators_[i]->Release(); allocators_[i] = nullptr; }
        }
        if (pipeline_) { pipeline_->Release(); pipeline_ = nullptr; }
        if (root_signature_) { root_signature_->Release(); root_signature_ = nullptr; }
        if (command_list_) { command_list_->Release(); command_list_ = nullptr; }
        if (rtv_heap_) { rtv_heap_->Release(); rtv_heap_ = nullptr; }
        if (swapchain_) { swapchain_->Release(); swapchain_ = nullptr; }
        if (fence_) { fence_->Release(); fence_ = nullptr; }
        if (queue_) { queue_->Release(); queue_ = nullptr; }
        if (device_) { device_->Release(); device_ = nullptr; }
        if (adapter_obj_) { adapter_obj_->Release(); adapter_obj_ = nullptr; }
        if (factory_) { factory_->Release(); factory_ = nullptr; }
        if (fence_event_) { CloseHandle(fence_event_); fence_event_ = nullptr; }
        if (d3d12_lib_) { FreeLibrary(d3d12_lib_); d3d12_lib_ = nullptr; }
        if (dxgi_lib_) { FreeLibrary(dxgi_lib_); dxgi_lib_ = nullptr; }
    }

    void frame_begin(int w, int h, float r, float g, float b) override {
        if (!native_ready_) {
            unsupported("native swapchain pass");
            return;
        }
        RECT rect = {};
        if (!GetClientRect((HWND)native_window_, &rect)) {
            fail("GetClientRect failed");
            return;
        }
        unsigned rw = (unsigned)(rect.right - rect.left);
        unsigned rh = (unsigned)(rect.bottom - rect.top);
        if (w > 0) rw = (unsigned)w;
        if (h > 0) rh = (unsigned)h;
        if (!rw || !rh) return;
        if (rw != width_ || rh != height_) {
            if (!resize(rw, rh)) return;
        }

        if (!wait_gpu()) return;
        const unsigned index = swapchain_->GetCurrentBackBufferIndex();
        if (FAILED(allocators_[index]->Reset()) || FAILED(command_list_->Reset(allocators_[index], pipeline_))) {
            fail("command allocator/list reset failed");
            return;
        }

        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = targets_[index];
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        command_list_->ResourceBarrier(1, &barrier);

        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += (SIZE_T)index * rtv_stride_;
        command_list_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const float clear[4] = { r, g, b, 1.f };
        command_list_->ClearRenderTargetView(rtv, clear, 0, nullptr);
        D3D12_VIEWPORT viewport = { 0.f, 0.f, (float)width_, (float)height_, 0.f, 1.f };
        D3D12_RECT scissor = { 0, 0, (LONG)width_, (LONG)height_ };
        command_list_->RSSetViewports(1, &viewport);
        command_list_->RSSetScissorRects(1, &scissor);
        command_list_->SetGraphicsRootSignature(root_signature_);
        command_list_->SetPipelineState(pipeline_);
        command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        command_list_->DrawInstanced(3, 1, 0, 0);

        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        command_list_->ResourceBarrier(1, &barrier);
        if (FAILED(command_list_->Close())) {
            fail("command list close failed");
            return;
        }
        ID3D12CommandList *lists[] = { command_list_ };
        queue_->ExecuteCommandLists(1, lists);
        if (FAILED(swapchain_->Present(1, 0))) {
            fail("IDXGISwapChain::Present failed");
            return;
        }
        if (!signal_gpu()) return;
    }

    ~Dx12Device() override { shutdown(); }

private:
    bool attempted_ = false, device_ready_ = false, native_ready_ = false;
    char why_[192] = "native HWND/HINSTANCE not supplied";
    char adapter_[160] = "";
    unsigned fl_major_ = 0, fl_minor_ = 0, width_ = 0, height_ = 0;
    unsigned rtv_stride_ = 0;
    UINT64 fence_value_ = 0;
    HMODULE d3d12_lib_ = nullptr, dxgi_lib_ = nullptr;
    IDXGIFactory6 *factory_ = nullptr;
    IDXGIAdapter1 *adapter_obj_ = nullptr;
    ID3D12Device *device_ = nullptr;
    ID3D12CommandQueue *queue_ = nullptr;
    IDXGISwapChain3 *swapchain_ = nullptr;
    ID3D12DescriptorHeap *rtv_heap_ = nullptr;
    ID3D12Resource *targets_[2] = {};
    ID3D12CommandAllocator *allocators_[2] = {};
    ID3D12GraphicsCommandList *command_list_ = nullptr;
    ID3D12RootSignature *root_signature_ = nullptr;
    ID3D12PipelineState *pipeline_ = nullptr;
    ID3D12Fence *fence_ = nullptr;
    HANDLE fence_event_ = nullptr;

    typedef HRESULT (WINAPI *PFN_D3D12_CREATE_DEVICE)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
    typedef HRESULT (WINAPI *PFN_CREATE_DXGI_FACTORY2)(UINT, REFIID, void **);
    typedef HRESULT (WINAPI *PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)(
        const D3D12_ROOT_SIGNATURE_DESC *, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob **, ID3DBlob **);

    void fail(const char *message) {
        snprintf(why_, sizeof why_, "%s", message);
        native_ready_ = false;
        LOG_ERROR("rhi", "dx12 native pass: %s", why_);
    }

    bool wait_gpu() {
        if (!queue_ || !fence_) return true;
        const UINT64 value = ++fence_value_;
        if (FAILED(queue_->Signal(fence_, value))) {
            fail("queue signal failed");
            return false;
        }
        if (fence_->GetCompletedValue() < value) {
            if (FAILED(fence_->SetEventOnCompletion(value, fence_event_)) ||
                WaitForSingleObject(fence_event_, INFINITE) != WAIT_OBJECT_0) {
                fail("GPU fence wait failed");
                return false;
            }
        }
        return true;
    }

    bool signal_gpu() {
        if (FAILED(queue_->Signal(fence_, ++fence_value_))) {
            fail("queue signal failed");
            return false;
        }
        return true;
    }

    bool refresh_targets() {
        for (unsigned i = 0; i < 2; ++i) {
            if (targets_[i]) { targets_[i]->Release(); targets_[i] = nullptr; }
            if (FAILED(swapchain_->GetBuffer(i, IID_PPV_ARGS(&targets_[i]))) || !targets_[i]) {
                fail("swapchain backbuffer acquisition failed");
                return false;
            }
            D3D12_CPU_DESCRIPTOR_HANDLE handle = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
            handle.ptr += (SIZE_T)i * rtv_stride_;
            device_->CreateRenderTargetView(targets_[i], nullptr, handle);
        }
        return true;
    }

    bool resize(unsigned w, unsigned h) {
        if (!wait_gpu()) return false;
        for (unsigned i = 0; i < 2; ++i) {
            if (targets_[i]) { targets_[i]->Release(); targets_[i] = nullptr; }
        }
        HRESULT hr = swapchain_->ResizeBuffers(2, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
        if (FAILED(hr)) {
            fail("swapchain ResizeBuffers failed");
            return false;
        }
        width_ = w;
        height_ = h;
        return refresh_targets();
    }

    bool make_pipeline(PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize) {
#if !defined(MARE_DX12_NATIVE_PASS)
        (void)serialize;
        snprintf(why_, sizeof why_, "DXC native pass bytecode unavailable at build time");
        return false;
#else
        D3D12_ROOT_SIGNATURE_DESC rsd = {};
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ID3DBlob *signature = nullptr, *errors = nullptr;
        if (FAILED(serialize(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors)) || !signature) {
            if (errors) errors->Release();
            snprintf(why_, sizeof why_, "root signature serialization failed");
            return false;
        }
        HRESULT hr = device_->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                                   IID_PPV_ARGS(&root_signature_));
        signature->Release();
        if (errors) errors->Release();
        if (FAILED(hr) || !root_signature_) {
            snprintf(why_, sizeof why_, "CreateRootSignature failed");
            return false;
        }

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = root_signature_;
        pd.VS = { dx12_vs_dxil, dx12_vs_dxil_size };
        pd.PS = { dx12_ps_dxil, dx12_ps_dxil_size };
        pd.BlendState.AlphaToCoverageEnable = FALSE;
        pd.BlendState.IndependentBlendEnable = FALSE;
        for (unsigned i = 0; i < 8; ++i) {
            pd.BlendState.RenderTarget[i].BlendEnable = FALSE;
            pd.BlendState.RenderTarget[i].LogicOpEnable = FALSE;
            pd.BlendState.RenderTarget[i].SrcBlend = D3D12_BLEND_ONE;
            pd.BlendState.RenderTarget[i].DestBlend = D3D12_BLEND_ZERO;
            pd.BlendState.RenderTarget[i].BlendOp = D3D12_BLEND_OP_ADD;
            pd.BlendState.RenderTarget[i].SrcBlendAlpha = D3D12_BLEND_ONE;
            pd.BlendState.RenderTarget[i].DestBlendAlpha = D3D12_BLEND_ZERO;
            pd.BlendState.RenderTarget[i].BlendOpAlpha = D3D12_BLEND_OP_ADD;
            pd.BlendState.RenderTarget[i].LogicOp = D3D12_LOGIC_OP_NOOP;
            pd.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        }
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.FrontCounterClockwise = FALSE;
        pd.RasterizerState.DepthBias = D3D12_DEFAULT_DEPTH_BIAS;
        pd.RasterizerState.DepthBiasClamp = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
        pd.RasterizerState.SlopeScaledDepthBias = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.RasterizerState.MultisampleEnable = FALSE;
        pd.RasterizerState.AntialiasedLineEnable = FALSE;
        pd.RasterizerState.ForcedSampleCount = 0;
        pd.RasterizerState.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
        pd.DepthStencilState.DepthEnable = FALSE;
        pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        pd.DepthStencilState.StencilEnable = FALSE;
        pd.InputLayout = { nullptr, 0 };
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.SampleDesc.Count = 1;
        hr = device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pipeline_));
        if (FAILED(hr) || !pipeline_) {
            snprintf(why_, sizeof why_, "CreateGraphicsPipelineState failed");
            return false;
        }
        return true;
#endif
    }

    void bring_up() {
        attempted_ = true;
        if (!native_window_ || !native_instance_) {
            snprintf(why_, sizeof why_, "rhi_set_native_window must receive HWND and HINSTANCE before rhi_init");
            LOG_ERROR("rhi", "dx12: %s", why_);
            return;
        }

        d3d12_lib_ = LoadLibraryA("d3d12.dll");
        dxgi_lib_ = LoadLibraryA("dxgi.dll");
        if (!d3d12_lib_ || !dxgi_lib_) {
            snprintf(why_, sizeof why_, "d3d12.dll or dxgi.dll is not present");
            return;
        }
        PFN_D3D12_CREATE_DEVICE create_device =
            (PFN_D3D12_CREATE_DEVICE)GetProcAddress(d3d12_lib_, "D3D12CreateDevice");
        PFN_CREATE_DXGI_FACTORY2 create_factory =
            (PFN_CREATE_DXGI_FACTORY2)GetProcAddress(dxgi_lib_, "CreateDXGIFactory2");
        PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize =
            (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)GetProcAddress(d3d12_lib_, "D3D12SerializeRootSignature");
        if (!create_device || !create_factory || !serialize) {
            snprintf(why_, sizeof why_, "required D3D12/DXGI entry point missing");
            return;
        }
        if (FAILED(create_factory(0, IID_PPV_ARGS(&factory_))) || !factory_) {
            snprintf(why_, sizeof why_, "CreateDXGIFactory2 failed");
            return;
        }
        if (FAILED(factory_->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                        IID_PPV_ARGS(&adapter_obj_))))
            factory_->EnumAdapters1(0, &adapter_obj_);
        if (!adapter_obj_) {
            snprintf(why_, sizeof why_, "no DXGI adapter");
            return;
        }
        DXGI_ADAPTER_DESC1 desc = {};
        adapter_obj_->GetDesc1(&desc);
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, adapter_, (int)sizeof adapter_ - 1, nullptr, nullptr);

        static const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1,
            D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        for (D3D_FEATURE_LEVEL level : levels) {
            if (SUCCEEDED(create_device(adapter_obj_, level, IID_PPV_ARGS(&device_))) && device_) {
                fl_major_ = (unsigned)(level >> 12) & 0xF;
                fl_minor_ = (unsigned)(level >> 8) & 0xF;
                break;
            }
        }
        if (!device_) {
            snprintf(why_, sizeof why_, "D3D12CreateDevice failed");
            return;
        }
        D3D12_COMMAND_QUEUE_DESC qd = {};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_))) || !queue_) {
            snprintf(why_, sizeof why_, "CreateCommandQueue failed");
            return;
        }
        device_ready_ = true;

        RECT rect = {};
        if (!GetClientRect((HWND)native_window_, &rect)) {
            snprintf(why_, sizeof why_, "GetClientRect failed");
            return;
        }
        width_ = (unsigned)(rect.right - rect.left);
        height_ = (unsigned)(rect.bottom - rect.top);
        if (!width_ || !height_) {
            snprintf(why_, sizeof why_, "window client area has zero size");
            return;
        }
        DXGI_SWAP_CHAIN_DESC1 sd = {};
        sd.Width = width_;
        sd.Height = height_;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        IDXGISwapChain1 *swap1 = nullptr;
        HRESULT hr = factory_->CreateSwapChainForHwnd(queue_, (HWND)native_window_, &sd, nullptr, nullptr, &swap1);
        if (FAILED(hr) || !swap1 || FAILED(swap1->QueryInterface(IID_PPV_ARGS(&swapchain_)))) {
            if (swap1) swap1->Release();
            snprintf(why_, sizeof why_, "CreateSwapChainForHwnd failed");
            return;
        }
        swap1->Release();
        factory_->MakeWindowAssociation((HWND)native_window_, DXGI_MWA_NO_ALT_ENTER);

        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 2;
        if (FAILED(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv_heap_)))) {
            snprintf(why_, sizeof why_, "RTV descriptor heap creation failed");
            return;
        }
        rtv_stride_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        for (unsigned i = 0; i < 2; ++i)
            if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators_[i])))) {
                snprintf(why_, sizeof why_, "command allocator creation failed");
                return;
            }
        if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators_[0], nullptr,
                                             IID_PPV_ARGS(&command_list_))) ||
            FAILED(command_list_->Close())) {
            snprintf(why_, sizeof why_, "graphics command list creation failed");
            return;
        }
        if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))) ||
            !(fence_event_ = CreateEventA(nullptr, FALSE, FALSE, nullptr))) {
            snprintf(why_, sizeof why_, "fence/event creation failed");
            return;
        }
        if (!make_pipeline(serialize) || !refresh_targets()) return;

        native_ready_ = true;
        snprintf(why_, sizeof why_, "ready");
        LOG_INFO("rhi", "dx12: native swapchain triangle pass ready on %s (%ux%u); other game RHI calls are unsupported",
                 adapter_, width_, height_);
    }
};

#else

class Dx12Device final : public UnsupportedDevice {
public:
    const char *backend_name() override { return "dx12"; }
    void init() override { LOG_ERROR("rhi", "dx12: this build has no Direct3D 12 headers; no GL fallback"); }
    const char *info() override { return "D3D12 native pass unavailable (Windows SDK headers not found); no GL fallback"; }
    int check_errors(const char *) override { return 0; }
    void frame_begin(int, int, float, float, float) override { unsupported("native swapchain pass (no Windows SDK headers)"); }
};

#endif

Device &dx12_device() { static Dx12Device d; return d; }

} // namespace mare::engine::rhi
