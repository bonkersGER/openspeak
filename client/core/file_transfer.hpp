#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace openspeak {

/// Where clients learn their public address (STUN), and a relay of the server (TURN) if
/// `username` is set.
struct IceServer {
    std::string address;  ///< IP address and UDP port, IPv6 in brackets.
    std::string username;
    std::string credential;
};

/// Sends or receives a file, or a folder with everything in it, over a WebRTC data channel:
/// directly between the two clients if they can reach each other, in the local network first, and
/// through the relay of the server otherwise. Either way it is encrypted between the two, and the
/// server never stores it. The receiver checks a SHA-256 of all of it at the end. On Windows, every
/// file that arrives is marked as coming from the internet, as browsers do it.
class FileTransfer {
public:
    enum class Direction { Send, Receive };

    /// One file of what is sent.
    struct Item {
        std::string path;  ///< Inside the folder, with `/` between folders; empty for a lone file.
        std::filesystem::path file;  ///< Where it is read from.
        std::uint64_t size = 0;
    };

    /// What a transfer is about. The sender lists its `items`. The receiver gives `place`, which
    /// tells for each item where to write it, or an empty path to refuse it.
    struct Files {
        std::vector<Item> items;
        std::function<std::filesystem::path(const std::string& path)> place;
    };

    /// Everything in a folder, in a stable order, without links. Throws std::runtime_error if it
    /// cannot be read, or has more than `maxItems` files.
    static std::vector<Item> listFolder(const std::filesystem::path& folder, std::size_t maxItems = kMaxItems);
    static constexpr std::size_t kMaxItems = 100'000;

    /// Called on network threads, one call at a time. They must not destroy the transfer.
    struct Events {
        /// To be passed to the other side through the server, which hands it to signal() there.
        std::function<void(const std::string& json)> signal;
        std::function<void(bool relayed)> connected;
        std::function<void(std::uint64_t bytes)> progress;
        /// The end. `error` is empty if the whole file has arrived.
        std::function<void(const std::string& error)> finished;
    };

    /// The sender connects to the receiver. `size` is all of it together. `relayOnly` is for
    /// tests, which have no other way to try the relay.
    FileTransfer(Direction direction, Files files, std::uint64_t size, const std::vector<IceServer>& ice,
                 Events events, bool relayOnly = false);
    /// Ends it if it is still running. No events come afterwards.
    ~FileTransfer();
    FileTransfer(const FileTransfer&) = delete;
    FileTransfer& operator=(const FileTransfer&) = delete;

    /// What the other side has sent through the server.
    void signal(const std::string& json);

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace openspeak
