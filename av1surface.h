#pragma once

class Av1Surface
{
    ComPtr<ID3D11Device> device;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IDXGISwapChain1> chain;
    HWND window = nullptr;
    QSize source, viewport;
    int rotation = -1;

public:
    bool initialize(IMFAttributes *options)
    {
        ComPtr<ID3D11DeviceContext> context;
        ComPtr<ID3D11Multithread> threads;
        ComPtr<IMFDXGIDeviceManager> manager;
        ComPtr<IDXGIDevice> dxgi;
        UINT token = 0;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                   D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                   nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)) ||
            FAILED(context.As(&threads)) || FAILED(device.As(&dxgi))) return false;
        threads->SetMultithreadProtected(TRUE);
        return SUCCEEDED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition))) &&
               SUCCEEDED(composition->CreateVisual(&visual)) &&
               SUCCEEDED(MFCreateDXGIDeviceManager(&token, &manager)) &&
               SUCCEEDED(manager->ResetDevice(device.Get(), token)) &&
               SUCCEEDED(options->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, manager.Get()));
    }

    bool layout(HWND hwnd, int angle)
    {
        if (!chain) return true;
        RECT bounds{};
        if (!GetClientRect(hwnd, &bounds)) return false;
        const QSize size(bounds.right, bounds.bottom);
        if (size.isEmpty() || (hwnd == window && size == viewport && angle == rotation)) return true;
        if (hwnd != window) {
            target.Reset();
            if (FAILED(composition->CreateTargetForHwnd(hwnd, TRUE, &target)) ||
                FAILED(target->SetRoot(visual.Get()))) return false;
        }
        const QSize rotated = angle % 180 ? source.transposed() : source;
        const double scale = qMin(double(size.width()) / rotated.width(), double(size.height()) / rotated.height());
        QTransform transform;
        transform.translate(size.width()/2., size.height()/2.).rotate(angle).scale(scale, scale)
                 .translate(-source.width()/2., -source.height()/2.);
        D2D_MATRIX_3X2_F matrix{float(transform.m11()), float(transform.m12()), float(transform.m21()),
                               float(transform.m22()), float(transform.dx()), float(transform.dy())};
        if (FAILED(visual->SetTransform(matrix)) || FAILED(composition->Commit())) return false;
        window = hwnd;
        viewport = size;
        rotation = angle;
        return true;
    }

    bool present(IMFMediaEngine *engine, HWND hwnd, QSize size, int angle)
    {
        if (size != source) {
            ComPtr<IDXGIDevice> dxgi;
            ComPtr<IDXGIAdapter> adapter;
            ComPtr<IDXGIFactory2> factory;
            if (FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
                FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = size.width();
            desc.Height = size.height();
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            chain.Reset();
            if (FAILED(factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &chain)) ||
                FAILED(visual->SetContent(chain.Get()))) return false;
            source = size;
            rotation = -1;
        }
        ComPtr<ID3D11Texture2D> buffer;
        RECT dest{0, 0, size.width(), size.height()};
        MFVideoNormalizedRect src{0, 0, 1, 1};
        MFARGB black{0, 0, 0, 255};
        return layout(hwnd, angle) && SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer))) &&
               SUCCEEDED(engine->TransferVideoFrame(buffer.Get(), &src, &dest, &black)) &&
               SUCCEEDED(chain->Present(0, 0));
    }
};
