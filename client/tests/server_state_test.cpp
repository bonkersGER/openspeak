#include <doctest/doctest.h>

#include "core/session.hpp"

using openspeak::ServerState;

TEST_CASE("every channel is in exactly one place") {
    ServerState server;
    const auto add = [&](std::uint32_t id, std::optional<std::uint32_t> parent) {
        server.channels[id] = {"x", false, parent};
    };
    using List = std::vector<std::uint32_t>;
    add(1, {});
    add(2, 5);  // The parent comes later.
    add(3, 2);
    add(5, {});
    CHECK(server.channelsIn({}) == List{1, 5});
    CHECK(server.channelsIn(5) == List{2});
    CHECK(server.channelsIn(2) == List{3});

    add(6, 99);  // Does not exist.
    add(7, 6);
    CHECK(server.channelsIn({}) == List{1, 5, 6});
    CHECK(server.channelsIn(6) == List{7});

    add(5, 3);  // A loop of 5, 2 and 3.
    CHECK(server.channelsIn({}) == List{1, 2, 3, 5, 6});
    CHECK(server.channelsIn(5).empty());
}

TEST_CASE("channels far too deep inside each other are on the top level") {
    ServerState server;
    const std::uint32_t last = ServerState::kMaxChannels;
    for (std::uint32_t id = 1; id <= last; ++id)
        server.channels[id] = {"x", false, id == 1 ? std::nullopt : std::optional{id - 1}};
    const std::uint32_t deepest = ServerState::kMaxDepth;
    const auto tree = server.channelTree();
    std::size_t found = 0;
    for (const auto& [parent, inside] : tree) {
        found += inside.size();
        if (parent)
            CHECK(*parent < deepest);
    }
    CHECK(found == server.channels.size());
    CHECK(server.channelsIn(deepest - 1) == std::vector{deepest});
    CHECK(server.channelsIn(deepest).empty());
    CHECK(server.channelsIn({}).size() == 1 + last - deepest);
}
