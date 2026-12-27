#include "core/h264_codec.hpp"

#include <windows.h>

#include <initguid.h>  // Before the others: defines their GUIDs in this file.

#include <codecapi.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/gpu_frame_windows.hpp"
#include "core/h264_stream.hpp"

namespace openspeak {
namespace {

using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

/// Nobody has a screen like this, but the network may claim so.
constexpr UINT32 kMaxSide = 8192;

/// With the code of Windows, which tells what went wrong in the log.
[[noreturn]] void fail(const char* what, HRESULT result) {
    char code[16];
    std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(result));
    throw std::runtime_error(std::string{what} + " (" + code + ")");
}

void check(HRESULT result, const char* what) {
    if (FAILED(result))
        fail(what, result);
}

/// Media Foundation, once for the whole process, and COM for the calling thread.
bool startMediaFoundation() {
    // mfplat.dll is loaded late (see CMakeLists.txt); without it, calling into it would crash.
    static const bool present = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) != nullptr;
    if (!present)
        return false;
    thread_local const bool com = [] {
        const auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE;
    }();
    static const bool started = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    return com && started;
}

std::string utf8(const wchar_t* text) {
    if (!text)
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(std::max(size, 1)) - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
}

struct Found {
    ComPtr<IMFTransform> transform;
    std::string name;
    UINT vendor = 0;  ///< Of the graphics card, 0 if unknown.
};

/// Whoever makes the graphics card that `device` is on.
UINT vendorOf(ID3D11Device* device) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC description{};
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetDesc(&description)))
        return 0;
    return description.VendorId;
}

/// Keeps a frame for as long as a sample with it is in use, which only the encoder knows.
class Keeper : public IUnknown {
public:
    explicit Keeper(std::shared_ptr<const GpuFrame> frame) : frame_{std::move(frame)} {}
    virtual ~Keeper() = default;
    Keeper(const Keeper&) = delete;
    Keeper& operator=(const Keeper&) = delete;

    STDMETHODIMP QueryInterface(REFIID type, void** out) override {
        if (!out)
            return E_POINTER;
        *out = type == __uuidof(IUnknown) ? static_cast<IUnknown*>(this) : nullptr;
        if (!*out)
            return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++count_; }
    STDMETHODIMP_(ULONG) Release() override {
        const auto left = --count_;
        if (left == 0)
            delete this;
        return left;
    }

private:
    std::atomic<ULONG> count_{1};
    std::shared_ptr<const GpuFrame> frame_;
};
/// {6E9A7C0B-3A0B-4C9E-9C52-5B1E6C1D7F42}, under which a sample has its Keeper.
constexpr GUID kKeeper{0x6e9a7c0b, 0x3a0b, 0x4c9e, {0x9c, 0x52, 0x5b, 0x1e, 0x6c, 0x1d, 0x7f, 0x42}};

/// Those of graphics cards keep threads and a place on the card until they are told to end, and
/// letting go of them is not enough.
void shutDown(ComPtr<IMFTransform>& transform) {
    if (ComPtr<IMFShutdown> shutdown; transform && SUCCEEDED(transform.As(&shutdown)))
        shutdown->Shutdown();
    transform.Reset();
}

/// The first transform of the category that turns `input` into `output` and starts.
/// Those of the graphics card made by `vendor` go first, if one is given.
Found findTransform(const GUID& category, UINT32 flags, const GUID& input, const GUID& output, UINT vendor = 0) {
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, input};
    MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, output};
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    if (FAILED(MFTEnumEx(category, flags | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &activates, &count)))
        return {};
    const auto vendorAt = [&](UINT32 i) -> UINT {
        // Written as "VEN_10DE".
        wchar_t* name = nullptr;
        UINT32 length = 0;
        if (FAILED(activates[i]->GetAllocatedString(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &name, &length)))
            return 0;
        const auto id = length > 4 ? static_cast<UINT>(std::wcstoul(name + 4, nullptr, 16)) : 0;
        CoTaskMemFree(name);
        return id;
    };
    std::vector<UINT32> order(count);
    std::iota(order.begin(), order.end(), 0u);
    if (vendor)
        std::ranges::stable_partition(order, [&](UINT32 i) { return vendorAt(i) == vendor; });
    Found found;
    for (const auto i : order) {
        if (!found.transform && SUCCEEDED(activates[i]->ActivateObject(IID_PPV_ARGS(&found.transform)))) {
            wchar_t* name = nullptr;
            UINT32 length = 0;
            if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &length))) {
                found.name = utf8(name);
                CoTaskMemFree(name);
            }
            found.vendor = vendorAt(i);
        }
        activates[i]->Release();
    }
    CoTaskMemFree(activates);
    return found;
}

void setCodecValue(ICodecAPI* api, const GUID& what, UINT32 value) {
    if (!api)
        return;
    VARIANT variant{};
    variant.vt = VT_UI4;
    variant.ulVal = value;
    api->SetValue(&what, &variant);  // Not every encoder knows every setting.
}

void setCodecFlag(ICodecAPI* api, const GUID& what, bool value) {
    if (!api)
        return;
    VARIANT variant{};
    variant.vt = VT_BOOL;
    variant.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    api->SetValue(&what, &variant);
}

std::vector<std::uint8_t> sampleBytes(IMFSample* sample) {
    ComPtr<IMFMediaBuffer> buffer;
    check(sample->ConvertToContiguousBuffer(&buffer), "cannot read the encoded frame");
    BYTE* data = nullptr;
    DWORD length = 0;
    check(buffer->Lock(&data, nullptr, &length), "cannot read the encoded frame");
    std::vector<std::uint8_t> bytes(data, data + length);
    buffer->Unlock();
    return bytes;
}

/// Room for an output sample, for transforms that do not bring their own.
/// `atLeast` for encoders that do not say how large their output may become, as Intel's: a key
/// frame of a screen is often larger than any fixed guess.
ComPtr<IMFSample> outputSample(IMFTransform* transform, DWORD atLeast = 0) {
    MFT_OUTPUT_STREAM_INFO info{};
    check(transform->GetOutputStreamInfo(0, &info), "no output stream");
    if (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))
        return nullptr;
    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buffer;
    check(MFCreateSample(&sample), "out of memory");
    check(MFCreateMemoryBuffer(std::max({info.cbSize, atLeast, DWORD{1 << 16}}), &buffer), "out of memory");
    sample->AddBuffer(buffer.Get());
    return sample;
}

}  // namespace

// --- Encoder ---

struct H264Encoder::Impl {
    ~Impl() { close(); }

    void close() {
        if (transform) {
            transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        }
        events.Reset();
        api.Reset();
        shutDown(transform);
        manager.Reset();
        device.Reset();
        width = height = 0;
        inputsWanted = 0;
        ready.clear();
    }

    /// With `card`, pictures come as textures of it, otherwise in ordinary memory.
    void start(int frameWidth, int frameHeight, ID3D11Device* card) {
        close();
        auto found = findTransform(MFT_CATEGORY_VIDEO_ENCODER, flags, MFVideoFormat_NV12, MFVideoFormat_H264,
                                   card ? vendorOf(card) : 0);
        if (!found.transform)
            throw std::runtime_error("the H.264 encoder is gone");
        transform = std::move(found.transform);
        ComPtr<IMFAttributes> attributes;
        UINT32 async = 0;
        if (SUCCEEDED(transform->GetAttributes(&attributes)) &&
            SUCCEEDED(attributes->GetUINT32(MF_TRANSFORM_ASYNC, &async)) && async) {
            check(attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE), "cannot unlock the encoder");
            check(transform.As(&events), "the encoder sends no events");
        }
        if (card) {
            const auto vendor = vendorOf(card);
            if (found.vendor && vendor && found.vendor != vendor)
                throw std::runtime_error("the encoder belongs to another graphics card");
            UINT32 aware = 0;
            if (!attributes || FAILED(attributes->GetUINT32(MF_SA_D3D11_AWARE, &aware)) || !aware)
                throw std::runtime_error("the encoder takes pictures from ordinary memory only");
            UINT token = 0;
            check(MFCreateDXGIDeviceManager(&token, &manager), "out of memory");
            check(manager->ResetDevice(card, token), "the encoder cannot use this graphics card");
            check(transform->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager.Get())),
                  "the encoder cannot use this graphics card");
        }
        transform.As(&api);
        setCodecValue(api.Get(), CODECAPI_AVEncCommonRateControlMode,
                      static_cast<UINT32>(tuning.rateControl.value_or(eAVEncCommonRateControlMode_CBR)));
        if (tuning.qualityVsSpeed)
            setCodecValue(api.Get(), CODECAPI_AVEncCommonQualityVsSpeed,
                          static_cast<UINT32>(std::clamp(*tuning.qualityVsSpeed, 0, 100)));
        setRate();
        // Each picture out at once, as receivers are waiting for it.
        setCodecFlag(api.Get(), CODECAPI_AVLowLatencyMode, true);
        if (attributes)
            attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        setCodecValue(api.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        // Key frames come when receivers ask for one.
        setCodecValue(api.Get(), CODECAPI_AVEncMPVGOPSize, static_cast<UINT32>(fps) * 600);

        ComPtr<IMFMediaType> output;
        check(MFCreateMediaType(&output), "out of memory");
        output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        output->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(kbps) * 1000);
        MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE, frameWidth, frameHeight);
        MFSetAttributeRatio(output.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(output.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        output->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        output->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        describeColors(output.Get());
        check(transform->SetOutputType(0, output.Get(), 0), "the encoder takes no H.264 of this size");

        ComPtr<IMFMediaType> input;
        check(MFCreateMediaType(&input), "out of memory");
        input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, frameWidth, frameHeight);
        MFSetAttributeRatio(input.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(input.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        describeColors(input.Get());
        check(transform->SetInputType(0, input.Get(), 0), "the encoder takes no pictures of this size");

        check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "the encoder does not start");
        check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "the encoder does not start");
        width = frameWidth;
        height = frameHeight;
        startedFps = fps;
        device = card;
        if (ComPtr<IMFMediaType> type; SUCCEEDED(transform->GetOutputCurrentType(0, &type)))
            readParameterSets(type.Get());
    }

    /// As fromBgra() makes them. Written into the stream, so that players other than ours, such as
    /// browsers, show the same colors.
    static void describeColors(IMFMediaType* type) {
        type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        type->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        type->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    }

    /// The bitrate, and with a variable one the most it may reach.
    void setRate() {
        const auto mode = tuning.rateControl.value_or(eAVEncCommonRateControlMode_CBR);
        const auto most = static_cast<UINT32>(kbps) * 1000;
        const bool variable = mode == eAVEncCommonRateControlMode_PeakConstrainedVBR ||
                              mode == eAVEncCommonRateControlMode_Quality ||
                              mode == eAVEncCommonRateControlMode_LowDelayVBR;
        setCodecValue(api.Get(), CODECAPI_AVEncCommonMeanBitRate, variable ? most / 5 * 4 : most);
        if (variable)
            setCodecValue(api.Get(), CODECAPI_AVEncCommonMaxBitRate, most);
        if (tuning.bufferMs)
            setCodecValue(api.Get(), CODECAPI_AVEncCommonBufferSize,
                          static_cast<UINT32>(static_cast<std::uint64_t>(most) * std::clamp(*tuning.bufferMs, 1, 5000) / 1000));
    }

    void readParameterSets(IMFMediaType* type) {
        UINT32 size = 0;
        if (FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) || size == 0)
            return;
        std::vector<std::uint8_t> header(size);
        if (SUCCEEDED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header.data(), size, nullptr)))
            parameterSets = std::move(header);
    }

    static ComPtr<IMFSample> inputSample(const VideoFrame& frame) {
        const auto pixels = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
        ComPtr<IMFMediaBuffer> buffer;
        check(MFCreateMemoryBuffer(static_cast<DWORD>(pixels * 3 / 2), &buffer), "out of memory");
        BYTE* data = nullptr;
        check(buffer->Lock(&data, nullptr, nullptr), "out of memory");
        std::memcpy(data, frame.y.data(), pixels);
        // NV12: the two color planes interleaved.
        auto* uv = data + pixels;
        for (std::size_t i = 0; i < frame.u.size(); ++i) {
            uv[2 * i] = frame.u[i];
            uv[2 * i + 1] = frame.v[i];
        }
        buffer->Unlock();
        buffer->SetCurrentLength(static_cast<DWORD>(pixels * 3 / 2));
        ComPtr<IMFSample> sample;
        check(MFCreateSample(&sample), "out of memory");
        sample->AddBuffer(buffer.Get());
        return sample;
    }

    static ComPtr<IMFSample> inputSample(const std::shared_ptr<const GpuFrame>& frame) {
        ComPtr<IMFMediaBuffer> buffer;
        check(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D),
                                        static_cast<const D3dFrame&>(*frame).texture(), 0, FALSE, &buffer),
              "the encoder cannot use the texture");
        ComPtr<IMF2DBuffer> picture;
        DWORD length = 0;
        if (SUCCEEDED(buffer.As(&picture)) && SUCCEEDED(picture->GetContiguousLength(&length)))
            buffer->SetCurrentLength(length);
        ComPtr<IMFSample> sample;
        check(MFCreateSample(&sample), "out of memory");
        sample->AddBuffer(buffer.Get());
        ComPtr<IUnknown> keeper;
        keeper.Attach(new Keeper{frame});
        check(sample->SetUnknown(kKeeper, keeper.Get()), "out of memory");
        return sample;
    }

    /// Takes one event if there is one; waits up to `patience` for it.
    bool nextEvent(MediaEventType& type, std::chrono::milliseconds patience) {
        const auto until = std::chrono::steady_clock::now() + patience;
        for (;;) {
            ComPtr<IMFMediaEvent> event;
            const auto result = events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
            if (SUCCEEDED(result)) {
                check(event->GetType(&type), "a broken event");
                return true;
            }
            if (result != MF_E_NO_EVENTS_AVAILABLE)
                fail("the encoder failed", result);
            if (std::chrono::steady_clock::now() >= until)
                return false;
            std::this_thread::sleep_for(1ms);
        }
    }

    /// One finished picture, as the encoder gave it.
    struct Output {
        std::vector<std::uint8_t> data;
        bool key = false;
        std::int64_t ms = 0;
    };

    /// Returns false if there was nothing.
    bool takeOutput() {
        // Never more than the picture itself, as it was put in.
        auto sample = outputSample(transform.Get(), static_cast<DWORD>(width) * static_cast<DWORD>(height) * 3 / 2);
        MFT_OUTPUT_DATA_BUFFER output{};
        output.pSample = sample.Get();
        DWORD status = 0;
        const auto result = transform->ProcessOutput(0, 1, &output, &status);
        ComPtr<IMFSample> produced;
        produced.Attach(sample ? nullptr : output.pSample);
        if (output.pEvents)
            output.pEvents->Release();
        if (result == MF_E_TRANSFORM_NEED_MORE_INPUT)
            return false;
        if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
            ComPtr<IMFMediaType> type;
            check(transform->GetOutputAvailableType(0, 0, &type), "the encoder changed its output");
            check(transform->SetOutputType(0, type.Get(), 0), "the encoder changed its output");
            readParameterSets(type.Get());
            // An asynchronous encoder, as Intel's, says again when the picture is ready, and
            // answers E_UNEXPECTED when asked before.
            return events ? false : takeOutput();
        }
        check(result, "the encoder gave no picture");
        IMFSample* done = sample ? sample.Get() : produced.Get();
        // Each picture by itself, with the time of its own: one late picture glued to the next
        // would show only one of them.
        Output out{sampleBytes(done), false, lastInputMs};
        LONGLONG time = 0;
        if (SUCCEEDED(done->GetSampleTime(&time)))
            out.ms = time / 10'000;
        UINT32 clean = 0;
        if (SUCCEEDED(done->GetUINT32(MFSampleExtension_CleanPoint, &clean)) && clean)
            out.key = true;
        if (!out.data.empty())
            ready.push_back(std::move(out));
        return true;
    }

    /// Hands the picture over and collects what comes out for it.
    void run(IMFSample* input) {
        if (!events) {
            check(transform->ProcessInput(0, input, 0), "the encoder refused the picture");
            while (takeOutput()) {
            }
            return;
        }
        // Asynchronous, as encoders of graphics cards are: it says when it wants a picture and
        // when it has something.
        MediaEventType type = MEUnknown;
        while (inputsWanted == 0) {
            if (!nextEvent(type, 2000ms))
                throw std::runtime_error("the encoder wants no pictures");
            if (type == METransformNeedInput)
                ++inputsWanted;
            else if (type == METransformHaveOutput)
                takeOutput();
        }
        const auto before = ready.size();
        check(transform->ProcessInput(0, input, 0), "the encoder refused the picture");
        --inputsWanted;
        // With low latency the picture follows soon. One that comes later goes out on its own
        // with the next call, before the picture of that one.
        auto patience = 100ms;
        while (nextEvent(type, ready.size() == before ? patience : 0ms)) {
            if (type == METransformNeedInput)
                ++inputsWanted;
            else if (type == METransformHaveOutput)
                takeOutput();
            patience = 20ms;
        }
    }

    UINT32 flags = MFT_ENUM_FLAG_HARDWARE;
    std::string name;
    ComPtr<IMFTransform> transform;
    ComPtr<IMFMediaEventGenerator> events;
    ComPtr<ICodecAPI> api;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<ID3D11Device> device;  ///< Where pictures are; nothing for ordinary memory.
    int width = 0, height = 0;
    int kbps = 2000, fps = 15, startedFps = 15;
    H264Tuning tuning;
    int inputsWanted = 0;
    std::int64_t lastInputMs = 0;
    std::deque<Output> ready;
    std::vector<std::uint8_t> parameterSets;
    /// The picture before, to know whether the next one is the same.
    VideoFrame previous;
    std::weak_ptr<const GpuFrame> previousCard;
    int changes = 0;   ///< Pictures that differed from the one before, since the last key frame.
    int stillFor = 0;  ///< Pictures that were the same, since the last that differed.

    bool same(const VideoFrame& frame) {
        const bool unchanged = !previous.empty() && previous.width == frame.width &&
                               previous.height == frame.height && previous.y == frame.y && previous.u == frame.u &&
                               previous.v == frame.v;
        if (!unchanged)
            previous = frame;
        previousCard.reset();
        return unchanged;
    }

    /// One on the card is the same if it is the very same frame: the screen engine repeats it so.
    bool same(const std::shared_ptr<const GpuFrame>& frame) {
        const bool unchanged = previousCard.lock() == frame;
        previousCard = frame;
        previous = {};
        return unchanged;
    }


    template <typename Frame>
    std::optional<EncodedFrame> encode(const Frame& frame, int frameWidth, int frameHeight, ID3D11Device* card,
                                       std::int64_t ms, bool key) {
        try {
            // Comparing pictures in memory costs time, which only this setting makes worth it.
            const bool unchanged = tuning.refresh && same(frame);
            if (!unchanged)
                ++changes;
            else if (tuning.refresh && changes > 0 && ++stillFor >= *tuning.refresh)
                key = true;  // Sharp again at once, after moving.
            if (!unchanged)
                stillFor = 0;
            if (key)
                changes = stillFor = 0;
            bool started = false;
            if (!transform || width != frameWidth || height != frameHeight || device.Get() != card) {
                start(frameWidth, frameHeight, card);
                started = true;  // A new stream begins with a key frame anyway.
            }
            if (key && !started) {
                VARIANT variant{};
                variant.vt = VT_UI4;
                variant.ulVal = 1;
                // Without this, only starting over gives one.
                if (!api || FAILED(api->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &variant)))
                    start(frameWidth, frameHeight, card);
            }
            lastInputMs = ms;
            const auto input = inputSample(frame);
            input->SetSampleTime(ms * 10'000);
            input->SetSampleDuration(10'000'000 / std::max(startedFps, 1));
            run(input.Get());
        } catch (...) {
            close();
            throw;
        }
        return next();
    }

    std::optional<EncodedFrame> next() {
        if (ready.empty())
            return std::nullopt;
        auto out = std::move(ready.front());
        ready.pop_front();
        const bool key = out.key || isH264Key(out.data);
        return EncodedFrame{tidyH264(out.data, parameterSets, key), key, static_cast<std::uint32_t>(out.ms * 90),
                            VideoCodec::H264};
    }
};

H264Encoder::H264Encoder(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
H264Encoder::~H264Encoder() = default;

std::unique_ptr<H264Encoder> H264Encoder::create(bool software) {
    if (!startMediaFoundation())
        return nullptr;
    auto impl = std::make_unique<Impl>();
    auto found = findTransform(MFT_CATEGORY_VIDEO_ENCODER, impl->flags, MFVideoFormat_NV12, MFVideoFormat_H264);
    if (!found.transform && software) {
        impl->flags = MFT_ENUM_FLAG_SYNCMFT;
        found = findTransform(MFT_CATEGORY_VIDEO_ENCODER, impl->flags, MFVideoFormat_NV12, MFVideoFormat_H264);
    }
    if (!found.transform)
        return nullptr;
    impl->name = found.name.empty() ? "H.264 encoder" : found.name;
    shutDown(found.transform);  // It was only to see whether there is one.
    // Each start looks for it again, as a stream of another size needs a new one.
    return std::unique_ptr<H264Encoder>{new H264Encoder{std::move(impl)}};
}

void H264Encoder::setTarget(int kbps, int fps) {
    auto& s = *impl_;
    if (fps != s.fps)
        s.close();  // Set when starting.
    s.fps = std::max(fps, 1);
    if (kbps == s.kbps)
        return;
    s.kbps = kbps;
    if (s.api)
        s.setRate();
}

void H264Encoder::setTuning(const H264Tuning& tuning) {
    impl_->tuning = tuning;
    impl_->close();
}

std::optional<EncodedFrame> H264Encoder::encode(const VideoFrame& frame, std::int64_t ms, bool key) {
    if (frame.empty())
        return std::nullopt;
    return impl_->encode(frame, frame.width, frame.height, nullptr, ms, key);
}

std::optional<EncodedFrame> H264Encoder::encode(const std::shared_ptr<const GpuFrame>& frame, std::int64_t ms,
                                                bool key) {
    if (!frame)
        return std::nullopt;
    return impl_->encode(frame, frame->width(), frame->height(), static_cast<const D3dFrame&>(*frame).device(), ms,
                         key);
}

std::optional<EncodedFrame> H264Encoder::more() { return impl_->next(); }

const std::string& H264Encoder::name() const { return impl_->name; }

// --- Decoder ---

struct H264Decoder::Impl {
    ~Impl() {
        if (transform)
            transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }

    bool start(bool onCard) {
        auto found = findTransform(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT, MFVideoFormat_H264,
                                   MFVideoFormat_NV12);
        if (!found.transform)
            return false;
        transform = std::move(found.transform);
        ComPtr<IMFAttributes> attributes;
        // Otherwise it holds frames back to reorder them, which screens never need.
        if (SUCCEEDED(transform->GetAttributes(&attributes)))
            attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        if (onCard && !useCard(attributes.Get()))
            return false;
        ComPtr<IMFMediaType> input;
        if (FAILED(MFCreateMediaType(&input)))
            return false;
        input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (FAILED(transform->SetInputType(0, input.Get(), 0)) || !chooseOutput())
            return false;
        transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }

    /// A device of its own, as Qt's is used on another thread; pictures go to whoever draws them
    /// through textures both can open.
    bool useCard(IMFAttributes* attributes) {
        UINT32 aware = 0;
        if (!attributes || FAILED(attributes->GetUINT32(MF_SA_D3D11_AWARE, &aware)) || !aware)
            return false;
        constexpr UINT kFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, kFlags, nullptr, 0,
                                     D3D11_SDK_VERSION, &device, nullptr, nullptr)))
            return false;
        ComPtr<ID3D11Multithread> multithread;
        // The decoder works with it on threads of its own.
        if (SUCCEEDED(device.As(&multithread)))
            multithread->SetMultithreadProtected(TRUE);
        UINT token = 0;
        if (FAILED(MFCreateDXGIDeviceManager(&token, &manager)) || FAILED(manager->ResetDevice(device.Get(), token)) ||
            FAILED(transform->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager.Get()))))
            return false;
        try {
            pool = std::make_unique<SharedFramePool>(device.Get());
        } catch (const std::exception&) {
            return false;
        }
        return true;
    }

    /// Nothing if the picture is in ordinary memory after all, or while too many are in use.
    std::shared_ptr<const GpuFrame> onCard(IMFSample* sample, bool& inMemory) const {
        inMemory = false;
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFDXGIBuffer> texture;
        if (FAILED(sample->GetBufferByIndex(0, &buffer)) || FAILED(buffer.As(&texture))) {
            inMemory = true;
            return nullptr;
        }
        ComPtr<ID3D11Texture2D> resource;
        UINT subresource = 0;
        check(texture->GetResource(IID_PPV_ARGS(&resource)), "cannot read the picture");
        check(texture->GetSubresourceIndex(&subresource), "cannot read the picture");
        const auto width = static_cast<int>(shownWidth) & ~1, height = static_cast<int>(shownHeight) & ~1;
        if (width < 2 || height < 2)
            throw std::runtime_error("a picture of the wrong size");
        return pool->copy(resource.Get(), subresource, width, height);
    }

    /// NV12, and what the picture looks like in it.
    bool chooseOutput() {
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> type;
            if (FAILED(transform->GetOutputAvailableType(0, i, &type)))
                return false;
            GUID subtype{};
            if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != MFVideoFormat_NV12)
                continue;
            if (FAILED(transform->SetOutputType(0, type.Get(), 0)))
                return false;
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
            codedWidth = w;
            codedHeight = h;
            shownWidth = w;
            shownHeight = h;
            MFVideoArea area{};
            if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area),
                                        sizeof(area), nullptr))) {
                shownWidth = std::min<UINT32>(area.Area.cx, w);
                shownHeight = std::min<UINT32>(area.Area.cy, h);
            }
            UINT32 stride = 0;
            pitch = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))
                        ? static_cast<UINT32>(std::abs(static_cast<INT32>(stride)))
                        : w;
            return true;
        }
    }

    VideoFrame picture(IMFSample* sample) const {
        ComPtr<IMFMediaBuffer> buffer;
        check(sample->ConvertToContiguousBuffer(&buffer), "cannot read the picture");
        BYTE* data = nullptr;
        DWORD length = 0;
        check(buffer->Lock(&data, nullptr, &length), "cannot read the picture");
        const auto width = static_cast<int>(shownWidth) & ~1, height = static_cast<int>(shownHeight) & ~1;
        const std::size_t needed = static_cast<std::size_t>(pitch) * codedHeight * 3 / 2;
        if (width < 2 || height < 2 || pitch < shownWidth || length < needed) {
            buffer->Unlock();
            throw std::runtime_error("a picture of the wrong size");
        }
        VideoFrame frame{width, height};
        for (int row = 0; row < height; ++row)
            std::memcpy(frame.y.data() + static_cast<std::size_t>(row) * width,
                        data + static_cast<std::size_t>(row) * pitch, static_cast<std::size_t>(width));
        const auto* uv = data + static_cast<std::size_t>(pitch) * codedHeight;
        for (int row = 0; row < height / 2; ++row)
            for (int column = 0; column < width / 2; ++column) {
                const auto* pair = uv + static_cast<std::size_t>(row) * pitch + 2 * column;
                const auto at = static_cast<std::size_t>(row) * (width / 2) + column;
                frame.u[at] = pair[0];
                frame.v[at] = pair[1];
            }
        buffer->Unlock();
        return frame;
    }

    ComPtr<IMFTransform> transform;
    UINT32 codedWidth = 0, codedHeight = 0, shownWidth = 0, shownHeight = 0, pitch = 0;
    ComPtr<ID3D11Device> device;
    ComPtr<IMFDXGIDeviceManager> manager;
    std::unique_ptr<SharedFramePool> pool;
};

H264Decoder::H264Decoder(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
H264Decoder::~H264Decoder() = default;

std::unique_ptr<H264Decoder> H264Decoder::create(bool onCard) {
    if (!startMediaFoundation())
        return nullptr;
    auto impl = std::make_unique<Impl>();
    if (!impl->start(onCard))
        return nullptr;
    return std::unique_ptr<H264Decoder>{new H264Decoder{std::move(impl)}};
}

bool H264Decoder::available() {
    // On a thread of its own, which is sure to have COM as needed.
    static const bool result = [] {
        bool works = false;
        std::thread{[&works] { works = create() != nullptr; }}.join();
        return works;
    }();
    return result;
}

H264Decoder::Result H264Decoder::decode(std::span<const std::uint8_t> data) {
    auto& s = *impl_;
    Result result;
    try {
        ComPtr<IMFMediaBuffer> buffer;
        check(MFCreateMemoryBuffer(static_cast<DWORD>(data.size()), &buffer), "out of memory");
        BYTE* bytes = nullptr;
        check(buffer->Lock(&bytes, nullptr, nullptr), "out of memory");
        std::memcpy(bytes, data.data(), data.size());
        buffer->Unlock();
        buffer->SetCurrentLength(static_cast<DWORD>(data.size()));
        ComPtr<IMFSample> sample;
        check(MFCreateSample(&sample), "out of memory");
        sample->AddBuffer(buffer.Get());
        if (FAILED(s.transform->ProcessInput(0, sample.Get(), 0)))
            return result;
        for (;;) {
            auto out = outputSample(s.transform.Get());
            MFT_OUTPUT_DATA_BUFFER output{};
            output.pSample = out.Get();
            DWORD status = 0;
            const auto processed = s.transform->ProcessOutput(0, 1, &output, &status);
            ComPtr<IMFSample> produced;
            produced.Attach(out ? nullptr : output.pSample);
            if (output.pEvents)
                output.pEvents->Release();
            if (processed == MF_E_TRANSFORM_NEED_MORE_INPUT)
                break;
            if (processed == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (!s.chooseOutput() || s.codedWidth > kMaxSide || s.codedHeight > kMaxSide)
                    return result;
                continue;
            }
            if (FAILED(processed))
                return result;
            auto* picture = out ? out.Get() : produced.Get();
            bool inMemory = true;
            if (s.pool) {
                result.card = s.onCard(picture, inMemory);
                if (result.card)
                    result.frame.reset();
            }
            if (inMemory) {
                result.frame = s.picture(picture);
                result.card.reset();
            }
        }
        result.ok = true;
    } catch (const std::exception&) {
        result = {};
    }
    return result;
}

}  // namespace openspeak
