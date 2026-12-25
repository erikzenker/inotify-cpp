#include <boost/test/unit_test.hpp>

#include <inotify-cpp/Inotify.h>

#include <chrono>
#include <fstream>
#include <future>
#include <string>
#include <sys/inotify.h>
#include <thread>
#include <vector>
#include <unistd.h>

using namespace inotify;

namespace inotify {

struct InotifyTestAccess {
    static void addWatch(Inotify& inotify, int wd, const inotifypp::filesystem::path& path)
    {
        inotify.mDirectorieMap.left.insert({wd, path});
    }

    static auto readEvents(
        Inotify& inotify, std::uint8_t* buffer, int length, std::vector<FileSystemEvent>& events)
        -> void
    {
        inotify.readEventsFromBuffer(buffer, length, events);
    }

    static auto hasPath(const Inotify& inotify, const inotifypp::filesystem::path& path) -> bool
    {
        return inotify.mDirectorieMap.right.find(path) != inotify.mDirectorieMap.right.end();
    }

    static auto watchCount(const Inotify& inotify) -> std::size_t
    {
        return inotify.mDirectorieMap.size();
    }

    static auto descriptorForPath(
        const Inotify& inotify, const inotifypp::filesystem::path& path) -> int
    {
        return inotify.mDirectorieMap.right.at(path);
    }

    static auto actualDescriptor(
        Inotify& inotify, const inotifypp::filesystem::path& path) -> int
    {
        return inotify_add_watch(
            inotify.mInotifyFd, path.string().c_str(), inotify.getEventMask());
    }
};

}

BOOST_AUTO_TEST_SUITE(InotifyTests)

BOOST_AUTO_TEST_CASE(shouldIgnoreQueueOverflowEvent)
{
    Inotify inotify;
    std::vector<std::uint8_t> buffer(EVENT_SIZE, 0);
    std::vector<FileSystemEvent> events;

    auto* event = reinterpret_cast<inotify_event*>(buffer.data());
    event->wd = -1;
    event->mask = IN_Q_OVERFLOW;
    event->cookie = 0;
    event->len = 0;

    BOOST_CHECK_NO_THROW(InotifyTestAccess::readEvents(
        inotify, buffer.data(), EVENT_SIZE, events));
    BOOST_CHECK(events.empty());
}

BOOST_AUTO_TEST_CASE(shouldIgnoreEventForUnknownWatchDescriptor)
{
    Inotify inotify;
    std::vector<std::uint8_t> buffer(EVENT_SIZE, 0);
    std::vector<FileSystemEvent> events;

    auto* event = reinterpret_cast<inotify_event*>(buffer.data());
    event->wd = 123456;
    event->mask = IN_OPEN;
    event->cookie = 0;
    event->len = 0;

    BOOST_CHECK_NO_THROW(InotifyTestAccess::readEvents(
        inotify, buffer.data(), EVENT_SIZE, events));
    BOOST_CHECK(events.empty());
}

BOOST_AUTO_TEST_CASE(shouldKeepReusedWatchAfterIgnoredEvent)
{
    Inotify inotify;
    inotifypp::filesystem::path watchPath("/tmp/synthetic-watch-file");
    InotifyTestAccess::addWatch(inotify, 42, watchPath);

    std::vector<std::uint8_t> buffer(EVENT_SIZE * 2, 0);
    auto* ignoredEvent = reinterpret_cast<inotify_event*>(buffer.data());
    ignoredEvent->wd = 42;
    ignoredEvent->mask = IN_IGNORED;
    ignoredEvent->len = 0;

    auto* openEvent = reinterpret_cast<inotify_event*>(buffer.data() + EVENT_SIZE);
    openEvent->wd = 42;
    openEvent->mask = IN_OPEN;
    openEvent->len = 0;

    std::vector<FileSystemEvent> events;
    BOOST_CHECK_NO_THROW(InotifyTestAccess::readEvents(
        inotify, buffer.data(), static_cast<int>(buffer.size()), events));
    BOOST_REQUIRE_EQUAL(events.size(), 1);
    BOOST_CHECK_EQUAL(events.front().wd, 42);
    BOOST_CHECK(events.front().path == watchPath);
}

BOOST_AUTO_TEST_CASE(shouldReplaceExistingPathWhenRewatching)
{
    Inotify inotify;
    inotifypp::filesystem::path watchPath("/tmp");
    InotifyTestAccess::addWatch(inotify, 123456, watchPath);

    BOOST_CHECK_NO_THROW(inotify.watchFile(watchPath));

    BOOST_CHECK(InotifyTestAccess::hasPath(inotify, watchPath));
    BOOST_CHECK_EQUAL(InotifyTestAccess::watchCount(inotify), 1);
    auto expectedDescriptor = InotifyTestAccess::actualDescriptor(inotify, watchPath);
    BOOST_CHECK_EQUAL(
        InotifyTestAccess::descriptorForPath(inotify, watchPath), expectedDescriptor);
}

BOOST_AUTO_TEST_CASE(shouldWatchRecreatedPath)
{
    auto basePath = inotifypp::filesystem::path("/tmp")
                    / ("inotify-cpp-rewatch-" + std::to_string(getpid()));
    inotifypp::filesystem::create_directories(basePath);
    auto watchedPath = basePath / "watched.txt";
    { std::ofstream file(watchedPath.string()); }

    Inotify inotify;
    inotify.watchFile(watchedPath);
    inotifypp::filesystem::remove(watchedPath);
    { std::ofstream file(watchedPath.string()); }
    inotify.watchFile(watchedPath);

    std::promise<FileSystemEvent> receivedOpen;
    auto eventFuture = receivedOpen.get_future();
    std::thread eventReader([&]() {
        try {
            while (auto event = inotify.getNextEvent()) {
                if (event->path == watchedPath && (event->mask & IN_OPEN)) {
                    receivedOpen.set_value(*event);
                    return;
                }
            }
        } catch (...) {
            receivedOpen.set_exception(std::current_exception());
        }
    });

    { std::ifstream file(watchedPath.string()); }

    auto ready = eventFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    inotify.stop();
    eventReader.join();
    inotifypp::filesystem::remove_all(basePath);
    BOOST_CHECK(ready);
    if (ready) {
        try {
            auto event = eventFuture.get();
            BOOST_CHECK(event.mask & IN_OPEN);
        } catch (const std::exception& error) {
            BOOST_FAIL(error.what());
        }
    }
}

BOOST_AUTO_TEST_SUITE_END()
