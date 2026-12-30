// remote/link.h: messages cut anywhere, damaged ones, waiting for a slow side, channels in turn. Runs on Windows and on the host's side.
#include <remote/link.h>
#include <remote/sha256.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace remote;

namespace {

// What a link writes, kept.
struct Sink {
    std::mutex mutex;
    std::condition_variable changed;
    std::string bytes;
    bool blocked = false;

    Link::Write writer() {
        return [this](const char* data, std::size_t size) {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait(lock, [this]() { return !blocked; });
            bytes.append(data, size);
            changed.notify_all();
            return true;
        };
    }
    void block(bool on) {
        std::lock_guard<std::mutex> lock(mutex);
        blocked = on;
        changed.notify_all();
    }
    std::string wait(std::size_t size) {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait_for(lock, std::chrono::seconds(10), [&]() { return bytes.size() >= size; });
        return bytes;
    }
};

std::string frame(const std::string& header, const std::string& data = "") {
    std::string out;
    for (const std::size_t length : {header.size(), data.size()}) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            out += static_cast<char>((length >> shift) & 0xff);
        }
    }
    return out + header + data;
}

struct Got {
    std::vector<std::string> messages;   // "channel type data"
    Link::OnMessage handler() {
        return [this](Message& message) {
            messages.push_back(std::to_string(message.channel) + " " + message.type + " " + message.text("name") + message.data);
            return true;
        };
    }
};

} // namespace

TEST(RemoteLink, MessagesArriveHoweverTheyAreCut) {
    Sink sink;
    std::string all;
    {
        Link from(sink.writer(), [](Message&) { return true; });
        from.open(7);
        ASSERT_TRUE(from.send(7, "start", "{\"name\":\"a \\\"b\\\"\"}"));
        const std::string bytes("x\0\n\xff", 4);
        ASSERT_TRUE(from.sendData(7, "data", bytes.data(), bytes.size()));
        ASSERT_TRUE(from.send(0, "ping"));
        const std::size_t size = frame("{\"c\":7,\"t\":\"start\",\"f\":{\"name\":\"a \\\"b\\\"\"}}").size() +
                                 frame("{\"c\":7,\"t\":\"data\",\"f\":{}}", bytes).size() + frame("{\"c\":0,\"t\":\"ping\",\"f\":{}}").size();
        all = sink.wait(size);
        EXPECT_EQ(all.size(), size);
    }
    for (const std::size_t piece : {std::size_t(1), std::size_t(3), std::size_t(9), all.size()}) {
        Sink none;
        Got got;
        Link to(none.writer(), got.handler());
        to.open(7);
        std::string problem;
        for (std::size_t at = 0; at < all.size(); at += piece) {
            ASSERT_TRUE(to.feed(all.data() + at, piece < all.size() - at ? piece : all.size() - at, problem)) << problem;
        }
        ASSERT_EQ(got.messages.size(), 3u) << piece;
        std::sort(got.messages.begin(), got.messages.end());
        EXPECT_EQ(got.messages[0], "0 ping ");
        EXPECT_EQ(got.messages[1], std::string("7 data x\0\n\xff", 11));
        EXPECT_EQ(got.messages[2], "7 start a \"b\"");
    }
}

TEST(RemoteLink, DamagedMessagesEndIt) {
    const std::string huge(4, '\xff');
    const std::vector<std::string> wrong = {
        huge + huge, frame("{\"c\":1,\"t\":\"x\"}", std::string(Link::kMaxData + 1, 'x')), frame("not json"), frame("[]"), frame("{}"), frame("{\"c\":-1,\"t\":\"x\"}"),
        frame("{\"c\":\"1\",\"t\":\"x\"}"), frame("{\"c\":1}"), frame("{\"c\":NaN,\"t\":\"x\"}"), frame("{\"c\":99999999999,\"t\":\"x\"}"),
        frame("{\"c\":1,\"t\":\"x\",\"f\":" + std::string(20000, '[') + std::string(20000, ']') + "}"), frame("{\"c\":0,\"t\":\"window\",\"f\":{\"channel\":1,\"bytes\":-5}}"),
        frame("{\"c\":0,\"t\":\"window\",\"f\":{}}")};
    for (const std::string& bytes : wrong) {
        Sink sink;
        Got got;
        Link link(sink.writer(), got.handler());
        link.open(1);
        std::string problem;
        EXPECT_FALSE(link.feed(bytes.data(), bytes.size(), problem)) << bytes.substr(8, 60);
        EXPECT_FALSE(problem.empty());
        EXPECT_TRUE(got.messages.empty());
    }
}

TEST(RemoteLink, MoreDataThanAgreedEndsIt) {
    Sink sink;
    Link link(sink.writer(), [](Message&) { return false; });   // never done with it
    link.open(1);
    const std::string piece = frame("{\"c\":1,\"t\":\"data\"}", std::string(Link::kMaxData, 'x'));
    std::string problem;
    for (std::size_t sent = 0; sent < Link::kWindow; sent += Link::kMaxData) {
        ASSERT_TRUE(link.feed(piece.data(), piece.size(), problem)) << problem;
    }
    EXPECT_FALSE(link.feed(piece.data(), piece.size(), problem));
}

TEST(RemoteLink, ASlowSideIsWaitedForAndTheOthersGoOn) {
    Sink sink;
    Link link(sink.writer(), [](Message&) { return true; });
    link.open(1);
    link.open(2);
    const std::string big(Link::kWindow * 2, 'x');
    std::atomic<bool> done{false};
    std::thread sender([&]() {
        EXPECT_TRUE(link.sendData(1, "data", big.data(), big.size()));
        done = true;
    });
    sink.wait(Link::kWindow);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(done) << "nobody has read the first half";
    const std::size_t before = sink.wait(0).size();
    EXPECT_TRUE(link.send(2, "step"));
    EXPECT_NE(sink.wait(before + 1).find("\"step\""), std::string::npos);

    const std::string more = frame("{\"c\":0,\"t\":\"window\",\"f\":{\"channel\":1,\"bytes\":" + std::to_string(Link::kWindow) + "}}");
    std::string problem;
    ASSERT_TRUE(link.feed(more.data(), more.size(), problem));
    sender.join();
    EXPECT_TRUE(done);
}

TEST(RemoteLink, AChannelsWaitingDataGoesInTurnWithTheOthers) {
    Sink sink;
    sink.block(true);
    Link link(sink.writer(), [](Message&) { return true; });
    link.open(1);
    link.open(2);
    const std::string big(Link::kWindow, 'x');
    ASSERT_TRUE(link.sendData(1, "data", big.data(), big.size()));
    ASSERT_TRUE(link.send(2, "step"));
    sink.block(false);
    const std::string all = sink.wait(Link::kWindow + 100);
    EXPECT_LT(all.find("\"step\""), 4 * Link::kMaxData) << "not after all the data";
}

TEST(RemoteLink, FinishingOrClosingLetsAWaitingSenderGo) {
    for (const bool finish : {true, false}) {
        Sink sink;
        Link link(sink.writer(), [](Message&) { return true; });
        link.open(1);
        const std::string big(Link::kWindow * 2, 'x');
        std::thread sender([&]() { EXPECT_FALSE(link.sendData(1, "data", big.data(), big.size())); });
        sink.wait(Link::kWindow);
        if (finish) {
            link.finish(1);
        } else {
            link.close();
        }
        sender.join();
        EXPECT_FALSE(link.send(1, "late"));
    }
}

TEST(RemoteLink, WhatIsConsumedIsTold) {
    Sink sink;
    Link link(sink.writer(), [](Message&) { return true; });
    link.open(1);
    const std::string piece = frame("{\"c\":1,\"t\":\"data\"}", std::string(Link::kMaxData, 'x'));
    std::string problem;
    for (std::size_t sent = 0; sent < Link::kWindow * 3; sent += Link::kMaxData) {
        ASSERT_TRUE(link.feed(piece.data(), piece.size(), problem)) << problem;
    }
    EXPECT_NE(sink.wait(1).find("\"window\""), std::string::npos);
}

TEST(RemoteSha256, KnownSums) {
    EXPECT_EQ(Sha256::of(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(Sha256::of("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_EQ(Sha256::of(std::string(1000000, 'a')), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    Sha256 pieces;
    for (int i = 0; i < 1000; ++i) {
        pieces.add(std::string(1000, 'a').data(), 1000);
    }
    EXPECT_EQ(pieces.finish(), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}
