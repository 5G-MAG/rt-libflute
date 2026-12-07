// libflute - FLUTE/ALC library
//
// Copyright (C) 2026 5G-MAG Association (Jordi J. Gimenez <gimenez@5g-mag.com>)
//
// Licensed under the License terms and conditions for use, reproduction, and
// distribution of 5G-MAG software (the “License”).  You may not use this file
// except in compliance with the License.  You may obtain a copy of the License at
// https://www.5g-mag.com/reference-tools.  Unless required by applicable law or
// agreed to in writing, software distributed under the License is distributed on
// an “AS IS” BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express
// or implied.
//
// See the License for the specific language governing permissions and limitations
// under the License.
//
// Transmitter::activate(), Transmitter::deactivate() and Receiver::stop() are called from a thread other than the one that
// runs the io_context, while it runs. The races are between those calls and the timers and the flag the io_context's thread
// uses, so they are found by a run under ThreadSanitizer (the library built with -fsanitize=thread): a report ends the test
// process with a failure. The assertions cover what a build without it can see: the transmission halts and resumes, and the
// calls return when made from a handler, after the io_context has stopped, or while a deferred deactivation is pending.

#include <gtest/gtest.h>

#include <boost/asio.hpp>
#include <spdlog/spdlog.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "AlcPacket.h"
#include "File.h"
#include "Receiver.h"
#include "Transmitter.h"

namespace
{
    using namespace std::chrono_literals;
    using boost::asio::ip::udp;

    constexpr uint64_t tsi = 91;

    /// A socket that counts the datagrams of a Transmitter that sends to its address, and those of the FDT (TOI 0).
    struct Capture {
        boost::asio::io_context io;
        udp::socket socket;
        udp::endpoint from;
        std::array<uint8_t, 2048> buffer{};
        std::atomic<size_t> datagrams{0};
        std::atomic<size_t> fdt_datagrams{0};
        std::thread thread;

        explicit Capture(short port) : socket(io, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), port))
        {
            arm();
            thread = std::thread([this] { io.run(); });
        }

        ~Capture()
        {
            io.stop();
            thread.join();
        }

        void arm()
        {
            socket.async_receive_from(boost::asio::buffer(buffer), from, [this](const boost::system::error_code& ec, size_t n) {
                if (ec) {
                    return;
                }
                ++datagrams;
                try {
                    LibFlute::AlcPacket packet(reinterpret_cast<char*>(buffer.data()), n);
                    if (packet.toi() == 0) {
                        ++fdt_datagrams;
                    }
                } catch (...) {
                }
                arm();
            });
        }
    };

    std::vector<char> payload(size_t octets)
    {
        std::vector<char> data(octets);
        for (size_t i = 0; i < data.size(); ++i) {
            data[i] = static_cast<char>((i * 31 + i / 997) & 0xff);
        }
        return data;
    }

    /// A Transmitter whose io_context is run by a thread of its own from the start, so that every call from the test is made
    /// from a thread that is not the one running the io_context. Not active until the test activates it.
    struct Sender {
        boost::asio::io_context io;
        boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{io.get_executor()};
        LibFlute::Transmitter tx;
        std::atomic<bool> quit{false};
        std::thread thread;

        /// @param pump_one_handler the thread runs one handler at a time (run_one) and not run(), as a worker loop may
        explicit Sender(short port, uint32_t rate_kbps, bool pump_one_handler = false)
            : tx("127.0.0.1", port, tsi, 1400, rate_kbps, io, std::nullopt, LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false)
        {
            /* The FDT is repeated every second, and kept after the object has been sent, so that a repeat that goes on is seen. */
            tx.fdt_repeat_interval(1);
            tx.retain_transmitted_in_fdt(true);
            thread = std::thread([this, pump_one_handler] {
                if (pump_one_handler) {
                    while (!quit) {
                        io.run_one_for(20ms);
                    }
                } else {
                    io.run();
                }
            });
        }

        void stop_io()
        {
            quit = true;
            work.reset();
            io.stop();
            if (thread.joinable()) {
                thread.join();
            }
        }

        ~Sender()
        {
            tx.deactivate();
            stop_io();
        }
    };

    /// Runs the function on a thread of its own and says whether it returned within the time.
    bool returns_within(std::chrono::milliseconds limit, std::function<void()> function)
    {
        auto done = std::make_shared<std::promise<void>>();
        auto finished = done->get_future();
        std::thread thread([done, function = std::move(function)] {
            function();
            done->set_value();
        });
        if (finished.wait_for(limit) != std::future_status::ready) {
            thread.detach();
            return false;
        }
        thread.join();
        return true;
    }

    /// Nothing is sent from the moment the Transmitter has been inactive for the settling time: the count does not grow.
    void expect_silence(Capture& capture, std::chrono::milliseconds window, const char* what)
    {
        std::this_thread::sleep_for(300ms);
        const auto before = capture.datagrams.load();
        std::this_thread::sleep_for(window);
        EXPECT_EQ(capture.datagrams.load(), before) << what;
    }
} // namespace

TEST(ThreadSafetyTest, AnotherThreadActivatesAndDeactivatesWhileTheIoContextRuns)
{
    Capture capture(22300);
    Sender sender(22300, 20000);
    const auto data = payload(3 * 1000 * 1000);
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("big.bin", data);
    sender.tx.send(description);
    sender.tx.activate();

    /* The io_context's thread arms the timers all the time (at each packet, then every 10 ms); this thread cancels and arms them. */
    for (int i = 0; i < 300; ++i) {
        sender.tx.deactivate();
        std::this_thread::sleep_for(2ms);
        sender.tx.activate();
        std::this_thread::sleep_for(3ms);
    }
    EXPECT_GT(capture.datagrams.load(), 0U);

    const auto fdt_before = capture.fdt_datagrams.load();
    std::this_thread::sleep_for(3500ms);
    EXPECT_GE(capture.fdt_datagrams.load() - fdt_before, 2U) << "the FDT was no longer repeated: its timer was lost";

    sender.tx.deactivate();
    expect_silence(capture, 1500ms, "the Transmitter went on sending after deactivate()");
}

TEST(ThreadSafetyTest, AnotherThreadActivatesAndDeactivatesWhileTheIoContextIsRunOneHandlerAtATime)
{
    Capture capture(22370);
    Sender sender(22370, 20000, true);
    const auto data = payload(3 * 1000 * 1000);
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("big.bin", data);
    sender.tx.send(description);
    sender.tx.activate();

    for (int i = 0; i < 150; ++i) {
        sender.tx.deactivate();
        std::this_thread::sleep_for(2ms);
        sender.tx.activate();
        std::this_thread::sleep_for(3ms);
    }
    EXPECT_GT(capture.datagrams.load(), 0U);

    const auto fdt_before = capture.fdt_datagrams.load();
    std::this_thread::sleep_for(3500ms);
    EXPECT_GE(capture.fdt_datagrams.load() - fdt_before, 2U) << "the FDT was no longer repeated: its timer was lost";

    sender.tx.deactivate();
    expect_silence(capture, 1500ms, "the Transmitter went on sending after deactivate()");
}

TEST(ThreadSafetyTest, TwoThreadsActivateAndDeactivateAtTheSameTime)
{
    Capture capture(22310);
    Sender sender(22310, 20000);
    const auto data = payload(3 * 1000 * 1000);
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("big.bin", data);
    sender.tx.send(description);
    sender.tx.activate();

    std::atomic<bool> stop{false};
    auto cycle = [&](std::chrono::microseconds pause) {
        while (!stop) {
            sender.tx.deactivate();
            std::this_thread::sleep_for(pause);
            sender.tx.activate();
            std::this_thread::sleep_for(pause * 2);
        }
    };
    std::thread first(cycle, 700us);
    std::thread second(cycle, 1100us);
    std::this_thread::sleep_for(1500ms);
    stop = true;
    first.join();
    second.join();

    /* Whatever order the calls ended in, the state is one of the two and the timers agree with it. */
    sender.tx.activate();
    const auto fdt_before = capture.fdt_datagrams.load();
    std::this_thread::sleep_for(3500ms);
    EXPECT_GE(capture.fdt_datagrams.load() - fdt_before, 2U) << "the FDT was no longer repeated: its timer was lost";

    sender.tx.deactivate();
    expect_silence(capture, 1500ms, "the Transmitter went on sending after deactivate()");
}

TEST(ThreadSafetyTest, CallsFromAHandlerOfTheIoContextReturn)
{
    Capture capture(22320);
    Sender sender(22320, 400);
    const auto data = payload(20000);
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("small.bin", data);
    sender.tx.send(description);

    /* Each call is one the io_context's own thread makes inside a handler, where waiting for that thread would not return. */
    auto done = std::make_shared<std::promise<void>>();
    auto finished = done->get_future();
    boost::asio::post(sender.io, [&sender, done] {
        sender.tx.activate();
        sender.tx.activate();
        sender.tx.deactivate();
        sender.tx.deactivate();
        sender.tx.activate();
        sender.tx.deactivate(true);
        sender.tx.deactivate();
        done->set_value();
    });
    ASSERT_EQ(finished.wait_for(5s), std::future_status::ready) << "a call made from a handler did not return";
    expect_silence(capture, 1500ms, "the Transmitter went on sending after the handler deactivated it");
}

TEST(ThreadSafetyTest, ADeactivationFromTheCompletionCallbackHaltsTheTransmission)
{
    Capture capture(22330);
    Sender sender(22330, 2000);
    std::atomic<int> completed{0};
    sender.tx.register_completion_callback([&](uint32_t) {
        ++completed;
        sender.tx.deactivate();
    });
    const auto data = payload(30000);
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("small.bin", data);
    sender.tx.send(description);
    sender.tx.activate();

    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (completed == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(50ms);
    }
    ASSERT_EQ(completed.load(), 1) << "the object was not sent";
    /* The FDT would be repeated every second were the Transmitter still active. */
    expect_silence(capture, 2500ms, "the Transmitter went on sending after the completion callback deactivated it");
}

TEST(ThreadSafetyTest, ADeferredDeactivationCompletesWhileAnotherThreadReadsTheQueue)
{
    Capture capture(22340);
    Sender sender(22340, 2000);
    std::atomic<int> completed{0};
    sender.tx.register_completion_callback([&](uint32_t) { ++completed; });
    const auto data = payload(30000);
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("small.bin", data);
    sender.tx.send(description);
    sender.tx.activate();
    sender.tx.deactivate(true);
    /* The deactivation is pending: activating a Transmitter that is active changes nothing. */
    sender.tx.activate();

    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while ((completed == 0 || sender.tx.number_of_files() != 0) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
    }
    ASSERT_EQ(completed.load(), 1) << "the object was not sent";
    expect_silence(capture, 2500ms, "the Transmitter was still active after the queue had drained");
}

TEST(ThreadSafetyTest, CallsAfterTheIoContextHasStoppedReturnAndTakeEffectWhenItRunsAgain)
{
    Capture capture(22350);
    Sender sender(22350, 400);
    const auto data = payload(200000);
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("small.bin", data);
    sender.tx.send(description);
    sender.tx.activate();
    std::this_thread::sleep_for(300ms);
    sender.stop_io();

    ASSERT_TRUE(returns_within(5s, [&] {
        sender.tx.deactivate();
        sender.tx.deactivate();
        sender.tx.activate();
        sender.tx.activate();
        sender.tx.deactivate();
    })) << "a call made while the io_context was not running did not return";

    /* Inactive: running the io_context again sends nothing. */
    std::this_thread::sleep_for(100ms);
    const auto before = capture.datagrams.load();
    sender.io.restart();
    sender.io.run_for(1500ms);
    EXPECT_EQ(capture.datagrams.load(), before) << "a deactivated Transmitter sent when the io_context ran again";

    /* Active again: the packets go out when the io_context runs. */
    ASSERT_TRUE(returns_within(5s, [&] { sender.tx.activate(); }));
    sender.io.restart();
    sender.io.run_for(1500ms);
    EXPECT_GT(capture.datagrams.load(), before) << "an activated Transmitter did not send when the io_context ran again";
    ASSERT_TRUE(returns_within(5s, [&] { sender.tx.deactivate(); }));
}

TEST(ThreadSafetyTest, AnotherThreadStopsAReceiverWhilePacketsArrive)
{
    /* spdlog makes its default logger on first use: made here, before the threads, it is not made while one of them logs. */
    spdlog::default_logger();
    const std::string group = "239.255.0.90";
    constexpr short port = 22360;
    boost::asio::io_context receiver_io;
    boost::asio::io_context transmitter_io;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> transmitter_work(transmitter_io.get_executor());
    LibFlute::Receiver receiver("0.0.0.0", group, port, tsi, receiver_io);
    LibFlute::Transmitter transmitter(group, port, tsi, 1400, 8000, transmitter_io, std::nullopt,
                                      LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false);
    transmitter.fdt_repeat_interval(1);
    std::atomic<int> completed{0};
    receiver.register_completion_callback([&](const std::shared_ptr<LibFlute::File>&) { ++completed; });

    transmitter.activate();
    std::thread transmitter_thread([&] { transmitter_io.run(); });
    std::thread receiver_thread([&] { receiver_io.run(); });

    /* A small object first, which shows that the Receiver receives. */
    const auto small = payload(30000);
    transmitter.send(std::make_shared<LibFlute::Transmitter::FileDescription>("small.bin", small));
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (completed == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(20ms);
    }
    const int before_stop = completed.load();

    /* An object that takes about three seconds, so that it is still arriving when the Receiver is stopped. */
    const auto big = payload(3 * 1000 * 1000);
    transmitter.send(std::make_shared<LibFlute::Transmitter::FileDescription>("big.bin", big));
    std::this_thread::sleep_for(500ms);
    receiver.stop();
    std::this_thread::sleep_for(4500ms);
    const int after_stop = completed.load();

    transmitter.deactivate();
    transmitter_work.reset();
    transmitter_io.stop();
    receiver_io.stop();
    transmitter_thread.join();
    receiver_thread.join();

    EXPECT_EQ(before_stop, 1) << "the Receiver did not receive the small object";
    EXPECT_EQ(after_stop, before_stop) << "an object was completed after stop()";
}
