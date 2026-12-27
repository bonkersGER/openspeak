// Taken from the X server directly: Qt Multimedia shows all screens at once if there are several, and
// of a window only what no other one covers.

#include "app/screen_grabber_linux.hpp"

#include <sys/ipc.h>
#include <sys/shm.h>
#include <xcb/composite.h>
#include <xcb/shm.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "app/screen_capture.hpp"
#include "core/log.hpp"

namespace openspeak::app {
namespace {

struct Free {
    void operator()(void* data) const { std::free(data); }
};
template <class T>
using Reply = std::unique_ptr<T, Free>;

/// More windows inside each other than any program has.
constexpr int kDeepest = 32;

/// A connection of its own. Unlike with Xlib, an error only means that there is no answer, which
/// happens all the time as windows come and go.
class Server {
public:
    Server() {
        int number = 0;
        connection_ = xcb_connect(nullptr, &number);
        auto screens = xcb_setup_roots_iterator(xcb_get_setup(connection_));
        for (; screens.rem > 1 && number > 0; --number)
            xcb_screen_next(&screens);
        if (xcb_connection_has_error(connection_) || !screens.data) {
            xcb_disconnect(connection_);
            throw std::runtime_error{"no X server answers"};
        }
        screen_ = screens.data;
    }
    ~Server() { xcb_disconnect(connection_); }
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    operator xcb_connection_t*() const { return connection_; }
    xcb_window_t root() const { return screen_->root; }
    const xcb_screen_t& screen() const { return *screen_; }
    bool has(xcb_extension_t& extension) const {
        const auto* data = xcb_get_extension_data(connection_, &extension);
        return data && data->present;
    }

    xcb_atom_t atom(const std::string& name) const {
        auto& atom = atoms_[name];
        if (!atom)
            if (const Reply<xcb_intern_atom_reply_t> reply{xcb_intern_atom_reply(
                    connection_, xcb_intern_atom(connection_, 0, static_cast<std::uint16_t>(name.size()), name.data()),
                    nullptr)})
                atom = reply->atom;
        return atom;
    }

    /// A property made of numbers, such as other windows. Empty if there is none.
    std::vector<std::uint32_t> numbers(xcb_window_t window, const std::string& name) const {
        const auto reply = property(window, name);
        if (!reply || reply->format != 32)
            return {};
        const auto* first = static_cast<const std::uint32_t*>(xcb_get_property_value(reply.get()));
        return {first, first + reply->value_len};
    }
    QString text(xcb_window_t window, const std::string& name) const {
        const auto reply = property(window, name);
        if (!reply || reply->format != 8)
            return {};
        const QByteArrayView value{static_cast<const char*>(xcb_get_property_value(reply.get())),
                                   xcb_get_property_value_length(reply.get())};
        return reply->type == XCB_ATOM_STRING ? QString::fromLatin1(value) : QString::fromUtf8(value);
    }

    QString titleOf(xcb_window_t window) const {
        const auto title = text(window, "_NET_WM_NAME").trimmed();
        return title.isEmpty() ? text(window, "WM_NAME").trimmed() : title;
    }

    /// Whether it is a window as people see it: not a panel, the desktop or a menu.
    bool canBeShown(xcb_window_t window) const {
        const Reply<xcb_get_window_attributes_reply_t> attributes{
            xcb_get_window_attributes_reply(connection_, xcb_get_window_attributes(connection_, window), nullptr)};
        if (!attributes || attributes->_class != XCB_WINDOW_CLASS_INPUT_OUTPUT || attributes->override_redirect)
            return false;
        // The first type it knows counts, and those without any are ordinary ones.
        const auto types = numbers(window, "_NET_WM_WINDOW_TYPE");
        if (!types.empty() && std::ranges::none_of(types, [this](auto type) {
                return type == atom("_NET_WM_WINDOW_TYPE_NORMAL") || type == atom("_NET_WM_WINDOW_TYPE_DIALOG");
            }))
            return false;
        return std::ranges::none_of(numbers(window, "_NET_WM_STATE"),
                                    [this](auto state) { return state == atom("_NET_WM_STATE_SKIP_TASKBAR"); }) &&
               !titleOf(window).isEmpty();
    }

    /// The windows of all programs.
    std::vector<xcb_window_t> clients() const {
        auto list = numbers(root(), "_NET_CLIENT_LIST");
        if (!list.empty() || !numbers(root(), "_NET_SUPPORTING_WM_CHECK").empty())
            return list;
        // Nobody manages the windows, so they are what is on the screen.
        const Reply<xcb_query_tree_reply_t> tree{
            xcb_query_tree_reply(connection_, xcb_query_tree(connection_, root()), nullptr)};
        if (tree)
            list.assign(xcb_query_tree_children(tree.get()),
                        xcb_query_tree_children(tree.get()) + xcb_query_tree_children_length(tree.get()));
        return list;
    }

private:
    Reply<xcb_get_property_reply_t> property(xcb_window_t window, const std::string& name) const {
        constexpr std::uint32_t kLongest = 16 * 1024;
        return Reply<xcb_get_property_reply_t>{xcb_get_property_reply(
            connection_, xcb_get_property(connection_, 0, window, atom(name), XCB_ATOM_ANY, 0, kLongest), nullptr)};
    }

    xcb_connection_t* connection_ = nullptr;
    const xcb_screen_t* screen_ = nullptr;
    mutable std::map<std::string, xcb_atom_t> atoms_;
};

/// Memory that the X server writes pictures into. Not possible for one on another computer.
class SharedMemory {
public:
    SharedMemory(const Server& server, std::size_t size) : server_{server}, size_{size} {
        const int id = shmget(IPC_PRIVATE, size, IPC_CREAT | 0600);
        if (id < 0)
            return;
        void* data = shmat(id, nullptr, 0);
        if (data != reinterpret_cast<void*>(-1)) {
            segment_ = xcb_generate_id(server_);
            const Reply<xcb_generic_error_t> error{xcb_request_check(
                server_, xcb_shm_attach_checked(server_, segment_, static_cast<std::uint32_t>(id), 0))};
            if (error)
                shmdt(data);
            else
                data_ = static_cast<std::uint8_t*>(data);
        }
        // Gone as soon as neither of us uses it, even after a crash.
        shmctl(id, IPC_RMID, nullptr);
    }
    ~SharedMemory() {
        if (!data_)
            return;
        xcb_shm_detach(server_, segment_);
        shmdt(data_);
    }
    SharedMemory(const SharedMemory&) = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;

    std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    xcb_shm_seg_t segment() const { return segment_; }

private:
    const Server& server_;
    std::size_t size_;
    std::uint8_t* data_ = nullptr;
    xcb_shm_seg_t segment_ = 0;
};

class X11Grabber : public ScreenGrabber {
public:
    X11Grabber() : shares_{server_.has(xcb_shm_id)} {
        if (server_.has(xcb_xfixes_id)) {
            // Before anything else, the server wants to know which version we speak.
            const Reply<xcb_xfixes_query_version_reply_t> version{xcb_xfixes_query_version_reply(
                server_, xcb_xfixes_query_version(server_, XCB_XFIXES_MAJOR_VERSION, XCB_XFIXES_MINOR_VERSION),
                nullptr)};
            knowsPointer_ = version != nullptr;
        }
    }

    void idle() override { listen(); }

    bool update() override {
        listen();
        const auto part = locate();
        if (!part || part->area.isEmpty() || !take(*part))
            return false;
        const auto size = part->area.size();
        const auto bytes = static_cast<std::size_t>(size.width()) * size.height() * 4;
        drawPointer(*part);
        if (size == size_ && std::memcmp(latest_.data(), taken_, bytes) == 0)
            return false;
        size_ = size;
        latest_.assign(taken_, taken_ + bytes);
        return true;
    }

    Picture picture() const override {
        if (latest_.empty())
            return {};
        return {latest_.data(), static_cast<std::size_t>(size_.width()) * 4, size_.width(), size_.height()};
    }

protected:
    /// What to take pictures of, all in pixels.
    struct Part {
        xcb_drawable_t from;
        QRect area;  ///< Within that.
        QPoint place;  ///< Where the area begins on the root window, which counts for the pointer.
        std::uint8_t depth;
        xcb_visualid_t visual;
    };
    void listen() {
        // Errors for which nobody waits, which only mean that something has changed again.
        while (const Reply<xcb_generic_event_t> event{xcb_poll_for_event(server_)}) {
        }
        if (xcb_connection_has_error(server_))
            throw std::runtime_error{"the X server has gone"};
    }
    /// Nothing if it cannot be seen right now.
    virtual std::optional<Part> locate() = 0;
    virtual bool hasPointer() const { return true; }

    Server server_;

private:
    bool take(const Part& part) {
        const auto bytes = static_cast<std::size_t>(part.area.width()) * part.area.height() * 4;
        check(part);
        const auto x = static_cast<std::int16_t>(part.area.x()), y = static_cast<std::int16_t>(part.area.y());
        const auto width = static_cast<std::uint16_t>(part.area.width()),
                   height = static_cast<std::uint16_t>(part.area.height());
        if (shares_ && (!memory_ || memory_->size() < bytes)) {
            memory_ = std::make_unique<SharedMemory>(server_, bytes);
            if (!memory_->data()) {
                log::info("screens: the X server cannot share memory, so pictures take longer");
                memory_.reset();
                shares_ = false;
            }
        }
        // No answer: the window has changed since we looked.
        if (shares_) {
            const Reply<xcb_shm_get_image_reply_t> reply{xcb_shm_get_image_reply(
                server_,
                xcb_shm_get_image(server_, part.from, x, y, width, height, ~0u, XCB_IMAGE_FORMAT_Z_PIXMAP,
                                  memory_->segment(), 0),
                nullptr)};
            if (!reply || reply->size < bytes)
                return false;
            taken_ = memory_->data();
        } else {
            sent_.reset(xcb_get_image_reply(
                server_, xcb_get_image(server_, XCB_IMAGE_FORMAT_Z_PIXMAP, part.from, x, y, width, height, ~0u),
                nullptr));
            if (!sent_ || static_cast<std::size_t>(xcb_get_image_data_length(sent_.get())) < bytes)
                return false;
            taken_ = xcb_get_image_data(sent_.get());
        }
        if (std::ranges::equal(masks_, kUsual))
            return true;
        // Screens with 30 bits for the colors, for example.
        for (std::size_t i = 0; i < bytes; i += 4) {
            std::uint32_t pixel = 0;
            std::memcpy(&pixel, taken_ + i, 4);
            for (std::size_t color = 0; color < 3; ++color) {
                const auto mask = masks_[color];
                const auto value = mask ? static_cast<std::uint64_t>((pixel & mask) >> std::countr_zero(mask)) * 255 /
                                              (mask >> std::countr_zero(mask))
                                        : 0;
                taken_[i + 2 - color] = static_cast<std::uint8_t>(value);
            }
        }
        return true;
    }

    /// Finds out how pixels are stored, if that is not known yet.
    void check(const Part& part) {
        if (part.visual == visual_)
            return;
        const auto* setup = xcb_get_setup(server_);
        bool wide = false;
        for (auto format = xcb_setup_pixmap_formats_iterator(setup); format.rem; xcb_format_next(&format))
            wide = wide || (format.data->depth == part.depth && format.data->bits_per_pixel == 32);
        if (!wide || setup->image_byte_order != XCB_IMAGE_ORDER_LSB_FIRST)
            throw std::runtime_error{"the screen shows too few colors"};
        for (auto depth = xcb_screen_allowed_depths_iterator(&server_.screen()); depth.rem; xcb_depth_next(&depth))
            for (auto visual = xcb_depth_visuals_iterator(depth.data); visual.rem; xcb_visualtype_next(&visual))
                if (visual.data->visual_id == part.visual) {
                    masks_ = {visual.data->red_mask, visual.data->green_mask, visual.data->blue_mask};
                    visual_ = part.visual;
                    return;
                }
        throw std::runtime_error{"the X server does not say how it stores colors"};
    }

    /// Pictures come without it.
    void drawPointer(const Part& part) {
        if (!knowsPointer_ || !hasPointer())
            return;
        const Reply<xcb_xfixes_get_cursor_image_reply_t> pointer{
            xcb_xfixes_get_cursor_image_reply(server_, xcb_xfixes_get_cursor_image(server_), nullptr)};
        if (!pointer)
            return;
        const auto* pixels = xcb_xfixes_get_cursor_image_cursor_image(pointer.get());
        const QPoint corner = QPoint{pointer->x - pointer->xhot, pointer->y - pointer->yhot} - part.place;
        const auto seen = QRect{corner, QSize{pointer->width, pointer->height}} & QRect{{}, part.area.size()};
        for (int y = seen.top(); y <= seen.bottom(); ++y)
            for (int x = seen.left(); x <= seen.right(); ++x) {
                // Its colors have been multiplied by how much of it covers what is below.
                const auto color = pixels[(y - corner.y()) * pointer->width + x - corner.x()];
                const auto below = 255 - (color >> 24);
                auto* pixel = taken_ + (static_cast<std::size_t>(y) * part.area.width() + x) * 4;
                for (int i = 0; i < 3; ++i)
                    pixel[i] = static_cast<std::uint8_t>(std::min(255u, (color >> (8 * i) & 0xff) + pixel[i] * below / 255));
            }
    }

    static constexpr std::array<std::uint32_t, 3> kUsual{0xff0000, 0xff00, 0xff};

    bool shares_;
    bool knowsPointer_ = false;
    std::unique_ptr<SharedMemory> memory_;
    Reply<xcb_get_image_reply_t> sent_;
    std::uint8_t* taken_ = nullptr;  ///< In one of the two.
    xcb_visualid_t visual_ = 0;
    std::array<std::uint32_t, 3> masks_ = kUsual;  ///< Red, green, blue.
    std::vector<std::uint8_t> latest_;
    QSize size_;
};

class ScreenOfX11 : public X11Grabber {
public:
    explicit ScreenOfX11(std::function<QRect()> place) : place_{std::move(place)} {}

private:
    std::optional<Part> locate() override {
        const auto root = server_.root();
        const Reply<xcb_get_geometry_reply_t> whole{
            xcb_get_geometry_reply(server_, xcb_get_geometry(server_, root), nullptr)};
        if (!whole)
            return std::nullopt;
        const auto area = place_() & QRect{0, 0, whole->width, whole->height};
        return Part{root, area, area.topLeft(), whole->depth, server_.screen().root_visual};
    }

    std::function<QRect()> place_;
};

/// The X server keeps what is in a window for us, so that others may cover it.
class WindowOfX11 : public X11Grabber {
public:
    explicit WindowOfX11(xcb_window_t window) : window_{window} {
        if (!server_.has(xcb_composite_id))
            throw std::runtime_error{"the X server cannot show single windows"};
        const Reply<xcb_composite_query_version_reply_t> version{xcb_composite_query_version_reply(
            server_, xcb_composite_query_version(server_, XCB_COMPOSITE_MAJOR_VERSION, XCB_COMPOSITE_MINOR_VERSION),
            nullptr)};
        const Reply<xcb_generic_error_t> refused{xcb_request_check(
            server_, xcb_composite_redirect_window_checked(server_, window_, XCB_COMPOSITE_REDIRECT_AUTOMATIC))};
        if (refused && refused->error_code == XCB_WINDOW)
            throw SourceGone{};
        if (!version || refused)
            throw std::runtime_error{"the X server does not show this window"};
    }

    void idle() override {
        listen();
        const Reply<xcb_get_geometry_reply_t> size{
            xcb_get_geometry_reply(server_, xcb_get_geometry(server_, window_), nullptr)};
        if (!size)
            throw SourceGone{};
    }

private:
    std::optional<Part> locate() override {
        const auto askAttributes = xcb_get_window_attributes(server_, window_);
        const auto askSize = xcb_get_geometry(server_, window_);
        const auto askPlace = xcb_translate_coordinates(server_, window_, server_.root(), 0, 0);
        const Reply<xcb_get_window_attributes_reply_t> attributes{
            xcb_get_window_attributes_reply(server_, askAttributes, nullptr)};
        const Reply<xcb_get_geometry_reply_t> size{xcb_get_geometry_reply(server_, askSize, nullptr)};
        const Reply<xcb_translate_coordinates_reply_t> place{
            xcb_translate_coordinates_reply(server_, askPlace, nullptr)};
        if (!attributes || !size || !place)
            throw SourceGone{};
        // Minimized, or on another desktop: whoever watches keeps seeing what there was.
        if (attributes->map_state != XCB_MAP_STATE_VIEWABLE)
            return std::nullopt;
        // Anew for every picture. It gets other memory for its content with another size, but also when
        // the window manager puts it into a frame or hides that, which nobody tells about.
        if (named_)
            xcb_free_pixmap(server_, content_);
        xcb_composite_name_window_pixmap(server_, window_, content_);
        named_ = true;
        QRect inside{0, 0, size->width, size->height};
        // Programs that draw their own frame have a shadow around it.
        if (const auto shadow = server_.numbers(window_, "_GTK_FRAME_EXTENTS"); shadow.size() == 4) {
            const auto part = inside.adjusted(static_cast<int>(shadow[0]), static_cast<int>(shadow[2]),
                                              -static_cast<int>(shadow[1]), -static_cast<int>(shadow[3])) & inside;
            if (!part.isEmpty())
                inside = part;
        }
        const QPoint corner{place->dst_x, place->dst_y};
        return Part{content_, inside.translated(size->border_width, size->border_width), corner + inside.topLeft(),
                    size->depth, attributes->visual};
    }

    /// Whether it is over this window, and not over one in front of it.
    bool hasPointer() const override {
        auto at = server_.root();
        for (int i = 0; i < kDeepest; ++i) {
            const Reply<xcb_query_pointer_reply_t> reply{
                xcb_query_pointer_reply(server_, xcb_query_pointer(server_, at), nullptr)};
            if (!reply || !reply->child)
                return false;
            if (reply->child == window_)
                return true;
            at = reply->child;
        }
        return false;
    }

    xcb_window_t window_;
    const xcb_pixmap_t content_ = xcb_generate_id(server_);
    bool named_ = false;
};

}  // namespace

QList<x11::Window> x11::windows() {
    QList<Window> result;
    try {
        const Server server;
        for (const auto window : server.clients())
            if (server.canBeShown(window))
                result.append({window, server.titleOf(window)});
    } catch (const std::runtime_error& e) {
        log::warning(std::string{"screens: "} + e.what());
    }
    return result;
}

std::optional<int> x11::programOf(std::uint32_t window) {
    try {
        const auto process = Server{}.numbers(window, "_NET_WM_PID");
        if (!process.empty() && process.front() > 1)
            return static_cast<int>(process.front());
    } catch (const std::runtime_error& e) {
        log::warning(std::string{"screens: "} + e.what());
    }
    return std::nullopt;
}

std::optional<x11::Window> x11::inFront(std::optional<std::uint32_t> window) {
    try {
        const Server server;
        if (!window) {
            const auto active = server.numbers(server.root(), "_NET_ACTIVE_WINDOW");
            if (active.empty() || !active.front())
                return std::nullopt;
            window = active.front();
        }
        for (int i = 0; i < kDeepest; ++i) {
            const auto owner = server.numbers(*window, "WM_TRANSIENT_FOR");
            // Some programs hide the owner of all their windows.
            if (owner.empty() || !server.canBeShown(owner.front()))
                break;
            window = owner.front();
        }
        if (server.canBeShown(*window))
            return Window{*window, server.titleOf(*window)};
    } catch (const std::runtime_error& e) {
        log::warning(std::string{"screens: "} + e.what());
    }
    return std::nullopt;
}

std::unique_ptr<ScreenGrabber> x11::grabWindow(std::uint32_t window) { return std::make_unique<WindowOfX11>(window); }

std::unique_ptr<ScreenGrabber> x11::grabScreen(std::function<QRect()> place) {
    return std::make_unique<ScreenOfX11>(std::move(place));
}

}  // namespace openspeak::app
