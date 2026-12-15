// Tests for Monitor and Presence with libevdev replaced by fakes defined in
// this binary, plus an in-process fake D-Bus service.
#include "fake_bus.hpp"
#include "monitor.hpp"
#include "presence/gpio_presence.hpp"
#include "xyz/openbmc_project/Common/error.hpp"

#include <fcntl.h>
#include <linux/input.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

struct libevdev
{
    int dummy = 0;
};

namespace
{
struct QueuedEvent
{
    input_event ev{};
    int rc = 0;
};

struct FakeEvdev
{
    int newRc = 0;
    int fetchRc = 1;
    int fetchValue = 0;
    int freeCalls = 0;
    std::deque<QueuedEvent> events;
};

FakeEvdev fakeEv;
} // namespace

extern "C"
{
int libevdev_new_from_fd(int, struct libevdev** dev)
{
    if (fakeEv.newRc < 0)
    {
        return fakeEv.newRc;
    }
    *dev = new libevdev{};
    return 0;
}

void libevdev_free(struct libevdev* dev)
{
    fakeEv.freeCalls++;
    delete dev;
}

int libevdev_next_event(struct libevdev*, unsigned int, struct input_event* ev)
{
    if (fakeEv.events.empty())
    {
        return -EAGAIN;
    }
    auto q = fakeEv.events.front();
    fakeEv.events.pop_front();
    *ev = q.ev;
    return q.rc;
}

int libevdev_fetch_event_value(const struct libevdev*, unsigned int,
                               unsigned int, int* value)
{
    *value = fakeEv.fetchValue;
    return fakeEv.fetchRc;
}
}

using namespace phosphor::gpio;
using sdbusplus::xyz::openbmc_project::Common::Error::InternalFailure;

class EvdevFakeTest : public ::testing::Test
{
  protected:
    static constexpr unsigned int key = 5;
    FakeBus fakeBus;
    sd_event* rawEvents = nullptr;
    std::string fifoPath;
    std::string driverDir;
    const std::string noTarget;

    void SetUp() override
    {
        fakeEv = FakeEvdev{};
        ASSERT_GE(sd_event_new(&rawEvents), 0);
        fifoPath =
            "/tmp/evfake_fifo_" + std::to_string(::getpid()) + "_" +
            ::testing::UnitTest::GetInstance()->current_test_info()->name();
        ASSERT_EQ(0, mknod(fifoPath.c_str(), S_IFIFO | 0600, 0));
        char tmpl[] = "/tmp/evfake_dir_XXXXXX";
        ASSERT_NE(mkdtemp(tmpl), nullptr);
        driverDir = tmpl;
    }

    void TearDown() override
    {
        ::remove(fifoPath.c_str());
        std::filesystem::remove_all(driverDir);
        unsetenv("DRIVER_BIND_DELAY_MS");
    }

    static void push(unsigned int type, unsigned int code, int value,
                     int rc = 0)
    {
        QueuedEvent q;
        q.ev.type = type;
        q.ev.code = code;
        q.ev.value = value;
        q.rc = rc;
        fakeEv.events.push_back(q);
    }

    static std::string readFile(const std::string& p)
    {
        std::ifstream f(p);
        std::string s;
        std::getline(f, s);
        return s;
    }
};

TEST_F(EvdevFakeTest, EvdevInitFailureThrowsInternalFailure)
{
    fakeEv.newRc = -1;
    EventPtr ev{rawEvents};
    EXPECT_THROW(Monitor(fifoPath, key, 1, noTarget, ev, false),
                 InternalFailure);
}

TEST_F(EvdevFakeTest, MonitorCompletesOnMatchingKeyAfterSyn)
{
    EventPtr ev{rawEvents};
    Monitor mon(fifoPath, key, 1, noTarget, ev, false);
    push(EV_SYN, SYN_REPORT, 0);
    push(EV_KEY, key, 1);
    EXPECT_FALSE(mon.completed());
    EXPECT_EQ(0, Monitor::processEvents(nullptr, 0, 0, &mon));
    EXPECT_TRUE(mon.completed());
}

TEST_F(EvdevFakeTest, MonitorKeepsRunningWhenContinueRequested)
{
    EventPtr ev{rawEvents};
    Monitor mon(fifoPath, key, 1, noTarget, ev, true);
    push(EV_KEY, key, 1);
    Monitor::processEvents(nullptr, 0, 0, &mon);
    EXPECT_FALSE(mon.completed());
    EXPECT_TRUE(fakeEv.events.empty());
}

TEST_F(EvdevFakeTest, MonitorIgnoresNonMatchingEvents)
{
    EventPtr ev{rawEvents};
    Monitor mon(fifoPath, key, 1, noTarget, ev, false);
    push(EV_KEY, key, 0);
    push(EV_KEY, key + 1, 1);
    push(EV_KEY, key, 1, LIBEVDEV_READ_STATUS_SYNC);
    Monitor::processEvents(nullptr, 0, 0, &mon);
    EXPECT_FALSE(mon.completed());
    EXPECT_TRUE(fakeEv.events.empty());
}

TEST_F(EvdevFakeTest, MonitorReadErrorStopsProcessing)
{
    EventPtr ev{rawEvents};
    Monitor mon(fifoPath, key, 1, noTarget, ev, false);
    push(EV_KEY, key, 1, -EIO);
    push(EV_KEY, key, 1);
    Monitor::processEvents(nullptr, 0, 0, &mon);
    EXPECT_FALSE(mon.completed());
    EXPECT_EQ(1u, fakeEv.events.size());
}

TEST_F(EvdevFakeTest, MonitorStartsConfiguredTargetOnMatch)
{
    if (!fakeBus.start())
    {
        GTEST_SKIP() << "no usable D-Bus";
    }
    const std::string target = "gpio-target.service";
    EventPtr ev{rawEvents};
    Monitor mon(fifoPath, key, 1, target, ev, false);
    push(EV_KEY, key, 1);
    Monitor::processEvents(nullptr, 0, 0, &mon);
    EXPECT_TRUE(mon.completed());
    ASSERT_TRUE(fakeBus.waitForCalls("StartUnit", 1));
    EXPECT_EQ(target, fakeBus.callsFor("StartUnit")[0].firstString);
}

class PresenceFakeTest : public EvdevFakeTest
{
  protected:
    using Presence = phosphor::gpio::presence::Presence;
    using Driver = phosphor::gpio::presence::Driver;
    static constexpr auto inventoryPath =
        "/xyz/openbmc_project/inventory/system/card0";

    void SetUp() override
    {
        EvdevFakeTest::SetUp();
        if (!fakeBus.start())
        {
            GTEST_SKIP() << "no usable D-Bus";
        }
    }

    std::unique_ptr<Presence> make(sdbusplus::bus_t& bus, EventPtr& ev,
                                   const std::vector<Driver>& drivers = {},
                                   const std::vector<std::string>& ifaces = {})
    {
        return std::make_unique<Presence>(bus, inventoryPath, fifoPath, key,
                                          "Card 0", ev, drivers, ifaces);
    }
};

TEST_F(PresenceFakeTest, InitialPresentPublishedOnConstruction)
{
    fakeEv.fetchValue = 1;
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    auto p = make(bus, ev, {}, {"xyz.openbmc_project.Inventory.Item.Cpu"});
    auto c = fakeBus.callsFor("Notify");
    ASSERT_EQ(1u, c.size());
    EXPECT_EQ(1, c[0].present);
    EXPECT_EQ("/xyz/openbmc_project/inventory", c[0].path);
}

TEST_F(PresenceFakeTest, InitialAbsentPublishedOnConstruction)
{
    fakeEv.fetchValue = 0;
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    auto p = make(bus, ev);
    auto c = fakeBus.callsFor("Notify");
    ASSERT_EQ(1u, c.size());
    EXPECT_EQ(0, c[0].present);
}

TEST_F(PresenceFakeTest, UnsupportedKeyThrowsInternalFailure)
{
    fakeEv.fetchRc = 0;
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    EXPECT_THROW(make(bus, ev), InternalFailure);
    EXPECT_TRUE(fakeBus.callsFor("Notify").empty());
}

TEST_F(PresenceFakeTest, InsertEventBindsDriversAndPublishesPresent)
{
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    std::vector<Driver> drivers{{"0-0050", driverDir}};
    auto p = make(bus, ev, drivers);
    push(EV_SYN, SYN_REPORT, 0);
    push(EV_KEY, key, 1);
    EXPECT_EQ(0, Presence::processEvents(nullptr, 0, 0, p.get()));

    EXPECT_EQ("0-0050", readFile(driverDir + "/bind"));
    auto c = fakeBus.callsFor("Notify");
    ASSERT_EQ(2u, c.size());
    EXPECT_EQ(1, c[1].present);
}

TEST_F(PresenceFakeTest, RemoveEventUnbindsDriversAndPublishesAbsent)
{
    fakeEv.fetchValue = 1;
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    std::vector<Driver> drivers{{"0-0051", driverDir}};
    auto p = make(bus, ev, drivers);
    push(EV_KEY, key, 0);
    Presence::processEvents(nullptr, 0, 0, p.get());

    EXPECT_EQ("0-0051", readFile(driverDir + "/unbind"));
    auto c = fakeBus.callsFor("Notify");
    ASSERT_EQ(2u, c.size());
    EXPECT_EQ(0, c[1].present);
}

TEST_F(PresenceFakeTest, BindDelayEnvironmentVariableIsHonoured)
{
    setenv("DRIVER_BIND_DELAY_MS", "1", 1);
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    std::vector<Driver> drivers{{"1-0001", driverDir}};
    auto p = make(bus, ev, drivers);
    push(EV_KEY, key, 1);
    Presence::processEvents(nullptr, 0, 0, p.get());
    EXPECT_EQ("1-0001", readFile(driverDir + "/bind"));
}

TEST_F(PresenceFakeTest, DriverWriteFailureStillPublishesInventory)
{
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    std::vector<Driver> drivers{{"bad", driverDir + "/missing_subdir"}};
    auto p = make(bus, ev, drivers);
    push(EV_KEY, key, 1);
    Presence::processEvents(nullptr, 0, 0, p.get());
    auto c = fakeBus.callsFor("Notify");
    ASSERT_EQ(2u, c.size());
    EXPECT_EQ(1, c[1].present);
    EXPECT_FALSE(std::filesystem::exists(driverDir + "/missing_subdir"));
}

TEST_F(PresenceFakeTest, InventoryNotifyFailureThrowsInternalFailure)
{
    fakeBus.notifyFails = true;
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    EXPECT_THROW(make(bus, ev), InternalFailure);
    EXPECT_EQ(1u, fakeBus.callsFor("Notify").size());
}

TEST_F(PresenceFakeTest, MapperFailureDuringConstructionThrows)
{
    fakeBus.mapperFails = true;
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    EXPECT_THROW(make(bus, ev), InternalFailure);
    EXPECT_TRUE(fakeBus.callsFor("Notify").empty());
}

TEST_F(PresenceFakeTest, UnrelatedKeyEventsDoNotPublish)
{
    auto bus = sdbusplus::bus::new_default();
    EventPtr ev{rawEvents};
    auto p = make(bus, ev);
    push(EV_KEY, key + 1, 1);
    Presence::processEvents(nullptr, 0, 0, p.get());
    EXPECT_EQ(1u, fakeBus.callsFor("Notify").size());
}
