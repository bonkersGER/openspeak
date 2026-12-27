// Windows.Graphics.Capture, used directly. Qt Multimedia would add FFmpeg, gives up without
// telling if no graphics card has the screen, and uses one from two threads at once.

#include <windows.h>

#include <d3d11_4.h>
#include <dwmapi.h>
#include <timeapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <QFileInfo>
#include <QStringList>

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <thread>

#include "app/screen_capture.hpp"
#include "core/gpu_frame_windows.hpp"
#include "core/log.hpp"

namespace openspeak::app {
namespace {

namespace capture = winrt::Windows::Graphics::Capture;
namespace direct3d = winrt::Windows::Graphics::DirectX::Direct3D11;
using Clock = std::chrono::steady_clock;

constexpr auto kPixels = winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized;
/// One is being copied while the next arrives.
constexpr int kBuffers = 2;
/// A picture that has not changed is passed on this often, for those who begin to watch.
constexpr std::chrono::milliseconds kRepeat{250};
/// The graphics card may lose everything, after an update of its driver for example. Then it goes on
/// with a new Grabber, unless that happens too often in a while.
constexpr int kRestarts = 3;
constexpr std::chrono::seconds kRestartsWithin{60};
constexpr std::chrono::seconds kRestartPause{1};
/// How long a picture cut off by a window that became larger may stay, see Grabber::stale.
constexpr std::chrono::milliseconds kCropped{200};

bool canBeShown(HWND window) {
    if (!IsWindowVisible(window) || window == GetShellWindow() ||
        (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
        return false;
    // Suspended apps and those on other desktops claim to be visible.
    DWORD cloaked = 0;
    return FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || !cloaked;
}

QString titleOf(HWND window) {
    std::array<wchar_t, 512> title{};
    GetWindowTextW(window, title.data(), static_cast<int>(title.size()));
    return QString::fromWCharArray(title.data()).trimmed();
}

/// The name of the program a window belongs to, such as "notepad"; empty if Windows does not tell.
QString programOf(HWND window) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    const winrt::handle opened{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process)};
    std::array<wchar_t, 1024> path{};
    auto size = static_cast<DWORD>(path.size());
    if (!opened || !QueryFullProcessImageNameW(opened.get(), 0, path.data(), &size))
        return {};
    return QFileInfo{QString::fromWCharArray(path.data(), size)}.completeBaseName();
}

/// The desktop, the task bar, the start menu, the lock screen and the like.
bool isPartOfWindows(HWND window, const QString& program) {
    if (window == GetShellWindow())
        return true;
    if (program.compare(QStringLiteral("explorer"), Qt::CaseInsensitive) == 0) {
        // Its folders are windows like any other.
        std::array<wchar_t, 64> name{};
        GetClassNameW(window, name.data(), static_cast<int>(name.size()));
        return std::wstring_view{name.data()} != L"CabinetWClass";
    }
    static const QStringList kPrograms{
        QStringLiteral("StartMenuExperienceHost"), QStringLiteral("SearchHost"), QStringLiteral("SearchApp"),
        QStringLiteral("ShellExperienceHost"),     QStringLiteral("ShellHost"),  QStringLiteral("LockApp"),
        QStringLiteral("LogonUI"),                 QStringLiteral("consent"),    QStringLiteral("TextInputHost")};
    return kPrograms.contains(program, Qt::CaseInsensitive);
}

/// The window that a dialog belongs to, or the window itself.
HWND mainWindowOf(HWND window) {
    const HWND owner = GetAncestor(window, GA_ROOTOWNER);
    // Some programs hide the owner of all their windows.
    return owner && canBeShown(owner) && !IsIconic(owner) && !titleOf(owner).isEmpty() ? owner : window;
}

winrt::com_ptr<ID3D11Device> createDevice() {
    winrt::com_ptr<ID3D11Device> device;
    // The first one can also encode, and the last one works without a graphics card.
    constexpr UINT kBasic = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT result = E_FAIL;
    for (const auto& [type, flags] : {std::pair{D3D_DRIVER_TYPE_HARDWARE, kBasic | D3D11_CREATE_DEVICE_VIDEO_SUPPORT},
                                      std::pair{D3D_DRIVER_TYPE_HARDWARE, kBasic},
                                      std::pair{D3D_DRIVER_TYPE_WARP, kBasic}}) {
        result = D3D11CreateDevice(nullptr, type, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr,
                                   nullptr);
        if (SUCCEEDED(result))
            break;
    }
    winrt::check_hresult(result);
    // Pictures arrive on threads of the system.
    device.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
    return device;
}

/// Delivers what a window or a screen looks like, including the pointer.
class Grabber {
public:
    Grabber(HWND window, HMONITOR monitor) : latest_{std::make_shared<Latest>()} {
        const auto interop =
            winrt::get_activation_factory<capture::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        capture::GraphicsCaptureItem item{nullptr};
        const auto type = winrt::guid_of<capture::GraphicsCaptureItem>();
        winrt::check_hresult(window ? interop->CreateForWindow(window, type, winrt::put_abi(item))
                                    : interop->CreateForMonitor(monitor, type, winrt::put_abi(item)));

        latest_->device = createDevice();
        latest_->device->GetImmediateContext(latest_->context.put());
        winrt::com_ptr<::IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(latest_->device.as<IDXGIDevice>().get(),
                                                                  inspectable.put()));
        const auto device = inspectable.as<direct3d::IDirect3DDevice>();
        latest_->poolSize = item.Size();
        pool_ = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(device, kPixels, kBuffers,
                                                                        latest_->poolSize);
        // Taken at once: while all buffers are full, changes are lost. A call may still be
        // running when this object is gone, so it must not use it.
        pool_.FrameArrived([latest = latest_, device](const auto& pool, const auto&) {
            const std::lock_guard lock{latest->mutex};
            try {
                latest->take(pool, device);
            } catch (const winrt::hresult_error& e) {
                if (e.code() != RO_E_CLOSED)
                    latest->error = e.message();
            }
        });
        session_ = pool_.CreateCaptureSession(item);
        // The program itself shows that something is shared. Windows 10 always has a border.
        try {
            if (const auto session = session_.try_as<capture::IGraphicsCaptureSession3>())
                session.IsBorderRequired(false);
        } catch (const winrt::hresult_error&) {
            // Then with a border.
        }
        session_.StartCapture();
    }

    ~Grabber() {
        session_.Close();
        pool_.Close();
    }

    Grabber(const Grabber&) = delete;
    Grabber& operator=(const Grabber&) = delete;

    /// Fetches the latest picture from the graphics card. False if there is no newer one.
    ///
    /// A picture is copied in one call and read in the next: reading at once would wait until the
    /// graphics card has done everything before the copy, which takes long while a game keeps it
    /// busy. So pictures come one round late, but many more of them.
    bool update() {
        const std::lock_guard lock{latest_->mutex};
        if (!latest_->error.empty())
            throw winrt::hresult_error{E_FAIL, latest_->error};
        if (std::exchange(onCard_, false)) {
            // What was copied before is old. The latest picture may stay for long, so it counts.
            pending_ = ready_ = -1;
            latest_->fresh = latest_->texture != nullptr;
        }
        const bool ready = pending_ >= 0;
        if (ready)
            ready_ = std::exchange(pending_, -1);
        if (std::exchange(latest_->fresh, false)) {
            arrived_ = Clock::now();
            // Not the one that may still be read.
            const int slot = ready_ == 0 ? 1 : 0;
            auto& readable = readable_[slot];
            auto wanted = describe(latest_->texture.get());
            if (!readable.texture || wanted.Width != readable.size.Width || wanted.Height != readable.size.Height) {
                readable.size = wanted;
                wanted.Usage = D3D11_USAGE_STAGING;
                wanted.BindFlags = 0;
                wanted.MiscFlags = 0;
                wanted.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                readable.texture = nullptr;
                winrt::check_hresult(latest_->device->CreateTexture2D(&wanted, nullptr, readable.texture.put()));
            }
            latest_->context->CopyResource(readable.texture.get(), latest_->texture.get());
            // Starts the copy now rather than when it is read.
            latest_->context->Flush();
            pending_ = slot;
        }
        return ready;
    }

    /// Leaves the latest picture where it is, for whoever watches next.
    void wait() {
        const std::lock_guard lock{latest_->mutex};
        if (!latest_->error.empty())
            throw winrt::hresult_error{E_FAIL, latest_->error};
        if (latest_->fresh)
            arrived_ = Clock::now();
    }

    /// The other way: hands over the latest picture without copying it into ordinary memory, if it is
    /// new or if `again`. Returns whether it did. Throws std::runtime_error if this does not work.
    bool submitOnCard(ScreenEngine& engine, bool again) {
        const auto quality = engine.quality();
        std::shared_ptr<const GpuFrame> frame;
        {
            const std::lock_guard lock{latest_->mutex};
            if (!latest_->error.empty())
                throw winrt::hresult_error{E_FAIL, latest_->error};
            onCard_ = true;
            if (!latest_->texture || !(latest_->fresh || again))
                return false;
            if (std::exchange(latest_->fresh, false))
                arrived_ = Clock::now();
            if (!converter_)
                converter_ = std::make_unique<GpuConverter>(latest_->device.get());
            frame = converter_->convert(latest_->texture.get(), quality.maxWidth, quality.maxHeight);
        }
        engine.submit(std::move(frame));
        return true;
    }

    /// True while the latest picture is cut off and none has followed for a while. The buffers are
    /// larger now, but Windows sends the next picture only when the window changes again, and a
    /// new Grabber starts with a whole one.
    bool stale() const {
        const std::lock_guard lock{latest_->mutex};
        return latest_->cropped && Clock::now() - arrived_ >= kCropped;
    }

    /// Does nothing before the first picture.
    void submitTo(ScreenEngine& engine) {
        if (ready_ < 0)
            return;
        const auto& readable = readable_[ready_];
        D3D11_MAPPED_SUBRESOURCE pixels{};
        winrt::check_hresult(latest_->context->Map(readable.texture.get(), 0, D3D11_MAP_READ, 0, &pixels));
        engine.submit(static_cast<const std::uint8_t*>(pixels.pData), pixels.RowPitch,
                      static_cast<int>(readable.size.Width), static_cast<int>(readable.size.Height));
        latest_->context->Unmap(readable.texture.get(), 0);
    }

private:
    static D3D11_TEXTURE2D_DESC describe(ID3D11Texture2D* texture) {
        D3D11_TEXTURE2D_DESC result{};
        texture->GetDesc(&result);
        return result;
    }

    struct Latest {
        void take(const capture::Direct3D11CaptureFramePool& pool, const direct3d::IDirect3DDevice& target) {
            const auto frame = pool.TryGetNextFrame();
            if (!frame)
                return;
            const auto access =
                frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            winrt::com_ptr<ID3D11Texture2D> source;
            winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(source.put())));
            const auto buffer = describe(source.get());
            const auto content = frame.ContentSize();
            // While a window becomes smaller, only a part of the buffer is used.
            const auto width = std::min(buffer.Width, static_cast<UINT>(std::max(content.Width, 0)));
            const auto height = std::min(buffer.Height, static_cast<UINT>(std::max(content.Height, 0)));
            cropped = std::cmp_less(buffer.Width, content.Width) || std::cmp_less(buffer.Height, content.Height);
            if (width > 0 && height > 0) {
                if (!texture || describe(texture.get()).Width != width || describe(texture.get()).Height != height) {
                    D3D11_TEXTURE2D_DESC wanted{};
                    wanted.Width = width;
                    wanted.Height = height;
                    wanted.MipLevels = wanted.ArraySize = wanted.SampleDesc.Count = 1;
                    wanted.Format = buffer.Format;
                    wanted.Usage = D3D11_USAGE_DEFAULT;
                    wanted.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    texture = nullptr;
                    winrt::check_hresult(device->CreateTexture2D(&wanted, nullptr, texture.put()));
                }
                const D3D11_BOX part{0, 0, 0, width, height, 1};
                context->CopySubresourceRegion(texture.get(), 0, 0, 0, 0, source.get(), 0, &part);
                fresh = true;
                if (content != poolSize) {
                    poolSize = content;
                    pool.Recreate(target, kPixels, kBuffers, poolSize);
                }
            }
        }

        std::mutex mutex;
        winrt::com_ptr<ID3D11Device> device;
        winrt::com_ptr<ID3D11DeviceContext> context;
        winrt::com_ptr<ID3D11Texture2D> texture;
        winrt::Windows::Graphics::SizeInt32 poolSize{};
        bool fresh = false;
        bool cropped = false;
        winrt::hstring error;
    };

    std::shared_ptr<Latest> latest_;
    capture::Direct3D11CaptureFramePool pool_{nullptr};
    capture::GraphicsCaptureSession session_{nullptr};
    /// Where the processor can read pictures; copying goes to one while the other is read.
    struct Readable {
        winrt::com_ptr<ID3D11Texture2D> texture;
        D3D11_TEXTURE2D_DESC size{};
    };
    std::array<Readable, 2> readable_;
    std::unique_ptr<GpuConverter> converter_;
    bool onCard_ = false;  ///< The last picture did not go through these.
    int pending_ = -1;  ///< Copied, not known to be finished yet.
    int ready_ = -1;    ///< Copied a round ago, so read without waiting.
    Clock::time_point arrived_ = Clock::now();
};

}  // namespace

struct ScreenCapture::Platform {
    std::jthread worker;
};

QList<ScreenCapture::Source> ScreenCapture::windows() {
    QList<Source> result;
    EnumWindows(
        [](HWND window, LPARAM list) {
            if (!canBeShown(window))
                return TRUE;
            if (const auto name = titleOf(window); !name.isEmpty())
                reinterpret_cast<QList<Source>*>(list)->append({name, {}, window});
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&result));
    return result;
}

std::optional<ScreenCapture::Source> ScreenCapture::inFront(const std::any& given) {
    const auto* chosen = std::any_cast<HWND>(&given);
    HWND window = chosen ? *chosen : GetForegroundWindow();
    if (!window)
        return std::nullopt;
    window = GetAncestor(window, GA_ROOT);
    const auto program = programOf(window);
    if (!window || isPartOfWindows(window, program))
        return std::nullopt;
    window = mainWindowOf(window);
    if (!canBeShown(window) || IsIconic(window))
        return std::nullopt;
    const auto title = titleOf(window);
    return Source{title.isEmpty() ? program : title, {}, window};
}

std::optional<QList<ScreenCapture::Source>> ScreenCapture::ofDesktop(const std::optional<Source>&) { return std::nullopt; }
bool ScreenCapture::hasToAsk(const Source&) { return false; }
void ScreenCapture::ask(QObject*, std::function<void(const std::optional<Source>&, const QString&)>) {}
bool ScreenCapture::isWindow(const Source& source) { return !source.screen; }

bool ScreenCapture::same(const Source& a, const Source& b) {
    if (a.screen || b.screen)
        return a.screen == b.screen;
    const auto *one = std::any_cast<HWND>(&a.window), *other = std::any_cast<HWND>(&b.window);
    return one && other && *one == *other;
}

ScreenCapture::ScreenCapture(ScreenEngine& engine, QObject* parent)
    : QObject{parent}, engine_{engine}, platform_{std::make_unique<Platform>()} {}

ScreenCapture::~ScreenCapture() { stop(); }

void ScreenCapture::start(const Source& source, int fps) {
    stop();
    running_ = true;
    const int run = ++run_;
    const auto* chosen = std::any_cast<HWND>(&source.window);
    const HWND window = chosen ? *chosen : nullptr;
    HMONITOR monitor = nullptr;
    if (source.screen)
        if (const auto* native = source.screen->nativeInterface<QNativeInterface::QWindowsScreen>())
            monitor = native->handle();
    if (!window && !monitor) {
        fail(run);
        return;
    }
    platform_->worker = std::jthread{[this, run, window, monitor, fps](const std::stop_token& stop) {
        const auto exists = [&] {
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            return window ? IsWindow(window) : GetMonitorInfoW(monitor, &info);
        };
        winrt::init_apartment();
        // Windows wakes sleepers only every 15.6 ms otherwise, too coarse for 60 pictures a second.
        timeBeginPeriod(1);
        try {
            std::optional<Grabber> grabber{std::in_place, window, monitor};
            const std::chrono::microseconds interval{1'000'000 / fps};
            Clock::time_point submitted;
            auto next = Clock::now();
            bool cardWorks = true;
            int restarts = 0;
            Clock::time_point restarted;
            while (!stop.stop_requested()) try {
                if (!exists()) {
                    fail(run);
                    break;
                }
                if (!grabber || grabber->stale()) {
                    grabber.reset();
                    grabber.emplace(window, monitor);
                }
                if (cardWorks && engine_.wanted() && engine_.wantsGpuFrames()) {
                    const auto now = Clock::now();
                    try {
                        if (grabber->submitOnCard(engine_, now - submitted >= kRepeat))
                            submitted = now;
                    } catch (const std::runtime_error& e) {
                        log::warning(std::string{"screens: the graphics card cannot convert pictures: "} + e.what());
                        cardWorks = false;
                        continue;
                    }
                } else if (!engine_.wanted()) {
                    // Copying pictures that nobody looks at would take from a game.
                    grabber->wait();
                } else {
                    const bool changed = grabber->update();
                    const auto now = Clock::now();
                    if (changed || now - submitted >= kRepeat) {
                        submitted = now;
                        grabber->submitTo(engine_);
                    }
                }
                next = std::max(next + interval, Clock::now());
                std::this_thread::sleep_until(next);
            } catch (const winrt::hresult_error& e) {
                const auto now = Clock::now();
                if (now - restarted > kRestartsWithin)
                    restarts = 0;
                if (++restarts > kRestarts || !exists())
                    throw;
                restarted = now;
                log::warning("screens: the picture was lost, starting again: " + winrt::to_string(e.message()));
                grabber.reset();
                cardWorks = true;
                std::this_thread::sleep_for(kRestartPause);
            }
        } catch (const winrt::hresult_error& e) {
            fail(run, exists() ? QString::fromWCharArray(e.message().c_str()) : QString{});
        }
        timeEndPeriod(1);
        winrt::uninit_apartment();
    }};
}

void ScreenCapture::stop() {
    running_ = false;
    platform_->worker = {};  // Waits for it.
}

}  // namespace openspeak::app
